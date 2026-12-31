#include "ddcoop/voice_subtitle.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace ddcoop {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kRadToDeg = 180.0f / kPi;

Vec3 normalizeHoriz(float x, float z, Vec3 fallback) noexcept {
    const float lenSq = x * x + z * z;
    if (!std::isfinite(lenSq) || lenSq < 1e-6f) return fallback;
    const float inv = 1.0f / std::sqrt(lenSq);
    return {x * inv, 0.0f, z * inv};
}

} // namespace

SpatialAudioParams computeSpatialAudio(
    Vec3 listenerPos,
    Quat listenerRot,
    Vec3 speakerPos,
    bool isSelf) noexcept {
    SpatialAudioParams out{};
    out.isSelf = isSelf;
    if (isSelf) return out;

    const float dx = speakerPos.x - listenerPos.x;
    const float dy = speakerPos.y - listenerPos.y;
    const float dz = speakerPos.z - listenerPos.z;
    if (!std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(dz)) {
        return out;
    }

    const float distSq = dx * dx + dy * dy + dz * dz;
    const float dist = std::sqrt(distSq);
    out.distanceMeters = dist;
    out.attenuation = std::clamp(1.0f / (1.0f + dist / 18.0f), 0.15f, 1.0f);

    if (dist < 0.05f) {
        return out;
    }

    Vec3 forward{0.0f, 0.0f, 1.0f};
    Vec3 right{1.0f, 0.0f, 0.0f};

    const float qNormSq = listenerRot.x * listenerRot.x + listenerRot.y * listenerRot.y +
                          listenerRot.z * listenerRot.z + listenerRot.w * listenerRot.w;
    if (std::isfinite(qNormSq) && qNormSq > 1e-6f) {
        const float inv = 1.0f / std::sqrt(qNormSq);
        const float qx = listenerRot.x * inv;
        const float qy = listenerRot.y * inv;
        const float qz = listenerRot.z * inv;
        const float qw = listenerRot.w * inv;

        // Rotate +Z (forward) and +X (right) by listener quaternion, project to XZ plane.
        const float fx = 2.0f * (qx * qz + qw * qy);
        const float fz = 1.0f - 2.0f * (qx * qx + qy * qy);
        const float rx = 1.0f - 2.0f * (qy * qy + qz * qz);
        const float rz = 2.0f * (qx * qz - qw * qy);

        forward = normalizeHoriz(fx, fz, forward);
        right = normalizeHoriz(rx, rz, right);
    }

    const float horizSq = dx * dx + dz * dz;
    if (horizSq < 1e-6f) return out;
    const float horizInv = 1.0f / std::sqrt(horizSq);
    const float dirX = dx * horizInv;
    const float dirZ = dz * horizInv;

    const float fDot = dirX * forward.x + dirZ * forward.z;
    const float rDot = dirX * right.x + dirZ * right.z;
    const float rad = std::atan2(rDot, fDot);
    out.azimuthDeg = std::clamp(rad * kRadToDeg, -180.0f, 180.0f);
    out.stereoPan = std::clamp(std::sin(rad), -1.0f, 1.0f);
    return out;
}

