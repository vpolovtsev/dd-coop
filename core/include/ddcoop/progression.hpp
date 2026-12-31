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

    // Idempotent item pickup duplication keyed by (originPlayerId, eventId).
    // When nowMs > 0 and msg.sourceType == 2 (TreasureBox), also enforces a session-wide
    // 15-second dedup window keyed by (itemId, count) to prevent double-multiplying shared chests.
    static constexpr uint64_t kChestDedupWindowMs = 15000;
    bool reserveItemPickupDup(const ItemPickupDupMsg& msg, uint64_t nowMs = 0);
    bool commitItemPickupDup(PlayerId originPlayerId, EventId eventId, uint64_t nowMs = 0);
    bool abortItemPickupDup(PlayerId originPlayerId, EventId eventId);
    bool isChestInDedupWindow(int32_t itemId, int32_t count, uint64_t nowMs) const noexcept;
    bool tryClaimChestWindow(int32_t itemId, int32_t count, uint64_t nowMs);
    void clearChestDedupWindow() noexcept;

    // Idempotent reward duplication (0=Gold, 1=NonKillXp) keyed by (originPlayerId, eventId), capped.
    std::optional<RewardDupMsg> reserveRewardDup(const RewardDupMsg& msg);
    bool commitRewardDup(PlayerId originPlayerId, EventId eventId);
    bool abortRewardDup(PlayerId originPlayerId, EventId eventId);
    void clearPlayerDupHistory(PlayerId originPlayerId);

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

    struct OriginEventKey {
        PlayerId originPlayerId{kInvalidPlayerId};
        EventId eventId{0};
        bool operator==(const OriginEventKey&) const noexcept = default;
    };
    struct OriginEventKeyHash {
        size_t operator()(const OriginEventKey& k) const noexcept {
            const uint64_t h1 = std::hash<PlayerId>{}(k.originPlayerId);
            const uint64_t h2 = std::hash<EventId>{}(k.eventId);
            return static_cast<size_t>(h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2)));
        }
    };
    struct OriginEventHistory {
        std::unordered_set<OriginEventKey, OriginEventKeyHash> seen;
        std::deque<OriginEventKey> order;
    };
    bool recordOriginEventKey(OriginEventHistory& history, OriginEventKey key);

    struct ChestDedupKey {
        int32_t itemId{0};
        int32_t count{0};
        bool operator==(const ChestDedupKey&) const noexcept = default;
    };
    struct ChestDedupKeyHash {
        size_t operator()(const ChestDedupKey& k) const noexcept {
            const uint64_t packed = (static_cast<uint64_t>(static_cast<uint32_t>(k.itemId)) << 32) |
                                    static_cast<uint32_t>(k.count);
            return std::hash<uint64_t>{}(packed);
        }
    };
    struct PendingItemPickup {
        int32_t itemId{0};
        int32_t count{0};
        uint8_t sourceType{0};
        uint64_t nowMs{0};
    };
    static constexpr size_t kMaxChestWindowEntries = 256;
    void pruneExpiredChests(uint64_t nowMs);

    uint64_t sessionSeed_{0};
    size_t maxDedupHistory_{4096};
    RewardCaps caps_{};
    EventHistory kills_;
    EventHistory loot_;
    EventHistory quests_;
    OriginEventHistory itemPickups_;
    OriginEventHistory rewardDups_;
    std::unordered_map<EventId, LocalRewardGrant> pendingKills_;
    std::unordered_set<EventId> pendingLoot_;
    std::unordered_map<OriginEventKey, PendingItemPickup, OriginEventKeyHash> pendingItemPickups_;
    std::unordered_set<ChestDedupKey, ChestDedupKeyHash> pendingChests_;
    std::unordered_map<ChestDedupKey, uint64_t, ChestDedupKeyHash> recentChests_;
    std::unordered_map<OriginEventKey, RewardDupMsg, OriginEventKeyHash> pendingRewardDups_;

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
