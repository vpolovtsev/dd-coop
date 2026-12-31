#include "test_harness.hpp"

#include "ddcoop/ingress.hpp"
#include "ddcoop/platform/udp_loopback.hpp"
#include "ddcoop/protocol.hpp"
#include "ddcoop/reliability.hpp"
#include "ddcoop/serialization.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <limits>
#include <random>
#include <span>
#include <string>
#include <vector>

using namespace ddcoop;

namespace {

template <typename MsgT>
void checkRoundTrip(const MsgT& in, MessageType expectedType) {
    BinaryWriter w(256);
    encodeMessage(w, in);
    BinaryReader r(w.view());
    MessageType mt = MessageType::Invalid;
    REQUIRE(readMessageType(r, mt));
    CHECK(mt == expectedType);

    MsgT out{};
    REQUIRE(decodeMessage(r, out));
    CHECK_EQ(r.remaining(), size_t{0});
    CHECK(r.ok());
}

} // namespace

TEST_CASE("serialization: primitives, endianness, patch, crc32, bounds") {
    BinaryWriter w;
    w.writeU8(0xABu);
    w.writeU16(0x1234u);
    w.writeU32(0x12345678u);
    w.writeU64(0x0102030405060708ULL);
    w.writeI16(-1234);
    w.writeI32(-987654);
    w.writeI64(-1234567890123LL);
    w.writeBool(true);
    w.writeBool(false);
    w.writeF32(-42.5f);
    w.writeVec3(Vec3{1.5f, -2.5f, 3.25f});
    w.writeQuat(Quat{0.1f, 0.2f, 0.3f, 0.9f});
    w.writeNetId(NetId{7u, ActorKind::MainPawn, 12u});
    const std::array<std::byte, 3> raw = {std::byte{0xDE}, std::byte{0xAD}, std::byte{0xEF}};
    w.writeBytes(raw);
    CHECK(w.writeString("hello_ddcoop", 64));

    // Check explicit little-endian encoding for first u16 and u32
    const auto& buf = w.buffer();
    CHECK_EQ(static_cast<uint8_t>(buf[0]), 0xABu);
    CHECK_EQ(static_cast<uint8_t>(buf[1]), 0x34u);
    CHECK_EQ(static_cast<uint8_t>(buf[2]), 0x12u);
    CHECK_EQ(static_cast<uint8_t>(buf[3]), 0x78u);
    CHECK_EQ(static_cast<uint8_t>(buf[4]), 0x56u);
    CHECK_EQ(static_cast<uint8_t>(buf[5]), 0x34u);
    CHECK_EQ(static_cast<uint8_t>(buf[6]), 0x12u);

    // patchU16 / patchU32
    CHECK(w.patchU16(1, 0xCAFEu));
    CHECK(w.patchU32(3, 0xBEEF1337u));
    CHECK(!w.patchU16(w.size() - 1, 1u));
    CHECK(!w.patchU32(w.size() - 3, 1u));

    BinaryReader r(w.view());
    uint8_t u8 = 0;
    uint16_t u16 = 0;
    uint32_t u32 = 0;
    uint64_t u64 = 0;
    int16_t i16 = 0;
    int32_t i32 = 0;
    int64_t i64 = 0;
    bool b1 = false, b2 = true;
    float f32 = 0.0f;
    Vec3 v3{};
    Quat q{};
    NetId nid{};
    std::vector<std::byte> rb;
    std::string s;

    REQUIRE(r.readU8(u8));
    REQUIRE(r.readU16(u16));
    REQUIRE(r.readU32(u32));
    REQUIRE(r.readU64(u64));
    REQUIRE(r.readI16(i16));
    REQUIRE(r.readI32(i32));
    REQUIRE(r.readI64(i64));
    REQUIRE(r.readBool(b1));
    REQUIRE(r.readBool(b2));
    REQUIRE(r.readF32(f32));
    REQUIRE(r.readVec3(v3));
    REQUIRE(r.readQuat(q));
    REQUIRE(r.readNetId(nid));
    REQUIRE(r.readBytes(3, rb));
    REQUIRE(r.readString(s, 64));

    CHECK_EQ(u8, uint8_t{0xABu});
    CHECK_EQ(u16, uint16_t{0xCAFEu});
    CHECK_EQ(u32, uint32_t{0xBEEF1337u});
    CHECK_EQ(u64, uint64_t{0x0102030405060708ULL});
    CHECK_EQ(i16, int16_t{-1234});
    CHECK_EQ(i32, int32_t{-987654});
    CHECK_EQ(i64, int64_t{-1234567890123LL});
    CHECK(b1);
    CHECK(!b2);
    CHECK_NEAR(f32, -42.5f, 1e-6);
    CHECK_NEAR(v3.x, 1.5f, 1e-6);
    CHECK_NEAR(v3.y, -2.5f, 1e-6);
    CHECK_NEAR(v3.z, 3.25f, 1e-6);
    CHECK_NEAR(q.w, 0.9f, 1e-6);
    CHECK(nid == (NetId{7u, ActorKind::MainPawn, 12u}));
    CHECK(rb == std::vector<std::byte>(raw.begin(), raw.end()));
    CHECK_EQ(s, std::string("hello_ddcoop"));
    CHECK_EQ(r.remaining(), size_t{0});

    // CRC32 standard test vector "123456789" -> 0xCBF43926
    const char* vec = "123456789";
    CHECK_EQ(crc32(std::as_bytes(std::span<const char>(vec, 9))), 0xCBF43926u);
    CHECK_EQ(crc32(std::span<const std::byte>{}), 0x00000000u);

    // Bounds & error failures
    BinaryWriter smallW;
    CHECK(!smallW.writeString("too_long_string", 4));
    smallW.writeU16(20u);
    smallW.writeU8(1u);
    BinaryReader rErr(smallW.view());
    std::string outS;
    CHECK(!rErr.readString(outS, 8));
    CHECK(rErr.error() == CodecError::StringTooLong);

    const std::array<std::byte, 1> badBool = {std::byte{2}};
    BinaryReader rBool(badBool);
    bool bv = false;
    CHECK(!rBool.readBool(bv));
    CHECK(rBool.error() == CodecError::InvalidEnum);

    const std::array<std::byte, 2> shortU32 = {std::byte{1}, std::byte{2}};
    BinaryReader rShort(shortU32);
    uint32_t u32Out = 0;
    CHECK(!rShort.readU32(u32Out));
    CHECK(rShort.error() == CodecError::BufferUnderflow);
}

