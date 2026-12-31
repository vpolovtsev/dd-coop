#pragma once

#include "dd1_probe.hpp"
#include "ddcoop/game_adapter.hpp"
#include "ddcoop/platform/spatial_voice.hpp"
#include "ddcoop/save_guard.hpp"
#include "ddcoop/transport.hpp"

#include <array>
#include <deque>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dd1 {
// Optional, non-owning Steam binding.
struct SteamBinding {
    ddcoop::ITransport* transport{};
    ddcoop::ILobby* lobby{};
};

class Dd1CoopAdapter final : public ddcoop::IGameAdapter {
public:
    Dd1CoopAdapter(const wchar_t* executable, const Log& log, SteamBinding steam = {});
    ddcoop::GameBuildId build() const override { return build_; }
    bool isBuildVerified() const override { return verified_; }
    bool startProbe() { return verified_ && probe_.resolveAll(); }
    void sampleManagers(bool snapshot = false) {
        if (verified_) probe_.sample(snapshot);
    }
    bool managersReady() const noexcept { return verified_ && probe_.managersReady(); }
    bool atSafePoint() const override;

    ddcoop::ActorHandle spawnPuppet(const ddcoop::CharacterProfileMsg&,
                                    ddcoop::LocalEngineSlot) override;
    void despawnPuppet(ddcoop::ActorHandle) override;
    void applyState(ddcoop::ActorHandle, const ddcoop::ActorStateSample&) override;
    ddcoop::ActorStateSample sampleLocal(ddcoop::NetId) override;
    ddcoop::CharacterProfileMsg captureLocalProfile(ddcoop::ActorKind) override;
    bool applyRemoteProfile(ddcoop::ActorHandle, const ddcoop::CharacterProfileMsg&) override;
    bool sampleHostEnemies(std::vector<ddcoop::EnemySnapshotMsg>&) override;
    bool applyEnemySnapshot(const ddcoop::EnemySnapshotMsg&) override;
    bool applyDamageApplied(const ddcoop::DamageAppliedMsg&) override;
    bool applyClimbState(ddcoop::ActorHandle, const ddcoop::ClimbStateMsg&) override;
    struct CombatTickSample {
        struct Kill { ddcoop::NetId id; float maxHp; ddcoop::Vec3 position; };
        struct Hit { ddcoop::NetId id; float damage; ddcoop::Vec3 position; };
        std::vector<Kill> kills;
        std::vector<Hit> hits;
        ddcoop::NetId climbTarget{};
        ddcoop::Vec3 climbOffset{};
    };
    CombatTickSample sampleCombat(bool host, const ddcoop::ActorStateSample& local);
    void refreshSuppression() noexcept;
    struct WorldStatus {
        ddcoop::ActorStateSample local{};
        bool mainPawnPresent{}, mainPawnParkedLive{};
        unsigned supportPawnsCount{};
        std::uint64_t liveTransformWrites{};
        std::uint64_t liveMotionWrites{};
        bool extraPuppetActive{};
        ddcoop::Vec3 extraPuppetPos{};
        std::string extraPuppetName;
    };
    WorldStatus worldStatus();
    std::uintptr_t playerActor() const noexcept;
    std::uintptr_t capturedPlayerActor() const noexcept { return capturedPlayerActor_; }
    bool drawRestorePending() const noexcept { return savedMainDraw_.first != 0; }
    void invalidateParty() noexcept;
    bool invalidatePartyForSave() noexcept;
    void resetParty() noexcept;
    bool captureParty(ddcoop::CanonicalPartySnapshot&, std::uint32_t& mainVoiceType, std::int16_t& mainPitchQ8);
    bool hasActiveEnemies() const noexcept;
    std::vector<std::uint32_t> canonicalRentalIds() const;
    bool beginPartyWrite() noexcept;
    bool readPartyView(ddcoop::PartySaveView&);
    bool endPartyWrite() noexcept;
    bool parkMainPawn(bool) override;
    bool playVoice(ddcoop::ActorHandle, const ddcoop::VoiceGrantMsg&) override;
    void setAudioVoiceEnabled(bool enabled) noexcept;
    bool audioVoiceEnabled() const noexcept;
    const char* audioBackend() const noexcept;
    std::uint64_t audibleVoiceCount() const noexcept;
    std::vector<ddcoop::VoiceSubtitleEntry> activeSubtitles(std::uint64_t nowMs);
    void shutdownAudio() noexcept;
    bool nativeKillCredited(ddcoop::NetId id) const override;
    bool applyLocalRewards(const ddcoop::LocalRewardGrant&) override;
    bool spawnInstancedLoot(const ddcoop::InstancedLootRoll&) override;
    bool applyQuestAdvance(const ddcoop::QuestSyncEventMsg&) override;
    std::optional<std::uint32_t> localQuestStage(std::uint32_t) const override;
    bool setSaveMode(ddcoop::SaveMode) override;
    bool setRiftUploadsBlocked(bool) override;

private:
#ifdef DD1_SIG_TEST
    friend struct AdapterFixture;
#endif
    struct Puppet {
        ddcoop::ActorHandle handle{};
        ddcoop::ActorStateSample state{};
        ddcoop::CharacterProfileMsg profile{};
        std::uintptr_t motionActor{};
        std::uint16_t lastAppliedMotion{};
        bool climbing{};
        ddcoop::NetId climbTarget{};
        ddcoop::Vec3 climbOffset{};
    };
    std::array<Puppet, 3> puppets_{}; // E2, E3, logical X (never a fifth native seat)
    mutable std::mutex audioMutex_;
    ddcoop::VoiceSubtitleFeed subtitleFeed_;
    ddcoop::platform::SpatialVoicePlayer spatialVoice_;
    ddcoop::ActorHandle nextHandle_{1};
    bool parkedMainPawn_{};
    std::pair<std::uintptr_t, bool> savedMainDraw_{0, true};
    bool mainPawnParkedLive_{};
    std::uint64_t liveTransformWrites_{};
    std::uint64_t liveMotionWrites_{};
    struct Movement {
        std::uintptr_t actor{};
        std::uint64_t timeMs{};
        ddcoop::Vec3 position{}, velocity{};
    };
    std::array<Movement, 2> movement_{};
    // Enemy NetIds are one-based manager slots. Keep all pointers local to the adapter.
    static constexpr unsigned enemyLimit = 32;
    struct HostEnemy {
        std::uintptr_t actor{};
        float lastHp{}, maxHp{};
        ddcoop::Vec3 lastPos{};
        bool hadHp{};
    };
    std::array<HostEnemy, enemyLimit> prevHostEnemies_{};
    std::array<bool, enemyLimit> syncedLethal_{};
    std::array<bool, enemyLimit> nativeKillObserved_{};
    std::array<std::optional<float>, enemyLimit> prevObservedGuestHp_{}, lastSyncedEnemyHp_{};
    std::optional<ddcoop::Vec3> lastPlayerPos_;
    std::uintptr_t lastEnemyManager_{};
    std::array<std::uintptr_t, enemyLimit> enemySlots_{};
    void resetCombat() noexcept;
    void bindEnemy(unsigned i, std::uintptr_t actor) noexcept;
    std::unordered_map<ddcoop::NetId, ddcoop::EnemySnapshotMsg, ddcoop::NetIdHash> mirroredEnemies_;
    std::deque<ddcoop::InstancedLootRoll> lootJournal_;
    std::unordered_map<std::uint32_t, std::uint32_t> questStages_;
    bool climbPosition(ddcoop::NetId, ddcoop::Vec3 offset, ddcoop::Vec3& result) const;
    std::uintptr_t writableSupport(unsigned i) const noexcept;

