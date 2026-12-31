#include "ddcoop/reliability.hpp"

#include <algorithm>
#include <utility>

namespace ddcoop {

void AckState::recordReceived(uint32_t seq) noexcept {
    if (!hasRemote) {
        remoteSeq = seq;
        remoteAckBits = 0;
        hasRemote = true;
        return;
    }
    if (seqGreaterThan(seq, remoteSeq)) {
        const uint32_t diff = seq - remoteSeq;
        if (diff > 32) {
            remoteAckBits = 0;
        } else if (diff == 32) {
            remoteAckBits = 1u << 31;
        } else {
            remoteAckBits = (remoteAckBits << diff) | (1u << (diff - 1));
        }
        remoteSeq = seq;
    } else if (seq != remoteSeq) {
        const uint32_t diff = remoteSeq - seq;
        if (diff >= 1 && diff <= 32) {
            remoteAckBits |= (1u << (diff - 1));
        }
    }
}

bool AckState::isAcked(uint32_t seq, uint32_t ack, uint32_t ackBits) const noexcept {
    if (seq == ack) return true;
    if (seqGreaterThan(seq, ack)) return false;
    const uint32_t diff = ack - seq;
    if (diff >= 1 && diff <= 32) {
        return (ackBits & (1u << (diff - 1))) != 0;
    }
    return false;
}

PeerReliabilityChannel::PeerReliabilityChannel(SessionId sessionId, Epoch epoch, uint32_t maxResends) noexcept
    : sessionId_(sessionId), epoch_(epoch), maxResends_(maxResends) {}

void PeerReliabilityChannel::setSessionContext(SessionId sessionId, Epoch epoch) noexcept {
    sessionId_ = sessionId;
    epoch_ = epoch;
}

void PeerReliabilityChannel::setConnectionNonce(uint32_t nonce) noexcept {
    // An in-place local restart must also start its ordered streams at event 1.
    if (localConnectionNonce_ != 0 && nonce != localConnectionNonce_) resetConnectionState();
    localConnectionNonce_ = nonce;
}

void PeerReliabilityChannel::onRemoteNonceObserved(uint32_t nonce) noexcept {
    if (nonce == 0 || nonce == remoteConnectionNonce_ || retiredRemoteNonces_.contains(nonce)) return;
    // Learning the first nonce must preserve any handshake already in flight.
    if (remoteConnectionNonce_ != 0) {
        retiredRemoteNonces_.insert(remoteConnectionNonce_);
        retiredRemoteNonceOrder_.push_back(remoteConnectionNonce_);
        if (retiredRemoteNonceOrder_.size() > kMaxRetiredRemoteNonces) {
            retiredRemoteNonces_.erase(retiredRemoteNonceOrder_.front());
            retiredRemoteNonceOrder_.pop_front();
        }
        resetConnectionState();
    }
    remoteConnectionNonce_ = nonce;
}

void PeerReliabilityChannel::reset() noexcept {
    remoteConnectionNonce_ = 0;
    retiredRemoteNonces_.clear();
    retiredRemoteNonceOrder_.clear();
    resetConnectionState();
}

void PeerReliabilityChannel::resetConnectionState() noexcept {
    peerDead_ = false;
    // Delayed ACKs must never alias a fresh send after a peer restarts.
    ackState_ = AckState{ackState_.localSeq};
    unackedReliableReceived_ = 0;
    oldestUnackedReceivedMs_ = 0;
    lastStateSeqReceived_ = 0;
    hasStateSeq_ = false;
    nextEventOrderSeq_ = 1;
    expectedEventOrderSeq_ = 1;
    inboundEventReorder_.clear();
    outboundReliable_.clear();
    entryIdByWireSeq_.clear();
    pendingReliableOutbound_.clear();
    nextBulkTransferId_ = 1;
    bulkAssemblies_.clear();
    completedBulkOrder_.clear();
    completedBulkIds_.clear();
    smoothedRttMs_ = 50.0f;
}

std::vector<std::byte> PeerReliabilityChannel::wrapDatagram(
    Channel ch,
    uint32_t seq,
    std::span<const std::byte> payload,
    uint8_t flags) {
    PacketHeader h{};
    h.magic = kProtocolMagic;
    h.protocolVersion = kProtocolVersion;
    h.sessionId = sessionId_;
    h.epoch = epoch_;
    h.connectionNonce = localConnectionNonce_;
    h.peerConnectionNonce = remoteConnectionNonce_;
    h.channel = ch;
    h.flags = flags;
    h.seq = seq;
    h.ack = ackState_.hasRemote ? ackState_.remoteSeq : 0;
    h.ackBits = ackState_.remoteAckBits;
    h.payloadSize = static_cast<uint16_t>(payload.size());

    BinaryWriter w(PacketHeader::kEncodedSize + payload.size());
    encodeHeader(h, w);
    w.writeBytes(payload);
    unackedReliableReceived_ = 0;
    oldestUnackedReceivedMs_ = 0;
    ++packetsSent_;
    return w.take();
}

std::vector<std::byte> PeerReliabilityChannel::packState(std::span<const std::byte> payload) {
    if (payload.size() > kMaxDatagramBytes - PacketHeader::kEncodedSize) return {};
    const uint32_t seq = ackState_.nextSeq();
    return wrapDatagram(Channel::State, seq, payload);
}

void PeerReliabilityChannel::recordReliableReceived(uint32_t seq, uint64_t nowMs) noexcept {
    ackState_.recordReceived(seq);
    if (unackedReliableReceived_ == 0) oldestUnackedReceivedMs_ = nowMs;
    ++unackedReliableReceived_;
}

bool PeerReliabilityChannel::needsAckFlush(uint64_t nowMs) const noexcept {
    return unackedReliableReceived_ >= 8 ||
           (unackedReliableReceived_ != 0 && nowMs >= oldestUnackedReceivedMs_ &&
            nowMs - oldestUnackedReceivedMs_ >= 25);
}

std::vector<std::byte> PeerReliabilityChannel::packAckOnly() {
    return wrapDatagram(Channel::State, ackState_.nextSeq(), {}, kFlagAckOnly);
}

std::vector<std::byte> PeerReliabilityChannel::enqueueReliable(ReliableOutboundEntry entry, uint64_t nowMs) {
    if (!pendingReliableOutbound_.empty() || outboundReliable_.size() >= kReliableSendWindow) {
        pendingReliableOutbound_.push_back(std::move(entry));
        return {};
    }
    return startReliable(std::move(entry), nowMs);
}

std::vector<std::byte> PeerReliabilityChannel::startReliable(ReliableOutboundEntry entry, uint64_t nowMs) {
    const uint32_t entryId = ackState_.nextSeq();
    entry.seq = entryId;
    entry.sentAtMs = nowMs;
    entry.lastSentAtMs = nowMs;
    entry.attempts.push_back({entryId, nowMs});
    entryIdByWireSeq_.emplace(entryId, entryId);
    const auto it = outboundReliable_.emplace(entryId, std::move(entry)).first;
    return wrapDatagram(it->second.channel, entryId, it->second.payload);
}

std::vector<std::byte> PeerReliabilityChannel::enqueueEvent(std::span<const std::byte> payload, uint64_t nowMs) {
    if (payload.size() > kMaxDatagramBytes - PacketHeader::kEncodedSize - 4) return {};
    BinaryWriter framed(4 + payload.size());
    framed.writeU32(nextEventOrderSeq_++);
    framed.writeBytes(payload);

    ReliableOutboundEntry entry{};
    entry.payload = framed.take();
    return enqueueReliable(std::move(entry), nowMs);
}

std::vector<std::vector<std::byte>> PeerReliabilityChannel::enqueueBulk(
    uint16_t innerMessageType,
    std::span<const std::byte> fullPayload,
    uint64_t nowMs) {
    std::vector<std::vector<std::byte>> out;
    if (fullPayload.size() > kMaxPendingBulkBytes) {
        return out;
    }

    const uint32_t transferId = nextBulkTransferId_++;
    const uint32_t fullCrc = crc32(fullPayload);
    const size_t chunkCount = std::max<size_t>(1, (fullPayload.size() + kMaxChunkPayload - 1) / kMaxChunkPayload);

    out.reserve(std::min(chunkCount, kReliableSendWindow));
    for (size_t i = 0; i < chunkCount; ++i) {
        const size_t start = i * kMaxChunkPayload;
        const size_t count = std::min(kMaxChunkPayload, fullPayload.size() - start);
        BulkChunkMsg chunk{};
        chunk.transferId = transferId;
        chunk.innerMessageType = innerMessageType;
        chunk.chunkIndex = static_cast<uint16_t>(i);
        chunk.chunkCount = static_cast<uint16_t>(chunkCount);
        chunk.totalBytes = static_cast<uint32_t>(fullPayload.size());
        chunk.totalCrc32 = fullCrc;
        chunk.data.assign(fullPayload.begin() + static_cast<std::ptrdiff_t>(start),
                          fullPayload.begin() + static_cast<std::ptrdiff_t>(start + count));

        BinaryWriter cw(count + 64);
        encodeMessage(cw, chunk);

        ReliableOutboundEntry entry{};
        entry.channel = Channel::Bulk;
        entry.payload = cw.take();

        auto datagram = enqueueReliable(std::move(entry), nowMs);
        if (!datagram.empty()) out.push_back(std::move(datagram));
    }
    return out;
}

std::vector<std::vector<std::byte>> PeerReliabilityChannel::pumpOutbound(uint64_t nowMs) {
    std::vector<std::vector<std::byte>> out;
    while (!pendingReliableOutbound_.empty() && outboundReliable_.size() < kReliableSendWindow) {
        out.push_back(startReliable(std::move(pendingReliableOutbound_.front()), nowMs));
        pendingReliableOutbound_.pop_front();
    }
    return out;
}

void PeerReliabilityChannel::forgetAttempts(const ReliableOutboundEntry& entry) {
    for (const auto& attempt : entry.attempts) entryIdByWireSeq_.erase(attempt.wireSeq);
}

std::vector<std::vector<std::byte>> PeerReliabilityChannel::collectResends(uint64_t nowMs) {
    auto resends = pumpOutbound(nowMs);
    const uint64_t baseRto = static_cast<uint64_t>(std::clamp(smoothedRttMs_ * 1.5f, 80.0f, static_cast<float>(kMaxRtoMs)));

    expireBulkAssemblies(nowMs);
    for (auto it = outboundReliable_.begin(); it != outboundReliable_.end();) {
        auto& entry = it->second;
        // Five doublings let even the 80 ms minimum reach the RTO cap.
        const uint64_t backoff = std::min<uint64_t>(kMaxRtoMs, baseRto << std::min(entry.resendCount, 5u));
        if (nowMs < entry.lastSentAtMs || nowMs - entry.lastSentAtMs < backoff) {
            ++it;
            continue;
        }
        if (entry.resendCount >= maxResends_) {
            peerDead_ = true;
            forgetAttempts(entry);
            it = outboundReliable_.erase(it);
            continue;
        }
        entry.lastSentAtMs = nowMs;
        ++entry.resendCount;
        ++packetsRetransmitted_;
        entry.seq = ackState_.nextSeq();
        entry.attempts.push_back({entry.seq, nowMs});
        entryIdByWireSeq_.emplace(entry.seq, it->first);
        resends.push_back(wrapDatagram(entry.channel, entry.seq, entry.payload));
        ++it;
    }
    return resends;
}

void PeerReliabilityChannel::processAck(uint32_t ack, uint32_t ackBits, uint64_t nowMs) {
    // Visit newest first. Multiple attempts in one ACK give just one RTT sample.
    const auto acknowledge = [this, nowMs](uint32_t wireSeq) {
        const auto index = entryIdByWireSeq_.find(wireSeq);
        if (index == entryIdByWireSeq_.end()) return;
        const auto it = outboundReliable_.find(index->second);
        const auto& attempts = it->second.attempts;
        const auto attempt = std::find_if(attempts.begin(), attempts.end(),
            [wireSeq](const SentAttempt& sent) { return sent.wireSeq == wireSeq; });
        if (nowMs >= attempt->sentAtMs) {
            const float sampleRtt = static_cast<float>(nowMs - attempt->sentAtMs);
            smoothedRttMs_ = smoothedRttMs_ * 0.85f + sampleRtt * 0.15f;
        }
        forgetAttempts(it->second);
        outboundReliable_.erase(it);
    };
    acknowledge(ack);
    while (ackBits != 0) {
        --ack;
        if ((ackBits & 1u) != 0) acknowledge(ack);
        ackBits >>= 1;
    }
}

void PeerReliabilityChannel::expireBulkAssemblies(uint64_t nowMs) {
    std::erase_if(bulkAssemblies_, [nowMs](const auto& item) {
        const auto last = item.second.lastProgressMs;
        return nowMs >= last && nowMs - last >= kBulkAssemblyTimeoutMs;
    });
}

PeerReliabilityChannel::ChunkResult PeerReliabilityChannel::ingestBulkChunk(
    const BulkChunkMsg& chunk, uint64_t nowMs, ReceiveResult& result) {
    const size_t total = chunk.totalBytes;
    if (total > kMaxPendingBulkBytes || chunk.chunkIndex >= chunk.chunkCount) return ChunkResult::Rejected;
    const size_t count = std::max<size_t>(1, (total + kMaxChunkPayload - 1) / kMaxChunkPayload);
    if (chunk.chunkCount != count) return ChunkResult::Rejected;
    const size_t offset = chunk.chunkIndex * kMaxChunkPayload;
    if (chunk.data.size() != std::min(kMaxChunkPayload, total - offset)) return ChunkResult::Rejected;
    if (completedBulkIds_.contains(chunk.transferId)) {
        result.duplicate = true;
        return ChunkResult::Accepted;
    }

    auto it = bulkAssemblies_.find(chunk.transferId);
    if (it == bulkAssemblies_.end()) {
        if (bulkAssemblies_.size() >= kMaxConcurrentBulkTransfers) return ChunkResult::Rejected;
        size_t pending = 0;
        for (const auto& item : bulkAssemblies_) pending += item.second.data.size();
        if (total > kMaxPendingBulkBytes - pending) return ChunkResult::Rejected;

        BulkAssembly assembly{};
        assembly.innerMessageType = chunk.innerMessageType;
        assembly.chunkCount = chunk.chunkCount;
        assembly.totalCrc32 = chunk.totalCrc32;
        assembly.receivedMask.resize(count);
        assembly.data.resize(total);
        it = bulkAssemblies_.emplace(chunk.transferId, std::move(assembly)).first;
    }

    auto& assembly = it->second;
    if (assembly.data.size() != total || assembly.totalCrc32 != chunk.totalCrc32 ||
        assembly.innerMessageType != chunk.innerMessageType) return ChunkResult::Rejected;
    if (assembly.receivedMask[chunk.chunkIndex]) {
        result.duplicate = true;
        return ChunkResult::Accepted;
    }

    std::copy(chunk.data.begin(), chunk.data.end(), assembly.data.begin() + static_cast<std::ptrdiff_t>(offset));
    assembly.receivedMask[chunk.chunkIndex] = true;
    assembly.lastProgressMs = nowMs;
    if (++assembly.receivedCount != assembly.chunkCount) return ChunkResult::Accepted;

    auto full = std::move(assembly.data);
    bulkAssemblies_.erase(it);
    if (crc32(full) != chunk.totalCrc32) return ChunkResult::ChecksumMismatch;
    completedBulkIds_.insert(chunk.transferId);
    completedBulkOrder_.push_back(chunk.transferId);
    if (completedBulkOrder_.size() > kMaxCompletedBulkIds) {
        completedBulkIds_.erase(completedBulkOrder_.front());
        completedBulkOrder_.pop_front();
    }
    result.completedBulk.push_back({chunk.transferId, chunk.innerMessageType, std::move(full)});
    return ChunkResult::Accepted;
}

PeerReliabilityChannel::ReceiveResult PeerReliabilityChannel::onReceive(std::span<const std::byte> datagram, uint64_t nowMs) {
    ReceiveResult res{};
    BinaryReader r(datagram);
    if (datagram.size() > kMaxDatagramBytes || !decodeHeader(r, res.header) ||
        r.remaining() != res.header.payloadSize) {
        ++packetsDropped_;
        return res;
    }

    const auto& h = res.header;
    const bool ackOnly = (h.flags & kFlagAckOnly) != 0;
    // A restarted peer may have lost the session ID before we observed its disconnect.
    const bool freshNonce = h.connectionNonce != 0 && h.connectionNonce != remoteConnectionNonce_;
    const bool preSession = h.sessionId == 0 && (allowPreSessionHandshake_ || freshNonce);
    if ((h.peerConnectionNonce != 0 && localConnectionNonce_ != 0 && h.peerConnectionNonce != localConnectionNonce_) ||
        retiredRemoteNonces_.contains(h.connectionNonce) ||
        (sessionId_ != 0 && h.sessionId != sessionId_ && !preSession) ||
        (ackOnly && h.payloadSize != 0)) {
        ++packetsDropped_;
        return res;
    }

    onRemoteNonceObserved(res.header.connectionNonce);
    expireBulkAssemblies(nowMs);
    res.valid = true;
    ++packetsReceived_;

    // Process remote acks for our outbound reliable queue.
    processAck(res.header.ack, res.header.ackBits, nowMs);
    if (ackOnly) {
        ackState_.recordReceived(h.seq);
        return res;
    }

    const auto payloadSpan = datagram.subspan(PacketHeader::kEncodedSize, res.header.payloadSize);

    switch (res.header.channel) {
    case Channel::State: {
        ackState_.recordReceived(res.header.seq);
        if (hasStateSeq_ && seqGreaterThan(lastStateSeqReceived_, res.header.seq) &&
            lastStateSeqReceived_ - res.header.seq > 32u) {
            res.staleState = true;
            return res;
        }
        if (!hasStateSeq_ || seqGreaterThan(res.header.seq, lastStateSeqReceived_)) {
            lastStateSeqReceived_ = res.header.seq;
            hasStateSeq_ = true;
        }
        res.statePayload.assign(payloadSpan.begin(), payloadSpan.end());
        break;
    }
    case Channel::Events: {
        BinaryReader er(payloadSpan);
        uint32_t orderSeq = 0;
        if (!er.readU32(orderSeq)) {
            ++packetsDropped_;
            res.valid = false;
            return res;
        }
        const bool old = seqGreaterThan(expectedEventOrderSeq_, orderSeq);
        // Leave out-of-window events unacknowledged so a fresh resend can deliver them later.
        if (!old && orderSeq - expectedEventOrderSeq_ > kMaxEventReorderLookahead) {
            ++packetsDropped_;
            res.valid = false;
            return res;
        }
        recordReliableReceived(res.header.seq, nowMs);
        if (old) {
            res.duplicate = true;
            return res;
        }
        const auto eventBody = payloadSpan.subspan(4);
        if (orderSeq == expectedEventOrderSeq_) {
            DeliveredEvent ev{};
            ev.seq = orderSeq;
            ev.payload.assign(eventBody.begin(), eventBody.end());
            res.orderedEvents.push_back(std::move(ev));
            ++expectedEventOrderSeq_;

            while (true) {
                auto it = inboundEventReorder_.find(expectedEventOrderSeq_);
                if (it == inboundEventReorder_.end()) break;
                DeliveredEvent next{};
                next.seq = it->first;
                next.payload = std::move(it->second);
                inboundEventReorder_.erase(it);
                res.orderedEvents.push_back(std::move(next));
                ++expectedEventOrderSeq_;
            }
        } else {
            if (inboundEventReorder_.find(orderSeq) == inboundEventReorder_.end()) {
                inboundEventReorder_.emplace(orderSeq, std::vector<std::byte>(eventBody.begin(), eventBody.end()));
            } else {
                res.duplicate = true;
            }
        }
        break;
    }
    case Channel::Bulk: {
        BinaryReader br(payloadSpan);
        BulkChunkMsg chunk{};
        const auto status = decodeMessage(br, chunk) && br.remaining() == 0
            ? ingestBulkChunk(chunk, nowMs, res) : ChunkResult::Rejected;
        if (status != ChunkResult::Accepted) {
            ++packetsDropped_;
            // A transfer CRC failure does not invalidate the framing of its final datagram.
            res.valid = status == ChunkResult::ChecksumMismatch;
            return res;
        }
        recordReliableReceived(res.header.seq, nowMs);
        break;
    }
    }

    return res;
}

} // namespace ddcoop