TEST_CASE("protocol: all 27 message round-trips and header validation") {
    {
        PacketHeader h{kProtocolMagic, kProtocolVersion, 999ULL, 5u, Channel::Events, 3u, 11u, 10u, 0xFFu, 0u, 0xCAFE1234u, 0xBEEF5678u};
        BinaryWriter w;
        encodeHeader(h, w);
        CHECK_EQ(PacketHeader::kEncodedSize, size_t{42});
        CHECK_EQ(w.size(), PacketHeader::kEncodedSize);
        BinaryReader r(w.view());
        PacketHeader out{};
        REQUIRE(decodeHeader(r, out));
        CHECK_EQ(out.sessionId, 999ULL);
        CHECK_EQ(out.epoch, 5u);
        CHECK(out.channel == Channel::Events);
        CHECK_EQ(out.seq, 11u);
        CHECK_EQ(out.ack, 10u);
        CHECK_EQ(out.ackBits, 0xFFu);
        CHECK_EQ(out.connectionNonce, 0xCAFE1234u);
        CHECK_EQ(out.peerConnectionNonce, 0xBEEF5678u);
    }

    {
        HelloMsg m{};
        m.build.game = GameId::DD1_DarkArisen;
        m.build.exeSha256.fill(0x5Au);
        m.build.modVersion = 3u;
        m.playerName = "Arisen";
        m.versionTag = "v1";
        m.reconnectToken = 42ULL;
        checkRoundTrip(m, MessageType::Hello);
    }
    checkRoundTrip(WelcomeMsg{10ULL, 2u, 33ULL, 44ULL, 5u, 600u}, MessageType::Welcome);
    checkRoundTrip(RejectMsg{7u, "Version mismatch"}, MessageType::Reject);
    {
        CharacterProfileMsg m{2u, ActorKind::Arisen, "P2", 30u, 5u, {1u, 2u}, {3u, 4u}, {std::byte{9}, std::byte{8}}, 42u};
        checkRoundTrip(m, MessageType::CharacterProfile);
    }
    {
        PawnVoiceProfileMsg m{2u, "Rook", 14u, -32, 1u, 2u, 3u, {std::byte{0xFF}}};
        checkRoundTrip(m, MessageType::PawnVoiceProfile);
    }
    checkRoundTrip(StageReadyMsg{2u, 3u, 404u}, MessageType::StageReady);
    {
        ReseatPrepareMsg m{};
        m.newEpoch = 4u;
        m.activeHumanCount = 3u;
        m.slots[0] = {0u, PartySlotRole::HostArisen, NetId{1u, ActorKind::Arisen, 0u}, 1u};
        m.slots[1] = {1u, PartySlotRole::HostMainPawn, NetId{1u, ActorKind::MainPawn, 0u}, 1u};
        m.slots[2] = {2u, PartySlotRole::GuestArisen, NetId{2u, ActorKind::Arisen, 0u}, 2u};
        m.slots[3] = {3u, PartySlotRole::GuestArisen, NetId{3u, ActorKind::Arisen, 0u}, 3u};
        checkRoundTrip(m, MessageType::ReseatPrepare);
    }
    checkRoundTrip(ReseatAckMsg{4u, 2u, true, ""}, MessageType::ReseatAck);
    checkRoundTrip(ReseatCommitMsg{4u}, MessageType::ReseatCommit);
    checkRoundTrip(ReseatRollbackMsg{3u, "timeout"}, MessageType::ReseatRollback);
    checkRoundTrip(PingMsg{77u, 123456ULL}, MessageType::Ping);
    checkRoundTrip(PongMsg{77u, 123456ULL, 999u}, MessageType::Pong);
    checkRoundTrip(LeaveNoticeMsg{2u, 0u}, MessageType::LeaveNotice);
    checkRoundTrip(StageTransitionBarrierMsg{3u, 100u, 5u, true}, MessageType::StageTransitionBarrier);
    checkRoundTrip(ReconnectRequestMsg{10ULL, 2u, 999ULL}, MessageType::ReconnectRequest);

    checkRoundTrip(ActorSnapshotMsg{
        NetId{1u, ActorKind::Arisen, 0u}, 50u, Vec3{1, 2, 3}, Vec3{0, 1, 0},
        Quat{0, 0, 0, 1}, 2u, 10u, 45u, 100.0f, 120.0f, 80.0f, 100.0f, 3u,
        MotionSample{101u, 202u, 12.5f, 1.0f, 1u},
        MotionSample{103u, 204u, 3.0f, 1.25f, 5u},
        4u, 9u, 200u}, MessageType::ActorSnapshot);
    checkRoundTrip(ActionEventMsg{
        NetId{2u, ActorKind::Arisen, 0u}, 55u, 2u, 60u, Vec3{0, 0, 1}}, MessageType::ActionEvent);
    checkRoundTrip(ClimbStateMsg{
        NetId{2u, ActorKind::Arisen, 0u}, NetId{0u, ActorKind::Enemy, 1u}, 14u, Vec3{0.1f, 0.2f, 0.3f}, true}, MessageType::ClimbState);
    checkRoundTrip(EnemySnapshotMsg{
        NetId{0u, ActorKind::Enemy, 1u}, 99u, 51u, Vec3{5, 0, 5}, Vec3{0, 0, 0},
        Quat{0, 0, 0, 1}, 3u, 20u, 500.0f, 500.0f, 1u,
        MotionSample{55u, 66u, 4.2f, 1.0f, 1u}}, MessageType::EnemySnapshot);
    checkRoundTrip(WorldStateSyncMsg{
        7u, 12, 14, 30, 3u, Vec3{10.0f, 20.0f, 30.0f}, Quat{0, 0, 0, 1}, 200u, 7u}, MessageType::WorldStateSync);
    checkRoundTrip(DialogueEventMsg{
        9100ULL, 55u, 0u, 777u, 888u,
        {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16},
        42u, "Captain Brant", "Meet me at the tavern.", 6000u}, MessageType::DialogueEvent);
    checkRoundTrip(ItemPickupDupMsg{9200ULL, 2u, 1042, 3, 2u}, MessageType::ItemPickupDup);
    checkRoundTrip(RewardDupMsg{9300ULL, 2u, 1u, 1200u, 300u}, MessageType::RewardDup);
    checkRoundTrip(HitIntentMsg{
        8001ULL, NetId{2u, ActorKind::Arisen, 0u}, NetId{0u, ActorKind::Enemy, 1u}, 12u, 3u, 250.0f, Vec3{5, 1, 5}}, MessageType::HitIntent);
    checkRoundTrip(DamageAppliedMsg{
        8001ULL, NetId{2u, ActorKind::Arisen, 0u}, NetId{0u, ActorKind::Enemy, 1u}, 250.0f, 250.0f, 1u}, MessageType::DamageApplied);

    checkRoundTrip(EnemyKilledMsg{
        9001ULL, NetId{0u, ActorKind::Enemy, 1u}, 99u, 500u, 120u, 300u, Vec3{5, 0, 5}}, MessageType::EnemyKilled);
    checkRoundTrip(InstancedLootDropMsg{
        9002ULL, 77u, 99u, Vec3{5, 0, 5}, 123u}, MessageType::InstancedLootDrop);
    checkRoundTrip(QuestSyncEventMsg{9003ULL, 10u, 1u, 2u, 1u}, MessageType::QuestSyncEvent);

    {
        VoiceIntentMsg vi{2u, 11u, 9999ULL, VoiceTriggerClass::WeaknessHit, VoicePriority::Combat, NetId{0u, ActorKind::Enemy, 1u}, 500u, false};
        checkRoundTrip(vi, MessageType::VoiceIntent);
        VoiceGrantMsg vg{vi, 450u, 33u, 7u, 10, "P2 (Pawn2)"};
        checkRoundTrip(vg, MessageType::VoiceGrant);
    }
    checkRoundTrip(BulkChunkMsg{1u, 4u, 0u, 2u, 1500u, 0x12345678u, {std::byte{1}, std::byte{2}}}, MessageType::BulkChunk);
}

