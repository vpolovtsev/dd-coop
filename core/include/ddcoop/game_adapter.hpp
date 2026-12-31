#pragma once

#include "ddcoop/progression.hpp"
#include "ddcoop/protocol.hpp"
#include "ddcoop/session.hpp"
#include "ddcoop/types.hpp"
#include "ddcoop/voice.hpp"

#include <optional>
#include <vector>

namespace ddcoop {

enum class SaveMode : uint8_t {
    VanillaSinglePlayer = 0,
    CoopIndividualSanitized = 1,
    ReadOnlySafe = 2,
};

struct ActorStateSample {
    Vec3 position{};
    Vec3 velocity{};
    Quat rotation{};
    uint32_t locomotionState{0};
    uint32_t activeActionId{0};
    float hp{0.0f};
    float maxHp{0.0f};
    float stamina{0.0f};
    float maxStamina{0.0f};
    uint8_t flags{0};
    MotionSample fullBody{};
    MotionSample upperBody{};
    uint16_t vocationId{0};
    uint16_t motionSeq{0};
    uint32_t areaId{0};
};

class IGameAdapter {
public:
    virtual ~IGameAdapter() = default;

    virtual GameBuildId build() const = 0;
    virtual bool isBuildVerified() const = 0;
    virtual bool atSafePoint() const = 0;

    virtual ActorHandle spawnPuppet(const CharacterProfileMsg& desc, LocalEngineSlot seat) = 0;
    virtual void despawnPuppet(ActorHandle handle) = 0;
    virtual void applyState(ActorHandle handle, const ActorStateSample& state) = 0;
    virtual ActorStateSample sampleLocal(NetId id) = 0;

    virtual bool parkMainPawn(bool parkedAsGhostSpeaker) = 0;
    virtual bool playVoice(ActorHandle speakerHandle, const VoiceGrantMsg& grant) = 0;

    virtual bool nativeKillCredited(NetId /*enemyId*/) const { return false; }
    virtual bool applyLocalRewards(const LocalRewardGrant& reward) = 0;
    virtual bool spawnInstancedLoot(const InstancedLootRoll& loot) = 0;
    virtual bool applyQuestAdvance(const QuestSyncEventMsg& event) = 0;

    virtual bool setSaveMode(SaveMode mode) = 0;
    virtual bool setRiftUploadsBlocked(bool blocked) = 0;

    virtual CharacterProfileMsg captureLocalProfile(ActorKind /*kind*/) { return {}; }
    virtual bool applyRemoteProfile(ActorHandle /*handle*/, const CharacterProfileMsg& /*profile*/) { return true; }
    virtual bool sampleHostEnemies(std::vector<EnemySnapshotMsg>& /*out*/) { return false; }
    virtual bool applyEnemySnapshot(const EnemySnapshotMsg& /*snap*/) { return true; }
    virtual bool applyHostEnemyHitDelta(NetId /*enemyNetId*/, float /*damage*/, float& /*outNewHp*/) { return false; }
    virtual bool applyDamageApplied(const DamageAppliedMsg& /*dmg*/) { return true; }
    virtual bool applyEnemyKilled(NetId /*enemyNetId*/) { return true; }
    virtual bool applyClimbState(ActorHandle /*climberHandle*/, const ClimbStateMsg& /*climb*/) { return true; }
    virtual std::optional<uint32_t> localQuestStage(uint32_t /*questId*/) const { return std::nullopt; }
    virtual bool applyWorldState(const WorldStateSyncMsg& /*state*/) { return true; }
    virtual bool applyDialogueEvent(const DialogueEventMsg& /*event*/) { return true; }
    virtual bool applyDuplicatedItemPickup(const ItemPickupDupMsg& /*pickup*/) { return true; }
    virtual bool applyDuplicatedReward(const RewardDupMsg& /*reward*/) { return true; }
};

} // namespace ddcoop