std::string formatPawnVoiceLine(VoiceTriggerClass trigger, LineKey lineKey) {
    static constexpr std::array<const char*, 3> kEnemySighted{
        "Careful, Arisen—foes approach!",
        "Eyes sharp! We have company ahead.",
        "Steel yourselves—monsters are upon us!"
    };
    static constexpr std::array<const char*, 3> kWeaknessHit{
        "That struck true—their weakness is exposed!",
        "Press the advantage! It reels from that blow!",
        "Keep up that assault—it is working!"
    };
    static constexpr std::array<const char*, 3> kAllyDown{
        "An ally has fallen! Aid them quickly!",
        "Arisen! Our companion needs help at once!",
        "I am down—lend me your hand, Arisen!"
    };
    static constexpr std::array<const char*, 3> kAllyRevived{
        "Back on our feet—thank you, Arisen!",
        "Strength returns. I stand with you again.",
        "Well aided! Let us press forward."
    };
    static constexpr std::array<const char*, 3> kAreaEntered{
        "A new road unfolds before us, Arisen.",
        "Stay vigilant—this terrain may hide traps.",
        "I recall this place. Keep your guard high."
    };
    static constexpr std::array<const char*, 3> kLootFound{
        "A treasure chest lies nearby—worth a look!",
        "Hold a moment, Arisen! I spy useful materials.",
        "Look there—spoils wait for the taking."
    };
    static constexpr std::array<const char*, 3> kCombatCallout{
        "Strength in numbers, Arisen!",
        "Strike together and they shall fall!",
        "I have your flank—onward!"
    };
    static constexpr std::array<const char*, 3> kIdleBanter{
        "What is our next course, Arisen?",
        "This road reminds me of journeys past.",
        "Lead on—we follow your command."
    };
    static constexpr std::array<const char*, 3> kCriticalWarning{
        "Watch yourself! The foe prepares a heavy blow!",
        "Take heed, Arisen—your wounds grow grave!",
        "Retreat a pace! That strike will be fatal!"
    };

    const size_t idx = static_cast<size_t>(lineKey % 3u);
    switch (trigger) {
    case VoiceTriggerClass::EnemySighted: return kEnemySighted[idx];
    case VoiceTriggerClass::WeaknessHit: return kWeaknessHit[idx];
    case VoiceTriggerClass::AllyDown: return kAllyDown[idx];
    case VoiceTriggerClass::AllyRevived: return kAllyRevived[idx];
    case VoiceTriggerClass::AreaEntered: return kAreaEntered[idx];
    case VoiceTriggerClass::LootFound: return kLootFound[idx];
    case VoiceTriggerClass::CombatCallout: return kCombatCallout[idx];
    case VoiceTriggerClass::IdleBanter: return kIdleBanter[idx];
    case VoiceTriggerClass::CriticalWarning: return kCriticalWarning[idx];
    }
    return kIdleBanter[0];
}

std::string formatSpatialDirectionCue(const SpatialAudioParams& spatial) {
    if (spatial.isSelf) return "[Self]";
    const int dist = std::max(0, static_cast<int>(std::lround(spatial.distanceMeters)));
    if (dist <= 1) return "[Nearby]";
    const char* dir = "Ahead";
    const float az = spatial.azimuthDeg;
    if (az >= -45.0f && az <= 45.0f) dir = "Ahead";
    else if (az > 45.0f && az < 135.0f) dir = "Right";
    else if (az < -45.0f && az > -135.0f) dir = "Left";
    else dir = "Behind";

    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "[%s %dm]", dir, dist);
    return buf;
}

void VoiceSubtitleFeed::push(VoiceSubtitleEntry entry) {
    if (entry.expiresAtMs <= entry.createdAtMs) {
        entry.expiresAtMs = entry.createdAtMs + kDefaultTtlMs;
    }
    while (entries_.size() >= kMaxEntries) {
        entries_.pop_front();
    }
    entries_.push_back(std::move(entry));
}

std::vector<VoiceSubtitleEntry> VoiceSubtitleFeed::active(uint64_t nowMs) {
    while (!entries_.empty() && nowMs >= entries_.front().expiresAtMs) {
        entries_.pop_front();
    }
    std::erase_if(entries_, [nowMs](const VoiceSubtitleEntry& e) {
        return nowMs >= e.expiresAtMs;
    });
    return {entries_.begin(), entries_.end()};
}

std::vector<VoiceSubtitleEntry> VoiceSubtitleFeed::snapshot(uint64_t nowMs) const {
    std::vector<VoiceSubtitleEntry> out;
    out.reserve(entries_.size());
    for (const auto& e : entries_) {
        if (nowMs < e.expiresAtMs) out.push_back(e);
    }
    return out;
}

void VoiceSubtitleFeed::clear() noexcept {
    entries_.clear();
}

} // namespace ddcoop
