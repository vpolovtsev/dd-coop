#include "test_golden.hpp"

#include "ddcoop/protocol.hpp"
#include "ddcoop/save_guard.hpp"
#include "ddcoop/serialization.hpp"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <vector>

namespace fs = std::filesystem;

namespace ddcoop::test {

namespace {

constexpr uint32_t kGoldenMagic = 0x50434447u; // 'GDCP'
constexpr uint16_t kGoldenVersion = 1;

struct GoldenSuite {
    PacketHeader headerState{};
    PacketHeader headerEvents{};
    PacketHeader headerBulk{};
    HelloMsg hello{};
    WelcomeMsg welcome{};
    CharacterProfileMsg charProf{};
    PawnVoiceProfileMsg voiceProf{};
    ReseatPrepareMsg reseatPrepare{};
    VoiceGrantMsg voiceGrant{};
    EnemyKilledMsg enemyKilled{};
    InstancedLootDropMsg lootDrop{};
    BulkChunkMsg bulkChunk{};
    WorldStateSyncMsg worldState{};
    DialogueEventMsg dialogueEvent{};
    ItemPickupDupMsg itemPickup{};
    RewardDupMsg rewardDup{};
};

GoldenSuite makeDeterministicSuite() {
    GoldenSuite s{};

    s.headerState = PacketHeader{kProtocolMagic, kProtocolVersion, 0x0123456789ABCDEFULL, 3u, Channel::State, 0x05u, 1024u, 1020u, 0x000000FFu, 128u, 0x11112222u, 0xAAAA1111u};
    s.headerEvents = PacketHeader{kProtocolMagic, kProtocolVersion, 0x0123456789ABCDEFULL, 3u, Channel::Events, 0x01u, 42u, 41u, 0x80000001u, 256u, 0x33334444u, 0xBBBB2222u};
    s.headerBulk = PacketHeader{kProtocolMagic, kProtocolVersion, 0x0123456789ABCDEFULL, 3u, Channel::Bulk, 0x02u, 77u, 75u, 0x00000003u, 512u, 0x55556666u, 0xCCCC3333u};

    s.hello.build.game = GameId::DD2;
    (void)fromHex(kDd2ExpectedExeSha256Hex, s.hello.build.exeSha256);
    s.hello.build.modVersion = 7u;
    s.hello.playerName = "GoldenArisen";
    s.hello.versionTag = "0.1.0-alpha";
    s.hello.reconnectToken = 0xCAFEBABE12345678ULL;

    s.welcome.sessionId = 0x1122334455667788ULL;
    s.welcome.assignedPlayerId = 2u;
    s.welcome.reconnectToken = 0xDEADBEEF00000002ULL;
    s.welcome.sessionSeed = 0x9E3779B97F4A7C15ULL;
    s.welcome.epoch = 4u;
    s.welcome.serverTick = 9001u;

    s.charProf.playerId = 2u;
    s.charProf.kind = ActorKind::Arisen;
    s.charProf.displayName = "Ser_Testalot";
    s.charProf.level = 55u;
    s.charProf.vocationId = 4u;
    s.charProf.equipIds = {101u, 202u, 303u, 404u};
    s.charProf.skillIds = {11u, 22u, 33u};
    s.charProf.appearanceBlob = {std::byte{0xAA}, std::byte{0xBB}, std::byte{0xCC}, std::byte{0xDD}, std::byte{0x11}};
    s.charProf.revision = 3u;

    s.voiceProf.ownerPlayerId = 2u;
    s.voiceProf.pawnName = "Aurelia";
    s.voiceProf.voiceTypeId = 12u;
    s.voiceProf.pitchQ8 = -128;
    s.voiceProf.inclinationPrimary = 3u;
    s.voiceProf.inclinationSecondary = 5u;
    s.voiceProf.knowledgeVersion = 2u;
    s.voiceProf.knowledgeBits = {std::byte{0x01}, std::byte{0x23}, std::byte{0x45}, std::byte{0x67}};

    s.reseatPrepare.newEpoch = 5u;
    s.reseatPrepare.activeHumanCount = 4u;
    s.reseatPrepare.slots[0] = PartySlotAssignment{0u, PartySlotRole::HostArisen, NetId{1u, ActorKind::Arisen, 0u}, 1u};
    s.reseatPrepare.slots[1] = PartySlotAssignment{1u, PartySlotRole::GuestArisen, NetId{4u, ActorKind::Arisen, 0u}, 4u};
    s.reseatPrepare.slots[2] = PartySlotAssignment{2u, PartySlotRole::GuestArisen, NetId{2u, ActorKind::Arisen, 0u}, 2u};
    s.reseatPrepare.slots[3] = PartySlotAssignment{3u, PartySlotRole::GuestArisen, NetId{3u, ActorKind::Arisen, 0u}, 3u};

    s.voiceGrant.intent.ownerPlayerId = 1u;
    s.voiceGrant.intent.utteranceId = 88u;
    s.voiceGrant.intent.lineKey = 0x554433221100AABBULL;
    s.voiceGrant.intent.trigger = VoiceTriggerClass::WeaknessHit;
    s.voiceGrant.intent.priority = VoicePriority::Critical;
    s.voiceGrant.intent.subjectNetId = NetId{0u, ActorKind::Enemy, 42u};
    s.voiceGrant.intent.expiresAtTick = 1200u;
    s.voiceGrant.intent.fromLiveAiPawn = false;
    s.voiceGrant.startTick = 1150u;
    s.voiceGrant.bypassToken = 999u;
    s.voiceGrant.voiceTypeId = 7u;
    s.voiceGrant.pitchQ8 = 64;
    s.voiceGrant.speakerLabel = "Host (Serene)";

    s.enemyKilled.eventId = 0x00000001000003E9ULL;
    s.enemyKilled.enemyNetId = NetId{0u, ActorKind::Enemy, 77u};
    s.enemyKilled.enemyArchetypeId = 310u;
    s.enemyKilled.xpReward = 2500u;
    s.enemyKilled.dcpReward = 640u;
    s.enemyKilled.goldDropBase = 1250u;
    s.enemyKilled.deathPosition = Vec3{12.5f, -3.25f, 44.75f};

    s.lootDrop.eventId = 0x00000001000003EAULL;
    s.lootDrop.lootTableId = 404u;
    s.lootDrop.sourceArchetypeId = 310u;
    s.lootDrop.position = Vec3{-1.5f, 2.0f, 3.5f};
    s.lootDrop.bonusSeed = 0x13572468u;

    s.bulkChunk.transferId = 9u;
    s.bulkChunk.innerMessageType = static_cast<uint16_t>(MessageType::CharacterProfile);
    s.bulkChunk.chunkIndex = 1u;
    s.bulkChunk.chunkCount = 3u;
    s.bulkChunk.totalBytes = 2500u;
    s.bulkChunk.totalCrc32 = 0xCBF43926u;
    s.bulkChunk.data = {std::byte{0x10}, std::byte{0x20}, std::byte{0x30}, std::byte{0x40}, std::byte{0x50}};

    s.worldState = WorldStateSyncMsg{5u, 2, 18, 45, 4u, Vec3{10.0f, 2.0f, -8.0f}, Quat{0.0f, 0.0f, 0.0f, 1.0f}, 200u, 7u};
    s.dialogueEvent = DialogueEventMsg{
        0x0000000100000400ULL, 12u, 0u, 9001u, 444u,
        {0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80, 0x90, 0xA0, 0xB0, 0xC0, 0xD0, 0xE0, 0xF0, 0x01},
        77u, "Ulrika", "Stay close, Arisen.", 5500u};
    s.itemPickup = ItemPickupDupMsg{0x0000000100000401ULL, 2u, 1024, 2, 2u};
    s.rewardDup = RewardDupMsg{0x0000000100000402ULL, 2u, 1u, 750u, 150u};

    return s;
}

std::vector<std::vector<std::byte>> encodeGoldenRecords(const GoldenSuite& s) {
    std::vector<std::vector<std::byte>> records;
    auto pushHeader = [&](const PacketHeader& h) {
        BinaryWriter w(64);
        encodeHeader(h, w);
        records.push_back(w.take());
    };
    auto pushMsg = [&](const auto& m) {
        BinaryWriter w(256);
        encodeMessage(w, m);
        records.push_back(w.take());
    };

    pushHeader(s.headerState);
    pushHeader(s.headerEvents);
    pushHeader(s.headerBulk);
    pushMsg(s.hello);
    pushMsg(s.welcome);
    pushMsg(s.charProf);
    pushMsg(s.voiceProf);
    pushMsg(s.reseatPrepare);
    pushMsg(s.voiceGrant);
    pushMsg(s.enemyKilled);
    pushMsg(s.lootDrop);
    pushMsg(s.bulkChunk);
    pushMsg(s.worldState);
    pushMsg(s.dialogueEvent);
    pushMsg(s.itemPickup);
    pushMsg(s.rewardDup);
    return records;
}

bool validateDecodedSuite(const std::vector<std::vector<std::byte>>& records, const GoldenSuite& expected) {
    if (records.size() != 16) return false;

    auto checkHeader = [](const std::vector<std::byte>& bytes, const PacketHeader& exp) -> bool {
        if (bytes.size() != PacketHeader::kEncodedSize) return false;
        // Header decode checks payloadSize <= remaining(), so pad dummy bytes matching payloadSize.
        std::vector<std::byte> padded = bytes;
        padded.resize(bytes.size() + exp.payloadSize, std::byte{0});
        BinaryReader rp(padded);
        PacketHeader got{};
        if (!decodeHeader(rp, got)) return false;
        return got.magic == exp.magic && got.protocolVersion == exp.protocolVersion &&
               got.sessionId == exp.sessionId && got.epoch == exp.epoch &&
               got.channel == exp.channel && got.flags == exp.flags &&
               got.seq == exp.seq && got.ack == exp.ack &&
               got.ackBits == exp.ackBits && got.payloadSize == exp.payloadSize &&
               got.connectionNonce == exp.connectionNonce &&
               got.peerConnectionNonce == exp.peerConnectionNonce;
    };

    if (!checkHeader(records[0], expected.headerState)) return false;
    if (!checkHeader(records[1], expected.headerEvents)) return false;
    if (!checkHeader(records[2], expected.headerBulk)) return false;

    {
        BinaryReader r(records[3]);
        HelloMsg m{};
        if (!decodeMessage(r, m) || r.remaining() != 0) return false;
        if (!(m.build == expected.hello.build) || m.playerName != expected.hello.playerName ||
            m.versionTag != expected.hello.versionTag || m.reconnectToken != expected.hello.reconnectToken) return false;
    }
    {
        BinaryReader r(records[4]);
        WelcomeMsg m{};
        if (!decodeMessage(r, m) || r.remaining() != 0) return false;
        if (m.sessionId != expected.welcome.sessionId || m.assignedPlayerId != expected.welcome.assignedPlayerId ||
            m.reconnectToken != expected.welcome.reconnectToken || m.sessionSeed != expected.welcome.sessionSeed ||
            m.epoch != expected.welcome.epoch || m.serverTick != expected.welcome.serverTick) return false;
    }
    {
        BinaryReader r(records[5]);
        CharacterProfileMsg m{};
        if (!decodeMessage(r, m) || r.remaining() != 0) return false;
        if (m.playerId != expected.charProf.playerId || m.kind != expected.charProf.kind ||
            m.displayName != expected.charProf.displayName || m.level != expected.charProf.level ||
            m.vocationId != expected.charProf.vocationId || m.equipIds != expected.charProf.equipIds ||
            m.skillIds != expected.charProf.skillIds || m.appearanceBlob != expected.charProf.appearanceBlob ||
            m.revision != expected.charProf.revision) return false;
    }
    {
        BinaryReader r(records[6]);
        PawnVoiceProfileMsg m{};
        if (!decodeMessage(r, m) || r.remaining() != 0) return false;
        if (m.ownerPlayerId != expected.voiceProf.ownerPlayerId || m.pawnName != expected.voiceProf.pawnName ||
            m.voiceTypeId != expected.voiceProf.voiceTypeId || m.pitchQ8 != expected.voiceProf.pitchQ8 ||
            m.inclinationPrimary != expected.voiceProf.inclinationPrimary ||
            m.inclinationSecondary != expected.voiceProf.inclinationSecondary ||
            m.knowledgeVersion != expected.voiceProf.knowledgeVersion ||
            m.knowledgeBits != expected.voiceProf.knowledgeBits) return false;
    }
    {
        BinaryReader r(records[7]);
        ReseatPrepareMsg m{};
        if (!decodeMessage(r, m) || r.remaining() != 0) return false;
        if (m.newEpoch != expected.reseatPrepare.newEpoch ||
            m.activeHumanCount != expected.reseatPrepare.activeHumanCount) return false;
        for (size_t i = 0; i < kMaxPartySize; ++i) {
            if (m.slots[i].sessionSlot != expected.reseatPrepare.slots[i].sessionSlot ||
                m.slots[i].role != expected.reseatPrepare.slots[i].role ||
                m.slots[i].netId != expected.reseatPrepare.slots[i].netId ||
                m.slots[i].ownerPlayerId != expected.reseatPrepare.slots[i].ownerPlayerId) return false;
        }
    }
    {
        BinaryReader r(records[8]);
        VoiceGrantMsg m{};
        if (!decodeMessage(r, m) || r.remaining() != 0) return false;
        if (m.intent.ownerPlayerId != expected.voiceGrant.intent.ownerPlayerId ||
            m.intent.utteranceId != expected.voiceGrant.intent.utteranceId ||
            m.intent.lineKey != expected.voiceGrant.intent.lineKey ||
            m.intent.trigger != expected.voiceGrant.intent.trigger ||
            m.intent.priority != expected.voiceGrant.intent.priority ||
            m.intent.subjectNetId != expected.voiceGrant.intent.subjectNetId ||
            m.intent.expiresAtTick != expected.voiceGrant.intent.expiresAtTick ||
            m.intent.fromLiveAiPawn != expected.voiceGrant.intent.fromLiveAiPawn ||
            m.startTick != expected.voiceGrant.startTick ||
            m.bypassToken != expected.voiceGrant.bypassToken ||
            m.voiceTypeId != expected.voiceGrant.voiceTypeId ||
            m.pitchQ8 != expected.voiceGrant.pitchQ8 ||
            m.speakerLabel != expected.voiceGrant.speakerLabel) return false;
    }
    {
        BinaryReader r(records[9]);
        EnemyKilledMsg m{};
        if (!decodeMessage(r, m) || r.remaining() != 0) return false;
        if (m.eventId != expected.enemyKilled.eventId || m.enemyNetId != expected.enemyKilled.enemyNetId ||
            m.enemyArchetypeId != expected.enemyKilled.enemyArchetypeId ||
            m.xpReward != expected.enemyKilled.xpReward || m.dcpReward != expected.enemyKilled.dcpReward ||
            m.goldDropBase != expected.enemyKilled.goldDropBase ||
            m.deathPosition.x != expected.enemyKilled.deathPosition.x ||
            m.deathPosition.y != expected.enemyKilled.deathPosition.y ||
            m.deathPosition.z != expected.enemyKilled.deathPosition.z) return false;
    }
    {
        BinaryReader r(records[10]);
        InstancedLootDropMsg m{};
        if (!decodeMessage(r, m) || r.remaining() != 0) return false;
        if (m.eventId != expected.lootDrop.eventId || m.lootTableId != expected.lootDrop.lootTableId ||
            m.sourceArchetypeId != expected.lootDrop.sourceArchetypeId ||
            m.bonusSeed != expected.lootDrop.bonusSeed) return false;
    }
    {
        BinaryReader r(records[11]);
        BulkChunkMsg m{};
        if (!decodeMessage(r, m) || r.remaining() != 0) return false;
        if (m.transferId != expected.bulkChunk.transferId ||
            m.innerMessageType != expected.bulkChunk.innerMessageType ||
            m.chunkIndex != expected.bulkChunk.chunkIndex ||
            m.chunkCount != expected.bulkChunk.chunkCount ||
            m.totalBytes != expected.bulkChunk.totalBytes ||
            m.totalCrc32 != expected.bulkChunk.totalCrc32 ||
            m.data != expected.bulkChunk.data) return false;
    }
    {
        BinaryReader r(records[12]);
        WorldStateSyncMsg m{};
        if (!decodeMessage(r, m) || r.remaining() != 0) return false;
        if (m.revision != expected.worldState.revision || m.day != expected.worldState.day ||
            m.hour != expected.worldState.hour || m.minute != expected.worldState.minute ||
            m.weather != expected.worldState.weather || m.areaId != expected.worldState.areaId ||
            m.flags != expected.worldState.flags) return false;
    }
    {
        BinaryReader r(records[13]);
        DialogueEventMsg m{};
        if (!decodeMessage(r, m) || r.remaining() != 0) return false;
        if (m.eventId != expected.dialogueEvent.eventId || m.conversationId != expected.dialogueEvent.conversationId ||
            m.kind != expected.dialogueEvent.kind || m.talkEventId != expected.dialogueEvent.talkEventId ||
            m.speakerCharaId != expected.dialogueEvent.speakerCharaId || m.messageGuid != expected.dialogueEvent.messageGuid ||
            m.voiceTriggerId != expected.dialogueEvent.voiceTriggerId ||
            m.speakerName != expected.dialogueEvent.speakerName || m.text != expected.dialogueEvent.text ||
            m.durationMs != expected.dialogueEvent.durationMs) return false;
    }
    {
        BinaryReader r(records[14]);
        ItemPickupDupMsg m{};
        if (!decodeMessage(r, m) || r.remaining() != 0) return false;
        if (m.eventId != expected.itemPickup.eventId || m.originPlayerId != expected.itemPickup.originPlayerId ||
            m.itemId != expected.itemPickup.itemId || m.count != expected.itemPickup.count ||
            m.sourceType != expected.itemPickup.sourceType) return false;
    }
    {
        BinaryReader r(records[15]);
        RewardDupMsg m{};
        if (!decodeMessage(r, m) || r.remaining() != 0) return false;
        if (m.eventId != expected.rewardDup.eventId || m.originPlayerId != expected.rewardDup.originPlayerId ||
            m.kind != expected.rewardDup.kind || m.amount != expected.rewardDup.amount ||
            m.secondaryAmount != expected.rewardDup.secondaryAmount) return false;
    }

    return true;
}

} // namespace

int emitGoldenFile(const fs::path& outPath) {
    const GoldenSuite suite = makeDeterministicSuite();
    const auto records = encodeGoldenRecords(suite);

    BinaryWriter container(4096);
    container.writeU32(kGoldenMagic);
    container.writeU16(kGoldenVersion);
    container.writeU32(static_cast<uint32_t>(records.size()));
    for (const auto& rec : records) {
        container.writeU32(static_cast<uint32_t>(rec.size()));
        container.writeBytes(rec);
    }

    std::error_code ec;
    if (outPath.has_parent_path()) {
        fs::create_directories(outPath.parent_path(), ec);
    }
    std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
    if (!out) {
        std::cerr << "Failed to open golden output file: " << outPath.string() << "\n";
        return 1;
    }
    const auto& buf = container.buffer();
    out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    out.flush();
    if (!out) {
        std::cerr << "Failed writing golden output file: " << outPath.string() << "\n";
        return 1;
    }
    std::cout << "Emitted " << records.size() << " golden packet/message records (" << buf.size()
              << " bytes) to " << outPath.string() << "\n";
    return 0;
}

int verifyGoldenFile(const fs::path& inPath) {
    std::ifstream in(inPath, std::ios::binary | std::ios::ate);
    if (!in) {
        std::cerr << "Failed to open golden file: " << inPath.string() << "\n";
        return 1;
    }
    const auto endPos = in.tellg();
    if (endPos < 0) {
        std::cerr << "Failed to read golden file size\n";
        return 1;
    }
    std::vector<std::byte> fileBytes(static_cast<size_t>(endPos));
    in.seekg(0, std::ios::beg);
    if (!fileBytes.empty() &&
        !in.read(reinterpret_cast<char*>(fileBytes.data()), static_cast<std::streamsize>(fileBytes.size()))) {
        std::cerr << "Failed to read golden file bytes\n";
        return 1;
    }

    BinaryReader r(fileBytes);
    uint32_t magic = 0;
    uint16_t version = 0;
    uint32_t count = 0;
    if (!r.readU32(magic) || !r.readU16(version) || !r.readU32(count)) {
        std::cerr << "Golden file header truncated\n";
        return 1;
    }
    if (magic != kGoldenMagic || version != kGoldenVersion) {
        std::cerr << "Golden file invalid magic/version\n";
        return 1;
    }

    const GoldenSuite suite = makeDeterministicSuite();
    const auto expectedRecords = encodeGoldenRecords(suite);
    if (count != expectedRecords.size()) {
        std::cerr << "Golden record count mismatch: expected " << expectedRecords.size() << ", got " << count << "\n";
        return 1;
    }

    std::vector<std::vector<std::byte>> readRecords;
    readRecords.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t recLen = 0;
        if (!r.readU32(recLen)) {
            std::cerr << "Golden record length truncated at index " << i << "\n";
            return 1;
        }
        std::vector<std::byte> rec;
        if (!r.readBytes(recLen, rec)) {
            std::cerr << "Golden record payload truncated at index " << i << "\n";
            return 1;
        }
        if (rec != expectedRecords[i]) {
            std::cerr << "Golden byte-for-byte mismatch at record index " << i << "\n";
            return 1;
        }
        readRecords.push_back(std::move(rec));
    }

    if (r.remaining() != 0) {
        std::cerr << "Golden file has unexpected trailing bytes: " << r.remaining() << "\n";
        return 1;
    }

    if (!validateDecodedSuite(readRecords, suite)) {
        std::cerr << "Golden decoded field validation failed\n";
        return 1;
    }

    std::cout << "Golden parity VERIFIED: " << count << " records matched byte-for-byte and field-for-field.\n";
    return 0;
}

} // namespace ddcoop::test
