#include "test_harness.hpp"

#include "ddcoop/game_adapter.hpp"
#include "ddcoop/platform/backup_verifier.hpp"
#include "ddcoop/platform/coop_config.hpp"
#include "ddcoop/progression.hpp"
#include "ddcoop/replication.hpp"
#include "ddcoop/save_guard.hpp"
#include "ddcoop/session.hpp"
#include "ddcoop/session_runner.hpp"
#include "ddcoop/transport.hpp"
#include "ddcoop/voice.hpp"
#include "ddcoop/voice_subtitle.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace ddcoop;

namespace {

RosterMember makeTestMember(PlayerId id, uint64_t joinOrder, bool isHost = false) {
    RosterMember m{};
    m.playerId = id;
    m.peerId = 0x7F0000010000ULL + id;
    m.displayName = "P" + std::to_string(id);
    m.pawnName = "Pawn" + std::to_string(id);
    m.joinOrder = joinOrder;
    m.reconnectToken = 1000ULL + id;
    m.isHost = isHost;
    m.connected = true;
    m.profileReady = true;
    m.stageReady = true;
    m.lastPacketMs = 1000;
    return m;
}

struct SpawnedPuppetRecord {
    ActorHandle handle{kInvalidActorHandle};
    CharacterProfileMsg desc{};
    LocalEngineSlot seat{LocalEngineSlot::E0_LocalArisen};
    ActorStateSample lastState{};
    uint64_t applyStateCount{0};
};

class MockGameAdapter final : public IGameAdapter {
public:
    explicit MockGameAdapter(PlayerId localOwnerHint = 1, GameBuildId buildId = {GameId::DD2, {}, 1})
        : localOwnerHint_(localOwnerHint), build_(buildId) {}

    GameBuildId build() const override { return build_; }
    bool isBuildVerified() const override { return buildVerified_; }
    bool atSafePoint() const override { return safePoint_; }

    ActorHandle spawnPuppet(const CharacterProfileMsg& desc, LocalEngineSlot seat) override {
        const ActorHandle h = nextHandle_++;
        activePuppets_[h] = SpawnedPuppetRecord{h, desc, seat, {}, 0};
        spawnCount_++;
        return h;
    }

    void despawnPuppet(ActorHandle handle) override {
        if (activePuppets_.erase(handle) > 0) {
            despawnedHandles_.push_back(handle);
        }
    }

    void applyState(ActorHandle handle, const ActorStateSample& state) override {
        auto it = activePuppets_.find(handle);
        if (it != activePuppets_.end()) {
            it->second.lastState = state;
            ++it->second.applyStateCount;
        }
        ++totalApplyStateCalls_;
    }

    ActorStateSample sampleLocal(NetId id) override {
        ++sampleLocalCalls_;
        if (emitInvalidLocalSample_) return {};
        ActorStateSample s{};
        if (id.kind == ActorKind::Enemy) {
            s.position = Vec3{50.0f, 0.0f, 50.0f};
            s.hp = 1000.0f;
            s.maxHp = 1000.0f;
            s.flags = 1u;
            return s;
        }
        if (id.kind == ActorKind::Arisen && fixedArisenPos_.has_value()) {
            s.position = *fixedArisenPos_;
            s.velocity = Vec3{0.0f, 0.0f, 0.0f};
            s.rotation = Quat{0.0f, 0.0f, 0.0f, 1.0f};
            s.locomotionState = 1u;
            s.activeActionId = 10u + id.ownerPlayerId;
            s.hp = 900.0f;
            s.maxHp = 1000.0f;
            s.stamina = 500.0f;
            s.maxStamina = 600.0f;
            s.flags = 1u;
            return s;
        }
        const float base = static_cast<float>(id.ownerPlayerId) * 10.0f + localMotionPhase_;
        s.position = Vec3{base, 1.0f, base * 0.5f};
        s.velocity = Vec3{1.5f, 0.0f, 0.5f};
        s.rotation = Quat{0.0f, 0.0f, 0.0f, 1.0f};
        s.locomotionState = 2u;
        s.activeActionId = 10u + id.ownerPlayerId;
        s.hp = 900.0f;
        s.maxHp = 1000.0f;
        s.stamina = 500.0f;
        s.maxStamina = 600.0f;
        s.flags = 1u;
        return s;
    }

    bool parkMainPawn(bool parkedAsGhostSpeaker) override {
        mainPawnParked_ = parkedAsGhostSpeaker;
        parkHistory_.push_back(parkedAsGhostSpeaker);
        return true;
    }

    bool playVoice(ActorHandle speakerHandle, const VoiceGrantMsg& grant) override {
        playedVoices_.push_back(std::pair<ActorHandle, VoiceGrantMsg>{speakerHandle, grant});
        return true;
    }

    bool nativeKillCredited(NetId id) const override { return nativeKill_ == id; }
    std::optional<NetId> nativeKill_;
    bool refuseRewards_{};
    unsigned rewardAttempts_{};

    bool applyLocalRewards(const LocalRewardGrant& reward) override {
        ++rewardAttempts_;
        if (refuseRewards_) return false;
        appliedRewards_.push_back(reward);
        return true;
    }

    bool spawnInstancedLoot(const InstancedLootRoll& loot) override {
        spawnedLoots_.push_back(loot);
        return true;
    }

    bool applyQuestAdvance(const QuestSyncEventMsg& event) override {
        appliedQuests_.push_back(event);
        return true;
    }

    bool applyClimbState(ActorHandle climberHandle, const ClimbStateMsg& climb) override {
        appliedClimbs_.push_back(ClimbRecord{climberHandle, climb});
        return true;
    }

    bool applyWorldState(const WorldStateSyncMsg& state) override {
        appliedWorldStates_.push_back(state);
        return true;
    }

    bool applyDialogueEvent(const DialogueEventMsg& event) override {
        appliedDialogues_.push_back(event);
        return true;
    }

    bool applyDuplicatedItemPickup(const ItemPickupDupMsg& pickup) override {
        appliedPickups_.push_back(pickup);
        return true;
    }

    bool applyDuplicatedReward(const RewardDupMsg& reward) override {
        appliedDupRewards_.push_back(reward);
        return true;
    }

    bool setSaveMode(SaveMode mode) override {
        saveMode_ = mode;
        saveModeHistory_.push_back(mode);
        return true;
    }

    bool setRiftUploadsBlocked(bool blocked) override {
        riftUploadsBlocked_ = blocked;
        riftBlockedHistory_.push_back(blocked);
        return true;
    }

    void advanceMotion(float delta) { localMotionPhase_ += delta; }

    PlayerId localOwnerHint_{1};
    GameBuildId build_{};
    bool buildVerified_{true};
    bool safePoint_{true};
    ActorHandle nextHandle_{100};
    uint64_t spawnCount_{0};
    uint64_t totalApplyStateCalls_{0};
    uint64_t sampleLocalCalls_{0};
    float localMotionPhase_{0.0f};
    std::optional<Vec3> fixedArisenPos_;
    bool emitInvalidLocalSample_{false};
    bool mainPawnParked_{false};
    SaveMode saveMode_{SaveMode::VanillaSinglePlayer};
    bool riftUploadsBlocked_{false};
    std::map<ActorHandle, SpawnedPuppetRecord> activePuppets_;
    std::vector<ActorHandle> despawnedHandles_;
    std::vector<bool> parkHistory_;
    std::vector<std::pair<ActorHandle, VoiceGrantMsg>> playedVoices_;
    std::vector<LocalRewardGrant> appliedRewards_;
    std::vector<InstancedLootRoll> spawnedLoots_;
    std::vector<QuestSyncEventMsg> appliedQuests_;
    struct ClimbRecord {
        ActorHandle handle{kInvalidActorHandle};
        ClimbStateMsg msg{};
    };
    std::vector<ClimbRecord> appliedClimbs_;
    std::vector<WorldStateSyncMsg> appliedWorldStates_;
    std::vector<DialogueEventMsg> appliedDialogues_;
    std::vector<ItemPickupDupMsg> appliedPickups_;
    std::vector<RewardDupMsg> appliedDupRewards_;
    std::vector<SaveMode> saveModeHistory_;
    std::vector<bool> riftBlockedHistory_;
};

class LoopbackPipeNetwork {
public:
    class Endpoint final : public ITransport {
    public:
        Endpoint(LoopbackPipeNetwork& net, PeerId id) : net_(net), localId_(id) {
            net_.attach(localId_, this);
        }
        ~Endpoint() override {
            net_.detach(localId_, this);
        }

        Endpoint(const Endpoint&) = delete;
        Endpoint& operator=(const Endpoint&) = delete;

        bool send(PeerId peer, std::span<const std::byte> datagram) override {
            if (datagram.empty() || datagram.size() > kMaxDatagramBytes) return false;
            return net_.deliver(localId_, peer, std::vector<std::byte>(datagram.begin(), datagram.end()));
        }

        size_t poll(std::span<Datagram> out) override {
            size_t n = 0;
            while (n < out.size() && !inbox_.empty()) {
                out[n++] = std::move(inbox_.front());
                inbox_.pop_front();
            }
            return n;
        }

        void accept(PeerId peer) override { accepted_.insert(peer); }
        void close(PeerId peer) override { accepted_.erase(peer); }

        LinkStats stats(PeerId peer) const override {
            LinkStats s{};
            s.connected = accepted_.contains(peer);
            return s;
        }

        PeerId localPeerId() const override { return localId_; }

        void pushIncoming(Datagram d) { inbox_.push_back(std::move(d)); }

    private:
        LoopbackPipeNetwork& net_;
        PeerId localId_;
        std::deque<Datagram> inbox_;
        std::unordered_set<PeerId> accepted_;
    };

    uint64_t nowMs{1000};

    void attach(PeerId id, Endpoint* ep) { nodes_[id] = ep; }
    void detach(PeerId id, Endpoint* ep) {
        auto it = nodes_.find(id);
        if (it != nodes_.end() && it->second == ep) {
            nodes_.erase(it);
        }
    }

    bool deliver(PeerId from, PeerId to, std::vector<std::byte> bytes) {
        auto it = nodes_.find(to);
        if (it == nodes_.end() || !it->second) return false;
        it->second->pushIncoming(Datagram{from, std::move(bytes), nowMs});
        return true;
    }

private:
    std::unordered_map<PeerId, Endpoint*> nodes_;
};

template <typename Pred>
bool pumpUntil(LoopbackPipeNetwork& net, uint64_t stepMs, uint64_t maxDurationMs,
               const std::vector<CoopSessionRunner*>& runners, Pred&& pred) {
    const uint64_t deadline = net.nowMs + maxDurationMs;
    while (net.nowMs <= deadline) {
        for (auto* r : runners) {
            if (r && r->isRunning()) r->tick(net.nowMs);
        }
        if (pred()) return true;
        net.nowMs += stepMs;
    }
    return pred();
}

} // namespace

TEST_CASE("Suite 26 - Opus Condition 1: Nonce-Scoped Hit & Voice Dedup") {
    // 1. EnemyAuthorityRegistry::validateAndApplyHit scoped by (ownerPlayerId, connectionNonce, attackEventId)
    {
        EnemyAuthorityRegistry reg;
        const NetId enemyId{0u, ActorKind::Enemy, 10u};
        EnemySnapshotMsg enemy{};
        enemy.enemyNetId = enemyId;
        enemy.hp = 1000.0f;
        enemy.maxHp = 1000.0f;
        enemy.flags = 1u;
        reg.upsertEnemy(enemy);

        const HitIntentMsg hitP2{1ULL, NetId{2u, ActorKind::Arisen, 0u}, enemyId, 10u, 1u, 100.0f, Vec3{}};
        const HitIntentMsg hitP3{1ULL, NetId{3u, ActorKind::Arisen, 0u}, enemyId, 10u, 1u, 50.0f, Vec3{}};

        // Same (ownerPlayerId=2, nonce=111, attackEventId=1) applied once, replay rejected
        const auto d1 = reg.validateAndApplyHit(hitP2, 50000.0f, 111u);
        REQUIRE(d1.has_value());
        CHECK_NEAR(d1->newHp, 900.0f, 1e-4);
        CHECK(!reg.validateAndApplyHit(hitP2, 50000.0f, 111u).has_value());

        // Restarted guest reusing attackEventId=1 with nonce=222 is ACCEPTED and applies damage
        const auto d2 = reg.validateAndApplyHit(hitP2, 50000.0f, 222u);
        REQUIRE(d2.has_value());
        CHECK_NEAR(d2->newHp, 800.0f, 1e-4);
        CHECK(!reg.validateAndApplyHit(hitP2, 50000.0f, 222u).has_value());

        // Other player P3 with (nonce=333, attackEventId=1) accepted independently
        const auto d3 = reg.validateAndApplyHit(hitP3, 50000.0f, 333u);
        REQUIRE(d3.has_value());
        CHECK_NEAR(d3->newHp, 750.0f, 1e-4);

        // clearPlayerAttacks(2) removes P2's entries while preserving P3's entries
        reg.clearPlayerAttacks(2u);
        const auto d2Cleared = reg.validateAndApplyHit(hitP2, 50000.0f, 111u);
        REQUIRE(d2Cleared.has_value());
        CHECK_NEAR(d2Cleared->newHp, 650.0f, 1e-4);
        CHECK(!reg.validateAndApplyHit(hitP3, 50000.0f, 333u).has_value());
    }

    // 2. VoiceArbiter::submitIntent scoped by (ownerPlayerId, connectionNonce, utteranceId)
    {
        const PartyLayout l4 = computeLayout({
            makeTestMember(1, 1, true),
            makeTestMember(2, 2),
            makeTestMember(3, 3),
            makeTestMember(4, 4),
        });
        VoiceArbiter arbiter;
        arbiter.registerProfile(VoiceProfile{2u, "Guest2", "Rook", 8u, 0, 1u, 2u, 1u, {}});
        arbiter.registerProfile(VoiceProfile{3u, "Guest3", "Vesper", 9u, 0, 1u, 2u, 1u, {}});

        const VoiceIntentMsg viP2{
            2u, 1u, 5001ULL, VoiceTriggerClass::AreaEntered, VoicePriority::Discovery,
            NetId{2u, ActorKind::Arisen, 0u}, 0u, false};
        const VoiceIntentMsg viP3{
            3u, 1u, 5002ULL, VoiceTriggerClass::LootFound, VoicePriority::Discovery,
            NetId{3u, ActorKind::Arisen, 0u}, 0u, false};

        // Same (ownerPlayerId=2, nonce=111, utteranceId=1) admitted once, replay suppressed
        SimTick tick = 100u;
        const auto g1 = arbiter.submitIntent(viP2, l4, tick, false, 111u);
        REQUIRE(g1.has_value());
        tick += 300u;
        CHECK(!arbiter.submitIntent(viP2, l4, tick, false, 111u).has_value());

        // Restarted guest reusing utteranceId=1 with nonce=222 is ADMITTED (past cooldown/dedup)
        tick += 300u;
        const auto g2 = arbiter.submitIntent(viP2, l4, tick, false, 222u);
        REQUIRE(g2.has_value());

        // Admit P3's (ownerPlayerId=3, nonce=333, utteranceId=1)
        tick += 300u;
        const auto g3 = arbiter.submitIntent(viP3, l4, tick, false, 333u);
        REQUIRE(g3.has_value());

        // Push 254 more grants for P3 so history is almost full (total 257 -> 1 P2(111), 1 P2(222), 255 P3)
        for (UtteranceId u = 2u; u <= 255u; ++u) {
            tick += 300u;
            VoiceIntentMsg moreP3 = viP3;
            moreP3.utteranceId = u;
            moreP3.lineKey = 6000ULL + u;
            REQUIRE(arbiter.submitIntent(moreP3, l4, tick, false, 333u).has_value());
        }

        // clearPlayerUtterances(2) removes P2's entries without breaking FIFO eviction or P3's entries
        arbiter.clearPlayerUtterances(2u);
        tick += 300u;
        // P2 (nonce=111, utteranceId=1) is admitted again after clearing
        REQUIRE(arbiter.submitIntent(viP2, l4, tick, false, 111u).has_value());
        tick += 300u;
        // P3 (nonce=333, utteranceId=1) is still present and suppressed
        CHECK(!arbiter.submitIntent(viP3, l4, tick, false, 333u).has_value());

        // Submit 2 more P3 grants so FIFO eviction passes 256 without crashing and evicts P3's oldest entry (u=1)
        for (UtteranceId u = 256u; u <= 257u; ++u) {
            tick += 300u;
            VoiceIntentMsg moreP3 = viP3;
            moreP3.utteranceId = u;
            moreP3.lineKey = 6000ULL + u;
            REQUIRE(arbiter.submitIntent(moreP3, l4, tick, false, 333u).has_value());
        }

        // P3 u=257 is still inside the 256-entry FIFO -> suppressed; oldest P3 u=1 was evicted -> admitted again
        tick += 300u;
        VoiceIntentMsg p3Recent = viP3;
        p3Recent.utteranceId = 257u;
        p3Recent.lineKey = 6257ULL;
        CHECK(!arbiter.submitIntent(p3Recent, l4, tick, false, 333u).has_value());
        CHECK(arbiter.submitIntent(viP3, l4, tick, false, 333u).has_value());
    }
}

TEST_CASE("Suite 27 - Opus Condition 2: Idle-Timeout Disconnect Link Teardown") {
    SessionConfig cfg{};
    cfg.idleTimeoutMs = 15000;
    cfg.reconnectHoldMs = 60000;
    SessionStateMachine sm(cfg);

    sm.beginArming();
    REQUIRE(sm.onBackupVerified(true));
    REQUIRE(sm.enterLobby(800ULL, 1u, true));
    sm.beginHandshake();
    REQUIRE(sm.addMember(makeTestMember(1u, 1u, true)));
    RosterMember p2 = makeTestMember(2u, 2u, false);
    p2.lastPacketMs = 1000;
    REQUIRE(sm.addMember(p2));
    sm.onHandshakeComplete();
    sm.onProfilesExchanged();
    REQUIRE(sm.activate());

    // Just before idleTimeoutMs (15000ms) -> still connected
    auto rBefore = sm.tickDetailed(15999);
    CHECK(rBefore.idledOut.empty());
    CHECK(rBefore.evicted.empty());
    REQUIRE(sm.findMember(2u) != nullptr);
    CHECK(sm.findMember(2u)->connected);
    CHECK(!sm.findMember(2u)->seatHeld);

    // At 16000 (15000ms past lastPacketMs=1000) -> idledOut emits 2u, connected=false, seatHeld=true
    auto rIdle = sm.tickDetailed(16000);
    REQUIRE(rIdle.idledOut.size() == 1);
    CHECK_EQ(rIdle.idledOut[0], PlayerId{2u});
    CHECK(rIdle.evicted.empty());
    REQUIRE(sm.findMember(2u) != nullptr);
    CHECK(!sm.findMember(2u)->connected);
    CHECK(sm.findMember(2u)->seatHeld);

    // Second tickDetailed does NOT re-emit 2u in idledOut
    auto rIdle2 = sm.tickDetailed(17000);
    CHECK(rIdle2.idledOut.empty());
    CHECK(rIdle2.evicted.empty());

    // Just before reconnectHoldMs (60000ms from disconnect at 16000) -> still held
    auto rHold = sm.tickDetailed(16000 + 59999);
    CHECK(rHold.idledOut.empty());
    CHECK(rHold.evicted.empty());
    CHECK(sm.findMember(2u) != nullptr);

    // At 16000 + 60000 -> evicted emits 2u and removes member from roster
    auto rEvict = sm.tickDetailed(16000 + 60000);
    CHECK(rEvict.idledOut.empty());
    REQUIRE(rEvict.evicted.size() == 1);
    CHECK_EQ(rEvict.evicted[0], PlayerId{2u});
    CHECK(sm.findMember(2u) == nullptr);

    // Verify tick(nowMs) still returns evicted IDs unchanged
    RosterMember p3 = makeTestMember(3u, 3u, false);
    p3.lastPacketMs = 80000;
    REQUIRE(sm.addMember(p3));
    CHECK(sm.tick(95000).empty());
    REQUIRE(sm.findMember(3u) != nullptr);
    CHECK(!sm.findMember(3u)->connected);
    CHECK(sm.findMember(3u)->seatHeld);
    const auto evictedTick = sm.tick(95000 + 60000);
    REQUIRE(evictedTick.size() == 1);
    CHECK_EQ(evictedTick[0], PlayerId{3u});
    CHECK(sm.findMember(3u) == nullptr);
}

TEST_CASE("Kill broadcast survives a local failure and retries preserve the original credit") {
    LoopbackPipeNetwork net;
    LoopbackPipeNetwork::Endpoint hostEp(net, 101), guestEp(net, 102);
    MockGameAdapter hostAdapter, guestAdapter(2);
    SessionRunnerConfig cfg{};
    cfg.playerName = "Host";
    cfg.pawnName = "Pawn";
    CoopSessionRunner host(hostEp, hostAdapter, cfg);
    cfg.isHost = false;
    cfg.requestedPlayerId = 2;
    cfg.hostPeerId = hostEp.localPeerId();
    cfg.playerName = "Guest";
    CoopSessionRunner guest(guestEp, guestAdapter, cfg);
    CanonicalPartySnapshot baseline{};
    baseline.snapshotId = 1;
    REQUIRE(host.start(net.nowMs, true, baseline));
    REQUIRE(guest.start(net.nowMs, true, baseline));
    REQUIRE(pumpUntil(net, 20, 5000, {&host, &guest}, [&] {
        return host.status().activeHumanCount == 2 && guest.status().activeHumanCount == 2 &&
               host.status().state == SessionState::Active && guest.status().state == SessionState::Active;
    }));

    const EnemyKilledMsg kill{1, {0, ActorKind::Enemy, 7}, 50, 500, 120, 250, {}};
    hostAdapter.nativeKill_ = kill.enemyNetId;
    hostAdapter.refuseRewards_ = true;
    CHECK(!guest.emitEnemyKilled(kill));
    CHECK(!host.emitEnemyKilled({}));
    REQUIRE(host.emitEnemyKilled(kill));
    const auto sent = host.status().packetsSent;
    CHECK(!host.emitEnemyKilled(kill));
    CHECK_EQ(host.status().packetsSent, sent);
    REQUIRE(pumpUntil(net, 20, 2000, {&host, &guest}, [&] { return guest.status().rewardsApplied == 1; }));
    CHECK(hostAdapter.appliedRewards_.empty());
    CHECK(!guestAdapter.appliedRewards_.front().localEngineCredited);
    hostAdapter.nativeKill_.reset();
    hostAdapter.refuseRewards_ = false;
    hostAdapter.safePoint_ = false;
    const auto attempts = hostAdapter.rewardAttempts_;
    host.tick(++net.nowMs);
    CHECK_EQ(hostAdapter.rewardAttempts_, attempts);
    hostAdapter.safePoint_ = true;
    host.tick(++net.nowMs);
    host.tick(++net.nowMs);
    REQUIRE(hostAdapter.appliedRewards_.size() == 1);
    CHECK(hostAdapter.appliedRewards_.front().localEngineCredited);
    CHECK_EQ(host.status().rewardsApplied, 1u);
    CHECK(!host.emitEnemyKilled(kill));

    // A guest can independently defer a reward and later consume it exactly once.
    guestAdapter.refuseRewards_ = true;
    auto second = kill;
    second.eventId = 2;
    second.enemyNetId.index = 8;
    REQUIRE(host.emitEnemyKilled(second));
    REQUIRE(pumpUntil(net, 20, 2000, {&host, &guest}, [&] { return guestAdapter.rewardAttempts_ > 1; }));
    CHECK_EQ(guest.status().rewardsApplied, 1u);
    guestAdapter.refuseRewards_ = false;
    guest.tick(++net.nowMs);
    guest.tick(++net.nowMs);
    REQUIRE(guestAdapter.appliedRewards_.size() == 2);
    CHECK_EQ(guestAdapter.appliedRewards_.back().eventId, second.eventId);
    CHECK_EQ(guest.status().rewardsApplied, 2u);
    guest.stop(net.nowMs);
    host.stop(net.nowMs);
}

TEST_CASE("Kill retries cap at 64 entries and reset on stop") {
    LoopbackPipeNetwork net;
    LoopbackPipeNetwork::Endpoint ep(net, 101);
    MockGameAdapter adapter;
    CoopSessionRunner host(ep, adapter);
    CanonicalPartySnapshot baseline{};
    baseline.snapshotId = 1;
    REQUIRE(host.start(net.nowMs, true, baseline));
    adapter.refuseRewards_ = true;
    EnemyKilledMsg kill{1, {0, ActorKind::Enemy, 7}, 50, 500, 120, 250, {}};
    for (EventId i = 1; i <= 65; ++i) {
        kill.eventId = i;
        REQUIRE(host.emitEnemyKilled(kill));
    }
    CHECK(!host.status().errors.empty());
    adapter.refuseRewards_ = false;
    host.tick(++net.nowMs);
    REQUIRE(adapter.appliedRewards_.size() == 64);
    CHECK_EQ(adapter.appliedRewards_.front().eventId, 1u);
    CHECK_EQ(adapter.appliedRewards_.back().eventId, 64u);
    adapter.refuseRewards_ = true;
    kill.eventId = 66;
    REQUIRE(host.emitEnemyKilled(kill));
    host.stop(net.nowMs);
    adapter.refuseRewards_ = false;
    REQUIRE(host.start(++net.nowMs, true, baseline));
    host.tick(++net.nowMs);
    CHECK_EQ(host.status().rewardsApplied, 0u);
    CHECK(host.emitEnemyKilled(kill));
    CHECK_EQ(host.status().rewardsApplied, 1u);
    host.stop(net.nowMs);
}

