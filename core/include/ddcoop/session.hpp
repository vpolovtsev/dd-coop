#pragma once

#include "ddcoop/protocol.hpp"
#include "ddcoop/types.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace ddcoop {

enum class SessionState : uint8_t {
    Solo = 0,
    Arming = 1,
    Lobby = 2,
    Handshake = 3,
    ProfileExchange = 4,
    Staging = 5,
    Active = 6,
    Reseating = 7,
    Draining = 8,
    Restoring = 9,
};

enum class LocalEngineSlot : uint8_t {
    E0_LocalArisen = 0,
    E1_LocalMainPawn = 1,
    E2_SupportPawn1 = 2,
    E3_SupportPawn2 = 3,
    X_ExtraPuppet = 4,
};

enum class MainPawnMode : uint8_t {
    LiveAI = 0,
    ParkedGhostSpeaker = 1,
};

struct RosterMember {
    PlayerId playerId{kInvalidPlayerId};
    PeerId peerId{kInvalidPeerId};
    std::string displayName;
    std::string pawnName;
    uint64_t joinOrder{0};
    uint64_t reconnectToken{0};
    bool isHost{false};
    bool connected{true};
    bool profileReady{false};
    bool stageReady{false};
    uint64_t lastPacketMs{0};
    uint64_t disconnectedAtMs{0};
    bool seatHeld{false};
};

struct PartyLayout {
    uint8_t activeHumanCount{1};
    std::array<PartySlotAssignment, kMaxPartySize> slots{};
    std::vector<PlayerId> displacedPawnOwners; // Owners whose personal Main Pawn is parked (ghost speaker)

    bool operator==(const PartyLayout& other) const noexcept;
    bool operator!=(const PartyLayout& other) const noexcept { return !(*this == other); }
};

struct LocalSlotBinding {
    LocalEngineSlot engineSlot{LocalEngineSlot::E0_LocalArisen};
    NetId netId{};
    PartySlotRole role{PartySlotRole::Empty};
    bool isLocal{false};
    MainPawnMode pawnMode{MainPawnMode::LiveAI};
};

struct LocalSlotMap {
    MainPawnMode localMainPawnMode{MainPawnMode::LiveAI};
    std::vector<LocalSlotBinding> bindings;
    bool usesExtraPuppetX{false};
};

// Pure layout function implementing the exact 1P/2P/3P/4P rules:
//   1P: S0=Host, S1=HostPawn(AI)
//   2P: S0=Host, S1=HostPawn(AI), S2=P2, S3=P2Pawn(AI)
//   3P: S0=Host, S1=HostPawn(AI), S2=P2, S3=P3
//   4P: S0=Host, S1=P4 (HostPawn parked), S2=P2, S3=P3
PartyLayout computeLayout(const std::vector<RosterMember>& roster);

// Maps a session-wide PartyLayout into a specific player's local engine slots (E0, E1, E2, E3, X).
LocalSlotMap computeLocalSlotMap(PlayerId localPlayerId, const PartyLayout& layout);

struct ReseatingBarrier {
    bool active{false};
    Epoch previousEpoch{0};
    PartyLayout previousLayout{};
    SessionState previousState{SessionState::Solo};
    uint64_t deadlineMs{0};
    Epoch pendingEpoch{0};
    PartyLayout pendingLayout{};
    std::unordered_map<PlayerId, bool> acks;
    bool localGuestAcked{false};
    bool failed{false};
    std::string failureReason;

    void begin(Epoch newEpoch, const PartyLayout& layout, const std::vector<PlayerId>& requiredPeers,
               Epoch currentEpoch, const PartyLayout& currentLayout, SessionState currentState,
               uint64_t nowMs = 0, uint64_t timeoutMs = 5000);
    // Returns true once all required peers acked OK.
    bool recordAck(PlayerId peer, Epoch epoch, bool ok, const std::string& error);
    void clear() noexcept;
};

struct SessionConfig {
    uint64_t idleTimeoutMs{15000};
    uint64_t reconnectHoldMs{60000};
    bool hostSpeaksIn3P{false};
    uint64_t hostTimeoutMs{20000};
};

