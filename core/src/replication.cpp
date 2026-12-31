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
        const auto& s = samples_.front().snap;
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
        out.valid = true;
        return out;
    }
    if (targetTick >= static_cast<double>(samples_.back().tick)) {
        const auto& s = samples_.back().snap;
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
        out.valid = true;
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
    if (intent.attackEventId == 0) return std::nullopt;
    const AttackKey key{intent.attackerNetId.ownerPlayerId, connectionNonce, intent.attackEventId};
    if (processedAttackIds_.contains(key)) {
        return std::nullopt; // Deduplicate duplicate HitIntent
    }
    auto it = enemies_.find(intent.targetNetId);
    if (it == enemies_.end()) return std::nullopt;
    auto& enemy = it->second;
    if ((enemy.flags & 1u) == 0u || enemy.hp <= 0.0f) return std::nullopt;

    if (!std::isfinite(intent.rawDamageEstimate) || intent.rawDamageEstimate <= 0.0f) {
        return std::nullopt;
    }

    processedAttackIds_.insert(key);
    processedAttackOrder_.push_back(key);
    if (processedAttackOrder_.size() > kMaxProcessedAttackIds) {
        processedAttackIds_.erase(processedAttackOrder_.front());
        processedAttackOrder_.pop_front();
    }
    const float clamped = std::clamp(intent.rawDamageEstimate, 0.0f, maxAllowedDamage);
    enemy.hp = std::max(0.0f, enemy.hp - clamped);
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

} // namespace ddcoop