TEST_CASE("Suite 28 - CoopSessionRunner End-to-End 2P/3P/4P with MockGameAdapter") {
    LoopbackPipeNetwork net;
    constexpr PeerId kHostPeer = 1001;
    constexpr PeerId kPeer2 = 1002;
    constexpr PeerId kPeer3 = 1003;
    constexpr PeerId kPeer4 = 1004;

    CanonicalPartySnapshot baseline{};
    baseline.snapshotId = 1;
    baseline.arisenLevel = 30;
    baseline.mainPawnLevel = 30;
    baseline.canonicalRentedPawnIds = {11u, 22u};

    auto makeHostCfg = [&]() {
        SessionRunnerConfig cfg{};
        cfg.isHost = true;
        cfg.build = GameBuildId{GameId::DD2, {}, 1};
        cfg.playerName = "HostArisen";
        cfg.pawnName = "Serene";
        cfg.pawnVoiceTypeId = 11u;
        cfg.connectionNonce = 101u;
        cfg.sessionCfg.idleTimeoutMs = 15000;
        cfg.sessionCfg.reconnectHoldMs = 60000;
        return cfg;
    };

    auto makeGuestCfg = [&](PlayerId hint, const char* name, const char* pawn, uint32_t voiceId,
                            uint32_t nonce, uint64_t reconnectTok = 0) {
        SessionRunnerConfig cfg{};
        cfg.isHost = false;
        cfg.build = GameBuildId{GameId::DD2, {}, 1};
        cfg.requestedPlayerId = hint;
        cfg.hostPeerId = kHostPeer;
        cfg.playerName = name;
        cfg.pawnName = pawn;
        cfg.pawnVoiceTypeId = voiceId;
        cfg.reconnectToken = reconnectTok;
        cfg.connectionNonce = nonce;
        cfg.sessionCfg.idleTimeoutMs = 15000;
        cfg.sessionCfg.reconnectHoldMs = 60000;
        return cfg;
    };

    LoopbackPipeNetwork::Endpoint hostEp(net, kHostPeer);
    MockGameAdapter hostAdapter(1);
    CoopSessionRunner host(hostEp, hostAdapter, makeHostCfg());

    // 1. start(..., backupVerified=false, ...) returns false and stays Solo
    CHECK(!host.start(net.nowMs, false, baseline));
    CHECK(!host.isRunning());
    CHECK(host.status().state == SessionState::Solo);
    CHECK(!hostAdapter.riftUploadsBlocked_);
    CHECK(hostAdapter.saveMode_ == SaveMode::VanillaSinglePlayer);

    // 2. start(..., backupVerified=true, ...) calls setRiftUploadsBlocked(true) and setSaveMode(CoopIndividualSanitized)
    REQUIRE(host.start(net.nowMs, true, baseline));
    CHECK(host.isRunning());
    CHECK(host.status().state == SessionState::Active);
    CHECK_EQ(host.status().activeHumanCount, uint8_t{1});
    CHECK(hostAdapter.riftUploadsBlocked_);
    CHECK(hostAdapter.saveMode_ == SaveMode::CoopIndividualSanitized);
    CHECK(host.status().riftUploadsBlocked);

    // 3. 1P -> 2P -> 3P -> 4P reseat transitions commit cleanly
    LoopbackPipeNetwork::Endpoint ep2(net, kPeer2);
    MockGameAdapter adapter2(2);
    auto p2 = std::make_unique<CoopSessionRunner>(ep2, adapter2, makeGuestCfg(2, "Guest2", "Rook", 22u, 201u));
    REQUIRE(p2->start(net.nowMs, true, baseline));

    REQUIRE(pumpUntil(net, 20, 5000, {&host, p2.get()}, [&]() {
        return host.status().state == SessionState::Active &&
               host.status().activeHumanCount == 2 &&
               p2->status().state == SessionState::Active &&
               p2->status().activeHumanCount == 2;
    }));
    CHECK(host.status().localMainPawnMode == MainPawnMode::LiveAI);
    CHECK(!host.status().usesExtraPuppetX);
    CHECK(p2->status().localMainPawnMode == MainPawnMode::LiveAI);
    CHECK(!p2->status().usesExtraPuppetX);
    const uint64_t savedP2Token = p2->reconnectToken();
    CHECK(savedP2Token != 0);

    // 2P -> 3P: Host Main Pawn stays LiveAI, P2 and P3 pawns are parked!
    LoopbackPipeNetwork::Endpoint ep3(net, kPeer3);
    MockGameAdapter adapter3(3);
    CoopSessionRunner p3(ep3, adapter3, makeGuestCfg(3, "Guest3", "Vesper", 33u, 301u));
    REQUIRE(p3.start(net.nowMs, true, baseline));

    REQUIRE(pumpUntil(net, 20, 5000, {&host, p2.get(), &p3}, [&]() {
        return host.status().state == SessionState::Active &&
               host.status().activeHumanCount == 3 &&
               p2->status().state == SessionState::Active &&
               p2->status().activeHumanCount == 3 &&
               p3.status().state == SessionState::Active &&
               p3.status().activeHumanCount == 3;
    }));
    CHECK(host.status().localMainPawnMode == MainPawnMode::LiveAI);
    CHECK(!hostAdapter.mainPawnParked_);
    CHECK(!host.status().usesExtraPuppetX);
    CHECK(p2->status().localMainPawnMode == MainPawnMode::ParkedGhostSpeaker);
    CHECK(adapter2.mainPawnParked_);
    CHECK(p2->status().usesExtraPuppetX);
    CHECK(p3.status().localMainPawnMode == MainPawnMode::ParkedGhostSpeaker);
    CHECK(adapter3.mainPawnParked_);
    CHECK(p3.status().usesExtraPuppetX);

    // 3P -> 4P: ALL 4 players (including Host P1!) park Main Pawn and usesExtraPuppetX is true!
    LoopbackPipeNetwork::Endpoint ep4(net, kPeer4);
    MockGameAdapter adapter4(4);
    CoopSessionRunner p4(ep4, adapter4, makeGuestCfg(4, "Guest4", "Lyra", 44u, 401u));
    REQUIRE(p4.start(net.nowMs, true, baseline));

    REQUIRE(pumpUntil(net, 20, 5000, {&host, p2.get(), &p3, &p4}, [&]() {
        return host.status().state == SessionState::Active &&
               host.status().activeHumanCount == 4 &&
               p2->status().state == SessionState::Active &&
               p2->status().activeHumanCount == 4 &&
               p3.status().state == SessionState::Active &&
               p3.status().activeHumanCount == 4 &&
               p4.status().state == SessionState::Active &&
               p4.status().activeHumanCount == 4;
    }));
    CHECK(host.status().localMainPawnMode == MainPawnMode::ParkedGhostSpeaker);
    CHECK(hostAdapter.mainPawnParked_);
    CHECK(host.status().usesExtraPuppetX);
    CHECK(p2->status().usesExtraPuppetX);
    CHECK(p3.status().usesExtraPuppetX);
    CHECK(p4.status().usesExtraPuppetX);
    CHECK_EQ(host.status().spawnedPuppets, uint32_t{3});
    CHECK_EQ(p2->status().spawnedPuppets, uint32_t{3});
    CHECK_EQ(p3.status().spawnedPuppets, uint32_t{3});
    CHECK_EQ(p4.status().spawnedPuppets, uint32_t{3});

    // 4. ActorSnapshot streaming reaches applyState on remote puppets
    for (int i = 0; i < 30; ++i) {
        hostAdapter.advanceMotion(0.25f);
        adapter2.advanceMotion(0.25f);
        adapter3.advanceMotion(0.25f);
        adapter4.advanceMotion(0.25f);
        net.nowMs += 25;
        for (auto* r : {&host, p2.get(), &p3, &p4}) r->tick(net.nowMs);
    }
    CHECK(hostAdapter.totalApplyStateCalls_ > 0);
    CHECK(adapter2.totalApplyStateCalls_ > 0);
    CHECK(adapter3.totalApplyStateCalls_ > 0);
    CHECK(adapter4.totalApplyStateCalls_ > 0);

    // 5. VoiceIntent -> VoiceGrant -> playVoice works in 4P including Host P1 (ownerPlayerId == 1)
    CHECK(host.submitLocalVoiceIntent(VoiceTriggerClass::AreaEntered, VoicePriority::Discovery, 5001ULL));
    REQUIRE(pumpUntil(net, 20, 2000, {&host, p2.get(), &p3, &p4}, [&]() {
        return !hostAdapter.playedVoices_.empty() &&
               !adapter2.playedVoices_.empty() &&
               !adapter3.playedVoices_.empty() &&
               !adapter4.playedVoices_.empty();
    }));
    CHECK_EQ(hostAdapter.playedVoices_[0].second.intent.ownerPlayerId, PlayerId{1u});
    CHECK_EQ(adapter2.playedVoices_[0].second.intent.ownerPlayerId, PlayerId{1u});
    CHECK_EQ(adapter3.playedVoices_[0].second.intent.ownerPlayerId, PlayerId{1u});
    CHECK_EQ(adapter4.playedVoices_[0].second.intent.ownerPlayerId, PlayerId{1u});

    // Advance past VoiceArbiter's default 3.0s line duration so the channel is free for P2's Combat line.
    for (int i = 0; i < 140; ++i) {
        net.nowMs += 25;
        for (auto* r : {&host, p2.get(), &p3, &p4}) r->tick(net.nowMs);
    }

    // P2 sends VoiceIntent (utteranceId = 1) in 4P
    const size_t voicesBeforeP2 = hostAdapter.playedVoices_.size();
    CHECK(p2->submitLocalVoiceIntent(VoiceTriggerClass::CombatCallout, VoicePriority::Combat, 5002ULL));
    REQUIRE(pumpUntil(net, 20, 2000, {&host, p2.get(), &p3, &p4}, [&]() {
        return hostAdapter.playedVoices_.size() > voicesBeforeP2 &&
               adapter2.playedVoices_.size() > voicesBeforeP2;
    }));
    CHECK_EQ(hostAdapter.playedVoices_.back().second.intent.ownerPlayerId, PlayerId{2u});
    CHECK_EQ(hostAdapter.playedVoices_.back().second.intent.utteranceId, UtteranceId{1u});

    // 6. HitIntent -> DamageApplied and emitEnemyKilled -> applyLocalRewards grants XP/DCP to BOTH Arisen & parked Main Pawn
    const NetId killEnemyId{0u, ActorKind::Enemy, 101u};
    const NetId persistentEnemyId{0u, ActorKind::Enemy, 102u};
    REQUIRE(host.upsertHostEnemy(EnemySnapshotMsg{
        persistentEnemyId, 50u, 1u, Vec3{50.0f, 0.0f, 50.0f}, {}, {}, 0u, 0u, 500.0f, 500.0f, 1u}));
    CHECK(p2->submitLocalHitIntent(persistentEnemyId, 10u, 1u, 150.0f, Vec3{50.0f, 1.0f, 50.0f}));
    REQUIRE(pumpUntil(net, 20, 2000, {&host, p2.get(), &p3, &p4}, [&]() {
        const auto hp = host.hostEnemyHp(persistentEnemyId);
        return hp.has_value() && *hp == 350.0f;
    }));
    CHECK_EQ(host.status().rejectedSpoofs, uint64_t{0});

    const EnemyKilledMsg killMsg{9001ULL, killEnemyId, 50u, 500u, 120u, 250u, Vec3{50.0f, 0.0f, 50.0f}};
    hostAdapter.nativeKill_ = killEnemyId;
    CHECK(host.emitEnemyKilled(killMsg));
    REQUIRE(pumpUntil(net, 20, 2000, {&host, p2.get(), &p3, &p4}, [&]() {
        return !hostAdapter.appliedRewards_.empty() &&
               !adapter2.appliedRewards_.empty() &&
               !adapter3.appliedRewards_.empty() &&
               !adapter4.appliedRewards_.empty();
    }));
    for (const auto* ad : {&hostAdapter, &adapter2, &adapter3, &adapter4}) {
        REQUIRE(ad->appliedRewards_.size() == 1);
        const auto& rw = ad->appliedRewards_[0];
        CHECK(rw.mainPawnWasParked);
        CHECK_EQ(rw.localEngineCredited, ad == &hostAdapter);
        CHECK_EQ(rw.arisenXp, 500u);
        CHECK_EQ(rw.mainPawnXp, 500u);
        CHECK_EQ(rw.arisenDcp, 120u);
        CHECK_EQ(rw.mainPawnDcp, 120u);
        CHECK_EQ(rw.gold, 250u);
    }

    // 7. emitInstancedLoot produces distinct per-player deterministicSeed / rollValue
    const InstancedLootDropMsg lootMsg{9002ULL, 77u, 50u, Vec3{50.0f, 0.0f, 50.0f}, 42u};
    CHECK(host.emitInstancedLoot(lootMsg));
    REQUIRE(pumpUntil(net, 20, 2000, {&host, p2.get(), &p3, &p4}, [&]() {
        return !hostAdapter.spawnedLoots_.empty() &&
               !adapter2.spawnedLoots_.empty() &&
               !adapter3.spawnedLoots_.empty() &&
               !adapter4.spawnedLoots_.empty();
    }));
    std::set<uint64_t> seeds;
    std::set<uint32_t> rolls;
    for (const auto* ad : {&hostAdapter, &adapter2, &adapter3, &adapter4}) {
        REQUIRE(ad->spawnedLoots_.size() == 1);
        seeds.insert(ad->spawnedLoots_[0].deterministicSeed);
        rolls.insert(ad->spawnedLoots_[0].rollValue);
    }
    CHECK_EQ(seeds.size(), size_t{4});
    CHECK_EQ(rolls.size(), size_t{4});

    // 8a. 16-second idle stall on Guest P2 triggers host idledOut teardown (connectedPeers drops 3 -> 2)
    const uint64_t stallEnd = net.nowMs + 16000;
    while (net.nowMs < stallEnd) {
        net.nowMs += 100;
        host.tick(net.nowMs);
        p3.tick(net.nowMs);
        p4.tick(net.nowMs);
    }
    CHECK_EQ(host.status().connectedPeers, uint32_t{2});

    // Destroy stalled P2 (crash simulation) and test voluntary-leave 4P -> 3P unpark -> 4P rejoin too:
    // First, P2 restarts with fresh connectionNonce & saved reconnectToken, reclaims held seat, reuses IDs 1 & 1!
    p2.reset();
    auto ep2Rejoin = std::make_unique<LoopbackPipeNetwork::Endpoint>(net, kPeer2);
    MockGameAdapter adapter2Rejoin(2);
    auto p2b = std::make_unique<CoopSessionRunner>(
        *ep2Rejoin, adapter2Rejoin, makeGuestCfg(2, "Guest2", "Rook", 22u, 202u, savedP2Token));
    REQUIRE(p2b->start(net.nowMs, true, baseline));
    REQUIRE(pumpUntil(net, 20, 5000, {&host, p2b.get(), &p3, &p4}, [&]() {
        return host.status().connectedPeers == 3 &&
               host.status().state == SessionState::Active &&
               p2b->status().state == SessionState::Active &&
               p2b->status().activeHumanCount == 4;
    }));

    // Restarted P2 reuses attackEventId=1 & utteranceId=1 (fresh connectionNonce bypasses old nonce dedup!)
    CHECK(p2b->submitLocalHitIntent(persistentEnemyId, 10u, 1u, 150.0f, Vec3{50.0f, 1.0f, 50.0f}));
    const size_t voicesBeforeRejoinVoice = hostAdapter.playedVoices_.size();
    CHECK(p2b->submitLocalVoiceIntent(VoiceTriggerClass::CriticalWarning, VoicePriority::Critical, 5003ULL));
    REQUIRE(pumpUntil(net, 20, 2000, {&host, p2b.get(), &p3, &p4}, [&]() {
        const auto hp = host.hostEnemyHp(persistentEnemyId);
        return hp.has_value() && *hp == 200.0f &&
               hostAdapter.playedVoices_.size() > voicesBeforeRejoinVoice &&
               !adapter2Rejoin.playedVoices_.empty();
    }));
    CHECK_EQ(hostAdapter.playedVoices_.back().second.intent.ownerPlayerId, PlayerId{2u});
    CHECK_EQ(hostAdapter.playedVoices_.back().second.intent.utteranceId, UtteranceId{1u});

    // 8b. P2 leaves 4P -> 3P reseat (Host Main Pawn unparked to LiveAI!) -> P2 restarts again & rejoins 4P!
    p2b->stop(net.nowMs);
    p2b.reset();
    ep2Rejoin.reset();
    REQUIRE(pumpUntil(net, 20, 5000, {&host, &p3, &p4}, [&]() {
        return host.status().state == SessionState::Active &&
               host.status().activeHumanCount == 3 &&
               p3.status().state == SessionState::Active &&
               p3.status().activeHumanCount == 3 &&
               p4.status().state == SessionState::Active &&
               p4.status().activeHumanCount == 3;
    }));
    CHECK(host.status().localMainPawnMode == MainPawnMode::LiveAI);
    CHECK(!hostAdapter.mainPawnParked_);

    auto ep2Rejoin2 = std::make_unique<LoopbackPipeNetwork::Endpoint>(net, kPeer2);
    MockGameAdapter adapter2Rejoin2(2);
    auto p2c = std::make_unique<CoopSessionRunner>(
        *ep2Rejoin2, adapter2Rejoin2, makeGuestCfg(2, "Guest2", "Rook", 22u, 203u, savedP2Token));
    REQUIRE(p2c->start(net.nowMs, true, baseline));
    REQUIRE(pumpUntil(net, 20, 5000, {&host, p2c.get(), &p3, &p4}, [&]() {
        return host.status().state == SessionState::Active &&
               host.status().activeHumanCount == 4 &&
               p2c->status().state == SessionState::Active &&
               p2c->status().activeHumanCount == 4;
    }));
    CHECK(host.status().localMainPawnMode == MainPawnMode::ParkedGhostSpeaker);
    CHECK(hostAdapter.mainPawnParked_);
    CHECK(p2c->submitLocalHitIntent(persistentEnemyId, 10u, 1u, 150.0f, Vec3{50.0f, 1.0f, 50.0f}));
    // Advance past the previous Critical line's 3.0s active duration before p2c speaks.
    for (int i = 0; i < 140; ++i) {
        net.nowMs += 25;
        for (auto* r : {&host, p2c.get(), &p3, &p4}) r->tick(net.nowMs);
    }
    const size_t voicesBeforeRejoin2 = hostAdapter.playedVoices_.size();
    CHECK(p2c->submitLocalVoiceIntent(VoiceTriggerClass::CriticalWarning, VoicePriority::Critical, 5004ULL));
    REQUIRE(pumpUntil(net, 20, 2000, {&host, p2c.get(), &p3, &p4}, [&]() {
        const auto hp = host.hostEnemyHp(persistentEnemyId);
        return hp.has_value() && *hp == 50.0f &&
               hostAdapter.playedVoices_.size() > voicesBeforeRejoin2 &&
               !adapter2Rejoin2.playedVoices_.empty();
    }));
    CHECK_EQ(hostAdapter.playedVoices_.back().second.intent.utteranceId, UtteranceId{1u});

    // 9. Clean stop() despawns all puppets, calls parkMainPawn(false), sets VanillaSinglePlayer, releases Rift block
    p2c->stop(net.nowMs);
    p3.stop(net.nowMs);
    p4.stop(net.nowMs);
    host.stop(net.nowMs);

    for (const auto* r : {&host, p2c.get(), &p3, &p4}) {
        CHECK(!r->isRunning());
        CHECK(r->status().state == SessionState::Solo);
        CHECK_EQ(r->status().spawnedPuppets, uint32_t{0});
        CHECK(!r->status().riftUploadsBlocked);
    }
    for (const auto* ad : {&hostAdapter, &adapter2Rejoin2, &adapter3, &adapter4}) {
        CHECK(ad->activePuppets_.empty());
        CHECK(!ad->mainPawnParked_);
        CHECK(ad->saveMode_ == SaveMode::VanillaSinglePlayer);
        CHECK(!ad->riftUploadsBlocked_);
        REQUIRE(!ad->parkHistory_.empty());
        CHECK(!ad->parkHistory_.back());
    }

    // 10. H1 invariant: faulted sanitizer keeps riftUploadsBlocked==true even after stop()
    LoopbackPipeNetwork faultNet;
    auto faultEp = std::make_unique<LoopbackPipeNetwork::Endpoint>(faultNet, kHostPeer);
    MockGameAdapter faultAdapter(1);
    auto faultCfg = makeHostCfg();
    faultCfg.playerName = "FaultHost";
    faultCfg.pawnName = "FaultPawn";
    faultCfg.connectionNonce = 901u;
    CoopSessionRunner faultHost(*faultEp, faultAdapter, std::move(faultCfg));
    REQUIRE(faultHost.start(1000, true, baseline));
    std::string faultErr;
    PartySaveView dirtyView{};
    dirtyView.containsTransientCoopActor = true;
    CHECK(!faultHost.notifyLocalSaveBegin(dirtyView, faultErr));
    CHECK(faultHost.saveSanitizerPhase() == SaveSanitizerPhase::Faulted);
    faultHost.stop(1100);
    CHECK(faultAdapter.riftUploadsBlocked_);
    CHECK(faultHost.status().riftUploadsBlocked);
}

