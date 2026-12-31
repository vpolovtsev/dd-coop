#include "runtime.hpp"

#include <chrono>

namespace ddcoop::platform::steam_detail {

void Runtime::refreshMembersCache() const {
    cachedMembers_.clear();
    membersCacheDirty_ = false;
    membersRefreshedAt_ = now();
    if (!lobby) return;
    const int count = api.count(api.matchmaking, lobby);
    for (int i = 0; i < count; ++i) {
        if (const auto id = api.member(api.matchmaking, lobby, i)) {
            cachedMembers_.insert(id);
        }
    }
}

bool Runtime::allowed(PeerId peer) const {
    if (!lobby || !peer || local == peer) return false;
    const auto ts = now();
    const bool queueDirty = queue.consumeMembersDirty();
    const bool expired = queueDirty || membersCacheDirty_ || cachedMembers_.empty() ||
                         (ts - membersRefreshedAt_) >= std::chrono::milliseconds(500);
    if (expired) {
        refreshMembersCache();
    }
    if (cachedMembers_.contains(local) && cachedMembers_.contains(peer)) return true;
    // Allow fast refresh if a peer just appeared or mock mutated membership without LobbyChatUpdate.
    if (!expired && (ts - membersRefreshedAt_) >= std::chrono::milliseconds(100)) {
        refreshMembersCache();
        return cachedMembers_.contains(local) && cachedMembers_.contains(peer);
    }
    return false;
}

void Runtime::accept(PeerId peer) {
    if (!allowed(peer)) return;
    // AcceptSessionWithUser can return false simply because there is no
    // pending session yet. An early explicit accept must not force fallback.
    if (usingMessages ? messages->accept(peer) : api.accept(api.networking, peer))
        sessions.insert(peer);
}

void Runtime::close(PeerId peer) {
    if (usingMessages) messages->close(peer);
    else api.close(api.networking, peer);
    sessions.erase(peer);
}

void Runtime::sessionFailed(PeerId peer) {
    // Steam may have removed the peer from the roster before dispatching
    // the failure. Only process known sessions or current lobby peers.
    if (!sessions.contains(peer) && !allowed(peer)) return;
    auto& link = links[peer];
    ++link.sessionFailures;
    ++link.stats.packetsDropped;
    close(peer);
}

FallbackReason Runtime::updateRelayStatus() {
    if (!lobby || !usingMessages) return FallbackReason::None;
    const auto reason = messages->localFailure(lastRelayStatus);
    relayDegraded_ = reason != FallbackReason::None;
    return reason;
}

ReadResult Runtime::read(Datagram& packet) {
    if (usingMessages) return messages->read(packet);
    // A truncated oversized Steam packet must never look like a valid datagram.
    std::array<std::byte, kMaxDatagramBytes + 1> buffer;
    uint32_t size{};
    if (!api.read(api.networking, buffer.data(), static_cast<uint32_t>(buffer.size()),
                  &size, &packet.peer, channel)) return ReadResult::Empty;
    if (size && size <= kMaxDatagramBytes) packet.payload.assign(buffer.data(), buffer.data() + size);
    return ReadResult::Packet;
}

Transport::Transport(Lobby& lobby) : runtime_(*lobby.runtime_) {}
bool Transport::isValid() const noexcept { return runtime_.active(); }
void Transport::shutdown() { runtime_.shutdown(); }
PeerId Transport::localPeerId() const { return isValid() ? runtime_.local : 0; }

bool Transport::send(PeerId peer, std::span<const std::byte> datagram) {
    if (!isValid()) return false;
    auto& r = runtime_;
    if (!r.lobby) {
        r.checkTimeout();
        if (r.cancelled) r.drain();
        return false;
    }
    if (datagram.empty() || datagram.size() > kMaxDatagramBytes || !r.allowed(peer)) return false;
    r.updateRelayStatus();
    constexpr int unreliable = 0;
    const bool sent = r.usingMessages ? r.messages->send(peer, datagram) :
        r.api.send(r.api.networking, peer, datagram.data(),
                   static_cast<uint32_t>(datagram.size()), unreliable, channel);
    auto& link = r.links[peer].stats;
    if (sent) {
        r.sessions.insert(peer);
        ++link.packetsSent;
        link.bytesSent += datagram.size();
    } else {
        ++link.packetsDropped;
    }
    return sent;
}

size_t Transport::poll(std::span<Datagram> out) {
    using namespace std::chrono;
    if (!isValid()) return 0;
    auto& r = runtime_;
    r.drain();
    if (!r.lobby) return 0;
    size_t count = 0;
    // Bound work even when the channel contains a stream of rejected packets.
    size_t discardBudget = 64;
    while (count < out.size() && discardBudget) {
        Datagram packet;
        if (r.read(packet) != ReadResult::Packet) break;
        if (!r.allowed(packet.peer)) {
            --discardBudget;
            continue;
        }
        auto& link = r.links[packet.peer].stats;
        if (packet.payload.empty()) {
            ++link.packetsDropped;
            --discardBudget;
            continue;
        }
        r.sessions.insert(packet.peer);
        ++link.packetsReceived;
        link.bytesReceived += packet.payload.size();
        packet.receivedAtMs = static_cast<uint64_t>(
            duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
        out[count++] = std::move(packet);
    }
    return count;
}

void Transport::accept(PeerId peer) {
    if (!isValid() || !runtime_.lobby) return;
    runtime_.updateRelayStatus();
    runtime_.accept(peer);
}

void Transport::close(PeerId peer) {
    if (!isValid()) return;
    if (runtime_.sessions.contains(peer) || runtime_.allowed(peer)) runtime_.close(peer);
}

uint64_t Transport::sessionFailureCount(PeerId peer) const {
    if (!isValid()) return 0;
    const auto it = runtime_.links.find(peer);
    return it == runtime_.links.end() ? 0 : it->second.sessionFailures;
}

LinkStats Transport::stats(PeerId peer) const {
    if (!isValid()) return {};
    const auto& r = runtime_;
    LinkStats result;
    if (auto it = r.links.find(peer); it != r.links.end()) result = it->second.stats;
    if (!r.sessions.contains(peer) || !r.allowed(peer)) return result;
    if (r.usingMessages) {
        r.messages->stats(peer, result);
    } else {
        P2PState state{};
        result.connected = r.api.state(r.api.networking, peer, &state) && state.active && !state.error;
    }
    return result;
}

} // namespace ddcoop::platform::steam_detail
