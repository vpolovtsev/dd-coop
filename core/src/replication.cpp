#include "ddcoop/replication.hpp"

#include <algorithm>
#include <cmath>

namespace ddcoop {

namespace {

Vec3 lerp(const Vec3& a, const Vec3& b, float t) noexcept {
    return Vec3{
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t,
    };
}

Quat nlerp(const Quat& a, const Quat& b, float t) noexcept {
    float dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    Quat target = b;
    if (dot < 0.0f) {
        target.x = -target.x;
        target.y = -target.y;
        target.z = -target.z;
        target.w = -target.w;
    }
    Quat r{
        a.x + (target.x - a.x) * t,
        a.y + (target.y - a.y) * t,
        a.z + (target.z - a.z) * t,
        a.w + (target.w - a.w) * t,
    };
    const float len = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z + r.w * r.w);
    if (len > 1e-6f) {
        r.x /= len;
        r.y /= len;
        r.z /= len;
        r.w /= len;
    }
    return r;
}

MotionSample interpolateMotion(const MotionSample& a, const MotionSample& b, float t) noexcept {
    // Only interpolate frame when both samples represent the same motion moving forward (no loop wrap or switch).
    if ((a.flags & 1u) != 0 && (b.flags & 1u) != 0 &&
        a.bankId == b.bankId && a.motionId == b.motionId &&
        std::isfinite(a.frame) && std::isfinite(b.frame) && b.frame >= a.frame) {
        MotionSample out = (t < 0.5f) ? a : b;
        out.frame = a.frame + (b.frame - a.frame) * t;
        if (std::isfinite(a.speed) && std::isfinite(b.speed)) {
            out.speed = a.speed + (b.speed - a.speed) * t;
        }
        return out;
    }
    return (t < 0.5f) ? a : b;
}

void copySnapToPose(const ActorSnapshotMsg& s, InterpolatedPose& out) noexcept {
    out.position = s.position;
    out.velocity = s.velocity;
    out.rotation = s.rotation;
    out.locomotionState = s.locomotionState;
    out.activeActionId = s.activeActionId;
    out.hp = s.hp;
    out.maxHp = s.maxHp;
    out.stamina = s.stamina;
    out.maxStamina = s.maxStamina;
    out.flags = s.flags;
    out.fullBody = s.fullBody;
    out.upperBody = s.upperBody;
    out.vocationId = s.vocationId;
    out.motionSeq = s.motionSeq;
    out.areaId = s.areaId;
    out.valid = true;
}

} // namespace

InterpolationBuffer::InterpolationBuffer(uint32_t delayTicks, size_t maxSamples) noexcept
    : delayTicks_(delayTicks), maxSamples_(maxSamples) {}

void InterpolationBuffer::push(const ActorSnapshotMsg& snap) {
    if (!samples_.empty() && snap.tick < samples_.back().tick) {
        // Ignore out-of-order stale snapshot
        return;
    }
    if (!samples_.empty() && snap.tick == samples_.back().tick) {
        samples_.back().snap = snap;
        return;
    }
    samples_.push_back(Sample{snap.tick, snap});
    while (samples_.size() > maxSamples_) {
        samples_.pop_front();
    }
}

void InterpolationBuffer::clear() noexcept {
    samples_.clear();
}

InterpolatedPose InterpolationBuffer::sample(double renderTick) const noexcept {
    InterpolatedPose out{};
    if (samples_.empty()) return out;

    const double targetTick = renderTick - static_cast<double>(delayTicks_);
    if (samples_.size() == 1 || targetTick <= static_cast<double>(samples_.front().tick)) {
        copySnapToPose(samples_.front().snap, out);
        return out;
    }
    if (targetTick >= static_cast<double>(samples_.back().tick)) {
        copySnapToPose(samples_.back().snap, out);
        // Bounded dead-reckoning extrapolation clamped to 4 ticks so brief stalls hold
        // the extrapolated endpoint instead of snapping backward to the newest sample.
        constexpr double kMaxExtrapolationTicks = 4.0;
        const double over = std::min(targetTick - static_cast<double>(samples_.back().tick), kMaxExtrapolationTicks);
        if (over > 0.0) {
            const float dtSec = static_cast<float>(over / 30.0);
            const auto& v = samples_.back().snap.velocity;
            if (std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z)) {
                out.position.x += v.x * dtSec;
                out.position.y += v.y * dtSec;
                out.position.z += v.z * dtSec;
            }
        }
        return out;
    }

    for (size_t i = 1; i < samples_.size(); ++i) {
        const auto& prev = samples_[i - 1];
        const auto& next = samples_[i];
        if (targetTick >= static_cast<double>(prev.tick) && targetTick <= static_cast<double>(next.tick)) {
            const double span = static_cast<double>(next.tick - prev.tick);
            const float t = span > 0.0 ? static_cast<float>((targetTick - static_cast<double>(prev.tick)) / span) : 0.0f;
            out.position = lerp(prev.snap.position, next.snap.position, t);
            out.velocity = lerp(prev.snap.velocity, next.snap.velocity, t);
            out.rotation = nlerp(prev.snap.rotation, next.snap.rotation, t);
            out.locomotionState = (t < 0.5f) ? prev.snap.locomotionState : next.snap.locomotionState;
            out.activeActionId = (t < 0.5f) ? prev.snap.activeActionId : next.snap.activeActionId;
            out.fullBody = interpolateMotion(prev.snap.fullBody, next.snap.fullBody, t);
            out.upperBody = interpolateMotion(prev.snap.upperBody, next.snap.upperBody, t);
            out.vocationId = (t < 0.5f) ? prev.snap.vocationId : next.snap.vocationId;
            out.motionSeq = (t < 0.5f) ? prev.snap.motionSeq : next.snap.motionSeq;
            out.areaId = next.snap.areaId;
            out.hp = next.snap.hp;
            out.maxHp = next.snap.maxHp;
            out.stamina = next.snap.stamina;
            out.maxStamina = next.snap.maxStamina;
            out.flags = next.snap.flags;
            out.valid = true;
            return out;
        }
    }
    return out;
}