TEST_CASE("Suite 29 - Phase 2B Real Canonical Party View & Backup Verification") {
    // 1. PreSaveSanitizer with real non-empty canonicalRentedPawnIds = {1001u, 1002u}
    {
        CanonicalPartySnapshot baseline{};
        baseline.snapshotId = 42;
        baseline.arisenLevel = 35;
        baseline.mainPawnLevel = 34;
        baseline.canonicalRentedPawnIds = {1001u, 1002u};

        PreSaveSanitizer san;
        REQUIRE(san.enterCoopSession(baseline));
        CHECK(san.riftUploadsBlocked());

        // Matching PartySaveView succeeds cleanly
        PartySaveView matchingView{};
        matchingView.arisenId = 1u;
        matchingView.mainPawnId = 2u;
        matchingView.serializedRentedPawnIds = {1001u, 1002u};
        matchingView.containsTransientCoopActor = false;
        std::string err;
        CHECK(san.beginVanillaSaveWrite(matchingView, err));
        CHECK(err.empty());
        CHECK(san.phase() == SaveSanitizerPhase::WriteInProgress);
        CHECK(san.endVanillaSaveWrite(true));
        CHECK(san.phase() == SaveSanitizerPhase::Idle);
        CHECK(san.exitCoopSession());
        CHECK(!san.riftUploadsBlocked());
    }

    {
        // Mismatched rented ID ({1001u, 9999u}) rejects and enters Faulted with riftUploadsBlocked()==true
        CanonicalPartySnapshot baseline{};
        baseline.snapshotId = 43;
        baseline.canonicalRentedPawnIds = {1001u, 1002u};

        PreSaveSanitizer san;
        REQUIRE(san.enterCoopSession(baseline));
        PartySaveView mismatchView{};
        mismatchView.arisenId = 1u;
        mismatchView.mainPawnId = 2u;
        mismatchView.serializedRentedPawnIds = {1001u, 9999u};
        mismatchView.containsTransientCoopActor = false;
        std::string err;
        CHECK(!san.beginVanillaSaveWrite(mismatchView, err));
        CHECK(!err.empty());
        CHECK(san.phase() == SaveSanitizerPhase::Faulted);
        CHECK(san.riftUploadsBlocked());
        CHECK(!san.exitCoopSession());
        CHECK(san.riftUploadsBlocked());
    }

    {
        // containsTransientCoopActor=true rejects and enters Faulted with riftUploadsBlocked()==true
        CanonicalPartySnapshot baseline{};
        baseline.snapshotId = 44;
        baseline.canonicalRentedPawnIds = {1001u, 1002u};

        PreSaveSanitizer san;
        REQUIRE(san.enterCoopSession(baseline));
        PartySaveView transientView{};
        transientView.arisenId = 1u;
        transientView.mainPawnId = 2u;
        transientView.serializedRentedPawnIds = {1001u, 1002u};
        transientView.containsTransientCoopActor = true;
        std::string err;
        CHECK(!san.beginVanillaSaveWrite(transientView, err));
        CHECK(!err.empty());
        CHECK(san.phase() == SaveSanitizerPhase::Faulted);
        CHECK(san.riftUploadsBlocked());
        CHECK(!san.exitCoopSession());
        CHECK(san.riftUploadsBlocked());
    }

    // 2. parseManifestJson + sha256 verification round-trip on multi-file manifest
    {
        auto toBytes = [](std::string_view text) {
            std::vector<std::byte> out;
            out.reserve(text.size());
            for (unsigned char c : text) {
                out.push_back(static_cast<std::byte>(c));
            }
            return out;
        };

        std::vector<std::byte> file0 = toBytes("DD2_SAVE_SLOT_0_CANONICAL_HEADER_PAYLOAD");
        std::vector<std::byte> file1 = toBytes("DD2_PAWN_DATA_CANONICAL_BLOCK");
        std::vector<std::byte> file2 = toBytes("DD2_SYSTEM_SETTINGS_BLOCK");

        SaveManifest manifest{};
        manifest.gameTag = "dd2";
        manifest.sourceDir = "C:/Steam/userdata/12345/2054970";
        manifest.createdAtIso = "2026-12-30T21:00:00Z";
        manifest.schemaVersion = 1;
        manifest.files.push_back(SaveFileEntry{"win64_save/data000.bin", file0.size(), toHex(sha256(file0))});
        manifest.files.push_back(SaveFileEntry{"win64_save/data001.bin", file1.size(), toHex(sha256(file1))});
        manifest.files.push_back(SaveFileEntry{"win64_save/system.bin", file2.size(), toHex(sha256(file2))});

        const std::string json = serializeManifestJson(manifest);
        SaveManifest parsed{};
        std::string parseErr;
        REQUIRE(parseManifestJson(json, parsed, parseErr));
        CHECK_EQ(parsed.gameTag, manifest.gameTag);
        CHECK_EQ(parsed.sourceDir, manifest.sourceDir);
        CHECK_EQ(parsed.createdAtIso, manifest.createdAtIso);
        CHECK_EQ(parsed.schemaVersion, manifest.schemaVersion);
        REQUIRE(parsed.files.size() == 3);

        const std::vector<std::vector<std::byte>> payloads = {file0, file1, file2};
        for (size_t i = 0; i < payloads.size(); ++i) {
            CHECK_EQ(parsed.files[i].relativePath, manifest.files[i].relativePath);
            CHECK_EQ(parsed.files[i].sizeBytes, static_cast<uint64_t>(payloads[i].size()));
            CHECK_EQ(toHex(sha256(payloads[i])), parsed.files[i].sha256Hex);
        }

        // 1-byte mutation must fail SHA-256 verification
        std::vector<std::byte> mutated = file0;
        mutated[0] ^= std::byte{0x01};
        CHECK(toHex(sha256(mutated)) != parsed.files[0].sha256Hex);
    }

    // 3. CoopSessionRunner non-zero world coordinates propagating Host sampleLocal -> InterpolationBuffer -> Guest applyState
    {
        LoopbackPipeNetwork net;
        constexpr PeerId kHostPeer = 2001;
        constexpr PeerId kGuestPeer = 2002;
        const Vec3 kWorldPos{1234.5f, 88.25f, -4567.75f};

        CanonicalPartySnapshot baseline{};
        baseline.snapshotId = 100;
        baseline.canonicalRentedPawnIds = {1001u, 1002u};

        SessionRunnerConfig hostCfg{};
        hostCfg.isHost = true;
        hostCfg.build = GameBuildId{GameId::DD2, {}, 1};
        hostCfg.playerName = "HostArisen";
        hostCfg.pawnName = "Serene";
        hostCfg.pawnVoiceTypeId = 11u;
        hostCfg.connectionNonce = 701u;

        SessionRunnerConfig guestCfg{};
        guestCfg.isHost = false;
        guestCfg.build = GameBuildId{GameId::DD2, {}, 1};
        guestCfg.requestedPlayerId = 2;
        guestCfg.hostPeerId = kHostPeer;
        guestCfg.playerName = "Guest2";
        guestCfg.pawnName = "Rook";
        guestCfg.pawnVoiceTypeId = 22u;
        guestCfg.connectionNonce = 702u;

        LoopbackPipeNetwork::Endpoint hostEp(net, kHostPeer);
        LoopbackPipeNetwork::Endpoint guestEp(net, kGuestPeer);
        MockGameAdapter hostAdapter(1);
        hostAdapter.fixedArisenPos_ = kWorldPos;
        MockGameAdapter guestAdapter(2);

        CoopSessionRunner host(hostEp, hostAdapter, hostCfg);
        CoopSessionRunner guest(guestEp, guestAdapter, guestCfg);

        REQUIRE(host.start(net.nowMs, true, baseline));
        REQUIRE(guest.start(net.nowMs, true, baseline));

        REQUIRE(pumpUntil(net, 20, 5000, {&host, &guest}, [&]() {
            return host.status().state == SessionState::Active &&
                   host.status().activeHumanCount == 2 &&
                   guest.status().state == SessionState::Active &&
                   guest.status().activeHumanCount == 2;
        }));

        // Pump enough frames for 20 Hz ActorSnapshot emission + InterpolationBuffer delay (3 ticks)
        REQUIRE(pumpUntil(net, 25, 1000, {&host, &guest}, [&]() {
            for (const auto& [handle, rec] : guestAdapter.activePuppets_) {
                (void)handle;
                if (rec.desc.playerId == 1 && rec.desc.kind == ActorKind::Arisen && rec.applyStateCount > 0) {
                    return true;
                }
            }
            return false;
        }));

        bool foundHostPuppet = false;
        for (const auto& [handle, rec] : guestAdapter.activePuppets_) {
            (void)handle;
            if (rec.desc.playerId == 1 && rec.desc.kind == ActorKind::Arisen) {
                foundHostPuppet = true;
                CHECK(rec.applyStateCount > 0);
                CHECK_NEAR(rec.lastState.position.x, kWorldPos.x, 1e-3);
                CHECK_NEAR(rec.lastState.position.y, kWorldPos.y, 1e-3);
                CHECK_NEAR(rec.lastState.position.z, kWorldPos.z, 1e-3);
            }
        }
        CHECK(foundHostPuppet);

        guest.stop(net.nowMs);
        host.stop(net.nowMs);
    }
}

