#pragma once

#include "ddcoop/game_adapter.hpp"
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
    void resetCombat();
    void clearEnemyCredit(uint16_t index);
    void observeEnemyKill(uint16_t index);
    bool nativeKillCredited(NetId id) const override;
    std::optional<float> guestHitBaseline(uint16_t index, sdk::Object enemy, uint32_t charaId, float prevHp) const;
    void queueEnemyDeath(const EnemyKilledMsg& kill);
    void observeQuest(const sdk::ActiveQuestState& quest, bool host);
    void setAudioVoiceEnabled(bool enabled) noexcept { spatialVoice_.setEnabled(enabled); }
    bool audioVoiceEnabled() const noexcept { return spatialVoice_.isEnabled(); }
    const char* audioBackend() const noexcept { return spatialVoice_.backendName(); }
    uint64_t audibleVoiceCount() const noexcept { return spatialVoice_.playedCount(); }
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
    bool applyDamageApplied(const DamageAppliedMsg& dmg) override;
    bool applyClimbState(ActorHandle climberHandle, const ClimbStateMsg& climb) override;
    bool parkMainPawn(bool) override;
    bool playVoice(ActorHandle, const VoiceGrantMsg&) override;
    bool applyLocalRewards(const LocalRewardGrant&) override;
    bool spawnInstancedLoot(const InstancedLootRoll&) override;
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
        uint32_t lastAppliedMotion{};
    };
    std::array<Puppet, 3> puppets_{};
    VoiceSubtitleFeed subtitleFeed_;
    platform::SpatialVoicePlayer spatialVoice_;
    struct EnemyBinding {
        uintptr_t identity{};
        uint32_t characterId{};
    };
    std::unordered_map<NetId, EnemyBinding, NetIdHash> liveEnemies_;
    std::unordered_map<NetId, EnemySnapshotMsg, NetIdHash> mirroredEnemies_;
    std::unordered_map<uint16_t, float> lastHostSyncedEnemyHp_;
    std::unordered_set<uint16_t> syncedLethal_, nativeKillObserved_;
    std::deque<EnemyKilledMsg> pendingDeaths_;
    SimTick enemyTick_{};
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
        uint64_t arisenXp{}, arisenDcp{}, mainPawnXp{}, mainPawnDcp{}, goldNotified{};
        uint64_t parkedPawnXp{}, parkedPawnDcp{};
    } appliedRewards_;
    std::deque<InstancedLootRoll> appliedLoot_;
    std::unordered_map<uint32_t, uint32_t> questStages_;
    bool parkedMainPawn_{};
    bool parkingLogged_{};
    bool mainPawnParkedLive_{};
    uint64_t postWakeDiagDueMs_{};
    uint64_t liveTransformWrites_{};
    uint64_t liveMotionWrites_{};
    // Numeric identities only. Always reacquire live components before restoration.
    struct Suppression {
        uintptr_t character{};
        std::optional<uint32_t> id;
        uintptr_t ai{}, navigation{}, render{}, collision{}, hit{}, requestSet{};
        bool wasParked{};
        bool hasDisabledSwitches() const noexcept {
            return ai || navigation || render || collision || hit || requestSet;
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
    bool suppress(Suppression& pawn, sdk::Object character, bool mainPawn);
};

} // namespace ddcoop::dd2
