#pragma once

#include "ddcoop/protocol.hpp"
#include "ddcoop/types.hpp"

#include <cstdint>
#include <deque>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace ddcoop {

struct InterpolatedPose {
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
    bool valid{false};
};

class InterpolationBuffer {
public:
    explicit InterpolationBuffer(uint32_t delayTicks = 3, size_t maxSamples = 32) noexcept;

    void push(const ActorSnapshotMsg& snap);
    void clear() noexcept;
    size_t size() const noexcept { return samples_.size(); }

    InterpolatedPose sample(double renderTick) const noexcept;

private:
    struct Sample {
        SimTick tick{0};
        ActorSnapshotMsg snap{};
    };

    uint32_t delayTicks_{3};
    size_t maxSamples_{32};
    std::deque<Sample> samples_;
};

struct ClimbingAttachment {
    NetId climberNetId{};
    NetId targetEnemyNetId{};
    uint32_t boneId{0};
    Vec3 localOffset{};
    bool attached{false};
    SimTick updatedTick{0};
};

class EnemyAuthorityRegistry {
public:
    void clear() noexcept;
    void upsertEnemy(const EnemySnapshotMsg& snap);
    bool removeEnemy(const NetId& id);
    const EnemySnapshotMsg* findEnemy(const NetId& id) const noexcept;

    // Host validates an incoming HitIntent and computes authoritative DamageApplied.
    std::optional<DamageAppliedMsg> validateAndApplyHit(
        const HitIntentMsg& intent, float maxAllowedDamage = 50000.0f, uint32_t connectionNonce = 0);
    void clearPlayerAttacks(PlayerId ownerPlayerId) noexcept;

    void setClimbing(const ClimbStateMsg& state, SimTick tick);
    const ClimbingAttachment* getClimbing(const NetId& climber) const noexcept;

    size_t enemyCount() const noexcept { return enemies_.size(); }

private:
    std::unordered_map<NetId, EnemySnapshotMsg, NetIdHash> enemies_;
    std::unordered_map<NetId, ClimbingAttachment, NetIdHash> climbing_;
    struct AttackKey {
        PlayerId ownerPlayerId{0};
        uint32_t connectionNonce{0};
        EventId attackEventId{0};
        bool operator==(const AttackKey&) const noexcept = default;
    };
    struct AttackKeyHash {
        size_t operator()(const AttackKey& key) const noexcept {
            const auto owner = (static_cast<uint64_t>(key.ownerPlayerId) << 32) | key.connectionNonce;
            const auto h = std::hash<uint64_t>{}(owner);
            return h ^ (std::hash<EventId>{}(key.attackEventId) + 0x9e3779b9u + (h << 6) + (h >> 2));
        }
    };
    static constexpr size_t kMaxProcessedAttackIds = 8192;
    std::unordered_set<AttackKey, AttackKeyHash> processedAttackIds_;
    std::deque<AttackKey> processedAttackOrder_;
};

} // namespace ddcoop