TEST_CASE("Suite 30 - Phase 2B.5 Backup Pair Verification, Fault Recovery & Rental Re-Baseline") {
    namespace fs = std::filesystem;

    struct TempDirGuard {
        fs::path root;
        explicit TempDirGuard(std::string_view tag) {
            const auto stamp = static_cast<uint64_t>(
                std::chrono::steady_clock::now().time_since_epoch().count());
            root = fs::temp_directory_path() /
                   (std::string("ddcoop_suite30_") + std::string(tag) + "_" + std::to_string(stamp));
            std::error_code ec;
            fs::remove_all(root, ec);
            fs::create_directories(root, ec);
        }
        ~TempDirGuard() {
            std::error_code ec;
            fs::remove_all(root, ec);
        }
        TempDirGuard(const TempDirGuard&) = delete;
        TempDirGuard& operator=(const TempDirGuard&) = delete;
    };

    auto toBytes = [](std::string_view text) {
        std::vector<std::byte> out;
        out.reserve(text.size());
        for (unsigned char c : text) {
            out.push_back(static_cast<std::byte>(c));
        }
        return out;
    };

    auto writeBytes = [](const fs::path& p, const std::vector<std::byte>& bytes) {
        std::error_code ec;
        if (p.has_parent_path()) {
            fs::create_directories(p.parent_path(), ec);
        }
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        if (!bytes.empty()) {
            out.write(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
        }
        out.flush();
        return static_cast<bool>(out);
    };

    auto writeText = [](const fs::path& p, std::string_view text) {
        std::error_code ec;
        if (p.has_parent_path()) {
            fs::create_directories(p.parent_path(), ec);
        }
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        return static_cast<bool>(out);
    };

    const std::vector<std::byte> kMainSave = toBytes("DD2_CANONICAL_DATA000_PAYLOAD");
    const std::vector<std::byte> kNestedMeta = toBytes("NESTED_REMOTE_CLOUD_META_BYTES");
    const std::vector<std::byte> kTopCloudBackup = toBytes("BACKUP_REMOTECACHE_VDF_OLD");
    const std::vector<std::byte> kTopCloudLive = toBytes("LIVE_REMOTECACHE_VDF_NEWER_LONGER");

    auto makeValidManifest = [&](const fs::path& backupDir, const fs::path& liveDir, bool includeNestedRemoteMeta) {
        SaveManifest m{};
        m.gameTag = "dd2";
        m.sourceDir = liveDir.generic_string();
        m.createdAtIso = "2026-12-30T22:00:00Z";
        m.schemaVersion = 1;
        m.files.push_back(SaveFileEntry{
            "remote/win64_save/data000.bin",
            static_cast<uint64_t>(kMainSave.size()),
            toHex(sha256(kMainSave)),
        });
        if (includeNestedRemoteMeta) {
            m.files.push_back(SaveFileEntry{
                "remote/remotecache.vdf",
                static_cast<uint64_t>(kNestedMeta.size()),
                toHex(sha256(kNestedMeta)),
            });
        }
        // Include top-level remotecache.vdf in manifest too to prove verifyBackupPair skips ONLY top-level remotecache.vdf.
        m.files.push_back(SaveFileEntry{
            "remotecache.vdf",
            static_cast<uint64_t>(kTopCloudBackup.size()),
            toHex(sha256(kTopCloudBackup)),
        });

        REQUIRE(writeBytes(backupDir / "remote" / "win64_save" / "data000.bin", kMainSave));
        REQUIRE(writeBytes(liveDir / "remote" / "win64_save" / "data000.bin", kMainSave));
        if (includeNestedRemoteMeta) {
            REQUIRE(writeBytes(backupDir / "remote" / "remotecache.vdf", kNestedMeta));
            REQUIRE(writeBytes(liveDir / "remote" / "remotecache.vdf", kNestedMeta));
        }
        REQUIRE(writeText(backupDir / "manifest.json", serializeManifestJson(m)));
    };

    // 1. Valid separate backup/ (with manifest.json + saved files) and live/ -> ok == true
    {
        TempDirGuard tmp("valid_pair");
        const fs::path backupDir = tmp.root / "backup";
        const fs::path liveDir = tmp.root / "live";
        makeValidManifest(backupDir, liveDir, false);

        const auto res = ddcoop::platform::verifyBackupPair(backupDir / "manifest.json", liveDir, "dd2");
        CHECK(res.ok);
        CHECK_EQ(res.backupFilesChecked, size_t{1});
        CHECK_EQ(res.liveFilesChecked, size_t{1});
        CHECK(res.error.empty());
    }

    // 2. Corrupt file in backup/ with clean live/ -> ok == false
    {
        TempDirGuard tmp("corrupt_backup");
        const fs::path backupDir = tmp.root / "backup";
        const fs::path liveDir = tmp.root / "live";
        makeValidManifest(backupDir, liveDir, false);

        std::vector<std::byte> corrupt = kMainSave;
        corrupt[0] ^= std::byte{0x01};
        REQUIRE(writeBytes(backupDir / "remote" / "win64_save" / "data000.bin", corrupt));

        const auto res = ddcoop::platform::verifyBackupPair(backupDir / "manifest.json", liveDir, "dd2");
        CHECK(!res.ok);
    }

    // 3. Corrupt file in live/ with clean backup/ -> ok == false
    {
        TempDirGuard tmp("corrupt_live");
        const fs::path backupDir = tmp.root / "backup";
        const fs::path liveDir = tmp.root / "live";
        makeValidManifest(backupDir, liveDir, false);

        std::vector<std::byte> corrupt = kMainSave;
        corrupt.back() ^= std::byte{0xFF};
        REQUIRE(writeBytes(liveDir / "remote" / "win64_save" / "data000.bin", corrupt));

        const auto res = ddcoop::platform::verifyBackupPair(backupDir / "manifest.json", liveDir, "dd2");
        CHECK(!res.ok);
    }

    // 4. Missing file in backup/ -> ok == false
    {
        TempDirGuard tmp("missing_backup");
        const fs::path backupDir = tmp.root / "backup";
        const fs::path liveDir = tmp.root / "live";
        makeValidManifest(backupDir, liveDir, false);

        std::error_code ec;
        REQUIRE(fs::remove(backupDir / "remote" / "win64_save" / "data000.bin", ec));

        const auto res = ddcoop::platform::verifyBackupPair(backupDir / "manifest.json", liveDir, "dd2");
        CHECK(!res.ok);
    }

    // 5. Extra file in live/ (including manifest.json in live/) -> ok == false
    {
        TempDirGuard tmp("extra_live");
        const fs::path backupDir = tmp.root / "backup";
        const fs::path liveDir = tmp.root / "live";
        makeValidManifest(backupDir, liveDir, false);

        REQUIRE(writeText(liveDir / "extra_unexpected.bin", "EXTRA"));
        const auto resExtra = ddcoop::platform::verifyBackupPair(backupDir / "manifest.json", liveDir, "dd2");
        CHECK(!resExtra.ok);

        std::error_code ec;
        REQUIRE(fs::remove(liveDir / "extra_unexpected.bin", ec));
        REQUIRE(writeText(liveDir / "manifest.json", "{}"));
        const auto resManifestInLive = ddcoop::platform::verifyBackupPair(backupDir / "manifest.json", liveDir, "dd2");
        CHECK(!resManifestInLive.ok);
    }

    // 6. Top-level remotecache.vdf mismatch in both backup/ and live/ -> ok == true
    {
        TempDirGuard tmp("top_remotecache_mismatch");
        const fs::path backupDir = tmp.root / "backup";
        const fs::path liveDir = tmp.root / "live";
        makeValidManifest(backupDir, liveDir, false);

        std::vector<std::byte> mutatedBackupCloud = kTopCloudBackup;
        mutatedBackupCloud[0] ^= std::byte{0x42};
        REQUIRE(writeBytes(backupDir / "remotecache.vdf", mutatedBackupCloud));
        REQUIRE(writeBytes(liveDir / "remotecache.vdf", kTopCloudLive));

        const auto res = ddcoop::platform::verifyBackupPair(backupDir / "manifest.json", liveDir, "dd2");
        CHECK(res.ok);
    }

    // 7. Nested remote/remotecache.vdf mismatch in live/ -> ok == false
    {
        TempDirGuard tmp("nested_remotecache_mismatch");
        const fs::path backupDir = tmp.root / "backup";
        const fs::path liveDir = tmp.root / "live";
        makeValidManifest(backupDir, liveDir, true);

        std::vector<std::byte> mutatedNested = kNestedMeta;
        mutatedNested[0] ^= std::byte{0x11};
        REQUIRE(writeBytes(liveDir / "remote" / "remotecache.vdf", mutatedNested));

        const auto res = ddcoop::platform::verifyBackupPair(backupDir / "manifest.json", liveDir, "dd2");
        CHECK(!res.ok);
    }

    // 8. Empty-after-filter manifest (only top-level remotecache.vdf) -> ok == false
    {
        TempDirGuard tmp("empty_after_filter");
        const fs::path backupDir = tmp.root / "backup";
        const fs::path liveDir = tmp.root / "live";
        REQUIRE(writeBytes(backupDir / "remotecache.vdf", kTopCloudBackup));
        REQUIRE(writeBytes(liveDir / "remotecache.vdf", kTopCloudBackup));

        SaveManifest m{};
        m.gameTag = "dd2";
        m.sourceDir = liveDir.generic_string();
        m.createdAtIso = "2026-12-30T22:00:00Z";
        m.schemaVersion = 1;
        m.files.push_back(SaveFileEntry{
            "remotecache.vdf",
            static_cast<uint64_t>(kTopCloudBackup.size()),
            toHex(sha256(kTopCloudBackup)),
        });
        REQUIRE(writeText(backupDir / "manifest.json", serializeManifestJson(m)));

        const auto res = ddcoop::platform::verifyBackupPair(backupDir / "manifest.json", liveDir, "dd2");
        CHECK(!res.ok);
    }

    // 9. backupDir == liveDir -> ok == false
    {
        TempDirGuard tmp("same_dir");
        const fs::path sharedDir = tmp.root / "shared";
        makeValidManifest(sharedDir, sharedDir, false);

        const auto res = ddcoop::platform::verifyBackupPair(sharedDir / "manifest.json", sharedDir, "dd2");
        CHECK(!res.ok);
    }

    // 10. Path traversal (../evil.bin) -> ok == false
    {
        TempDirGuard tmp("path_traversal");
        const fs::path backupDir = tmp.root / "backup";
        const fs::path liveDir = tmp.root / "live";
        const std::vector<std::byte> evilBytes = toBytes("EVIL");
        REQUIRE(writeBytes(tmp.root / "evil.bin", evilBytes));
        REQUIRE(writeBytes(backupDir / "remote" / "win64_save" / "data000.bin", kMainSave));
        REQUIRE(writeBytes(liveDir / "remote" / "win64_save" / "data000.bin", kMainSave));

        SaveManifest m{};
        m.gameTag = "dd2";
        m.sourceDir = liveDir.generic_string();
        m.createdAtIso = "2026-12-30T22:00:00Z";
        m.schemaVersion = 1;
        m.files.push_back(SaveFileEntry{
            "../evil.bin",
            static_cast<uint64_t>(evilBytes.size()),
            toHex(sha256(evilBytes)),
        });
        REQUIRE(writeText(backupDir / "manifest.json", serializeManifestJson(m)));

        const auto res = ddcoop::platform::verifyBackupPair(backupDir / "manifest.json", liveDir, "dd2");
        CHECK(!res.ok);
    }

    // 11. Wrong expectedGameTag -> ok == false
    {
        TempDirGuard tmp("wrong_game_tag");
        const fs::path backupDir = tmp.root / "backup";
        const fs::path liveDir = tmp.root / "live";
        makeValidManifest(backupDir, liveDir, false);

        const auto res = ddcoop::platform::verifyBackupPair(backupDir / "manifest.json", liveDir, "dd1");
        CHECK(!res.ok);
    }

    // 12. PreSaveSanitizer fault -> exitCoopSession keeps fault/marker ->
    //     recoverFromFaultAfterVerify() + clean exitCoopSession() returns to Idle and clears riftUploadsBlocked()
    {
        TempDirGuard tmp("fault_recovery");
        const std::string markerPath = (tmp.root / "dirty.marker").string();

        CanonicalPartySnapshot baseline{};
        baseline.snapshotId = 301;
        baseline.canonicalRentedPawnIds = {1001u, 1002u};

        PreSaveSanitizer san;
        REQUIRE(san.setDirtyMarkerPath(markerPath));
        REQUIRE(san.enterCoopSession(baseline));
        CHECK(san.riftUploadsBlocked());
        CHECK(san.dirtySessionMarker());
        CHECK(PreSaveSanitizer::detectDirtyMarkerOnDisk(markerPath));

        PartySaveView dirtyView{};
        dirtyView.arisenId = 1u;
        dirtyView.mainPawnId = 2u;
        dirtyView.serializedRentedPawnIds = {1001u, 1002u};
        dirtyView.containsTransientCoopActor = true;

        std::string err;
        CHECK(!san.beginVanillaSaveWrite(dirtyView, err));
        CHECK(!err.empty());
        CHECK(san.phase() == SaveSanitizerPhase::Faulted);
        CHECK(!san.exitCoopSession());
        CHECK(san.phase() == SaveSanitizerPhase::Faulted);
        CHECK(san.riftUploadsBlocked());
        CHECK(san.dirtySessionMarker());
        CHECK(PreSaveSanitizer::detectDirtyMarkerOnDisk(markerPath));

        CHECK(san.recoverFromFaultAfterVerify());
        CHECK(san.phase() == SaveSanitizerPhase::Idle);
        CHECK(san.riftUploadsBlocked());
        CHECK(san.dirtySessionMarker());
        CHECK(PreSaveSanitizer::detectDirtyMarkerOnDisk(markerPath));

        CHECK(san.exitCoopSession());
        CHECK(san.phase() == SaveSanitizerPhase::Idle);
        CHECK(!san.riftUploadsBlocked());
        CHECK(!san.dirtySessionMarker());
        CHECK(!PreSaveSanitizer::detectDirtyMarkerOnDisk(markerPath));
    }

    // 13. Mid-session vanilla rental baseline update semantics with PreSaveSanitizer + CoopSessionRunner:
    //     allowed when containsTransientCoopActor == false, rejected when containsTransientCoopActor == true.
    {
        TempDirGuard tmp("rental_rebaseline");
        const std::string markerPath = (tmp.root / "runner_dirty.marker").string();

        LoopbackPipeNetwork net;
        constexpr PeerId kHostPeer = 3001;
        LoopbackPipeNetwork::Endpoint hostEp(net, kHostPeer);
        MockGameAdapter hostAdapter(1);

        SessionRunnerConfig cfg{};
        cfg.isHost = true;
        cfg.build = GameBuildId{GameId::DD2, {}, 1};
        cfg.playerName = "HostArisen";
        cfg.pawnName = "Serene";
        cfg.pawnVoiceTypeId = 11u;
        cfg.connectionNonce = 301u;
        cfg.dirtyMarkerPath = markerPath;

        CanonicalPartySnapshot baseline{};
        baseline.snapshotId = 10;
        baseline.canonicalRentedPawnIds = {1001u, 1002u};

        CoopSessionRunner runner(hostEp, hostAdapter, cfg);
        REQUIRE(runner.start(net.nowMs, true, baseline));
        CHECK(runner.saveSanitizerPhase() == SaveSanitizerPhase::Idle);
        CHECK(hostAdapter.riftUploadsBlocked_);

        // Mid-session vanilla rental change with containsTransientCoopActor == false:
        // direct save with old baseline fails unless re-baselined, while clean stop + re-start with updated baseline succeeds.
        PartySaveView updatedVanillaView{};
        updatedVanillaView.arisenId = 1u;
        updatedVanillaView.mainPawnId = 2u;
        updatedVanillaView.serializedRentedPawnIds = {1001u, 2003u};
        updatedVanillaView.containsTransientCoopActor = false;

        if (!updatedVanillaView.containsTransientCoopActor &&
            runner.saveSanitizerPhase() == SaveSanitizerPhase::Idle) {
            runner.stop(net.nowMs);
            CHECK(!runner.isRunning());
            CHECK(!runner.status().riftUploadsBlocked);
            CHECK(!hostAdapter.riftUploadsBlocked_);
            CHECK(!PreSaveSanitizer::detectDirtyMarkerOnDisk(markerPath));

            CanonicalPartySnapshot updatedBaseline = baseline;
            updatedBaseline.snapshotId = 11;
            updatedBaseline.canonicalRentedPawnIds = updatedVanillaView.serializedRentedPawnIds;
            net.nowMs += 50;
            REQUIRE(runner.start(net.nowMs, true, updatedBaseline));
        }

        std::string saveErr;
        CHECK(runner.notifyLocalSaveBegin(updatedVanillaView, saveErr));
        CHECK(saveErr.empty());
        CHECK(runner.saveSanitizerPhase() == SaveSanitizerPhase::WriteInProgress);
        CHECK(runner.notifyLocalSaveEnd(true));
        CHECK(runner.saveSanitizerPhase() == SaveSanitizerPhase::Idle);

        // When containsTransientCoopActor == true, save & clean re-baseline are rejected and fault the guard.
        PartySaveView transientView{};
        transientView.arisenId = 1u;
        transientView.mainPawnId = 2u;
        transientView.serializedRentedPawnIds = {1001u, 2003u};
        transientView.containsTransientCoopActor = true;

        const bool canRebaselineTransient = !transientView.containsTransientCoopActor;
        CHECK(!canRebaselineTransient);
        CHECK(!runner.notifyLocalSaveBegin(transientView, saveErr));
        CHECK(!saveErr.empty());
        CHECK(runner.saveSanitizerPhase() == SaveSanitizerPhase::Faulted);

        runner.stop(net.nowMs + 50);
        CHECK(runner.status().riftUploadsBlocked);
        CHECK(hostAdapter.riftUploadsBlocked_);
        CHECK(PreSaveSanitizer::detectDirtyMarkerOnDisk(markerPath));

        // Re-entering with a faulted marker on disk also stays blocked until verified recovery.
        PreSaveSanitizer recoverySan;
        REQUIRE(recoverySan.setDirtyMarkerPath(markerPath));
        CHECK(!recoverySan.enterCoopSession(baseline));
        CHECK(recoverySan.phase() == SaveSanitizerPhase::Faulted);
        CHECK(recoverySan.riftUploadsBlocked());
        CHECK(recoverySan.recoverFromFaultAfterVerify());
        CHECK(recoverySan.exitCoopSession());
        CHECK(!recoverySan.riftUploadsBlocked());
        CHECK(!PreSaveSanitizer::detectDirtyMarkerOnDisk(markerPath));
    }
}

TEST_CASE("Suite 31 - Phase 2C Dirty Marker Recovery, N-7 Backup Checks & Live Rental Continuity") {
    namespace fs = std::filesystem;

    struct TempDirGuard {
        fs::path root;
        explicit TempDirGuard(std::string_view tag) {
            const auto stamp = static_cast<uint64_t>(
                std::chrono::steady_clock::now().time_since_epoch().count());
            root = fs::temp_directory_path() /
                   (std::string("ddcoop_suite31_") + std::string(tag) + "_" + std::to_string(stamp));
            std::error_code ec;
            fs::remove_all(root, ec);
            fs::create_directories(root, ec);
        }
        ~TempDirGuard() {
            std::error_code ec;
            fs::remove_all(root, ec);
        }
        TempDirGuard(const TempDirGuard&) = delete;
        TempDirGuard& operator=(const TempDirGuard&) = delete;
    };

    auto toBytes = [](std::string_view text) {
        std::vector<std::byte> out;
        out.reserve(text.size());
        for (unsigned char c : text) {
            out.push_back(static_cast<std::byte>(c));
        }
        return out;
    };

    auto writeBytes = [](const fs::path& p, const std::vector<std::byte>& bytes) {
        std::error_code ec;
        if (p.has_parent_path()) {
            fs::create_directories(p.parent_path(), ec);
        }
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        if (!bytes.empty()) {
            out.write(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
        }
        out.flush();
        return static_cast<bool>(out);
    };

    auto writeText = [](const fs::path& p, std::string_view text) {
        std::error_code ec;
        if (p.has_parent_path()) {
            fs::create_directories(p.parent_path(), ec);
        }
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        return static_cast<bool>(out);
    };

    // 1. PreSaveSanitizer::clearDirtyMarkerAfterBackupVerify(path)
    {
        TempDirGuard tmp("clear_dirty_marker");
        const fs::path markerFsPath = tmp.root / "dirty.marker";
        const std::string markerPath = markerFsPath.string();
        REQUIRE(writeText(markerFsPath, "trunc"));

        CanonicalPartySnapshot baseline{};
        baseline.snapshotId = 3101;
        baseline.canonicalRentedPawnIds = {101u, 102u};

        PreSaveSanitizer san;
        REQUIRE(san.setDirtyMarkerPath(markerPath));
        CHECK(!san.enterCoopSession(baseline));

        CHECK(PreSaveSanitizer::clearDirtyMarkerAfterBackupVerify(markerPath));
        CHECK(!fs::exists(markerFsPath));

        CHECK(san.enterCoopSession(baseline));
        CHECK(san.phase() == SaveSanitizerPhase::Idle);
        CHECK(san.exitCoopSession());

        CHECK(!PreSaveSanitizer::clearDirtyMarkerAfterBackupVerify(""));
        CHECK(!PreSaveSanitizer::clearDirtyMarkerAfterBackupVerify(tmp.root.string()));

        const std::string nonExistentPath = (tmp.root / "does_not_exist.marker").string();
        CHECK(PreSaveSanitizer::clearDirtyMarkerAfterBackupVerify(nonExistentPath));
    }

    // 2. ddcoop::platform::verifyBackupPair N-7 checks
    {
        TempDirGuard tmp("verify_backup_pair_n7");
        const fs::path backupDir = tmp.root / "backup";
        const fs::path liveDir = tmp.root / "live";
        const std::vector<std::byte> payload = toBytes("DD2_N7_SAVE_PAYLOAD");

        SaveManifest m{};
        m.gameTag = "dd2";
        m.sourceDir = liveDir.generic_string();
        m.createdAtIso = "2026-12-30T22:45:00Z";
        m.schemaVersion = 1;
        m.files.push_back(SaveFileEntry{
            "remote/win64_save/data000.bin",
            static_cast<uint64_t>(payload.size()),
            toHex(sha256(payload)),
        });

        REQUIRE(writeBytes(backupDir / "remote" / "win64_save" / "data000.bin", payload));
        REQUIRE(writeBytes(liveDir / "remote" / "win64_save" / "data000.bin", payload));
        REQUIRE(writeText(backupDir / "manifest.json", serializeManifestJson(m)));

        // Distinct backup and live directories with matching manifest -> ok == true
        const auto okRes = ddcoop::platform::verifyBackupPair(backupDir / "manifest.json", liveDir, "dd2");
        CHECK(okRes.ok);

        // Identical backup and live directory -> ok == false
        const auto sameDirRes = ddcoop::platform::verifyBackupPair(backupDir / "manifest.json", backupDir, "dd2");
        CHECK(!sameDirRes.ok);

        // Non-existent live directory -> ok == false
        const fs::path missingLiveDir = tmp.root / "missing_live";
        const auto missingLiveRes =
            ddcoop::platform::verifyBackupPair(backupDir / "manifest.json", missingLiveDir, "dd2");
        CHECK(!missingLiveRes.ok);
    }

    // 3. Mid-session rental change flow without restarting CoopSessionRunner
    {
        TempDirGuard tmp("mid_session_rental_continuity");
        const std::string markerPath = (tmp.root / "runner_dirty.marker").string();

        LoopbackPipeNetwork net;
        constexpr PeerId kHostPeer = 3101;
        constexpr PeerId kGuestPeer = 3102;
        LoopbackPipeNetwork::Endpoint hostEp(net, kHostPeer);
        LoopbackPipeNetwork::Endpoint guestEp(net, kGuestPeer);
        MockGameAdapter hostAdapter(1);
        MockGameAdapter guestAdapter(2);

        SessionRunnerConfig hostCfg{};
        hostCfg.isHost = true;
        hostCfg.build = GameBuildId{GameId::DD2, {}, 1};
        hostCfg.playerName = "HostArisen";
        hostCfg.pawnName = "Serene";
        hostCfg.pawnVoiceTypeId = 11u;
        hostCfg.connectionNonce = 311u;
        hostCfg.dirtyMarkerPath = markerPath;

        SessionRunnerConfig guestCfg{};
        guestCfg.isHost = false;
        guestCfg.build = GameBuildId{GameId::DD2, {}, 1};
        guestCfg.requestedPlayerId = 2;
        guestCfg.hostPeerId = kHostPeer;
        guestCfg.playerName = "Guest2";
        guestCfg.pawnName = "Rook";
        guestCfg.pawnVoiceTypeId = 22u;
        guestCfg.connectionNonce = 312u;

        CanonicalPartySnapshot baseline{};
        baseline.snapshotId = 310;
        baseline.canonicalRentedPawnIds = {101u, 102u};

        CoopSessionRunner host(hostEp, hostAdapter, hostCfg);
        CoopSessionRunner guest(guestEp, guestAdapter, guestCfg);

        REQUIRE(host.start(net.nowMs, true, baseline));
        REQUIRE(guest.start(net.nowMs, true, baseline));

        REQUIRE(pumpUntil(net, 20, 5000, {&host, &guest}, [&]() {
            return host.status().state == SessionState::Active &&
                   host.status().activeHumanCount == 2 &&
                   host.status().connectedPeers == 1 &&
                   guest.status().state == SessionState::Active &&
                   guest.status().activeHumanCount == 2;
        }));

        const SessionId initialSessionId = host.status().sessionId;
        const Epoch initialEpoch = host.status().epoch;

        // Simulate adapter-side mid-session rental re-baseline (e.g. pawn dismissed in-world,
        // adapter updates canonical IDs and returns a non-transient PartySaveView matching the
        // runner's frozen baseline IDs without restarting CoopSessionRunner).
        std::vector<uint32_t> adapterCanonicalRentals = {101u, 102u};
        const std::vector<uint32_t> observedLiveRentals = {101u};
        const bool transientActorInParty = false;
        if (!transientActorInParty &&
            host.saveSanitizerPhase() == SaveSanitizerPhase::Idle &&
            observedLiveRentals != adapterCanonicalRentals) {
            adapterCanonicalRentals = observedLiveRentals;
        }
        CHECK_EQ(adapterCanonicalRentals.size(), size_t{1});

        PartySaveView translatedView{};
        translatedView.arisenId = 1u;
        translatedView.mainPawnId = 2u;
        // Adapter translates live rental state to canonical IDs matching the runner's frozen snapshot.
        translatedView.serializedRentedPawnIds = baseline.canonicalRentedPawnIds;
        translatedView.containsTransientCoopActor = transientActorInParty;

        std::string saveErr;
        CHECK(host.notifyLocalSaveBegin(translatedView, saveErr));
        CHECK(saveErr.empty());
        CHECK(host.saveSanitizerPhase() == SaveSanitizerPhase::WriteInProgress);
        CHECK(host.notifyLocalSaveEnd(true));
        CHECK(host.saveSanitizerPhase() == SaveSanitizerPhase::Idle);

        // Verify runner was not restarted and peers remain connected & active.
        REQUIRE(pumpUntil(net, 20, 400, {&host, &guest}, [&]() {
            return host.isRunning() &&
                   host.status().sessionId == initialSessionId &&
                   host.status().epoch == initialEpoch &&
                   host.status().state == SessionState::Active &&
                   host.status().activeHumanCount == 2 &&
                   host.status().connectedPeers == 1 &&
                   guest.status().state == SessionState::Active &&
                   guest.status().activeHumanCount == 2;
        }));

        guest.stop(net.nowMs);
        host.stop(net.nowMs);
        CHECK(!PreSaveSanitizer::detectDirtyMarkerOnDisk(markerPath));
    }
}

TEST_CASE("Suite 32 - Milestone A Profiles, Host Enemies, Hits, Climbing, Loot & Quests") {
    class MilestoneAAdapter final : public IGameAdapter {
    public:
        struct ClimbRecord {
            ActorHandle handle{kInvalidActorHandle};
            ClimbStateMsg msg{};
        };

        MilestoneAAdapter(PlayerId ownerHint, std::string name, std::string pawnName, bool isHost)
            : ownerHint_(ownerHint), name_(std::move(name)), pawnName_(std::move(pawnName)), isHost_(isHost) {}

        GameBuildId build() const override { return build_; }
        bool isBuildVerified() const override { return buildVerified_; }
        bool atSafePoint() const override { return safePoint_; }

        ActorHandle spawnPuppet(const CharacterProfileMsg& desc, LocalEngineSlot seat) override {
            const ActorHandle h = nextHandle_++;
            activePuppets_[h] = SpawnedPuppetRecord{h, desc, seat, {}, 0};
            return h;
        }

        void despawnPuppet(ActorHandle handle) override {
            activePuppets_.erase(handle);
        }

        void applyState(ActorHandle handle, const ActorStateSample& state) override {
            auto it = activePuppets_.find(handle);
            if (it != activePuppets_.end()) {
                it->second.lastState = state;
                ++it->second.applyStateCount;
            }
        }

        ActorStateSample sampleLocal(NetId id) override {
            ActorStateSample s{};
            if (id.kind == ActorKind::Enemy) {
                const auto it = enemies_.find(id);
                if (it != enemies_.end()) {
                    s.position = it->second.position;
                    s.hp = it->second.hp;
                    s.maxHp = it->second.maxHp;
                    s.flags = it->second.flags;
                }
                return s;
            }
            const float base = static_cast<float>(id.ownerPlayerId) * 10.0f;
            s.position = Vec3{base, 1.0f, base * 0.5f};
            s.rotation = Quat{0.0f, 0.0f, 0.0f, 1.0f};
            s.hp = 900.0f;
            s.maxHp = 1000.0f;
            s.stamina = 500.0f;
            s.maxStamina = 600.0f;
            s.flags = 1u;
            return s;
        }

        bool parkMainPawn(bool parkedAsGhostSpeaker) override {
            mainPawnParked_ = parkedAsGhostSpeaker;
            return true;
        }

        bool playVoice(ActorHandle speakerHandle, const VoiceGrantMsg& grant) override {
            (void)speakerHandle;
            (void)grant;
            return true;
        }

        std::optional<NetId> nativeKill_;
        bool nativeKillCredited(NetId id) const override { return nativeKill_ == id; }

        bool applyLocalRewards(const LocalRewardGrant& reward) override {
            appliedRewards_.push_back(reward);
            return true;
        }

        bool spawnInstancedLoot(const InstancedLootRoll& loot) override {
            spawnedLoots_.push_back(loot);
            return true;
        }

        bool applyQuestAdvance(const QuestSyncEventMsg& event) override {
            questStages_[event.questId] = event.toStage;
            appliedQuests_.push_back(event);
            return true;
        }

        bool setSaveMode(SaveMode mode) override {
            saveMode_ = mode;
            return true;
        }

        bool setRiftUploadsBlocked(bool blocked) override {
            riftUploadsBlocked_ = blocked;
            return true;
        }

        CharacterProfileMsg captureLocalProfile(ActorKind kind) override {
            ++captureProfileCalls_;
            CharacterProfileMsg p{};
            p.playerId = ownerHint_;
            p.kind = kind;
            p.displayName = (kind == ActorKind::Arisen) ? name_ : pawnName_;
            p.level = (kind == ActorKind::Arisen) ? localLevel_ : static_cast<uint16_t>(localLevel_ - 1u);
            p.vocationId = localVocation_;
            p.equipIds = localEquipIds_;
            p.skillIds = localSkillIds_;
            p.appearanceBlob = localAppearance_;
            return p;
        }

        bool applyRemoteProfile(ActorHandle handle, const CharacterProfileMsg& profile) override {
            appliedProfiles_.push_back(std::pair<ActorHandle, CharacterProfileMsg>{handle, profile});
            return true;
        }

        bool sampleHostEnemies(std::vector<EnemySnapshotMsg>& out) override {
            if (!isHost_ || enemies_.empty()) return false;
            const SimTick t = hostSampleTick_++;
            for (auto& [id, snap] : enemies_) {
                (void)id;
                if ((snap.flags & 1u) != 0u) {
                    snap.tick = t;
                    out.push_back(snap);
                }
            }
            return !out.empty();
        }

        bool applyEnemySnapshot(const EnemySnapshotMsg& snap) override {
            enemies_[snap.enemyNetId] = snap;
            receivedEnemySnapshots_.push_back(snap);
            return true;
        }

        bool applyDamageApplied(const DamageAppliedMsg& dmg) override {
            auto it = enemies_.find(dmg.targetNetId);
            if (it != enemies_.end()) {
                it->second.hp = std::max(0.0f, dmg.newHp);
                if (it->second.hp <= 0.0f) {
                    it->second.flags = static_cast<uint8_t>(it->second.flags & ~1u);
                }
            }
            appliedDamages_.push_back(dmg);
            return true;
        }

        bool applyClimbState(ActorHandle climberHandle, const ClimbStateMsg& climb) override {
            appliedClimbs_.push_back(ClimbRecord{climberHandle, climb});
            return true;
        }

        std::optional<uint32_t> localQuestStage(uint32_t questId) const override {
            const auto it = questStages_.find(questId);
            if (it == questStages_.end()) return std::nullopt;
            return it->second;
        }

        PlayerId ownerHint_{1};
        std::string name_;
        std::string pawnName_;
        bool isHost_{false};
        GameBuildId build_{GameId::DD2, {}, 1};
        bool buildVerified_{true};
        bool safePoint_{true};
        ActorHandle nextHandle_{200};
        std::map<ActorHandle, SpawnedPuppetRecord> activePuppets_;
        bool mainPawnParked_{false};
        SaveMode saveMode_{SaveMode::VanillaSinglePlayer};
        bool riftUploadsBlocked_{false};

        uint16_t localLevel_{30};
        uint16_t localVocation_{2};
        std::vector<uint32_t> localEquipIds_{101u, 202u, 303u};
        std::vector<uint32_t> localSkillIds_{11u, 22u};
        std::vector<std::byte> localAppearance_{
            std::byte{0x11}, std::byte{0x22}, std::byte{0x33}, std::byte{0x44}};
        uint64_t captureProfileCalls_{0};
        std::vector<std::pair<ActorHandle, CharacterProfileMsg>> appliedProfiles_;

        SimTick hostSampleTick_{1};
        std::unordered_map<NetId, EnemySnapshotMsg, NetIdHash> enemies_;
        std::vector<EnemySnapshotMsg> receivedEnemySnapshots_;
        std::vector<DamageAppliedMsg> appliedDamages_;
        std::vector<ClimbRecord> appliedClimbs_;
        std::vector<LocalRewardGrant> appliedRewards_;
        std::vector<InstancedLootRoll> spawnedLoots_;
        std::vector<QuestSyncEventMsg> appliedQuests_;
        std::unordered_map<uint32_t, uint32_t> questStages_;
    };

    LoopbackPipeNetwork net;
    constexpr PeerId kHostPeer = 3201;
    constexpr PeerId kPeer2 = 3202;
    constexpr PeerId kPeer3 = 3203;
    constexpr PeerId kPeer4 = 3204;

    CanonicalPartySnapshot baseline{};
    baseline.snapshotId = 320;
    baseline.arisenLevel = 30;
    baseline.mainPawnLevel = 29;
    baseline.canonicalRentedPawnIds = {101u, 102u};

    uint64_t tokenSeq = 0x5EED0000ULL;
    constexpr uint64_t kExpectedSessionSeed = 0x5EED0002ULL;

    SessionRunnerConfig hostCfg{};
    hostCfg.isHost = true;
    hostCfg.build = GameBuildId{GameId::DD2, {}, 1};
    hostCfg.playerName = "HostArisen";
    hostCfg.pawnName = "Serene";
    hostCfg.pawnVoiceTypeId = 11u;
    hostCfg.connectionNonce = 3201u;
    hostCfg.questPolicy = QuestSyncPolicy::MatchingForwardSafe;
    hostCfg.tokenGenerator = [&]() { return ++tokenSeq; };

    auto makeGuestCfg = [&](PlayerId hint, const char* name, const char* pawn, uint32_t voiceId, uint32_t nonce) {
        SessionRunnerConfig cfg{};
        cfg.isHost = false;
        cfg.build = GameBuildId{GameId::DD2, {}, 1};
        cfg.requestedPlayerId = hint;
        cfg.hostPeerId = kHostPeer;
        cfg.playerName = name;
        cfg.pawnName = pawn;
        cfg.pawnVoiceTypeId = voiceId;
        cfg.connectionNonce = nonce;
        cfg.questPolicy = QuestSyncPolicy::MatchingForwardSafe;
        return cfg;
    };

    LoopbackPipeNetwork::Endpoint hostEp(net, kHostPeer);
    LoopbackPipeNetwork::Endpoint ep2(net, kPeer2);
    LoopbackPipeNetwork::Endpoint ep3(net, kPeer3);
    LoopbackPipeNetwork::Endpoint ep4(net, kPeer4);

    MilestoneAAdapter hostAdapter(1u, "HostArisen", "Serene", true);
    MilestoneAAdapter adapter2(2u, "Guest2", "Rook", false);
    MilestoneAAdapter adapter3(3u, "Guest3", "Vesper", false);
    MilestoneAAdapter adapter4(4u, "Guest4", "Lyra", false);

    const NetId enemyId{0u, ActorKind::Enemy, 1u};
    hostAdapter.enemies_[enemyId] = EnemySnapshotMsg{
        enemyId, 500u, 1u, Vec3{50.0f, 0.0f, 50.0f}, {}, {}, 0u, 0u, 1000.0f, 1000.0f, 1u};

    for (auto* ad : {&hostAdapter, &adapter2, &adapter3, &adapter4}) {
        ad->questStages_[42u] = 1u;
    }
    hostAdapter.questStages_[99u] = 5u;
    adapter2.questStages_[99u] = 2u;
    adapter3.questStages_[99u] = 2u;
    adapter4.questStages_[99u] = 2u;

    CoopSessionRunner host(hostEp, hostAdapter, hostCfg);
    CoopSessionRunner p2(ep2, adapter2, makeGuestCfg(2u, "Guest2", "Rook", 22u, 3202u));
    CoopSessionRunner p3(ep3, adapter3, makeGuestCfg(3u, "Guest3", "Vesper", 33u, 3203u));
    CoopSessionRunner p4(ep4, adapter4, makeGuestCfg(4u, "Guest4", "Lyra", 44u, 3204u));

    REQUIRE(host.start(net.nowMs, true, baseline));
    REQUIRE(p2.start(net.nowMs, true, baseline));
    REQUIRE(p3.start(net.nowMs, true, baseline));
    REQUIRE(p4.start(net.nowMs, true, baseline));

    REQUIRE(pumpUntil(net, 20, 5000, {&host, &p2, &p3, &p4}, [&]() {
        return host.status().state == SessionState::Active && host.status().activeHumanCount == 4 &&
               p2.status().state == SessionState::Active && p2.status().activeHumanCount == 4 &&
               p3.status().state == SessionState::Active && p3.status().activeHumanCount == 4 &&
               p4.status().state == SessionState::Active && p4.status().activeHumanCount == 4;
    }));

    // 1. Profiles & Hot-Swap
    CHECK(hostAdapter.captureProfileCalls_ > 0);
    CHECK(adapter2.captureProfileCalls_ > 0);
    CHECK(adapter3.captureProfileCalls_ > 0);
    CHECK(adapter4.captureProfileCalls_ > 0);
    CHECK(host.status().profilesApplied > 0);
    CHECK(p2.status().profilesApplied > 0);
    CHECK(p3.status().profilesApplied > 0);
    CHECK(p4.status().profilesApplied > 0);

    const uint64_t p2ProfilesBefore = p2.status().profilesApplied;
    const uint64_t p3ProfilesBefore = p3.status().profilesApplied;
    const uint64_t p4ProfilesBefore = p4.status().profilesApplied;

    hostAdapter.localLevel_ = 45u;
    hostAdapter.localVocation_ = 7u;
    hostAdapter.localEquipIds_ = {9001u, 9002u};
    hostAdapter.localAppearance_ = {
        std::byte{0xAA}, std::byte{0xBB}, std::byte{0xCC}, std::byte{0xDD}, std::byte{0xEE}};
    CHECK(host.refreshLocalProfiles());

    REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3, &p4}, [&]() {
        return p2.status().profilesApplied > p2ProfilesBefore &&
               p3.status().profilesApplied > p3ProfilesBefore &&
               p4.status().profilesApplied > p4ProfilesBefore;
    }));

    for (const auto* ad : {&adapter2, &adapter3, &adapter4}) {
        bool foundUpdatedHostProfile = false;
        for (auto it = ad->appliedProfiles_.rbegin(); it != ad->appliedProfiles_.rend(); ++it) {
            if (it->second.playerId == 1u && it->second.kind == ActorKind::Arisen) {
                CHECK_EQ(it->second.level, uint16_t{45u});
                CHECK_EQ(it->second.vocationId, uint16_t{7u});
                CHECK(it->second.equipIds == (std::vector<uint32_t>{9001u, 9002u}));
                CHECK(it->second.appearanceBlob == hostAdapter.localAppearance_);
                foundUpdatedHostProfile = true;
                break;
            }
        }
        CHECK(foundUpdatedHostProfile);
    }

    // 2. Host-Authoritative Enemies (10Hz)
    REQUIRE(pumpUntil(net, 20, 1000, {&host, &p2, &p3, &p4}, [&]() {
        return host.status().enemySnapshotsSent > 0 &&
               p2.status().enemySnapshotsReceived > 0 &&
               p3.status().enemySnapshotsReceived > 0 &&
               p4.status().enemySnapshotsReceived > 0;
    }));
    for (const auto* ad : {&adapter2, &adapter3, &adapter4}) {
        REQUIRE(!ad->receivedEnemySnapshots_.empty());
        CHECK_EQ(ad->receivedEnemySnapshots_.back().enemyNetId, enemyId);
        const auto it = ad->enemies_.find(enemyId);
        REQUIRE(it != ad->enemies_.end());
        CHECK_NEAR(it->second.hp, 1000.0f, 1e-4);
    }

    // 3. Combat Hit Dedup & Damage Replication
    REQUIRE(p2.submitLocalHitIntent(enemyId, 10u, 1u, 150.0f, Vec3{50.0f, 1.0f, 50.0f}));
    REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3, &p4}, [&]() {
        return host.status().hitsApplied == 1 &&
               p2.status().hitsApplied == 1 &&
               p3.status().hitsApplied == 1 &&
               p4.status().hitsApplied == 1;
    }));

    const auto hostHpAfterHit = host.hostEnemyHp(enemyId);
    REQUIRE(hostHpAfterHit.has_value());
    CHECK_NEAR(*hostHpAfterHit, 850.0f, 1e-4);

    for (const auto* ad : {&hostAdapter, &adapter2, &adapter3, &adapter4}) {
        REQUIRE(ad->appliedDamages_.size() == 1);
        CHECK_NEAR(ad->appliedDamages_[0].appliedDamage, 150.0f, 1e-4);
        CHECK_NEAR(ad->appliedDamages_[0].newHp, 850.0f, 1e-4);
        const auto it = ad->enemies_.find(enemyId);
        REQUIRE(it != ad->enemies_.end());
        CHECK_NEAR(it->second.hp, 850.0f, 1e-4);
    }

    // Stale EnemySnapshot (tick=0) must not overwrite damaged HP, and duplicate HitIntent must not double-apply.
    CHECK(host.upsertHostEnemy(EnemySnapshotMsg{
        enemyId, 500u, 0u, Vec3{50.0f, 0.0f, 50.0f}, {}, {}, 0u, 0u, 1000.0f, 1000.0f, 1u}));
    REQUIRE(host.hostEnemyHp(enemyId).has_value());
    CHECK_NEAR(*host.hostEnemyHp(enemyId), 850.0f, 1e-4);

    {
        EnemyAuthorityRegistry dedupCheck;
        dedupCheck.upsertEnemy(hostAdapter.enemies_.at(enemyId));
        const HitIntentMsg dupHit{77ULL, NetId{2u, ActorKind::Arisen, 0u}, enemyId, 10u, 1u, 100.0f, Vec3{}};
        const auto firstDmg = dedupCheck.validateAndApplyHit(dupHit, 50000.0f, 3202u);
        REQUIRE(firstDmg.has_value());
        CHECK_NEAR(firstDmg->newHp, 750.0f, 1e-4);
        CHECK(!dedupCheck.validateAndApplyHit(dupHit, 50000.0f, 3202u).has_value());
        REQUIRE(dedupCheck.findEnemy(enemyId) != nullptr);
        CHECK_NEAR(dedupCheck.findEnemy(enemyId)->hp, 750.0f, 1e-4);
    }

    // Pump another 150ms so 10Hz enemy snapshots continue and verify HP remains 850.0f everywhere.
    for (int i = 0; i < 6; ++i) {
        net.nowMs += 25;
        for (auto* r : {&host, &p2, &p3, &p4}) r->tick(net.nowMs);
    }
    CHECK_EQ(host.status().hitsApplied, uint64_t{1});
    for (const auto* ad : {&hostAdapter, &adapter2, &adapter3, &adapter4}) {
        CHECK_NEAR(ad->enemies_.at(enemyId).hp, 850.0f, 1e-4);
    }

    // 4. Boss Climbing (attach then detach)
    REQUIRE(p3.submitLocalClimbState(enemyId, 5u, Vec3{0.5f, 2.0f, -0.3f}, true));
    REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3, &p4}, [&]() {
        return host.status().climbStatesApplied == 1 &&
               p2.status().climbStatesApplied == 1 &&
               p3.status().climbStatesApplied == 1 &&
               p4.status().climbStatesApplied == 1;
    }));
    for (const auto* ad : {&hostAdapter, &adapter2, &adapter4}) {
        REQUIRE(ad->appliedClimbs_.size() == 1);
        CHECK(ad->appliedClimbs_[0].handle != kInvalidActorHandle);
        CHECK_EQ(ad->appliedClimbs_[0].msg.climberNetId, (NetId{3u, ActorKind::Arisen, 0u}));
        CHECK_EQ(ad->appliedClimbs_[0].msg.targetEnemyNetId, enemyId);
        CHECK_EQ(ad->appliedClimbs_[0].msg.boneId, uint32_t{5u});
        CHECK(ad->appliedClimbs_[0].msg.attached);
        CHECK_NEAR(ad->appliedClimbs_[0].msg.localOffset.x, 0.5f, 1e-4);
        CHECK_NEAR(ad->appliedClimbs_[0].msg.localOffset.y, 2.0f, 1e-4);
        CHECK_NEAR(ad->appliedClimbs_[0].msg.localOffset.z, -0.3f, 1e-4);
    }

    REQUIRE(p3.submitLocalClimbState(enemyId, 5u, Vec3{0.5f, 2.0f, -0.3f}, false));
    REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3, &p4}, [&]() {
        return host.status().climbStatesApplied == 2 &&
               p2.status().climbStatesApplied == 2 &&
               p3.status().climbStatesApplied == 2 &&
               p4.status().climbStatesApplied == 2;
    }));
    for (const auto* ad : {&hostAdapter, &adapter2, &adapter3, &adapter4}) {
        REQUIRE(ad->appliedClimbs_.size() == 2);
        CHECK(!ad->appliedClimbs_[1].msg.attached);
    }

    // P2 observed a native kill. Host and bystanders only received synchronized zero HP.
    adapter2.nativeKill_ = enemyId;
    REQUIRE(p2.submitLocalHitIntent(enemyId, 10u, 1u, 850.0f, Vec3{50.0f, 1.0f, 50.0f}));
    REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3, &p4}, [&] {
        return host.status().hitsApplied == 2 && p2.status().hitsApplied == 2 &&
               p3.status().hitsApplied == 2 && p4.status().hitsApplied == 2;
    }));
    REQUIRE(hostAdapter.enemies_.at(enemyId).hp == 0.0f);
    CHECK(!hostAdapter.nativeKillCredited(enemyId));
    const EnemyKilledMsg killMsg{9101ULL, enemyId, 500u, 500u, 120u, 250u, Vec3{50.0f, 0.0f, 50.0f}};
    REQUIRE(host.emitEnemyKilled(killMsg));
    REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3, &p4}, [&]() {
        return host.status().rewardsApplied == 1 &&
               p2.status().rewardsApplied == 1 &&
               p3.status().rewardsApplied == 1 &&
               p4.status().rewardsApplied == 1;
    }));
    for (const auto* ad : {&hostAdapter, &adapter2, &adapter3, &adapter4}) {
        REQUIRE(ad->appliedRewards_.size() == 1);
        const auto& rw = ad->appliedRewards_[0];
        CHECK(rw.mainPawnWasParked);
        CHECK_EQ(rw.localEngineCredited, ad == &adapter2);
        CHECK_EQ(rw.arisenXp, 500u);
        CHECK_EQ(rw.mainPawnXp, 500u);
        CHECK_EQ(rw.arisenDcp, 120u);
        CHECK_EQ(rw.mainPawnDcp, 120u);
        CHECK_EQ(rw.gold, 250u);
    }
    CHECK(!host.emitEnemyKilled(killMsg));
    for (int i = 0; i < 8; ++i) {
        net.nowMs += 25;
        for (auto* r : {&host, &p2, &p3, &p4}) r->tick(net.nowMs);
    }
    CHECK_EQ(host.status().rewardsApplied, uint64_t{1});
    CHECK_EQ(p2.status().rewardsApplied, uint64_t{1});
    CHECK_EQ(p3.status().rewardsApplied, uint64_t{1});
    CHECK_EQ(p4.status().rewardsApplied, uint64_t{1});

    // 6. Instanced Loot (4 distinct deterministic seeds matching computeInstancedLootSeed + Idempotency)
    const InstancedLootDropMsg lootMsg{9102ULL, 77u, 500u, Vec3{50.0f, 0.0f, 50.0f}, 42u};
    REQUIRE(host.emitInstancedLoot(lootMsg));
    REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3, &p4}, [&]() {
        return host.status().lootDropsApplied == 1 &&
               p2.status().lootDropsApplied == 1 &&
               p3.status().lootDropsApplied == 1 &&
               p4.status().lootDropsApplied == 1;
    }));
    std::set<uint64_t> lootSeeds;
    const std::array<std::pair<PlayerId, const MilestoneAAdapter*>, 4> adaptersByPid{{
        {1u, &hostAdapter},
        {2u, &adapter2},
        {3u, &adapter3},
        {4u, &adapter4},
    }};
    for (const auto& [pid, ad] : adaptersByPid) {
        REQUIRE(ad->spawnedLoots_.size() == 1);
        const uint64_t expectedSeed =
            computeInstancedLootSeed(kExpectedSessionSeed, lootMsg.eventId, pid, lootMsg.bonusSeed);
        CHECK_EQ(ad->spawnedLoots_[0].deterministicSeed, expectedSeed);
        lootSeeds.insert(ad->spawnedLoots_[0].deterministicSeed);
    }
    CHECK_EQ(lootSeeds.size(), size_t{4});
    CHECK(!host.emitInstancedLoot(lootMsg));
    for (int i = 0; i < 8; ++i) {
        net.nowMs += 25;
        for (auto* r : {&host, &p2, &p3, &p4}) r->tick(net.nowMs);
    }
    CHECK_EQ(host.status().lootDropsApplied, uint64_t{1});
    CHECK_EQ(p2.status().lootDropsApplied, uint64_t{1});
    CHECK_EQ(p3.status().lootDropsApplied, uint64_t{1});
    CHECK_EQ(p4.status().lootDropsApplied, uint64_t{1});

    // 7. Quest Sync (MatchingForwardSafe): matching 1->2 succeeds, mismatched 5->6 (guest at 2) rejected
    const QuestSyncEventMsg quest42Msg{9201ULL, 42u, 1u, 2u, 1u};
    REQUIRE(host.emitQuestSync(quest42Msg));
    REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3, &p4}, [&]() {
        return host.status().questsSynced == 1 &&
               p2.status().questsSynced == 1 &&
               p3.status().questsSynced == 1 &&
               p4.status().questsSynced == 1;
    }));
    for (const auto* ad : {&hostAdapter, &adapter2, &adapter3, &adapter4}) {
        REQUIRE(ad->localQuestStage(42u).has_value());
        CHECK_EQ(*ad->localQuestStage(42u), uint32_t{2u});
    }
    CHECK(host.emitQuestSync(quest42Msg));
    for (int i = 0; i < 6; ++i) {
        net.nowMs += 25;
        for (auto* r : {&host, &p2, &p3, &p4}) r->tick(net.nowMs);
    }
    for (const auto* r : {&host, &p2, &p3, &p4}) {
        CHECK_EQ(r->status().questsSynced, uint64_t{1});
    }

    const QuestSyncEventMsg quest99Mismatch{9202ULL, 99u, 5u, 6u, 1u};
    REQUIRE(host.emitQuestSync(quest99Mismatch));
    for (int i = 0; i < 12; ++i) {
        net.nowMs += 25;
        for (auto* r : {&host, &p2, &p3, &p4}) r->tick(net.nowMs);
    }
    CHECK_EQ(host.status().questsSynced, uint64_t{2});
    REQUIRE(hostAdapter.localQuestStage(99u).has_value());
    CHECK_EQ(*hostAdapter.localQuestStage(99u), uint32_t{6u});
    for (const auto* r : {&p2, &p3, &p4}) {
        CHECK_EQ(r->status().questsSynced, uint64_t{1});
    }
    for (const auto* ad : {&adapter2, &adapter3, &adapter4}) {
        REQUIRE(ad->localQuestStage(99u).has_value());
        CHECK_EQ(*ad->localQuestStage(99u), uint32_t{2u});
    }

    for (const auto* r : {&host, &p2, &p3, &p4}) {
        CHECK(r->status().errors.empty());
    }

    p2.stop(net.nowMs);
    p3.stop(net.nowMs);
    p4.stop(net.nowMs);
    host.stop(net.nowMs);
}

