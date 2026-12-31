#pragma once

#include "ddcoop/game_adapter.hpp"
#include "ddcoop/ingress.hpp"
#include "ddcoop/reliability.hpp"
#include "ddcoop/replication.hpp"
#include "ddcoop/save_guard.hpp"
#include "ddcoop/transport.hpp"

#include <array>
#include <deque>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ddcoop {

struct SessionRunnerConfig {
    bool isHost{true};
    GameBuildId build{};
    PlayerId requestedPlayerId{1};
    PeerId hostPeerId{kInvalidPeerId};
    std::string playerName;
    std::string pawnName;
    uint32_t pawnVoiceTypeId{1};
    int16_t pawnPitchQ8{0};
    uint64_t reconnectToken{0};
    uint32_t connectionNonce{1};
    std::string dirtyMarkerPath;
    bool hostSpeaksIn3P{false};
    QuestSyncPolicy questPolicy{QuestSyncPolicy::MatchingForwardSafe};
    SessionConfig sessionCfg{};
    uint32_t snapshotRateHz{30};
    uint32_t simTickRateHz{30};
    std::function<uint64_t()> tokenGenerator;
};

struct SessionRunnerStatus {
    SessionState state{SessionState::Solo};
    Epoch epoch{0};
    SessionId sessionId{0};
    PlayerId localPlayerId{kInvalidPlayerId};
    bool isHost{false};
    uint8_t activeHumanCount{0};
    std::array<PartySlotRole, kMaxPartySize> slotRoles{};
    MainPawnMode localMainPawnMode{MainPawnMode::LiveAI};
    bool usesExtraPuppetX{false};
    bool hostSpeaksIn3P{false};
    SaveSanitizerPhase saveSanitizerPhase{SaveSanitizerPhase::Idle};
    bool riftUploadsBlocked{false};
    uint32_t connectedPeers{0};
    uint32_t spawnedPuppets{0};
    uint64_t packetsSent{0};
    uint64_t packetsReceived{0};
    uint64_t packetsRetransmitted{0};
    uint64_t snapshotsSent{0};
    uint64_t snapshotsReceived{0};
    uint64_t actorSnapshotsSent{0};
    uint64_t actorSnapshotsReceived{0};
    uint64_t snapshotsWithoutPuppet{0};
    uint64_t snapshotsInvalidSample{0};
    uint64_t voiceGrantsApplied{0};
    uint64_t rewardsApplied{0};
    uint64_t profilesApplied{0};
    uint64_t profilesReceived{0};
    uint64_t profilesRejected{0};
    uint64_t enemySnapshotsSent{0};
    uint64_t enemySnapshotsReceived{0};
    uint64_t hitsApplied{0};
    uint64_t climbStatesApplied{0};
    uint64_t lootDropsApplied{0};
    uint64_t questsSynced{0};
    uint64_t worldStatesApplied{0};
    uint64_t dialogueEventsApplied{0};
    uint64_t itemPickupsApplied{0};
    uint64_t rewardDupsApplied{0};
    uint64_t rejectedSpoofs{0};
    uint64_t retiredLatePackets{0};
    uint64_t enemyDeathsApplied{0};
    std::vector<std::string> errors;
};

class CoopSessionRunner {
public:
    CoopSessionRunner(ITransport& transport, IGameAdapter& adapter, SessionRunnerConfig cfg = {});

    bool start(uint64_t nowMs, bool backupVerified, const CanonicalPartySnapshot& canonicalBaseline);
    void tick(uint64_t nowMs);
    // Advance session with a sub-millisecond monotonic clock (e.g. QPC / steady_clock in ms)
    // in the same millisecond epoch passed to start().
    void tickHighRes(double nowMs);
    // Supply a sub-millisecond monotonic render clock (any origin) to drive smooth 60+ FPS
    // interpolation and snapshot cadence when callers still invoke tick(uint64_t nowMs).
    void setRenderClockMs(double nowMs) noexcept;
    void stop(uint64_t nowMs);
    bool isRunning() const noexcept;
    SessionRunnerStatus status() const;
    uint64_t reconnectToken() const noexcept { return cfg_.reconnectToken; }
    void setHostSpeaksIn3P(bool enabled) noexcept { cfg_.hostSpeaksIn3P = enabled; }
    bool hostSpeaksIn3P() const noexcept { return cfg_.hostSpeaksIn3P; }

