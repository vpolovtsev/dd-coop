#pragma once

#include "ddcoop/protocol.hpp"
#include "ddcoop/types.hpp"

#include <cstdint>
#include <deque>
#include <functional>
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
    MotionSample fullBody{};
    MotionSample upperBody{};
    uint16_t vocationId{0};
    uint16_t motionSeq{0};
    uint32_t areaId{0};
    bool valid{false};
};

class InterpolationBuffer {
public:
    explicit InterpolationBuffer(uint32_t delayTicks = 3, size_t maxSamples = 32) noexcept;

    void push(const ActorSnapshotMsg& snap);
    void clear() noexcept;
    void setDelayTicks(uint32_t delayTicks) noexcept { delayTicks_ = delayTicks; }
    uint32_t delayTicks() const noexcept { return delayTicks_; }
    size_t size() const noexcept { return samples_.size(); }

    InterpolatedPose sample(double renderTick) const noexcept;
    InterpolatedPose sampleFractional(double renderTick) const noexcept { return sample(renderTick); }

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
    // Host validates an incoming HitIntent and optionally delegates live HP subtraction to the host adapter
    // via applyHostDelta(enemyNetId, clampedDamage, outNewHp). If applyHostDelta returns true with a valid
    // finite outNewHp >= 0.0f, the registry updates enemy HP directly from outNewHp instead of subtracting
    // from cached snapshot HP; otherwise it falls back seamlessly to cached HP subtraction.
    std::optional<DamageAppliedMsg> validateAndApplyHitDelta(
        const HitIntentMsg& intent,
        const std::function<bool(NetId, float, float&)>& applyHostDelta,
        float maxAllowedDamage = 50000.0f,
        uint32_t connectionNonce = 0,
        bool* outUsedDelta = nullptr);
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

class EnemyInterpolationRegistry {
public:
    static constexpr size_t kDefaultMaxEnemies = 128;

    explicit EnemyInterpolationRegistry(
        uint32_t delayTicks = 3,
        size_t maxEnemies = kDefaultMaxEnemies,
        size_t maxSamplesPerEnemy = 32) noexcept;

    void push(const EnemySnapshotMsg& snap, SimTick tick);
    bool sample(NetId id, SimTick renderTick, InterpolatedPose& out) const noexcept;
    bool sampleFractional(NetId id, double renderTick, InterpolatedPose& out) const noexcept;
    bool remove(NetId id);
    void clear() noexcept;

    size_t size() const noexcept { return entries_.size(); }
    size_t maxEnemies() const noexcept { return maxEnemies_; }
    uint32_t delayTicks() const noexcept { return delayTicks_; }
    void setDelayTicks(uint32_t delayTicks) noexcept;

private:
    struct Entry {
        InterpolationBuffer buffer;
        SimTick lastSeenTick{0};
        uint64_t lastTouchSeq{0};
    };

    uint32_t delayTicks_{3};
    size_t maxEnemies_{kDefaultMaxEnemies};
    size_t maxSamplesPerEnemy_{32};
    uint64_t touchSeq_{0};
    std::unordered_map<NetId, Entry, NetIdHash> entries_;
};

} // namespace ddcoop
