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
    pendingKills_.clear();
    pendingLoot_.clear();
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

} // namespace ddcoop