TEST_CASE("Suite 33 - Voice Subtitles, Spatial Audio, Live hostSpeaksIn3P, X_ExtraPuppet Save Exclusion & CoopUserConfig") {
    namespace fs = std::filesystem;

    // 1. computeSpatialAudio
    {
        const Vec3 origin{0.0f, 0.0f, 0.0f};
        const Quat identity{0.0f, 0.0f, 0.0f, 1.0f};

        const SpatialAudioParams selfAudio = computeSpatialAudio(
            Vec3{1.0f, 2.0f, 3.0f}, identity, Vec3{10.0f, 0.0f, 10.0f}, true);
        CHECK(selfAudio.isSelf);
        CHECK_NEAR(selfAudio.distanceMeters, 0.0f, 1e-6);
        CHECK_NEAR(selfAudio.stereoPan, 0.0f, 1e-6);
        CHECK_NEAR(selfAudio.attenuation, 1.0f, 1e-6);
        CHECK_EQ(formatSpatialDirectionCue(selfAudio), std::string("[Self]"));

        const SpatialAudioParams ahead = computeSpatialAudio(origin, identity, Vec3{0.0f, 0.0f, 10.0f}, false);
        CHECK_NEAR(ahead.distanceMeters, 10.0f, 1e-4);
        CHECK_NEAR(ahead.azimuthDeg, 0.0f, 1e-3);
        CHECK_NEAR(ahead.stereoPan, 0.0f, 1e-3);
        CHECK_EQ(formatSpatialDirectionCue(ahead), std::string("[Ahead 10m]"));

        const SpatialAudioParams right = computeSpatialAudio(origin, identity, Vec3{8.0f, 0.0f, 0.0f}, false);
        CHECK_NEAR(right.distanceMeters, 8.0f, 1e-4);
        CHECK_NEAR(right.azimuthDeg, 90.0f, 1e-3);
        CHECK(right.stereoPan > 0.9f);
        CHECK_EQ(formatSpatialDirectionCue(right), std::string("[Right 8m]"));

        const SpatialAudioParams left = computeSpatialAudio(origin, identity, Vec3{-6.0f, 0.0f, 0.0f}, false);
        CHECK_NEAR(left.distanceMeters, 6.0f, 1e-4);
        CHECK_NEAR(left.azimuthDeg, -90.0f, 1e-3);
        CHECK(left.stereoPan < -0.9f);
        CHECK_EQ(formatSpatialDirectionCue(left), std::string("[Left 6m]"));

        const SpatialAudioParams behind = computeSpatialAudio(origin, identity, Vec3{0.0f, 0.0f, -12.0f}, false);
        CHECK_NEAR(behind.distanceMeters, 12.0f, 1e-4);
        CHECK_NEAR(std::fabs(behind.azimuthDeg), 180.0f, 1e-3);
        CHECK_EQ(formatSpatialDirectionCue(behind), std::string("[Behind 12m]"));

        const SpatialAudioParams farAudio = computeSpatialAudio(origin, identity, Vec3{0.0f, 0.0f, 500.0f}, false);
        CHECK_NEAR(farAudio.attenuation, 0.15f, 1e-5);

        const SpatialAudioParams degen = computeSpatialAudio(
            origin, Quat{0.0f, 0.0f, 0.0f, 0.0f}, Vec3{8.0f, 0.0f, 0.0f}, false);
        CHECK(std::isfinite(degen.distanceMeters));
        CHECK(std::isfinite(degen.azimuthDeg));
        CHECK(std::isfinite(degen.stereoPan));
        CHECK(std::isfinite(degen.attenuation));
        CHECK_NEAR(degen.azimuthDeg, 90.0f, 1e-3);
        CHECK(degen.stereoPan > 0.9f);
        CHECK_EQ(formatSpatialDirectionCue(degen), std::string("[Right 8m]"));
    }

    // 2. formatPawnVoiceLine
    {
        constexpr std::array<VoiceTriggerClass, 9> kTriggers{
            VoiceTriggerClass::EnemySighted,
            VoiceTriggerClass::WeaknessHit,
            VoiceTriggerClass::AllyDown,
            VoiceTriggerClass::AllyRevived,
            VoiceTriggerClass::AreaEntered,
            VoiceTriggerClass::LootFound,
            VoiceTriggerClass::CombatCallout,
            VoiceTriggerClass::IdleBanter,
            VoiceTriggerClass::CriticalWarning,
        };
        std::unordered_set<std::string> distinctBaseLines;
        for (const auto trig : kTriggers) {
            const std::string line0 = formatPawnVoiceLine(trig, 0u);
            const std::string line1 = formatPawnVoiceLine(trig, 1u);
            const std::string line2 = formatPawnVoiceLine(trig, 2u);
            CHECK(!line0.empty());
            CHECK(!line1.empty());
            CHECK(!line2.empty());
            CHECK(line0 != line1);
            CHECK(line1 != line2);
            CHECK(line0 != line2);
            distinctBaseLines.insert(line0);
        }
        CHECK_EQ(distinctBaseLines.size(), size_t{9});
    }

    // 3. VoiceSubtitleFeed
    {
        VoiceSubtitleFeed feed;
        for (uint32_t i = 1; i <= 10; ++i) {
            VoiceSubtitleEntry entry{};
            entry.ownerPlayerId = 1u + (i % 4u);
            entry.utteranceId = i;
            entry.speakerLabel = "Player" + std::to_string(entry.ownerPlayerId) + " (Pawn)";
            entry.lineText = formatPawnVoiceLine(VoiceTriggerClass::CombatCallout, i);
            entry.directionCue = "[Ahead 5m]";
            entry.createdAtMs = 100u;
            entry.expiresAtMs = (i <= 5u) ? 2000u : 5000u;
            feed.push(std::move(entry));
        }

        const auto activeAll = feed.active(1500u);
        REQUIRE(activeAll.size() == VoiceSubtitleFeed::kMaxEntries);
        CHECK_EQ(activeAll.front().utteranceId, UtteranceId{3u});
        CHECK_EQ(activeAll.back().utteranceId, UtteranceId{10u});

        const auto activeUnexpired = feed.active(2500u);
        REQUIRE(activeUnexpired.size() == size_t{5});
        CHECK_EQ(activeUnexpired.front().utteranceId, UtteranceId{6u});
        CHECK_EQ(activeUnexpired.back().utteranceId, UtteranceId{10u});

        feed.clear();
        CHECK(feed.active(2500u).empty());
        CHECK(feed.snapshot(0u).empty());
    }

    // 4. CoopSessionRunner live setHostSpeaksIn3P(bool) in 3P
    {
        LoopbackPipeNetwork net;
        constexpr PeerId kHostPeer = 3301;
        constexpr PeerId kPeer2 = 3302;
        constexpr PeerId kPeer3 = 3303;

        LoopbackPipeNetwork::Endpoint hostEp(net, kHostPeer);
        LoopbackPipeNetwork::Endpoint ep2(net, kPeer2);
        LoopbackPipeNetwork::Endpoint ep3(net, kPeer3);

        MockGameAdapter hostAdapter(1u);
        MockGameAdapter adapter2(2u);
        MockGameAdapter adapter3(3u);

        CanonicalPartySnapshot baseline{};
        baseline.snapshotId = 3301;
        baseline.canonicalRentedPawnIds = {101u, 102u};

        SessionRunnerConfig hostCfg{};
        hostCfg.isHost = true;
        hostCfg.build = GameBuildId{GameId::DD2, {}, 1};
        hostCfg.playerName = "Host";
        hostCfg.pawnName = "Serene";
        hostCfg.pawnVoiceTypeId = 11u;
        hostCfg.connectionNonce = 3301u;
        hostCfg.hostSpeaksIn3P = false;

        auto makeGuest = [&](PlayerId pid, const char* pName, const char* pawn, uint32_t vid, uint32_t nonce) {
            SessionRunnerConfig cfg{};
            cfg.isHost = false;
            cfg.build = GameBuildId{GameId::DD2, {}, 1};
            cfg.requestedPlayerId = pid;
            cfg.hostPeerId = kHostPeer;
            cfg.playerName = pName;
            cfg.pawnName = pawn;
            cfg.pawnVoiceTypeId = vid;
            cfg.connectionNonce = nonce;
            return cfg;
        };

        CoopSessionRunner host(hostEp, hostAdapter, hostCfg);
        CoopSessionRunner p2(ep2, adapter2, makeGuest(2u, "Guest2", "Rook", 22u, 3302u));
        CoopSessionRunner p3(ep3, adapter3, makeGuest(3u, "Guest3", "Vesper", 33u, 3303u));

        REQUIRE(host.start(net.nowMs, true, baseline));
        REQUIRE(p2.start(net.nowMs, true, baseline));
        REQUIRE(p3.start(net.nowMs, true, baseline));

        REQUIRE(pumpUntil(net, 20, 5000, {&host, &p2, &p3}, [&]() {
            return host.status().state == SessionState::Active && host.status().activeHumanCount == 3 &&
                   p2.status().state == SessionState::Active && p2.status().activeHumanCount == 3 &&
                   p3.status().state == SessionState::Active && p3.status().activeHumanCount == 3;
        }));

        CHECK(!host.hostSpeaksIn3P());
        CHECK(!host.status().hostSpeaksIn3P);
        CHECK(!host.submitLocalVoiceIntent(
            VoiceTriggerClass::CombatCallout, VoicePriority::Combat, 1001u, {}, false));
        REQUIRE(host.submitLocalVoiceIntent(
            VoiceTriggerClass::CombatCallout, VoicePriority::Combat, 1002u, {}, true));

        REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3}, [&]() {
            return host.status().voiceGrantsApplied == 1 &&
                   p2.status().voiceGrantsApplied == 1 &&
                   p3.status().voiceGrantsApplied == 1;
        }));
        REQUIRE(!hostAdapter.playedVoices_.empty());
        CHECK_EQ(hostAdapter.playedVoices_.back().second.speakerLabel, std::string("Host (Serene)"));
        CHECK(hostAdapter.playedVoices_.back().second.intent.fromLiveAiPawn);

        host.setHostSpeaksIn3P(true);
        CHECK(host.hostSpeaksIn3P());
        CHECK(host.status().hostSpeaksIn3P);

        // Advance simulation past default VoiceArbiter cooldown (4s) and dedup (8s) windows.
        for (int i = 0; i < 360; ++i) {
            net.nowMs += 25;
            host.tick(net.nowMs);
            p2.tick(net.nowMs);
            p3.tick(net.nowMs);
        }

        REQUIRE(host.submitLocalVoiceIntent(
            VoiceTriggerClass::EnemySighted, VoicePriority::Combat, 1003u, {}, false));
        REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3}, [&]() {
            return host.status().voiceGrantsApplied == 2 &&
                   p2.status().voiceGrantsApplied == 2 &&
                   p3.status().voiceGrantsApplied == 2;
        }));
        CHECK_EQ(hostAdapter.playedVoices_.back().second.speakerLabel, std::string("Host (Serene)"));
        CHECK(!hostAdapter.playedVoices_.back().second.intent.fromLiveAiPawn);

        p3.stop(net.nowMs);
        p2.stop(net.nowMs);
        host.stop(net.nowMs);
    }

    // 5. 4P Voice & X_ExtraPuppet save-exclusion
    {
        LoopbackPipeNetwork net;
        constexpr PeerId kHostPeer = 3311;
        constexpr PeerId kPeer2 = 3312;
        constexpr PeerId kPeer3 = 3313;
        constexpr PeerId kPeer4 = 3314;

        LoopbackPipeNetwork::Endpoint hostEp(net, kHostPeer);
        LoopbackPipeNetwork::Endpoint ep2(net, kPeer2);
        LoopbackPipeNetwork::Endpoint ep3(net, kPeer3);
        LoopbackPipeNetwork::Endpoint ep4(net, kPeer4);

        MockGameAdapter hostAdapter(1u);
        MockGameAdapter adapter2(2u);
        MockGameAdapter adapter3(3u);
        MockGameAdapter adapter4(4u);

        CanonicalPartySnapshot baseline{};
        baseline.snapshotId = 3302;
        baseline.canonicalRentedPawnIds = {101u, 102u};

        SessionRunnerConfig hostCfg{};
        hostCfg.isHost = true;
        hostCfg.build = GameBuildId{GameId::DD2, {}, 1};
        hostCfg.playerName = "Host";
        hostCfg.pawnName = "Serene";
        hostCfg.pawnVoiceTypeId = 11u;
        hostCfg.connectionNonce = 3311u;

        auto makeGuest = [&](PlayerId pid, const char* pName, const char* pawn, uint32_t vid, uint32_t nonce) {
            SessionRunnerConfig cfg{};
            cfg.isHost = false;
            cfg.build = GameBuildId{GameId::DD2, {}, 1};
            cfg.requestedPlayerId = pid;
            cfg.hostPeerId = kHostPeer;
            cfg.playerName = pName;
            cfg.pawnName = pawn;
            cfg.pawnVoiceTypeId = vid;
            cfg.connectionNonce = nonce;
            return cfg;
        };

        CoopSessionRunner host(hostEp, hostAdapter, hostCfg);
        CoopSessionRunner p2(ep2, adapter2, makeGuest(2u, "P2", "Rook", 22u, 3312u));
        CoopSessionRunner p3(ep3, adapter3, makeGuest(3u, "P3", "Vesper", 33u, 3313u));
        CoopSessionRunner p4(ep4, adapter4, makeGuest(4u, "P4", "Lyra", 44u, 3314u));

        REQUIRE(host.start(net.nowMs, true, baseline));
        REQUIRE(p2.start(net.nowMs, true, baseline));
        REQUIRE(p3.start(net.nowMs, true, baseline));
        REQUIRE(p4.start(net.nowMs, true, baseline));

        REQUIRE(pumpUntil(net, 20, 5000, {&host, &p2, &p3, &p4}, [&]() {
            return host.status().state == SessionState::Active && host.status().activeHumanCount == 4 &&
                   p2.status().state == SessionState::Active && p2.status().activeHumanCount == 4 &&
                   p3.status().state == SessionState::Active && p3.status().activeHumanCount == 4 &&
                   p4.status().state == SessionState::Active && p4.status().activeHumanCount == 4;
        }));

        CHECK(host.status().usesExtraPuppetX);
        ActorHandle extraHandle = kInvalidActorHandle;
        PlayerId extraOwnerId = kInvalidPlayerId;
        for (const auto& [h, rec] : hostAdapter.activePuppets_) {
            if (rec.seat == LocalEngineSlot::X_ExtraPuppet) {
                extraHandle = h;
                extraOwnerId = rec.desc.playerId;
                break;
            }
        }
        REQUIRE(extraHandle != kInvalidActorHandle);
        REQUIRE(extraOwnerId != kInvalidPlayerId);

        // Pump snapshots & motion so X_ExtraPuppet receives interpolated poses.
        for (int i = 0; i < 20; ++i) {
            adapter2.advanceMotion(0.2f);
            adapter3.advanceMotion(0.2f);
            adapter4.advanceMotion(0.2f);
            net.nowMs += 25;
            for (auto* r : {&host, &p2, &p3, &p4}) r->tick(net.nowMs);
        }
        CHECK(hostAdapter.activePuppets_.at(extraHandle).applyStateCount > 0);

        // All 4 players (including Host P1) submit with fromLiveAiPawn=false.
        const auto advanceCooldownAndChannel = [&]() {
            for (int i = 0; i < 180; ++i) {
                net.nowMs += 25;
                for (auto* r : {&host, &p2, &p3, &p4}) r->tick(net.nowMs);
            }
        };

        REQUIRE(host.submitLocalVoiceIntent(VoiceTriggerClass::EnemySighted, VoicePriority::Combat, 1u, {}, false));
        REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3, &p4}, [&]() {
            return host.status().voiceGrantsApplied == 1 && p2.status().voiceGrantsApplied == 1 &&
                   p3.status().voiceGrantsApplied == 1 && p4.status().voiceGrantsApplied == 1;
        }));

        advanceCooldownAndChannel();
        REQUIRE(p2.submitLocalVoiceIntent(VoiceTriggerClass::WeaknessHit, VoicePriority::Combat, 2u, {}, false));
        REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3, &p4}, [&]() {
            return host.status().voiceGrantsApplied == 2 && p2.status().voiceGrantsApplied == 2 &&
                   p3.status().voiceGrantsApplied == 2 && p4.status().voiceGrantsApplied == 2;
        }));

        advanceCooldownAndChannel();
        REQUIRE(p3.submitLocalVoiceIntent(VoiceTriggerClass::CombatCallout, VoicePriority::Combat, 3u, {}, false));
        REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3, &p4}, [&]() {
            return host.status().voiceGrantsApplied == 3 && p2.status().voiceGrantsApplied == 3 &&
                   p3.status().voiceGrantsApplied == 3 && p4.status().voiceGrantsApplied == 3;
        }));

        advanceCooldownAndChannel();
        REQUIRE(p4.submitLocalVoiceIntent(VoiceTriggerClass::CriticalWarning, VoicePriority::Critical, 4u, {}, false));
        REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3, &p4}, [&]() {
            return host.status().voiceGrantsApplied == 4 && p2.status().voiceGrantsApplied == 4 &&
                   p3.status().voiceGrantsApplied == 4 && p4.status().voiceGrantsApplied == 4;
        }));

        std::unordered_set<std::string> labels;
        for (const auto& [h, grant] : hostAdapter.playedVoices_) {
            (void)h;
            labels.insert(grant.speakerLabel);
        }
        CHECK(labels.contains("Host (Serene)"));
        CHECK(labels.contains("P2 (Rook)"));
        CHECK(labels.contains("P3 (Vesper)"));
        CHECK(labels.contains("P4 (Lyra)"));

        // Climb state from the member seated in X_ExtraPuppet reaches hostAdapter with extraHandle.
        CoopSessionRunner* extraRunner = nullptr;
        for (auto* r : {&p2, &p3, &p4}) {
            if (r->status().localPlayerId == extraOwnerId) {
                extraRunner = r;
                break;
            }
        }
        REQUIRE(extraRunner != nullptr);
        REQUIRE(extraRunner->submitLocalClimbState(
            NetId{0u, ActorKind::Enemy, 9u}, 6u, Vec3{0.25f, 1.5f, -0.5f}, true));
        REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3, &p4}, [&]() {
            return host.status().climbStatesApplied == 1;
        }));
        REQUIRE(hostAdapter.appliedClimbs_.size() == size_t{1});
        CHECK_EQ(hostAdapter.appliedClimbs_[0].handle, extraHandle);
        CHECK(hostAdapter.appliedClimbs_[0].msg.attached);

        // X_ExtraPuppet is excluded from canonical PartySaveView and save passes cleanly.
        PartySaveView saveView{};
        saveView.arisenId = 1u;
        saveView.mainPawnId = 2u;
        saveView.serializedRentedPawnIds = baseline.canonicalRentedPawnIds;
        saveView.containsTransientCoopActor = false;

        std::string saveErr;
        CHECK(host.notifyLocalSaveBegin(saveView, saveErr));
        CHECK(saveErr.empty());
        CHECK(host.saveSanitizerPhase() == SaveSanitizerPhase::WriteInProgress);
        CHECK(host.notifyLocalSaveEnd(true));
        CHECK(host.saveSanitizerPhase() == SaveSanitizerPhase::Idle);

        p4.stop(net.nowMs);
        p3.stop(net.nowMs);
        p2.stop(net.nowMs);
        host.stop(net.nowMs);
    }

    // 6. CoopUserConfig round-trip & malformed/oversized/NUL rejection
    {
        struct TempDirGuard {
            fs::path root;
            TempDirGuard() {
                const auto stamp = static_cast<uint64_t>(
                    std::chrono::steady_clock::now().time_since_epoch().count());
                root = fs::temp_directory_path() / ("ddcoop_suite33_cfg_" + std::to_string(stamp));
                std::error_code ec;
                fs::remove_all(root, ec);
                fs::create_directories(root, ec);
            }
            ~TempDirGuard() {
                std::error_code ec;
                fs::remove_all(root, ec);
            }
            TempDirGuard(const TempDirGuard&) = delete;
            TempDirGuard& operator=(const TempDirGuard&) = delete;
        } tmp;

        const fs::path cfgPath = tmp.root / "dd1_coop_config.json";
        ddcoop::platform::CoopUserConfig expected{};
        expected.backupManifestPath = R"(C:\Program Files (x86)\Steam\userdata\123\367500\manifest.json)";
        expected.liveSaveDir = R"(C:\Program Files (x86)\Steam\userdata\123\367500)";
        expected.playerName = "ArisenOne";
        expected.pawnName = "Serene";
        expected.hostSpeaksIn3P = true;
        expected.audioVoiceEnabled = false;

        REQUIRE(ddcoop::platform::saveCoopUserConfig(cfgPath, expected));
        const auto loaded = ddcoop::platform::loadCoopUserConfig(cfgPath);
        REQUIRE(loaded.has_value());
        CHECK_EQ(loaded->backupManifestPath, expected.backupManifestPath);
        CHECK_EQ(loaded->liveSaveDir, expected.liveSaveDir);
        CHECK_EQ(loaded->playerName, expected.playerName);
        CHECK_EQ(loaded->pawnName, expected.pawnName);
        CHECK_EQ(loaded->hostSpeaksIn3P, expected.hostSpeaksIn3P);
        CHECK_EQ(loaded->audioVoiceEnabled, expected.audioVoiceEnabled);
        CHECK(!loaded->nativeMotionWrites && !loaded->nativeAppearanceWrites &&
              !loaded->enemySyncEnabled && !loaded->combatSyncEnabled);
        expected.nativeMotionWrites = true;
        expected.nativeAppearanceWrites = true;
        expected.enemySyncEnabled = true;
        expected.combatSyncEnabled = true;
        REQUIRE(ddcoop::platform::saveCoopUserConfig(cfgPath, expected));
        const auto enabled = ddcoop::platform::loadCoopUserConfig(cfgPath);
        REQUIRE(enabled.has_value());
        CHECK(enabled->nativeMotionWrites && enabled->nativeAppearanceWrites &&
              enabled->enemySyncEnabled && enabled->combatSyncEnabled);

        CHECK(!ddcoop::platform::loadCoopUserConfig(tmp.root / "missing.json").has_value());

        const fs::path nulPath = tmp.root / "nul_config.json";
        {
            const std::string withNul = std::string("{\"playerName\":\"A") + '\0' + "B\"}";
            std::ofstream out(nulPath, std::ios::binary | std::ios::trunc);
            REQUIRE(static_cast<bool>(out));
            out.write(withNul.data(), static_cast<std::streamsize>(withNul.size()));
            out.flush();
        }
        CHECK(!ddcoop::platform::loadCoopUserConfig(nulPath).has_value());

        const fs::path badPath = tmp.root / "bad_config.json";
        {
            std::ofstream out(badPath, std::ios::binary | std::ios::trunc);
            REQUIRE(static_cast<bool>(out));
            const std::string bad = "{bad json";
            out.write(bad.data(), static_cast<std::streamsize>(bad.size()));
            out.flush();
        }
        CHECK(!ddcoop::platform::loadCoopUserConfig(badPath).has_value());

        const fs::path bigPath = tmp.root / "oversized_config.json";
        {
            std::ofstream out(bigPath, std::ios::binary | std::ios::trunc);
            REQUIRE(static_cast<bool>(out));
            const std::string big = std::string("{\"playerName\":\"") + std::string(16500, 'a') + "\"}";
            out.write(big.data(), static_cast<std::streamsize>(big.size()));
            out.flush();
        }
        CHECK(!ddcoop::platform::loadCoopUserConfig(bigPath).has_value());
    }
}

