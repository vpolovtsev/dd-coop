#include "ddcoop/session_runner.hpp"
#include "ddcoop/serialization.hpp"

#include <algorithm>
#include <cmath>

namespace ddcoop {
namespace {

constexpr PlayerId kHost = 1;

uint64_t frameAtDouble(double elapsedMs, uint32_t rate) noexcept {
    if (elapsedMs <= 0.0 || rate == 0u || !std::isfinite(elapsedMs)) return 0ULL;
    const double frames = (elapsedMs * static_cast<double>(rate)) / 1000.0;
    return static_cast<uint64_t>(std::floor(frames + 1e-9));
}

template<class T>
bool decode(BinaryReader& reader, T& msg) {
    return decodeMessage(reader, msg) && reader.remaining() == 0;
}

bool seated(const PartyLayout& layout, NetId id) {
    return id.valid() && std::ranges::any_of(layout.slots, [id](const auto& slot) { return slot.netId == id; });
}

bool isFinite(Vec3 v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool validEnemyId(NetId id) {
    return id.kind == ActorKind::Enemy && id.valid();
}

bool validEnemySnapshot(const EnemySnapshotMsg& snap) {
    const auto& q = snap.rotation;
    return validEnemyId(snap.enemyNetId) && isFinite(snap.position) && isFinite(snap.velocity) &&
           std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w) &&
           std::isfinite(snap.hp) && std::isfinite(snap.maxHp);
}

void mergeCapturedProfile(CharacterProfileMsg& base, CharacterProfileMsg captured) {
    if (captured.level > 0) base.level = captured.level;
    if (captured.vocationId > 0) base.vocationId = captured.vocationId;
    if (captured.revision > 0) base.revision = captured.revision;
    if (!captured.displayName.empty()) base.displayName = truncateUtf8(captured.displayName, 64);
    const auto copyBounded = [](auto& dest, const auto& src, size_t limit) {
        if (!src.empty()) dest.assign(src.begin(), src.begin() + std::min(src.size(), limit));
    };
    copyBounded(base.equipIds, captured.equipIds, 64);
    copyBounded(base.skillIds, captured.skillIds, 64);
    copyBounded(base.appearanceBlob, captured.appearanceBlob, 16384);
}

} // namespace

CoopSessionRunner::CoopSessionRunner(ITransport& transport, IGameAdapter& adapter, SessionRunnerConfig cfg)
    : transport_(transport), adapter_(adapter), cfg_(std::move(cfg)), session_(cfg_.sessionCfg),
      connectionNonce_(std::max(1u, cfg_.connectionNonce)) {}

uint64_t CoopSessionRunner::nextToken() {
    if (cfg_.tokenGenerator) return cfg_.tokenGenerator();
    return generateReconnectToken((startMs_ ^ transport_.localPeerId() ^
                                   (static_cast<uint64_t>(connectionNonce_) << 32)) + ++tokenCounter_);
}

void CoopSessionRunner::error(std::string message) {
    if (counters_.errors.size() < 64) counters_.errors.push_back(std::move(message));
}

bool CoopSessionRunner::isRunning() const noexcept {
    return session_.state() != SessionState::Solo;
}

SessionRunnerStatus CoopSessionRunner::status() const {
    auto result = counters_;
    result.state = session_.state();
    result.epoch = session_.epoch();
    result.sessionId = session_.sessionId();
    result.localPlayerId = session_.localPlayerId();
    result.isHost = session_.isHost();
    if (!session_.localSlots().bindings.empty()) result.activeHumanCount = session_.layout().activeHumanCount;
    for (size_t i = 0; i < kMaxPartySize; ++i) result.slotRoles[i] = session_.layout().slots[i].role;
    result.localMainPawnMode = session_.localSlots().localMainPawnMode;
    result.usesExtraPuppetX = session_.localSlots().usesExtraPuppetX;
    result.hostSpeaksIn3P = cfg_.hostSpeaksIn3P;
    result.saveSanitizerPhase = sanitizer_.phase();
    result.riftUploadsBlocked = sanitizer_.riftUploadsBlocked() || counters_.riftUploadsBlocked;
    result.connectedPeers = static_cast<uint32_t>(channels_.size());
    result.spawnedPuppets = static_cast<uint32_t>(puppets_.size());
    return result;
}

bool CoopSessionRunner::start(uint64_t nowMs, bool backupVerified, const CanonicalPartySnapshot& baseline) {
    if (!backupVerified || !adapter_.isBuildVerified() || isRunning()) return false;
    if (!cfg_.isHost && cfg_.hostPeerId == kInvalidPeerId) return false;
    if (!cfg_.dirtyMarkerPath.empty() && !sanitizer_.setDirtyMarkerPath(cfg_.dirtyMarkerPath)) return false;
    if (cfg_.build.game == GameId::Unknown) cfg_.build = adapter_.build();

    counters_ = {};
    nowMs_ = startMs_ = lastPingMs_ = nowMs;
    lastPongClientTimeMs_ = 0;
    simTick_ = tickOffset_ = 0;
    startHighResMs_ = nowHighResMs_ = static_cast<double>(nowMs);
    lastElapsedHighResMs_ = 0.0;
    lastPingHighResMs_ = 0.0;
    renderClockOriginMs_ = 0.0;
    renderClockNowMs_ = 0.0;
    baseTicks_ = 0.0;
    fractionalTick_ = 0.0;
    clockOffsetTicks_ = 0.0;
    clockOffsetTargetTicks_ = 0.0;
    rttEmaMs_ = 0.0;
    hasRttSample_ = false;
    highResClockActive_ = false;
    hasLastElapsedHighRes_ = false;
    hasHighResPing_ = false;
    hasRenderClock_ = false;
    renderClockUpdated_ = false;
    lastSnapshotFrame_ = lastEnemyFrame_ = 0;
    const uint64_t dupSeed = generateReconnectToken(
        startMs_ ^ transport_.localPeerId() ^ (static_cast<uint64_t>(connectionNonce_) << 32));
    nextLocalDupEventId_ = ((dupSeed & 0x7FFFFFFFULL) << 32) | 1ULL;
    session_.beginArming();
    const auto fail = [this](const char* reason) {
        error(reason);
        restore();
        return false;
    };
    if (!session_.onBackupVerified(true) || !sanitizer_.enterCoopSession(baseline)) {
        if (sanitizer_.riftUploadsBlocked()) adapter_.setRiftUploadsBlocked(true);
        return fail("Could not arm save guard");
    }
    if (!adapter_.setRiftUploadsBlocked(true)) return fail("Could not block Rift uploads");
    counters_.riftUploadsBlocked = true;
    if (!adapter_.setSaveMode(SaveMode::CoopIndividualSanitized)) return fail("Could not enable sanitized saves");

    if (!cfg_.isHost) {
        if (!session_.enterLobby(0, 0, false)) return fail("Could not enter guest lobby");
        session_.beginHandshake();
        session_.recordHostPacketReceived(nowMs);
        transport_.accept(cfg_.hostPeerId);
        auto& ch = channels_[cfg_.hostPeerId];
        ch.setConnectionNonce(connectionNonce_);
        ch.setAllowPreSessionHandshake(true);
        ingress_.bindPeer(cfg_.hostPeerId, kHost);
        send(cfg_.hostPeerId, HelloMsg{cfg_.build, cfg_.playerName, "dd-coop", cfg_.reconnectToken});
        return true;
    }

    const SessionId id = nextToken();
    const uint64_t seed = nextToken();
    if (!id || !seed || !session_.enterLobby(id, kHost, true)) return fail("Could not create host lobby");
    progression_.reset(seed);
    RosterMember host{};
    host.playerId = kHost;
    host.peerId = transport_.localPeerId();
    host.displayName = cfg_.playerName;
    host.pawnName = cfg_.pawnName;
    host.isHost = host.profileReady = host.stageReady = true;
    if (!session_.addMember(host)) return fail("Could not seat host");
    registerLocalProfiles();
    session_.beginHandshake();
    session_.onHandshakeComplete();
    session_.onProfilesExchanged();
    if (!session_.activate()) return fail("Could not activate host");
    reconcile();
    return true;
}

void CoopSessionRunner::stop(uint64_t nowMs) {
    if (!isRunning()) return;
    nowMs_ = nowMs;
    if (session_.localPlayerId() != kInvalidPlayerId) {
        broadcast(LeaveNoticeMsg{session_.localPlayerId(), static_cast<uint8_t>(cfg_.isHost ? 2 : 0)});
    }
    restore();
}

void CoopSessionRunner::restore() {
    session_.beginDraining();
    session_.beginRestoring();
    for (const auto& entry : puppets_) adapter_.despawnPuppet(entry.second.handle);
    puppets_.clear();
    if (!adapter_.parkMainPawn(false)) error("Could not restore Main Pawn");
    pawnMode_.reset();
    if (!adapter_.setSaveMode(SaveMode::VanillaSinglePlayer)) error("Could not restore vanilla saves");
    const bool exitedClean = sanitizer_.exitCoopSession();
    if (!exitedClean) {
        error("Save guard did not exit cleanly");
    } else if (adapter_.setRiftUploadsBlocked(false)) {
        counters_.riftUploadsBlocked = false;
    } else {
        error("Could not release Rift upload block");
    }
    for (const auto& entry : channels_) transport_.close(entry.first);
    channels_.clear();
    stagingSinceMs_.clear();
    retired_.clear();
    departed_.clear();
    ingress_.clear();
    characters_.clear();
    pawnVoices_.clear();
    enemies_.clear();
    emittedKillEvents_.clear();
    pendingRetryKills_.clear();
    retryKillContext_.clear();
    lastEnemyFrame_ = 0;
    voice_.reset();
    lastWorldState_.reset();
    seenHostPickupIntents_.clear();
    seenHostPickupOrder_.clear();
    seenHostRewardIntents_.clear();
    seenHostRewardOrder_.clear();
    progression_.clearChestDedupWindow();
    if (cfg_.isHost) {
        progression_.reset(0);
        questStages_.clear();
    }
    rttEmaMs_ = 0.0;
    hasRttSample_ = false;
    lastPongClientTimeMs_ = 0;
    simTick_ = tickOffset_ = 0;
    startHighResMs_ = nowHighResMs_ = 0.0;
    lastElapsedHighResMs_ = 0.0;
    lastPingHighResMs_ = 0.0;
    renderClockOriginMs_ = 0.0;
    renderClockNowMs_ = 0.0;
    baseTicks_ = 0.0;
    fractionalTick_ = 0.0;
    clockOffsetTicks_ = 0.0;
    clockOffsetTargetTicks_ = 0.0;
    highResClockActive_ = false;
    hasLastElapsedHighRes_ = false;
    hasHighResPing_ = false;
    hasRenderClock_ = false;
    renderClockUpdated_ = false;
    nextPlayerId_ = 2;
    nextAttack_ = nextUtterance_ = 1;
    nextLocalDupEventId_ = 1;
    if (++connectionNonce_ == 0) ++connectionNonce_;
    session_.completeRestoreToSolo();
}

bool CoopSessionRunner::notifyLocalSaveBegin(const PartySaveView& view, std::string& message) {
    return sanitizer_.beginVanillaSaveWrite(view, message);
}

bool CoopSessionRunner::notifyLocalSaveEnd(bool writeSucceeded) {
    return sanitizer_.endVanillaSaveWrite(writeSucceeded);
}

SaveSanitizerPhase CoopSessionRunner::saveSanitizerPhase() const {
    return sanitizer_.phase();
}

bool CoopSessionRunner::transmit(PeerId peer, const std::vector<std::byte>& packet) {
    if (packet.empty() || !transport_.send(peer, packet)) return false;
    ++counters_.packetsSent;
    return true;
}

template<class T>
void CoopSessionRunner::send(PeerId peer, const T& msg, Channel channel) {
    auto& ch = channels_.at(peer);
    BinaryWriter writer;
    encodeMessage(writer, msg);
    switch (channel) {
    case Channel::Events:
        transmit(peer, ch.enqueueEvent(writer.view(), nowMs_));
        break;
    case Channel::State:
        if (transmit(peer, ch.packState(writer.view()))) ++counters_.snapshotsSent;
        break;
    case Channel::Bulk: {
        BinaryReader reader(writer.view());
        uint16_t type{};
        if (reader.readU16(type)) {
            for (const auto& packet : ch.enqueueBulk(type, writer.view(), nowMs_)) transmit(peer, packet);
        }
        break;
    }
    }
}

template<class T>
void CoopSessionRunner::broadcast(const T& msg, Channel channel, PeerId except) {
    for (const auto& entry : channels_) {
        if (entry.first != except) send(entry.first, msg, channel);
    }
}

void CoopSessionRunner::registerLocalProfiles() {
    const auto id = session_.localPlayerId();
    for (const auto kind : {ActorKind::Arisen, ActorKind::MainPawn}) {
        auto& character = characters_[{id, kind}];
        character.playerId = id;
        character.kind = kind;
        if (character.displayName.empty()) {
            character.displayName = kind == ActorKind::Arisen ? cfg_.playerName : cfg_.pawnName;
        }
        mergeCapturedProfile(character, adapter_.captureLocalProfile(kind));
    }
    auto& pawn = pawnVoices_[id];
    pawn.ownerPlayerId = id;
    pawn.pawnName = cfg_.pawnName;
    pawn.voiceTypeId = cfg_.pawnVoiceTypeId;
    pawn.pitchQ8 = cfg_.pawnPitchQ8;
    updateProfile(id);
}

bool CoopSessionRunner::refreshLocalProfiles() {
    if (session_.state() != SessionState::Active) return false;
    registerLocalProfiles();
    for (const auto kind : {ActorKind::Arisen, ActorKind::MainPawn}) {
        broadcast(characters_.at({session_.localPlayerId(), kind}), Channel::Bulk);
    }
    return true;
}

void CoopSessionRunner::sendProfiles(PeerId peer) {
    const auto recipient = ingress_.playerForPeer(peer);
    for (const auto& [id, profile] : characters_) {
        if (id.ownerPlayerId != recipient && (cfg_.isHost || id.ownerPlayerId == session_.localPlayerId())) {
            send(peer, profile, Channel::Bulk);
        }
    }
    for (const auto& [id, profile] : pawnVoices_) {
        if (id != recipient && (cfg_.isHost || id == session_.localPlayerId())) send(peer, profile, Channel::Bulk);
    }
    if (cfg_.isHost && lastWorldState_) {
        send(peer, *lastWorldState_, Channel::Events);
    }
}

void CoopSessionRunner::updateProfile(PlayerId id) {
    const auto character = characters_.find({id, ActorKind::Arisen});
    const auto pawn = pawnVoices_.find(id);
    if (character == characters_.end() || pawn == pawnVoices_.end()) return;
    const auto& name = character->second.displayName;
    const auto& p = pawn->second;
    voice_.registerProfile({id, name, p.pawnName, p.voiceTypeId, p.pitchQ8, p.inclinationPrimary,
                            p.inclinationSecondary, p.knowledgeVersion, p.knowledgeBits});
    if (auto* member = session_.findMemberMutable(id)) {
        member->displayName = name;
        member->pawnName = p.pawnName;
        member->profileReady = true;
    }
}

void CoopSessionRunner::clearProfiles(PlayerId id) {
    voice_.removeProfile(id);
    characters_.erase({id, ActorKind::Arisen});
    characters_.erase({id, ActorKind::MainPawn});
    pawnVoices_.erase(id);
}

void CoopSessionRunner::forgetPlayer(PlayerId id) {
    enemies_.clearPlayerAttacks(id);
    voice_.clearPlayerUtterances(id);
    progression_.clearPlayerDupHistory(id);
    stagingSinceMs_.erase(id);
    clearProfiles(id);
}

void CoopSessionRunner::retireChannel(PeerId peer, bool closeTransport) {
    if (const auto id = ingress_.playerForPeer(peer); id != kInvalidPlayerId) {
        stagingSinceMs_.erase(id);
    }
    retired_.emplace_back(peer, channels_.at(peer).remoteConnectionNonce());
    if (retired_.size() > 32) retired_.pop_front();
    ingress_.unbindPeer(peer);
    channels_.erase(peer);
    if (closeTransport) transport_.close(peer);
}

void CoopSessionRunner::disconnect(PeerId peer, bool voluntary) {
    const auto id = ingress_.playerForPeer(peer);
    if (id == kInvalidPlayerId) return;
    if (const auto* member = session_.findMember(id)) {
        if (voluntary) {
            // A voluntary leave releases the slot immediately, but the token can reclaim join order.
            if (departed_.size() == kMaxPartySize) departed_.erase(departed_.begin());
            departed_.push_back(*member);
            departed_.back().disconnectedAtMs = nowMs_;
            session_.removeMember(id);
            forgetPlayer(id);
        } else if (member->connected) {
            session_.markDisconnected(id, nowMs_);
        }
    }
    retireChannel(peer, true);
}

bool CoopSessionRunner::acceptHandshake(const Datagram& datagram) {
    const PeerId peer = datagram.peer;
    // Keep an existing ordered stream intact until a fresh first event proves ownership.
    PeerReliabilityChannel candidate;
    candidate.setAllowPreSessionHandshake(true);
    candidate.setConnectionNonce(connectionNonce_);
    const auto packet = candidate.onReceive(datagram.payload, nowMs_);
    if (!packet.valid || packet.orderedEvents.size() != 1 ||
        std::ranges::find(retired_, std::pair{peer, candidate.remoteConnectionNonce()}) != retired_.end()) {
        return false;
    }

    BinaryReader reader(packet.orderedEvents.front().payload);
    MessageType type{};
    if (!readMessageType(reader, type) || !ingress_.validateSender(peer, false, type)) return false;
    const auto reject = [&](const char* reason) {
        BinaryWriter writer;
        encodeMessage(writer, RejectMsg{1, reason});
        transport_.accept(peer);
        transmit(peer, candidate.enqueueEvent(writer.view(), nowMs_));
        return false;
    };

    HelloMsg hello{};
    PlayerId requested{};
    if (type == MessageType::Hello) {
        if (!decode(reader, hello)) return false;
        if (hello.build != cfg_.build) return reject("Game build mismatch");
    } else if (type == MessageType::ReconnectRequest) {
        ReconnectRequestMsg request{};
        if (!decode(reader, request) || !request.playerId || !request.reconnectToken ||
            request.sessionId != session_.sessionId()) return reject("Invalid reconnect request");
        requested = request.playerId;
        hello.reconnectToken = request.reconnectToken;
    } else {
        return false;
    }

    const uint64_t token = hello.reconnectToken;
    const auto matches = [token, requested](const RosterMember& m) {
        return !m.isHost && token && m.reconnectToken == token && (!requested || requested == m.playerId);
    };
    const auto bound = ingress_.playerForPeer(peer);
    const auto existing = std::ranges::find_if(session_.roster(), matches);
    if (bound && (existing == session_.roster().end() || existing->playerId != bound)) {
        return reject("Peer already seated");
    }
    PlayerId id{};
    if (existing != session_.roster().end()) {
        id = existing->playerId;
        const auto oldPeer = ingress_.peerForPlayer(id);
        if (!session_.tryReconnect(id, token, peer, nowMs_)) return reject("Expired reconnect token");
        if (oldPeer) retireChannel(oldPeer, oldPeer != peer);
        auto* member = session_.findMemberMutable(id);
        member->profileReady = member->stageReady = false;
        clearProfiles(id);
    } else {
        RosterMember member{};
        const auto departed = std::ranges::find_if(departed_, matches);
        const bool reclaimDeparted =
            token && departed != departed_.end() &&
            nowMs_ - departed->disconnectedAtMs < cfg_.sessionCfg.reconnectHoldMs;
        if (reclaimDeparted) {
            member.playerId = departed->playerId;
            member.joinOrder = departed->joinOrder;
            member.reconnectToken = token;
        } else {
            // M5: Unknown or expired token (e.g., host restarted or >60s hold elapsed) seats fresh
            // instead of permanently locking out the guest until game restart.
            member.playerId = nextPlayerId_++;
            member.reconnectToken = nextToken();
            const auto collision = [&](const RosterMember& m) { return m.reconnectToken == member.reconnectToken; };
            if (!member.reconnectToken || std::ranges::any_of(session_.roster(), collision) ||
                std::ranges::any_of(departed_, collision)) return reject("Token generation failed");
        }
        member.peerId = peer;
        member.displayName = hello.playerName;
        member.lastPacketMs = std::max<uint64_t>(1, nowMs_);
        if (!session_.addMember(member)) return reject("Party full");
        if (reclaimDeparted) departed_.erase(departed);
        id = member.playerId;
    }

    transport_.accept(peer);
    ingress_.bindPeer(peer, id);
    stagingSinceMs_[id] = nowMs_;
    candidate.setSessionContext(session_.sessionId(), session_.epoch());
    candidate.setAllowPreSessionHandshake(false);
    channels_.emplace(peer, std::move(candidate));
    send(peer, WelcomeMsg{session_.sessionId(), id, session_.findMember(id)->reconnectToken,
                          progression_.sessionSeed(), session_.epoch(), simTick_});
    sendProfiles(peer);
    return true;
}

bool CoopSessionRunner::receive(const Datagram& datagram) {
    const PeerId peer = datagram.peer;
    PacketHeader header{};
    BinaryReader reader(datagram.payload);
    if (!peer || datagram.payload.size() > kMaxDatagramBytes || !decodeHeader(reader, header) ||
        reader.remaining() != header.payloadSize || !header.connectionNonce || header.flags > kFlagAckOnly) return false;

    const auto link = channels_.find(peer);
    if (std::ranges::find(retired_, std::pair{peer, header.connectionNonce}) != retired_.end()) {
        ++counters_.retiredLatePackets;
        return true;
    }
    if (cfg_.isHost && (link == channels_.end() || header.connectionNonce != link->second.remoteConnectionNonce())) {
        if (header.channel != Channel::Events || (header.sessionId && header.sessionId != session_.sessionId())) {
            return false;
        }
        return acceptHandshake(datagram);
    }
    if (link == channels_.end()) return false;
    auto& ch = link->second;
    if (ch.remoteConnectionNonce() && header.connectionNonce != ch.remoteConnectionNonce()) return false;
    if (cfg_.isHost && !header.sessionId) {
        // A lost Welcome can cause the original Hello to be retransmitted.
        uint32_t order{};
        MessageType first{};
        if (header.channel != Channel::Events || !reader.readU32(order) || order != 1 ||
            !readMessageType(reader, first) || (first != MessageType::Hello && first != MessageType::ReconnectRequest)) {
            return false;
        }
        ch.setAllowPreSessionHandshake(true);
    }
    if (!cfg_.isHost && !session_.sessionId()) {
        if (header.peerConnectionNonce != connectionNonce_) return false;
        // Leave reordered traffic unacknowledged until Welcome establishes the session.
        if (header.channel != Channel::Events) return true;
        uint32_t order{};
        MessageType first{};
        if (!reader.readU32(order) || !readMessageType(reader, first)) return false;
        if (order != 1) return true;
        if (first != MessageType::Welcome && first != MessageType::Reject) return false;
    }
    auto packet = ch.onReceive(datagram.payload, nowMs_);
    ch.setAllowPreSessionHandshake(false);
    if (!packet.valid) return false;
    if (cfg_.isHost) session_.recordPacketReceived(ingress_.playerForPeer(peer), std::max<uint64_t>(1, nowMs_));
    else session_.recordHostPacketReceived(nowMs_);

    if (!packet.statePayload.empty() && header.epoch == session_.epoch()) {
        if (session_.state() != SessionState::Active) return true;
        return dispatch(peer, packet.statePayload, Channel::State);
    }
    for (const auto& bulk : packet.completedBulk) {
        if (!dispatch(peer, bulk.data, Channel::Bulk, bulk.innerMessageType)) return false;
    }
    for (const auto& event : packet.orderedEvents) {
        if (!dispatch(peer, event.payload, Channel::Events)) ++counters_.rejectedSpoofs;
        if (!channels_.contains(peer)) break;
    }
    return true;
}

bool CoopSessionRunner::dispatch(PeerId peer, std::span<const std::byte> payload, Channel channel, uint16_t innerType) {
    BinaryReader reader(payload);
    MessageType type{};
    if (!readMessageType(reader, type)) return false;
    const bool profile = type == MessageType::CharacterProfile || type == MessageType::PawnVoiceProfile;
    const bool snapshot = type == MessageType::ActorSnapshot || type == MessageType::EnemySnapshot;
    if (profile != (channel == Channel::Bulk) || snapshot != (channel == Channel::State) ||
        (profile && innerType != static_cast<uint16_t>(type))) return false;
    const bool fromHost = !cfg_.isHost && peer == cfg_.hostPeerId;
    const auto allowed = [&](PlayerId claimed = kInvalidPlayerId) {
        return ingress_.validateSender(peer, fromHost, type, claimed);
    };
    const auto actorAllowed = [&](NetId id) {
        return allowed(id.ownerPlayerId) && seated(session_.layout(), id) && id.ownerPlayerId != session_.localPlayerId();
    };
    const auto nonce = channels_.at(peer).remoteConnectionNonce();

    switch (type) {
    case MessageType::Welcome: {
        WelcomeMsg msg{};
        if (!allowed() || !decode(reader, msg) || !msg.sessionSeed || !msg.reconnectToken ||
            !session_.onWelcomeReceived(msg)) return false;
        cfg_.reconnectToken = msg.reconnectToken;
        channels_.at(peer).setSessionContext(msg.sessionId, msg.epoch);
        if (progression_.sessionSeed() != msg.sessionSeed) questStages_.clear();
        progression_.resetIfSeedChanged(msg.sessionSeed);
        const double baseWhole = std::floor(baseTicks_ + 1e-9);
        const int32_t initialOffset = static_cast<int32_t>(
            static_cast<uint32_t>(msg.serverTick) - static_cast<uint32_t>(static_cast<int64_t>(baseWhole)));
        clockOffsetTicks_ = static_cast<double>(initialOffset);
        clockOffsetTargetTicks_ = clockOffsetTicks_;
        updateClockState();
        registerLocalProfiles();
        sendProfiles(peer);
        session_.onProfilesExchanged();
        send(peer, StageReadyMsg{msg.epoch, msg.assignedPlayerId, 0});
        return true;
    }
    case MessageType::Reject: {
        RejectMsg msg{};
        if (!allowed() || !decode(reader, msg)) return false;
        error("Rejected by host: " + msg.reason);
        restore();
        return true;
    }
    case MessageType::CharacterProfile: {
        CharacterProfileMsg msg{};
        if (!decode(reader, msg) || !allowed(msg.playerId) || msg.playerId == session_.localPlayerId() ||
            (msg.kind != ActorKind::Arisen && msg.kind != ActorKind::MainPawn)) return false;
        ++counters_.profilesReceived;
        if (msg.appearanceBlob.size() > 16384u) {
            ++counters_.profilesRejected;
            return false;
        }
        const NetId id{msg.playerId, msg.kind};
        characters_[id] = msg;
        updateProfile(msg.playerId);
        if (cfg_.isHost) broadcast(msg, Channel::Bulk, peer);
        if (const auto puppet = puppets_.find(id); puppet != puppets_.end()) {
            if (adapter_.applyRemoteProfile(puppet->second.handle, msg)) {
                ++counters_.profilesApplied;
            } else {
                ++counters_.profilesRejected;
            }
        }
        return true;
    }
    case MessageType::PawnVoiceProfile: {
        PawnVoiceProfileMsg msg{};
        if (!decode(reader, msg) || !allowed(msg.ownerPlayerId) || msg.ownerPlayerId == session_.localPlayerId()) {
            return false;
        }
        pawnVoices_[msg.ownerPlayerId] = msg;
        updateProfile(msg.ownerPlayerId);
        if (cfg_.isHost) broadcast(msg, Channel::Bulk, peer);
        return true;
    }
    case MessageType::StageReady: {
        StageReadyMsg msg{};
        return decode(reader, msg) && allowed(msg.playerId) && msg.epoch == session_.epoch() &&
               session_.markStageReady(msg.playerId);
    }
    case MessageType::ReseatPrepare: {
        ReseatPrepareMsg msg{};
        if (!allowed() || !decode(reader, msg)) return false;
        const bool ok = session_.onReseatPrepareReceived(msg, nowMs_);
        send(peer, ReseatAckMsg{msg.newEpoch, session_.localPlayerId(), ok, ok ? "" : "Invalid reseat epoch"});
        if (ok) session_.markLocalReseatAcked();
        return true;
    }
    case MessageType::ReseatAck: {
        ReseatAckMsg msg{};
        if (!decode(reader, msg) || !allowed(msg.playerId)) return false;
        session_.recordReseatAck(msg.playerId, msg.newEpoch, msg.ok, msg.error);
        return true;
    }
    case MessageType::ReseatCommit: {
        ReseatCommitMsg msg{};
        if (!allowed() || !decode(reader, msg) || session_.barrier().pendingEpoch != msg.newEpoch ||
            !session_.commitReseat()) return false;
        channels_.at(peer).setSessionContext(session_.sessionId(), msg.newEpoch);
        reconcile();
        return true;
    }
    case MessageType::ReseatRollback: {
        ReseatRollbackMsg msg{};
        if (!allowed() || !decode(reader, msg) || msg.revertEpoch != session_.epoch()) return false;
        if (session_.barrier().active) {
            session_.rollbackReseat();
            reconcile();
        }
        return true;
    }
    case MessageType::Ping: {
        PingMsg msg{};
        if (!allowed() || !decode(reader, msg)) return false;
        send(peer, PongMsg{msg.nonce, msg.clientTimeMs, simTick_});
        return true;
    }
    case MessageType::Pong: {
        PongMsg msg{};
        if (!allowed() || !decode(reader, msg)) return false;
        constexpr uint64_t kMaxValidRttMs = 5000;
        constexpr double kClockEmaAlpha = 0.25;
        constexpr double kMaxStepTicks = 15.0;
        constexpr double kClockDeadbandTicks = 1.0;
        if (!cfg_.isHost && msg.clientTimeMs > 0 && msg.clientTimeMs == lastPingMs_ &&
            msg.clientTimeMs > lastPongClientTimeMs_ && nowMs_ >= msg.clientTimeMs && cfg_.simTickRateHz > 0) {
            lastPongClientTimeMs_ = msg.clientTimeMs;
            const uint64_t rttMs = nowMs_ - msg.clientTimeMs;
            if (rttMs < kMaxValidRttMs) {
                const double rttSampleMs =
                    (hasHighResPing_ && nowHighResMs_ >= lastPingHighResMs_)
                        ? (nowHighResMs_ - lastPingHighResMs_)
                        : static_cast<double>(rttMs);
                if (!hasRttSample_) {
                    rttEmaMs_ = rttSampleMs;
                    hasRttSample_ = true;
                } else {
                    rttEmaMs_ = (1.0 - kClockEmaAlpha) * rttEmaMs_ + kClockEmaAlpha * rttSampleMs;
                }
                const double halfRttTicks =
                    (rttSampleMs * 0.5 * static_cast<double>(cfg_.simTickRateHz)) / 1000.0;
                const double currentTick = fractionalTick_;
                const double currentFloor = std::floor(currentTick + 1e-9);
                const int32_t wholeDiff = static_cast<int32_t>(
                    static_cast<uint32_t>(msg.serverTick) -
                    static_cast<uint32_t>(static_cast<int64_t>(currentFloor)));
                const double fracGuest = currentTick - currentFloor;
                const double errorTicks = static_cast<double>(wholeDiff) - fracGuest + halfRttTicks;
                if (std::isfinite(errorTicks) && std::abs(errorTicks) > kClockDeadbandTicks) {
                    const double step = std::clamp(kClockEmaAlpha * errorTicks, -kMaxStepTicks, kMaxStepTicks);
                    double nextTarget = clockOffsetTicks_ + step;
                    if (baseTicks_ + nextTarget < 0.0) {
                        nextTarget = -baseTicks_;
                    }
                    clockOffsetTargetTicks_ = nextTarget;
                }
            }
        }
        return true;
    }
    case MessageType::LeaveNotice: {
        LeaveNoticeMsg msg{};
        if (!decode(reader, msg) || !allowed(msg.playerId)) return false;
        if (fromHost) {
            transmit(peer, channels_.at(peer).packAckOnly());
            restore();
        } else {
            transmit(peer, channels_.at(peer).packAckOnly());
            disconnect(peer, msg.reason == 0);
        }
        return true;
    }
    case MessageType::StageTransitionBarrier: {
        StageTransitionBarrierMsg msg{};
        if (!allowed() || !decode(reader, msg) || msg.epoch != session_.epoch()) return false;
        if (!msg.isRelease && adapter_.atSafePoint()) {
            send(peer, StageReadyMsg{msg.epoch, session_.localPlayerId(), msg.targetAreaId});
        }
        return true;
    }
    case MessageType::ActorSnapshot: {
        ActorSnapshotMsg msg{};
        if (!decode(reader, msg) || !actorAllowed(msg.netId)) return false;
        ++counters_.snapshotsReceived;
        ++counters_.actorSnapshotsReceived;
        if (const auto it = puppets_.find(msg.netId); it != puppets_.end()) {
            auto& puppet = it->second;
            puppet.buffer.push(msg);
            if (puppet.action && msg.tick >= puppet.action->startTick) puppet.action.reset();
        } else {
            ++counters_.snapshotsWithoutPuppet;
        }
        if (cfg_.isHost) broadcast(msg, Channel::State, peer);
        return true;
    }
    case MessageType::ActionEvent: {
        ActionEventMsg msg{};
        if (!decode(reader, msg) || !actorAllowed(msg.netId) || !isFinite(msg.aimDir)) return false;
        if (const auto it = puppets_.find(msg.netId); it != puppets_.end()) {
            it->second.action = msg;
        }
        if (cfg_.isHost) broadcast(msg, Channel::Events, peer);
        return true;
    }
    case MessageType::ClimbState: {
        ClimbStateMsg msg{};
        if (!decode(reader, msg) || !actorAllowed(msg.climberNetId) ||
            !validEnemyId(msg.targetEnemyNetId) || !isFinite(msg.localOffset)) return false;
        enemies_.setClimbing(msg, simTick_);
        if (cfg_.isHost) broadcast(msg, Channel::Events, peer);
        const auto puppet = puppets_.find(msg.climberNetId);
        const auto handle = puppet == puppets_.end() ? kInvalidActorHandle : puppet->second.handle;
        adapter_.applyClimbState(handle, msg);
        ++counters_.climbStatesApplied;
        return true;
    }
    case MessageType::EnemySnapshot: {
        EnemySnapshotMsg msg{};
        if (!allowed() || !decode(reader, msg) || !validEnemySnapshot(msg)) return false;
        enemies_.upsertEnemy(msg);
        adapter_.applyEnemySnapshot(msg);
        ++counters_.enemySnapshotsReceived;
        return true;
    }
    case MessageType::HitIntent: {
        HitIntentMsg msg{};
        if (!decode(reader, msg) || !actorAllowed(msg.attackerNetId)) return false;
        applyHit(msg, nonce);
        return true;
    }
    case MessageType::DamageApplied: {
        DamageAppliedMsg msg{};
        if (!allowed() || !decode(reader, msg) || !validEnemyId(msg.targetNetId) ||
            !std::isfinite(msg.appliedDamage) || !std::isfinite(msg.newHp)) return false;
        if (const auto* existing = enemies_.findEnemy(msg.targetNetId)) {
            auto enemy = *existing;
            enemy.hp = std::max(0.0f, msg.newHp);
            if (enemy.hp <= 0) enemy.flags &= 0xfeu;
            enemies_.upsertEnemy(enemy);
        }
        adapter_.applyDamageApplied(msg);
        ++counters_.hitsApplied;
        return true;
    }
    case MessageType::EnemyKilled: {
        EnemyKilledMsg msg{};
        if (!allowed() || !decode(reader, msg)) return false;
        if (!retryKillContext_.contains(msg.eventId)) applyKill(msg);
        return true;
    }
    case MessageType::InstancedLootDrop: {
        InstancedLootDropMsg msg{};
        if (!allowed() || !decode(reader, msg)) return false;
        applyLoot(msg);
        return true;
    }
    case MessageType::QuestSyncEvent: {
        QuestSyncEventMsg msg{};
        if (!allowed() || !decode(reader, msg)) return false;
        applyQuest(msg);
        return true;
    }
    case MessageType::WorldStateSync: {
        WorldStateSyncMsg msg{};
        if (!allowed() || !decode(reader, msg) || !isFinite(msg.hostPos) ||
            !std::isfinite(msg.hostRot.x) || !std::isfinite(msg.hostRot.y) ||
            !std::isfinite(msg.hostRot.z) || !std::isfinite(msg.hostRot.w)) return false;
        lastWorldState_ = msg;
        if (adapter_.applyWorldState(msg)) ++counters_.worldStatesApplied;
        return true;
    }
    case MessageType::DialogueEvent: {
        DialogueEventMsg msg{};
        if (!allowed() || !decode(reader, msg)) return false;
        if (adapter_.applyDialogueEvent(msg)) ++counters_.dialogueEventsApplied;
        return true;
    }
    case MessageType::ItemPickupDup: {
        ItemPickupDupMsg msg{};
        if (!decode(reader, msg) || !allowed(msg.originPlayerId)) return false;
        applyItemPickupDup(msg, peer, nonce);
        return true;
    }
    case MessageType::RewardDup: {
        RewardDupMsg msg{};
        if (!decode(reader, msg) || !allowed(msg.originPlayerId)) return false;
        applyRewardDup(msg, peer, nonce);
        return true;
    }
    case MessageType::VoiceIntent: {
        VoiceIntentMsg msg{};
        if (!decode(reader, msg) || !allowed(msg.ownerPlayerId)) return false;
        grantVoice(msg, nonce);
        return true;
    }
    case MessageType::VoiceGrant: {
        VoiceGrantMsg msg{};
        if (!allowed() || !decode(reader, msg)) return false;
        playVoice(msg);
        return true;
    }
    default:
        return false;
    }
}

void CoopSessionRunner::driveReseat() {
    if (session_.state() == SessionState::Active && session_.isLayoutDirty()) {
        if (!session_.allMembersStageReady()) return;
        for (const auto& member : session_.roster()) {
            if (member.connected && !member.profileReady) return;
        }
        const Epoch epoch = session_.highestAttemptedEpoch() + 1;
        if (!session_.beginReseat(epoch, nowMs_)) return;
        const auto& layout = session_.barrier().pendingLayout;
        broadcast(ReseatPrepareMsg{epoch, layout.activeHumanCount, layout.slots});
        session_.recordReseatAck(kHost, epoch, true, "");
    }
    if (session_.state() != SessionState::Reseating) return;
    const auto& barrier = session_.barrier();
    if (barrier.failed || session_.checkBarrierTimeout(nowMs_) ||
        barrier.pendingLayout != computeLayout(session_.roster())) {
        const auto reason = barrier.failed ? barrier.failureReason : "Roster changed during reseat";
        session_.rollbackReseat();
        broadcast(ReseatRollbackMsg{session_.epoch(), reason});
        return;
    }
    if (!session_.commitReseat()) return;
    for (auto& entry : channels_) entry.second.setSessionContext(session_.sessionId(), session_.epoch());
    broadcast(ReseatCommitMsg{session_.epoch()});
    reconcile();
}

void CoopSessionRunner::reconcile() {
    const auto& slots = session_.localSlots();
    if (pawnMode_ != slots.localMainPawnMode) {
        if (adapter_.parkMainPawn(slots.localMainPawnMode == MainPawnMode::ParkedGhostSpeaker)) {
            pawnMode_ = slots.localMainPawnMode;
        } else {
            error("Could not change Main Pawn mode");
        }
    }
    // A surviving remote can move to a different engine seat. Vacate all old seats first.
    std::erase_if(puppets_, [&](const auto& entry) {
        for (const auto& binding : slots.bindings) {
            if (!binding.isLocal && binding.netId == entry.first && binding.engineSlot == entry.second.slot) {
                return false;
            }
        }
        adapter_.despawnPuppet(entry.second.handle);
        if (!cfg_.isHost && !seated(session_.layout(), {entry.first.ownerPlayerId, ActorKind::Arisen})) {
            forgetPlayer(entry.first.ownerPlayerId);
        }
        return true;
    });
    for (const auto& binding : slots.bindings) {
        const auto id = binding.netId;
        if (binding.isLocal || puppets_.contains(id)) continue;
        CharacterProfileMsg fallback{};
        fallback.playerId = id.ownerPlayerId;
        fallback.kind = id.kind;
        if (const auto* member = session_.findMember(id.ownerPlayerId)) {
            fallback.displayName = id.kind == ActorKind::Arisen ? member->displayName : member->pawnName;
        } else if (const auto* voice = voice_.findProfile(id.ownerPlayerId)) {
            fallback.displayName = id.kind == ActorKind::Arisen ? voice->playerName : voice->pawnName;
        }
        const auto profile = characters_.find(id);
        const auto handle = adapter_.spawnPuppet(profile == characters_.end() ? fallback : profile->second,
                                                  binding.engineSlot);
        if (handle != kInvalidActorHandle) {
            if (profile != characters_.end()) {
                if (adapter_.applyRemoteProfile(handle, profile->second)) {
                    ++counters_.profilesApplied;
                } else {
                    ++counters_.profilesRejected;
                }
            }
            puppets_.emplace(id, Puppet{handle, binding.engineSlot, InterpolationBuffer{}, std::nullopt});
        } else {
            error("Could not spawn remote puppet");
        }
    }
}

void CoopSessionRunner::streamActors(double elapsedMs) {
    const auto frame = frameAtDouble(elapsedMs, cfg_.snapshotRateHz);
    if (!channels_.empty() && frame != lastSnapshotFrame_) {
        lastSnapshotFrame_ = frame;
        for (const auto& binding : session_.localSlots().bindings) {
            if (!binding.isLocal || binding.pawnMode != MainPawnMode::LiveAI) continue;
            const auto s = adapter_.sampleLocal(binding.netId);
            if (!(s.flags & 1u)) {
                ++counters_.snapshotsInvalidSample;
                continue;
            }
            ++counters_.actorSnapshotsSent;
            broadcast(ActorSnapshotMsg{binding.netId, simTick_, s.position, s.velocity, s.rotation, s.locomotionState,
                                       s.activeActionId, simTick_, s.hp, s.maxHp, s.stamina, s.maxStamina, s.flags,
                                       s.fullBody, s.upperBody, s.vocationId, s.motionSeq, s.areaId},
                      Channel::State);
        }
    }
    const auto enemyFrame = frameAtDouble(elapsedMs, 10);
    if (cfg_.isHost && !channels_.empty() && enemyFrame != lastEnemyFrame_) {
        lastEnemyFrame_ = enemyFrame;
        std::vector<EnemySnapshotMsg> batch;
        if (adapter_.sampleHostEnemies(batch)) {
            if (batch.size() > 32) batch.resize(32);
            for (auto& snap : batch) {
                if (snap.tick == 0) snap.tick = simTick_;
                if (!upsertHostEnemy(snap)) continue;
                broadcast(snap, Channel::State);
                ++counters_.enemySnapshotsSent;
            }
        }
    }
    const double renderTick = fractionalTick_;
    for (const auto& [id, puppet] : puppets_) {
        auto pose = puppet.buffer.sampleFractional(renderTick);
        if (!pose.valid) continue;
        if (puppet.action && puppet.action->startTick <= simTick_) pose.activeActionId = puppet.action->actionId;
        adapter_.applyState(puppet.handle, {pose.position, pose.velocity, pose.rotation, pose.locomotionState,
                            pose.activeActionId, pose.hp, pose.maxHp, pose.stamina, pose.maxStamina, pose.flags,
                            pose.fullBody, pose.upperBody, pose.vocationId, pose.motionSeq, pose.areaId});
    }
}

void CoopSessionRunner::updateClockState() noexcept {
    double ft = baseTicks_ + clockOffsetTicks_;
    if (!std::isfinite(ft) || ft < 0.0) ft = 0.0;
    fractionalTick_ = ft;
    simTick_ = static_cast<SimTick>(std::floor(fractionalTick_ + 1e-9));
    tickOffset_ = static_cast<SimTick>(static_cast<int64_t>(std::llround(clockOffsetTicks_)));
}

void CoopSessionRunner::slewClockOffset(double dtMs) noexcept {
    if (cfg_.isHost || dtMs <= 0.0 || cfg_.simTickRateHz == 0u) return;
    const double diff = clockOffsetTargetTicks_ - clockOffsetTicks_;
    if (std::abs(diff) <= 1e-9) {
        clockOffsetTicks_ = clockOffsetTargetTicks_;
        updateClockState();
        return;
    }
    // Gently slew at most 0.15 ticks per sim tick (0.075 ticks per 60 FPS frame,
    // hard-capped at 0.10 ticks per tick() call) so guests never snap visibly on Pong.
    constexpr double kClockSlewPerSimTick = 0.15;
    constexpr double kMaxClockSlewPerCall = 0.10;
    const double dtSimTicks = (dtMs * static_cast<double>(cfg_.simTickRateHz)) / 1000.0;
    const double maxStep = std::min(dtSimTicks * kClockSlewPerSimTick, kMaxClockSlewPerCall);
    if (maxStep <= 0.0) return;
    if (std::abs(diff) <= maxStep) {
        clockOffsetTicks_ = clockOffsetTargetTicks_;
    } else {
        clockOffsetTicks_ += (diff > 0.0 ? maxStep : -maxStep);
    }
    if (baseTicks_ + clockOffsetTicks_ < 0.0) {
        clockOffsetTicks_ = -baseTicks_;
    }
    updateClockState();
}

void CoopSessionRunner::setRenderClockMs(double nowMs) noexcept {
    if (!std::isfinite(nowMs) || nowMs < 0.0) return;
    if (!hasRenderClock_) {
        const double currentElapsed = highResClockActive_
            ? std::max(0.0, nowHighResMs_ - startHighResMs_)
            : static_cast<double>(nowMs_ >= startMs_ ? nowMs_ - startMs_ : 0ULL);
        renderClockOriginMs_ = nowMs - currentElapsed;
        hasRenderClock_ = true;
    }
    if (!renderClockUpdated_ || nowMs >= renderClockNowMs_) {
        renderClockNowMs_ = nowMs;
        renderClockUpdated_ = true;
    }
}

void CoopSessionRunner::tickHighRes(double nowMs) {
    if (!isRunning()) return;
    if (!std::isfinite(nowMs) || nowMs < 0.0) {
        tick(nowMs_);
        return;
    }
    highResClockActive_ = true;
    if (nowMs < nowHighResMs_) {
        nowMs = nowHighResMs_;
    }
    nowHighResMs_ = nowMs;
    const uint64_t integerNowMs = static_cast<uint64_t>(std::floor(nowMs));
    const double elapsedMsDouble = std::max(0.0, nowMs - startHighResMs_);
    tickInternal(integerNowMs, elapsedMsDouble);
}

void CoopSessionRunner::tick(uint64_t nowMs) {
    if (!isRunning()) return;
    double elapsedMsDouble = 0.0;
    if (hasRenderClock_) {
        elapsedMsDouble = std::max(0.0, renderClockNowMs_ - renderClockOriginMs_);
    } else {
        elapsedMsDouble = static_cast<double>(nowMs >= startMs_ ? nowMs - startMs_ : 0ULL);
    }
    nowHighResMs_ = startHighResMs_ + elapsedMsDouble;
    tickInternal(nowMs, elapsedMsDouble);
}

void CoopSessionRunner::tickInternal(uint64_t nowMs, double elapsedMsDouble) {
    if (!isRunning()) return;
    nowMs_ = nowMs;
    if (elapsedMsDouble < 0.0 || !std::isfinite(elapsedMsDouble)) {
        elapsedMsDouble = 0.0;
    }
    const double dtMs = hasLastElapsedHighRes_
                            ? std::max(0.0, elapsedMsDouble - lastElapsedHighResMs_)
                            : 0.0;
    lastElapsedHighResMs_ = elapsedMsDouble;
    hasLastElapsedHighRes_ = true;

    baseTicks_ = (elapsedMsDouble * static_cast<double>(cfg_.simTickRateHz)) / 1000.0;
    updateClockState();
    voice_.tick(simTick_);

    std::array<Datagram, 64> datagrams{};
    std::span<Datagram> remaining(datagrams);
    while (!remaining.empty()) {
        const auto count = transport_.poll(remaining);
        if (!count) break;
        for (const auto& packet : remaining.first(count)) {
            ++counters_.packetsReceived;
            if (!receive(packet)) ++counters_.rejectedSpoofs;
            if (!isRunning()) return;
        }
        remaining = remaining.subspan(count);
    }

    slewClockOffset(dtMs);

    const auto result = session_.tickDetailed(nowMs);
    for (PlayerId id : result.idledOut) disconnect(ingress_.peerForPlayer(id), false);
    for (PlayerId id : result.evicted) forgetPlayer(id);
    if (cfg_.isHost) {
        constexpr uint64_t kStagingTimeoutMs = 10000;
        std::vector<PeerId> stalledStaging;
        for (const auto& member : session_.roster()) {
            if (member.isHost || !member.connected) continue;
            if (member.profileReady && member.stageReady) {
                stagingSinceMs_.erase(member.playerId);
                continue;
            }
            const auto [it, inserted] = stagingSinceMs_.try_emplace(member.playerId, nowMs);
            if (!inserted && nowMs >= it->second && nowMs - it->second >= kStagingTimeoutMs) {
                if (const auto peer = ingress_.peerForPlayer(member.playerId); peer != kInvalidPeerId) {
                    stalledStaging.push_back(peer);
                }
            }
        }
        for (PeerId peer : stalledStaging) {
            error("Guest staging timed out");
            disconnect(peer, false);
        }
    }
    if (session_.isHostTimedOut()) {
        error("Host timed out");
        restore();
        return;
    }
    // Ingress permits guest Ping and host Pong. Both refresh the remote idle deadline.
    if (!cfg_.isHost && session_.sessionId() && nowMs >= lastPingMs_ && nowMs - lastPingMs_ >= 2000) {
        lastPingMs_ = nowMs;
        lastPingHighResMs_ = nowHighResMs_;
        hasHighResPing_ = true;
        send(cfg_.hostPeerId, PingMsg{simTick_, nowMs});
    }
    for (auto it = channels_.begin(); it != channels_.end();) {
        auto& [peer, ch] = *it++;
        for (const auto& packet : ch.pumpOutbound(nowMs)) transmit(peer, packet);
        const auto before = ch.packetsRetransmitted();
        for (const auto& packet : ch.collectResends(nowMs)) transmit(peer, packet);
        counters_.packetsRetransmitted += ch.packetsRetransmitted() - before;
        if (ch.isPeerDead()) {
            if (!cfg_.isHost) {
                error("Host link lost");
                restore();
                return;
            }
            disconnect(peer, false);
        } else if (ch.needsAckFlush(nowMs)) {
            transmit(peer, ch.packAckOnly());
        }
    }
    if (cfg_.isHost) driveReseat();
    if (session_.state() == SessionState::Active) {
        if (!pendingRetryKills_.empty() && adapter_.atSafePoint()) {
            std::erase_if(pendingRetryKills_, [this](const EnemyKilledMsg& msg) {
                if (!applyKill(msg)) return false;
                retryKillContext_.erase(msg.eventId);
                return true;
            });
        }
        streamActors(elapsedMsDouble);
    }
}

bool CoopSessionRunner::submitLocalVoiceIntent(VoiceTriggerClass trigger, VoicePriority priority, LineKey lineKey,
                                                NetId subjectNetId, bool fromLiveAiPawn) {
    if (session_.state() != SessionState::Active) return false;
    const auto id = session_.localPlayerId();
    const auto eligible = evaluateVoiceEligibility(id, session_.layout(), cfg_.hostSpeaksIn3P);
    if (fromLiveAiPawn ? !eligible.liveAiPawnSpeaksNatively : !eligible.playerSpeaksWithOwnPawnVoice) return false;
    const VoiceIntentMsg intent{id, nextUtterance_++, lineKey, trigger, priority, subjectNetId,
                                simTick_ + VoiceArbiterConfig{}.combatMaxAgeTicks, fromLiveAiPawn};
    if (cfg_.isHost) return grantVoice(intent, connectionNonce_);
    send(cfg_.hostPeerId, intent);
    return true;
}

bool CoopSessionRunner::grantVoice(const VoiceIntentMsg& intent, uint32_t nonce) {
    const auto grant = voice_.submitIntent(intent, session_.layout(), simTick_, cfg_.hostSpeaksIn3P, nonce);
    if (!grant) return false;
    broadcast(*grant);
    playVoice(*grant);
    return true;
}

void CoopSessionRunner::playVoice(const VoiceGrantMsg& grant) {
    const auto& intent = grant.intent;
    const NetId speaker{intent.ownerPlayerId, intent.fromLiveAiPawn ? ActorKind::MainPawn : ActorKind::Arisen};
    const auto puppet = puppets_.find(speaker);
    // Local actors are owned by the adapter and have no puppet handle.
    const auto handle = puppet == puppets_.end() ? kInvalidActorHandle : puppet->second.handle;
    voice_.registerPlaybackBypass(intent.ownerPlayerId, intent.lineKey, grant.bypassToken,
                                  simTick_ + VoiceArbiterConfig{}.defaultLineDurationTicks);
    if (adapter_.playVoice(handle, grant)) ++counters_.voiceGrantsApplied;
    else error("Voice playback failed");
}

bool CoopSessionRunner::submitLocalActionEvent(uint32_t actionId, uint32_t subActionId, Vec3 aimDir) {
    if (session_.state() != SessionState::Active || !isFinite(aimDir)) return false;
    const ActionEventMsg msg{{session_.localPlayerId(), ActorKind::Arisen}, actionId, subActionId, simTick_, aimDir};
    if (cfg_.isHost) broadcast(msg);
    else send(cfg_.hostPeerId, msg);
    return true;
}

bool CoopSessionRunner::submitLocalClimbState(NetId targetEnemyNetId, uint32_t boneId, Vec3 localOffset,
                                              bool attached) {
    if (session_.state() != SessionState::Active || !validEnemyId(targetEnemyNetId) || !isFinite(localOffset)) {
        return false;
    }
    const ClimbStateMsg msg{{session_.localPlayerId(), ActorKind::Arisen}, targetEnemyNetId, boneId, localOffset,
                            attached};
    enemies_.setClimbing(msg, simTick_);
    adapter_.applyClimbState(kInvalidActorHandle, msg);
    ++counters_.climbStatesApplied;
    if (cfg_.isHost) broadcast(msg);
    else send(cfg_.hostPeerId, msg);
    return true;
}

bool CoopSessionRunner::submitLocalHitIntent(NetId targetNetId, uint32_t skillOrAttackId, uint32_t hitZoneId,
                                             float rawDamageEstimate, Vec3 hitPoint) {
    if (session_.state() != SessionState::Active || targetNetId.kind != ActorKind::Enemy ||
        !std::isfinite(rawDamageEstimate) || rawDamageEstimate <= 0) return false;
    const HitIntentMsg intent{nextAttack_++, {session_.localPlayerId(), ActorKind::Arisen}, targetNetId,
                              skillOrAttackId, hitZoneId, rawDamageEstimate, hitPoint};
    if (cfg_.isHost) return applyHit(intent, connectionNonce_);
    send(cfg_.hostPeerId, intent);
    return true;
}

bool CoopSessionRunner::applyHit(const HitIntentMsg& intent, uint32_t nonce) {
    if (intent.targetNetId.kind != ActorKind::Enemy) return false;
    if (!enemies_.findEnemy(intent.targetNetId)) {
        // Only the host's local world can establish an enemy's initial health.
        const auto sample = adapter_.sampleLocal(intent.targetNetId);
        if (!std::isfinite(sample.hp) || sample.hp <= 0) return false;
        enemies_.upsertEnemy({intent.targetNetId, 0, simTick_, sample.position, sample.velocity, sample.rotation,
                              0, sample.activeActionId, sample.hp, sample.maxHp, 1});
    }
    bool usedDelta = false;
    const auto damage = enemies_.validateAndApplyHitDelta(
        intent,
        [this](NetId enemyNetId, float clampedDamage, float& outNewHp) {
            return adapter_.applyHostEnemyHitDelta(enemyNetId, clampedDamage, outNewHp);
        },
        50000.0f,
        nonce,
        &usedDelta);
    if (!damage) return false;
    // When applyHostEnemyHitDelta succeeded, the host adapter already applied the delta directly
    // to live engine HP; skip applyDamageApplied on the host to avoid redundant/double subtraction.
    if (!usedDelta) {
        adapter_.applyDamageApplied(*damage);
    }
    ++counters_.hitsApplied;
    broadcast(*damage);
    return true;
}

bool CoopSessionRunner::applyKill(const EnemyKilledMsg& msg) {
    const auto retry = retryKillContext_.find(msg.eventId);
    const bool fromRetry = retry != retryKillContext_.end();
    const bool parked = fromRetry ? retry->second.parked :
        session_.localSlots().localMainPawnMode == MainPawnMode::ParkedGhostSpeaker;
    const bool nativeCredited = fromRetry ? retry->second.nativeCredited : adapter_.nativeKillCredited(msg.enemyNetId);
    bool deathApplied = fromRetry ? retry->second.deathApplied : false;
    const auto reward = progression_.reserveEnemyKilled(msg, parked, nativeCredited);
    if (!reward) return false;
    if (!fromRetry) enemies_.removeEnemy(msg.enemyNetId);
    if (!deathApplied && validEnemyId(msg.enemyNetId)) {
        if (adapter_.applyEnemyKilled(msg.enemyNetId)) {
            deathApplied = true;
            ++counters_.enemyDeathsApplied;
        } else if (!fromRetry) {
            error("Could not apply enemy death for event " + std::to_string(msg.eventId));
        }
    }
    if (!adapter_.applyLocalRewards(*reward)) {
        progression_.abortEnemyKilled(msg.eventId);
        if (!fromRetry) {
            if (pendingRetryKills_.size() < 64) {
                pendingRetryKills_.push_back(msg);
                retryKillContext_.emplace(msg.eventId, KillContext{parked, nativeCredited, deathApplied});
            } else {
                error("Kill reward retry queue full for event " + std::to_string(msg.eventId));
            }
        } else {
            retry->second.deathApplied = deathApplied;
        }
        return false;
    }
    progression_.commitEnemyKilled(msg.eventId);
    sanitizer_.recordProgressionForCanonicalSave(reward->arisenXp, reward->arisenDcp, reward->mainPawnXp,
                                                 reward->mainPawnDcp, reward->gold);
    ++counters_.rewardsApplied;
    return true;
}

bool CoopSessionRunner::applyLoot(const InstancedLootDropMsg& msg) {
    const auto roll = progression_.reserveInstancedLootDrop(msg, session_.localPlayerId());
    if (!roll) return false;
    if (!adapter_.spawnInstancedLoot(*roll)) {
        progression_.abortInstancedLootDrop(msg.eventId);
        error("Could not spawn instanced loot");
        return false;
    }
    if (!progression_.commitInstancedLootDrop(msg.eventId)) return false;
    ++counters_.lootDropsApplied;
    return true;
}

bool CoopSessionRunner::applyQuest(const QuestSyncEventMsg& msg) {
    auto stage = adapter_.localQuestStage(msg.questId);
    if (!stage.has_value()) {
        if (const auto it = questStages_.find(msg.questId); it != questStages_.end()) stage = it->second;
    }
    const auto policy = cfg_.isHost ? QuestSyncPolicy::MatchingForwardSafe : cfg_.questPolicy;
    if (!progression_.shouldApplyQuestEvent(msg, policy, stage.value_or(0), stage.has_value())) return false;
    if (!adapter_.applyQuestAdvance(msg)) {
        error("Could not apply quest advance");
        return false;
    }
    progression_.markQuestEventApplied(msg.eventId, msg.questId, msg.toStage);
    questStages_[msg.questId] = msg.toStage;
    ++counters_.questsSynced;
    return true;
}

bool CoopSessionRunner::emitEnemyKilled(const EnemyKilledMsg& msg) {
    if (!cfg_.isHost || session_.state() != SessionState::Active || !msg.eventId ||
        !emittedKillEvents_.insert(msg.eventId).second) return false;
    broadcast(msg);
    applyKill(msg);
    return true;
}

bool CoopSessionRunner::emitInstancedLoot(const InstancedLootDropMsg& msg) {
    if (!cfg_.isHost || session_.state() != SessionState::Active || !applyLoot(msg)) return false;
    broadcast(msg);
    return true;
}

bool CoopSessionRunner::emitQuestSync(const QuestSyncEventMsg& msg) {
    if (!cfg_.isHost || session_.state() != SessionState::Active || !msg.eventId || msg.eventKind > 3) return false;
    broadcast(msg);
    applyQuest(msg);
    return true;
}

bool CoopSessionRunner::emitWorldStateSync(const WorldStateSyncMsg& msg) {
    if (!cfg_.isHost || session_.state() != SessionState::Active) return false;
    if (!isFinite(msg.hostPos) || !std::isfinite(msg.hostRot.x) || !std::isfinite(msg.hostRot.y) ||
        !std::isfinite(msg.hostRot.z) || !std::isfinite(msg.hostRot.w)) return false;
    lastWorldState_ = msg;
    broadcast(msg, Channel::Events);
    return true;
}

bool CoopSessionRunner::emitDialogueEvent(const DialogueEventMsg& msg) {
    if (!cfg_.isHost || session_.state() != SessionState::Active || !msg.eventId || msg.kind > 1u) return false;
    broadcast(msg, Channel::Events);
    return true;
}

bool CoopSessionRunner::submitItemPickupDup(int32_t itemId, int32_t count, uint8_t sourceType) {
    if (session_.state() != SessionState::Active || itemId <= 0 || count < 1 || count > 99 || sourceType > 4u) {
        return false;
    }
    const auto localId = session_.localPlayerId();
    if (localId == kInvalidPlayerId) return false;
    const ItemPickupDupMsg msg{nextLocalDupEventId_++, localId, itemId, count, sourceType};
    if (cfg_.isHost) {
        return applyItemPickupDup(msg, kInvalidPeerId, connectionNonce_);
    }
    send(cfg_.hostPeerId, msg, Channel::Events);
    return true;
}

bool CoopSessionRunner::submitRewardDup(uint8_t kind, uint32_t amount, uint32_t secondaryAmount) {
    if (session_.state() != SessionState::Active || kind > 1u || (amount == 0 && secondaryAmount == 0)) {
        return false;
    }
    const auto localId = session_.localPlayerId();
    if (localId == kInvalidPlayerId) return false;
    const RewardDupMsg msg{nextLocalDupEventId_++, localId, kind, amount, kind == 1u ? secondaryAmount : 0u};
    if (cfg_.isHost) {
        return applyRewardDup(msg, kInvalidPeerId, connectionNonce_);
    }
    send(cfg_.hostPeerId, msg, Channel::Events);
    return true;
}

bool CoopSessionRunner::applyItemPickupDup(const ItemPickupDupMsg& msg, PeerId fromPeer, uint32_t nonce) {
    if (msg.originPlayerId == kInvalidPlayerId || msg.eventId == 0 ||
        msg.itemId <= 0 || msg.count < 1 || msg.count > 99 || msg.sourceType > 4u) {
        return false;
    }
    const uint64_t effectiveNowMs = nowMs_ > 0 ? nowMs_ : 1ULL;
    if (cfg_.isHost) {
        const DupNonceKey nonceKey{msg.originPlayerId, nonce, msg.eventId};
        if (!seenHostPickupIntents_.insert(nonceKey).second) return false;
        seenHostPickupOrder_.push_back(nonceKey);
        if (seenHostPickupOrder_.size() > 4096) {
            seenHostPickupIntents_.erase(seenHostPickupOrder_.front());
            seenHostPickupOrder_.pop_front();
        }
        // 15-second session-wide guard against Host+Guest double-opening the same physical chest.
        if (msg.sourceType == 2u && progression_.isChestInDedupWindow(msg.itemId, msg.count, effectiveNowMs)) {
            return false;
        }
        // Broadcast authoritative event to every peer except the origin (never double-grant origin).
        broadcast(msg, Channel::Events, fromPeer);
    }
    // Origin already received the pickup natively on its own client.
    if (msg.originPlayerId == session_.localPlayerId()) {
        if (cfg_.isHost && msg.sourceType == 2u) {
            (void)progression_.tryClaimChestWindow(msg.itemId, msg.count, effectiveNowMs);
        }
        return true;
    }
    if (!progression_.reserveItemPickupDup(msg, effectiveNowMs)) return false;
    if (!adapter_.applyDuplicatedItemPickup(msg)) {
        progression_.abortItemPickupDup(msg.originPlayerId, msg.eventId);
        if (cfg_.isHost && msg.sourceType == 2u) {
            (void)progression_.tryClaimChestWindow(msg.itemId, msg.count, effectiveNowMs);
        }
        return false;
    }
    progression_.commitItemPickupDup(msg.originPlayerId, msg.eventId, effectiveNowMs);
    ++counters_.itemPickupsApplied;
    return true;
}

bool CoopSessionRunner::applyRewardDup(const RewardDupMsg& msg, PeerId fromPeer, uint32_t nonce) {
    if (msg.originPlayerId == kInvalidPlayerId || msg.eventId == 0 || msg.kind > 1u) {
        return false;
    }
    RewardDupMsg validated = msg;
    if (cfg_.isHost) {
        const DupNonceKey nonceKey{msg.originPlayerId, nonce, msg.eventId};
        if (!seenHostRewardIntents_.insert(nonceKey).second) return false;
        seenHostRewardOrder_.push_back(nonceKey);
        if (seenHostRewardOrder_.size() > 4096) {
            seenHostRewardIntents_.erase(seenHostRewardOrder_.front());
            seenHostRewardOrder_.pop_front();
        }
        // Cap amounts authoritatively before rebroadcasting.
        constexpr RewardCaps caps{};
        if (validated.kind == 0u) {
            validated.amount = std::min(validated.amount, caps.maxGoldPerKill);
            validated.secondaryAmount = 0u;
        } else {
            validated.amount = std::min(validated.amount, caps.maxXpPerKill);
            validated.secondaryAmount = std::min(validated.secondaryAmount, caps.maxDcpPerKill);
        }
        if (validated.amount == 0 && validated.secondaryAmount == 0) return false;
        broadcast(validated, Channel::Events, fromPeer);
    }
    if (validated.originPlayerId == session_.localPlayerId()) return true;
    const auto reserved = progression_.reserveRewardDup(validated);
    if (!reserved) return false;
    if (!adapter_.applyDuplicatedReward(*reserved)) {
        progression_.abortRewardDup(validated.originPlayerId, validated.eventId);
        return false;
    }
    progression_.commitRewardDup(validated.originPlayerId, validated.eventId);
    ++counters_.rewardDupsApplied;
    return true;
}

bool CoopSessionRunner::upsertHostEnemy(const EnemySnapshotMsg& snap) {
    if (!cfg_.isHost || !validEnemySnapshot(snap)) return false;
    enemies_.upsertEnemy(snap);
    return true;
}

std::optional<float> CoopSessionRunner::hostEnemyHp(NetId id) const noexcept {
    const auto* enemy = enemies_.findEnemy(id);
    return enemy ? std::optional<float>{enemy->hp} : std::nullopt;
}

} // namespace ddcoop