struct SessionTickResult {
    std::vector<PlayerId> idledOut;
    std::vector<PlayerId> evicted;
};

class SessionStateMachine {
public:
    explicit SessionStateMachine(SessionConfig cfg = {});

    SessionState state() const noexcept { return state_; }
    Epoch epoch() const noexcept { return epoch_; }
    SessionId sessionId() const noexcept { return sessionId_; }
    PlayerId localPlayerId() const noexcept { return localPlayerId_; }
    bool isHost() const noexcept { return isHost_; }
    bool isHostTimedOut() const noexcept { return hostTimedOut_; }
    bool isLayoutDirty() const noexcept { return layoutDirty_; }
    Epoch highestAttemptedEpoch() const noexcept { return highestAttemptedEpoch_; }
    const PartyLayout& layout() const noexcept { return layout_; }
    const LocalSlotMap& localSlots() const noexcept { return localSlots_; }
    const std::vector<RosterMember>& roster() const noexcept { return roster_; }
    const ReseatingBarrier& barrier() const noexcept { return barrier_; }

    // Verification authorizes enterLobby while still Arming. Only Staging can activate.
    void beginArming();
    bool onBackupVerified(bool ok);
    bool enterLobby(SessionId sessionId, PlayerId localPlayerId, bool isHost);
    void beginHandshake();
    bool onWelcomeReceived(const WelcomeMsg& welcome);
    void onHandshakeComplete();
    void onProfilesExchanged();
    bool markStageReady(PlayerId playerId);
    bool allMembersStageReady() const;
    bool activate();

    // Roster management (host-driven, deterministic ordering)
    bool addMember(const RosterMember& member);
    bool markDisconnected(PlayerId playerId, uint64_t nowMs);
    bool tryReconnect(PlayerId playerId, uint64_t token, PeerId newPeerId, uint64_t nowMs);
    bool removeMember(PlayerId playerId);
    void recordPacketReceived(PlayerId playerId, uint64_t nowMs);
    void recordHostPacketReceived(uint64_t nowMs) noexcept;

    // Periodic tick for idle detection and held-seat expiry.
    SessionTickResult tickDetailed(uint64_t nowMs);
    // Returns list of playerIds whose held seats expired and were evicted.
    std::vector<PlayerId> tick(uint64_t nowMs);

    // Two-phase reseating barrier
    bool beginReseat(Epoch newEpoch, uint64_t nowMs = 0, uint64_t timeoutMs = 5000);
    bool onReseatPrepareReceived(const ReseatPrepareMsg& msg, uint64_t nowMs = 0);
    // Call after sending a positive guest ACK for the current prepare.
    void markLocalReseatAcked();
    bool checkBarrierTimeout(uint64_t nowMs);
    bool recordReseatAck(PlayerId playerId, Epoch epoch, bool ok, const std::string& error);
    bool commitReseat();
    void rollbackReseat();

    // Shutdown / restore
    void beginDraining();
    void beginRestoring();
    void completeRestoreToSolo();

    // Rebuild local slot mapping after layout or local player ID changes.
    void refreshLocalSlots();

    const RosterMember* findMember(PlayerId id) const noexcept;
    RosterMember* findMemberMutable(PlayerId id) noexcept;

private:
    void rosterChanged();
    void memberUnavailable(PlayerId id);

    SessionConfig cfg_{};
    SessionState state_{SessionState::Solo};
    SessionId sessionId_{0};
    PlayerId localPlayerId_{kInvalidPlayerId};
    bool isHost_{false};
    bool backupVerified_{false};
    bool layoutDirty_{false};
    bool hostTimedOut_{false};
    std::optional<uint64_t> lastHostPacketMs_;
    Epoch epoch_{0};
    Epoch highestAttemptedEpoch_{0};
    uint64_t nextJoinOrder_{1};
    std::vector<RosterMember> roster_;
    PartyLayout layout_{};
    LocalSlotMap localSlots_{};
    ReseatingBarrier barrier_{};
};

const char* toString(SessionState state) noexcept;

} // namespace ddcoop
