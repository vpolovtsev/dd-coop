#include "ddcoop/session.hpp"
#include "ddcoop/ingress.hpp"

#include <algorithm>
#include <limits>

namespace ddcoop {

bool PartyLayout::operator==(const PartyLayout& other) const noexcept {
    if (activeHumanCount != other.activeHumanCount) return false;
    if (displacedPawnOwners != other.displacedPawnOwners) return false;
    for (size_t i = 0; i < kMaxPartySize; ++i) {
        const auto& a = slots[i];
        const auto& b = other.slots[i];
        if (a.sessionSlot != b.sessionSlot || a.role != b.role || a.netId != b.netId ||
            a.ownerPlayerId != b.ownerPlayerId) {
            return false;
        }
    }
    return true;
}

PartyLayout computeLayout(const std::vector<RosterMember>& roster) {
    PartyLayout layout{};
    for (size_t i = 0; i < kMaxPartySize; ++i) {
        layout.slots[i].sessionSlot = static_cast<uint8_t>(i);
        layout.slots[i].role = PartySlotRole::Empty;
    }

    const RosterMember* host = nullptr;
    std::vector<const RosterMember*> guests;
    for (const auto& m : roster) {
        if (!m.connected && !m.seatHeld) continue;
        if (m.isHost) {
            host = &m;
        } else {
            guests.push_back(&m);
        }
    }

    std::sort(guests.begin(), guests.end(), [](const RosterMember* a, const RosterMember* b) {
        if (a->joinOrder != b->joinOrder) return a->joinOrder < b->joinOrder;
        return a->playerId < b->playerId;
    });

    if (guests.size() > 3) {
        guests.resize(3);
    }

    if (!host) {
        layout.activeHumanCount = 0;
        return layout;
    }

    layout.activeHumanCount = static_cast<uint8_t>(1 + guests.size());

    // Slot 0: Host Arisen always
    layout.slots[0] = PartySlotAssignment{
        0, PartySlotRole::HostArisen, NetId{host->playerId, ActorKind::Arisen, 0}, host->playerId};

    if (guests.empty()) {
        // 1P Solo: Host Main Pawn in S1
        layout.slots[1] = PartySlotAssignment{
            1, PartySlotRole::HostMainPawn, NetId{host->playerId, ActorKind::MainPawn, 0}, host->playerId};
    } else if (guests.size() == 1) {
        // 2P: S0=Host, S1=HostPawn(AI), S2=P2, S3=P2Pawn(AI)
        layout.slots[1] = PartySlotAssignment{
            1, PartySlotRole::HostMainPawn, NetId{host->playerId, ActorKind::MainPawn, 0}, host->playerId};
        layout.slots[2] = PartySlotAssignment{
            2, PartySlotRole::GuestArisen, NetId{guests[0]->playerId, ActorKind::Arisen, 0}, guests[0]->playerId};
        layout.slots[3] = PartySlotAssignment{
            3, PartySlotRole::GuestMainPawn, NetId{guests[0]->playerId, ActorKind::MainPawn, 0}, guests[0]->playerId};
    } else if (guests.size() == 2) {
        // 3P: S0=Host, S1=HostPawn(AI), S2=P2, S3=P3 (P2 & P3 personal pawns parked as ghost speakers)
        layout.slots[1] = PartySlotAssignment{
            1, PartySlotRole::HostMainPawn, NetId{host->playerId, ActorKind::MainPawn, 0}, host->playerId};
        layout.slots[2] = PartySlotAssignment{
            2, PartySlotRole::GuestArisen, NetId{guests[0]->playerId, ActorKind::Arisen, 0}, guests[0]->playerId};
        layout.slots[3] = PartySlotAssignment{
            3, PartySlotRole::GuestArisen, NetId{guests[1]->playerId, ActorKind::Arisen, 0}, guests[1]->playerId};
        layout.displacedPawnOwners.push_back(guests[0]->playerId);
        layout.displacedPawnOwners.push_back(guests[1]->playerId);
    } else {
        // 4P: S0=Host, S1=P4 (HostPawn parked), S2=P2, S3=P3 (all 4 personal pawns parked as ghost speakers)
        layout.slots[1] = PartySlotAssignment{
            1, PartySlotRole::GuestArisen, NetId{guests[2]->playerId, ActorKind::Arisen, 0}, guests[2]->playerId};
        layout.slots[2] = PartySlotAssignment{
            2, PartySlotRole::GuestArisen, NetId{guests[0]->playerId, ActorKind::Arisen, 0}, guests[0]->playerId};
        layout.slots[3] = PartySlotAssignment{
            3, PartySlotRole::GuestArisen, NetId{guests[1]->playerId, ActorKind::Arisen, 0}, guests[1]->playerId};
        layout.displacedPawnOwners.push_back(host->playerId);
        layout.displacedPawnOwners.push_back(guests[0]->playerId);
        layout.displacedPawnOwners.push_back(guests[1]->playerId);
        layout.displacedPawnOwners.push_back(guests[2]->playerId);
    }

    std::sort(layout.displacedPawnOwners.begin(), layout.displacedPawnOwners.end());
    return layout;
}

LocalSlotMap computeLocalSlotMap(PlayerId localPlayerId, const PartyLayout& layout) {
    LocalSlotMap map{};
    const bool localPawnDisplaced =
        std::find(layout.displacedPawnOwners.begin(), layout.displacedPawnOwners.end(), localPlayerId) !=
        layout.displacedPawnOwners.end();
    map.localMainPawnMode = localPawnDisplaced ? MainPawnMode::ParkedGhostSpeaker : MainPawnMode::LiveAI;

    // E0: always local player's Arisen
    map.bindings.push_back(LocalSlotBinding{
        LocalEngineSlot::E0_LocalArisen,
        NetId{localPlayerId, ActorKind::Arisen, 0},
        PartySlotRole::GuestArisen,
        true,
        MainPawnMode::LiveAI,
    });
    // Correct role for host
    for (const auto& s : layout.slots) {
        if (s.ownerPlayerId == localPlayerId && s.netId.kind == ActorKind::Arisen) {
            map.bindings[0].role = s.role;
            break;
        }
    }

    // E1: always local player's save-bound Main Pawn (live AI or parked ghost speaker)
    map.bindings.push_back(LocalSlotBinding{
        LocalEngineSlot::E1_LocalMainPawn,
        NetId{localPlayerId, ActorKind::MainPawn, 0},
        map.bindings[0].role == PartySlotRole::HostArisen ? PartySlotRole::HostMainPawn : PartySlotRole::GuestMainPawn,
        true,
        map.localMainPawnMode,
    });
    for (const auto& s : layout.slots) {
        if (s.ownerPlayerId == localPlayerId && s.netId.kind == ActorKind::MainPawn) {
            map.bindings[1].role = s.role;
            break;
        }
    }

    // Gather remote seated actors (humans first, then AI pawns).
    std::vector<PartySlotAssignment> remotes;
    for (const auto& s : layout.slots) {
        if (s.role == PartySlotRole::Empty) continue;
        if (s.ownerPlayerId == localPlayerId && (s.netId.kind == ActorKind::Arisen || s.netId.kind == ActorKind::MainPawn)) {
            continue;
        }
        remotes.push_back(s);
    }

    std::stable_sort(remotes.begin(), remotes.end(), [](const PartySlotAssignment& a, const PartySlotAssignment& b) {
        const bool aHuman = (a.role == PartySlotRole::HostArisen || a.role == PartySlotRole::GuestArisen);
        const bool bHuman = (b.role == PartySlotRole::HostArisen || b.role == PartySlotRole::GuestArisen);
        if (aHuman != bHuman) return aHuman > bHuman;
        return a.sessionSlot < b.sessionSlot;
    });

    const std::array<LocalEngineSlot, 3> remoteSeats = {
        LocalEngineSlot::E2_SupportPawn1,
        LocalEngineSlot::E3_SupportPawn2,
        LocalEngineSlot::X_ExtraPuppet,
    };

    for (size_t i = 0; i < remotes.size() && i < remoteSeats.size(); ++i) {
        if (remoteSeats[i] == LocalEngineSlot::X_ExtraPuppet) {
            map.usesExtraPuppetX = true;
        }
        map.bindings.push_back(LocalSlotBinding{
            remoteSeats[i],
            remotes[i].netId,
            remotes[i].role,
            false,
            MainPawnMode::LiveAI,
        });
    }

    return map;
}

void ReseatingBarrier::begin(Epoch newEpoch, const PartyLayout& layout, const std::vector<PlayerId>& requiredPeers,
                            Epoch currentEpoch, const PartyLayout& currentLayout, SessionState currentState,
                            uint64_t nowMs, uint64_t timeoutMs) {
    // A newer prepare can supersede an outstanding guest prepare. Preserve the committed state.
    if (!active) {
        previousEpoch = currentEpoch;
        previousLayout = currentLayout;
        previousState = currentState;
    }
    deadlineMs = nowMs + std::min(timeoutMs, std::numeric_limits<uint64_t>::max() - nowMs);
    active = true;
    localGuestAcked = false;
    failed = false;
    failureReason.clear();
    pendingEpoch = newEpoch;
    pendingLayout = layout;
    acks.clear();
    for (PlayerId id : requiredPeers) {
        acks[id] = false;
    }
}

bool ReseatingBarrier::recordAck(PlayerId peer, Epoch epoch, bool ok, const std::string& error) {
    if (!active || failed || epoch != pendingEpoch) return false;
    auto it = acks.find(peer);
    if (it == acks.end()) return false;
    if (!ok) {
        failed = true;
        failureReason = error;
        return false;
    }
    it->second = true;
    for (const auto& [id, acked] : acks) {
        (void)id;
        if (!acked) return false;
    }
    return true;
}

void ReseatingBarrier::clear() noexcept {
    active = false;
    localGuestAcked = false;
    previousEpoch = 0;
    previousState = SessionState::Solo;
    previousLayout = {};
    pendingEpoch = 0;
    pendingLayout = {};
    deadlineMs = 0;
    failed = false;
    failureReason.clear();
    acks.clear();
}

SessionStateMachine::SessionStateMachine(SessionConfig cfg) : cfg_(cfg) {}

void SessionStateMachine::beginArming() {
    if (state_ != SessionState::Solo) return;
    backupVerified_ = false;
    state_ = SessionState::Arming;
}

bool SessionStateMachine::onBackupVerified(bool ok) {
    if (state_ != SessionState::Arming) return false;
    backupVerified_ = ok;
    if (!ok) {
        state_ = SessionState::Solo;
        return false;
    }
    return true;
}

bool SessionStateMachine::enterLobby(SessionId sessionId, PlayerId localPlayerId, bool isHost) {
    if (!backupVerified_ || state_ != SessionState::Arming) return false;
    sessionId_ = sessionId;
    localPlayerId_ = localPlayerId;
    isHost_ = isHost;
    epoch_ = 1;
    highestAttemptedEpoch_ = epoch_;
    state_ = SessionState::Lobby;
    return true;
}

void SessionStateMachine::beginHandshake() {
    if (state_ != SessionState::Lobby) return;
    state_ = SessionState::Handshake;
}

bool SessionStateMachine::onWelcomeReceived(const WelcomeMsg& welcome) {
    if (isHost_ || state_ != SessionState::Handshake || sessionId_ != 0 ||
        welcome.sessionId == 0 || welcome.assignedPlayerId <= 1 || welcome.epoch == 0) return false;
    sessionId_ = welcome.sessionId;
    localPlayerId_ = welcome.assignedPlayerId;
    epoch_ = highestAttemptedEpoch_ = welcome.epoch;
    onHandshakeComplete();
    return true;
}

void SessionStateMachine::onHandshakeComplete() {
    if (state_ != SessionState::Handshake) return;
    state_ = SessionState::ProfileExchange;
}

void SessionStateMachine::onProfilesExchanged() {
    if (state_ != SessionState::ProfileExchange) return;
    state_ = SessionState::Staging;
}

bool SessionStateMachine::markStageReady(PlayerId playerId) {
    auto* m = findMemberMutable(playerId);
    if (!m) return false;
    m->stageReady = true;
    return true;
}

bool SessionStateMachine::allMembersStageReady() const {
    if (roster_.empty()) return false;
    for (const auto& m : roster_) {
        if (m.connected && !m.stageReady) return false;
    }
    return true;
}

bool SessionStateMachine::activate() {
    if (!backupVerified_ || state_ != SessionState::Staging) return false;
    layout_ = computeLayout(roster_);
    layoutDirty_ = false;
    refreshLocalSlots();
    state_ = SessionState::Active;
    return true;
}

void SessionStateMachine::rosterChanged() {
    if (state_ == SessionState::Active || state_ == SessionState::Reseating) {
        layoutDirty_ = true;
        return;
    }
    layout_ = computeLayout(roster_);
    refreshLocalSlots();
}

void SessionStateMachine::memberUnavailable(PlayerId id) {
    if (state_ == SessionState::Active) layoutDirty_ = true;
    if (barrier_.active && barrier_.acks.contains(id)) {
        barrier_.failed = true;
        barrier_.failureReason = "Required member unavailable";
    }
}

bool SessionStateMachine::addMember(const RosterMember& member) {
    if (findMember(member.playerId) != nullptr) return false;
    size_t occupiedSeats = 0;
    for (const auto& m : roster_) {
        if (m.connected || m.seatHeld) ++occupiedSeats;
    }
    if (occupiedSeats >= kMaxPartySize) return false;

    RosterMember copy = member;
    if (copy.joinOrder == 0) {
        copy.joinOrder = nextJoinOrder_++;
    } else if (copy.joinOrder >= nextJoinOrder_) {
        nextJoinOrder_ = copy.joinOrder + 1;
    }
    roster_.push_back(std::move(copy));
    rosterChanged();
    return true;
}

bool SessionStateMachine::markDisconnected(PlayerId playerId, uint64_t nowMs) {
    auto* m = findMemberMutable(playerId);
    if (!m || !m->connected) return false;
    m->connected = false;
    m->seatHeld = true;
    m->disconnectedAtMs = nowMs;
    memberUnavailable(playerId);
    return true;
}

bool SessionStateMachine::tryReconnect(PlayerId playerId, uint64_t token, PeerId newPeerId, uint64_t nowMs) {
    auto* m = findMemberMutable(playerId);
    if (!m || (!m->connected && !m->seatHeld)) return false;
    if (!isValidReconnectToken(token) || m->reconnectToken != token) return false;
    if (m->seatHeld && (nowMs < m->disconnectedAtMs || nowMs - m->disconnectedAtMs > cfg_.reconnectHoldMs)) {
        return false;
    }
    m->connected = true;
    m->seatHeld = false;
    m->peerId = newPeerId;
    m->lastPacketMs = nowMs;
    m->disconnectedAtMs = 0;
    layoutDirty_ = true;
    if (state_ == SessionState::Reseating && barrier_.active) {
        barrier_.failed = true;
        barrier_.failureReason = "member_reconnected_during_reseat";
    }
    return true;
}

bool SessionStateMachine::removeMember(PlayerId playerId) {
    const auto it = std::remove_if(roster_.begin(), roster_.end(),
        [playerId](const RosterMember& m) { return m.playerId == playerId; });
    if (it == roster_.end()) return false;
    roster_.erase(it, roster_.end());
    memberUnavailable(playerId);
    rosterChanged();
    return true;
}

void SessionStateMachine::recordPacketReceived(PlayerId playerId, uint64_t nowMs) {
    if (auto* m = findMemberMutable(playerId)) {
        m->lastPacketMs = nowMs;
    }
}

void SessionStateMachine::recordHostPacketReceived(uint64_t nowMs) noexcept {
    if (isHost_) return;
    lastHostPacketMs_ = nowMs;
    hostTimedOut_ = false;
}

std::vector<PlayerId> SessionStateMachine::tick(uint64_t nowMs) {
    return tickDetailed(nowMs).evicted;
}

SessionTickResult SessionStateMachine::tickDetailed(uint64_t nowMs) {
    SessionTickResult result;
    checkBarrierTimeout(nowMs);
    if (!isHost_ && epoch_ != 0 && state_ != SessionState::Draining && state_ != SessionState::Restoring) {
        if (!lastHostPacketMs_) lastHostPacketMs_ = nowMs;
        if (nowMs >= *lastHostPacketMs_ && nowMs - *lastHostPacketMs_ >= cfg_.hostTimeoutMs) {
            hostTimedOut_ = true;
        }
    }
    for (auto& m : roster_) {
        if (m.isHost) continue;
        if (m.connected && m.lastPacketMs > 0 && nowMs >= m.lastPacketMs &&
            nowMs - m.lastPacketMs >= cfg_.idleTimeoutMs) {
            markDisconnected(m.playerId, nowMs);
            result.idledOut.push_back(m.playerId);
        }
        if (!m.connected && m.seatHeld && nowMs >= m.disconnectedAtMs &&
            nowMs - m.disconnectedAtMs >= cfg_.reconnectHoldMs) {
            result.evicted.push_back(m.playerId);
        }
    }
    for (PlayerId id : result.evicted) {
        (void)removeMember(id);
    }
    return result;
}

bool SessionStateMachine::beginReseat(Epoch newEpoch, uint64_t nowMs, uint64_t timeoutMs) {
    if (!isHost_ || !backupVerified_) return false;
    if (state_ != SessionState::Active && state_ != SessionState::Staging) return false;
    if (newEpoch <= highestAttemptedEpoch_) return false;
    const PartyLayout pending = computeLayout(roster_);
    std::vector<PlayerId> required;
    for (const auto& m : roster_) {
        if (m.connected) required.push_back(m.playerId);
    }
    barrier_.begin(newEpoch, pending, required, epoch_, layout_, state_, nowMs, timeoutMs);
    highestAttemptedEpoch_ = newEpoch;
    state_ = SessionState::Reseating;
    return true;
}

bool SessionStateMachine::onReseatPrepareReceived(const ReseatPrepareMsg& msg, uint64_t nowMs) {
    // The first guest prepare establishes the initial layout. Rollback returns to Staging.
    if (isHost_ || (state_ != SessionState::Staging && state_ != SessionState::Active &&
                    state_ != SessionState::Reseating)) return false;
    if (msg.newEpoch <= highestAttemptedEpoch_) return false;
    PartyLayout pending{};
    pending.activeHumanCount = msg.activeHumanCount;
    pending.slots = msg.slots;
    if (msg.activeHumanCount == 3) {
        for (const auto& s : msg.slots) {
            if (s.role == PartySlotRole::GuestArisen) pending.displacedPawnOwners.push_back(s.ownerPlayerId);
        }
    } else if (msg.activeHumanCount >= 4) {
        for (const auto& s : msg.slots) {
            if (s.role == PartySlotRole::HostArisen || s.role == PartySlotRole::GuestArisen) {
                pending.displacedPawnOwners.push_back(s.ownerPlayerId);
            }
        }
    }
    std::sort(pending.displacedPawnOwners.begin(), pending.displacedPawnOwners.end());
    barrier_.begin(msg.newEpoch, pending, {}, epoch_, layout_, state_, nowMs);
    highestAttemptedEpoch_ = msg.newEpoch;
    state_ = SessionState::Reseating;
    return true;
}

void SessionStateMachine::markLocalReseatAcked() {
    if (!isHost_ && barrier_.active) barrier_.localGuestAcked = true;
}

bool SessionStateMachine::checkBarrierTimeout(uint64_t nowMs) {
    if (!barrier_.active || nowMs < barrier_.deadlineMs) return false;
    // After voting yes, the guest must wait for the host's decision. tick still tracks host loss.
    if (!isHost_ && barrier_.localGuestAcked) return false;
    if (!barrier_.failed) {
        barrier_.failed = true;
        barrier_.failureReason = "Reseat timed out";
    }
    return true;
}

bool SessionStateMachine::recordReseatAck(PlayerId playerId, Epoch epoch, bool ok, const std::string& error) {
    return barrier_.recordAck(playerId, epoch, ok, error);
}

bool SessionStateMachine::commitReseat() {
    if (state_ != SessionState::Reseating || !barrier_.active || barrier_.failed) return false;
    for (const auto& ack : barrier_.acks) {
        if (!ack.second) return false;
    }
    epoch_ = barrier_.pendingEpoch;
    layout_ = barrier_.pendingLayout;
    layoutDirty_ = isHost_ && layout_ != computeLayout(roster_);
    barrier_.clear();
    refreshLocalSlots();
    state_ = SessionState::Active;
    return true;
}

void SessionStateMachine::rollbackReseat() {
    if (state_ != SessionState::Reseating || !barrier_.active) return;
    epoch_ = barrier_.previousEpoch;
    layout_ = barrier_.previousLayout;
    state_ = barrier_.previousState;
    barrier_.clear();
    refreshLocalSlots();
}

void SessionStateMachine::beginDraining() {
    barrier_.clear();
    state_ = SessionState::Draining;
}

void SessionStateMachine::beginRestoring() {
    barrier_.clear();
    state_ = SessionState::Restoring;
}

void SessionStateMachine::completeRestoreToSolo() {
    roster_.clear();
    layout_ = PartyLayout{};
    localSlots_ = LocalSlotMap{};
    barrier_.clear();
    sessionId_ = 0;
    localPlayerId_ = kInvalidPlayerId;
    isHost_ = false;
    backupVerified_ = false;
    hostTimedOut_ = false;
    lastHostPacketMs_.reset();
    highestAttemptedEpoch_ = 0;
    layoutDirty_ = false;
    nextJoinOrder_ = 1;
    epoch_ = 0;
    state_ = SessionState::Solo;
}

void SessionStateMachine::refreshLocalSlots() {
    if (localPlayerId_ != kInvalidPlayerId) {
        localSlots_ = computeLocalSlotMap(localPlayerId_, layout_);
    }
}

const RosterMember* SessionStateMachine::findMember(PlayerId id) const noexcept {
    for (const auto& m : roster_) {
        if (m.playerId == id) return &m;
    }
    return nullptr;
}

RosterMember* SessionStateMachine::findMemberMutable(PlayerId id) noexcept {
    for (auto& m : roster_) {
        if (m.playerId == id) return &m;
    }
    return nullptr;
}

const char* toString(SessionState state) noexcept {
    switch (state) {
    case SessionState::Solo: return "Solo";
    case SessionState::Arming: return "Arming";
    case SessionState::Lobby: return "Lobby";
    case SessionState::Handshake: return "Handshake";
    case SessionState::ProfileExchange: return "ProfileExchange";
    case SessionState::Staging: return "Staging";
    case SessionState::Active: return "Active";
    case SessionState::Reseating: return "Reseating";
    case SessionState::Draining: return "Draining";
    case SessionState::Restoring: return "Restoring";
    }
    return "Unknown";
}

} // namespace ddcoop