void EnemyAuthorityRegistry::clear() noexcept {
    enemies_.clear();
    climbing_.clear();
    processedAttackIds_.clear();
    processedAttackOrder_.clear();
}

void EnemyAuthorityRegistry::clearPlayerAttacks(PlayerId ownerPlayerId) noexcept {
    const auto owned = [ownerPlayerId](const AttackKey& key) { return key.ownerPlayerId == ownerPlayerId; };
    std::erase_if(processedAttackIds_, owned);
    std::erase_if(processedAttackOrder_, owned);
}

void EnemyAuthorityRegistry::upsertEnemy(const EnemySnapshotMsg& snap) {
    auto& enemy = enemies_[snap.enemyNetId];
    if (snap.tick < enemy.tick) return;
    enemy = snap;
}

bool EnemyAuthorityRegistry::removeEnemy(const NetId& id) {
    // Release any climbers attached to this enemy.
    for (auto it = climbing_.begin(); it != climbing_.end();) {
        if (it->second.targetEnemyNetId == id) {
            it = climbing_.erase(it);
        } else {
            ++it;
        }
    }
    return enemies_.erase(id) > 0;
}

const EnemySnapshotMsg* EnemyAuthorityRegistry::findEnemy(const NetId& id) const noexcept {
    auto it = enemies_.find(id);
    return it == enemies_.end() ? nullptr : &it->second;
}

std::optional<DamageAppliedMsg> EnemyAuthorityRegistry::validateAndApplyHit(
    const HitIntentMsg& intent,
    float maxAllowedDamage,
    uint32_t connectionNonce) {
    return validateAndApplyHitDelta(intent, nullptr, maxAllowedDamage, connectionNonce, nullptr);
}

std::optional<DamageAppliedMsg> EnemyAuthorityRegistry::validateAndApplyHitDelta(
    const HitIntentMsg& intent,
    const std::function<bool(NetId, float, float&)>& applyHostDelta,
    float maxAllowedDamage,
    uint32_t connectionNonce,
    bool* outUsedDelta) {
    if (outUsedDelta) *outUsedDelta = false;
    if (intent.attackEventId == 0) return std::nullopt;
    const AttackKey key{intent.attackerNetId.ownerPlayerId, connectionNonce, intent.attackEventId};
    if (processedAttackIds_.contains(key)) {
        return std::nullopt; // Deduplicate duplicate HitIntent
    }
    auto it = enemies_.find(intent.targetNetId);
    if (it == enemies_.end()) return std::nullopt;
    auto& enemy = it->second;
    if ((enemy.flags & 1u) == 0u || enemy.hp <= 0.0f) return std::nullopt;

    if (!std::isfinite(intent.rawDamageEstimate) || intent.rawDamageEstimate <= 0.0f ||
        !std::isfinite(maxAllowedDamage) || maxAllowedDamage <= 0.0f) {
        return std::nullopt;
    }

    processedAttackIds_.insert(key);
    processedAttackOrder_.push_back(key);
    if (processedAttackOrder_.size() > kMaxProcessedAttackIds) {
        processedAttackIds_.erase(processedAttackOrder_.front());
        processedAttackOrder_.pop_front();
    }
    const float clamped = std::clamp(intent.rawDamageEstimate, 0.0f, maxAllowedDamage);
    bool usedDelta = false;
    float liveNewHp = -1.0f;
    if (applyHostDelta && applyHostDelta(intent.targetNetId, clamped, liveNewHp) &&
        std::isfinite(liveNewHp) && liveNewHp >= 0.0f) {
        usedDelta = true;
        enemy.hp = liveNewHp;
    } else {
        enemy.hp = std::max(0.0f, enemy.hp - clamped);
    }
    if (outUsedDelta) *outUsedDelta = usedDelta;
    if (enemy.hp <= 0.0f) {
        enemy.flags = static_cast<uint8_t>(enemy.flags & ~1u);
    }

    DamageAppliedMsg out{};
    out.attackEventId = intent.attackEventId;
    out.attackerNetId = intent.attackerNetId;
    out.targetNetId = intent.targetNetId;
    out.appliedDamage = clamped;
    out.newHp = enemy.hp;
    out.reactionFlags = (enemy.hp <= 0.0f) ? 4u : (clamped >= enemy.maxHp * 0.15f ? 1u : 0u);
    return out;
}