TEST_CASE("protocol: 10000 seeded random fuzz mutations never crash or UB") {
    std::vector<std::vector<std::byte>> corpus;
    auto addMsg = [&](const auto& m) {
        BinaryWriter w(128);
        encodeMessage(w, m);
        corpus.push_back(w.take());
    };
    {
        BinaryWriter hw(64);
        encodeHeader(PacketHeader{kProtocolMagic, kProtocolVersion, 1ULL, 1u, Channel::Bulk, 0u, 1u, 0u, 0u, 0u}, hw);
        corpus.push_back(hw.take());
    }
    addMsg(HelloMsg{});
    addMsg(CharacterProfileMsg{1u, ActorKind::Arisen, "A", 10u, 1u, {1u}, {2u}, {std::byte{3}}});
    addMsg(ReseatPrepareMsg{});
    addMsg(QuestSyncEventMsg{1ULL, 2u, 0u, 1u, 1u});
    addMsg(WorldStateSyncMsg{});
    addMsg(DialogueEventMsg{1ULL, 2u, 0u, 3u, 4u, {}, 5u, "NPC", "Hello", 4000u});
    addMsg(ItemPickupDupMsg{1ULL, 2u, 10, 1, 1u});
    addMsg(RewardDupMsg{1ULL, 2u, 0u, 50u, 0u});
    addMsg(VoiceGrantMsg{});
    addMsg(BulkChunkMsg{1u, 4u, 0u, 1u, 3u, 0u, {std::byte{1}, std::byte{2}, std::byte{3}}});

    std::mt19937_64 rng(0xF00DCAFE12345678ULL);
    for (int iter = 0; iter < 10000; ++iter) {
        std::vector<std::byte> buf = corpus[static_cast<size_t>(rng() % corpus.size())];
        const uint64_t mode = rng() % 4u;
        if (mode == 0 && !buf.empty()) {
            // Random truncation
            const size_t newLen = static_cast<size_t>(rng() % buf.size());
            buf.resize(newLen);
        } else if (mode == 1 && !buf.empty()) {
            // Random single/multi-byte corruption
            const size_t flips = 1u + static_cast<size_t>(rng() % 4u);
            for (size_t f = 0; f < flips; ++f) {
                const size_t idx = static_cast<size_t>(rng() % buf.size());
                buf[idx] = static_cast<std::byte>(rng() & 0xFFu);
            }
        } else if (mode == 2) {
            // Totally random bytes
            const size_t len = static_cast<size_t>(rng() % 96u);
            buf.resize(len);
            for (size_t j = 0; j < len; ++j) {
                buf[j] = static_cast<std::byte>(rng() & 0xFFu);
            }
        } else if (buf.size() >= 2) {
            // Corrupt enum / length bytes
            buf[rng() % buf.size()] = std::byte{0xFF};
        }

        PacketHeader hdr{};
        {
            BinaryReader hr(buf);
            (void)decodeHeader(hr, hdr);
        }
        {
            BinaryReader r(buf);
            MessageType mt = MessageType::Invalid;
            if (readMessageType(r, mt)) {
                switch (mt) {
                case MessageType::Hello: { HelloMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::Welcome: { WelcomeMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::Reject: { RejectMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::CharacterProfile: { CharacterProfileMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::PawnVoiceProfile: { PawnVoiceProfileMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::StageReady: { StageReadyMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::ReseatPrepare: { ReseatPrepareMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::ReseatAck: { ReseatAckMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::ReseatCommit: { ReseatCommitMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::ReseatRollback: { ReseatRollbackMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::Ping: { PingMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::Pong: { PongMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::LeaveNotice: { LeaveNoticeMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::StageTransitionBarrier: { StageTransitionBarrierMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::ReconnectRequest: { ReconnectRequestMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::ActorSnapshot: { ActorSnapshotMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::ActionEvent: { ActionEventMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::ClimbState: { ClimbStateMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::EnemySnapshot: { EnemySnapshotMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::HitIntent: { HitIntentMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::DamageApplied: { DamageAppliedMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::EnemyKilled: { EnemyKilledMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::InstancedLootDrop: { InstancedLootDropMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::QuestSyncEvent: { QuestSyncEventMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::WorldStateSync: { WorldStateSyncMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::DialogueEvent: { DialogueEventMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::ItemPickupDup: { ItemPickupDupMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::RewardDup: { RewardDupMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::VoiceIntent: { VoiceIntentMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::VoiceGrant: { VoiceGrantMsg m{}; (void)decodeMessage(r, m); break; }
                case MessageType::BulkChunk: { BulkChunkMsg m{}; (void)decodeMessage(r, m); break; }
                default: break;
                }
            }
        }
    }
    CHECK(true);
}

TEST_CASE("reliability: seq wraparound, ack/ackBits, State, Events reorder/dedup, Bulk chunk+CRC+resend") {
    // Wraparound math
    CHECK(seqGreaterThan(0u, 0xFFFFFFFFu));
    CHECK(seqGreaterThan(5u, 0xFFFFFFFEu));
    CHECK(!seqGreaterThan(0xFFFFFFFFu, 0u));
    CHECK(!seqGreaterThan(42u, 42u));

    AckState ack{};
    ack.recordReceived(0xFFFFFFFEu);
    ack.recordReceived(0u);
    ack.recordReceived(1u);
    CHECK(ack.isAcked(1u, ack.remoteSeq, ack.remoteAckBits));
    CHECK(ack.isAcked(0u, ack.remoteSeq, ack.remoteAckBits));
    CHECK(ack.isAcked(0xFFFFFFFEu, ack.remoteSeq, ack.remoteAckBits));
    CHECK(!ack.isAcked(2u, ack.remoteSeq, ack.remoteAckBits));

    PeerReliabilityChannel tx(100ULL, 1u);
    PeerReliabilityChannel rx(100ULL, 1u);

    // State 32-packet reorder window: within 32 accepted, >32 dropped as stale
    const auto s1 = tx.packState(std::array<std::byte, 1>{std::byte{1}});
    const auto s2 = tx.packState(std::array<std::byte, 1>{std::byte{2}});
    auto r2 = rx.onReceive(s2, 10);
    CHECK(r2.valid && !r2.staleState && r2.statePayload.size() == 1);
    auto r1 = rx.onReceive(s1, 20);
    CHECK(r1.valid && !r1.staleState && r1.statePayload.size() == 1);
    std::vector<std::byte> s35;
    for (int i = 0; i < 33; ++i) {
        s35 = tx.packState(std::array<std::byte, 1>{std::byte{3}});
    }
    auto r35 = rx.onReceive(s35, 25);
    CHECK(r35.valid && !r35.staleState);
    auto r1Stale = rx.onReceive(s1, 26);
    CHECK(r1Stale.valid && r1Stale.staleState);

    // Events out-of-order reassembly & duplicate suppression
    const auto e1 = tx.enqueueEvent(std::array<std::byte, 1>{std::byte{10}}, 30);
    const auto e2 = tx.enqueueEvent(std::array<std::byte, 1>{std::byte{20}}, 31);
    const auto e3 = tx.enqueueEvent(std::array<std::byte, 1>{std::byte{30}}, 32);

    auto re3 = rx.onReceive(e3, 40);
    CHECK(re3.valid && re3.orderedEvents.empty());
    CHECK_EQ(rx.bufferedReorderCount(), size_t{1});

    auto re2 = rx.onReceive(e2, 41);
    CHECK(re2.valid && re2.orderedEvents.empty());
    CHECK_EQ(rx.bufferedReorderCount(), size_t{2});

    // Duplicate e2 before e1 arrives
    auto re2Dup = rx.onReceive(e2, 42);
    CHECK(re2Dup.valid && re2Dup.duplicate);

    auto re1 = rx.onReceive(e1, 43);
    REQUIRE(re1.valid && re1.orderedEvents.size() == 3);
    CHECK_EQ(static_cast<uint8_t>(re1.orderedEvents[0].payload[0]), 10u);
    CHECK_EQ(static_cast<uint8_t>(re1.orderedEvents[1].payload[0]), 20u);
    CHECK_EQ(static_cast<uint8_t>(re1.orderedEvents[2].payload[0]), 30u);

    // Duplicate e1 after delivery
    auto re1Dup = rx.onReceive(e1, 44);
    CHECK(re1Dup.valid && re1Dup.duplicate);

    // Bulk fragmentation + CRC check + retransmission on simulated packet drop
    std::vector<std::byte> bigPayload(2500);
    for (size_t i = 0; i < bigPayload.size(); ++i) {
        bigPayload[i] = static_cast<std::byte>((i * 73u + 19u) & 0xFFu);
    }

    auto bulkChunks = tx.enqueueBulk(static_cast<uint16_t>(MessageType::CharacterProfile), bigPayload, 100);
    CHECK_EQ(bulkChunks.size(), size_t{3}); // 960 + 960 + 580

    // Deliver chunk 0 and chunk 2, simulate chunk 1 dropped!
    auto rb0 = rx.onReceive(bulkChunks[0], 120);
    CHECK(rb0.valid && rb0.completedBulk.empty());
    auto rb2 = rx.onReceive(bulkChunks[2], 121);
    CHECK(rb2.valid && rb2.completedBulk.empty());

    // Send ACK back from rx to tx via a State packet so tx only keeps chunk 1 unacked
    const auto ackBack = rx.packState(std::array<std::byte, 1>{std::byte{0xFF}});
    (void)tx.onReceive(ackBack, 130);
    CHECK_EQ(tx.inFlightReliableCount(), size_t{1});

    // Advance clock past RTO to trigger retransmission of dropped chunk 1
    const auto resends = tx.collectResends(500);
    REQUIRE(resends.size() == 1);
    auto rb1 = rx.onReceive(resends[0], 510);
    REQUIRE(rb1.valid && rb1.completedBulk.size() == 1);
    CHECK(rb1.completedBulk[0].data == bigPayload);
    CHECK_EQ(rb1.completedBulk[0].innerMessageType, static_cast<uint16_t>(MessageType::CharacterProfile));

    // Corrupted bulk CRC must be dropped and NOT complete
    std::vector<std::byte> badPayload(100, std::byte{0x55});
    auto badChunks = tx.enqueueBulk(static_cast<uint16_t>(MessageType::PawnVoiceProfile), badPayload, 600);
    REQUIRE(badChunks.size() == 1);
    badChunks[0].back() = std::byte{0xAA}; // corrupt last byte
    auto rbBad = rx.onReceive(badChunks[0], 610);
    CHECK(rbBad.valid);
    CHECK(rbBad.completedBulk.empty());
}

namespace {

bool isValidUtf8String(std::string_view s) noexcept {
    size_t i = 0;
    while (i < s.size()) {
        const auto c = static_cast<uint8_t>(s[i]);
        if (c < 0x80) {
            ++i;
            continue;
        }
        if (c < 0xC2 || c > 0xF4) return false;
        const size_t w = c < 0xE0 ? 2 : (c < 0xF0 ? 3 : 4);
        if (i + w > s.size()) return false;
        const auto c1 = static_cast<uint8_t>(s[i + 1]);
        if ((c == 0xE0 && c1 < 0xA0) || (c == 0xED && c1 >= 0xA0) ||
            (c == 0xF0 && c1 < 0x90) || (c == 0xF4 && c1 >= 0x90)) {
            return false;
        }
        for (size_t k = 1; k < w; ++k) {
            if ((static_cast<uint8_t>(s[i + k]) & 0xC0) != 0x80) return false;
        }
        i += w;
    }
    return true;
}

} // namespace

TEST_CASE("H5: 250 pkt/s flood + 256 KB bulk under 15% loss & 150ms latency, maxResends dead-peer, diff==32 ack") {
    // 1. AckState jump of diff == 32 and diff == 33
    {
        AckState ack{};
        ack.recordReceived(10u);
        ack.recordReceived(42u); // diff == 32 -> bit 31 set
        CHECK(ack.isAcked(42u, ack.remoteSeq, ack.remoteAckBits));
        CHECK(ack.isAcked(10u, ack.remoteSeq, ack.remoteAckBits));
        CHECK(!ack.isAcked(11u, ack.remoteSeq, ack.remoteAckBits));
        ack.recordReceived(75u); // diff == 33 -> remoteAckBits cleared
        CHECK(ack.isAcked(75u, ack.remoteSeq, ack.remoteAckBits));
        CHECK(!ack.isAcked(42u, ack.remoteSeq, ack.remoteAckBits));
    }

    // 2. Dead-peer detection when exceeding maxResends
    {
        PeerReliabilityChannel deadTx(100ULL, 1u, 3u);
        deadTx.setMaxResends(3u);
        CHECK(!deadTx.isPeerDead());
        (void)deadTx.enqueueEvent(std::array<std::byte, 1>{std::byte{0x42}}, 0);
        uint64_t t = 0;
        for (int r = 0; r < 3; ++r) {
            t += 2000;
            const auto resends = deadTx.collectResends(t);
            CHECK_EQ(resends.size(), size_t{1});
            CHECK(!deadTx.isPeerDead());
        }
        t += 2000;
        const auto finalResends = deadTx.collectResends(t);
        CHECK(finalResends.empty());
        CHECK(deadTx.isPeerDead());
        CHECK_EQ(deadTx.inFlightReliableCount(), size_t{0});
    }

    // 3. 250 pkt/s reliable flood (500 events over 2s) + 256 KB bulk blob under 15% loss & 150ms latency
    {
        PeerReliabilityChannel tx(777ULL, 1u);
        PeerReliabilityChannel rx(777ULL, 1u);
        tx.setConnectionNonce(0x11112222u);
        rx.setConnectionNonce(0x33334444u);

        struct WirePacket {
            uint64_t deliverAtMs{0};
            std::vector<std::byte> bytes;
        };
        std::deque<WirePacket> txToRx;
        std::deque<WirePacket> rxToTx;
        std::mt19937_64 rng(0x5555AAAA12345678ULL);

        auto sendLossy = [&](std::deque<WirePacket>& q, std::vector<std::byte> bytes, uint64_t nowMs) {
            if (bytes.empty()) return;
            if ((rng() % 100u) < 15u) return; // 15% packet loss
            q.push_back(WirePacket{nowMs + 150u, std::move(bytes)});
        };

        std::vector<std::byte> bigBlob(256u * 1024u);
        for (size_t i = 0; i < bigBlob.size(); ++i) {
            bigBlob[i] = static_cast<std::byte>((i * 131u + 7u) & 0xFFu);
        }

        std::vector<uint32_t> deliveredEvents;
        std::vector<CompletedBulkMessage> completedBlobs;
        bool bulkSent = false;
        uint32_t nextEventId = 0;
        uint64_t lastAckStateMs = 0;
        uint32_t rxSinceLastAck = 0;

        for (uint64_t nowMs = 0; nowMs <= 60000; nowMs += 4) {
            if (nextEventId < 500) {
                BinaryWriter ew(8);
                ew.writeU32(nextEventId++);
                sendLossy(txToRx, tx.enqueueEvent(ew.view(), nowMs), nowMs);
            }
            if (!bulkSent && nowMs >= 100) {
                bulkSent = true;
                auto chunks = tx.enqueueBulk(static_cast<uint16_t>(MessageType::CharacterProfile), bigBlob, nowMs);
                CHECK(chunks.size() <= PeerReliabilityChannel::kReliableSendWindow);
                for (auto& c : chunks) {
                    sendLossy(txToRx, std::move(c), nowMs);
                }
            }

            // Deliver rx -> tx
            while (!rxToTx.empty() && rxToTx.front().deliverAtMs <= nowMs) {
                auto pkt = std::move(rxToTx.front());
                rxToTx.pop_front();
                (void)tx.onReceive(pkt.bytes, nowMs);
            }
            for (auto& pumped : tx.pumpOutbound(nowMs)) {
                sendLossy(txToRx, std::move(pumped), nowMs);
            }
            // Deliver tx -> rx (ack every 8 packets so 32-bit ackBits covers bulk bursts)
            while (!txToRx.empty() && txToRx.front().deliverAtMs <= nowMs) {
                auto pkt = std::move(txToRx.front());
                txToRx.pop_front();
                auto res = rx.onReceive(pkt.bytes, nowMs);
                if (res.valid) {
                    for (const auto& ev : res.orderedEvents) {
                        BinaryReader er(ev.payload);
                        uint32_t id = 0;
                        REQUIRE(er.readU32(id));
                        deliveredEvents.push_back(id);
                    }
                    for (auto& b : res.completedBulk) {
                        completedBlobs.push_back(std::move(b));
                    }
                    if (++rxSinceLastAck >= 8u) {
                        rxSinceLastAck = 0;
                        sendLossy(rxToTx, rx.packState(std::array<std::byte, 1>{std::byte{0xAA}}), nowMs);
                    }
                }
            }

            if (nowMs >= lastAckStateMs + 20) {
                lastAckStateMs = nowMs;
                rxSinceLastAck = 0;
                sendLossy(rxToTx, rx.packState(std::array<std::byte, 1>{std::byte{0xAA}}), nowMs);
                for (auto& resend : tx.collectResends(nowMs)) {
                    sendLossy(txToRx, std::move(resend), nowMs);
                }
            }

            if (deliveredEvents.size() == 500 && completedBlobs.size() == 1 && tx.inFlightReliableCount() == 0) {
                break;
            }
        }

        CHECK(!tx.isPeerDead());
        CHECK_EQ(tx.inFlightReliableCount(), size_t{0});
        REQUIRE(deliveredEvents.size() == 500);
        for (uint32_t i = 0; i < 500; ++i) {
            CHECK_EQ(deliveredEvents[i], i);
        }
        REQUIRE(completedBlobs.size() == 1);
        CHECK(completedBlobs[0].data == bigBlob);
    }
}

TEST_CASE("H6/H7: malicious chunkCount, bulk cap/timeout/dup, oversized event, reorder lookahead cap 256") {
    // 1. 60-byte malicious chunk claiming 65535 chunks rejected immediately
    {
        PeerReliabilityChannel rx(100ULL, 1u);
        PacketHeader h{kProtocolMagic, kProtocolVersion, 100ULL, 1u, Channel::Bulk, 0u, 1u, 0u, 0u, 18u, 0x1111u};
        BinaryWriter w(60);
        encodeHeader(h, w);
        w.writeU16(static_cast<uint16_t>(MessageType::BulkChunk));
        w.writeU32(1u);      // transferId
        w.writeU16(4u);      // innerMessageType
        w.writeU16(0u);      // chunkIndex
        w.writeU16(65535u);  // malicious chunkCount
        w.writeU32(60000000u);
        w.writeU16(0u);      // truncated before totalCrc32 + data -> 60 bytes total (42B header + 18B)
        REQUIRE(w.size() == 60);
        auto res56 = rx.onReceive(w.view(), 100);
        CHECK(!res56.valid);
        CHECK_EQ(rx.packetsDropped(), uint64_t{1});

        // Also well-formed BulkChunkMsg claiming 65535 chunks
        BulkChunkMsg mal{};
        mal.transferId = 2u;
        mal.innerMessageType = static_cast<uint16_t>(MessageType::CharacterProfile);
        mal.chunkIndex = 0u;
        mal.chunkCount = 65535u;
        mal.totalBytes = 65535u * 960u;
        mal.totalCrc32 = 0x12345678u;
        mal.data.assign(960, std::byte{0x01});
        BinaryWriter mw;
        encodeMessage(mw, mal);
        PacketHeader mh{kProtocolMagic, kProtocolVersion, 100ULL, 1u, Channel::Bulk, 0u, 2u, 0u, 0u,
                        static_cast<uint16_t>(mw.size()), 0x1111u};
        BinaryWriter pkt;
        encodeHeader(mh, pkt);
        pkt.writeBytes(mw.view());
        auto resMal = rx.onReceive(pkt.view(), 110);
        CHECK(!resMal.valid);
        CHECK_EQ(rx.packetsDropped(), uint64_t{2});
    }

    // 2. Concurrent bulk cap (4) & 15s assembly timeout & duplicate completed bulk rejection
    {
        PeerReliabilityChannel tx(200ULL, 1u);
        PeerReliabilityChannel rx(200ULL, 1u);
        std::vector<std::byte> twoChunkPayload(1200, std::byte{0x33});

        std::vector<std::vector<std::vector<std::byte>>> transfers;
        for (int i = 0; i < 5; ++i) {
            transfers.push_back(tx.enqueueBulk(static_cast<uint16_t>(MessageType::CharacterProfile), twoChunkPayload, 1000));
            REQUIRE(transfers.back().size() == 2);
        }

        // First 4 concurrent incomplete transfers accepted
        for (int i = 0; i < 4; ++i) {
            auto r = rx.onReceive(transfers[static_cast<size_t>(i)][0], 1000);
            CHECK(r.valid);
            CHECK(r.completedBulk.empty());
        }
        // 5th concurrent transfer rejected
        auto r5 = rx.onReceive(transfers[4][0], 1000);
        CHECK(!r5.valid);
        CHECK_EQ(rx.packetsDropped(), uint64_t{1});

        // Advance past 15s assembly timeout -> assemblies 1..4 expire, 5th transfer now accepted and completes
        auto r5AfterTimeout = rx.onReceive(transfers[4][0], 1000 + PeerReliabilityChannel::kBulkAssemblyTimeoutMs);
        CHECK(r5AfterTimeout.valid);
        auto r5Done = rx.onReceive(transfers[4][1], 1001 + PeerReliabilityChannel::kBulkAssemblyTimeoutMs);
        REQUIRE(r5Done.valid && r5Done.completedBulk.size() == 1);

        // Duplicate completed bulk chunk rejected as duplicate without completing again
        auto r5Dup = rx.onReceive(transfers[4][0], 1002 + PeerReliabilityChannel::kBulkAssemblyTimeoutMs);
        CHECK(r5Dup.valid && r5Dup.duplicate && r5Dup.completedBulk.empty());
    }

    // 3. Oversized event & datagram rejected cleanly
    {
        PeerReliabilityChannel tx(300ULL, 1u);
        PeerReliabilityChannel rx(300ULL, 1u);
        std::vector<std::byte> tooBig(kMaxDatagramBytes - PacketHeader::kEncodedSize - 3, std::byte{0x77});
        CHECK(tx.enqueueEvent(tooBig, 0).empty());

        std::vector<std::byte> bigDatagram(kMaxDatagramBytes + 1, std::byte{0});
        auto rBig = rx.onReceive(bigDatagram, 0);
        CHECK(!rBig.valid);
        CHECK_EQ(rx.packetsDropped(), uint64_t{1});
    }

    // 4. Reorder lookahead capped at 256
    {
        PeerReliabilityChannel tx(400ULL, 1u);
        PeerReliabilityChannel pacingRx(400ULL, 1u);
        PeerReliabilityChannel rx(400ULL, 1u);
        std::vector<std::vector<std::byte>> events;
        events.reserve(258);
        auto collectPaced = [&](std::vector<std::byte> d, uint64_t t) {
            if (d.empty()) return;
            events.push_back(d);
            (void)pacingRx.onReceive(d, t);
            if (pacingRx.needsAckFlush(t)) {
                (void)tx.onReceive(pacingRx.packAckOnly(), t);
            }
        };
        // Generate events 1..258 (expected is 1 on real rx)
        for (uint32_t seq = 1; seq <= 258; ++seq) {
            collectPaced(tx.enqueueEvent(std::array<std::byte, 1>{std::byte{1}}, seq), seq);
            for (auto& d : tx.pumpOutbound(seq)) {
                collectPaced(std::move(d), seq);
            }
        }
        uint64_t t = 300;
        while (events.size() < 258) {
            (void)tx.onReceive(pacingRx.packAckOnly(), t);
            auto pumped = tx.pumpOutbound(t);
            if (pumped.empty()) break;
            for (auto& d : pumped) {
                collectPaced(std::move(d), t);
            }
            ++t;
        }
        REQUIRE(events.size() == 258);
        // seq = 1 + 256 = 257 (index 256) is at the exact lookahead cap -> accepted
        auto r257 = rx.onReceive(events[256], 300);
        CHECK(r257.valid);
        CHECK_EQ(rx.bufferedReorderCount(), size_t{1});
        // seq = 1 + 257 = 258 (index 257) exceeds kMaxEventReorderLookahead (256) -> rejected
        auto r258 = rx.onReceive(events[257], 301);
        CHECK(!r258.valid);
        CHECK_EQ(rx.bufferedReorderCount(), size_t{1});
        CHECK_EQ(rx.packetsDropped(), uint64_t{1});
    }
}

TEST_CASE("H8: connectionNonce reset delivers Event #1, wrong sessionId dropped before touching acks") {
    PeerReliabilityChannel rx(555ULL, 1u);

    // Peer 1 sends Event #1 and Event #2 with nonce 0x1111
    PeerReliabilityChannel tx1(555ULL, 1u);
    tx1.setConnectionNonce(0x1111u);
    auto e1 = tx1.enqueueEvent(std::array<std::byte, 1>{std::byte{11}}, 10);
    auto e2 = tx1.enqueueEvent(std::array<std::byte, 1>{std::byte{22}}, 11);
    auto r1 = rx.onReceive(e1, 20);
    auto r2 = rx.onReceive(e2, 21);
    REQUIRE(r1.valid && r1.orderedEvents.size() == 1);
    REQUIRE(r2.valid && r2.orderedEvents.size() == 1);
    CHECK_EQ(rx.remoteConnectionNonce(), 0x1111u);

    // Wrong sessionId packet with high seq=99 must be dropped BEFORE touching acks
    PeerReliabilityChannel rogue(999ULL, 1u);
    rogue.setConnectionNonce(0x1111u);
    std::vector<std::byte> roguePkt;
    for (int i = 0; i < 50; ++i) {
        roguePkt = rogue.packState(std::array<std::byte, 1>{std::byte{99}});
    }
    auto rRogue = rx.onReceive(roguePkt, 25);
    CHECK(!rRogue.valid);
    CHECK_EQ(rx.packetsDropped(), uint64_t{1});

    // Verify rx's outbound ACK is still seq 2 (from tx1 e2), not 50
    const auto ackProbe = rx.packState(std::array<std::byte, 1>{std::byte{0}});
    BinaryReader probeR(ackProbe);
    PacketHeader probeH{};
    REQUIRE(decodeHeader(probeR, probeH));
    CHECK_EQ(probeH.ack, 2u);

    // Restarted peer with fresh connectionNonce resets channel and delivers Event #1 cleanly
    PeerReliabilityChannel tx2(555ULL, 1u);
    tx2.setConnectionNonce(0x2222u);
    auto newE1 = tx2.enqueueEvent(std::array<std::byte, 1>{std::byte{77}}, 30);
    auto rNew = rx.onReceive(newE1, 40);
    CHECK(rNew.valid);
    CHECK_EQ(rx.remoteConnectionNonce(), 0x2222u);
    REQUIRE(rNew.orderedEvents.size() == 1);
    CHECK_EQ(static_cast<uint8_t>(rNew.orderedEvents[0].payload[0]), 77u);
}

TEST_CASE("H9: IngressValidator spoof rejection, readF32 NaN/Inf rejection, reconnect token validation") {
    // 1. IngressValidator
    IngressValidator iv;
    const PeerId peer2 = 0x7F0000010002ULL;
    const PeerId peer3 = 0x7F0000010003ULL;
    iv.bindPeer(peer2, 2u);
    iv.bindPeer(peer3, 3u);
    CHECK_EQ(iv.playerForPeer(peer2), PlayerId{2u});
    CHECK_EQ(iv.peerForPlayer(3u), peer3);

    // Legitimate claims
    CHECK(iv.validateSender(peer2, false, MessageType::LeaveNotice, 2u));
    CHECK(iv.validateSender(peer2, false, MessageType::ReseatAck, 2u));
    CHECK(iv.validateSender(peer2, false, MessageType::StageReady, 2u));
    CHECK(iv.validateSender(peer2, false, MessageType::VoiceIntent, 2u));
    CHECK(iv.validateSender(peer2, false, MessageType::HitIntent, 2u));

    // Spoofed playerId claims rejected
    CHECK(!iv.validateSender(peer2, false, MessageType::LeaveNotice, 3u));
    CHECK(!iv.validateSender(peer2, false, MessageType::ReseatAck, 3u));
    CHECK(!iv.validateSender(peer2, false, MessageType::StageReady, 3u));
    CHECK(!iv.validateSender(peer2, false, MessageType::VoiceIntent, 3u));
    CHECK(!iv.validateSender(peer2, false, MessageType::HitIntent, 3u));
    CHECK(!iv.validateSender(peer2, false, MessageType::LeaveNotice, kInvalidPlayerId));
    CHECK(!iv.validateSender(kInvalidPeerId, false, MessageType::Hello, 2u));

    // Host-only messages rejected from guest, guest-only rejected from host
    CHECK(!iv.validateSender(peer2, false, MessageType::Welcome));
    CHECK(!iv.validateSender(peer2, false, MessageType::ReseatPrepare));
    CHECK(!iv.validateSender(peer2, false, MessageType::VoiceGrant));
    CHECK(!iv.validateSender(peer2, false, MessageType::WorldStateSync));
    CHECK(!iv.validateSender(peer2, false, MessageType::DialogueEvent));
    CHECK(iv.validateSender(peer2, true, MessageType::WorldStateSync));
    CHECK(iv.validateSender(peer2, true, MessageType::DialogueEvent));
    CHECK(iv.validateSender(peer2, false, MessageType::ItemPickupDup, 2u));
    CHECK(!iv.validateSender(peer2, false, MessageType::ItemPickupDup, 3u));
    CHECK(iv.validateSender(peer2, true, MessageType::ItemPickupDup, 3u));
    CHECK(iv.validateSender(peer2, false, MessageType::RewardDup, 2u));
    CHECK(!iv.validateSender(peer2, false, MessageType::RewardDup, 3u));
    CHECK(iv.validateSender(peer2, true, MessageType::RewardDup, 3u));
    CHECK(!iv.validateSender(peer2, false, MessageType::EnemyKilled));
    CHECK(!iv.validateSender(peer2, true, MessageType::Hello));
    CHECK(!iv.validateSender(peer2, true, MessageType::HitIntent, 2u));

    // Rebinding replaces old peer association cleanly
    const PeerId peer2New = 0x7F0000010099ULL;
    iv.bindPeer(peer2New, 2u);
    CHECK_EQ(iv.playerForPeer(peer2), kInvalidPlayerId);
    CHECK_EQ(iv.playerForPeer(peer2New), PlayerId{2u});
    CHECK(!iv.validateSender(peer2, false, MessageType::LeaveNotice, 2u));
    CHECK(iv.validateSender(peer2New, false, MessageType::LeaveNotice, 2u));

    // 2. readF32 rejects NaN / +Inf / -Inf with CodecError::InvalidFloat
    const std::array<float, 3> badFloats = {
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
    };
    for (float bf : badFloats) {
        BinaryWriter fw(4);
        fw.writeF32(bf);
        BinaryReader fr(fw.view());
        float out = 0.0f;
        CHECK(!fr.readF32(out));
        CHECK(fr.error() == CodecError::InvalidFloat);
    }

    // 3. Zero reconnect token rejected; generateReconnectToken always non-zero
    CHECK(!isValidReconnectToken(0));
    CHECK(isValidReconnectToken(1));
    const std::array<uint64_t, 4> entropies = {
        0ULL,
        1ULL,
        0xFFFFFFFFFFFFFFFFULL,
        0ULL - 0x9e3779b97f4a7c15ULL,
    };
    for (uint64_t e : entropies) {
        const uint64_t tok = generateReconnectToken(e);
        CHECK(tok != 0);
        CHECK(isValidReconnectToken(tok));
    }
}

TEST_CASE("H16: 200-byte multi-byte UTF-8 truncation preserves valid codepoints across peers") {
    // 68 copies of 3-byte UTF-8 char U+7ADC (204 bytes total) + 4-byte emoji U+1F525
    std::string longUtf8;
    for (int i = 0; i < 68; ++i) {
        longUtf8 += "\xE7\xAB\x9C";
    }
    longUtf8 += "\xF0\x9F\x94\xA5";
    REQUIRE(longUtf8.size() == 208);

    const std::string t64 = truncateUtf8(longUtf8, 64);
    CHECK(t64.size() <= 64);
    CHECK_EQ(t64.size(), size_t{63}); // 21 * 3 = 63 bytes (does not split 22nd 3-byte char)
    CHECK(isValidUtf8String(t64));

    const std::string t128 = truncateUtf8(longUtf8, 128);
    CHECK(t128.size() <= 128);
    CHECK_EQ(t128.size(), size_t{126}); // 42 * 3 = 126 bytes
    CHECK(isValidUtf8String(t128));

    // CharacterProfile (64B limit), PawnVoiceProfile (64B limit), VoiceGrant (128B limit)
    {
        CharacterProfileMsg cp{2u, ActorKind::Arisen, longUtf8, 50u, 1u, {}, {}, {}};
        BinaryWriter w;
        encodeMessage(w, cp);
        BinaryReader r(w.view());
        CharacterProfileMsg decoded{};
        REQUIRE(decodeMessage(r, decoded));
        CHECK_EQ(r.remaining(), size_t{0});
        CHECK(decoded.displayName.size() <= 64);
        CHECK(isValidUtf8String(decoded.displayName));
    }
    {
        PawnVoiceProfileMsg vp{2u, longUtf8, 5u, 0, 1u, 2u, 1u, {}};
        BinaryWriter w;
        encodeMessage(w, vp);
        BinaryReader r(w.view());
        PawnVoiceProfileMsg decoded{};
        REQUIRE(decodeMessage(r, decoded));
        CHECK_EQ(r.remaining(), size_t{0});
        CHECK(decoded.pawnName.size() <= 64);
        CHECK(isValidUtf8String(decoded.pawnName));
    }
    {
        VoiceGrantMsg vg{};
        vg.intent = VoiceIntentMsg{2u, 1u, 100ULL, VoiceTriggerClass::AreaEntered, VoicePriority::Discovery,
                                   NetId{2u, ActorKind::Arisen, 0u}, 200u, false};
        vg.startTick = 100u;
        vg.bypassToken = 9u;
        vg.speakerLabel = longUtf8;
        BinaryWriter w;
        encodeMessage(w, vg);
        BinaryReader r(w.view());
        VoiceGrantMsg decoded{};
        REQUIRE(decodeMessage(r, decoded));
        CHECK_EQ(r.remaining(), size_t{0});
        CHECK(decoded.speakerLabel.size() <= 128);
        CHECK(isValidUtf8String(decoded.speakerLabel));
    }
}

TEST_CASE("Opus High 1: Same-PeerId restart after 5000 host packets, nonce retirement & monotonic localSeq") {
    PeerReliabilityChannel host(100ULL, 1u);
    host.setConnectionNonce(0xAAAA1111u);
    host.setAllowPreSessionHandshake(true);

    PeerReliabilityChannel guest1(100ULL, 1u);
    guest1.setConnectionNonce(0x1111AAAAu);

    // Initial handshake / Event #1
    const auto g1Ev1 = guest1.enqueueEvent(std::array<std::byte, 1>{std::byte{0x10}}, 10);
    auto hr0 = host.onReceive(g1Ev1, 15);
    REQUIRE(hr0.valid && hr0.orderedEvents.size() == 1);
    CHECK_EQ(host.remoteConnectionNonce(), 0x1111AAAAu);

    // Save a pre-restart guest packet (old nonce 0x1111AAAAu) for delayed arrival after restart
    const auto delayedOldGuestPkt = guest1.packState(std::array<std::byte, 1>{std::byte{0x11}});

    // Host sends 5,000 packets before guest restarts; capture delayed pre-restart host packet (peerConnectionNonce=0x1111AAAAu)
    std::vector<std::byte> delayedOldHostPkt;
    uint32_t seqAt5000 = 0;
    for (int i = 0; i < 5000; ++i) {
        auto pkt = host.packState(std::array<std::byte, 1>{std::byte{static_cast<uint8_t>(i & 0xFF)}});
        if (i == 0) {
            delayedOldHostPkt = pkt;
        }
        if (i == 4999) {
            BinaryReader hr(pkt);
            PacketHeader hdr{};
            REQUIRE(decodeHeader(hr, hdr));
            seqAt5000 = hdr.seq;
            CHECK_EQ(hdr.peerConnectionNonce, 0x1111AAAAu);
        }
    }
    CHECK(seqAt5000 >= 5000u);

    // Guest restarts in a new process on the same PeerId with a fresh connectionNonce
    PeerReliabilityChannel guest2(100ULL, 1u);
    guest2.setConnectionNonce(0x2222BBBBu);

    // Delayed pre-restart host packet targeted at old peerConnectionNonce is dropped by restarted guest
    auto rOldHost = guest2.onReceive(delayedOldHostPkt, 100);
    CHECK(!rOldHost.valid);
    CHECK_EQ(guest2.packetsDropped(), uint64_t{1});

    // Restarted guest sends pre-session Hello (sessionId=0) then Event #1 -> host retires 0x1111AAAAu
    PeerReliabilityChannel guest2Handshake(0ULL, 0u);
    guest2Handshake.setConnectionNonce(0x2222BBBBu);
    const auto helloPkt = guest2Handshake.enqueueEvent(std::array<std::byte, 1>{std::byte{0x20}}, 110);
    auto rHello = host.onReceive(helloPkt, 115);
    REQUIRE(rHello.valid && rHello.orderedEvents.size() == 1);
    CHECK_EQ(static_cast<uint8_t>(rHello.orderedEvents[0].payload[0]), 0x20u);
    CHECK_EQ(host.remoteConnectionNonce(), 0x2222BBBBu);

    // Delayed old-nonce guest packet arrives after restart -> retired & dropped!
    auto rOldGuest = host.onReceive(delayedOldGuestPkt, 120);
    CHECK(!rOldGuest.valid);

    // Host keeps localSeq monotonic across nonce reset; restarted guest receives new State & Event #1 cleanly
    const auto newHostState = host.packState(std::array<std::byte, 1>{std::byte{0x30}});
    const auto newHostEv1 = host.enqueueEvent(std::array<std::byte, 1>{std::byte{0x31}}, 125);
    {
        BinaryReader sr(newHostState);
        PacketHeader sh{};
        REQUIRE(decodeHeader(sr, sh));
        CHECK(seqGreaterThan(sh.seq, seqAt5000));
        CHECK_EQ(sh.peerConnectionNonce, 0x2222BBBBu);
    }

    auto rgState = guest2.onReceive(newHostState, 130);
    CHECK(rgState.valid && !rgState.staleState);
    REQUIRE(rgState.statePayload.size() == 1);
    CHECK_EQ(static_cast<uint8_t>(rgState.statePayload[0]), 0x30u);

    auto rgEv = guest2.onReceive(newHostEv1, 131);
    REQUIRE(rgEv.valid && rgEv.orderedEvents.size() == 1);
    CHECK_EQ(static_cast<uint8_t>(rgEv.orderedEvents[0].payload[0]), 0x31u);

    // Guest flushes ACK back to host via packAckOnly; neither side is dead
    if (guest2.needsAckFlush(160)) {
        auto ackRes = host.onReceive(guest2.packAckOnly(), 165);
        CHECK(ackRes.valid);
    } else {
        auto ackRes = host.onReceive(guest2.packAckOnly(), 165);
        CHECK(ackRes.valid);
    }
    CHECK(!host.isPeerDead());
    CHECK(!guest2.isPeerDead());
    CHECK_EQ(host.inFlightReliableCount(), size_t{0});
}

TEST_CASE("Opus High 2: 640ms RTT + 15% loss + 512 KB bulk via pumpOutbound/collectResends/needsAckFlush only") {
    PeerReliabilityChannel tx(888ULL, 1u);
    PeerReliabilityChannel rx(888ULL, 1u);
    tx.setConnectionNonce(0x12345678u);
    rx.setConnectionNonce(0x87654321u);

    struct WirePacket {
        uint64_t deliverAtMs{0};
        std::vector<std::byte> bytes;
    };
    std::deque<WirePacket> txToRx;
    std::deque<WirePacket> rxToTx;
    std::mt19937_64 rng(0xBADC0FFEE0DDF00DULL);

    auto sendLossy = [&](std::deque<WirePacket>& q, std::vector<std::byte> bytes, uint64_t nowMs) {
        if (bytes.empty()) return;
        if ((rng() % 100u) < 15u) return; // 15% packet loss
        q.push_back(WirePacket{nowMs + 320u, std::move(bytes)}); // 320ms one-way = 640ms RTT
    };

    std::vector<std::byte> blob512k(512u * 1024u);
    for (size_t i = 0; i < blob512k.size(); ++i) {
        blob512k[i] = static_cast<std::byte>((i * 97u + 31u) & 0xFFu);
    }

    auto initialChunks = tx.enqueueBulk(static_cast<uint16_t>(MessageType::CharacterProfile), blob512k, 0);
    CHECK_EQ(initialChunks.size(), PeerReliabilityChannel::kReliableSendWindow);
    for (auto& c : initialChunks) {
        sendLossy(txToRx, std::move(c), 0);
    }

    std::vector<CompletedBulkMessage> completed;
    for (uint64_t nowMs = 5; nowMs <= 120000; nowMs += 5) {
        while (!rxToTx.empty() && rxToTx.front().deliverAtMs <= nowMs) {
            auto pkt = std::move(rxToTx.front());
            rxToTx.pop_front();
            (void)tx.onReceive(pkt.bytes, nowMs);
        }
        while (!txToRx.empty() && txToRx.front().deliverAtMs <= nowMs) {
            auto pkt = std::move(txToRx.front());
            txToRx.pop_front();
            auto res = rx.onReceive(pkt.bytes, nowMs);
            if (res.valid) {
                for (auto& b : res.completedBulk) {
                    completed.push_back(std::move(b));
                }
            }
        }

        for (auto& d : tx.pumpOutbound(nowMs)) {
            sendLossy(txToRx, std::move(d), nowMs);
        }
        if (nowMs % 20 == 0) {
            for (auto& d : tx.collectResends(nowMs)) {
                sendLossy(txToRx, std::move(d), nowMs);
            }
        }
        if (rx.needsAckFlush(nowMs)) {
            sendLossy(rxToTx, rx.packAckOnly(), nowMs);
        }
        if (tx.needsAckFlush(nowMs)) {
            sendLossy(txToRx, tx.packAckOnly(), nowMs);
        }

        if (completed.size() == 1 && tx.inFlightReliableCount() == 0) {
            break;
        }
    }

    CHECK(!tx.isPeerDead());
    CHECK(!rx.isPeerDead());
    CHECK_EQ(tx.inFlightReliableCount(), size_t{0});
    CHECK(tx.rttMs() > 300.0f);
    REQUIRE(completed.size() == 1);
    CHECK(completed[0].data == blob512k);
}

TEST_CASE("Opus Mediums (net): IngressValidator host profile relay, 32-packet cross-actor State reorder window") {
    // 1. Host allowed to relay CharacterProfile / PawnVoiceProfile for seated players; guests cannot spoof
    IngressValidator iv;
    const PeerId peer2 = 0x7F0000010002ULL;
    const PeerId peer3 = 0x7F0000010003ULL;
    iv.bindPeer(peer2, 2u);
    iv.bindPeer(peer3, 3u);

    CHECK(iv.validateSender(peer3, true, MessageType::CharacterProfile, 2u));
    CHECK(iv.validateSender(peer3, true, MessageType::PawnVoiceProfile, 2u));
    CHECK(!iv.validateSender(peer3, true, MessageType::CharacterProfile, kInvalidPlayerId));
    CHECK(!iv.validateSender(peer3, true, MessageType::PawnVoiceProfile, kInvalidPlayerId));

    CHECK(iv.validateSender(peer2, false, MessageType::CharacterProfile, 2u));
    CHECK(iv.validateSender(peer2, false, MessageType::PawnVoiceProfile, 2u));
    CHECK(!iv.validateSender(peer2, false, MessageType::CharacterProfile, 3u));
    CHECK(!iv.validateSender(peer2, false, MessageType::PawnVoiceProfile, 3u));

    // 2. 32-packet cross-actor State reorder window boundary
    PeerReliabilityChannel tx(900ULL, 1u);
    PeerReliabilityChannel rx(900ULL, 1u);
    std::vector<std::vector<std::byte>> states;
    states.reserve(35);
    for (int i = 0; i < 35; ++i) {
        states.push_back(tx.packState(std::array<std::byte, 1>{static_cast<std::byte>(i + 1)}));
    }

    // Deliver seq 33 first (index 32)
    auto r33 = rx.onReceive(states[32], 10);
    CHECK(r33.valid && !r33.staleState);
    // Cross-actor packet seq 1 (index 0): 33 - 1 == 32 -> accepted inside 32-packet window
    auto r1 = rx.onReceive(states[0], 11);
    CHECK(r1.valid && !r1.staleState);
    // Deliver seq 34 (index 33), then seq 2 (index 1): 34 - 2 == 32 -> accepted
    auto r34 = rx.onReceive(states[33], 12);
    CHECK(r34.valid && !r34.staleState);
    auto r2 = rx.onReceive(states[1], 13);
    CHECK(r2.valid && !r2.staleState);
    // Deliver seq 35 (index 34), then seq 2 (index 1): 35 - 2 == 33 > 32 -> dropped as stale
    auto r35 = rx.onReceive(states[34], 14);
    CHECK(r35.valid && !r35.staleState);
    auto r2Stale = rx.onReceive(states[1], 15);
    CHECK(r2Stale.valid && r2Stale.staleState);
}

TEST_CASE("Astra E1 (net): fresh-nonce session-0 accepted with allowPreSessionHandshake_==false, kMaxRtoMs==1500") {
    CHECK_EQ(PeerReliabilityChannel::kMaxRtoMs, uint64_t{1500});

    PeerReliabilityChannel host(777ULL, 2u);
    host.setConnectionNonce(0xAAAA1111u);
    host.setAllowPreSessionHandshake(false);

    // Initial connection establishes remoteConnectionNonce = 0x1111AAAAu
    PeerReliabilityChannel guest1(777ULL, 2u);
    guest1.setConnectionNonce(0x1111AAAAu);
    const auto g1Ev1 = guest1.enqueueEvent(std::array<std::byte, 1>{std::byte{0x10}}, 10);
    auto hr1 = host.onReceive(g1Ev1, 15);
    REQUIRE(hr1.valid && hr1.orderedEvents.size() == 1);
    CHECK_EQ(host.remoteConnectionNonce(), 0x1111AAAAu);

    const auto oldNoncePkt = guest1.packState(std::array<std::byte, 1>{std::byte{0x11}});

    // Wrong non-zero sessionId must still be dropped even with a fresh connectionNonce
    PeerReliabilityChannel wrongSid(888ULL, 2u);
    wrongSid.setConnectionNonce(0x3333CCCCu);
    const auto wrongSidPkt = wrongSid.enqueueEvent(std::array<std::byte, 1>{std::byte{0x99}}, 20);
    auto rWrongSid = host.onReceive(wrongSidPkt, 25);
    CHECK(!rWrongSid.valid);
    CHECK_EQ(host.remoteConnectionNonce(), 0x1111AAAAu);

    // Fresh-nonce session-0 packet (crashed & restarted guest) succeeds even when allowPreSessionHandshake_ == false
    PeerReliabilityChannel guest2(0ULL, 0u);
    guest2.setConnectionNonce(0x2222BBBBu);
    const auto freshZeroPkt = guest2.enqueueEvent(std::array<std::byte, 1>{std::byte{0x22}}, 30);
    auto rFreshZero = host.onReceive(freshZeroPkt, 35);
    REQUIRE(rFreshZero.valid && rFreshZero.orderedEvents.size() == 1);
    CHECK_EQ(static_cast<uint8_t>(rFreshZero.orderedEvents[0].payload[0]), 0x22u);
    CHECK_EQ(host.remoteConnectionNonce(), 0x2222BBBBu);

    // Retired nonce (0x1111AAAAu) must still be dropped!
    auto rRetired = host.onReceive(oldNoncePkt, 40);
    CHECK(!rRetired.valid);
}