    bool submitLocalVoiceIntent(VoiceTriggerClass trigger, VoicePriority priority, LineKey lineKey,
                                NetId subjectNetId = {}, bool fromLiveAiPawn = false);
    bool submitLocalHitIntent(NetId targetNetId, uint32_t skillOrAttackId, uint32_t hitZoneId,
                              float rawDamageEstimate, Vec3 hitPoint);
    bool submitLocalActionEvent(uint32_t actionId, uint32_t subActionId, Vec3 aimDir);
    bool submitLocalClimbState(NetId targetEnemyNetId, uint32_t boneId, Vec3 localOffset, bool attached);
    bool refreshLocalProfiles();
    bool emitEnemyKilled(const EnemyKilledMsg& msg);
    bool emitInstancedLoot(const InstancedLootDropMsg& msg);
    bool emitQuestSync(const QuestSyncEventMsg& msg);
    bool emitWorldStateSync(const WorldStateSyncMsg& msg);
    bool emitDialogueEvent(const DialogueEventMsg& msg);
    bool submitItemPickupDup(int32_t itemId, int32_t count, uint8_t sourceType);
    bool submitRewardDup(uint8_t kind, uint32_t amount, uint32_t secondaryAmount = 0);
    bool upsertHostEnemy(const EnemySnapshotMsg& snap);
    std::optional<float> hostEnemyHp(NetId id) const noexcept;
    SimTick currentSimTick() const noexcept { return simTick_; }
    double currentFractionalTick() const noexcept { return fractionalTick_; }
    SimTick clockTickOffset() const noexcept { return tickOffset_; }
    double clockOffsetTicks() const noexcept { return clockOffsetTicks_; }
    double clockOffsetTargetTicks() const noexcept { return clockOffsetTargetTicks_; }
    uint32_t smoothedRttMs() const noexcept { return static_cast<uint32_t>(rttEmaMs_ + 0.5); }
    bool notifyLocalSaveBegin(const PartySaveView& view, std::string& error);
    bool notifyLocalSaveEnd(bool writeSucceeded);
    SaveSanitizerPhase saveSanitizerPhase() const;

private:
    struct Puppet {
        ActorHandle handle;
        LocalEngineSlot slot;
        InterpolationBuffer buffer;
        std::optional<ActionEventMsg> action;
    };

    uint64_t nextToken();
    void error(std::string message);
    void restore();
    void registerLocalProfiles();
    void sendProfiles(PeerId peer);
    void updateProfile(PlayerId id);
    void clearProfiles(PlayerId id);
    void forgetPlayer(PlayerId id);
    void retireChannel(PeerId peer, bool closeTransport);
    void disconnect(PeerId peer, bool voluntary);
    bool transmit(PeerId peer, const std::vector<std::byte>& packet);
    template<class T> void send(PeerId peer, const T& msg, Channel channel = Channel::Events);
    template<class T> void broadcast(const T& msg, Channel channel = Channel::Events, PeerId except = kInvalidPeerId);
    bool acceptHandshake(const Datagram& datagram);
    bool receive(const Datagram& datagram);
    bool dispatch(PeerId peer, std::span<const std::byte> payload, Channel channel, uint16_t innerType = 0);
    void driveReseat();
    void reconcile();
    void tickInternal(uint64_t nowMs, double elapsedMsDouble);
    void updateClockState() noexcept;
    void slewClockOffset(double dtMs) noexcept;
    void streamActors(double elapsedMs);
    bool grantVoice(const VoiceIntentMsg& intent, uint32_t nonce);
    void playVoice(const VoiceGrantMsg& grant);
    bool applyHit(const HitIntentMsg& intent, uint32_t nonce);
    bool applyKill(const EnemyKilledMsg& msg);
    bool applyLoot(const InstancedLootDropMsg& msg);
    bool applyQuest(const QuestSyncEventMsg& msg);
    bool applyItemPickupDup(const ItemPickupDupMsg& msg, PeerId fromPeer, uint32_t nonce);
    bool applyRewardDup(const RewardDupMsg& msg, PeerId fromPeer, uint32_t nonce);