    // Cmc1 stays in place. Exclude mOnlinePawnInfo (owned strings) and
    // cPwnMsgLoadManager* at +1658 from every snapshot, swap and comparison.
    static constexpr std::uintptr_t kSafeEditCopyBytes = 0x1550;
    using Rentals = std::array<std::array<std::byte, kSafeEditCopyBytes>, 2>;
    Rentals canonical_{}, live_{};
    std::array<std::uint32_t, 2> canonicalIds_{}, liveIds_{};
    // Reserved for edits to Cmc2/3 record bytes. Poses live on the actors.
    std::array<bool, 2> slotMutatedByCoop_{}, slotSwapped_{};
    // cPlayerInfo mInnerBodyId through mBeardId, excluding the gap at +20.
    static constexpr std::uint16_t kAppearanceOffset = 0x24;
    using Appearance = std::array<std::uint32_t, 10>;
    std::array<std::optional<Appearance>, 2> profileEdits_{};
    void refreshNativeAppearance(unsigned i, const Appearance& current) noexcept;
    bool restoreProfile(unsigned i, bool allowDuringSave = false) noexcept;
    std::uintptr_t capturedSys_{}, capturedPlayerActor_{};
    bool canonicalValid_{}, swapped_{};
    bool sameParty() const noexcept;
    bool requireHooks(const char* operation) const;
    ddcoop::GameBuildId build_{ddcoop::GameId::DD1_DarkArisen};
    bool verified_{};
    const Log& log_;
    Probe probe_;
    SteamBinding steam_;
};
} // namespace dd1
