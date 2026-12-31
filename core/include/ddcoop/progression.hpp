#pragma once

#include "ddcoop/protocol.hpp"
#include "ddcoop/types.hpp"

#include <cstdint>
#include <deque>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace ddcoop {

enum class QuestSyncPolicy : uint8_t {
    HostOnly = 0,            // Never mutate guest quests
    MatchingForwardSafe = 1, // Default: advance guest quest only if at expected prerequisite stage & monotonic
    Always = 2,              // Force mirror host quest stage
};

struct RewardCaps {
    uint32_t maxXpPerKill{100000};
    uint32_t maxDcpPerKill{25000};
    uint32_t maxGoldPerKill{50000};
};

struct LocalRewardGrant {
    EventId eventId{0};
    uint32_t arisenXp{0};
    uint32_t arisenDcp{0};
    uint32_t mainPawnXp{0};
    uint32_t mainPawnDcp{0};
    uint32_t gold{0};
    bool mainPawnWasParked{false};
    bool localEngineCredited{false};
};

struct InstancedLootRoll {
    EventId eventId{0};
    uint32_t lootTableId{0};
    uint64_t deterministicSeed{0};
    uint32_t rollValue{0};
    Vec3 position{};
};

// Deterministic 64-bit hash combining sessionSeed, eventId, and localPlayerId.
uint64_t computeInstancedLootSeed(uint64_t sessionSeed, EventId eventId, PlayerId localPlayerId, uint32_t bonusSeed = 0) noexcept;

class ProgressionTracker {
public:
    explicit ProgressionTracker(uint64_t sessionSeed = 0, size_t maxDedupHistory = 4096);

    void reset(uint64_t newSessionSeed);
    void resetIfSeedChanged(uint64_t newSessionSeed);
    void setRewardCaps(RewardCaps caps) noexcept { caps_ = caps; }
    uint64_t sessionSeed() const noexcept { return sessionSeed_; }

    // Reserve before applying to the adapter. Commit only on success, otherwise abort for retry.
    std::optional<LocalRewardGrant> reserveEnemyKilled(
        const EnemyKilledMsg& msg,
        bool mainPawnParked,
        bool localEngineCredited = false);
    bool commitEnemyKilled(EventId id);
    bool abortEnemyKilled(EventId id);
    std::optional<InstancedLootRoll> reserveInstancedLootDrop(const InstancedLootDropMsg& msg, PlayerId localPlayerId);
    bool commitInstancedLootDrop(EventId id);
    bool abortInstancedLootDrop(EventId id);

    // Idempotent EnemyKilled processing: grants XP/DCP/gold to BOTH local Arisen AND personal Main Pawn
    // (even when the personal Main Pawn is parked in 3P/4P!).
    std::optional<LocalRewardGrant> processEnemyKilled(
        const EnemyKilledMsg& msg,
        bool mainPawnParked,
        bool localEngineCredited = false);

    // Idempotent per-player instanced loot roll.
    std::optional<InstancedLootRoll> processInstancedLootDrop(
        const InstancedLootDropMsg& msg,
        PlayerId localPlayerId);

    // Evaluates whether a QuestSyncEvent should be applied locally under policy.
    bool shouldApplyQuestEvent(
        const QuestSyncEventMsg& msg,
        QuestSyncPolicy policy,
        uint32_t localCurrentStage,
        bool hasLocalQuest);

    // Commit quest stage after applying (deduplicates eventId).
    void markQuestEventApplied(EventId eventId, uint32_t questId, uint32_t newStage);

    uint64_t totalArisenXp() const noexcept { return totalArisenXp_; }
    uint64_t totalPawnXp() const noexcept { return totalPawnXp_; }
    uint64_t totalArisenDcp() const noexcept { return totalArisenDcp_; }
    uint64_t totalPawnDcp() const noexcept { return totalPawnDcp_; }
    uint64_t totalGold() const noexcept { return totalGold_; }
    size_t killEventsApplied() const noexcept { return killEventsApplied_; }
    size_t lootDropsRolled() const noexcept { return lootDropsRolled_; }

private:
    struct EventHistory {
        std::unordered_set<EventId> seen;
        std::deque<EventId> order;
    };
    bool recordEventId(EventHistory& history, EventId id);

    uint64_t sessionSeed_{0};
    size_t maxDedupHistory_{4096};
    RewardCaps caps_{};
    EventHistory kills_;
    EventHistory loot_;
    EventHistory quests_;
    std::unordered_map<EventId, LocalRewardGrant> pendingKills_;
    std::unordered_set<EventId> pendingLoot_;

    uint64_t totalArisenXp_{0};
    uint64_t totalPawnXp_{0};
    uint64_t totalArisenDcp_{0};
    uint64_t totalPawnDcp_{0};
    uint64_t totalGold_{0};
    size_t killEventsApplied_{0};
    size_t lootDropsRolled_{0};
    std::unordered_map<uint32_t, uint32_t> questStages_;
};

} // namespace ddcoop