void EnemyAuthorityRegistry::setClimbing(const ClimbStateMsg& state, SimTick tick) {
    if (!state.attached) {
        climbing_.erase(state.climberNetId);
        return;
    }
    climbing_[state.climberNetId] = ClimbingAttachment{
        state.climberNetId,
        state.targetEnemyNetId,
        state.boneId,
        state.localOffset,
        true,
        tick,
    };
}

const ClimbingAttachment* EnemyAuthorityRegistry::getClimbing(const NetId& climber) const noexcept {
    auto it = climbing_.find(climber);
    return it == climbing_.end() ? nullptr : &it->second;
}

EnemyInterpolationRegistry::EnemyInterpolationRegistry(
    uint32_t delayTicks,
    size_t maxEnemies,
    size_t maxSamplesPerEnemy) noexcept
    : delayTicks_(delayTicks),
      maxEnemies_(maxEnemies),
      maxSamplesPerEnemy_(std::max<size_t>(1, maxSamplesPerEnemy)) {}

void EnemyInterpolationRegistry::push(const EnemySnapshotMsg& snap, SimTick tick) {
    if (maxEnemies_ == 0 || snap.enemyNetId.kind != ActorKind::Enemy || !snap.enemyNetId.valid()) {
        return;
    }
    auto it = entries_.find(snap.enemyNetId);
    if (it == entries_.end()) {
        if (entries_.size() >= maxEnemies_) {
            auto victim = entries_.begin();
            for (auto cur = std::next(entries_.begin()); cur != entries_.end(); ++cur) {
                if (cur->second.lastSeenTick < victim->second.lastSeenTick ||
                    (cur->second.lastSeenTick == victim->second.lastSeenTick &&
                     cur->second.lastTouchSeq < victim->second.lastTouchSeq)) {
                    victim = cur;
                }
            }
            entries_.erase(victim);
        }
        auto [inserted, _] = entries_.emplace(
            snap.enemyNetId,
            Entry{InterpolationBuffer{delayTicks_, maxSamplesPerEnemy_}, 0u, 0u});
        it = inserted;
    }

    ActorSnapshotMsg actorSnap{};
    actorSnap.netId = snap.enemyNetId;
    actorSnap.tick = (snap.tick != 0u) ? snap.tick : tick;
    actorSnap.position = snap.position;
    actorSnap.velocity = snap.velocity;
    actorSnap.rotation = snap.rotation;
    actorSnap.locomotionState = snap.aiState;
    actorSnap.activeActionId = snap.activeActionId;
    actorSnap.hp = snap.hp;
    actorSnap.maxHp = snap.maxHp;
    actorSnap.flags = snap.flags;
    actorSnap.fullBody = snap.fullBody;

    it->second.buffer.push(actorSnap);
    it->second.lastSeenTick = std::max(it->second.lastSeenTick, std::max(tick, actorSnap.tick));
    it->second.lastTouchSeq = ++touchSeq_;
}

bool EnemyInterpolationRegistry::sample(NetId id, SimTick renderTick, InterpolatedPose& out) const noexcept {
    return sampleFractional(id, static_cast<double>(renderTick), out);
}

bool EnemyInterpolationRegistry::sampleFractional(NetId id, double renderTick, InterpolatedPose& out) const noexcept {
    out = {};
    const auto it = entries_.find(id);
    if (it == entries_.end()) return false;
    out = it->second.buffer.sample(renderTick);
    return out.valid;
}

bool EnemyInterpolationRegistry::remove(NetId id) {
    return entries_.erase(id) > 0;
}

void EnemyInterpolationRegistry::clear() noexcept {
    entries_.clear();
    touchSeq_ = 0;
}

void EnemyInterpolationRegistry::setDelayTicks(uint32_t delayTicks) noexcept {
    delayTicks_ = delayTicks;
    for (auto& [_, entry] : entries_) {
        entry.buffer.setDelayTicks(delayTicks);
    }
}

} // namespace ddcoop
