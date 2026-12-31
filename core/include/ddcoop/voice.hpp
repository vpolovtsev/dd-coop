#pragma once

#include "ddcoop/protocol.hpp"
#include "ddcoop/session.hpp"
#include "ddcoop/types.hpp"

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ddcoop {

struct VoiceProfile {
    PlayerId ownerPlayerId{kInvalidPlayerId};
    std::string playerName;
    std::string pawnName;
    uint32_t voiceTypeId{0};
    int16_t pitchQ8{0};
    uint8_t inclinationPrimary{0};
    uint8_t inclinationSecondary{0};
    uint32_t knowledgeVersion{1};
    std::vector<std::byte> knowledgeBits;
};

struct VoiceEligibility {
    bool liveAiPawnSpeaksNatively{true};
    bool playerSpeaksWithOwnPawnVoice{false};
};

// Encodes the exact user rule for Pawn Voice Preservation:
//   1P/2P: Both live AI pawns speak natively; human players do not speak pawn lines.
//   3P:    Host's live AI Main Pawn speaks for itself (unless hostSpeaksIn3P==true);
//          P2 and P3 speak using their own personal Main Pawns' voices.
//   4P:    ALL 4 players (including Host P1!) speak using their own personal Main Pawns' voices.
VoiceEligibility evaluateVoiceEligibility(
    PlayerId playerId,
    const PartyLayout& layout,
    bool hostSpeaksIn3P = false);

struct VoiceArbiterConfig {
    SimTick tickRateHz{30};
    SimTick defaultLineDurationTicks{90}; // 3.0s @ 30 Hz
    SimTick perSpeakerCooldownTicks{120}; // 4.0s @ 30 Hz
    SimTick dedupWindowTicks{240};        // 8.0s @ 30 Hz
    SimTick combatMaxAgeTicks{60};        // 2.0s max TTL for combat lines
};

class VoiceArbiter {
public:
    explicit VoiceArbiter(VoiceArbiterConfig cfg = {});

    void reset();
    void registerProfile(const VoiceProfile& profile);
    void removeProfile(PlayerId ownerPlayerId);
    const VoiceProfile* findProfile(PlayerId ownerPlayerId) const noexcept;

    // Submit a voice intent (from a ghost speaker, synthetic trigger, or live AI pawn).
    // Returns a VoiceGrant immediately if admitted, or std::nullopt if suppressed/deduplicated/expired.
    std::optional<VoiceGrantMsg> submitIntent(
        const VoiceIntentMsg& intent,
        const PartyLayout& layout,
        SimTick nowTick,
        bool hostSpeaksIn3P = false,
        uint32_t connectionNonce = 0);
    void clearPlayerUtterances(PlayerId ownerPlayerId) noexcept;

    // Expire active playback, deduplication entries and unused bypass tokens.
    void tick(SimTick nowTick);

    // Register immediately before local playback. Only a matching hook may consume it once.
    void registerPlaybackBypass(PlayerId speaker, LineKey lineKey, uint32_t token, SimTick expiresAtTick);
    bool consumePlaybackBypass(PlayerId speaker, LineKey lineKey, uint32_t token, SimTick nowTick);

    const std::vector<VoiceGrantMsg>& history() const noexcept { return grantHistory_; }
    bool isChannelBusy() const noexcept { return active_.has_value(); }
    uint64_t suppressedCount() const noexcept { return suppressedCount_; }

private:
    struct ActiveLine {
        VoiceGrantMsg grant{};
        SimTick endsAtTick{0};
    };

    struct DedupEntry {
        VoiceTriggerClass trigger{VoiceTriggerClass::IdleBanter};
        NetId subject{};
        SimTick expiresAtTick{0};
    };

    VoiceArbiterConfig cfg_{};
    std::unordered_map<PlayerId, VoiceProfile> profiles_;
    std::unordered_map<PlayerId, SimTick> lastSpokeTick_;
    std::unordered_map<PlayerId, SimTick> speakerCooldownUntil_;
    std::vector<DedupEntry> dedupEntries_;
    std::optional<ActiveLine> active_;
    uint32_t nextBypassToken_{1};
    struct PlaybackBypass {
        PlayerId speaker;
        LineKey lineKey;
        SimTick expiresAtTick;
    };
    std::unordered_map<uint32_t, PlaybackBypass> bypassTokens_;
    struct UtteranceKey {
        PlayerId ownerPlayerId{0};
        uint32_t connectionNonce{0};
        UtteranceId utteranceId{0};
        bool operator==(const UtteranceKey&) const noexcept = default;
    };
    struct UtteranceKeyHash {
        size_t operator()(const UtteranceKey& key) const noexcept {
            const auto owner = (static_cast<uint64_t>(key.ownerPlayerId) << 32) | key.connectionNonce;
            const auto h = std::hash<uint64_t>{}(owner);
            return h ^ (std::hash<UtteranceId>{}(key.utteranceId) + 0x9e3779b9u + (h << 6) + (h >> 2));
        }
    };
    static constexpr size_t kMaxGrantHistory = 256;
    std::vector<VoiceGrantMsg> grantHistory_;
    std::deque<UtteranceKey> grantedUtteranceOrder_;
    std::unordered_set<UtteranceKey, UtteranceKeyHash> grantedUtterances_;
    uint64_t suppressedCount_{0};
};

} // namespace ddcoop
