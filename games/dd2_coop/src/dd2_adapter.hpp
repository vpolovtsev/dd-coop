#pragma once

#include "ddcoop/game_adapter.hpp"
#include "ddcoop/replication.hpp"
#include "ddcoop/platform/spatial_voice.hpp"
#include "dd2_save_gate.hpp"
#include "tdb_probe.hpp"

#include <deque>
#include <unordered_map>
#include <unordered_set>

namespace ddcoop::dd2 {

struct WorldStatus {
    bool manualPlayerPresent{}, mainPawnPresent{};
    unsigned supportPawnsCount{};
    ActorStateSample local{}, mainPawn{};
    bool extraPuppetActive{};
    Vec3 extraPuppetPos{};
    std::string extraPuppetName;
};

class Dd2CoopAdapter final : public IGameAdapter {
public:
    Dd2CoopAdapter(const std::filesystem::path& executable, Dd2SaveGate& gate);
    GameBuildId build() const override { return build_; }
    bool isBuildVerified() const override { return verified_; }
    bool atSafePoint() const override;
    void probe(bool refresh);
    void updateParking();
    void restorePawns();
    WorldStatus worldStatus() const;
    bool containsTransientActor(std::span<const uint32_t> ids, std::span<const uint32_t> baseline) const;
    bool mainPawnParkedLive() const noexcept { return mainPawnParkedLive_; }
    uint64_t liveTransformWrites() const noexcept { return liveTransformWrites_; }
    uint64_t liveMotionWrites() const noexcept { return liveMotionWrites_; }
    const sdk::MotionStats& motionStats() const noexcept { return motionStats_; }
    const char* motionFsmState() const noexcept;
    bool visualSwapActive() const noexcept;
    float poseJitterCm() const noexcept { return poseJitterCm_; }
    uint64_t fallbackFlips() const noexcept { return fallbackFlips_; }
    void resetCombat();
    void setHost(bool host) noexcept { isHost_ = host; }
    void updateGuestEnemies(double renderTick);
    void clearEnemyCredit(uint16_t index);
    void observeEnemyKill(uint16_t index, bool nativeAward = false);
    bool nativeKillCredited(NetId id) const override;
    std::optional<float> guestHitBaseline(uint16_t index, sdk::Object enemy, uint32_t charaId, float prevHp) const;
    void queueEnemyDeath(const EnemyKilledMsg& kill);
    void observeQuest(const sdk::ActiveQuestState& quest, bool host);
    void setAudioVoiceEnabled(bool enabled) noexcept { spatialVoice_.setEnabled(enabled); }
    void setLocalSpeaker(PlayerId id) noexcept { localSpeaker_ = id; }
    bool audioVoiceEnabled() const noexcept { return spatialVoice_.isEnabled(); }
    const char* audioBackend() const noexcept { return spatialVoice_.backendName(); }
    uint64_t audibleVoiceCount() const noexcept { return spatialVoice_.playedCount() + nativeVoiceCount_; }
    std::vector<VoiceSubtitleEntry> activeSubtitles(uint64_t nowMs) { return subtitleFeed_.active(nowMs); }
    void shutdownAudio() noexcept;

