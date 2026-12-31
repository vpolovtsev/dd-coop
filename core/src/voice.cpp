#include "ddcoop/voice.hpp"

#include <algorithm>

namespace ddcoop {

VoiceEligibility evaluateVoiceEligibility(
    PlayerId playerId,
    const PartyLayout& layout,
    bool hostSpeaksIn3P) {
    VoiceEligibility res{};

    bool isHost = false;
    bool seated = false;
    for (const auto& s : layout.slots) {
        if (s.ownerPlayerId == playerId &&
            (s.role == PartySlotRole::HostArisen || s.role == PartySlotRole::GuestArisen)) {
            isHost = s.role == PartySlotRole::HostArisen;
            seated = true;
            break;
        }
    }

    if (!seated || playerId == kInvalidPlayerId) return {false, false};

    const bool pawnDisplaced =
        std::find(layout.displacedPawnOwners.begin(), layout.displacedPawnOwners.end(), playerId) !=
        layout.displacedPawnOwners.end();

    if (layout.activeHumanCount <= 2) {
        // 1P / 2P: Both live AI pawns speak natively.
        res.liveAiPawnSpeaksNatively = true;
        res.playerSpeaksWithOwnPawnVoice = false;
    } else if (layout.activeHumanCount == 3) {
        // 3P: Displaced guests (P2, P3) speak using their own Main Pawns' voices.
        // Host's live AI Main Pawn speaks for itself unless hostSpeaksIn3P is enabled.
        if (isHost) {
            res.liveAiPawnSpeaksNatively = !hostSpeaksIn3P;
            res.playerSpeaksWithOwnPawnVoice = hostSpeaksIn3P;
        } else {
            res.liveAiPawnSpeaksNatively = !pawnDisplaced;
            res.playerSpeaksWithOwnPawnVoice = pawnDisplaced;
        }
    } else {
        // 4P: ALL 4 players (including Host P1!) speak using their own personal Main Pawns' voices.
        res.liveAiPawnSpeaksNatively = false;
        res.playerSpeaksWithOwnPawnVoice = true;
    }
    return res;
}

VoiceArbiter::VoiceArbiter(VoiceArbiterConfig cfg) : cfg_(cfg) {}

void VoiceArbiter::reset() {
    profiles_.clear();
    lastSpokeTick_.clear();
    speakerCooldownUntil_.clear();
    dedupEntries_.clear();
    active_.reset();
    bypassTokens_.clear();
    grantHistory_.clear();
    grantedUtteranceOrder_.clear();
    grantedUtterances_.clear();
    suppressedCount_ = 0;
}

void VoiceArbiter::clearPlayerUtterances(PlayerId ownerPlayerId) noexcept {
    const auto owned = [ownerPlayerId](const UtteranceKey& key) { return key.ownerPlayerId == ownerPlayerId; };
    std::erase_if(grantedUtterances_, owned);
    std::erase_if(grantedUtteranceOrder_, owned);
    std::erase_if(grantHistory_, [ownerPlayerId](const VoiceGrantMsg& grant) {
        return grant.intent.ownerPlayerId == ownerPlayerId;
    });
}

void VoiceArbiter::registerProfile(const VoiceProfile& profile) {
    profiles_[profile.ownerPlayerId] = profile;
}

void VoiceArbiter::removeProfile(PlayerId ownerPlayerId) {
    profiles_.erase(ownerPlayerId);
}

const VoiceProfile* VoiceArbiter::findProfile(PlayerId ownerPlayerId) const noexcept {
    auto it = profiles_.find(ownerPlayerId);
    return it == profiles_.end() ? nullptr : &it->second;
}

void VoiceArbiter::tick(SimTick nowTick) {
    std::erase_if(bypassTokens_, [nowTick](const auto& item) {
        return static_cast<int32_t>(nowTick - item.second.expiresAtTick) >= 0;
    });
    if (active_.has_value() && nowTick >= active_->endsAtTick) {
        active_.reset();
    }
    dedupEntries_.erase(
        std::remove_if(dedupEntries_.begin(), dedupEntries_.end(),
            [nowTick](const DedupEntry& e) { return nowTick >= e.expiresAtTick; }),
        dedupEntries_.end());
}

std::optional<VoiceGrantMsg> VoiceArbiter::submitIntent(
    const VoiceIntentMsg& intent,
    const PartyLayout& layout,
    SimTick nowTick,
    bool hostSpeaksIn3P,
    uint32_t connectionNonce) {
    tick(nowTick);

    const UtteranceKey key{intent.ownerPlayerId, connectionNonce, intent.utteranceId};
    if (grantedUtterances_.contains(key)) {
        ++suppressedCount_;
        return std::nullopt;
    }

    // The wire intent carries a deadline only. Combat requires a bounded, explicit TTL.
    const SimTick remaining = intent.expiresAtTick - nowTick;
    if ((intent.expiresAtTick != 0 && static_cast<int32_t>(remaining) <= 0) ||
        (intent.priority == VoicePriority::Combat &&
         (intent.expiresAtTick == 0 || remaining > cfg_.combatMaxAgeTicks))) {
        ++suppressedCount_;
        return std::nullopt;
    }

    // Eligibility check against 2P/3P/4P rules.
    const VoiceEligibility elig = evaluateVoiceEligibility(intent.ownerPlayerId, layout, hostSpeaksIn3P);
    if (intent.fromLiveAiPawn && !elig.liveAiPawnSpeaksNatively) {
        ++suppressedCount_;
        return std::nullopt;
    }
    if (!intent.fromLiveAiPawn && !elig.playerSpeaksWithOwnPawnVoice) {
        ++suppressedCount_;
        return std::nullopt;
    }

    // Critical bypasses speaker cooldown and trigger/subject dedup. Exact repeats are rejected above.
    if (intent.priority != VoicePriority::Critical) {
        auto cdIt = speakerCooldownUntil_.find(intent.ownerPlayerId);
        if (cdIt != speakerCooldownUntil_.end() && nowTick < cdIt->second) {
            ++suppressedCount_;
            return std::nullopt;
        }
        for (const auto& d : dedupEntries_) {
            if (d.trigger == intent.trigger && d.subject == intent.subjectNetId && nowTick < d.expiresAtTick) {
                ++suppressedCount_;
                return std::nullopt;
            }
        }
    }

    // Channel busy check: only Critical can interrupt an active line.
    if (active_.has_value()) {
        if (intent.priority == VoicePriority::Critical && active_->grant.intent.priority != VoicePriority::Critical) {
            active_.reset();
        } else {
            ++suppressedCount_;
            return std::nullopt;
        }
    }

    VoiceGrantMsg grant{};
    grant.intent = intent;
    grant.startTick = nowTick;
    grant.bypassToken = nextBypassToken_++;
    if (nextBypassToken_ == 0) ++nextBypassToken_;

    if (const auto* prof = findProfile(intent.ownerPlayerId)) {
        grant.voiceTypeId = prof->voiceTypeId;
        grant.pitchQ8 = prof->pitchQ8;
        if (!prof->playerName.empty() && !prof->pawnName.empty()) {
            grant.speakerLabel = prof->playerName + " (" + prof->pawnName + ")";
        } else if (!prof->pawnName.empty()) {
            grant.speakerLabel = prof->pawnName;
        } else {
            grant.speakerLabel = prof->playerName;
        }
    } else {
        grant.speakerLabel = "Player" + std::to_string(intent.ownerPlayerId);
    }

    grant.speakerLabel = truncateUtf8(grant.speakerLabel, 128);
    active_ = ActiveLine{grant, nowTick + cfg_.defaultLineDurationTicks};
    lastSpokeTick_[intent.ownerPlayerId] = nowTick;
    speakerCooldownUntil_[intent.ownerPlayerId] = nowTick + cfg_.perSpeakerCooldownTicks;
    dedupEntries_.push_back(DedupEntry{intent.trigger, intent.subjectNetId, nowTick + cfg_.dedupWindowTicks});
    if (grantHistory_.size() == kMaxGrantHistory) {
        grantedUtterances_.erase(grantedUtteranceOrder_.front());
        grantedUtteranceOrder_.pop_front();
        grantHistory_.erase(grantHistory_.begin());
    }
    grantHistory_.push_back(grant);
    grantedUtteranceOrder_.push_back(key);
    grantedUtterances_.insert(key);
    return grant;
}

void VoiceArbiter::registerPlaybackBypass(PlayerId speaker, LineKey lineKey, uint32_t token, SimTick expiresAtTick) {
    if (token == 0 || speaker == kInvalidPlayerId) return;
    bypassTokens_[token] = PlaybackBypass{speaker, lineKey, expiresAtTick};
}

bool VoiceArbiter::consumePlaybackBypass(PlayerId speaker, LineKey lineKey, uint32_t token, SimTick nowTick) {
    auto it = bypassTokens_.find(token);
    if (it == bypassTokens_.end()) return false;
    if (static_cast<int32_t>(nowTick - it->second.expiresAtTick) >= 0) {
        bypassTokens_.erase(it);
        return false;
    }
    if (it->second.speaker != speaker || it->second.lineKey != lineKey) return false;
    bypassTokens_.erase(it);
    return true;
}

} // namespace ddcoop