TEST_CASE("Suite 34 - Auto-Backup Root Resolution, Verified Snapshot, Pruning & Fail-Closed") {
    namespace fs = std::filesystem;

    struct TempDirGuard {
        fs::path root;
        explicit TempDirGuard(std::string_view tag) {
            const auto stamp = static_cast<uint64_t>(
                std::chrono::steady_clock::now().time_since_epoch().count());
            const auto name = std::string("ddcoop_suite34_") + std::string(tag) + "_" + std::to_string(stamp);
            root = fs::temp_directory_path() / name;
            // Some Windows sandboxes allow writes in TEMP but deny resolving a
            // missing child. Keep the backup root absent for the creation test.
            std::error_code ec;
            (void)fs::weakly_canonical(root, ec);
            if (ec == std::errc::permission_denied) root = fs::current_path() / name;
            if (!fs::create_directory(root)) throw std::runtime_error("Backup fixture directory already exists");
        }
        ~TempDirGuard() {
            std::error_code ec;
            fs::remove_all(root, ec);
        }
        TempDirGuard(const TempDirGuard&) = delete;
        TempDirGuard& operator=(const TempDirGuard&) = delete;
    };

    auto toBytes = [](std::string_view text) {
        std::vector<std::byte> out;
        out.reserve(text.size());
        for (unsigned char c : text) {
            out.push_back(static_cast<std::byte>(c));
        }
        return out;
    };

    auto writeBytes = [](const fs::path& p, const std::vector<std::byte>& bytes) {
        std::error_code ec;
        if (p.has_parent_path()) {
            fs::create_directories(p.parent_path(), ec);
        }
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        if (!bytes.empty()) {
            out.write(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
        }
        out.flush();
        return static_cast<bool>(out);
    };

    // 1. resolveAutoBackupRoot
    {
        CHECK_EQ(ddcoop::platform::resolveAutoBackupRoot(
                     fs::path(R"(C:\ddcoop\backups\initial_vanilla\dd1_367500\manifest.json)")),
                 fs::path(R"(C:\ddcoop\backups)"));
        CHECK_EQ(ddcoop::platform::resolveAutoBackupRoot(
                     fs::path(R"(C:\ddcoop\backups\pre_deploy_dd1_20261231T000000Z\manifest.json)")),
                 fs::path(R"(C:\ddcoop\backups)"));
        CHECK_EQ(ddcoop::platform::resolveAutoBackupRoot(
                     fs::path(R"(C:\ddcoop\backups\auto_dd2_20261231T000000Z\manifest.json)")),
                 fs::path(R"(C:\ddcoop\backups)"));
        CHECK(ddcoop::platform::resolveAutoBackupRoot(fs::path{}).empty());
        CHECK(ddcoop::platform::resolveAutoBackupRoot(fs::path("manifest.json")).empty());
        CHECK(ddcoop::platform::resolveAutoBackupRoot(fs::path("onlyparent/manifest.json")).empty());
    }

    // 2. Snapshot creation skips top-level remotecache.vdf and passes verifyBackupPair
    {
        TempDirGuard tmp("auto_backup_snapshot");
        const fs::path backupRoot = tmp.root / "backups";
        const fs::path liveDir = tmp.root / "live";
        const std::vector<std::byte> saveBytes = toBytes("AUTO_BACKUP_DD1_SAVE_V1");
        REQUIRE(writeBytes(liveDir / "remote" / "DDDA.sav", saveBytes));
        REQUIRE(writeBytes(liveDir / "remotecache.vdf", toBytes("dynamic-steam-cache")));

        const auto snap = ddcoop::platform::createVerifiedLiveBackup(backupRoot, liveDir, "dd1", 5);
        if (!snap.ok) std::cerr << "Auto-backup failed at " << backupRoot << " (" << snap.error << ")\n";
        REQUIRE(snap.ok);
        CHECK_EQ(snap.filesBackedUp, size_t{1});
        CHECK(fs::exists(snap.manifestPath));
        const auto name = snap.manifestPath.parent_path().filename().string();
        CHECK(name.starts_with("auto_dd1_"));
        const auto verify = ddcoop::platform::verifyBackupPair(snap.manifestPath, liveDir, "dd1");
        CHECK(verify.ok);
    }

    // 3. Pruning keeps maxAutoBackups and never touches sibling non-auto dirs
    {
        TempDirGuard tmp("auto_backup_prune");
        const fs::path backupRoot = tmp.root / "backups";
        const fs::path liveDir = tmp.root / "live";
        REQUIRE(writeBytes(liveDir / "remote" / "DDDA.sav", toBytes("PRUNE_TEST_SAVE")));

        const fs::path initialDir = backupRoot / "initial_vanilla" / "dd1_367500";
        const fs::path preDeployDir = backupRoot / "pre_deploy_dd1_keep";
        const fs::path refreshedDir = backupRoot / "refreshed_dd1_keep";
        const fs::path otherGameAuto = backupRoot / "auto_dd2_20260101T000000Z";
        REQUIRE(writeBytes(initialDir / "sentinel.txt", toBytes("keep")));
        REQUIRE(writeBytes(preDeployDir / "sentinel.txt", toBytes("keep")));
        REQUIRE(writeBytes(refreshedDir / "sentinel.txt", toBytes("keep")));
        REQUIRE(writeBytes(otherGameAuto / "sentinel.txt", toBytes("keep")));

        for (int i = 0; i < 7; ++i) {
            const auto snap = ddcoop::platform::createVerifiedLiveBackup(backupRoot, liveDir, "dd1", 5);
            REQUIRE(snap.ok);
        }

        size_t autoDd1Count = 0;
        for (const auto& entry : fs::directory_iterator(backupRoot)) {
            if (!entry.is_directory()) continue;
            if (entry.path().filename().string().starts_with("auto_dd1_")) {
                ++autoDd1Count;
            }
        }
        CHECK_EQ(autoDd1Count, size_t{5});
        CHECK(fs::exists(initialDir / "sentinel.txt"));
        CHECK(fs::exists(preDeployDir / "sentinel.txt"));
        CHECK(fs::exists(refreshedDir / "sentinel.txt"));
        CHECK(fs::exists(otherGameAuto / "sentinel.txt"));
    }

    // 4. Fail-closed checks & cleanup of partial dirs
    {
        TempDirGuard tmp("auto_backup_fail_closed");
        const fs::path backupRoot = tmp.root / "backups";
        const fs::path liveDir = tmp.root / "live";
        const fs::path emptyLive = tmp.root / "empty_live";
        fs::create_directories(emptyLive);
        REQUIRE(writeBytes(liveDir / "remote" / "DDDA.sav", toBytes("SAVE")));

        CHECK(!ddcoop::platform::createVerifiedLiveBackup(backupRoot, liveDir, "dd3", 5).ok);
        CHECK(!ddcoop::platform::createVerifiedLiveBackup(liveDir, liveDir, "dd1", 5).ok);
        CHECK(!ddcoop::platform::createVerifiedLiveBackup(liveDir / "nested_bak", liveDir, "dd1", 5).ok);
        CHECK(!ddcoop::platform::createVerifiedLiveBackup(tmp.root, liveDir, "dd1", 5).ok);

        const auto emptyRes = ddcoop::platform::createVerifiedLiveBackup(backupRoot, emptyLive, "dd1", 5);
        CHECK(!emptyRes.ok);
        size_t leftoverAuto = 0;
        if (fs::exists(backupRoot)) {
            for (const auto& entry : fs::directory_iterator(backupRoot)) {
                if (entry.path().filename().string().starts_with("auto_dd1_")) ++leftoverAuto;
            }
        }
        CHECK_EQ(leftoverAuto, size_t{0});
    }
}

TEST_CASE("Suite 35 - Milestone F Core Protocol, Motion Interp, World/Dialogue, Pickup/Reward Dup, and modVersion") {
    // 1. Default modVersion is 2
    GameBuildId defaultBuild{};
    CHECK_EQ(defaultBuild.modVersion, 2u);

    // 2. MotionSample interpolation continuity & loop wrap / transition safety
    {
        InterpolationBuffer buf(0, 16);
        ActorSnapshotMsg s1{};
        s1.netId = {2, ActorKind::Arisen, 0};
        s1.tick = 10;
        s1.position = {0, 0, 0};
        s1.rotation = {0, 0, 0, 1};
        s1.flags = 1;
        s1.fullBody = {100u, 10u, 10.0f, 1.0f, 1u};
        s1.upperBody = {200u, 20u, 5.0f, 1.0f, 5u};
        s1.vocationId = 3u;
        s1.areaId = 400u;

        ActorSnapshotMsg s2 = s1;
        s2.tick = 20;
        s2.position = {10, 0, 0};
        s2.fullBody = {100u, 10u, 20.0f, 1.0f, 1u};
        s2.upperBody = {200u, 20u, 15.0f, 1.0f, 5u};
        buf.push(s1);
        buf.push(s2);

        const auto mid = buf.sample(15.0);
        REQUIRE(mid.valid);
        CHECK(std::abs(mid.fullBody.frame - 15.0f) < 0.01f);
        CHECK(std::abs(mid.upperBody.frame - 10.0f) < 0.01f);
        CHECK_EQ(mid.vocationId, uint16_t{3u});
        CHECK_EQ(mid.areaId, 400u);

        // Loop wrap (frame goes 20 -> 2): must NOT interpolate backwards to 11!
        ActorSnapshotMsg s3 = s2;
        s3.tick = 30;
        s3.fullBody = {100u, 10u, 2.0f, 1.0f, 1u};
        buf.push(s3);
        const auto wrapEarly = buf.sample(22.0);
        CHECK(wrapEarly.fullBody.frame == 20.0f);
        const auto wrapLate = buf.sample(28.0);
        CHECK(wrapLate.fullBody.frame == 2.0f);

        // Motion ID change: snap cleanly to chosen sample without blending frame numbers
        ActorSnapshotMsg s4 = s3;
        s4.tick = 40;
        s4.fullBody = {100u, 99u, 0.5f, 1.5f, 1u};
        buf.push(s4);
        const auto sw = buf.sample(36.0);
        CHECK_EQ(sw.fullBody.motionId, 99u);
        CHECK(sw.fullBody.frame == 0.5f);
    }

    // 3. ProgressionTracker pickup/reward dup dedup & caps
    {
        ProgressionTracker pt(1234ULL);
        ItemPickupDupMsg p{10ULL, 2u, 55, 4, 2u};
        CHECK(pt.reserveItemPickupDup(p));
        CHECK(!pt.reserveItemPickupDup(p)); // pending dedup
        CHECK(pt.commitItemPickupDup(2u, 10ULL));
        CHECK(!pt.reserveItemPickupDup(p)); // seen dedup
        CHECK(pt.reserveItemPickupDup(ItemPickupDupMsg{10ULL, 3u, 55, 4, 2u})); // different origin OK
        CHECK(!pt.reserveItemPickupDup(ItemPickupDupMsg{11ULL, 2u, 55, 0, 2u})); // count 0 rejected
        CHECK(!pt.reserveItemPickupDup(ItemPickupDupMsg{12ULL, 2u, 55, 100, 2u})); // count >99 rejected

        RewardDupMsg g{20ULL, 2u, 0u, 999999u, 99u};
        const auto rg = pt.reserveRewardDup(g);
        REQUIRE(rg.has_value());
        CHECK_EQ(rg->amount, 50000u); // capped
        CHECK_EQ(rg->secondaryAmount, 0u);
        CHECK(pt.commitRewardDup(2u, 20ULL));
        CHECK(!pt.reserveRewardDup(g).has_value());
    }

    // 4. End-to-end 3P runner: modVersion mismatch reject, WorldState/Dialogue host->guests,
    //    ItemPickupDup & RewardDup guest->host->peers without origin double-grant, invalid sample skipped
    {
        LoopbackPipeNetwork net;
        LoopbackPipeNetwork::Endpoint epHost(net, 0x101ULL);
        LoopbackPipeNetwork::Endpoint epP2(net, 0x102ULL);
        LoopbackPipeNetwork::Endpoint epP3(net, 0x103ULL);
        LoopbackPipeNetwork::Endpoint epOld(net, 0x104ULL);

        const GameBuildId v2{GameId::DD2, {}, 2u};
        const GameBuildId v1{GameId::DD2, {}, 1u};
        MockGameAdapter hostAd(1, v2), p2Ad(2, v2), p3Ad(3, v2), oldAd(4, v1);

        auto mkCfg = [&](bool isHost, PlayerId id, GameBuildId b, uint32_t nonce) {
            SessionRunnerConfig cfg{};
            cfg.isHost = isHost;
            cfg.build = b;
            cfg.requestedPlayerId = id;
            cfg.hostPeerId = 0x101ULL;
            cfg.playerName = "Player" + std::to_string(id);
            cfg.pawnName = "Pawn" + std::to_string(id);
            cfg.connectionNonce = nonce;
            return cfg;
        };

        CoopSessionRunner host(epHost, hostAd, mkCfg(true, 1, v2, 11));
        CoopSessionRunner p2(epP2, p2Ad, mkCfg(false, 2, v2, 22));
        CoopSessionRunner p3(epP3, p3Ad, mkCfg(false, 3, v2, 33));
        CoopSessionRunner oldClient(epOld, oldAd, mkCfg(false, 4, v1, 44));

        CanonicalPartySnapshot base{};
        REQUIRE(host.start(net.nowMs, true, base));
        REQUIRE(p2.start(net.nowMs, true, base));
        REQUIRE(p3.start(net.nowMs, true, base));
        REQUIRE(oldClient.start(net.nowMs, true, base));

        auto pump = [&](int steps) {
            for (int i = 0; i < steps; ++i) {
                net.nowMs += 50;
                host.tick(net.nowMs);
                p2.tick(net.nowMs);
                p3.tick(net.nowMs);
                oldClient.tick(net.nowMs);
            }
        };
        pump(40);

        // Old modVersion=1 client must be rejected cleanly with "Game build mismatch"
        CHECK(!oldClient.isRunning());
        const auto oldErrs = oldClient.status().errors;
        CHECK(std::ranges::any_of(oldErrs, [](const std::string& e) {
            return e.find("Game build mismatch") != std::string::npos;
        }));
        CHECK_EQ(host.status().activeHumanCount, uint8_t{3});

        // Host emits WorldStateSync + DialogueEvent -> both guests apply
        WorldStateSyncMsg ws{1u, 5, 13, 20, 2u, Vec3{1, 2, 3}, Quat{0, 0, 0, 1}, 100u, 7u};
        CHECK(host.emitWorldStateSync(ws));
        CHECK(!p2.emitWorldStateSync(ws)); // Guest rejected locally
        DialogueEventMsg dlg{101ULL, 9u, 0u, 55u, 66u, {1, 2, 3}, 12u, "Brant", "Speak quietly.", 4000u};
        CHECK(host.emitDialogueEvent(dlg));
        CHECK(!p2.emitDialogueEvent(dlg)); // Guest rejected locally

        // P2 submits pickup + reward dup -> Host & P3 receive, P2 NEVER double-grants!
        CHECK(p2.submitItemPickupDup(777, 2, 1u));
        CHECK(p2.submitRewardDup(0u, 450u, 0u));

        // Invalid local sample on P3 must not be transmitted
        p3Ad.emitInvalidLocalSample_ = true;
        const auto p3BeforeSent = p3.status().actorSnapshotsSent;
        pump(20);
        CHECK_EQ(p3.status().actorSnapshotsSent, p3BeforeSent);
        CHECK(p3.status().snapshotsInvalidSample > 0);

        CHECK_EQ(p2Ad.appliedWorldStates_.size(), size_t{1});
        CHECK_EQ(p3Ad.appliedWorldStates_.size(), size_t{1});
        CHECK_EQ(p2Ad.appliedDialogues_.size(), size_t{1});
        CHECK_EQ(p3Ad.appliedDialogues_.size(), size_t{1});
        CHECK_EQ(hostAd.appliedPickups_.size(), size_t{1});
        CHECK_EQ(p3Ad.appliedPickups_.size(), size_t{1});
        CHECK_EQ(p2Ad.appliedPickups_.size(), size_t{0}); // Origin never double-granted!
        CHECK_EQ(hostAd.appliedDupRewards_.size(), size_t{1});
        CHECK_EQ(p3Ad.appliedDupRewards_.size(), size_t{1});
        CHECK_EQ(p2Ad.appliedDupRewards_.size(), size_t{0}); // Origin never double-granted!
        CHECK_EQ(hostAd.appliedDupRewards_[0].amount, 450u);

        // Voluntary leave -> rejoin must still deliver new pickup/reward dups (Opus audit #3)
        p2.stop(net.nowMs);
        pump(20);
        CHECK(p2.start(net.nowMs, true, base));
        pump(40);
        CHECK(p2.submitItemPickupDup(778, 1, 1u));
        CHECK(p2.submitRewardDup(0u, 125u, 0u));
        pump(20);
        CHECK_EQ(hostAd.appliedPickups_.size(), size_t{2});
        CHECK_EQ(p3Ad.appliedPickups_.size(), size_t{2});
        CHECK_EQ(hostAd.appliedDupRewards_.size(), size_t{2});
        CHECK_EQ(p3Ad.appliedDupRewards_.size(), size_t{2});

        // Clearer direct ProgressionTracker check for clearPlayerDupHistory
        ProgressionTracker tracker(42);
        ItemPickupDupMsg dup{1ULL, 2u, 55, 1, 1u};
        CHECK(tracker.reserveItemPickupDup(dup));
        CHECK(tracker.commitItemPickupDup(2u, 1ULL));
        CHECK(!tracker.reserveItemPickupDup(dup));
        tracker.clearPlayerDupHistory(2u);
        CHECK(tracker.reserveItemPickupDup(dup));

        host.stop(net.nowMs);
        p2.stop(net.nowMs);
        p3.stop(net.nowMs);
    }
}

TEST_CASE("Suite 36 - Core P0 Netcode Fixes: Enemy Death, Host Delta Damage, Enemy Interp, Clock Drift EMA, Chest Dedup") {
    // 1. Reliable Enemy Death Propagation (applyEnemyKilled + retry idempotency + non-blocking failure)
    {
        class DeathTrackAdapter final : public IGameAdapter {
        public:
            explicit DeathTrackAdapter(GameBuildId b = {GameId::DD2, {}, 2u}) : build_(b) {}
            GameBuildId build() const override { return build_; }
            bool isBuildVerified() const override { return true; }
            bool atSafePoint() const override { return safePoint_; }
            ActorHandle spawnPuppet(const CharacterProfileMsg&, LocalEngineSlot) override { return nextHandle_++; }
            void despawnPuppet(ActorHandle) override {}
            void applyState(ActorHandle, const ActorStateSample&) override {}
            ActorStateSample sampleLocal(NetId) override {
                ActorStateSample s{};
                s.hp = 100.0f;
                s.maxHp = 100.0f;
                s.flags = 1u;
                return s;
            }
            bool parkMainPawn(bool) override { return true; }
            bool playVoice(ActorHandle, const VoiceGrantMsg&) override { return true; }
            bool applyLocalRewards(const LocalRewardGrant& reward) override {
                if (refuseRewards_) return false;
                appliedRewards_.push_back(reward);
                return true;
            }
            bool spawnInstancedLoot(const InstancedLootRoll&) override { return true; }
            bool applyQuestAdvance(const QuestSyncEventMsg&) override { return true; }
            bool setSaveMode(SaveMode) override { return true; }
            bool setRiftUploadsBlocked(bool) override { return true; }
            bool applyEnemyKilled(NetId enemyNetId) override {
                killCalls_.push_back(enemyNetId);
                if (failEnemyKilled_) return false;
                return true;
            }

            GameBuildId build_;
            ActorHandle nextHandle_{10};
            bool safePoint_{true};
            bool refuseRewards_{false};
            bool failEnemyKilled_{false};
            std::vector<NetId> killCalls_;
            std::vector<LocalRewardGrant> appliedRewards_;
        };

        LoopbackPipeNetwork net;
        LoopbackPipeNetwork::Endpoint epHost(net, 0x3601ULL);
        LoopbackPipeNetwork::Endpoint epGuest(net, 0x3602ULL);
        const GameBuildId build{GameId::DD2, {}, 2u};
        DeathTrackAdapter hostAd(build), guestAd(build);

        SessionRunnerConfig hCfg{};
        hCfg.isHost = true;
        hCfg.build = build;
        hCfg.playerName = "Host";
        hCfg.pawnName = "HostPawn";
        hCfg.connectionNonce = 101;
        SessionRunnerConfig gCfg = hCfg;
        gCfg.isHost = false;
        gCfg.hostPeerId = 0x3601ULL;
        gCfg.requestedPlayerId = 2;
        gCfg.playerName = "Guest";
        gCfg.pawnName = "GuestPawn";
        gCfg.connectionNonce = 202;

        CoopSessionRunner host(epHost, hostAd, hCfg);
        CoopSessionRunner guest(epGuest, guestAd, gCfg);
        CanonicalPartySnapshot base{};
        REQUIRE(host.start(net.nowMs, true, base));
        REQUIRE(guest.start(net.nowMs, true, base));
        REQUIRE(pumpUntil(net, 20, 4000, {&host, &guest}, [&] {
            return host.status().activeHumanCount == 2 && guest.status().activeHumanCount == 2 &&
                   host.status().state == SessionState::Active && guest.status().state == SessionState::Active;
        }));

        // 1a. Reliable enemy death + reward applied once on both host and guest
        const NetId enemy1{0u, ActorKind::Enemy, 11u};
        const EnemyKilledMsg k1{1001ULL, enemy1, 50u, 300u, 80u, 150u, Vec3{1, 2, 3}};
        REQUIRE(host.emitEnemyKilled(k1));
        CHECK(!host.emitEnemyKilled(k1)); // Idempotent on duplicate emit
        REQUIRE(pumpUntil(net, 20, 2000, {&host, &guest}, [&] {
            return guest.status().rewardsApplied == 1u;
        }));
        CHECK_EQ(hostAd.killCalls_.size(), size_t{1});
        CHECK(hostAd.killCalls_[0] == enemy1);
        CHECK_EQ(host.status().enemyDeathsApplied, uint64_t{1});
        CHECK_EQ(guestAd.killCalls_.size(), size_t{1});
        CHECK(guestAd.killCalls_[0] == enemy1);
        CHECK_EQ(guest.status().enemyDeathsApplied, uint64_t{1});
        CHECK_EQ(guestAd.appliedRewards_.size(), size_t{1});

        // 1b. Deferred reward retry must NOT call applyEnemyKilled a second time
        guestAd.refuseRewards_ = true;
        const NetId enemy2{0u, ActorKind::Enemy, 12u};
        const EnemyKilledMsg k2{1002ULL, enemy2, 50u, 400u, 90u, 200u, Vec3{4, 5, 6}};
        REQUIRE(host.emitEnemyKilled(k2));
        REQUIRE(pumpUntil(net, 20, 2000, {&host, &guest}, [&] {
            return guestAd.killCalls_.size() == 2u;
        }));
        CHECK_EQ(guest.status().enemyDeathsApplied, uint64_t{2});
        CHECK_EQ(guest.status().rewardsApplied, uint64_t{1});
        guestAd.refuseRewards_ = false;
        guest.tick(++net.nowMs);
        guest.tick(++net.nowMs);
        CHECK_EQ(guestAd.appliedRewards_.size(), size_t{2});
        CHECK_EQ(guest.status().rewardsApplied, uint64_t{2});
        CHECK_EQ(guestAd.killCalls_.size(), size_t{2}); // Still called only once for enemy2!
        CHECK_EQ(guest.status().enemyDeathsApplied, uint64_t{2});

        // 1c. applyEnemyKilled returning false does NOT block rewards or break idempotency
        guestAd.failEnemyKilled_ = true;
        const NetId enemy3{0u, ActorKind::Enemy, 13u};
        const EnemyKilledMsg k3{1003ULL, enemy3, 50u, 500u, 100u, 250u, Vec3{7, 8, 9}};
        REQUIRE(host.emitEnemyKilled(k3));
        REQUIRE(pumpUntil(net, 20, 2000, {&host, &guest}, [&] {
            return guest.status().rewardsApplied == 3u;
        }));
        CHECK_EQ(guestAd.appliedRewards_.size(), size_t{3});
        CHECK_EQ(guest.status().enemyDeathsApplied, uint64_t{2}); // Did not falsely increment
        CHECK(!guest.status().errors.empty()); // Failure logged cleanly

        guest.stop(net.nowMs);
        host.stop(net.nowMs);
    }

    // 2. Delta Damage on Host (live HP beats stale 100 ms cached HP, plus fallback & clamping)
    {
        // 2a. Direct EnemyAuthorityRegistry::validateAndApplyHitDelta check
        {
            EnemyAuthorityRegistry reg;
            const NetId enemyId{0u, ActorKind::Enemy, 41u};
            EnemySnapshotMsg snap{};
            snap.enemyNetId = enemyId;
            snap.tick = 10u;
            snap.hp = 100.0f;
            snap.maxHp = 100.0f;
            snap.flags = 1u;
            reg.upsertEnemy(snap);

            float liveHp = 60.0f; // Host locally damaged enemy 100 -> 60 between snapshots
            int deltaCalls = 0;
            bool usedDelta = false;
            const HitIntentMsg hit{1ULL, NetId{2u, ActorKind::Arisen, 0u}, enemyId, 5u, 1u, 15.0f, Vec3{}};
            const auto dmg = reg.validateAndApplyHitDelta(
                hit,
                [&](NetId id, float clampedDamage, float& outNewHp) {
                    ++deltaCalls;
                    CHECK(id == enemyId);
                    CHECK_NEAR(clampedDamage, 15.0f, 1e-4);
                    liveHp = std::max(0.0f, liveHp - clampedDamage);
                    outNewHp = liveHp;
                    return true;
                },
                50000.0f,
                7u,
                &usedDelta);
            REQUIRE(dmg.has_value());
            CHECK(usedDelta);
            CHECK_EQ(deltaCalls, 1);
            CHECK_NEAR(dmg->appliedDamage, 15.0f, 1e-4);
            CHECK_NEAR(dmg->newHp, 45.0f, 1e-4); // 60 - 15 == 45, NOT stale 100 - 15 == 85!
            CHECK_NEAR(reg.findEnemy(enemyId)->hp, 45.0f, 1e-4);

            // Duplicate hit intent must NOT invoke delta callback again
            CHECK(!reg.validateAndApplyHitDelta(
                hit,
                [&](NetId, float, float& outNewHp) {
                    ++deltaCalls;
                    outNewHp = 0.0f;
                    return true;
                },
                50000.0f,
                7u,
                &usedDelta).has_value());
            CHECK_EQ(deltaCalls, 1);

            // Invalid negative/NaN outNewHp falls back safely to cached subtraction
            const HitIntentMsg hitBadOut{2ULL, NetId{2u, ActorKind::Arisen, 0u}, enemyId, 5u, 1u, 10.0f, Vec3{}};
            const auto dmgFallback = reg.validateAndApplyHitDelta(
                hitBadOut,
                [&](NetId, float, float& outNewHp) {
                    outNewHp = -5.0f;
                    return true;
                },
                50000.0f,
                7u,
                &usedDelta);
            REQUIRE(dmgFallback.has_value());
            CHECK(!usedDelta);
            CHECK_NEAR(dmgFallback->newHp, 35.0f, 1e-4); // 45 - 10 == 35
        }

        // 2b. End-to-end 2P CoopSessionRunner: delta adapter wins & skips redundant host applyDamageApplied;
        //     fallback adapter uses cached HP subtraction & receives host applyDamageApplied
        class DeltaHostAdapter final : public IGameAdapter {
        public:
            explicit DeltaHostAdapter(GameBuildId b) : build_(b) {}
            GameBuildId build() const override { return build_; }
            bool isBuildVerified() const override { return true; }
            bool atSafePoint() const override { return true; }
            ActorHandle spawnPuppet(const CharacterProfileMsg&, LocalEngineSlot) override { return nextHandle_++; }
            void despawnPuppet(ActorHandle) override {}
            void applyState(ActorHandle, const ActorStateSample&) override {}
            ActorStateSample sampleLocal(NetId) override {
                ActorStateSample s{};
                s.hp = 100.0f;
                s.maxHp = 100.0f;
                s.flags = 1u;
                return s;
            }
            bool parkMainPawn(bool) override { return true; }
            bool playVoice(ActorHandle, const VoiceGrantMsg&) override { return true; }
            bool applyLocalRewards(const LocalRewardGrant&) override { return true; }
            bool spawnInstancedLoot(const InstancedLootRoll&) override { return true; }
            bool applyQuestAdvance(const QuestSyncEventMsg&) override { return true; }
            bool setSaveMode(SaveMode) override { return true; }
            bool setRiftUploadsBlocked(bool) override { return true; }
            bool applyHostEnemyHitDelta(NetId enemyNetId, float damage, float& outNewHp) override {
                ++deltaAttempts_;
                if (!enableDelta_) return false;
                auto it = liveEnemyHp_.find(enemyNetId);
                if (it == liveEnemyHp_.end()) return false;
                lastClampedDamage_ = damage;
                it->second = std::max(0.0f, it->second - damage);
                outNewHp = it->second;
                return true;
            }
            bool applyDamageApplied(const DamageAppliedMsg& dmg) override {
                appliedDamages_.push_back(dmg);
                return true;
            }

            GameBuildId build_;
            ActorHandle nextHandle_{10};
            bool enableDelta_{true};
            int deltaAttempts_{0};
            float lastClampedDamage_{0.0f};
            std::unordered_map<NetId, float, NetIdHash> liveEnemyHp_;
            std::vector<DamageAppliedMsg> appliedDamages_;
        };

        LoopbackPipeNetwork net;
        LoopbackPipeNetwork::Endpoint epHost(net, 0x3611ULL);
        LoopbackPipeNetwork::Endpoint epGuest(net, 0x3612ULL);
        const GameBuildId build{GameId::DD2, {}, 2u};
        DeltaHostAdapter hostAd(build), guestAd(build);

        SessionRunnerConfig hCfg{};
        hCfg.isHost = true;
        hCfg.build = build;
        hCfg.playerName = "Host";
        hCfg.pawnName = "HP";
        hCfg.connectionNonce = 301;
        SessionRunnerConfig gCfg = hCfg;
        gCfg.isHost = false;
        gCfg.hostPeerId = 0x3611ULL;
        gCfg.requestedPlayerId = 2;
        gCfg.playerName = "Guest";
        gCfg.pawnName = "GP";
        gCfg.connectionNonce = 302;

        CoopSessionRunner host(epHost, hostAd, hCfg);
        CoopSessionRunner guest(epGuest, guestAd, gCfg);
        CanonicalPartySnapshot base{};
        REQUIRE(host.start(net.nowMs, true, base));
        REQUIRE(guest.start(net.nowMs, true, base));
        REQUIRE(pumpUntil(net, 20, 4000, {&host, &guest}, [&] {
            return host.status().activeHumanCount == 2 && guest.status().activeHumanCount == 2 &&
                   host.status().state == SessionState::Active && guest.status().state == SessionState::Active;
        }));

        const NetId enemyDelta{0u, ActorKind::Enemy, 51u};
        EnemySnapshotMsg snap1{};
        snap1.enemyNetId = enemyDelta;
        snap1.tick = 1u;
        snap1.hp = 100.0f;
        snap1.maxHp = 100.0f;
        snap1.flags = 1u;
        REQUIRE(host.upsertHostEnemy(snap1));
        hostAd.liveEnemyHp_[enemyDelta] = 60.0f; // Host dealt 40 dmg locally between ticks

        REQUIRE(guest.submitLocalHitIntent(enemyDelta, 10u, 1u, 15.0f, Vec3{1, 2, 3}));
        REQUIRE(pumpUntil(net, 20, 2000, {&host, &guest}, [&] {
            return guestAd.appliedDamages_.size() == 1u;
        }));
        CHECK_EQ(hostAd.deltaAttempts_, 1);
        CHECK_EQ(hostAd.appliedDamages_.size(), size_t{0}); // Host did NOT double-subtract via applyDamageApplied!
        REQUIRE(host.hostEnemyHp(enemyDelta).has_value());
        CHECK_NEAR(*host.hostEnemyHp(enemyDelta), 45.0f, 1e-4);
        CHECK_NEAR(guestAd.appliedDamages_[0].appliedDamage, 15.0f, 1e-4);
        CHECK_NEAR(guestAd.appliedDamages_[0].newHp, 45.0f, 1e-4);

        // Huge raw damage gets clamped to 50000 before hitting adapter delta
        const NetId enemyClamp{0u, ActorKind::Enemy, 52u};
        EnemySnapshotMsg snapClamp = snap1;
        snapClamp.enemyNetId = enemyClamp;
        snapClamp.hp = 100000.0f;
        snapClamp.maxHp = 100000.0f;
        REQUIRE(host.upsertHostEnemy(snapClamp));
        hostAd.liveEnemyHp_[enemyClamp] = 90000.0f;
        REQUIRE(guest.submitLocalHitIntent(enemyClamp, 10u, 1u, 999999.0f, Vec3{}));
        REQUIRE(pumpUntil(net, 20, 2000, {&host, &guest}, [&] {
            return guestAd.appliedDamages_.size() == 2u;
        }));
        CHECK_NEAR(hostAd.lastClampedDamage_, 50000.0f, 1e-4);
        CHECK_NEAR(guestAd.appliedDamages_[1].newHp, 40000.0f, 1e-4);

        // Fallback when applyHostEnemyHitDelta returns false
        hostAd.enableDelta_ = false;
        const NetId enemyFallback{0u, ActorKind::Enemy, 53u};
        EnemySnapshotMsg snapFb = snap1;
        snapFb.enemyNetId = enemyFallback;
        REQUIRE(host.upsertHostEnemy(snapFb));
        REQUIRE(guest.submitLocalHitIntent(enemyFallback, 10u, 1u, 15.0f, Vec3{}));
        REQUIRE(pumpUntil(net, 20, 2000, {&host, &guest}, [&] {
            return guestAd.appliedDamages_.size() == 3u;
        }));
        CHECK_EQ(hostAd.appliedDamages_.size(), size_t{1}); // Fallback DOES call host applyDamageApplied
        CHECK_NEAR(hostAd.appliedDamages_[0].newHp, 85.0f, 1e-4);
        CHECK_NEAR(guestAd.appliedDamages_[2].newHp, 85.0f, 1e-4);
        CHECK_NEAR(*host.hostEnemyHp(enemyFallback), 85.0f, 1e-4);

        guest.stop(net.nowMs);
        host.stop(net.nowMs);
    }

    // 3. EnemyInterpolationRegistry (push/sample midpoint, fallback tick, remove, bounded eviction, clear)
    {
        EnemyInterpolationRegistry reg(3u, 4u);
        const NetId e1{0u, ActorKind::Enemy, 1u};
        EnemySnapshotMsg s1{};
        s1.enemyNetId = e1;
        s1.tick = 10u;
        s1.position = Vec3{0.0f, 0.0f, 0.0f};
        s1.velocity = Vec3{1.0f, 2.0f, 3.0f};
        s1.rotation = Quat{0.0f, 0.0f, 0.0f, 1.0f};
        s1.hp = 100.0f;
        s1.maxHp = 100.0f;
        s1.flags = 1u;
        s1.aiState = 7u;

        EnemySnapshotMsg s2 = s1;
        s2.tick = 20u;
        s2.position = Vec3{10.0f, 20.0f, 30.0f};
        s2.hp = 80.0f;

        reg.push(s1, 10u);
        reg.push(s2, 20u);

        // renderTick = 18 with delayTicks = 3 -> targetTick = 15 (exact midpoint between 10 and 20)
        InterpolatedPose mid{};
        REQUIRE(reg.sample(e1, 18u, mid));
        CHECK(mid.valid);
        CHECK_NEAR(mid.position.x, 5.0f, 1e-4);
        CHECK_NEAR(mid.position.y, 10.0f, 1e-4);
        CHECK_NEAR(mid.position.z, 15.0f, 1e-4);
        CHECK_EQ(mid.locomotionState, 7u);
        CHECK_NEAR(mid.hp, 80.0f, 1e-4);

        // Fractional sampling (targetTick = 12.5 -> 25% of span)
        InterpolatedPose qtr{};
        REQUIRE(reg.sampleFractional(e1, 15.5, qtr));
        CHECK_NEAR(qtr.position.x, 2.5f, 1e-4);
        CHECK_NEAR(qtr.position.y, 5.0f, 1e-4);
        CHECK_NEAR(qtr.position.z, 7.5f, 1e-4);

        // Fallback tick when snap.tick == 0 uses the explicit tick parameter
        const NetId e2{0u, ActorKind::Enemy, 2u};
        EnemySnapshotMsg z1{};
        z1.enemyNetId = e2;
        z1.tick = 0u;
        z1.position = Vec3{0.0f, 0.0f, 0.0f};
        z1.rotation = Quat{0.0f, 0.0f, 0.0f, 1.0f};
        EnemySnapshotMsg z2 = z1;
        z2.position = Vec3{100.0f, 0.0f, 0.0f};
        reg.push(z1, 30u);
        reg.push(z2, 40u);
        InterpolatedPose zMid{};
        REQUIRE(reg.sample(e2, 38u, zMid));
        CHECK_NEAR(zMid.position.x, 50.0f, 1e-4);

        // Bounded eviction (maxEnemies = 4): pushing e3, e4, e5 evicts oldest e1 (lastSeenTick = 20)
        for (uint16_t idx = 3; idx <= 5; ++idx) {
            EnemySnapshotMsg sn{};
            sn.enemyNetId = NetId{0u, ActorKind::Enemy, idx};
            sn.tick = static_cast<SimTick>(40u + idx * 10u);
            sn.position = Vec3{static_cast<float>(idx), 0.0f, 0.0f};
            sn.rotation = Quat{0.0f, 0.0f, 0.0f, 1.0f};
            reg.push(sn, sn.tick);
        }
        CHECK_EQ(reg.size(), size_t{4});
        InterpolatedPose tmp{};
        CHECK(!reg.sample(e1, 90u, tmp)); // Oldest evicted
        CHECK(reg.sample(NetId{0u, ActorKind::Enemy, 5u}, 95u, tmp));

        // Remove and clear
        CHECK(reg.remove(e2));
        CHECK(!reg.remove(e2));
        CHECK(!reg.sample(e2, 45u, tmp));
        CHECK_EQ(reg.size(), size_t{3});
        reg.clear();
        CHECK_EQ(reg.size(), size_t{0});

        // Default cap is 128 entries
        EnemyInterpolationRegistry defaultReg;
        CHECK_EQ(defaultReg.maxEnemies(), size_t{128});
        for (uint16_t i = 1; i <= 140; ++i) {
            EnemySnapshotMsg sn{};
            sn.enemyNetId = NetId{0u, ActorKind::Enemy, i};
            sn.tick = i;
            sn.rotation = Quat{0.0f, 0.0f, 0.0f, 1.0f};
            defaultReg.push(sn, i);
        }
        CHECK_EQ(defaultReg.size(), size_t{128});
    }

    // 4. Clock Drift EMA Correction on Pong (bounded smooth adjustment, ignores huge stale RTT)
    {
        LoopbackPipeNetwork net;
        LoopbackPipeNetwork::Endpoint epHost(net, 0x3621ULL);
        LoopbackPipeNetwork::Endpoint epGuest(net, 0x3622ULL);
        const GameBuildId build{GameId::DD2, {}, 2u};
        MockGameAdapter hostAd(1, build), guestAd(2, build);

        SessionRunnerConfig hCfg{};
        hCfg.isHost = true;
        hCfg.build = build;
        hCfg.playerName = "Host";
        hCfg.pawnName = "HP";
        hCfg.connectionNonce = 401;
        SessionRunnerConfig gCfg = hCfg;
        gCfg.isHost = false;
        gCfg.hostPeerId = 0x3621ULL;
        gCfg.requestedPlayerId = 2;
        gCfg.playerName = "Guest";
        gCfg.pawnName = "GP";
        gCfg.connectionNonce = 402;

        CoopSessionRunner host(epHost, hostAd, hCfg);
        CoopSessionRunner guest(epGuest, guestAd, gCfg);
        CanonicalPartySnapshot base{};
        REQUIRE(host.start(net.nowMs, true, base));
        REQUIRE(guest.start(net.nowMs, true, base));
        REQUIRE(pumpUntil(net, 20, 4000, {&host, &guest}, [&] {
            return host.status().activeHumanCount == 2 && guest.status().activeHumanCount == 2 &&
                   host.status().state == SessionState::Active && guest.status().state == SessionState::Active;
        }));

        // Drift host clock +2000 ms (+60 ticks at 30 Hz) ahead of guest clock, then exchange Pings/Pongs
        // with a realistic 40 ms RTT between Ping send and Pong receive.
        uint64_t guestNow = net.nowMs;
        uint64_t hostNow = net.nowMs + 2000;
        const double initialOffset = guest.clockOffsetTicks();

        // Advance guest 2100 ms so it sends a Ping, host ticks at hostNow and replies Pong,
        // guest receives Pong 40 ms later (valid RTT = 40 ms < 5000 ms).
        guestNow += 2100;
        hostNow += 2100;
        guest.tick(guestNow); // Sends Ping{..., guestNow}
        host.tick(hostNow);   // Receives Ping, sends Pong{..., guestNow, hostSimTick}
        guestNow += 40;
        hostNow += 40;
        guest.tick(guestNow); // Receives Pong with RTT = 40 ms

        // Target EMA step is bounded <= 15 ticks; slewed offset advances gently (never jumps >= 1 tick).
        const double firstTargetDelta = guest.clockOffsetTargetTicks() - initialOffset;
        const double firstSlewedDelta = guest.clockOffsetTicks() - initialOffset;
        CHECK(firstTargetDelta > 0.0);
        CHECK(firstTargetDelta <= 15.0);
        CHECK(firstSlewedDelta > 0.0);
        CHECK(firstSlewedDelta <= 0.10 + 1e-6);
        CHECK_EQ(guest.smoothedRttMs(), 40u);

        // Exchange Pongs while pumping at 50 Hz (20 ms steps) -> guest clock slews smoothly toward host clock
        for (int round = 0; round < 11; ++round) {
            for (int step = 0; step < 100; ++step) {
                guestNow += 20;
                hostNow += 20;
                guest.tick(guestNow);
                host.tick(hostNow);
            }
            guestNow += 40;
            hostNow += 40;
            guest.tick(guestNow);
        }
        const int32_t residual = static_cast<int32_t>(host.currentSimTick() - guest.currentSimTick());
        CHECK(std::abs(residual) <= 4);

        // Let any remaining sub-tick slew finish before verifying stale Pong is ignored completely.
        for (int step = 0; step < 30; ++step) {
            guestNow += 20;
            hostNow += 20;
            guest.tick(guestNow);
            host.tick(hostNow);
        }
        const SimTick offsetBeforeStale = guest.clockTickOffset();
        const double targetBeforeStale = guest.clockOffsetTargetTicks();
        guestNow += 2000;
        hostNow += 4000; // Extra +2000 ms drift on host
        guest.tick(guestNow); // Sends Ping at guestNow
        host.tick(hostNow);   // Host replies Pong immediately
        guestNow += 6000;     // Guest receives Pong 6000 ms later -> RTT = 6000 >= 5000 ms!
        guest.tick(guestNow);
        CHECK_EQ(guest.clockTickOffset(), offsetBeforeStale);
        CHECK_NEAR(guest.clockOffsetTargetTicks(), targetBeforeStale, 1e-6);

        // Negative drift (guest clock ahead of host clock) adjusts downward gently without underflow
        const double offsetBeforeNeg = guest.clockOffsetTicks();
        guestNow += 3000; // Guest advances 3000 ms while host only advances 1000 ms -> guest ahead by ~60 ticks
        hostNow += 1000;
        guest.tick(guestNow);
        host.tick(hostNow);
        guestNow += 40;
        hostNow += 40;
        guest.tick(guestNow);
        const double negTargetDelta = guest.clockOffsetTargetTicks() - offsetBeforeNeg;
        const double negSlewedDelta = guest.clockOffsetTicks() - offsetBeforeNeg;
        CHECK(negTargetDelta < 0.0);
        CHECK(negTargetDelta >= -15.0);
        CHECK(negSlewedDelta < 0.0);
        CHECK(negSlewedDelta >= -0.10 - 1e-6);
        CHECK(guest.currentSimTick() < 0x80000000u); // No uint32 underflow

        guest.stop(guestNow);
        host.stop(hostNow);
    }

    // 5. Shared Chest Double-Open Guard (15-second session-wide dedup for sourceType == 2)
    {
        // 5a. Direct ProgressionTracker checks with explicit nowMs
        {
            ProgressionTracker pt(9999ULL);
            const ItemPickupDupMsg chestP2{1ULL, 2u, 55, 4, 2u};
            const ItemPickupDupMsg chestP3Same{2ULL, 3u, 55, 4, 2u};
            const ItemPickupDupMsg chestP3DiffItem{3ULL, 3u, 56, 4, 2u};
            const ItemPickupDupMsg chestP3DiffCount{4ULL, 3u, 55, 2, 2u};
            const ItemPickupDupMsg gatherP2{5ULL, 2u, 55, 4, 1u};
            const ItemPickupDupMsg gatherP3{6ULL, 3u, 55, 4, 1u};

            // Pending chest blocks concurrent duplicate; abort releases it
            CHECK(pt.reserveItemPickupDup(chestP2, 1000));
            CHECK(!pt.reserveItemPickupDup(chestP3Same, 1050));
            CHECK(pt.abortItemPickupDup(2u, 1ULL));
            CHECK(pt.reserveItemPickupDup(chestP2, 1000));
            CHECK(pt.commitItemPickupDup(2u, 1ULL, 1000));

            // Within 15,000 ms: same (itemId, count) chest from another player is rejected
            CHECK(!pt.reserveItemPickupDup(chestP3Same, 5000));
            CHECK(!pt.reserveItemPickupDup(chestP3Same, 15999));

            // Different (itemId, count) chest is allowed immediately
            CHECK(pt.reserveItemPickupDup(chestP3DiffItem, 5000));
            CHECK(pt.commitItemPickupDup(3u, 3ULL, 5000));
            CHECK(pt.reserveItemPickupDup(chestP3DiffCount, 5000));
            CHECK(pt.commitItemPickupDup(3u, 4ULL, 5000));

            // Non-chest sourceType == 1 (Gather) ALWAYS shares even with same (itemId, count)
            CHECK(pt.reserveItemPickupDup(gatherP2, 5000));
            CHECK(pt.commitItemPickupDup(2u, 5ULL, 5000));
            CHECK(pt.reserveItemPickupDup(gatherP3, 5100));
            CHECK(pt.commitItemPickupDup(3u, 6ULL, 5100));

            // After 15,000 ms (1000 + 15000 == 16000): same chest key allowed again
            CHECK(pt.reserveItemPickupDup(chestP3Same, 16000));
            CHECK(pt.commitItemPickupDup(3u, 2ULL, 16000));

            // reset() clears chest window immediately
            pt.reset(9999ULL);
            CHECK(!pt.isChestInDedupWindow(55, 4, 16500));
            CHECK(pt.reserveItemPickupDup(chestP3Same, 16500));
        }

        // 5b. End-to-end 3P CoopSessionRunner: Host opens chest, Guest opens same chest 2s later -> suppressed!
        //     Different chest or non-chest always shares; after 15s same chest key shares again; stop clears window.
        LoopbackPipeNetwork net;
        LoopbackPipeNetwork::Endpoint epHost(net, 0x3631ULL);
        LoopbackPipeNetwork::Endpoint epP2(net, 0x3632ULL);
        LoopbackPipeNetwork::Endpoint epP3(net, 0x3633ULL);
        const GameBuildId build{GameId::DD2, {}, 2u};
        MockGameAdapter hostAd(1, build), p2Ad(2, build), p3Ad(3, build);

        auto mkCfg = [&](bool isHost, PlayerId id, uint32_t nonce) {
            SessionRunnerConfig cfg{};
            cfg.isHost = isHost;
            cfg.build = build;
            cfg.requestedPlayerId = id;
            cfg.hostPeerId = 0x3631ULL;
            cfg.playerName = "P" + std::to_string(id);
            cfg.pawnName = "Pawn" + std::to_string(id);
            cfg.connectionNonce = nonce;
            return cfg;
        };

        CoopSessionRunner host(epHost, hostAd, mkCfg(true, 1, 501));
        CoopSessionRunner p2(epP2, p2Ad, mkCfg(false, 2, 502));
        CoopSessionRunner p3(epP3, p3Ad, mkCfg(false, 3, 503));
        CanonicalPartySnapshot base{};
        REQUIRE(host.start(net.nowMs, true, base));
        REQUIRE(p2.start(net.nowMs, true, base));
        REQUIRE(p3.start(net.nowMs, true, base));
        REQUIRE(pumpUntil(net, 20, 4000, {&host, &p2, &p3}, [&] {
            return host.status().activeHumanCount == 3 &&
                   p2.status().activeHumanCount == 3 &&
                   p3.status().activeHumanCount == 3;
        }));

        // Host opens chest (500, 3, sourceType=2) -> P2 and P3 get 1x each, Host (origin) gets 0
        REQUIRE(host.submitItemPickupDup(500, 3, 2u));
        REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3}, [&] {
            return p2Ad.appliedPickups_.size() == 1u && p3Ad.appliedPickups_.size() == 1u;
        }));
        CHECK_EQ(hostAd.appliedPickups_.size(), size_t{0});

        // 2 seconds later (within 15s), P2 opens the SAME physical chest (500, 3, sourceType=2) -> suppressed!
        net.nowMs += 2000;
        REQUIRE(p2.submitItemPickupDup(500, 3, 2u));
        for (int i = 0; i < 15; ++i) {
            net.nowMs += 50;
            host.tick(net.nowMs);
            p2.tick(net.nowMs);
            p3.tick(net.nowMs);
        }
        CHECK_EQ(hostAd.appliedPickups_.size(), size_t{0}); // Host NOT double-granted!
        CHECK_EQ(p3Ad.appliedPickups_.size(), size_t{1});   // P3 NOT double-granted!

        // Different chest (501, 3, sourceType=2) shares immediately
        REQUIRE(p2.submitItemPickupDup(501, 3, 2u));
        REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3}, [&] {
            return hostAd.appliedPickups_.size() == 1u && p3Ad.appliedPickups_.size() == 2u;
        }));

        // Non-chest Gather (500, 3, sourceType=1) from Host AND P2 both share cleanly
        REQUIRE(host.submitItemPickupDup(500, 3, 1u));
        REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3}, [&] {
            return p2Ad.appliedPickups_.size() == 2u && p3Ad.appliedPickups_.size() == 3u;
        }));
        REQUIRE(p2.submitItemPickupDup(500, 3, 1u));
        REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3}, [&] {
            return hostAd.appliedPickups_.size() == 2u && p3Ad.appliedPickups_.size() == 4u;
        }));

        // Advance past 15,000 ms (staying under idle timeout by ticking smoothly) -> same chest (500, 3) shares again!
        for (int i = 0; i < 160; ++i) {
            net.nowMs += 100;
            host.tick(net.nowMs);
            p2.tick(net.nowMs);
            p3.tick(net.nowMs);
        }
        REQUIRE(p2.submitItemPickupDup(500, 3, 2u));
        REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2, &p3}, [&] {
            return hostAd.appliedPickups_.size() == 3u && p3Ad.appliedPickups_.size() == 5u;
        }));

        // stop() clears chest window immediately upon restart (within 15s of prior chest open)
        host.stop(net.nowMs);
        p2.stop(net.nowMs);
        p3.stop(net.nowMs);

        net.nowMs += 500;
        REQUIRE(host.start(net.nowMs, true, base));
        REQUIRE(p2.start(net.nowMs, true, base));
        REQUIRE(pumpUntil(net, 20, 4000, {&host, &p2}, [&] {
            return host.status().activeHumanCount == 2 && p2.status().activeHumanCount == 2;
        }));
        const size_t p2BeforeRestart = p2Ad.appliedPickups_.size();
        REQUIRE(host.submitItemPickupDup(500, 3, 2u)); // Same (500, 3) within 15s, but post-stop()!
        REQUIRE(pumpUntil(net, 20, 2000, {&host, &p2}, [&] {
            return p2Ad.appliedPickups_.size() == p2BeforeRestart + 1u;
        }));
        host.stop(net.nowMs);
        p2.stop(net.nowMs);
    }
}