    ActorHandle spawnPuppet(const CharacterProfileMsg&, LocalEngineSlot) override;
    void despawnPuppet(ActorHandle) override;
    void applyState(ActorHandle, const ActorStateSample&) override;
    ActorStateSample sampleLocal(NetId) override;
    CharacterProfileMsg captureLocalProfile(ActorKind kind) override;
    bool applyRemoteProfile(ActorHandle handle, const CharacterProfileMsg& profile) override;
    bool sampleHostEnemies(std::vector<EnemySnapshotMsg>& out) override;
    bool applyEnemySnapshot(const EnemySnapshotMsg& snap) override;
    bool applyEnemyKilled(NetId enemyNetId) override;
    bool applyHostEnemyHitDelta(NetId enemyNetId, float damage, float& outNewHp) override;
    bool applyDamageApplied(const DamageAppliedMsg& dmg) override;
    bool applyClimbState(ActorHandle climberHandle, const ClimbStateMsg& climb) override;
    bool parkMainPawn(bool) override;
    bool playVoice(ActorHandle, const VoiceGrantMsg&) override;
    bool applyLocalRewards(const LocalRewardGrant&) override;
    bool spawnInstancedLoot(const InstancedLootRoll&) override;
    bool applyWorldState(const WorldStateSyncMsg&) override;
    bool applyDialogueEvent(const DialogueEventMsg&) override;
    bool applyDuplicatedItemPickup(const ItemPickupDupMsg&) override;
    bool applyDuplicatedReward(const RewardDupMsg&) override;
    std::optional<NetId> boundEnemy(sdk::Object enemy, uint32_t charaId) const;
    struct DialogueLine { DialogueEventMsg line; uint64_t expires{}; };
    const auto& dialogueLines() const { return dialogueLines_; }
    const auto& remoteActors() const { return puppets_; }
    const auto& hostWorldTime() const { return hostWorldTime_; }
    uint32_t hostWeather() const { return hostWeather_; }
    bool hasHostPose() const { return hasHostPose_; }
    Vec3 lastHostPos() const { return lastHostPos_; }
    Quat lastHostRot() const { return lastHostRot_; }
    bool applyQuestAdvance(const QuestSyncEventMsg&) override;
    std::optional<uint32_t> localQuestStage(uint32_t questId) const override;
    bool setSaveMode(SaveMode) override;
    bool setRiftUploadsBlocked(bool) override;

private:
    GameBuildId build_{GameId::DD2};
    bool verified_{};
    std::filesystem::path root_;
    TdbProbe probe_;
    Dd2SaveGate& saveGate_;
    ActorHandle nextHandle_{1};
    struct Puppet {
        ActorHandle handle{};
        CharacterProfileMsg profile;
        std::optional<ClimbStateMsg> climb;
        ActorStateSample lastState{};
        uint32_t pinnedCharaId{};
        uint64_t nextResetMs{};
        float distanceM{};
        bool offLeash{};
        bool motionFsmFailed{};
    };
    std::array<Puppet, 3> puppets_{};
    bool swapsDisabled_{}, timeApplied_{}, weatherApplied_{}, hasHostPose_{};
    Vec3 lastHostPos_{};
    Quat lastHostRot_{};
    std::array<int32_t, 3> hostWorldTime_{};
    uint32_t hostWeather_{};
    std::deque<DialogueLine> dialogueLines_;
    std::deque<ItemPickupDupMsg> pendingItemGrants_;
    std::deque<RewardDupMsg> pendingRewardGrants_;
    void flushDuplicatedGrants();
    VoiceSubtitleFeed subtitleFeed_;
    PlayerId localSpeaker_{kInvalidPlayerId};
    uint64_t nativeVoiceCount_{};
    platform::SpatialVoicePlayer spatialVoice_;
    struct EnemyBinding {
        uintptr_t identity{};
        uint32_t characterId{};
        uintptr_t ai{}, navigation{};
        uint64_t lastSnapshotMs{};
        bool motionApplied{};
    };
    bool isHost_{};
    EnemyInterpolationRegistry enemyInterp_{6}; // Two 10 Hz snapshots at 30 simulation ticks/s.
    std::vector<EnemyBinding> pendingEnemyRestore_;
    static sdk::Object liveCharacter(uintptr_t identity, uint32_t characterId);
    struct GuestDeath {
        uint64_t expiresMs{};
        uintptr_t pendingIdentity{};
        uint32_t characterId{};
    };
    std::unordered_map<NetId, GuestDeath, NetIdHash> guestDeaths_;
    void finishGuestDeath(NetId id, GuestDeath& death);
    bool restoreEnemy(EnemyBinding& binding);
    void unbindEnemy(NetId id);
    std::unordered_map<NetId, EnemyBinding, NetIdHash> liveEnemies_;
    std::unordered_map<NetId, EnemySnapshotMsg, NetIdHash> mirroredEnemies_;
    std::unordered_map<uint16_t, float> lastHostSyncedEnemyHp_;
    std::unordered_set<uint16_t> syncedLethal_, nativeKillObserved_;
    std::deque<EnemyKilledMsg> pendingDeaths_;
    void applyHostHp(NetId id, sdk::Object enemy, float hp);
    sdk::Object resolveEnemy(NetId id, std::optional<uint32_t> bindArchetype = std::nullopt);
    void cacheEnemy(const EnemySnapshotMsg& snap);
    struct PendingNativeReward {
        uint32_t charaId;
        int32_t xp, dcp;
        uint64_t eventId;
        bool isMainPawn;
    };
    std::deque<PendingNativeReward> pendingNativeRewards_;
    void flushPendingRewards();
    struct RewardTotals {
        uint64_t arisenXp{}, arisenDcp{}, mainPawnXp{}, mainPawnDcp{};
        uint64_t parkedPawnXp{}, parkedPawnDcp{};
    } appliedRewards_;
    std::unordered_map<uint32_t, uint32_t> questStages_;
    bool parkedMainPawn_{};
    bool parkingLogged_{};
    bool mainPawnParkedLive_{};
    uint64_t postWakeDiagDueMs_{};
    uint64_t liveTransformWrites_{};
    uint64_t liveMotionWrites_{};
    sdk::MotionStats motionStats_;
    std::array<MotionSample, 4> learnedGaits_{};
    float poseJitterCm_{};
    uint64_t fallbackFlips_{};
    // Numeric identities only. Always reacquire live components before restoration.
    struct Suppression {
        uintptr_t character{};
        std::optional<uint32_t> id;
        uintptr_t ai{}, navigation{}, render{}, collision{}, hit{}, requestSet{};
        uintptr_t motionFsm{}, actionFsm{};
        sdk::MotionOverrides motion;
        uint64_t nextDriftLogMs{}, missingSinceMs{}, fallbackSinceMs{};
        std::optional<sdk::VisualState> original;
        uint32_t visualRevision{};
        uint64_t nextSwapMs{};
        bool wasParked{}, locomotionFallback{}, motionFsmDisabled{}, motionApplied{};
        bool hasDisabledSwitches() const noexcept {
            return motionFsm || actionFsm || ai || navigation || render || collision || hit || requestSet ||
                   motion.rootMode || motion.upperBlend || motionApplied;
        }
    };
    Suppression main_{};
    std::array<Suppression, 2> support_{};
    std::vector<Suppression> pendingRestore_;
    // Reserved for actors spawned by the mod. Native rentals retain their own IDs.
    std::vector<uint32_t> transientCoopIds_;
    void retryRestoration(bool stopping = false);
    bool restore(Suppression& pawn, bool report = false);
    void restoreOrDefer(Suppression& pawn);
    bool suppress(Suppression& pawn, sdk::Object character, bool mainPawn, Puppet* slot = nullptr);
    void applyPuppetMotion(Suppression&, Puppet&, sdk::Object, const ActorStateSample&, uint64_t now);
};

} // namespace ddcoop::dd2
