#include "ddcoop/progression.hpp"

#include <algorithm>

namespace ddcoop {

namespace {

uint64_t splitmix64(uint64_t x) noexcept {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

} // namespace

uint64_t computeInstancedLootSeed(uint64_t sessionSeed, EventId eventId, PlayerId localPlayerId, uint32_t bonusSeed) noexcept {
    uint64_t h = splitmix64(sessionSeed);
    h = splitmix64(h ^ eventId);
    h = splitmix64(h ^ (static_cast<uint64_t>(localPlayerId) * 0x100000001b3ULL));
    h = splitmix64(h ^ static_cast<uint64_t>(bonusSeed));
    return h;
}

ProgressionTracker::ProgressionTracker(uint64_t sessionSeed, size_t maxDedupHistory)
    : sessionSeed_(sessionSeed), maxDedupHistory_(maxDedupHistory) {}

void ProgressionTracker::reset(uint64_t newSessionSeed) {
    sessionSeed_ = newSessionSeed;
    kills_ = {};
    loot_ = {};
    quests_ = {};
    itemPickups_ = {};
    rewardDups_ = {};
    pendingKills_.clear();
    pendingLoot_.clear();
    pendingItemPickups_.clear();
    pendingChests_.clear();
    recentChests_.clear();
    pendingRewardDups_.clear();
    totalArisenXp_ = 0;
    totalPawnXp_ = 0;
    totalArisenDcp_ = 0;
    totalPawnDcp_ = 0;
    totalGold_ = 0;
    killEventsApplied_ = 0;
    lootDropsRolled_ = 0;
    questStages_.clear();
}

void ProgressionTracker::resetIfSeedChanged(uint64_t newSessionSeed) {
    if (newSessionSeed != sessionSeed_) reset(newSessionSeed);
}

bool ProgressionTracker::recordEventId(EventHistory& history, EventId id) {
    if (id == 0 || !history.seen.insert(id).second) return false;
    history.order.push_back(id);
    while (history.order.size() > maxDedupHistory_) {
        history.seen.erase(history.order.front());
        history.order.pop_front();
    }
    return true;
}

std::optional<LocalRewardGrant> ProgressionTracker::processEnemyKilled(
    const EnemyKilledMsg& msg,
    bool mainPawnParked,
    bool localEngineCredited) {
    auto grant = reserveEnemyKilled(msg, mainPawnParked, localEngineCredited);
    if (grant && !commitEnemyKilled(msg.eventId)) return std::nullopt;
    return grant;
}

std::optional<LocalRewardGrant> ProgressionTracker::reserveEnemyKilled(
    const EnemyKilledMsg& msg, bool mainPawnParked, bool localEngineCredited) {
    if (msg.eventId == 0 || kills_.seen.contains(msg.eventId) || pendingKills_.contains(msg.eventId)) {
        return std::nullopt;
    }

    LocalRewardGrant grant{};
    grant.eventId = msg.eventId;
    grant.arisenXp = std::min(msg.xpReward, caps_.maxXpPerKill);
    grant.arisenDcp = std::min(msg.dcpReward, caps_.maxDcpPerKill);
    // Personal Main Pawn ALWAYS receives full XP/DCP even when parked in 3P/4P!
    grant.mainPawnXp = grant.arisenXp;
    grant.mainPawnDcp = grant.arisenDcp;
    grant.gold = std::min(msg.goldDropBase, caps_.maxGoldPerKill);
    grant.mainPawnWasParked = mainPawnParked;
    grant.localEngineCredited = localEngineCredited;
    pendingKills_.emplace(grant.eventId, grant);
    return grant;
}

bool ProgressionTracker::commitEnemyKilled(EventId id) {
    const auto it = pendingKills_.find(id);
    if (it == pendingKills_.end() || !recordEventId(kills_, id)) return false;
    const auto& grant = it->second;
    totalArisenXp_ += grant.arisenXp;
    totalPawnXp_ += grant.mainPawnXp;
    totalArisenDcp_ += grant.arisenDcp;
    totalPawnDcp_ += grant.mainPawnDcp;
    totalGold_ += grant.gold;
    ++killEventsApplied_;
    pendingKills_.erase(it);
    return true;
}

bool ProgressionTracker::abortEnemyKilled(EventId id) {
    return pendingKills_.erase(id) != 0;
}

std::optional<InstancedLootRoll> ProgressionTracker::processInstancedLootDrop(
    const InstancedLootDropMsg& msg,
    PlayerId localPlayerId) {
    auto roll = reserveInstancedLootDrop(msg, localPlayerId);
    if (roll && !commitInstancedLootDrop(msg.eventId)) return std::nullopt;
    return roll;
}

std::optional<InstancedLootRoll> ProgressionTracker::reserveInstancedLootDrop(
    const InstancedLootDropMsg& msg, PlayerId localPlayerId) {
    if (msg.eventId == 0 || loot_.seen.contains(msg.eventId) || !pendingLoot_.insert(msg.eventId).second) {
        return std::nullopt;
    }

    const uint64_t seed = computeInstancedLootSeed(sessionSeed_, msg.eventId, localPlayerId, msg.bonusSeed);
    InstancedLootRoll roll{};
    roll.eventId = msg.eventId;
    roll.lootTableId = msg.lootTableId;
    roll.deterministicSeed = seed;
    roll.rollValue = static_cast<uint32_t>(seed & 0xFFFFFFFFu);
    roll.position = msg.position;

    return roll;
}

bool ProgressionTracker::commitInstancedLootDrop(EventId id) {
    if (!pendingLoot_.contains(id) || !recordEventId(loot_, id)) return false;
    pendingLoot_.erase(id);
    ++lootDropsRolled_;
    return true;
}

bool ProgressionTracker::abortInstancedLootDrop(EventId id) {
    return pendingLoot_.erase(id) != 0;
}

bool ProgressionTracker::shouldApplyQuestEvent(
    const QuestSyncEventMsg& msg,
    QuestSyncPolicy policy,
    uint32_t localCurrentStage,
    bool hasLocalQuest) {
    if (msg.eventId == 0 || quests_.seen.contains(msg.eventId)) {
        return false;
    }
    switch (policy) {
    case QuestSyncPolicy::HostOnly:
        return false;
    case QuestSyncPolicy::Always:
        return msg.toStage >= localCurrentStage || msg.eventKind == 0;
    case QuestSyncPolicy::MatchingForwardSafe:
        if (msg.eventKind == 3) return false;
        if (msg.eventKind == 0) {
            return !hasLocalQuest; // Accept only if not already active
        }
        // Only advance forward if local quest is active and at the prerequisite stage
        return hasLocalQuest && localCurrentStage == msg.fromStage && msg.toStage > localCurrentStage;
    }
    return false;
}

void ProgressionTracker::markQuestEventApplied(EventId eventId, uint32_t questId, uint32_t newStage) {
    if (recordEventId(quests_, eventId)) questStages_[questId] = newStage;
}

bool ProgressionTracker::recordOriginEventKey(OriginEventHistory& history, OriginEventKey key) {
    if (key.originPlayerId == kInvalidPlayerId || key.eventId == 0 || !history.seen.insert(key).second) {
        return false;
    }
    history.order.push_back(key);
    while (history.order.size() > maxDedupHistory_) {
        history.seen.erase(history.order.front());
        history.order.pop_front();
    }
    return true;
}

void ProgressionTracker::pruneExpiredChests(uint64_t nowMs) {
    if (nowMs == 0) return;
    std::erase_if(recentChests_, [nowMs](const auto& entry) {
        return nowMs < entry.second || (nowMs - entry.second) >= kChestDedupWindowMs;
    });
}

bool ProgressionTracker::isChestInDedupWindow(int32_t itemId, int32_t count, uint64_t nowMs) const noexcept {
    if (nowMs == 0 || itemId <= 0 || count < 1 || count > 99) return false;
    const ChestDedupKey key{itemId, count};
    if (pendingChests_.contains(key)) return true;
    const auto it = recentChests_.find(key);
    if (it == recentChests_.end()) return false;
    return nowMs >= it->second && (nowMs - it->second) < kChestDedupWindowMs;
}

bool ProgressionTracker::tryClaimChestWindow(int32_t itemId, int32_t count, uint64_t nowMs) {
    if (nowMs == 0 || itemId <= 0 || count < 1 || count > 99) return true;
    pruneExpiredChests(nowMs);
    const ChestDedupKey key{itemId, count};
    if (pendingChests_.contains(key)) return false;
    if (const auto it = recentChests_.find(key);
        it != recentChests_.end() && nowMs >= it->second && (nowMs - it->second) < kChestDedupWindowMs) {
        return false;
    }
    if (recentChests_.size() >= kMaxChestWindowEntries) {
        auto oldest = recentChests_.begin();
        for (auto cur = std::next(recentChests_.begin()); cur != recentChests_.end(); ++cur) {
            if (cur->second < oldest->second) oldest = cur;
        }
        recentChests_.erase(oldest);
    }
    recentChests_[key] = nowMs;
    return true;
}

void ProgressionTracker::clearChestDedupWindow() noexcept {
    pendingChests_.clear();
    recentChests_.clear();
}

bool ProgressionTracker::reserveItemPickupDup(const ItemPickupDupMsg& msg, uint64_t nowMs) {
    if (msg.originPlayerId == kInvalidPlayerId || msg.eventId == 0 ||
        msg.itemId <= 0 || msg.count < 1 || msg.count > 99 || msg.sourceType > 4u) {
        return false;
    }
    const OriginEventKey key{msg.originPlayerId, msg.eventId};
    if (itemPickups_.seen.contains(key) || pendingItemPickups_.contains(key)) {
        return false;
    }
    const bool trackChest = (msg.sourceType == 2u && nowMs > 0);
    if (trackChest) {
        pruneExpiredChests(nowMs);
        if (isChestInDedupWindow(msg.itemId, msg.count, nowMs)) {
            return false;
        }
        pendingChests_.insert(ChestDedupKey{msg.itemId, msg.count});
    }
    pendingItemPickups_.emplace(key, PendingItemPickup{msg.itemId, msg.count, msg.sourceType, nowMs});
    return true;
}

bool ProgressionTracker::commitItemPickupDup(PlayerId originPlayerId, EventId eventId, uint64_t nowMs) {
    const OriginEventKey key{originPlayerId, eventId};
    const auto it = pendingItemPickups_.find(key);
    if (it == pendingItemPickups_.end() || !recordOriginEventKey(itemPickups_, key)) {
        return false;
    }
    const PendingItemPickup pending = it->second;
    pendingItemPickups_.erase(it);
    if (pending.sourceType == 2u && pending.nowMs > 0) {
        pendingChests_.erase(ChestDedupKey{pending.itemId, pending.count});
        const uint64_t commitTs = (nowMs > 0) ? nowMs : pending.nowMs;
        (void)tryClaimChestWindow(pending.itemId, pending.count, commitTs);
    }
    return true;
}

bool ProgressionTracker::abortItemPickupDup(PlayerId originPlayerId, EventId eventId) {
    const auto it = pendingItemPickups_.find(OriginEventKey{originPlayerId, eventId});
    if (it == pendingItemPickups_.end()) return false;
    if (it->second.sourceType == 2u && it->second.nowMs > 0) {
        pendingChests_.erase(ChestDedupKey{it->second.itemId, it->second.count});
    }
    pendingItemPickups_.erase(it);
    return true;
}

std::optional<RewardDupMsg> ProgressionTracker::reserveRewardDup(const RewardDupMsg& msg) {
    if (msg.originPlayerId == kInvalidPlayerId || msg.eventId == 0 || msg.kind > 1u) {
        return std::nullopt;
    }
    const OriginEventKey key{msg.originPlayerId, msg.eventId};
    if (rewardDups_.seen.contains(key) || pendingRewardDups_.contains(key)) {
        return std::nullopt;
    }
    RewardDupMsg capped = msg;
    if (capped.kind == 0u) {
        capped.amount = std::min(capped.amount, caps_.maxGoldPerKill);
        capped.secondaryAmount = 0u;
    } else {
        capped.amount = std::min(capped.amount, caps_.maxXpPerKill);
        capped.secondaryAmount = std::min(capped.secondaryAmount, caps_.maxDcpPerKill);
    }
    if (capped.amount == 0 && capped.secondaryAmount == 0) {
        return std::nullopt;
    }
    pendingRewardDups_.emplace(key, capped);
    return capped;
}

bool ProgressionTracker::commitRewardDup(PlayerId originPlayerId, EventId eventId) {
    const OriginEventKey key{originPlayerId, eventId};
    const auto it = pendingRewardDups_.find(key);
    if (it == pendingRewardDups_.end() || !recordOriginEventKey(rewardDups_, key)) {
        return false;
    }
    if (it->second.kind == 0u) {
        totalGold_ += it->second.amount;
    } else {
        totalArisenXp_ += it->second.amount;
        totalArisenDcp_ += it->second.secondaryAmount;
    }
    pendingRewardDups_.erase(it);
    return true;
}

bool ProgressionTracker::abortRewardDup(PlayerId originPlayerId, EventId eventId) {
    return pendingRewardDups_.erase(OriginEventKey{originPlayerId, eventId}) != 0;
}

void ProgressionTracker::clearPlayerDupHistory(PlayerId originPlayerId) {
    auto eraseFor = [originPlayerId](OriginEventHistory& history) {
        std::erase_if(history.seen, [originPlayerId](const OriginEventKey& k) {
            return k.originPlayerId == originPlayerId;
        });
        std::erase_if(history.order, [originPlayerId](const OriginEventKey& k) {
            return k.originPlayerId == originPlayerId;
        });
    };
    eraseFor(itemPickups_);
    eraseFor(rewardDups_);
    for (auto it = pendingItemPickups_.begin(); it != pendingItemPickups_.end();) {
        if (it->first.originPlayerId == originPlayerId) {
            if (it->second.sourceType == 2u && it->second.nowMs > 0) {
                pendingChests_.erase(ChestDedupKey{it->second.itemId, it->second.count});
            }
            it = pendingItemPickups_.erase(it);
        } else {
            ++it;
        }
    }
    std::erase_if(pendingRewardDups_, [originPlayerId](const auto& entry) {
        return entry.first.originPlayerId == originPlayerId;
    });
}

} // namespace ddcoop