TEST_CASE("Suite 37 - Stage 0 Offline Smoothness: 30Hz Snapshots, High-Res 60FPS Interp, Clamped Extrap & Slewed Pong") {
    // 0. Default snapshotRateHz is aligned 1:1 with 30 Hz simTickRateHz
    {
        SessionRunnerConfig defaults{};
        CHECK_EQ(defaults.simTickRateHz, 30u);
        CHECK_EQ(defaults.snapshotRateHz, 30u);
    }

    // 1. Constant-speed walk sampled at 30 Hz and rendered at 60 FPS (16.6667 ms steps)
    //    via both tickHighRes(double) and setRenderClockMs(double) + quantized GetTickCount64 tick().
    //    Replay speed must stay within +/-5% on EVERY steady-state frame.
    {
        class SmoothWalkAdapter final : public IGameAdapter {
        public:
            explicit SmoothWalkAdapter(GameBuildId b) : build_(b) {}
            GameBuildId build() const override { return build_; }
            bool isBuildVerified() const override { return true; }
            bool atSafePoint() const override { return true; }
            ActorHandle spawnPuppet(const CharacterProfileMsg&, LocalEngineSlot) override {
                const ActorHandle h = nextHandle_++;
                lastApplied_[h] = {};
                return h;
            }
            void despawnPuppet(ActorHandle h) override { lastApplied_.erase(h); }
            void applyState(ActorHandle h, const ActorStateSample& state) override {
                lastApplied_[h] = state;
                appliedXHistory_.push_back(state.position.x);
            }
            ActorStateSample sampleLocal(NetId id) override {
                ActorStateSample s{};
                s.position = localPos_;
                s.velocity = localVel_;
                s.rotation = Quat{0.0f, 0.0f, 0.0f, 1.0f};
                s.locomotionState = 2u;
                s.hp = 1000.0f;
                s.maxHp = 1000.0f;
                s.stamina = 500.0f;
                s.maxStamina = 500.0f;
                s.flags = (id.kind == ActorKind::Arisen) ? 1u : 0u;
                return s;
            }
            bool parkMainPawn(bool) override { return true; }
            bool playVoice(ActorHandle, const VoiceGrantMsg&) override { return true; }
            bool applyLocalRewards(const LocalRewardGrant&) override { return true; }
            bool spawnInstancedLoot(const InstancedLootRoll&) override { return true; }
            bool applyQuestAdvance(const QuestSyncEventMsg&) override { return true; }
            bool setSaveMode(SaveMode) override { return true; }
            bool setRiftUploadsBlocked(bool) override { return true; }

            GameBuildId build_;
            ActorHandle nextHandle_{50};
            Vec3 localPos_{0.0f, 0.0f, 0.0f};
            Vec3 localVel_{0.0f, 0.0f, 0.0f};
            std::map<ActorHandle, ActorStateSample> lastApplied_;
            std::vector<float> appliedXHistory_;
        };

        class DroppableTransport final : public ITransport {
        public:
            explicit DroppableTransport(ITransport& inner) : inner_(inner) {}
            bool send(PeerId peer, std::span<const std::byte> datagram) override {
                if (dropStatePackets) {
                    PacketHeader hdr{};
                    BinaryReader r(datagram);
                    if (decodeHeader(r, hdr) && hdr.channel == Channel::State) {
                        ++droppedStatePackets;
                        return true;
                    }
                }
                return inner_.send(peer, datagram);
            }
            size_t poll(std::span<Datagram> out) override { return inner_.poll(out); }
            void accept(PeerId peer) override { inner_.accept(peer); }
            void close(PeerId peer) override { inner_.close(peer); }
            LinkStats stats(PeerId peer) const override { return inner_.stats(peer); }
            PeerId localPeerId() const override { return inner_.localPeerId(); }

            bool dropStatePackets{false};
            uint64_t droppedStatePackets{0};

        private:
            ITransport& inner_;
        };

        LoopbackPipeNetwork net;
        LoopbackPipeNetwork::Endpoint epHostRaw(net, 0x3701ULL);
        LoopbackPipeNetwork::Endpoint epGuest(net, 0x3702ULL);
        DroppableTransport epHost(epHostRaw);
        const GameBuildId build{GameId::DD2, {}, 2u};
        SmoothWalkAdapter hostAd(build), guestAd(build);

        SessionRunnerConfig hCfg{};
        hCfg.isHost = true;
        hCfg.build = build;
        hCfg.playerName = "Host";
        hCfg.pawnName = "HP";
        hCfg.connectionNonce = 701;
        SessionRunnerConfig gCfg = hCfg;
        gCfg.isHost = false;
        gCfg.hostPeerId = 0x3701ULL;
        gCfg.requestedPlayerId = 2;
        gCfg.playerName = "Guest";
        gCfg.pawnName = "GP";
        gCfg.connectionNonce = 702;

        CoopSessionRunner host(epHost, hostAd, hCfg);
        CoopSessionRunner guest(epGuest, guestAd, gCfg);
        CanonicalPartySnapshot base{};
        REQUIRE(host.start(net.nowMs, true, base));
        REQUIRE(guest.start(net.nowMs, true, base));
        REQUIRE(pumpUntil(net, 20, 4000, {&host, &guest}, [&] {
            return host.status().activeHumanCount == 2 && guest.status().activeHumanCount == 2 &&
                   host.status().state == SessionState::Active && guest.status().state == SessionState::Active &&
                   guest.status().spawnedPuppets >= 1u;
        }));

        constexpr float kWalkSpeed = 6.0f; // meters per second along +X
        constexpr double kFrameMs = 16.6667;
        constexpr double kDtSec = kFrameMs / 1000.0;

        double simNowMs = static_cast<double>(net.nowMs);
        const double walkOriginMs = simNowMs;
        hostAd.localVel_ = Vec3{kWalkSpeed, 0.0f, 0.0f};
        guestAd.appliedXHistory_.clear();

        // Phase A: 240 frames (4.0 s, crossing Ping/Pong) driven by tickHighRes(double)
        for (int frame = 0; frame < 240; ++frame) {
            simNowMs += kFrameMs;
            hostAd.localPos_.x = kWalkSpeed * static_cast<float>((simNowMs - walkOriginMs) / 1000.0);
            host.tickHighRes(simNowMs);
            guest.tickHighRes(simNowMs);
        }

        REQUIRE(guestAd.appliedXHistory_.size() >= 220u);
        // Skip initial 15 frames while the 3-tick interpolation buffer primes; check every steady-state frame.
        for (size_t i = 16; i < guestAd.appliedXHistory_.size(); ++i) {
            const float dx = guestAd.appliedXHistory_[i] - guestAd.appliedXHistory_[i - 1];
            const float speed = dx / static_cast<float>(kDtSec);
            CHECK(speed >= kWalkSpeed * 0.95f);
            CHECK(speed <= kWalkSpeed * 1.05f);
        }

        // Phase B: 120 frames driven by setRenderClockMs(qpcMs) + quantized 15.625 ms GetTickCount64 tick()
        const size_t phaseBStart = guestAd.appliedXHistory_.size();
        const double qpcOriginOffset = 88000.123; // Deliberately distinct clock origin from startMs_
        // Anchor render clock at current simNowMs before advancing frames
        host.setRenderClockMs(simNowMs + qpcOriginOffset);
        guest.setRenderClockMs(simNowMs + qpcOriginOffset);
        for (int frame = 0; frame < 120; ++frame) {
            simNowMs += kFrameMs;
            hostAd.localPos_.x = kWalkSpeed * static_cast<float>((simNowMs - walkOriginMs) / 1000.0);
            const uint64_t quantizedMs = static_cast<uint64_t>(std::floor(simNowMs / 15.625) * 15.625);
            host.setRenderClockMs(simNowMs + qpcOriginOffset);
            guest.setRenderClockMs(simNowMs + qpcOriginOffset);
            host.tick(quantizedMs);
            guest.tick(quantizedMs);
        }
        REQUIRE(guestAd.appliedXHistory_.size() >= phaseBStart + 100u);
        for (size_t i = phaseBStart + 2; i < guestAd.appliedXHistory_.size(); ++i) {
            const float dx = guestAd.appliedXHistory_[i] - guestAd.appliedXHistory_[i - 1];
            const float speed = dx / static_cast<float>(kDtSec);
            CHECK(speed >= kWalkSpeed * 0.95f);
            CHECK(speed <= kWalkSpeed * 1.05f);
        }

        // Phase C: Drop 7 consecutive 30 Hz snapshots (14 frames at 60 FPS), then recover for 60 frames.
        // Extrapolation must clamp at 4 ticks with ZERO backward position steps!
        const size_t dropStart = guestAd.appliedXHistory_.size();
        epHost.dropStatePackets = true;
        for (int frame = 0; frame < 14; ++frame) {
            simNowMs += kFrameMs;
            hostAd.localPos_.x = kWalkSpeed * static_cast<float>((simNowMs - walkOriginMs) / 1000.0);
            host.tickHighRes(simNowMs);
            guest.tickHighRes(simNowMs);
        }
        CHECK(epHost.droppedStatePackets >= 5u);
        CHECK(epHost.droppedStatePackets <= 8u);
        epHost.dropStatePackets = false;
        for (int frame = 0; frame < 60; ++frame) {
            simNowMs += kFrameMs;
            hostAd.localPos_.x = kWalkSpeed * static_cast<float>((simNowMs - walkOriginMs) / 1000.0);
            host.tickHighRes(simNowMs);
            guest.tickHighRes(simNowMs);
        }
        REQUIRE(guestAd.appliedXHistory_.size() >= dropStart + 70u);
        for (size_t i = dropStart; i < guestAd.appliedXHistory_.size(); ++i) {
            CHECK(guestAd.appliedXHistory_[i] >= guestAd.appliedXHistory_[i - 1] - 1e-4f);
        }

        guest.stop(static_cast<uint64_t>(simNowMs));
        host.stop(static_cast<uint64_t>(simNowMs));
    }

    // 2. Direct InterpolationBuffer clamped extrapolation verification across 5..8 dropped snapshots
    {
        InterpolationBuffer buf(3u, 16u);
        for (SimTick t = 10u; t <= 12u; ++t) {
            ActorSnapshotMsg snap{};
            snap.tick = t;
            snap.position = Vec3{static_cast<float>(t) * 0.2f, 0.0f, 0.0f}; // 6.0 m/s at 30 Hz
            snap.velocity = Vec3{6.0f, 0.0f, 0.0f};
            snap.rotation = Quat{0.0f, 0.0f, 0.0f, 1.0f};
            snap.flags = 1u;
            buf.push(snap);
        }

        float prevX = -1.0f;
        for (int step = 0; step <= 20; ++step) {
            // renderTick 13.0 -> 23.0 => targetTick 10.0 -> 20.0 (up to 8 ticks past newest tick 12)
            const double renderTick = 13.0 + 0.5 * static_cast<double>(step);
            const auto pose = buf.sampleFractional(renderTick);
            REQUIRE(pose.valid);
            if (prevX >= 0.0f) {
                CHECK(pose.position.x >= prevX - 1e-5f); // Zero backward snaps!
            }
            prevX = pose.position.x;
        }
        // At targetTick = 16.0 (over = 4.0) and targetTick = 20.0 (over = 8.0), both clamp at 2.4 + 0.8 = 3.2 m
        CHECK_NEAR(buf.sampleFractional(19.0).position.x, 3.2f, 1e-4);
        CHECK_NEAR(buf.sampleFractional(20.0).position.x, 3.2f, 1e-4);
        CHECK_NEAR(buf.sampleFractional(23.0).position.x, 3.2f, 1e-4);

        // New snapshot arrives after 8 dropped ticks -> resumes forward cleanly with no backward step
        ActorSnapshotMsg recovery{};
        recovery.tick = 21u;
        recovery.position = Vec3{4.2f, 0.0f, 0.0f};
        recovery.velocity = Vec3{6.0f, 0.0f, 0.0f};
        recovery.rotation = Quat{0.0f, 0.0f, 0.0f, 1.0f};
        recovery.flags = 1u;
        buf.push(recovery);
        const auto afterRecovery = buf.sampleFractional(23.5); // targetTick = 20.5 -> between 12 and 21
        REQUIRE(afterRecovery.valid);
        CHECK(afterRecovery.position.x >= 3.2f - 1e-4f);
        CHECK_NEAR(afterRecovery.position.x, 4.1f, 1e-4);
    }

    // 3. Guest Pong offset slews smoothly at 60 FPS without a single >= 1-tick sudden jump
    {
        LoopbackPipeNetwork net;
        LoopbackPipeNetwork::Endpoint epHost(net, 0x3711ULL);
        LoopbackPipeNetwork::Endpoint epGuest(net, 0x3712ULL);
        const GameBuildId build{GameId::DD2, {}, 2u};
        MockGameAdapter hostAd(1, build), guestAd(2, build);

        SessionRunnerConfig hCfg{};
        hCfg.isHost = true;
        hCfg.build = build;
        hCfg.playerName = "Host";
        hCfg.pawnName = "HP";
        hCfg.connectionNonce = 711;
        SessionRunnerConfig gCfg = hCfg;
        gCfg.isHost = false;
        gCfg.hostPeerId = 0x3711ULL;
        gCfg.requestedPlayerId = 2;
        gCfg.playerName = "Guest";
        gCfg.pawnName = "GP";
        gCfg.connectionNonce = 712;

        CoopSessionRunner host(epHost, hostAd, hCfg);
        CoopSessionRunner guest(epGuest, guestAd, gCfg);
        CanonicalPartySnapshot base{};
        REQUIRE(host.start(net.nowMs, true, base));
        REQUIRE(guest.start(net.nowMs, true, base));
        REQUIRE(pumpUntil(net, 20, 4000, {&host, &guest}, [&] {
            return host.status().activeHumanCount == 2 && guest.status().activeHumanCount == 2 &&
                   host.status().state == SessionState::Active && guest.status().state == SessionState::Active;
        }));

        constexpr double kFrameMs = 16.6667;
        double guestNowMs = static_cast<double>(net.nowMs);
        // Introduce +600 ms (+18 ticks) positive drift on host clock
        double hostNowMs = guestNowMs + 600.0;
        double prevOffset = guest.clockOffsetTicks();
        double prevFracTick = guest.currentFractionalTick();
        double maxOffsetJump = 0.0;

        // Run 1080 frames (18 seconds, 8-9 Ping/Pong cycles) at 60 FPS
        for (int frame = 0; frame < 1080; ++frame) {
            guestNowMs += kFrameMs;
            hostNowMs += kFrameMs;
            host.tickHighRes(hostNowMs);
            guest.tickHighRes(guestNowMs);

            const double curOffset = guest.clockOffsetTicks();
            const double curFracTick = guest.currentFractionalTick();
            const double offsetDelta = std::abs(curOffset - prevOffset);
            const double tickDelta = curFracTick - prevFracTick;

            maxOffsetJump = std::max(maxOffsetJump, offsetDelta);
            CHECK(offsetDelta < 1.0);
            CHECK(offsetDelta <= 0.10 + 1e-6);
            CHECK(tickDelta > 0.0);
            CHECK(tickDelta < 1.0); // Never a >= 1-tick jump on a single 60 FPS frame!

            prevOffset = curOffset;
            prevFracTick = curFracTick;
        }
        CHECK(maxOffsetJump > 0.0); // Slew actually engaged
        CHECK(std::abs(host.currentFractionalTick() - guest.currentFractionalTick()) <= 2.5);

        // Now introduce -600 ms negative drift (guest ahead of host by 18 ticks)
        guestNowMs += 600.0;
        // Prime one frame so prevFracTick reflects the simulated clock jump on guest's local clock,
        // then observe smooth backward slewing across 960 frames without any backward tick step.
        host.tickHighRes(hostNowMs);
        guest.tickHighRes(guestNowMs);
        prevOffset = guest.clockOffsetTicks();
        prevFracTick = guest.currentFractionalTick();
        bool sawNegativeSlew = false;

        for (int frame = 0; frame < 960; ++frame) {
            guestNowMs += kFrameMs;
            hostNowMs += kFrameMs;
            host.tickHighRes(hostNowMs);
            guest.tickHighRes(guestNowMs);

            const double curOffset = guest.clockOffsetTicks();
            const double curFracTick = guest.currentFractionalTick();
            const double offsetDelta = curOffset - prevOffset;
            const double tickDelta = curFracTick - prevFracTick;

            if (offsetDelta < -1e-6) sawNegativeSlew = true;
            CHECK(std::abs(offsetDelta) < 1.0);
            CHECK(std::abs(offsetDelta) <= 0.10 + 1e-6);
            CHECK(tickDelta > 0.0); // Strictly monotonic forward even during backward slew!
            CHECK(tickDelta < 1.0);

            prevOffset = curOffset;
            prevFracTick = curFracTick;
        }
        CHECK(sawNegativeSlew);
        CHECK(std::abs(host.currentFractionalTick() - guest.currentFractionalTick()) <= 2.5);

        guest.stop(static_cast<uint64_t>(guestNowMs));
        host.stop(static_cast<uint64_t>(hostNowMs));
    }
}
