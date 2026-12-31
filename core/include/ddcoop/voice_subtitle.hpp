#pragma once

#include "ddcoop/protocol.hpp"
#include "ddcoop/types.hpp"

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace ddcoop {

struct SpatialAudioParams {
    float distanceMeters{0.0f};
    float azimuthDeg{0.0f};   // [-180, 180]: 0 ahead, +90 right, -90 left
    float stereoPan{0.0f};    // [-1, 1]: -1 full left, +1 full right
    float attenuation{1.0f};  // [0.15, 1.0]
    bool isSelf{false};
};

// Computes stereo pan, attenuation, and listener-relative azimuth for a speaker.
// Falls back to forward=(0,0,1), right=(1,0,0) when listenerRot is degenerate.
SpatialAudioParams computeSpatialAudio(
    Vec3 listenerPos,
    Quat listenerRot,
    Vec3 speakerPos,
    bool isSelf = false) noexcept;

// Maps a Dragon's Dogma voice trigger class + lineKey to a concise lore-faithful line.
std::string formatPawnVoiceLine(VoiceTriggerClass trigger, LineKey lineKey);

// Formats a concise directional cue, e.g. "[Self]", "[Left 8m]", "[Ahead 12m]".
std::string formatSpatialDirectionCue(const SpatialAudioParams& spatial);

struct VoiceSubtitleEntry {
    PlayerId ownerPlayerId{kInvalidPlayerId};
    UtteranceId utteranceId{0};
    std::string speakerLabel; // "PlayerName (PawnName)"
    std::string lineText;
    std::string directionCue;
    uint32_t voiceTypeId{0};
    int16_t pitchQ8{0};
    VoiceTriggerClass trigger{VoiceTriggerClass::IdleBanter};
    Vec3 speakerPos{};
    float distanceMeters{0.0f};
    float azimuthDeg{0.0f};
    uint64_t createdAtMs{0};
    uint64_t expiresAtMs{0};
    bool fromLiveAiPawn{false};
    bool audibleTriggered{false};
};

// Bounded subtitle ring/feed with TTL pruning for in-game overlays & status JSON.
class VoiceSubtitleFeed {
public:
    static constexpr size_t kMaxEntries = 8;
    static constexpr uint64_t kDefaultTtlMs = 4500;

    void push(VoiceSubtitleEntry entry);
    std::vector<VoiceSubtitleEntry> active(uint64_t nowMs);
    std::vector<VoiceSubtitleEntry> snapshot(uint64_t nowMs) const;
    void clear() noexcept;

private:
    std::deque<VoiceSubtitleEntry> entries_;
};

} // namespace ddcoop