    ITransport& transport_;
    IGameAdapter& adapter_;
    SessionRunnerConfig cfg_;
    SessionStateMachine session_;
    SessionRunnerStatus counters_;
    PreSaveSanitizer sanitizer_;
    IngressValidator ingress_;
    ProgressionTracker progression_;
    std::unordered_set<EventId> emittedKillEvents_;
    std::deque<EnemyKilledMsg> pendingRetryKills_;
    // A retry can outlive the enemy slot or a party reseat.
    struct KillContext { bool parked, nativeCredited, deathApplied; };
    std::unordered_map<EventId, KillContext> retryKillContext_;
    EnemyAuthorityRegistry enemies_;
    VoiceArbiter voice_;
    std::unordered_map<PeerId, PeerReliabilityChannel> channels_;
    std::unordered_map<PlayerId, uint64_t> stagingSinceMs_;
    std::deque<std::pair<PeerId, uint32_t>> retired_;
    std::vector<RosterMember> departed_;
    std::unordered_map<NetId, CharacterProfileMsg, NetIdHash> characters_;
    std::unordered_map<PlayerId, PawnVoiceProfileMsg> pawnVoices_;
    std::unordered_map<NetId, Puppet, NetIdHash> puppets_;
    std::unordered_map<uint32_t, uint32_t> questStages_;
    std::optional<WorldStateSyncMsg> lastWorldState_;
    EventId nextLocalDupEventId_{1};
    struct DupNonceKey {
        PlayerId originPlayerId{kInvalidPlayerId};
        uint32_t connectionNonce{0};
        EventId eventId{0};
        bool operator==(const DupNonceKey&) const noexcept = default;
    };
    struct DupNonceKeyHash {
        size_t operator()(const DupNonceKey& k) const noexcept {
            const uint64_t owner = (static_cast<uint64_t>(k.originPlayerId) << 32) | k.connectionNonce;
            const uint64_t h = std::hash<uint64_t>{}(owner);
            return static_cast<size_t>(h ^ (std::hash<EventId>{}(k.eventId) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2)));
        }
    };
    std::unordered_set<DupNonceKey, DupNonceKeyHash> seenHostPickupIntents_;
    std::deque<DupNonceKey> seenHostPickupOrder_;
    std::unordered_set<DupNonceKey, DupNonceKeyHash> seenHostRewardIntents_;
    std::deque<DupNonceKey> seenHostRewardOrder_;
    std::optional<MainPawnMode> pawnMode_;
    uint32_t connectionNonce_;
    uint64_t tokenCounter_{0};
    PlayerId nextPlayerId_{2};
    EventId nextAttack_{1};
    UtteranceId nextUtterance_{1};
    uint64_t startMs_{0};
    uint64_t nowMs_{0};
    uint64_t lastPingMs_{0};
    uint64_t lastPongClientTimeMs_{0};
    uint64_t lastSnapshotFrame_{0};
    uint64_t lastEnemyFrame_{0};
    SimTick tickOffset_{0};
    SimTick simTick_{0};
    double startHighResMs_{0.0};
    double nowHighResMs_{0.0};
    double lastElapsedHighResMs_{0.0};
    double lastPingHighResMs_{0.0};
    double renderClockOriginMs_{0.0};
    double renderClockNowMs_{0.0};
    double baseTicks_{0.0};
    double fractionalTick_{0.0};
    double clockOffsetTicks_{0.0};
    double clockOffsetTargetTicks_{0.0};
    double rttEmaMs_{0.0};
    bool hasRttSample_{false};
    bool highResClockActive_{false};
    bool hasLastElapsedHighRes_{false};
    bool hasHighResPing_{false};
    bool hasRenderClock_{false};
    bool renderClockUpdated_{false};
};

} // namespace ddcoop
