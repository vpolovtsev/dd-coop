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
    uint32_t snapshotRateHz{20};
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
    uint64_t voiceGrantsApplied{0};
    uint64_t rewardsApplied{0};
    uint64_t profilesApplied{0};
    uint64_t enemySnapshotsSent{0};
    uint64_t enemySnapshotsReceived{0};
    uint64_t hitsApplied{0};
    uint64_t climbStatesApplied{0};
    uint64_t lootDropsApplied{0};
    uint64_t questsSynced{0};
    uint64_t rejectedSpoofs{0};
    uint64_t retiredLatePackets{0};
    std::vector<std::string> errors;
};

class CoopSessionRunner {
public:
    CoopSessionRunner(ITransport& transport, IGameAdapter& adapter, SessionRunnerConfig cfg = {});

    bool start(uint64_t nowMs, bool backupVerified, const CanonicalPartySnapshot& canonicalBaseline);
    void tick(uint64_t nowMs);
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
    bool upsertHostEnemy(const EnemySnapshotMsg& snap);
    std::optional<float> hostEnemyHp(NetId id) const noexcept;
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
    void streamActors(uint64_t elapsedMs);
    bool grantVoice(const VoiceIntentMsg& intent, uint32_t nonce);
    void playVoice(const VoiceGrantMsg& grant);
    bool applyHit(const HitIntentMsg& intent, uint32_t nonce);
    bool applyKill(const EnemyKilledMsg& msg);
    bool applyLoot(const InstancedLootDropMsg& msg);
    bool applyQuest(const QuestSyncEventMsg& msg);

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
    struct KillContext { bool parked, nativeCredited; };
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
    std::optional<MainPawnMode> pawnMode_;
    uint32_t connectionNonce_;
    uint64_t tokenCounter_{0};
    PlayerId nextPlayerId_{2};
    EventId nextAttack_{1};
    UtteranceId nextUtterance_{1};
    uint64_t startMs_{0};
    uint64_t nowMs_{0};
    uint64_t lastPingMs_{0};
    uint64_t lastSnapshotFrame_{0};
    uint64_t lastEnemyFrame_{0};
    SimTick tickOffset_{0};
    SimTick simTick_{0};
};

} // namespace ddcoop
