#include "test_harness.hpp"

#include "ddcoop/progression.hpp"
#include "ddcoop/replication.hpp"
#include "ddcoop/save_guard.hpp"
#include "ddcoop/session.hpp"
#include "ddcoop/voice.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

using namespace ddcoop;

namespace {

RosterMember makeMember(PlayerId id, uint64_t joinOrder, bool isHost = false) {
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

} // namespace

TEST_CASE("session: 1P/2P/3P/4P layout, LocalSlotMap, reseating, 4P->3P->reconnect->4P, idle+60s hold") {
    // 1P
    {
        const std::vector<RosterMember> r1 = {makeMember(1, 1, true)};
        const auto l1 = computeLayout(r1);
        CHECK_EQ(l1.activeHumanCount, uint8_t{1});
        CHECK(l1.slots[0].role == PartySlotRole::HostArisen);
        CHECK(l1.slots[1].role == PartySlotRole::HostMainPawn);
        CHECK(l1.slots[2].role == PartySlotRole::Empty);
        CHECK(l1.displacedPawnOwners.empty());

        const auto map1 = computeLocalSlotMap(1, l1);
        CHECK(map1.localMainPawnMode == MainPawnMode::LiveAI);
        CHECK(!map1.usesExtraPuppetX);
        CHECK_EQ(map1.bindings.size(), size_t{2});
    }

    // 2P
    {
        const std::vector<RosterMember> r2 = {makeMember(1, 1, true), makeMember(2, 2)};
        const auto l2 = computeLayout(r2);
        CHECK_EQ(l2.activeHumanCount, uint8_t{2});
        CHECK(l2.slots[0].role == PartySlotRole::HostArisen);
        CHECK(l2.slots[1].role == PartySlotRole::HostMainPawn);
        CHECK(l2.slots[2].role == PartySlotRole::GuestArisen);
        CHECK(l2.slots[3].role == PartySlotRole::GuestMainPawn);
        CHECK(l2.displacedPawnOwners.empty());

        const auto mapHost = computeLocalSlotMap(1, l2);
        CHECK(mapHost.localMainPawnMode == MainPawnMode::LiveAI);
        CHECK_EQ(mapHost.bindings.size(), size_t{4});
        CHECK(mapHost.bindings[2].engineSlot == LocalEngineSlot::E2_SupportPawn1);
        CHECK(mapHost.bindings[3].engineSlot == LocalEngineSlot::E3_SupportPawn2);
    }

    // 3P
    {
        const std::vector<RosterMember> r3 = {makeMember(1, 1, true), makeMember(2, 2), makeMember(3, 3)};
        const auto l3 = computeLayout(r3);
        CHECK_EQ(l3.activeHumanCount, uint8_t{3});
        CHECK(l3.slots[1].role == PartySlotRole::HostMainPawn);
        CHECK(l3.slots[2].ownerPlayerId == 2u);
        CHECK(l3.slots[3].ownerPlayerId == 3u);
        CHECK_EQ(l3.displacedPawnOwners.size(), size_t{2});

        const auto mapP1 = computeLocalSlotMap(1, l3);
        CHECK(mapP1.localMainPawnMode == MainPawnMode::LiveAI);
        CHECK(!mapP1.usesExtraPuppetX);
        const auto mapP2 = computeLocalSlotMap(2, l3);
        CHECK(mapP2.localMainPawnMode == MainPawnMode::ParkedGhostSpeaker);
        CHECK(mapP2.usesExtraPuppetX); // P1 Arisen + P3 Arisen + P1 Main Pawn -> E2, E3, X
        CHECK_EQ(mapP2.bindings.back().engineSlot, LocalEngineSlot::X_ExtraPuppet);
    }

    // 4P -> 3P (P2 leaves -> P3/P4 shift to S2/S3, Host pawn returns to S1) -> reconnect -> 4P
    SessionConfig cfg{};
    cfg.idleTimeoutMs = 3000;
    cfg.reconnectHoldMs = 60000;
    SessionStateMachine sm(cfg);

    sm.beginArming();
    CHECK(sm.onBackupVerified(true));
    CHECK(sm.enterLobby(777ULL, 1u, true));
    sm.beginHandshake();
    CHECK(sm.addMember(makeMember(1, 1, true)));
    CHECK(sm.addMember(makeMember(2, 2)));
    CHECK(sm.addMember(makeMember(3, 3)));
    CHECK(sm.addMember(makeMember(4, 4)));
    sm.onHandshakeComplete();
    sm.onProfilesExchanged();
    CHECK(sm.activate());

    CHECK_EQ(sm.layout().activeHumanCount, uint8_t{4});
    CHECK(sm.layout().slots[1].role == PartySlotRole::GuestArisen);
    CHECK_EQ(sm.layout().slots[1].ownerPlayerId, 4u);
    CHECK_EQ(sm.layout().slots[2].ownerPlayerId, 2u);
    CHECK_EQ(sm.layout().slots[3].ownerPlayerId, 3u);
    CHECK(sm.localSlots().localMainPawnMode == MainPawnMode::ParkedGhostSpeaker);
    CHECK(sm.localSlots().usesExtraPuppetX);

    // P2 disconnects (seat held) -> reseat test + rollback test
    CHECK(sm.markDisconnected(2u, 2000));
    CHECK(sm.beginReseat(2u));
    CHECK(sm.state() == SessionState::Reseating);
    CHECK(!sm.recordReseatAck(3u, 2u, false, "transient_err"));
    CHECK(sm.barrier().failed);
    sm.rollbackReseat();
    CHECK(sm.state() == SessionState::Active);
    CHECK_EQ(sm.epoch(), Epoch{1u});
    CHECK_EQ(sm.highestAttemptedEpoch(), Epoch{2u});

    // P2 reconnects with wrong token (fails), then valid token -> back to 4P
    CHECK(!sm.tryReconnect(2u, 9999ULL, 0x1234ULL, 5000));
    CHECK(sm.tryReconnect(2u, 1002ULL, 0x1234ULL, 5000));
    CHECK(sm.beginReseat(3u));
    CHECK(!sm.recordReseatAck(1u, 3u, true, ""));
    CHECK(!sm.recordReseatAck(2u, 3u, true, ""));
    CHECK(!sm.recordReseatAck(3u, 3u, true, ""));
    CHECK(sm.recordReseatAck(4u, 3u, true, ""));
    sm.commitReseat();
    CHECK_EQ(sm.epoch(), Epoch{3u});
    CHECK_EQ(sm.layout().activeHumanCount, uint8_t{4});

    // P2 leaves permanently -> P3 & P4 shift to S2/S3, Host pawn returns to S1
    CHECK(sm.removeMember(2u));
    CHECK(sm.beginReseat(4u));
    CHECK(!sm.recordReseatAck(1u, 4u, true, ""));
    CHECK(!sm.recordReseatAck(3u, 4u, true, ""));
    CHECK(sm.recordReseatAck(4u, 4u, true, ""));
    sm.commitReseat();
    CHECK_EQ(sm.epoch(), Epoch{4u});
    CHECK_EQ(sm.layout().activeHumanCount, uint8_t{3});
    CHECK(sm.layout().slots[1].role == PartySlotRole::HostMainPawn);
    CHECK_EQ(sm.layout().slots[1].ownerPlayerId, 1u);
    CHECK_EQ(sm.layout().slots[2].ownerPlayerId, 3u);
    CHECK_EQ(sm.layout().slots[3].ownerPlayerId, 4u);
    CHECK(sm.localSlots().localMainPawnMode == MainPawnMode::LiveAI);

    // Idle timeout (3000ms) + 60s seat hold expiry
    sm.recordPacketReceived(3u, 10000);
    sm.recordPacketReceived(4u, 10000);
    auto evicted = sm.tick(13000); // P3 & P4 become idle-disconnected, seatHeld=true
    CHECK(evicted.empty());
    REQUIRE(sm.findMember(3u) != nullptr);
    CHECK(!sm.findMember(3u)->connected);
    CHECK(sm.findMember(3u)->seatHeld);

    evicted = sm.tick(13000 + 60000);
    CHECK_EQ(evicted.size(), size_t{2});
    CHECK(sm.findMember(3u) == nullptr);
    CHECK(sm.findMember(4u) == nullptr);
}

TEST_CASE("voice: 2P/3P/4P eligibility and VoiceArbiter dedup, cooldown, preemption, expiry, bypass") {
    const PartyLayout l2 = computeLayout({makeMember(1, 1, true), makeMember(2, 2)});
    const PartyLayout l3 = computeLayout({makeMember(1, 1, true), makeMember(2, 2), makeMember(3, 3)});
    const PartyLayout l4 = computeLayout({makeMember(1, 1, true), makeMember(2, 2), makeMember(3, 3), makeMember(4, 4)});

    // 2P: both live AI pawns speak natively
    CHECK(evaluateVoiceEligibility(1, l2).liveAiPawnSpeaksNatively);
    CHECK(!evaluateVoiceEligibility(1, l2).playerSpeaksWithOwnPawnVoice);
    CHECK(evaluateVoiceEligibility(2, l2).liveAiPawnSpeaksNatively);

    // 3P: hostSpeaksIn3P=false -> Host AI speaks natively; true -> Host speaks with own pawn voice
    CHECK(evaluateVoiceEligibility(1, l3, false).liveAiPawnSpeaksNatively);
    CHECK(!evaluateVoiceEligibility(1, l3, false).playerSpeaksWithOwnPawnVoice);
    CHECK(!evaluateVoiceEligibility(1, l3, true).liveAiPawnSpeaksNatively);
    CHECK(evaluateVoiceEligibility(1, l3, true).playerSpeaksWithOwnPawnVoice);
    CHECK(evaluateVoiceEligibility(2, l3, false).playerSpeaksWithOwnPawnVoice);
    CHECK(evaluateVoiceEligibility(3, l3, false).playerSpeaksWithOwnPawnVoice);

    // 4P: ALL 4 (including Host P1) speak using own pawn voice
    for (PlayerId id = 1; id <= 4; ++id) {
        const auto e = evaluateVoiceEligibility(id, l4, false);
        CHECK(!e.liveAiPawnSpeaksNatively);
        CHECK(e.playerSpeaksWithOwnPawnVoice);
    }

    VoiceArbiter arbiter;
    arbiter.registerProfile(VoiceProfile{1, "Host", "Serene", 7, 10, 1, 2, 1, {}});
    arbiter.registerProfile(VoiceProfile{2, "Guest2", "Rook", 8, -10, 2, 3, 1, {}});

    // Stale combat expiry
    VoiceIntentMsg stale{1, 1, 100, VoiceTriggerClass::CombatCallout, VoicePriority::Combat, NetId{0, ActorKind::Enemy, 1}, 50, false};
    CHECK(!arbiter.submitIntent(stale, l4, 60).has_value());

    // Valid grant for Host P1 in 4P
    VoiceIntentMsg i1{1, 2, 101, VoiceTriggerClass::EnemySighted, VoicePriority::Discovery, NetId{0, ActorKind::Enemy, 5}, 0, false};
    const auto g1 = arbiter.submitIntent(i1, l4, 100);
    REQUIRE(g1.has_value());
    CHECK_EQ(g1->speakerLabel, std::string("Host (Serene)"));
    CHECK(arbiter.isChannelBusy());

    // Bypass token explicit registration and one-time consumption
    CHECK(!arbiter.consumePlaybackBypass(1u, 101ULL, g1->bypassToken, 100u));
    arbiter.registerPlaybackBypass(1u, 101ULL, g1->bypassToken, 200u);
    CHECK(arbiter.consumePlaybackBypass(1u, 101ULL, g1->bypassToken, 100u));
    CHECK(!arbiter.consumePlaybackBypass(1u, 101ULL, g1->bypassToken, 100u));
    arbiter.registerPlaybackBypass(1u, 101ULL, 777u, 200u);
    CHECK(arbiter.consumePlaybackBypass(1u, 101ULL, 777u, 105u));

    // Channel busy + trigger flood dedup suppresses P2 non-critical same trigger+subject
    VoiceIntentMsg flood{2, 3, 102, VoiceTriggerClass::EnemySighted, VoicePriority::Combat, NetId{0, ActorKind::Enemy, 5}, 150, false};
    CHECK(!arbiter.submitIntent(flood, l4, 110).has_value());

    // Critical preemption interrupts active non-critical line
    VoiceIntentMsg crit{2, 4, 103, VoiceTriggerClass::CriticalWarning, VoicePriority::Critical, NetId{1, ActorKind::Arisen, 0}, 0, false};
    const auto gCrit = arbiter.submitIntent(crit, l4, 120);
    REQUIRE(gCrit.has_value());
    CHECK_EQ(gCrit->speakerLabel, std::string("Guest2 (Rook)"));

    // After active finishes, P2 is still on cooldown for non-Critical
    arbiter.tick(250);
    CHECK(!arbiter.isChannelBusy());
    // At tick 210+120=240 cooldown expired; at tick 200 (within 120 ticks of 120) still on cooldown
    VoiceIntentMsg earlyRetry{2, 5, 104, VoiceTriggerClass::LootFound, VoicePriority::Discovery, NetId{2, ActorKind::Arisen, 0}, 0, false};
    CHECK(!arbiter.submitIntent(earlyRetry, l4, 200).has_value());
    CHECK(arbiter.submitIntent(earlyRetry, l4, 250).has_value());
}

TEST_CASE("progression: idempotent EnemyKilled (parked pawn XP/DCP), deterministic InstancedLootDrop, QuestSyncPolicy") {
    ProgressionTracker p1(0x123456789ABCDEF0ULL);
    ProgressionTracker p2(0x123456789ABCDEF0ULL);

    EnemyKilledMsg kill{1001ULL, NetId{0, ActorKind::Enemy, 5}, 42u, 1500u, 350u, 800u, Vec3{1, 2, 3}};
    const auto grant1 = p1.processEnemyKilled(kill, true);
    REQUIRE(grant1.has_value());
    CHECK(grant1->mainPawnWasParked);
    CHECK_EQ(grant1->arisenXp, 1500u);
    CHECK_EQ(grant1->mainPawnXp, 1500u);
    CHECK_EQ(grant1->arisenDcp, 350u);
    CHECK_EQ(grant1->mainPawnDcp, 350u);
    CHECK_EQ(grant1->gold, 800u);

    // Idempotent duplicate suppression
    CHECK(!p1.processEnemyKilled(kill, true).has_value());
    CHECK_EQ(p1.totalPawnXp(), uint64_t{1500});
    CHECK_EQ(p1.totalPawnDcp(), uint64_t{350});

    // Deterministic independent loot seeds per player
    InstancedLootDropMsg loot{1002ULL, 88u, 42u, Vec3{1, 2, 3}, 7u};
    const auto rP1 = p1.processInstancedLootDrop(loot, 1u);
    const auto rP2 = p2.processInstancedLootDrop(loot, 2u);
    REQUIRE(rP1.has_value() && rP2.has_value());
    CHECK(rP1->deterministicSeed != rP2->deterministicSeed);
    CHECK(!p1.processInstancedLootDrop(loot, 1u).has_value());

    // Determinism across fresh trackers
    ProgressionTracker p1Copy(0x123456789ABCDEF0ULL);
    const auto rP1Again = p1Copy.processInstancedLootDrop(loot, 1u);
    REQUIRE(rP1Again.has_value());
    CHECK_EQ(rP1Again->deterministicSeed, rP1->deterministicSeed);
    CHECK_EQ(rP1Again->rollValue, rP1->rollValue);

    // QuestSyncPolicy
    QuestSyncEventMsg qAdvance{2001ULL, 50u, 1u, 2u, 1u};
    QuestSyncEventMsg qBackward{2002ULL, 50u, 2u, 1u, 1u};
    CHECK(!p1.shouldApplyQuestEvent(qAdvance, QuestSyncPolicy::HostOnly, 1u, true));
    CHECK(p1.shouldApplyQuestEvent(qAdvance, QuestSyncPolicy::MatchingForwardSafe, 1u, true));
    CHECK(!p1.shouldApplyQuestEvent(qAdvance, QuestSyncPolicy::MatchingForwardSafe, 0u, true)); // wrong prereq
    CHECK(!p1.shouldApplyQuestEvent(qBackward, QuestSyncPolicy::MatchingForwardSafe, 2u, true)); // non-monotonic
    CHECK(!p1.shouldApplyQuestEvent(qBackward, QuestSyncPolicy::Always, 2u, true)); // non-monotonic
    CHECK(p1.shouldApplyQuestEvent(qAdvance, QuestSyncPolicy::Always, 0u, true));
    p1.markQuestEventApplied(qAdvance.eventId, 50u, 2u);
    CHECK(!p1.shouldApplyQuestEvent(qAdvance, QuestSyncPolicy::Always, 0u, true)); // deduped
}

TEST_CASE("replication: InterpolationBuffer lerp/nlerp + out-of-order, EnemyAuthorityRegistry hit dedup/clamp/climb") {
    InterpolationBuffer buf(3, 16);
    ActorSnapshotMsg s1{};
    s1.tick = 10;
    s1.position = Vec3{0.0f, 0.0f, 0.0f};
    s1.velocity = Vec3{10.0f, 0.0f, 0.0f};
    s1.rotation = Quat{0.0f, 0.0f, 0.0f, 1.0f};
    buf.push(s1);

    ActorSnapshotMsg s2{};
    s2.tick = 20;
    s2.position = Vec3{100.0f, 20.0f, 0.0f};
    s2.velocity = Vec3{20.0f, 0.0f, 0.0f};
    // Antipodal quaternion (-q represents same rotation; nlerp should flip to shortest path)
    s2.rotation = Quat{0.0f, 0.0f, 0.0f, -1.0f};
    buf.push(s2);

    // Out-of-order stale snapshot dropped
    ActorSnapshotMsg stale = s1;
    stale.tick = 5;
    stale.position = Vec3{999.0f, 999.0f, 999.0f};
    buf.push(stale);
    CHECK_EQ(buf.size(), size_t{2});

    // renderTick = 18 -> targetTick = 15 (midpoint between 10 and 20)
    const auto mid = buf.sample(18.0);
    REQUIRE(mid.valid);
    CHECK_NEAR(mid.position.x, 50.0f, 1e-4);
    CHECK_NEAR(mid.position.y, 10.0f, 1e-4);
    CHECK_NEAR(mid.velocity.x, 15.0f, 1e-4);
    CHECK_NEAR(mid.rotation.w, 1.0f, 1e-4);

    EnemyAuthorityRegistry reg;
    const NetId enemyId{0u, ActorKind::Enemy, 1u};
    const NetId climberId{2u, ActorKind::Arisen, 0u};
    EnemySnapshotMsg enemy{};
    enemy.enemyNetId = enemyId;
    enemy.hp = 1000.0f;
    enemy.maxHp = 1000.0f;
    enemy.flags = 1u;
    reg.upsertEnemy(enemy);
    reg.setClimbing(ClimbStateMsg{climberId, enemyId, 4u, Vec3{0, 1, 0}, true}, 15u);
    CHECK(reg.getClimbing(climberId) != nullptr);

    // Damage clamping + HitIntent deduplication
    HitIntentMsg hit1{501ULL, climberId, enemyId, 10u, 2u, 999999.0f, Vec3{0, 1, 0}};
    const auto dmg1 = reg.validateAndApplyHit(hit1, 300.0f);
    REQUIRE(dmg1.has_value());
    CHECK_NEAR(dmg1->appliedDamage, 300.0f, 1e-4);
    CHECK_NEAR(dmg1->newHp, 700.0f, 1e-4);
    CHECK(!reg.validateAndApplyHit(hit1, 300.0f).has_value()); // duplicate attackEventId rejected

    // Lethal hit clears alive flag, removeEnemy cleans up climbing attachment
    HitIntentMsg hit2{502ULL, climberId, enemyId, 10u, 2u, 900.0f, Vec3{0, 1, 0}};
    const auto dmg2 = reg.validateAndApplyHit(hit2, 1000.0f);
    REQUIRE(dmg2.has_value());
    CHECK_NEAR(dmg2->newHp, 0.0f, 1e-4);
    CHECK_EQ(dmg2->reactionFlags, uint8_t{4u});
    CHECK(reg.removeEnemy(enemyId));
    CHECK(reg.getClimbing(climberId) == nullptr);
}

TEST_CASE("save_guard: SHA-256 FIPS vectors, SaveManifest JSON round-trip, PreSaveSanitizer") {
    // FIPS 180-4 test vectors: "" and "abc"
    CHECK_EQ(
        toHex(sha256(std::span<const std::byte>{})),
        std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    const char abc[] = "abc";
    CHECK_EQ(
        toHex(sha256(std::as_bytes(std::span<const char>(abc, 3)))),
        std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

    Sha256Digest parsed{};
    CHECK(fromHex(kDd1ExpectedExeSha256Hex, parsed));
    CHECK_EQ(toHex(parsed), std::string(kDd1ExpectedExeSha256Hex));
    CHECK(!fromHex("short", parsed));

    SaveManifest m{};
    m.gameTag = "dd2";
    m.sourceDir = "C:\\Saves\\User1";
    m.createdAtIso = "2026-12-30T08:00:00Z";
    m.schemaVersion = 1;
    m.files.push_back(SaveFileEntry{"data000.bin", 123456ULL, std::string(kDd2ExpectedExeSha256Hex)});
    m.files.push_back(SaveFileEntry{"sub/data001.bin", 0ULL, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"});

    const std::string json = serializeManifestJson(m);
    SaveManifest m2{};
    std::string err;
    REQUIRE(parseManifestJson(json, m2, err));
    CHECK_EQ(m2.gameTag, m.gameTag);
    CHECK_EQ(m2.sourceDir, m.sourceDir);
    CHECK_EQ(m2.createdAtIso, m.createdAtIso);
    CHECK_EQ(m2.schemaVersion, m.schemaVersion);
    REQUIRE(m2.files.size() == 2);
    CHECK_EQ(m2.files[0].relativePath, m.files[0].relativePath);
    CHECK_EQ(m2.files[0].sizeBytes, m.files[0].sizeBytes);
    CHECK_EQ(m2.files[0].sha256Hex, m.files[0].sha256Hex);

    // PreSaveSanitizer
    PreSaveSanitizer san;
    CanonicalPartySnapshot baseline{};
    baseline.snapshotId = 1;
    baseline.arisenLevel = 25;
    baseline.arisenXp = 10000;
    baseline.arisenDcp = 2000;
    baseline.gold = 50000;
    baseline.mainPawnLevel = 25;
    baseline.mainPawnXp = 9500;
    baseline.mainPawnDcp = 1800;
    baseline.canonicalRentedPawnIds = {11u, 22u};

    CHECK(san.enterCoopSession(baseline));
    CHECK(san.riftUploadsBlocked());
    CHECK(san.dirtySessionMarker());
    CHECK(san.needsCrashRecoveryCheck());
    CHECK(san.phase() == SaveSanitizerPhase::Idle);

    san.recordProgressionForCanonicalSave(500, 120, 500, 120, 250);
    CHECK_EQ(san.canonicalSnapshot().arisenXp, uint64_t{10500});
    CHECK_EQ(san.canonicalSnapshot().mainPawnXp, uint64_t{10000});
    CHECK_EQ(san.canonicalSnapshot().arisenDcp, uint32_t{2120});
    CHECK_EQ(san.canonicalSnapshot().mainPawnDcp, uint32_t{1920});
    CHECK_EQ(san.canonicalSnapshot().gold, uint64_t{50250});

    const PartySaveView cleanView{1u, 2u, {11u, 22u}, false, false};
    std::string saveErr;
    CHECK(san.beginVanillaSaveWrite(cleanView, saveErr));
    CHECK(saveErr.empty());
    CHECK(san.phase() == SaveSanitizerPhase::WriteInProgress);
    CHECK(!san.beginVanillaSaveWrite(cleanView, saveErr)); // double-begin faults
    CHECK(san.phase() == SaveSanitizerPhase::Faulted);
    CHECK(!san.endVanillaSaveWrite(false)); // clear in-flight write snapshot while faulted
    CHECK(!san.exitCoopSession());
    CHECK(san.recoverFromFaultAfterVerify());
    CHECK(san.exitCoopSession());
    CHECK(!san.riftUploadsBlocked());
    CHECK(!san.dirtySessionMarker());

    CHECK(san.enterCoopSession(baseline));
    CHECK(san.beginVanillaSaveWrite(cleanView, saveErr));
    CHECK(san.endVanillaSaveWrite(true));
    CHECK(san.phase() == SaveSanitizerPhase::Idle);
    CHECK(san.exitCoopSession());
    CHECK(!san.needsCrashRecoveryCheck());
}

TEST_CASE("H10/H11/H12: barrier abort, epoch monotonicity, guest rollback, backup gate, host timeout, 4P layout parity, restore") {
    // 1. enterLobby & activate refused without onBackupVerified(true)
    {
        SessionStateMachine sm;
        CHECK(!sm.enterLobby(10ULL, 1u, true));
        sm.beginArming();
        CHECK(!sm.enterLobby(10ULL, 1u, true));
        CHECK(!sm.onBackupVerified(false));
        CHECK(sm.state() == SessionState::Solo);
        CHECK(!sm.enterLobby(10ULL, 1u, true));

        sm.beginArming();
        CHECK(sm.onBackupVerified(true));
        CHECK(sm.enterLobby(10ULL, 1u, true));
        CHECK(!sm.activate()); // Not yet in Staging
    }

    // 2. Mid-reseat disconnect aborts barrier; rolled-back epoch never reused
    {
        SessionStateMachine host;
        host.beginArming();
        REQUIRE(host.onBackupVerified(true));
        REQUIRE(host.enterLobby(100ULL, 1u, true));
        host.beginHandshake();
        REQUIRE(host.addMember(makeMember(1, 1, true)));
        REQUIRE(host.addMember(makeMember(2, 2)));
        REQUIRE(host.addMember(makeMember(3, 3)));
        REQUIRE(host.addMember(makeMember(4, 4)));
        host.onHandshakeComplete();
        host.onProfilesExchanged();
        REQUIRE(host.activate());

        REQUIRE(host.beginReseat(2u, 1000, 5000));
        CHECK(host.state() == SessionState::Reseating);
        CHECK(host.markDisconnected(3u, 1100));
        CHECK(host.barrier().failed);
        CHECK(!host.recordReseatAck(1u, 2u, true, ""));
        host.commitReseat();
        CHECK(host.state() == SessionState::Reseating); // commit blocked while failed

        host.rollbackReseat();
        CHECK(host.state() == SessionState::Active);
        CHECK_EQ(host.epoch(), Epoch{1u});
        CHECK_EQ(host.highestAttemptedEpoch(), Epoch{2u});
        CHECK(!host.beginReseat(2u, 1200, 5000)); // rolled-back epoch never reused
        CHECK(host.beginReseat(host.highestAttemptedEpoch() + 1u, 1200, 5000));
    }

    // 3. Guest rollback preserves previous layout & 4P PartyLayout::operator== matches host vs guest
    {
        SessionConfig gcfg{};
        gcfg.hostTimeoutMs = 5000;
        SessionStateMachine host;
        host.beginArming();
        REQUIRE(host.onBackupVerified(true));
        REQUIRE(host.enterLobby(200ULL, 1u, true));
        host.beginHandshake();
        for (PlayerId id = 1; id <= 4; ++id) {
            REQUIRE(host.addMember(makeMember(id, id, id == 1)));
        }
        host.onHandshakeComplete();
        host.onProfilesExchanged();
        REQUIRE(host.activate());

        SessionStateMachine guest(gcfg);
        guest.beginArming();
        REQUIRE(guest.onBackupVerified(true));
        REQUIRE(guest.enterLobby(200ULL, 2u, false));
        guest.beginHandshake();
        guest.onHandshakeComplete();
        guest.onProfilesExchanged();
        REQUIRE(guest.activate());

        // Host initiates 4P reseat epoch 2
        REQUIRE(host.beginReseat(2u, 100, 5000));
        ReseatPrepareMsg prep4p{};
        prep4p.newEpoch = 2u;
        prep4p.activeHumanCount = host.barrier().pendingLayout.activeHumanCount;
        prep4p.slots = host.barrier().pendingLayout.slots;
        REQUIRE(guest.onReseatPrepareReceived(prep4p, 100));
        for (PlayerId id = 1; id <= 4; ++id) {
            (void)host.recordReseatAck(id, 2u, true, "");
        }
        host.commitReseat();
        guest.commitReseat();
        CHECK(host.layout() == guest.layout());
        CHECK_EQ(guest.layout().activeHumanCount, uint8_t{4});

        // Guest receives a 3P reseat prepare for epoch 3, then rolls back -> previous 4P layout preserved!
        ReseatPrepareMsg prep3p{};
        prep3p.newEpoch = 3u;
        prep3p.activeHumanCount = 3u;
        prep3p.slots[0] = {0u, PartySlotRole::HostArisen, NetId{1u, ActorKind::Arisen, 0u}, 1u};
        prep3p.slots[1] = {1u, PartySlotRole::HostMainPawn, NetId{1u, ActorKind::MainPawn, 0u}, 1u};
        prep3p.slots[2] = {2u, PartySlotRole::GuestArisen, NetId{3u, ActorKind::Arisen, 0u}, 3u};
        prep3p.slots[3] = {3u, PartySlotRole::GuestArisen, NetId{4u, ActorKind::Arisen, 0u}, 4u};
        REQUIRE(guest.onReseatPrepareReceived(prep3p, 200));
        guest.rollbackReseat();
        CHECK(guest.state() == SessionState::Active);
        CHECK_EQ(guest.epoch(), Epoch{2u});
        CHECK_EQ(guest.layout().activeHumanCount, uint8_t{4});
        CHECK_EQ(guest.layout().slots[1].ownerPlayerId, 4u);
        CHECK(guest.layout() == host.layout());

        // 4. Guest host-timeout detected
        guest.recordHostPacketReceived(1000);
        (void)guest.tick(5999);
        CHECK(!guest.isHostTimedOut());
        (void)guest.tick(6000);
        CHECK(guest.isHostTimedOut());
        guest.recordHostPacketReceived(6100);
        CHECK(!guest.isHostTimedOut());

        // 5. completeRestoreToSolo clears localPlayerId / isHost / backupVerified
        host.beginDraining();
        host.beginRestoring();
        host.completeRestoreToSolo();
        CHECK(host.state() == SessionState::Solo);
        CHECK_EQ(host.localPlayerId(), kInvalidPlayerId);
        CHECK(!host.isHost());
        CHECK_EQ(host.sessionId(), SessionId{0});
        CHECK_EQ(host.epoch(), Epoch{0});
        CHECK_EQ(host.highestAttemptedEpoch(), Epoch{0});
        CHECK(host.roster().empty());
        CHECK(!host.enterLobby(200ULL, 1u, true)); // backupVerified cleared
    }
}

TEST_CASE("H13: PreSaveSanitizer rejects dirty PartySaveView, persists disk marker across restart, refuses unsafe exit") {
    namespace fs = std::filesystem;
    const auto uniqueSuffix = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const fs::path markerPath = fs::temp_directory_path() / ("ddcoop_test_dirty_" + uniqueSuffix + ".marker");
    struct MarkerCleanup {
        fs::path path;
        ~MarkerCleanup() {
            std::error_code ec;
            fs::remove(path, ec);
        }
    } cleanup{markerPath};
    {
        std::error_code ec;
        fs::remove(markerPath, ec);
    }

    CanonicalPartySnapshot baseline{};
    baseline.snapshotId = 1;
    baseline.canonicalRentedPawnIds = {11u, 22u};

    // 1. Rejects dirty PartySaveView & refuses exit while WriteInProgress or Faulted
    {
        PreSaveSanitizer san;
        REQUIRE(san.enterCoopSession(baseline));
        std::string err;

        CHECK(!san.beginVanillaSaveWrite(PartySaveView{1u, 2u, {11u, 22u}, true, false}, err));
        CHECK(!err.empty());
        CHECK(san.phase() == SaveSanitizerPhase::Faulted);
        CHECK(!san.exitCoopSession()); // refused while faulted
        CHECK(san.recoverFromFaultAfterVerify());

        CHECK(!san.beginVanillaSaveWrite(PartySaveView{1u, 2u, {11u, 22u}, false, true}, err));
        CHECK(san.phase() == SaveSanitizerPhase::Faulted);
        CHECK(san.recoverFromFaultAfterVerify());

        CHECK(!san.beginVanillaSaveWrite(PartySaveView{1u, 2u, {11u, 99u}, false, false}, err));
        CHECK(san.phase() == SaveSanitizerPhase::Faulted);
        CHECK(san.recoverFromFaultAfterVerify());

        CHECK(san.beginVanillaSaveWrite(PartySaveView{1u, 2u, {11u, 22u}, false, false}, err));
        CHECK(san.phase() == SaveSanitizerPhase::WriteInProgress);
        CHECK(!san.exitCoopSession()); // refused while writing
        CHECK(san.endVanillaSaveWrite(true));
        CHECK(san.exitCoopSession());
    }

    // 2. Persists & detects disk dirty marker across restart
    {
        PreSaveSanitizer crashSession;
        CHECK(crashSession.setDirtyMarkerPath(markerPath.string()));
        CHECK(crashSession.enterCoopSession(baseline));
        CHECK(PreSaveSanitizer::detectDirtyMarkerOnDisk(markerPath.string()));
    }
    {
        CHECK(PreSaveSanitizer::detectDirtyMarkerOnDisk(markerPath.string()));
        PreSaveSanitizer restarted;
        CHECK(restarted.setDirtyMarkerPath(markerPath.string()));
        CHECK(!restarted.enterCoopSession(baseline)); // returns false in Faulted state
        CHECK(restarted.phase() == SaveSanitizerPhase::Faulted);
        CHECK(restarted.riftUploadsBlocked());
        CHECK(!restarted.exitCoopSession());
        CHECK(restarted.recoverFromFaultAfterVerify());
        CHECK(restarted.riftUploadsBlocked()); // still blocked until clean exit
        CHECK(restarted.exitCoopSession());
        CHECK(!restarted.riftUploadsBlocked());
        CHECK(!PreSaveSanitizer::detectDirtyMarkerOnDisk(markerPath.string()));
    }
}

TEST_CASE("H14: reward caps, no fail quest sync, separate dedup spaces, reserve/abort/commit, seed check") {
    ProgressionTracker p(0xABC123ULL);
    p.setRewardCaps(RewardCaps{1000u, 200u, 500u});

    // 1. Reward clamping
    const EnemyKilledMsg bigKill{42ULL, NetId{0u, ActorKind::Enemy, 1u}, 10u, 999999u, 50000u, 99999u, Vec3{}};
    const auto resKill = p.reserveEnemyKilled(bigKill, true);
    REQUIRE(resKill.has_value());
    CHECK_EQ(resKill->arisenXp, 1000u);
    CHECK_EQ(resKill->mainPawnXp, 1000u);
    CHECK_EQ(resKill->arisenDcp, 200u);
    CHECK_EQ(resKill->mainPawnDcp, 200u);
    CHECK_EQ(resKill->gold, 500u);

    // 2. reserve -> abort -> retry -> commit lifecycle (EnemyKilled)
    CHECK_EQ(p.totalArisenXp(), uint64_t{0});
    CHECK(!p.reserveEnemyKilled(bigKill, true).has_value()); // already reserved
    CHECK(p.abortEnemyKilled(42ULL));
    CHECK_EQ(p.totalArisenXp(), uint64_t{0});
    const auto retriedKill = p.reserveEnemyKilled(bigKill, true);
    REQUIRE(retriedKill.has_value());
    CHECK(p.commitEnemyKilled(42ULL));
    CHECK_EQ(p.totalArisenXp(), uint64_t{1000});

    // 3. reserve -> abort -> retry -> commit lifecycle (InstancedLootDrop) + same eventId 42 in Loot space!
    const InstancedLootDropMsg loot{42ULL, 7u, 10u, Vec3{}, 3u};
    const auto resLoot = p.reserveInstancedLootDrop(loot, 2u);
    REQUIRE(resLoot.has_value());
    CHECK(!p.reserveInstancedLootDrop(loot, 2u).has_value()); // pending
    CHECK(p.abortInstancedLootDrop(42ULL));
    CHECK_EQ(p.lootDropsRolled(), size_t{0});
    REQUIRE(p.reserveInstancedLootDrop(loot, 2u).has_value());
    CHECK(p.commitInstancedLootDrop(42ULL));
    CHECK_EQ(p.lootDropsRolled(), size_t{1});

    // 4. Separate Quest dedup space (same eventId 42 succeeds) + no fail (eventKind == 3) in MatchingForwardSafe
    const QuestSyncEventMsg failQuest{99ULL, 5u, 1u, 2u, 3u};
    CHECK(!p.shouldApplyQuestEvent(failQuest, QuestSyncPolicy::MatchingForwardSafe, 1u, true));
    const QuestSyncEventMsg advQuest{42ULL, 5u, 1u, 2u, 1u};
    CHECK(p.shouldApplyQuestEvent(advQuest, QuestSyncPolicy::MatchingForwardSafe, 1u, true));
    p.markQuestEventApplied(42ULL, 5u, 2u);
    CHECK(!p.shouldApplyQuestEvent(advQuest, QuestSyncPolicy::MatchingForwardSafe, 1u, true));

    // 5. resetIfSeedChanged preserves dedup on same seed, resets on different seed
    p.resetIfSeedChanged(0xABC123ULL);
    CHECK_EQ(p.totalArisenXp(), uint64_t{1000});
    CHECK(!p.processEnemyKilled(bigKill, true).has_value());
    p.resetIfSeedChanged(0xDEF456ULL);
    CHECK_EQ(p.totalArisenXp(), uint64_t{0});
    CHECK(p.processEnemyKilled(bigKill, true).has_value());
}

TEST_CASE("H15/H16: bound playback bypass, 4P non-member voice eligibility, cross-guest HitIntent dedup") {
    // 1. 4P non-member voice eligibility returns {false, false}
    const PartyLayout l4 = computeLayout({makeMember(1, 1, true), makeMember(2, 2), makeMember(3, 3), makeMember(4, 4)});
    const auto nonMemberElig = evaluateVoiceEligibility(99u, l4);
    CHECK(!nonMemberElig.liveAiPawnSpeaksNatively);
    CHECK(!nonMemberElig.playerSpeaksWithOwnPawnVoice);
    const auto invalidElig = evaluateVoiceEligibility(kInvalidPlayerId, l4);
    CHECK(!invalidElig.liveAiPawnSpeaksNatively);
    CHECK(!invalidElig.playerSpeaksWithOwnPawnVoice);

    // 2. Bound playback bypass tokens (speaker, lineKey, expiresAtTick)
    VoiceArbiter arbiter;
    arbiter.registerProfile(VoiceProfile{1u, "Host", "Serene", 7u, 0, 1u, 2u, 1u, {}});
    const VoiceIntentMsg vi{1u, 10u, 5555ULL, VoiceTriggerClass::AreaEntered, VoicePriority::Discovery,
                            NetId{1u, ActorKind::Arisen, 0u}, 0u, false};
    const auto grant = arbiter.submitIntent(vi, l4, 100u);
    REQUIRE(grant.has_value());
    // Not auto-registered in submitIntent
    CHECK(!arbiter.consumePlaybackBypass(1u, 5555ULL, grant->bypassToken, 100u));

    arbiter.registerPlaybackBypass(1u, 5555ULL, grant->bypassToken, 150u);
    CHECK(!arbiter.consumePlaybackBypass(2u, 5555ULL, grant->bypassToken, 110u));  // wrong speaker
    CHECK(!arbiter.consumePlaybackBypass(1u, 9999ULL, grant->bypassToken, 110u));  // wrong lineKey
    CHECK(!arbiter.consumePlaybackBypass(1u, 5555ULL, grant->bypassToken, 150u));  // expired at >= expiresAtTick

    arbiter.registerPlaybackBypass(1u, 5555ULL, 888u, 150u);
    CHECK(arbiter.consumePlaybackBypass(1u, 5555ULL, 888u, 149u));
    CHECK(!arbiter.consumePlaybackBypass(1u, 5555ULL, 888u, 149u));

    // 3. Cross-guest HitIntent dedup keyed by (ownerPlayerId, attackEventId)
    EnemyAuthorityRegistry reg;
    const NetId enemyId{0u, ActorKind::Enemy, 1u};
    EnemySnapshotMsg enemy{};
    enemy.enemyNetId = enemyId;
    enemy.hp = 1000.0f;
    enemy.maxHp = 1000.0f;
    enemy.flags = 1u;
    reg.upsertEnemy(enemy);

    const HitIntentMsg hitP2{1ULL, NetId{2u, ActorKind::Arisen, 0u}, enemyId, 10u, 1u, 100.0f, Vec3{}};
    const HitIntentMsg hitP3{1ULL, NetId{3u, ActorKind::Arisen, 0u}, enemyId, 10u, 1u, 150.0f, Vec3{}};
    const auto d2 = reg.validateAndApplyHit(hitP2);
    REQUIRE(d2.has_value());
    CHECK_NEAR(d2->newHp, 900.0f, 1e-4);
    const auto d3 = reg.validateAndApplyHit(hitP3);
    REQUIRE(d3.has_value());
    CHECK_NEAR(d3->newHp, 750.0f, 1e-4);
    CHECK(!reg.validateAndApplyHit(hitP2).has_value()); // duplicate from P2 rejected
}

TEST_CASE("Opus High 3: Guest acked ReseatPrepare survives tick() past 5000ms and commits cleanly") {
    SessionConfig hostCfg{};
    SessionStateMachine host(hostCfg);
    host.beginArming();
    REQUIRE(host.onBackupVerified(true));
    REQUIRE(host.enterLobby(300ULL, 1u, true));
    host.beginHandshake();
    for (PlayerId id = 1; id <= 4; ++id) {
        REQUIRE(host.addMember(makeMember(id, id, id == 1)));
    }
    host.onHandshakeComplete();
    host.onProfilesExchanged();
    REQUIRE(host.activate());

    SessionConfig guestCfg{};
    guestCfg.hostTimeoutMs = 10000;
    SessionStateMachine guest(guestCfg);
    guest.beginArming();
    REQUIRE(guest.onBackupVerified(true));
    REQUIRE(guest.enterLobby(300ULL, 2u, false));
    guest.beginHandshake();
    guest.onHandshakeComplete();
    guest.onProfilesExchanged();
    REQUIRE(guest.activate());

    // Host begins reseat at t=1000 with 5000ms deadline
    REQUIRE(host.beginReseat(2u, 1000, 5000));
    ReseatPrepareMsg prep{};
    prep.newEpoch = 2u;
    prep.activeHumanCount = host.barrier().pendingLayout.activeHumanCount;
    prep.slots = host.barrier().pendingLayout.slots;

    REQUIRE(guest.onReseatPrepareReceived(prep, 1000));
    guest.markLocalReseatAcked();
    CHECK(guest.barrier().localGuestAcked);

    // Advance guest clock past 5000ms timeout (t=7000, t=9000) -> barrier stays valid (NOT failed)
    (void)guest.tick(7000);
    CHECK(guest.state() == SessionState::Reseating);
    CHECK(guest.barrier().active);
    CHECK(!guest.barrier().failed);
    CHECK(!guest.checkBarrierTimeout(9000));
    (void)guest.tick(9000);
    CHECK(!guest.barrier().failed);

    // Late host ReseatCommit succeeds on both host and guest and matches layouts
    for (PlayerId id = 1; id <= 4; ++id) {
        (void)host.recordReseatAck(id, 2u, true, "");
    }
    CHECK(host.commitReseat());
    CHECK(guest.commitReseat());
    CHECK(host.state() == SessionState::Active);
    CHECK(guest.state() == SessionState::Active);
    CHECK_EQ(guest.epoch(), host.epoch());
    CHECK(host.layout() == guest.layout());
}

TEST_CASE("Opus Mediums (game): non-member voice eligibility in 1P-3P & bounded processedAttackIds_ eviction") {
    // 1. Non-member voice eligibility returns {false, false} in 1P, 2P, and 3P
    const PartyLayout l1 = computeLayout({makeMember(1, 1, true)});
    const PartyLayout l2 = computeLayout({makeMember(1, 1, true), makeMember(2, 2)});
    const PartyLayout l3 = computeLayout({makeMember(1, 1, true), makeMember(2, 2), makeMember(3, 3)});

    for (const auto& layout : {l1, l2, l3}) {
        const auto e99 = evaluateVoiceEligibility(99u, layout, false);
        CHECK(!e99.liveAiPawnSpeaksNatively);
        CHECK(!e99.playerSpeaksWithOwnPawnVoice);
        const auto e99Host = evaluateVoiceEligibility(99u, layout, true);
        CHECK(!e99Host.liveAiPawnSpeaksNatively);
        CHECK(!e99Host.playerSpeaksWithOwnPawnVoice);
        const auto eInv = evaluateVoiceEligibility(kInvalidPlayerId, layout, false);
        CHECK(!eInv.liveAiPawnSpeaksNatively);
        CHECK(!eInv.playerSpeaksWithOwnPawnVoice);
    }
    const auto e4In3p = evaluateVoiceEligibility(4u, l3, false);
    CHECK(!e4In3p.liveAiPawnSpeaksNatively);
    CHECK(!e4In3p.playerSpeaksWithOwnPawnVoice);

    // 2. Bounded FIFO eviction on EnemyAuthorityRegistry::processedAttackIds_ (cap 8192)
    EnemyAuthorityRegistry reg;
    const NetId enemyId{0u, ActorKind::Enemy, 99u};
    EnemySnapshotMsg enemy{};
    enemy.enemyNetId = enemyId;
    enemy.hp = 10000000.0f;
    enemy.maxHp = 10000000.0f;
    enemy.flags = 1u;
    reg.upsertEnemy(enemy);

    const NetId attacker{2u, ActorKind::Arisen, 0u};
    // First attackEventId = 1
    REQUIRE(reg.validateAndApplyHit(HitIntentMsg{1ULL, attacker, enemyId, 1u, 1u, 1.0f, Vec3{}}).has_value());
    CHECK(!reg.validateAndApplyHit(HitIntentMsg{1ULL, attacker, enemyId, 1u, 1u, 1.0f, Vec3{}}).has_value());

    // Push 8192 more distinct attack IDs (2..8193) -> total 8193, evicting ID 1
    for (EventId id = 2; id <= 8193; ++id) {
        REQUIRE(reg.validateAndApplyHit(HitIntentMsg{id, attacker, enemyId, 1u, 1u, 1.0f, Vec3{}}).has_value());
    }

    // ID 2 and ID 8193 are still within the 8192 window -> still deduplicated
    CHECK(!reg.validateAndApplyHit(HitIntentMsg{2ULL, attacker, enemyId, 1u, 1u, 1.0f, Vec3{}}).has_value());
    CHECK(!reg.validateAndApplyHit(HitIntentMsg{8193ULL, attacker, enemyId, 1u, 1u, 1.0f, Vec3{}}).has_value());

    // ID 1 was evicted -> no longer leaked forever, accepted again as new if replayed beyond 8192
    CHECK(reg.validateAndApplyHit(HitIntentMsg{1ULL, attacker, enemyId, 1u, 1u, 1.0f, Vec3{}}).has_value());
}

TEST_CASE("Astra E1 (game): loading defaults, fast crash-restart tryReconnect, reconnect-during-reseat, stale enemy tick, critical voice dedup") {
    // 1. SessionConfig loading-screen defaults
    {
        SessionConfig defaults{};
        CHECK_EQ(defaults.idleTimeoutMs, uint64_t{15000});
        CHECK_EQ(defaults.hostTimeoutMs, uint64_t{20000});
    }

    // 2. Fast crash-restart tryReconnect while connected == true & reconnect-during-reseat
    {
        SessionStateMachine host;
        host.beginArming();
        REQUIRE(host.onBackupVerified(true));
        REQUIRE(host.enterLobby(400ULL, 1u, true));
        host.beginHandshake();
        for (PlayerId id = 1; id <= 4; ++id) {
            REQUIRE(host.addMember(makeMember(id, id, id == 1)));
        }
        host.onHandshakeComplete();
        host.onProfilesExchanged();
        REQUIRE(host.activate());

        const PeerId oldPeer2 = host.findMember(2u)->peerId;
        const PeerId newPeer2 = 0x7F0000019999ULL;

        // Wrong or zero reconnect token fails while connected == true without mutating peerId/lastPacketMs
        CHECK(!host.tryReconnect(2u, 9999ULL, newPeer2, 2500));
        CHECK(!host.tryReconnect(2u, 0ULL, newPeer2, 2500));
        REQUIRE(host.findMember(2u) != nullptr);
        CHECK_EQ(host.findMember(2u)->peerId, oldPeer2);
        CHECK_EQ(host.findMember(2u)->lastPacketMs, uint64_t{1000});
        CHECK(!host.isLayoutDirty());

        // Matching non-zero token succeeds immediately while connected == true
        CHECK(host.tryReconnect(2u, 1002ULL, newPeer2, 2500));
        REQUIRE(host.findMember(2u) != nullptr);
        CHECK(host.findMember(2u)->connected);
        CHECK(!host.findMember(2u)->seatHeld);
        CHECK_EQ(host.findMember(2u)->peerId, newPeer2);
        CHECK_EQ(host.findMember(2u)->lastPacketMs, uint64_t{2500});
        CHECK(host.isLayoutDirty());

        // Reconnect-during-reseat marks layoutDirty and fails barrier with "member_reconnected_during_reseat"
        REQUIRE(host.beginReseat(2u, 3000, 5000));
        CHECK(host.state() == SessionState::Reseating);
        const PeerId newPeer2Again = 0x7F000001AAAAULL;
        CHECK(host.tryReconnect(2u, 1002ULL, newPeer2Again, 3100));
        CHECK(host.isLayoutDirty());
        CHECK(host.barrier().failed);
        CHECK_EQ(host.barrier().failureReason, std::string("member_reconnected_during_reseat"));
        CHECK(!host.commitReseat());

        host.rollbackReseat();
        CHECK(host.state() == SessionState::Active);
        CHECK_EQ(host.epoch(), Epoch{1u});
        CHECK_EQ(host.highestAttemptedEpoch(), Epoch{2u});

        // Host restarts cleanly with highestAttemptedEpoch() + 1 and commits
        const Epoch nextEpoch = host.highestAttemptedEpoch() + 1u;
        CHECK_EQ(nextEpoch, Epoch{3u});
        REQUIRE(host.beginReseat(nextEpoch, 3200, 5000));
        for (PlayerId id = 1; id <= 4; ++id) {
            (void)host.recordReseatAck(id, nextEpoch, true, "");
        }
        CHECK(host.commitReseat());
        CHECK_EQ(host.epoch(), Epoch{3u});
        CHECK(!host.isLayoutDirty());
    }

    // 3. EnemyAuthorityRegistry::upsertEnemy ignores stale snapshot with tick < existing.tick
    {
        EnemyAuthorityRegistry reg;
        const NetId enemyId{0u, ActorKind::Enemy, 42u};
        EnemySnapshotMsg snap50{};
        snap50.enemyNetId = enemyId;
        snap50.tick = 50u;
        snap50.hp = 800.0f;
        snap50.maxHp = 1000.0f;
        snap50.flags = 1u;
        reg.upsertEnemy(snap50);

        EnemySnapshotMsg stale40 = snap50;
        stale40.tick = 40u;
        stale40.hp = 999.0f;
        reg.upsertEnemy(stale40);
        REQUIRE(reg.findEnemy(enemyId) != nullptr);
        CHECK_EQ(reg.findEnemy(enemyId)->tick, SimTick{50u});
        CHECK_NEAR(reg.findEnemy(enemyId)->hp, 800.0f, 1e-4);

        EnemySnapshotMsg newer51 = snap50;
        newer51.tick = 51u;
        newer51.hp = 700.0f;
        reg.upsertEnemy(newer51);
        CHECK_EQ(reg.findEnemy(enemyId)->tick, SimTick{51u});
        CHECK_NEAR(reg.findEnemy(enemyId)->hp, 700.0f, 1e-4);
    }

    // 4. VoiceArbiter drops exact duplicate (ownerPlayerId, utteranceId) even for VoicePriority::Critical
    {
        const PartyLayout l4 = computeLayout({makeMember(1, 1, true), makeMember(2, 2), makeMember(3, 3), makeMember(4, 4)});
        VoiceArbiter arbiter;
        arbiter.registerProfile(VoiceProfile{2u, "Guest2", "Rook", 8u, 0, 1u, 2u, 1u, {}});

        const VoiceIntentMsg crit1{
            2u, 777u, 9001ULL, VoiceTriggerClass::CriticalWarning, VoicePriority::Critical,
            NetId{1u, ActorKind::Arisen, 0u}, 0u, false};
        const auto g1 = arbiter.submitIntent(crit1, l4, 100u);
        REQUIRE(g1.has_value());

        arbiter.tick(300u);
        CHECK(!arbiter.isChannelBusy());

        // Exact duplicate (ownerPlayerId=2, utteranceId=777) dropped even though priority is Critical
        CHECK(!arbiter.submitIntent(crit1, l4, 300u).has_value());

        // Distinct utteranceId for same player with Critical priority succeeds
        const VoiceIntentMsg crit2{
            2u, 778u, 9002ULL, VoiceTriggerClass::CriticalWarning, VoicePriority::Critical,
            NetId{1u, ActorKind::Arisen, 0u}, 0u, false};
        CHECK(arbiter.submitIntent(crit2, l4, 300u).has_value());
    }
}
