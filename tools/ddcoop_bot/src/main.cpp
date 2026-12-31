#include "ddcoop/ingress.hpp"
#include "ddcoop/platform/udp_loopback.hpp"
#include "ddcoop/progression.hpp"
#include "ddcoop/protocol.hpp"
#include "ddcoop/reliability.hpp"
#include "ddcoop/replication.hpp"
#include "ddcoop/save_guard.hpp"
#include "ddcoop/serialization.hpp"
#include "ddcoop/session.hpp"
#include "ddcoop/session_runner.hpp"
#include "ddcoop/voice.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

#include <windows.h>

namespace fs = std::filesystem;

namespace {

using namespace ddcoop;
using namespace ddcoop::platform;

struct BotOptions {
    bool isHost{false};
    bool roleSet{false};
    uint16_t port{0};
    uint16_t hostPort{0};
    PlayerId playerId{0};
    std::string name{"Arisen"};
    std::string pawnName{"MainPawn"};
    uint32_t pawnVoice{1};
    FaultProfile faults{};
    GameId game{GameId::DD2};
    std::string scenario;
    uint32_t expectedPlayers{4};
    fs::path readyFile;
    fs::path resultFile;
    fs::path tokenOutFile;
    fs::path statusFile;
    fs::path stopFile;
    uint64_t reconnectToken{0};
    bool expectReconnect{false};
    uint64_t leaveAfterMs{0};
    uint64_t reconnectAfterMs{0};
    uint64_t durationMs{15000};
    bool crashStayAlive{false};
    uint32_t simPeers{0};
    uint64_t trailDelayMs{850};
    float lateralOffset{0.0f};
    fs::path recordClipFile;
    fs::path replayClipFile;
    bool combatMirror{false};
};

void printUsage() {
    std::cerr << "Usage:\n"
              << "  ddcoop_bot --role host|guest --port <p> [--host-port <hp>] --player-id <id>\n"
              << "             --name <name> --pawn-name <pname> --pawn-voice <vid>\n"
              << "             [--game dd1|dd2] [--fault-loss <f>] [--fault-latency <ms>] [--fault-jitter <ms>]\n"
              << "             [--fault-reorder <f>] [--fault-dup <f>] [--scenario soak4p|live_peer|combat_loot_soak|friend_guest|friend_host|mirror_trail]\n"
              << "             [--expected-players <n>] [--sim-peers <0..2>] [--ready-file <path>] [--result-file <path>]\n"
              << "             [--token-out-file <path>] [--status-file <path>] [--stop-file <path>]\n"
              << "             [--reconnect-token <tok>] [--expect-reconnect] [--crash-stay-alive]\n"
              << "             [--leave-after-ms <ms>] [--reconnect-after-ms <ms>] [--duration-ms <ms>]\n"
              << "             [--trail-delay-ms <ms>] [--lateral-offset <m>] [--record-clip <path>] [--replay-clip <path>] [--combat-mirror]\n";
}

bool generateCsprngU64(uint64_t& out) noexcept {
    using BCryptGenRandomFn = long(__stdcall*)(void*, unsigned char*, unsigned long, unsigned long);
    using RtlGenRandomFn = unsigned char(__stdcall*)(void*, unsigned long);

    if (HMODULE bcrypt = LoadLibraryW(L"bcrypt.dll")) {
        auto fn = reinterpret_cast<BCryptGenRandomFn>(
            reinterpret_cast<void*>(GetProcAddress(bcrypt, "BCryptGenRandom")));
        if (fn != nullptr) {
            constexpr unsigned long kUseSystemPreferredRng = 0x00000002u;
            for (int attempt = 0; attempt < 16; ++attempt) {
                uint64_t candidate = 0;
                const long status = fn(
                    nullptr,
                    reinterpret_cast<unsigned char*>(&candidate),
                    static_cast<unsigned long>(sizeof(candidate)),
                    kUseSystemPreferredRng);
                if (status >= 0 && candidate != 0) {
                    FreeLibrary(bcrypt);
                    out = candidate;
                    return true;
                }
            }
        }
        FreeLibrary(bcrypt);
    }

    if (HMODULE advapi = LoadLibraryW(L"advapi32.dll")) {
        auto fn = reinterpret_cast<RtlGenRandomFn>(
            reinterpret_cast<void*>(GetProcAddress(advapi, "SystemFunction036")));
        if (fn != nullptr) {
            for (int attempt = 0; attempt < 16; ++attempt) {
                uint64_t candidate = 0;
                if (fn(&candidate, static_cast<unsigned long>(sizeof(candidate))) != 0 && candidate != 0) {
                    FreeLibrary(advapi);
                    out = candidate;
                    return true;
                }
            }
        }
        FreeLibrary(advapi);
    }

    return false;
}

uint64_t makeSecureReconnectToken(std::vector<std::string>& errors) {
    uint64_t tok = 0;
    if (!generateCsprngU64(tok) || !isValidReconnectToken(tok)) {
        errors.push_back("OS CSPRNG failed to generate non-zero reconnect token");
        return 0;
    }
    return tok;
}

uint32_t makeProcessConnectionNonce(PlayerId playerId) {
    uint64_t mix = 0;
    if (!generateCsprngU64(mix)) {
        static uint32_t counter = 0;
        std::random_device rd;
        mix = (static_cast<uint64_t>(rd()) << 32) ^ static_cast<uint64_t>(rd());
        mix ^= UdpLoopbackTransport::steadyNowMs() * 0x9E3779B97F4A7C15ULL;
        mix ^= static_cast<uint64_t>(playerId) * 0xBF58476D1CE4E5B9ULL;
        mix ^= static_cast<uint64_t>(++counter) * 0x94D049BB133111EBULL;
    }
    const uint32_t nonce = static_cast<uint32_t>((mix >> 32) ^ mix);
    return nonce == 0 ? 1u : nonce;
}

std::unique_ptr<UdpLoopbackTransport> bindLoopbackTransportWithRetry(uint16_t port, const FaultProfile& faults) {
    auto transport = std::make_unique<UdpLoopbackTransport>(port, faults);
    if (port == 0 || transport->isValid()) {
        return transport;
    }
    // Fixed-port restarts on Windows can briefly hit WSAEADDRINUSE while the previous process socket tears down.
    for (int attempt = 0; attempt < 80; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        transport = std::make_unique<UdpLoopbackTransport>(port, faults);
        if (transport->isValid()) {
            return transport;
        }
    }
    return transport;
}

const char* slotRoleToString(PartySlotRole role) noexcept {
    switch (role) {
    case PartySlotRole::Empty: return "Empty";
    case PartySlotRole::HostArisen: return "HostArisen";
    case PartySlotRole::HostMainPawn: return "HostMainPawn";
    case PartySlotRole::GuestArisen: return "GuestArisen";
    case PartySlotRole::GuestMainPawn: return "GuestMainPawn";
    }
    return "Empty";
}

std::string jsonEscape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default: out.push_back(c); break;
        }
    }
    return out;
}

template <typename MsgT>
std::vector<std::byte> encodeMsgBytes(const MsgT& msg) {
    BinaryWriter w(256);
    encodeMessage(w, msg);
    return w.take();
}

template <typename MsgT>
void sendEvent(
    UdpLoopbackTransport& transport,
    PeerId peer,
    PeerReliabilityChannel& ch,
    const MsgT& msg,
    uint64_t nowMs) {
    const auto bytes = encodeMsgBytes(msg);
    const auto datagram = ch.enqueueEvent(bytes, nowMs);
    (void)transport.send(peer, datagram);
}

template <typename MsgT>
void sendBulk(
    UdpLoopbackTransport& transport,
    PeerId peer,
    PeerReliabilityChannel& ch,
    MessageType mt,
    const MsgT& msg,
    uint64_t nowMs) {
    const auto bytes = encodeMsgBytes(msg);
    const auto chunks = ch.enqueueBulk(static_cast<uint16_t>(mt), bytes, nowMs);
    for (const auto& d : chunks) {
        (void)transport.send(peer, d);
    }
}

template <typename MsgT>
void sendState(
    UdpLoopbackTransport& transport,
    PeerId peer,
    PeerReliabilityChannel& ch,
    const MsgT& msg) {
    const auto bytes = encodeMsgBytes(msg);
    const auto datagram = ch.packState(bytes);
    (void)transport.send(peer, datagram);
}

CharacterProfileMsg makeCharProfile(PlayerId id, const std::string& name) {
    CharacterProfileMsg m{};
    m.playerId = id;
    m.kind = ActorKind::Arisen;
    m.displayName = name;
    m.level = static_cast<uint16_t>(20 + id);
    m.vocationId = static_cast<uint16_t>(1 + (id % 9));
    m.equipIds = {1001u + id, 2001u + id, 3001u + id};
    m.skillIds = {10u + id, 20u + id};
    // >= 1500 bytes so Bulk channel fragments into multiple chunks and checks CRC32.
    m.appearanceBlob.resize(1536);
    for (size_t i = 0; i < m.appearanceBlob.size(); ++i) {
        m.appearanceBlob[i] = static_cast<std::byte>((i * 31u + id * 17u) & 0xFFu);
    }
    return m;
}

PawnVoiceProfileMsg makePawnVoiceProfile(PlayerId id, const std::string& pawnName, uint32_t voiceId) {
    PawnVoiceProfileMsg m{};
    m.ownerPlayerId = id;
    m.pawnName = pawnName;
    m.voiceTypeId = voiceId;
    m.pitchQ8 = static_cast<int16_t>(id * 16 - 32);
    m.inclinationPrimary = static_cast<uint8_t>(1 + (id % 4));
    m.inclinationSecondary = static_cast<uint8_t>(2 + (id % 3));
    m.knowledgeVersion = 1;
    // >= 1200 bytes to exercise Bulk multi-chunk reassembly on PawnVoiceProfile too.
    m.knowledgeBits.resize(1280);
    for (size_t i = 0; i < m.knowledgeBits.size(); ++i) {
        m.knowledgeBits[i] = static_cast<std::byte>((i * 13u + voiceId * 7u) & 0xFFu);
    }
    return m;
}

struct LootRollSummary {
    uint64_t eventId{0};
    uint32_t lootTableId{0};
    uint64_t deterministicSeed{0};
    uint32_t rollValue{0};
};

struct BotMetrics {
    PlayerId localPlayerId{0};
    SessionId sessionId{0};
    uint32_t localConnectionNonce{0};
    bool reached4p{false};
    Epoch epochAt4p{0};
    std::array<PartySlotRole, kMaxPartySize> slotRolesAt4p{};
    bool reached3pAfterLeave{false};
    Epoch epochAt3pAfterLeave{0};
    std::array<PartySlotRole, kMaxPartySize> slotRolesAt3p{};
    bool reached4pReconnect{false};
    Epoch epochAt4pReconnect{0};
    std::array<PartySlotRole, kMaxPartySize> slotRolesAt4pReconnect{};
    std::vector<UtteranceId> voiceGrantUtteranceIds;
    std::vector<LootRollSummary> lootRolls;
    uint64_t totalPacketsSent{0};
    uint64_t totalPacketsReceived{0};
    uint64_t totalPacketsRetransmitted{0};
    uint64_t rejectedSpoofCount{0};
    std::vector<std::string> errors;
};

bool writeAtomicTextFile(const fs::path& p, std::string_view content) {
    if (p.empty()) return true;
    std::error_code ec;
    if (p.has_parent_path()) {
        fs::create_directories(p.parent_path(), ec);
    }
    const fs::path tmp = fs::path(p).concat(".tmp");
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return false;
        out << content;
        out.flush();
        if (!out) return false;
    }
    fs::rename(tmp, p, ec);
    if (ec) {
        fs::remove(p, ec);
        ec.clear();
        fs::rename(tmp, p, ec);
    }
    return !ec;
}

bool writeReadyFile(const fs::path& p, uint16_t port, uint32_t connectionNonce) {
    std::ostringstream os;
    os << "{\"port\": " << port << ", \"connectionNonce\": " << connectionNonce << "}\n";
    return writeAtomicTextFile(p, os.str());
}

bool writeTokenFile(const fs::path& p, uint64_t token) {
    std::ostringstream os;
    os << token << "\n";
    return writeAtomicTextFile(p, os.str());
}

bool writeGuestStatusFile(
    const fs::path& p,
    PlayerId playerId,
    uint32_t connectionNonce,
    Epoch epoch,
    uint8_t activeHumanCount,
    bool soakReady,
    size_t voiceGrantCount) {
    std::ostringstream os;
    os << "{\"playerId\": " << playerId
       << ", \"connectionNonce\": " << connectionNonce
       << ", \"epoch\": " << epoch
       << ", \"activeHumanCount\": " << static_cast<uint32_t>(activeHumanCount)
       << ", \"soakReady\": " << (soakReady ? "true" : "false")
       << ", \"voiceGrantCount\": " << voiceGrantCount
       << "}\n";
    return writeAtomicTextFile(p, os.str());
}

bool writeStatusFile(
    const fs::path& p,
    Epoch epoch,
    uint8_t activeHumanCount,
    bool postLeave3pCommitted,
    bool postReconnect4pCommitted) {
    std::ostringstream os;
    os << "{\"epoch\": " << epoch
       << ", \"activeHumanCount\": " << static_cast<uint32_t>(activeHumanCount)
       << ", \"postLeave3pCommitted\": " << (postLeave3pCommitted ? "true" : "false")
       << ", \"postReconnect4pCommitted\": " << (postReconnect4pCommitted ? "true" : "false")
       << "}\n";
    return writeAtomicTextFile(p, os.str());
}

void writeRoleArray(std::ostringstream& os, const std::array<PartySlotRole, kMaxPartySize>& roles) {
    os << "[";
    for (size_t i = 0; i < kMaxPartySize; ++i) {
        os << "\"" << slotRoleToString(roles[i]) << "\"";
        if (i + 1 < kMaxPartySize) os << ", ";
    }
    os << "]";
}

bool writeResultJson(
    const fs::path& p,
    const SessionStateMachine& session,
    const ProgressionTracker& prog,
    const BotMetrics& metrics) {
    if (p.empty()) return true;
    std::error_code ec;
    if (p.has_parent_path()) {
        fs::create_directories(p.parent_path(), ec);
    }

    const auto& layout = session.layout();
    std::ostringstream os;
    os << "{\n";
    os << "  \"playerId\": " << metrics.localPlayerId << ",\n";
    os << "  \"sessionId\": " << metrics.sessionId << ",\n";
    os << "  \"localConnectionNonce\": " << metrics.localConnectionNonce << ",\n";
    os << "  \"epoch\": " << session.epoch() << ",\n";
    os << "  \"activeHumanCount\": " << static_cast<uint32_t>(layout.activeHumanCount) << ",\n";
    os << "  \"reached4p\": " << (metrics.reached4p ? "true" : "false") << ",\n";
    os << "  \"epochAt4p\": " << metrics.epochAt4p << ",\n";
    os << "  \"reached3pAfterLeave\": " << (metrics.reached3pAfterLeave ? "true" : "false") << ",\n";
    os << "  \"epochAt3pAfterLeave\": " << metrics.epochAt3pAfterLeave << ",\n";
    os << "  \"reached4pReconnect\": " << (metrics.reached4pReconnect ? "true" : "false") << ",\n";
    os << "  \"epochAt4pReconnect\": " << metrics.epochAt4pReconnect << ",\n";
    os << "  \"localMainPawnMode\": \""
       << (session.localSlots().localMainPawnMode == MainPawnMode::ParkedGhostSpeaker
               ? "ParkedGhostSpeaker"
               : "LiveAI")
       << "\",\n";
    os << "  \"slotRoles\": [";
    for (size_t i = 0; i < kMaxPartySize; ++i) {
        os << "\"" << slotRoleToString(layout.slots[i].role) << "\"";
        if (i + 1 < kMaxPartySize) os << ", ";
    }
    os << "],\n";
    os << "  \"slotOwners\": [";
    for (size_t i = 0; i < kMaxPartySize; ++i) {
        os << layout.slots[i].ownerPlayerId;
        if (i + 1 < kMaxPartySize) os << ", ";
    }
    os << "],\n";
    os << "  \"slotRolesAt4p\": ";
    writeRoleArray(os, metrics.slotRolesAt4p);
    os << ",\n";
    os << "  \"slotRolesAt3p\": ";
    writeRoleArray(os, metrics.slotRolesAt3p);
    os << ",\n";
    os << "  \"slotRolesAt4pReconnect\": ";
    writeRoleArray(os, metrics.slotRolesAt4pReconnect);
    os << ",\n";
    os << "  \"voiceGrantUtteranceIds\": [";
    for (size_t i = 0; i < metrics.voiceGrantUtteranceIds.size(); ++i) {
        os << metrics.voiceGrantUtteranceIds[i];
        if (i + 1 < metrics.voiceGrantUtteranceIds.size()) os << ", ";
    }
    os << "],\n";
    os << "  \"arisenXp\": " << prog.totalArisenXp() << ",\n";
    os << "  \"pawnXp\": " << prog.totalPawnXp() << ",\n";
    os << "  \"arisenDcp\": " << prog.totalArisenDcp() << ",\n";
    os << "  \"pawnDcp\": " << prog.totalPawnDcp() << ",\n";
    os << "  \"gold\": " << prog.totalGold() << ",\n";
    os << "  \"lootRolls\": [";
    for (size_t i = 0; i < metrics.lootRolls.size(); ++i) {
        const auto& lr = metrics.lootRolls[i];
        os << "{\"eventId\": " << lr.eventId
           << ", \"lootTableId\": " << lr.lootTableId
           << ", \"deterministicSeed\": \"" << lr.deterministicSeed << "\""
           << ", \"rollValue\": " << lr.rollValue << "}";
        if (i + 1 < metrics.lootRolls.size()) os << ", ";
    }
    os << "],\n";
    os << "  \"packetsSent\": " << metrics.totalPacketsSent << ",\n";
    os << "  \"packetsReceived\": " << metrics.totalPacketsReceived << ",\n";
    os << "  \"packetsRetransmitted\": " << metrics.totalPacketsRetransmitted << ",\n";
    os << "  \"rejectedSpoofCount\": " << metrics.rejectedSpoofCount << ",\n";
    os << "  \"errors\": [";
    for (size_t i = 0; i < metrics.errors.size(); ++i) {
        os << "\"" << jsonEscape(metrics.errors[i]) << "\"";
        if (i + 1 < metrics.errors.size()) os << ", ";
    }
    os << "]\n";
    os << "}\n";

    std::ofstream out(p, std::ios::trunc);
    if (!out) return false;
    out << os.str();
    out.flush();
    return static_cast<bool>(out);
}

struct HostPeerLink {
    PeerId peerId{kInvalidPeerId};
    PlayerId playerId{kInvalidPlayerId};
    PeerReliabilityChannel channel;
    bool welcomed{false};
    bool charProfileReceived{false};
    bool voiceProfileReceived{false};
    bool hostProfilesSent{false};
    bool deadHandled{false};
};

struct DepartedSeat {
    PlayerId playerId{kInvalidPlayerId};
    uint64_t joinOrder{0};
    uint64_t reconnectToken{0};
};

int runHost(const BotOptions& opts) {
    FaultProfile faults = opts.faults;
    faults.seed ^= static_cast<uint64_t>(opts.port) * 0x9E3779B97F4A7C15ULL;

    auto transportPtr = bindLoopbackTransportWithRetry(opts.port, faults);
    if (!transportPtr || !transportPtr->isValid()) {
        std::cerr << "Host failed to bind UDP port " << opts.port << "\n";
        return 1;
    }
    UdpLoopbackTransport& transport = *transportPtr;

    const uint64_t startMs = UdpLoopbackTransport::steadyNowMs();
    const PlayerId hostPlayerId = (opts.playerId != 0) ? opts.playerId : 1;
    const SessionId sessionId = 0xDD2C000100000000ULL | static_cast<uint64_t>(transport.boundPort());
    const uint64_t sessionSeed = 0xA5A5F00D12345678ULL;
    const uint32_t hostConnectionNonce = makeProcessConnectionNonce(hostPlayerId);

    SessionConfig sessionCfg{};
    sessionCfg.hostSpeaksIn3P = false;
    sessionCfg.idleTimeoutMs = 15000;
    sessionCfg.reconnectHoldMs = 60000;
    SessionStateMachine session(sessionCfg);

    BotMetrics metrics{};
    metrics.localPlayerId = hostPlayerId;
    metrics.sessionId = sessionId;
    metrics.localConnectionNonce = hostConnectionNonce;

    session.beginArming();
    if (!session.onBackupVerified(true)) {
        metrics.errors.push_back("Host backup verification failed");
    }
    if (!session.enterLobby(sessionId, hostPlayerId, true)) {
        metrics.errors.push_back("Host enterLobby failed");
    }
    session.beginHandshake();

    const uint64_t hostReconnectToken = makeSecureReconnectToken(metrics.errors);

    RosterMember hostMember{};
    hostMember.playerId = hostPlayerId;
    hostMember.peerId = transport.localPeerId();
    hostMember.displayName = opts.name;
    hostMember.pawnName = opts.pawnName;
    hostMember.joinOrder = 1;
    hostMember.reconnectToken = hostReconnectToken;
    hostMember.isHost = true;
    hostMember.connected = true;
    hostMember.profileReady = true;
    hostMember.stageReady = true;
    hostMember.lastPacketMs = startMs;
    (void)session.addMember(hostMember);

    IngressValidator ingress;

    VoiceArbiterConfig voiceCfg{};
    voiceCfg.tickRateHz = 30;
    voiceCfg.defaultLineDurationTicks = 3;
    voiceCfg.perSpeakerCooldownTicks = 90;
    voiceCfg.dedupWindowTicks = 90;
    voiceCfg.combatMaxAgeTicks = 120;
    VoiceArbiter voiceArbiter(voiceCfg);
    voiceArbiter.registerProfile(VoiceProfile{
        hostPlayerId, opts.name, opts.pawnName, opts.pawnVoice, 0, 1, 2, 1, {}});

    ProgressionTracker progression(sessionSeed);
    EnemyAuthorityRegistry enemyRegistry;
    const NetId bossNetId{kInvalidPlayerId, ActorKind::Enemy, 101};
    EnemySnapshotMsg boss{};
    boss.enemyNetId = bossNetId;
    boss.archetypeId = 500;
    boss.hp = 1000.0f;
    boss.maxHp = 1000.0f;
    boss.flags = 1;
    enemyRegistry.upsertEnemy(boss);

    if (!writeReadyFile(opts.readyFile, transport.boundPort(), hostConnectionNonce)) {
        metrics.errors.push_back("Failed to write ready file");
    }
    if (!opts.statusFile.empty()) {
        (void)writeStatusFile(opts.statusFile, session.epoch(), session.layout().activeHumanCount, false, false);
    }

    std::unordered_map<PeerId, HostPeerLink> peers;
    std::unordered_map<uint64_t, DepartedSeat> departedByToken;
    PlayerId nextAssignedPlayerId = (hostPlayerId == 1) ? 2 : (hostPlayerId + 1);
    const CharacterProfileMsg hostCharProf = makeCharProfile(hostPlayerId, opts.name);
    const PawnVoiceProfileMsg hostVoiceProf = makePawnVoiceProfile(hostPlayerId, opts.pawnName, opts.pawnVoice);

    bool initialReseatStarted = false;
    bool initial4pActive = false;
    bool hostVoiceSent = false;
    bool progressionDispatched = false;
    bool postLeave3pCommitted = false;
    bool hasReconnected = false;
    bool reconnectReseatStarted = false;
    bool postReconnect4pCommitted = false;
    bool postReconnectVoiceGranted = false;
    uint64_t postReconnectVoiceGrantedAtMs = 0;
    bool closingBroadcastSent = false;
    uint64_t postLeaveCommittedAtMs = 0;
    uint64_t postReconnectCommittedAtMs = 0;
    uint64_t closingSentAtMs = 0;
    uint64_t lastResendTickMs = startMs;
    uint64_t lastHeartbeatMs = startMs;

    std::array<Datagram, 64> rxBuf{};
    uint32_t simTick = 1;

    auto broadcastEvent = [&](const auto& msg, uint64_t nowMs) {
        for (auto& [pid, link] : peers) {
            if (link.welcomed && session.findMember(link.playerId) != nullptr) {
                const auto* m = session.findMember(link.playerId);
                if (m && m->connected) {
                    sendEvent(transport, pid, link.channel, msg, nowMs);
                }
            }
        }
    };

    auto startHostReseat = [&](uint64_t nowMs) {
        if (session.state() == SessionState::Active || session.state() == SessionState::Staging) {
            const Epoch nextEpoch = session.highestAttemptedEpoch() + 1;
            if (session.beginReseat(nextEpoch, nowMs)) {
                (void)session.recordReseatAck(hostPlayerId, nextEpoch, true, "");
                ReseatPrepareMsg prep{};
                prep.newEpoch = nextEpoch;
                prep.activeHumanCount = session.barrier().pendingLayout.activeHumanCount;
                prep.slots = session.barrier().pendingLayout.slots;
                broadcastEvent(prep, nowMs);
            }
        }
    };

    auto eraseStalePeerLinks = [&](PlayerId playerId, PeerId keepPeer) {
        for (auto it = peers.begin(); it != peers.end();) {
            if (it->first != keepPeer && it->second.playerId == playerId) {
                transport.close(it->first);
                it = peers.erase(it);
            } else {
                ++it;
            }
        }
    };

    while (true) {
        const uint64_t nowMs = UdpLoopbackTransport::steadyNowMs();
        const uint64_t elapsedMs = nowMs - startMs;
        simTick = static_cast<uint32_t>(1 + (elapsedMs * 30) / 1000);
        voiceArbiter.tick(simTick);

        if (session.checkBarrierTimeout(nowMs)) {
            session.rollbackReseat();
            ReseatRollbackMsg rb{session.epoch(), "reseat_timeout"};
            broadcastEvent(rb, nowMs);
        }

        if (closingBroadcastSent) {
            bool allClosingAcked = true;
            for (const auto& [pid, link] : peers) {
                (void)pid;
                if (link.welcomed && session.findMember(link.playerId) != nullptr) {
                    const auto* m = session.findMember(link.playerId);
                    if (m && m->connected && link.channel.inFlightReliableCount() > 0) {
                        allClosingAcked = false;
                        break;
                    }
                }
            }
            if ((allClosingAcked && nowMs >= closingSentAtMs + 250) || nowMs >= closingSentAtMs + 2000) {
                break;
            }
        }
        const bool readyToClose = opts.expectReconnect
            ? (postReconnect4pCommitted &&
               ((postReconnectVoiceGranted && nowMs >= postReconnectVoiceGrantedAtMs + 1000) ||
                nowMs >= postReconnectCommittedAtMs + 4000))
            : (postLeave3pCommitted && nowMs >= postLeaveCommittedAtMs + 600);
        if (!closingBroadcastSent && readyToClose) {
            LeaveNoticeMsg bye{};
            bye.playerId = hostPlayerId;
            bye.reason = 2; // host_closing
            broadcastEvent(bye, nowMs);
            closingBroadcastSent = true;
            closingSentAtMs = nowMs;
        }
        if (!closingBroadcastSent && elapsedMs >= opts.durationMs) {
            LeaveNoticeMsg bye{};
            bye.playerId = hostPlayerId;
            bye.reason = 2;
            broadcastEvent(bye, nowMs);
            closingBroadcastSent = true;
            closingSentAtMs = nowMs;
        }

        const size_t rxCount = transport.poll(rxBuf);
        for (size_t i = 0; i < rxCount; ++i) {
            const auto& d = rxBuf[i];
            auto it = peers.find(d.peer);
            if (it == peers.end()) {
                PeerReliabilityChannel ch(sessionId, session.epoch());
                ch.setConnectionNonce(hostConnectionNonce);
                ch.setAllowPreSessionHandshake(true);
                it = peers.emplace(d.peer, HostPeerLink{d.peer, kInvalidPlayerId, std::move(ch)}).first;
                transport.accept(d.peer);
            }
            auto& link = it->second;
            const uint32_t prevRemoteNonce = link.channel.remoteConnectionNonce();
            auto rx = link.channel.onReceive(d.payload, nowMs);
            if (!rx.valid) continue;

            if (prevRemoteNonce != 0 && link.channel.remoteConnectionNonce() != prevRemoteNonce) {
                if (link.playerId != kInvalidPlayerId && ingress.peerForPlayer(link.playerId) == d.peer) {
                    ingress.unbindPeer(d.peer);
                }
                link.playerId = kInvalidPlayerId;
                link.welcomed = false;
                link.charProfileReceived = false;
                link.voiceProfileReceived = false;
                link.hostProfilesSent = false;
                link.deadHandled = false;
                link.channel.setAllowPreSessionHandshake(true);
            }

            if (link.playerId != kInvalidPlayerId) {
                session.recordPacketReceived(link.playerId, nowMs);
            }

            if (!rx.statePayload.empty()) {
                BinaryReader sr(rx.statePayload);
                MessageType mt = MessageType::Invalid;
                if (readMessageType(sr, mt) && mt == MessageType::Ping) {
                    if (!ingress.validateSender(d.peer, false, mt)) {
                        ++metrics.rejectedSpoofCount;
                    } else {
                        PingMsg ping{};
                        if (decodeMessage(sr, ping)) {
                            PongMsg pong{};
                            pong.nonce = ping.nonce;
                            pong.clientTimeMs = ping.clientTimeMs;
                            pong.serverTick = simTick;
                            sendState(transport, d.peer, link.channel, pong);
                        }
                    }
                }
            }

            for (const auto& bulk : rx.completedBulk) {
                BinaryReader br(bulk.data);
                const MessageType mt = static_cast<MessageType>(bulk.innerMessageType);
                if (mt == MessageType::CharacterProfile) {
                    CharacterProfileMsg cp{};
                    if (decodeMessage(br, cp)) {
                        if (!ingress.validateSender(d.peer, false, mt, cp.playerId)) {
                            ++metrics.rejectedSpoofCount;
                            continue;
                        }
                        link.charProfileReceived = true;
                        if (auto* m = session.findMemberMutable(link.playerId)) {
                            m->displayName = cp.displayName;
                            if (link.voiceProfileReceived) m->profileReady = true;
                        }
                        if (link.welcomed && link.charProfileReceived && link.voiceProfileReceived) {
                            link.channel.setAllowPreSessionHandshake(false);
                        }
                    } else {
                        metrics.errors.push_back("Failed to decode bulk CharacterProfile");
                    }
                } else if (mt == MessageType::PawnVoiceProfile) {
                    PawnVoiceProfileMsg vp{};
                    if (decodeMessage(br, vp)) {
                        if (!ingress.validateSender(d.peer, false, mt, vp.ownerPlayerId)) {
                            ++metrics.rejectedSpoofCount;
                            continue;
                        }
                        link.voiceProfileReceived = true;
                        std::string pName = opts.name;
                        if (auto* m = session.findMemberMutable(link.playerId)) {
                            pName = m->displayName;
                            m->pawnName = vp.pawnName;
                            if (link.charProfileReceived) m->profileReady = true;
                        }
                        if (link.welcomed && link.charProfileReceived && link.voiceProfileReceived) {
                            link.channel.setAllowPreSessionHandshake(false);
                        }
                        voiceArbiter.registerProfile(VoiceProfile{
                            vp.ownerPlayerId, pName, vp.pawnName, vp.voiceTypeId,
                            vp.pitchQ8, vp.inclinationPrimary, vp.inclinationSecondary,
                            vp.knowledgeVersion, vp.knowledgeBits});
                    } else {
                        metrics.errors.push_back("Failed to decode bulk PawnVoiceProfile");
                    }
                }
            }

            for (const auto& ev : rx.orderedEvents) {
                BinaryReader er(ev.payload);
                MessageType mt = MessageType::Invalid;
                if (!readMessageType(er, mt)) continue;

                switch (mt) {
                case MessageType::Hello: {
                    if (!ingress.validateSender(d.peer, false, mt)) {
                        ++metrics.rejectedSpoofCount;
                        break;
                    }
                    HelloMsg hello{};
                    if (!decodeMessage(er, hello)) {
                        metrics.errors.push_back("Invalid HelloMsg");
                        break;
                    }
                    if (!link.welcomed) {
                        if (hello.reconnectToken != 0) {
                            if (!isValidReconnectToken(hello.reconnectToken)) {
                                RejectMsg rej{2, "Invalid reconnect token"};
                                sendEvent(transport, d.peer, link.channel, rej, nowMs);
                                break;
                            }
                            bool reconnected = false;
                            // 1) Check existing seats in session (held OR still marked connected during fast crash-restart)
                            for (const auto& existing : session.roster()) {
                                if (!existing.isHost && (existing.connected || existing.seatHeld) &&
                                    existing.reconnectToken == hello.reconnectToken) {
                                    if (session.tryReconnect(existing.playerId, hello.reconnectToken, d.peer, nowMs)) {
                                        link.playerId = existing.playerId;
                                        link.welcomed = true;
                                        link.deadHandled = false;
                                        link.charProfileReceived = false;
                                        link.voiceProfileReceived = false;
                                        link.hostProfilesSent = false;
                                        if (auto* m = session.findMemberMutable(link.playerId)) {
                                            m->profileReady = false;
                                            m->stageReady = false;
                                        }
                                        eraseStalePeerLinks(link.playerId, d.peer);
                                        ingress.bindPeer(d.peer, link.playerId);
                                        hasReconnected = true;
                                        reconnectReseatStarted = false;
                                        reconnected = true;
                                        if (session.state() == SessionState::Reseating && session.barrier().failed) {
                                            const std::string reason = session.barrier().failureReason.empty()
                                                ? "member_reconnected_during_reseat"
                                                : session.barrier().failureReason;
                                            session.rollbackReseat();
                                            ReseatRollbackMsg rb{session.epoch(), reason};
                                            broadcastEvent(rb, nowMs);
                                        }
                                    }
                                    break;
                                }
                            }
                            // 2) Check departed seats (left voluntarily then restarted as a new process)
                            if (!reconnected) {
                                const auto depIt = departedByToken.find(hello.reconnectToken);
                                if (depIt == departedByToken.end()) {
                                    RejectMsg rej{2, "Unknown reconnect token"};
                                    sendEvent(transport, d.peer, link.channel, rej, nowMs);
                                    break;
                                }
                                const DepartedSeat saved = depIt->second;
                                RosterMember rm{};
                                rm.playerId = saved.playerId;
                                rm.peerId = d.peer;
                                rm.displayName = hello.playerName;
                                rm.joinOrder = saved.joinOrder;
                                rm.reconnectToken = saved.reconnectToken;
                                rm.isHost = false;
                                rm.connected = true;
                                rm.profileReady = false;
                                rm.stageReady = false;
                                rm.lastPacketMs = nowMs;
                                if (!session.addMember(rm)) {
                                    RejectMsg rej{1, "Party full"};
                                    sendEvent(transport, d.peer, link.channel, rej, nowMs);
                                    break;
                                }
                                departedByToken.erase(depIt);
                                link.playerId = rm.playerId;
                                link.welcomed = true;
                                link.deadHandled = false;
                                hasReconnected = true;
                                reconnectReseatStarted = false;
                                eraseStalePeerLinks(link.playerId, d.peer);
                                ingress.bindPeer(d.peer, link.playerId);
                            }
                        } else {
                            link.playerId = nextAssignedPlayerId++;
                            const uint64_t tok = makeSecureReconnectToken(metrics.errors);
                            if (tok == 0) {
                                RejectMsg rej{3, "Token generation failed"};
                                sendEvent(transport, d.peer, link.channel, rej, nowMs);
                                break;
                            }
                            RosterMember rm{};
                            rm.playerId = link.playerId;
                            rm.peerId = d.peer;
                            rm.displayName = hello.playerName;
                            rm.reconnectToken = tok;
                            rm.isHost = false;
                            rm.connected = true;
                            rm.lastPacketMs = nowMs;
                            if (!session.addMember(rm)) {
                                RejectMsg rej{1, "Party full"};
                                sendEvent(transport, d.peer, link.channel, rej, nowMs);
                                break;
                            }
                            link.welcomed = true;
                            ingress.bindPeer(d.peer, link.playerId);
                        }
                    }

                    const auto* m = session.findMember(link.playerId);
                    WelcomeMsg w{};
                    w.sessionId = sessionId;
                    w.assignedPlayerId = link.playerId;
                    w.reconnectToken = m ? m->reconnectToken : 0;
                    w.sessionSeed = sessionSeed;
                    w.epoch = session.epoch();
                    w.serverTick = simTick;
                    link.channel.setSessionContext(sessionId, session.epoch());
                    sendEvent(transport, d.peer, link.channel, w, nowMs);

                    if (!link.hostProfilesSent) {
                        sendBulk(transport, d.peer, link.channel, MessageType::CharacterProfile, hostCharProf, nowMs);
                        sendBulk(transport, d.peer, link.channel, MessageType::PawnVoiceProfile, hostVoiceProf, nowMs);
                        link.hostProfilesSent = true;
                    }
                    break;
                }
                case MessageType::ReconnectRequest: {
                    if (!ingress.validateSender(d.peer, false, mt)) {
                        ++metrics.rejectedSpoofCount;
                        break;
                    }
                    ReconnectRequestMsg req{};
                    if (!decodeMessage(er, req)) break;
                    bool ok = session.tryReconnect(req.playerId, req.reconnectToken, d.peer, nowMs);
                    if (!ok && req.sessionId == sessionId && isValidReconnectToken(req.reconnectToken)) {
                        const auto depIt = departedByToken.find(req.reconnectToken);
                        if (depIt != departedByToken.end() && depIt->second.playerId == req.playerId) {
                            RosterMember rm{};
                            rm.playerId = depIt->second.playerId;
                            rm.peerId = d.peer;
                            rm.joinOrder = depIt->second.joinOrder;
                            rm.reconnectToken = depIt->second.reconnectToken;
                            rm.isHost = false;
                            rm.connected = true;
                            rm.profileReady = true;
                            rm.stageReady = true;
                            rm.lastPacketMs = nowMs;
                            if (session.addMember(rm)) {
                                departedByToken.erase(depIt);
                                ok = true;
                            }
                        }
                    }
                    if (ok) {
                        link.playerId = req.playerId;
                        link.welcomed = true;
                        link.deadHandled = false;
                        link.charProfileReceived = true;
                        link.voiceProfileReceived = true;
                        link.channel.setAllowPreSessionHandshake(false);
                        eraseStalePeerLinks(link.playerId, d.peer);
                        ingress.bindPeer(d.peer, req.playerId);
                        link.channel.setSessionContext(sessionId, session.epoch());
                        hasReconnected = true;
                        reconnectReseatStarted = true;

                        if (session.state() == SessionState::Reseating && session.barrier().failed) {
                            const std::string reason = session.barrier().failureReason.empty()
                                ? "member_reconnected_during_reseat"
                                : session.barrier().failureReason;
                            session.rollbackReseat();
                            ReseatRollbackMsg rb{session.epoch(), reason};
                            broadcastEvent(rb, nowMs);
                        }

                        WelcomeMsg w{};
                        w.sessionId = sessionId;
                        w.assignedPlayerId = req.playerId;
                        w.reconnectToken = req.reconnectToken;
                        w.sessionSeed = sessionSeed;
                        w.epoch = session.epoch();
                        w.serverTick = simTick;
                        sendEvent(transport, d.peer, link.channel, w, nowMs);
                        if (!link.hostProfilesSent) {
                            sendBulk(transport, d.peer, link.channel, MessageType::CharacterProfile, hostCharProf, nowMs);
                            sendBulk(transport, d.peer, link.channel, MessageType::PawnVoiceProfile, hostVoiceProf, nowMs);
                            link.hostProfilesSent = true;
                        }
                        if (session.isLayoutDirty() || session.layout() != computeLayout(session.roster())) {
                            startHostReseat(nowMs);
                        }
                    } else {
                        RejectMsg rej{2, "Reconnect failed"};
                        sendEvent(transport, d.peer, link.channel, rej, nowMs);
                    }
                    break;
                }
                case MessageType::StageReady: {
                    StageReadyMsg sr{};
                    if (!decodeMessage(er, sr)) break;
                    if (!ingress.validateSender(d.peer, false, mt, sr.playerId)) {
                        ++metrics.rejectedSpoofCount;
                        break;
                    }
                    (void)session.markStageReady(sr.playerId);
                    break;
                }
                case MessageType::ReseatAck: {
                    ReseatAckMsg ack{};
                    if (!decodeMessage(er, ack)) break;
                    if (!ingress.validateSender(d.peer, false, mt, ack.playerId)) {
                        ++metrics.rejectedSpoofCount;
                        break;
                    }
                    if (session.recordReseatAck(ack.playerId, ack.newEpoch, ack.ok, ack.error)) {
                        if (!session.commitReseat()) {
                            metrics.errors.push_back("Host commitReseat failed");
                            break;
                        }
                        for (auto& [pid, l] : peers) {
                            (void)pid;
                            l.channel.setSessionContext(sessionId, session.epoch());
                        }
                        ReseatCommitMsg commit{session.epoch()};
                        broadcastEvent(commit, nowMs);

                        if (session.layout().activeHumanCount == 4 && !initial4pActive) {
                            initial4pActive = true;
                            metrics.reached4p = true;
                            metrics.epochAt4p = session.epoch();
                            for (size_t s = 0; s < kMaxPartySize; ++s) {
                                metrics.slotRolesAt4p[s] = session.layout().slots[s].role;
                            }
                        } else if (initial4pActive && !postLeave3pCommitted && !hasReconnected &&
                                   session.layout().activeHumanCount == 3) {
                            postLeave3pCommitted = true;
                            postLeaveCommittedAtMs = nowMs;
                            metrics.reached3pAfterLeave = true;
                            metrics.epochAt3pAfterLeave = session.epoch();
                            for (size_t s = 0; s < kMaxPartySize; ++s) {
                                metrics.slotRolesAt3p[s] = session.layout().slots[s].role;
                            }
                            if (!opts.statusFile.empty()) {
                                (void)writeStatusFile(
                                    opts.statusFile, session.epoch(), session.layout().activeHumanCount,
                                    postLeave3pCommitted, postReconnect4pCommitted);
                            }
                        } else if (initial4pActive && hasReconnected && !postReconnect4pCommitted &&
                                   session.layout().activeHumanCount == 4) {
                            postReconnect4pCommitted = true;
                            postReconnectCommittedAtMs = nowMs;
                            metrics.reached4pReconnect = true;
                            metrics.epochAt4pReconnect = session.epoch();
                            for (size_t s = 0; s < kMaxPartySize; ++s) {
                                metrics.slotRolesAt4pReconnect[s] = session.layout().slots[s].role;
                            }
                            if (!opts.statusFile.empty()) {
                                (void)writeStatusFile(
                                    opts.statusFile, session.epoch(), session.layout().activeHumanCount,
                                    postLeave3pCommitted, postReconnect4pCommitted);
                            }
                        }
                    }
                    break;
                }
                case MessageType::VoiceIntent: {
                    VoiceIntentMsg vi{};
                    if (!decodeMessage(er, vi)) break;
                    if (!ingress.validateSender(d.peer, false, mt, vi.ownerPlayerId)) {
                        ++metrics.rejectedSpoofCount;
                        break;
                    }
                    const auto grant = voiceArbiter.submitIntent(vi, session.layout(), simTick, false);
                    if (grant.has_value()) {
                        metrics.voiceGrantUtteranceIds.push_back(grant->intent.utteranceId);
                        if (postReconnect4pCommitted && grant->intent.utteranceId >= 200u) {
                            postReconnectVoiceGranted = true;
                            if (postReconnectVoiceGrantedAtMs == 0) {
                                postReconnectVoiceGrantedAtMs = nowMs;
                            }
                        }
                        broadcastEvent(*grant, nowMs);
                    }
                    break;
                }
                case MessageType::HitIntent: {
                    HitIntentMsg hi{};
                    if (!decodeMessage(er, hi)) break;
                    if (!ingress.validateSender(d.peer, false, mt, hi.attackerNetId.ownerPlayerId)) {
                        ++metrics.rejectedSpoofCount;
                        break;
                    }
                    const auto dmg = enemyRegistry.validateAndApplyHit(hi);
                    if (dmg.has_value()) {
                        broadcastEvent(*dmg, nowMs);
                    }
                    break;
                }
                case MessageType::LeaveNotice: {
                    LeaveNoticeMsg ln{};
                    if (!decodeMessage(er, ln)) break;
                    if (!ingress.validateSender(d.peer, false, mt, ln.playerId)) {
                        ++metrics.rejectedSpoofCount;
                        break;
                    }
                    if (const auto* m = session.findMember(ln.playerId)) {
                        if (isValidReconnectToken(m->reconnectToken)) {
                            departedByToken[m->reconnectToken] =
                                DepartedSeat{m->playerId, m->joinOrder, m->reconnectToken};
                        }
                    }
                    if (session.removeMember(ln.playerId)) {
                        ingress.unbindPeer(d.peer);
                        voiceArbiter.removeProfile(ln.playerId);
                        link.channel.setAllowPreSessionHandshake(true);
                        if (session.state() == SessionState::Reseating && session.barrier().failed) {
                            session.rollbackReseat();
                            ReseatRollbackMsg rb{session.epoch(), "member_left"};
                            broadcastEvent(rb, nowMs);
                        }
                        startHostReseat(nowMs);
                    }
                    break;
                }
                default:
                    break;
                }
            }
        }

        // Check if all expected initial players have joined, exchanged bulk profiles, and marked stageReady.
        if (!initialReseatStarted && session.roster().size() >= opts.expectedPlayers) {
            bool allReady = true;
            for (const auto& m : session.roster()) {
                if (!m.profileReady || !m.stageReady) {
                    allReady = false;
                    break;
                }
            }
            if (allReady) {
                initialReseatStarted = true;
                session.onHandshakeComplete();
                session.onProfilesExchanged();
                if (!session.activate()) {
                    metrics.errors.push_back("Host activate failed");
                }
                startHostReseat(nowMs);
            }
        }

        // Check if reconnected player has finished bulk profiles and StageReady -> 4P reconnect reseat!
        if (initial4pActive && !postReconnect4pCommitted &&
            (postLeave3pCommitted || (hasReconnected && session.isLayoutDirty())) &&
            !reconnectReseatStarted && session.roster().size() >= opts.expectedPlayers) {
            bool allReady = true;
            for (const auto& m : session.roster()) {
                if (!m.connected || !m.profileReady || !m.stageReady) {
                    allReady = false;
                    break;
                }
            }
            if (allReady) {
                reconnectReseatStarted = true;
                startHostReseat(nowMs);
            }
        }

        // In 4P Active: emit Host's own VoiceIntent + EnemyKilled + InstancedLootDrop.
        if (initial4pActive && !hostVoiceSent) {
            VoiceIntentMsg vi{};
            vi.ownerPlayerId = hostPlayerId;
            vi.utteranceId = 100u + hostPlayerId;
            vi.lineKey = 5000ULL + hostPlayerId;
            vi.trigger = VoiceTriggerClass::AreaEntered;
            vi.priority = VoicePriority::Discovery;
            vi.subjectNetId = NetId{hostPlayerId, ActorKind::Arisen, 0};
            vi.expiresAtTick = simTick + 60u;
            vi.fromLiveAiPawn = false;
            const auto grant = voiceArbiter.submitIntent(vi, session.layout(), simTick, false);
            if (grant.has_value()) {
                hostVoiceSent = true;
                voiceArbiter.registerPlaybackBypass(
                    grant->intent.ownerPlayerId, grant->intent.lineKey, grant->bypassToken, grant->startTick + 120u);
                if (!voiceArbiter.consumePlaybackBypass(
                        grant->intent.ownerPlayerId, grant->intent.lineKey, grant->bypassToken, simTick)) {
                    metrics.errors.push_back("Host playback bypass token consumption failed");
                }
                metrics.voiceGrantUtteranceIds.push_back(grant->intent.utteranceId);
                broadcastEvent(*grant, nowMs);
            }
        }

        if (initial4pActive && !progressionDispatched) {
            progressionDispatched = true;
            EnemyKilledMsg killed{};
            killed.eventId = 2001ULL;
            killed.enemyNetId = bossNetId;
            killed.enemyArchetypeId = 500u;
            killed.xpReward = 500u;
            killed.dcpReward = 120u;
            killed.goldDropBase = 250u;
            killed.deathPosition = Vec3{10.0f, 0.0f, 5.0f};
            const bool pawnParked =
                (session.localSlots().localMainPawnMode == MainPawnMode::ParkedGhostSpeaker);
            (void)progression.processEnemyKilled(killed, pawnParked);
            broadcastEvent(killed, nowMs);

            InstancedLootDropMsg loot{};
            loot.eventId = 2002ULL;
            loot.lootTableId = 77u;
            loot.sourceArchetypeId = 500u;
            loot.position = killed.deathPosition;
            loot.bonusSeed = 42u;
            const auto roll = progression.processInstancedLootDrop(loot, hostPlayerId);
            if (roll.has_value()) {
                metrics.lootRolls.push_back(LootRollSummary{
                    roll->eventId, roll->lootTableId, roll->deterministicSeed, roll->rollValue});
            }
            broadcastEvent(loot, nowMs);
        }

        // Periodic session tick (idle/seat-hold expiry + barrier timeout)
        const auto evicted = session.tick(nowMs);
        for (PlayerId eid : evicted) {
            voiceArbiter.removeProfile(eid);
            for (auto& [pid, link] : peers) {
                if (link.playerId == eid) {
                    if (ingress.peerForPlayer(eid) == pid) {
                        ingress.unbindPeer(pid);
                    }
                    link.channel.setAllowPreSessionHandshake(true);
                }
            }
        }
        if (session.state() == SessionState::Reseating && session.barrier().failed) {
            const std::string reason = session.barrier().failureReason.empty()
                ? "reseat_timeout"
                : session.barrier().failureReason;
            session.rollbackReseat();
            ReseatRollbackMsg rb{session.epoch(), reason};
            broadcastEvent(rb, nowMs);
        }
        if (!evicted.empty() && session.layout() != computeLayout(session.roster())) {
            startHostReseat(nowMs);
        }

        // Periodic State heartbeats to carry ACKs & exercise State channel
        if (nowMs >= lastHeartbeatMs + 40) {
            lastHeartbeatMs = nowMs;
            EnemySnapshotMsg es = boss;
            es.tick = simTick;
            for (auto& [pid, link] : peers) {
                if (link.welcomed && session.findMember(link.playerId) != nullptr) {
                    sendState(transport, pid, link.channel, es);
                }
            }
        }

        // Pump paced outbound window and flush deferred ACKs on every iteration
        for (auto& [pid, link] : peers) {
            const auto pumped = link.channel.pumpOutbound(nowMs);
            for (const auto& d : pumped) {
                (void)transport.send(pid, d);
            }
            if (link.channel.needsAckFlush(nowMs)) {
                (void)transport.send(pid, link.channel.packAckOnly());
            }
        }

        // Periodic reliable retransmissions & dead-peer handling
        if (nowMs >= lastResendTickMs + 25) {
            lastResendTickMs = nowMs;
            for (auto& [pid, link] : peers) {
                const auto resends = link.channel.collectResends(nowMs);
                for (const auto& d : resends) {
                    (void)transport.send(pid, d);
                }
                if (link.channel.isPeerDead() && !link.deadHandled) {
                    link.deadHandled = true;
                    const PlayerId deadPlayerId = link.playerId;
                    if (deadPlayerId != kInvalidPlayerId) {
                        (void)session.markDisconnected(deadPlayerId, nowMs);
                        if (ingress.peerForPlayer(deadPlayerId) == pid) {
                            ingress.unbindPeer(pid);
                        }
                    }
                    link.playerId = kInvalidPlayerId;
                    link.welcomed = false;
                    link.charProfileReceived = false;
                    link.voiceProfileReceived = false;
                    link.hostProfilesSent = false;
                    link.channel.setAllowPreSessionHandshake(true);
                    if (session.state() == SessionState::Reseating && session.barrier().failed) {
                        const std::string reason = session.barrier().failureReason.empty()
                            ? "peer_dead"
                            : session.barrier().failureReason;
                        session.rollbackReseat();
                        ReseatRollbackMsg rb{session.epoch(), reason};
                        broadcastEvent(rb, nowMs);
                    }
                    if (session.layout() != computeLayout(session.roster())) {
                        startHostReseat(nowMs);
                    }
                }
            }
        }

        transport.flush(nowMs);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    for (const auto& [pid, link] : peers) {
        (void)pid;
        metrics.totalPacketsSent += link.channel.packetsSent();
        metrics.totalPacketsReceived += link.channel.packetsReceived();
        metrics.totalPacketsRetransmitted += link.channel.packetsRetransmitted();
    }
    transportPtr.reset();

    if (!writeResultJson(opts.resultFile, session, progression, metrics)) {
        std::cerr << "Host failed to write result file: " << opts.resultFile.string() << "\n";
        return 1;
    }
    return metrics.errors.empty() ? 0 : 1;
}

int runGuest(const BotOptions& opts) {
    if (opts.hostPort == 0) {
        std::cerr << "Guest requires --host-port\n";
        return 2;
    }

    FaultProfile faults = opts.faults;
    faults.seed ^= static_cast<uint64_t>(opts.port) * 0xBF58476D1CE4E5B9ULL + opts.playerId;

    auto transportPtr = bindLoopbackTransportWithRetry(opts.port, faults);
    if (!transportPtr || !transportPtr->isValid()) {
        std::cerr << "Guest failed to bind UDP port " << opts.port << "\n";
        return 1;
    }

    const uint64_t startMs = UdpLoopbackTransport::steadyNowMs();
    const uint32_t localNonce = makeProcessConnectionNonce(opts.playerId);

    SessionConfig sessionCfg{};
    sessionCfg.hostSpeaksIn3P = false;
    SessionStateMachine session(sessionCfg);

    BotMetrics metrics{};
    metrics.localPlayerId = opts.playerId;
    metrics.localConnectionNonce = localNonce;

    session.beginArming();
    if (!session.onBackupVerified(true)) {
        metrics.errors.push_back("Guest backup verification failed");
    }

    PeerReliabilityChannel channel(0, 0);
    channel.setConnectionNonce(localNonce);
    ProgressionTracker progression(0);
    VoiceArbiter localVoiceArbiter;

    {
    UdpLoopbackTransport& transport = *transportPtr;
    const PeerId hostPeer = UdpLoopbackTransport::makeLoopbackPeerId(opts.hostPort);
    transport.accept(hostPeer);

    if (!writeReadyFile(opts.readyFile, transport.boundPort(), localNonce)) {
        metrics.errors.push_back("Failed to write ready file");
    }

    bool welcomed = false;
    bool profilesAndReadySent = false;
    bool hostCharReceived = false;
    bool hostVoiceReceived = false;
    bool myVoiceGranted = false;
    bool killReceived = false;
    bool lootReceived = false;
    bool guestStatusReadyWritten = false;
    bool leaveSent = false;
    bool reconnectSimulated = false;
    bool hostClosingReceived = false;
    uint64_t leaveSentAtMs = 0;
    uint64_t hostClosingAtMs = 0;
    uint64_t lastVoiceRetryMs = 0;
    uint64_t lastHeartbeatMs = startMs;
    uint64_t lastResendTickMs = startMs;
    uint32_t pingNonce = 1;
    uint64_t reconnectToken = opts.reconnectToken;
    SimTick serverTickBase = 1;
    uint64_t serverTickBaseMs = startMs;

    // Send Hello immediately (with reconnectToken if restarting with saved token)
    {
        HelloMsg hello{};
        hello.build.game = GameId::DD2;
        hello.build.modVersion = GameBuildId{}.modVersion;
        hello.playerName = opts.name;
        hello.versionTag = "0.1.0";
        hello.reconnectToken = opts.reconnectToken;
        sendEvent(transport, hostPeer, channel, hello, startMs);
    }

    std::array<Datagram, 64> rxBuf{};

    while (true) {
        const uint64_t nowMs = UdpLoopbackTransport::steadyNowMs();
        const uint64_t elapsedMs = nowMs - startMs;
        const SimTick estServerTick =
            serverTickBase + static_cast<SimTick>(((nowMs - serverTickBaseMs) * 30ULL) / 1000ULL);

        if (hostClosingReceived && nowMs >= hostClosingAtMs + 150) {
            break;
        }
        if (leaveSent && opts.reconnectAfterMs == 0 &&
            ((channel.inFlightReliableCount() == 0 && nowMs >= leaveSentAtMs + 250) ||
             nowMs >= leaveSentAtMs + 2000)) {
            break;
        }
        if (elapsedMs >= opts.durationMs) {
            break;
        }

        const bool inSimulatedDisconnect =
            (opts.reconnectAfterMs > 0 && opts.leaveAfterMs > 0 &&
             elapsedMs >= opts.leaveAfterMs && elapsedMs < opts.reconnectAfterMs);

        if (opts.reconnectAfterMs > 0 && !reconnectSimulated &&
            elapsedMs >= opts.reconnectAfterMs && welcomed) {
            reconnectSimulated = true;
            const uint32_t freshNonce = makeProcessConnectionNonce(opts.playerId);
            channel.setConnectionNonce(freshNonce);
            metrics.localConnectionNonce = freshNonce;
            ReconnectRequestMsg req{session.sessionId(), metrics.localPlayerId, reconnectToken};
            sendEvent(transport, hostPeer, channel, req, nowMs);
        }

        const size_t rxCount = transport.poll(rxBuf);
        for (size_t i = 0; i < rxCount; ++i) {
            const auto& d = rxBuf[i];
            if (d.peer != hostPeer) continue;
            auto rx = channel.onReceive(d.payload, nowMs);
            if (!rx.valid) continue;

            if (welcomed) {
                session.recordHostPacketReceived(nowMs);
            }

            if (!rx.statePayload.empty()) {
                BinaryReader sr(rx.statePayload);
                MessageType mt = MessageType::Invalid;
                if (readMessageType(sr, mt) && mt == MessageType::Pong) {
                    PongMsg pong{};
                    if (decodeMessage(sr, pong)) {
                        serverTickBase = pong.serverTick;
                        serverTickBaseMs = nowMs;
                    }
                }
            }

            for (const auto& bulk : rx.completedBulk) {
                BinaryReader br(bulk.data);
                const MessageType mt = static_cast<MessageType>(bulk.innerMessageType);
                if (mt == MessageType::CharacterProfile) {
                    CharacterProfileMsg cp{};
                    if (decodeMessage(br, cp)) {
                        hostCharReceived = true;
                    } else {
                        metrics.errors.push_back("Failed to decode host bulk CharacterProfile");
                    }
                } else if (mt == MessageType::PawnVoiceProfile) {
                    PawnVoiceProfileMsg vp{};
                    if (decodeMessage(br, vp)) {
                        hostVoiceReceived = true;
                    } else {
                        metrics.errors.push_back("Failed to decode host bulk PawnVoiceProfile");
                    }
                }
            }

            for (const auto& ev : rx.orderedEvents) {
                BinaryReader er(ev.payload);
                MessageType mt = MessageType::Invalid;
                if (!readMessageType(er, mt)) continue;

                switch (mt) {
                case MessageType::Welcome: {
                    WelcomeMsg w{};
                    if (!decodeMessage(er, w)) {
                        metrics.errors.push_back("Invalid WelcomeMsg");
                        break;
                    }
                    const bool firstWelcome = !welcomed;
                    welcomed = true;
                    metrics.localPlayerId = w.assignedPlayerId;
                    metrics.sessionId = w.sessionId;
                    reconnectToken = w.reconnectToken;
                    serverTickBase = w.serverTick;
                    serverTickBaseMs = nowMs;
                    channel.setSessionContext(w.sessionId, w.epoch);

                    if (firstWelcome) {
                        if (!session.enterLobby(w.sessionId, w.assignedPlayerId, false)) {
                            metrics.errors.push_back("Guest enterLobby failed");
                        }
                        session.beginHandshake();
                        session.onHandshakeComplete();
                        session.onProfilesExchanged();
                        if (!session.activate()) {
                            metrics.errors.push_back("Guest activate failed");
                        }
                    }
                    session.recordHostPacketReceived(nowMs);
                    progression.resetIfSeedChanged(w.sessionSeed);

                    if (!opts.tokenOutFile.empty() && isValidReconnectToken(w.reconnectToken)) {
                        if (!writeTokenFile(opts.tokenOutFile, w.reconnectToken)) {
                            metrics.errors.push_back("Failed to write token out file");
                        }
                    }

                    if (!profilesAndReadySent) {
                        profilesAndReadySent = true;
                        const auto cp = makeCharProfile(w.assignedPlayerId, opts.name);
                        const auto vp = makePawnVoiceProfile(w.assignedPlayerId, opts.pawnName, opts.pawnVoice);
                        sendBulk(transport, hostPeer, channel, MessageType::CharacterProfile, cp, nowMs);
                        sendBulk(transport, hostPeer, channel, MessageType::PawnVoiceProfile, vp, nowMs);
                        StageReadyMsg sr{w.epoch, w.assignedPlayerId, 100u};
                        sendEvent(transport, hostPeer, channel, sr, nowMs);
                    }
                    break;
                }
                case MessageType::Reject: {
                    RejectMsg rj{};
                    if (decodeMessage(er, rj)) {
                        metrics.errors.push_back("Rejected by host: " + rj.reason);
                    }
                    break;
                }
                case MessageType::ReseatPrepare: {
                    ReseatPrepareMsg prep{};
                    if (decodeMessage(er, prep)) {
                        if (session.onReseatPrepareReceived(prep, nowMs)) {
                            ReseatAckMsg ack{prep.newEpoch, metrics.localPlayerId, true, ""};
                            sendEvent(transport, hostPeer, channel, ack, nowMs);
                            session.markLocalReseatAcked();
                        } else {
                            ReseatAckMsg ack{prep.newEpoch, metrics.localPlayerId, false, "epoch_mismatch"};
                            sendEvent(transport, hostPeer, channel, ack, nowMs);
                        }
                    }
                    break;
                }
                case MessageType::ReseatRollback: {
                    ReseatRollbackMsg rb{};
                    if (decodeMessage(er, rb)) {
                        session.rollbackReseat();
                    }
                    break;
                }
                case MessageType::ReseatCommit: {
                    ReseatCommitMsg commit{};
                    if (decodeMessage(er, commit)) {
                        if (session.state() == SessionState::Reseating &&
                            session.barrier().pendingEpoch == commit.newEpoch) {
                            if (!session.commitReseat()) {
                                metrics.errors.push_back("Guest commitReseat failed");
                                break;
                            }
                            channel.setSessionContext(session.sessionId(), session.epoch());
                            if (!metrics.reached4p && session.layout().activeHumanCount == 4) {
                                metrics.reached4p = true;
                                metrics.epochAt4p = session.epoch();
                                for (size_t s = 0; s < kMaxPartySize; ++s) {
                                    metrics.slotRolesAt4p[s] = session.layout().slots[s].role;
                                }
                            } else if (metrics.reached4p && !metrics.reached3pAfterLeave &&
                                       session.layout().activeHumanCount == 3) {
                                metrics.reached3pAfterLeave = true;
                                metrics.epochAt3pAfterLeave = session.epoch();
                                for (size_t s = 0; s < kMaxPartySize; ++s) {
                                    metrics.slotRolesAt3p[s] = session.layout().slots[s].role;
                                }
                            } else if (metrics.reached4p && !metrics.reached4pReconnect &&
                                       session.layout().activeHumanCount == 4) {
                                metrics.reached4pReconnect = true;
                                metrics.epochAt4pReconnect = session.epoch();
                                for (size_t s = 0; s < kMaxPartySize; ++s) {
                                    metrics.slotRolesAt4pReconnect[s] = session.layout().slots[s].role;
                                }
                            }
                        }
                    }
                    break;
                }
                case MessageType::VoiceGrant: {
                    VoiceGrantMsg grant{};
                    if (decodeMessage(er, grant)) {
                        metrics.voiceGrantUtteranceIds.push_back(grant.intent.utteranceId);
                        if (grant.intent.ownerPlayerId == metrics.localPlayerId) {
                            myVoiceGranted = true;
                            localVoiceArbiter.registerPlaybackBypass(
                                grant.intent.ownerPlayerId,
                                grant.intent.lineKey,
                                grant.bypassToken,
                                grant.startTick + 120u);
                            if (!localVoiceArbiter.consumePlaybackBypass(
                                    grant.intent.ownerPlayerId,
                                    grant.intent.lineKey,
                                    grant.bypassToken,
                                    grant.startTick)) {
                                metrics.errors.push_back("Guest playback bypass token consumption failed");
                            }
                        }
                    }
                    break;
                }
                case MessageType::EnemyKilled: {
                    EnemyKilledMsg killed{};
                    if (decodeMessage(er, killed)) {
                        killReceived = true;
                        const bool pawnParked =
                            (session.localSlots().localMainPawnMode == MainPawnMode::ParkedGhostSpeaker);
                        (void)progression.processEnemyKilled(killed, pawnParked);
                    }
                    break;
                }
                case MessageType::InstancedLootDrop: {
                    InstancedLootDropMsg loot{};
                    if (decodeMessage(er, loot)) {
                        lootReceived = true;
                        const auto roll = progression.processInstancedLootDrop(loot, metrics.localPlayerId);
                        if (roll.has_value()) {
                            metrics.lootRolls.push_back(LootRollSummary{
                                roll->eventId, roll->lootTableId, roll->deterministicSeed, roll->rollValue});
                        }
                    }
                    break;
                }
                case MessageType::LeaveNotice: {
                    LeaveNoticeMsg ln{};
                    if (decodeMessage(er, ln) && ln.reason == 2) {
                        hostClosingReceived = true;
                        hostClosingAtMs = nowMs;
                    }
                    break;
                }
                default:
                    break;
                }
            }
        }

        // In 4P Active: send local VoiceIntent until granted.
        if (metrics.reached4p && !myVoiceGranted && !leaveSent && !inSimulatedDisconnect &&
            nowMs >= lastVoiceRetryMs + 350) {
            lastVoiceRetryMs = nowMs;
            const bool isRestarted = (opts.reconnectToken != 0);
            VoiceIntentMsg vi{};
            vi.ownerPlayerId = metrics.localPlayerId;
            vi.utteranceId = (isRestarted ? 200u : 100u) + metrics.localPlayerId;
            vi.lineKey = (isRestarted ? 6000ULL : 5000ULL) + metrics.localPlayerId;
            vi.trigger = static_cast<VoiceTriggerClass>(metrics.localPlayerId % 7u);
            vi.priority = isRestarted ? VoicePriority::Critical : VoicePriority::Combat;
            vi.subjectNetId = NetId{metrics.localPlayerId, ActorKind::Arisen, isRestarted ? uint16_t{1} : uint16_t{0}};
            vi.expiresAtTick = estServerTick + 60u;
            vi.fromLiveAiPawn = false;
            sendEvent(transport, hostPeer, channel, vi, nowMs);
        }

        if (!opts.statusFile.empty() && !guestStatusReadyWritten &&
            metrics.reached4p && myVoiceGranted &&
            metrics.voiceGrantUtteranceIds.size() >= opts.expectedPlayers &&
            killReceived && lootReceived) {
            guestStatusReadyWritten = true;
            if (!writeGuestStatusFile(
                    opts.statusFile,
                    metrics.localPlayerId,
                    metrics.localConnectionNonce,
                    session.epoch(),
                    session.layout().activeHumanCount,
                    true,
                    metrics.voiceGrantUtteranceIds.size())) {
                metrics.errors.push_back("Failed to write guest status file");
            }
        }

        // Voluntary leave after 4P soak completes and leaveAfterMs has elapsed (unless --crash-stay-alive).
        if (!opts.crashStayAlive && opts.leaveAfterMs > 0 && opts.reconnectAfterMs == 0 && !leaveSent && welcomed) {
            const bool soakDone =
                (opts.scenario != "soak4p") ||
                (metrics.reached4p && myVoiceGranted &&
                 metrics.voiceGrantUtteranceIds.size() >= opts.expectedPlayers &&
                 killReceived && lootReceived);
            if (elapsedMs >= opts.leaveAfterMs && (soakDone || elapsedMs >= opts.leaveAfterMs + 4000)) {
                LeaveNoticeMsg ln{metrics.localPlayerId, 0};
                sendEvent(transport, hostPeer, channel, ln, nowMs);
                leaveSent = true;
                leaveSentAtMs = nowMs;
            }
        }

        // Periodic session tick (barrier timeout & host timeout tracking)
        (void)session.tick(nowMs);

        // Periodic State heartbeats to carry ACKs & exercise Ping/Pong
        if (!inSimulatedDisconnect && nowMs >= lastHeartbeatMs + 40) {
            lastHeartbeatMs = nowMs;
            PingMsg ping{pingNonce++, nowMs};
            sendState(transport, hostPeer, channel, ping);
        }

        // Pump paced outbound window and flush deferred ACKs on every iteration
        if (!inSimulatedDisconnect) {
            const auto pumped = channel.pumpOutbound(nowMs);
            for (const auto& d : pumped) {
                (void)transport.send(hostPeer, d);
            }
            if (channel.needsAckFlush(nowMs)) {
                (void)transport.send(hostPeer, channel.packAckOnly());
            }
        }

        // Periodic reliable retransmissions
        if (!inSimulatedDisconnect && nowMs >= lastResendTickMs + 25) {
            lastResendTickMs = nowMs;
            const auto resends = channel.collectResends(nowMs);
            for (const auto& d : resends) {
                (void)transport.send(hostPeer, d);
            }
        }

        transport.flush(nowMs);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    (void)hostCharReceived;
    (void)hostVoiceReceived;
    }
    transportPtr.reset();

    metrics.totalPacketsSent = channel.packetsSent();
    metrics.totalPacketsReceived = channel.packetsReceived();
    metrics.totalPacketsRetransmitted = channel.packetsRetransmitted();

    if (!writeResultJson(opts.resultFile, session, progression, metrics)) {
        std::cerr << "Guest failed to write result file: " << opts.resultFile.string() << "\n";
        return 1;
    }
    return metrics.errors.empty() ? 0 : 1;
}

bool writeLivePeerStatusFile(
    const fs::path& p,
    PlayerId playerId,
    uint32_t connectionNonce,
    bool welcomeReceived,
    SessionId sessionId,
    PlayerId assignedPlayerId,
    Epoch epoch,
    uint8_t activeHumanCount,
    uint64_t reseatCommits,
    uint64_t snapshotsSent,
    uint64_t snapshotsReceived,
    uint64_t voiceGrantsReceived) {
    if (p.empty()) return true;
    std::ostringstream os;
    os << "{\"playerId\": " << playerId
       << ", \"scenario\": \"live_peer\""
       << ", \"localConnectionNonce\": " << connectionNonce
       << ", \"welcomeReceived\": " << (welcomeReceived ? "true" : "false")
       << ", \"sessionId\": " << sessionId
       << ", \"assignedPlayerId\": " << assignedPlayerId
       << ", \"epoch\": " << epoch
       << ", \"activeHumanCount\": " << static_cast<uint32_t>(activeHumanCount)
       << ", \"reseatCommits\": " << reseatCommits
       << ", \"snapshotsSent\": " << snapshotsSent
       << ", \"snapshotsReceived\": " << snapshotsReceived
       << ", \"voiceGrantsReceived\": " << voiceGrantsReceived
       << "}\n";
    return writeAtomicTextFile(p, os.str());
}

bool writeLivePeerResultJson(
    const fs::path& p,
    const BotOptions& opts,
    uint32_t localConnectionNonce,
    bool welcomeReceived,
    SessionId sessionId,
    PlayerId assignedPlayerId,
    const SessionStateMachine& session,
    uint64_t reseatCommits,
    uint64_t snapshotsSent,
    uint64_t snapshotsReceived,
    uint64_t voiceGrantsReceived,
    const std::vector<UtteranceId>& voiceGrantUtteranceIds,
    bool hasHostAnchorPos,
    const Vec3& hostFirstPos,
    const Vec3& hostLastPos,
    uint64_t packetsRetransmitted,
    const std::vector<std::string>& errors) {
    if (p.empty()) return true;
    const auto& layout = session.layout();
    std::ostringstream os;
    os << "{\n";
    os << "  \"playerId\": " << opts.playerId << ",\n";
    os << "  \"scenario\": \"live_peer\",\n";
    os << "  \"localConnectionNonce\": " << localConnectionNonce << ",\n";
    os << "  \"welcomeReceived\": " << (welcomeReceived ? "true" : "false") << ",\n";
    os << "  \"sessionId\": " << sessionId << ",\n";
    os << "  \"assignedPlayerId\": " << assignedPlayerId << ",\n";
    os << "  \"epoch\": " << session.epoch() << ",\n";
    os << "  \"activeHumanCount\": " << static_cast<uint32_t>(layout.activeHumanCount) << ",\n";
    os << "  \"slotRoles\": [";
    for (size_t i = 0; i < kMaxPartySize; ++i) {
        os << "\"" << slotRoleToString(layout.slots[i].role) << "\"";
        if (i + 1 < kMaxPartySize) os << ", ";
    }
    os << "],\n";
    os << "  \"reseatCommits\": " << reseatCommits << ",\n";
    os << "  \"snapshotsSent\": " << snapshotsSent << ",\n";
    os << "  \"snapshotsReceived\": " << snapshotsReceived << ",\n";
    os << "  \"voiceGrantsReceived\": " << voiceGrantsReceived << ",\n";
    os << "  \"voiceGrantUtteranceIds\": [";
    for (size_t i = 0; i < voiceGrantUtteranceIds.size(); ++i) {
        os << voiceGrantUtteranceIds[i];
        if (i + 1 < voiceGrantUtteranceIds.size()) os << ", ";
    }
    os << "],\n";
    os << "  \"hasHostAnchorPos\": " << (hasHostAnchorPos ? "true" : "false") << ",\n";
    os << "  \"hostFirstPos\": [" << hostFirstPos.x << ", " << hostFirstPos.y << ", " << hostFirstPos.z << "],\n";
    os << "  \"hostLastPos\": [" << hostLastPos.x << ", " << hostLastPos.y << ", " << hostLastPos.z << "],\n";
    os << "  \"packetsRetransmitted\": " << packetsRetransmitted << ",\n";
    os << "  \"errors\": [";
    for (size_t i = 0; i < errors.size(); ++i) {
        os << "\"" << jsonEscape(errors[i]) << "\"";
        if (i + 1 < errors.size()) os << ", ";
    }
    os << "]\n";
    os << "}\n";
    return writeAtomicTextFile(p, os.str());
}

int runLivePeerGuest(const BotOptions& opts) {
    if (opts.hostPort == 0) {
        std::cerr << "live_peer guest requires --host-port\n";
        return 2;
    }

    FaultProfile faults = opts.faults;
    faults.seed ^= static_cast<uint64_t>(opts.port) * 0xBF58476D1CE4E5B9ULL + opts.playerId;

    auto transportPtr = bindLoopbackTransportWithRetry(opts.port, faults);
    if (!transportPtr || !transportPtr->isValid()) {
        std::cerr << "live_peer guest failed to bind UDP port " << opts.port << "\n";
        return 1;
    }

    const uint64_t startMs = UdpLoopbackTransport::steadyNowMs();
    const uint32_t localNonce = makeProcessConnectionNonce(opts.playerId);

    SessionConfig sessionCfg{};
    sessionCfg.hostSpeaksIn3P = false;
    SessionStateMachine session(sessionCfg);

    std::vector<std::string> errors;
    session.beginArming();
    if (!session.onBackupVerified(true)) {
        errors.push_back("live_peer backup verification failed");
    }
    if (!session.enterLobby(0, 0, false)) {
        errors.push_back("live_peer enterLobby failed");
    }
    session.beginHandshake();

    PeerReliabilityChannel channel(0, 0);
    channel.setConnectionNonce(localNonce);
    channel.setAllowPreSessionHandshake(true);

    IngressValidator ingress;
    bool welcomeReceived = false;
    SessionId sessionId = 0;
    PlayerId assignedPlayerId = kInvalidPlayerId;
    Epoch lastWrittenEpoch = 0;
    bool lastWrittenWelcome = false;
    uint64_t reseatCommits = 0;
    uint64_t snapshotsSent = 0;
    uint64_t snapshotsReceived = 0;
    uint64_t voiceGrantsReceived = 0;
    std::vector<UtteranceId> voiceGrantUtteranceIds;
    Vec3 hostAnchorPos{};
    bool hasHostAnchorPos = false;
    uint32_t hostAnchorActionId = 0;
    Vec3 hostFirstPos{};
    Vec3 hostLastPos{};

    {
        UdpLoopbackTransport& transport = *transportPtr;
        const PeerId hostPeer = UdpLoopbackTransport::makeLoopbackPeerId(opts.hostPort);
        transport.accept(hostPeer);
        ingress.bindPeer(hostPeer, 1u);

        if (!writeReadyFile(opts.readyFile, transport.boundPort(), localNonce)) {
            errors.push_back("Failed to write ready file");
        }

        auto maybeUpdateStatus = [&]() {
            if (!opts.statusFile.empty() &&
                (welcomeReceived != lastWrittenWelcome || session.epoch() != lastWrittenEpoch)) {
                lastWrittenWelcome = welcomeReceived;
                lastWrittenEpoch = session.epoch();
                if (!writeLivePeerStatusFile(
                        opts.statusFile,
                        opts.playerId,
                        localNonce,
                        welcomeReceived,
                        sessionId,
                        assignedPlayerId,
                        session.epoch(),
                        session.layout().activeHumanCount,
                        reseatCommits,
                        snapshotsSent,
                        snapshotsReceived,
                        voiceGrantsReceived)) {
                    errors.push_back("Failed to write live_peer status file");
                }
            }
        };

        // Send Hello with verified build ID for --game dd1|dd2
        {
            HelloMsg hello{};
            hello.build.game = opts.game;
            const std::string_view expectedHex =
                (opts.game == GameId::DD1_DarkArisen) ? kDd1ExpectedExeSha256Hex : kDd2ExpectedExeSha256Hex;
            if (!fromHex(expectedHex, hello.build.exeSha256)) {
                errors.push_back("Failed to parse expected executable SHA-256");
            }
            hello.build.modVersion = GameBuildId{}.modVersion;
            hello.playerName = opts.name;
            hello.versionTag = "dd-coop";
            hello.reconnectToken = opts.reconnectToken;
            sendEvent(transport, hostPeer, channel, hello, startMs);
        }

        bool profilesSent = false;
        bool firstVoiceSent = false;
        bool secondVoiceSent = false;
        bool leaveSent = false;
        bool hostClosingReceived = false;
        bool rejected = false;
        uint64_t welcomeAtMs = 0;
        uint64_t firstVoiceSentAtMs = 0;
        uint64_t leaveSentAtMs = 0;
        uint64_t hostClosingAtMs = 0;
        uint64_t lastPingMs = startMs;
        uint64_t lastSnapshotMs = startMs;
        uint64_t lastResendTickMs = startMs;
        uint32_t pingNonce = 1;
        SimTick tickOffset = 0;
        std::array<Datagram, 64> rxBuf{};

        while (!rejected) {
            const uint64_t nowMs = UdpLoopbackTransport::steadyNowMs();
            const uint64_t elapsedMs = nowMs - startMs;
            const SimTick estServerTick =
                tickOffset + static_cast<SimTick>((elapsedMs * 30ULL) / 1000ULL);

            if (hostClosingReceived && nowMs >= hostClosingAtMs + 150) {
                break;
            }
            if (leaveSent &&
                ((channel.inFlightReliableCount() == 0 && nowMs >= leaveSentAtMs + 250) ||
                 nowMs >= leaveSentAtMs + 1500)) {
                break;
            }

            bool stopRequested = (elapsedMs >= opts.durationMs);
            if (!stopRequested && !opts.stopFile.empty()) {
                std::error_code ec;
                if (fs::exists(opts.stopFile, ec)) {
                    stopRequested = true;
                }
            }
            if (stopRequested && !leaveSent) {
                if (!welcomeReceived) {
                    break;
                }
                LeaveNoticeMsg ln{assignedPlayerId, 0};
                sendEvent(transport, hostPeer, channel, ln, nowMs);
                leaveSent = true;
                leaveSentAtMs = nowMs;
            }

            const size_t rxCount = transport.poll(rxBuf);
            for (size_t i = 0; i < rxCount; ++i) {
                const auto& d = rxBuf[i];
                if (d.peer != hostPeer) continue;
                auto rx = channel.onReceive(d.payload, nowMs);
                if (!rx.valid) continue;

                if (welcomeReceived) {
                    session.recordHostPacketReceived(nowMs);
                }

                if (!rx.statePayload.empty()) {
                    BinaryReader sr(rx.statePayload);
                    MessageType mt = MessageType::Invalid;
                    if (readMessageType(sr, mt)) {
                        if (mt == MessageType::ActorSnapshot) {
                            ActorSnapshotMsg snap{};
                            if (ingress.validateSender(d.peer, true, mt) && decodeMessage(sr, snap)) {
                                ++snapshotsReceived;
                                if (snap.netId.ownerPlayerId == 1 &&
                                    snap.netId.kind == ActorKind::Arisen &&
                                    std::isfinite(snap.position.x) &&
                                    std::isfinite(snap.position.y) &&
                                    std::isfinite(snap.position.z) &&
                                    (std::fabs(snap.position.x) +
                                     std::fabs(snap.position.y) +
                                     std::fabs(snap.position.z)) > 0.01f) {
                                    if (!hasHostAnchorPos) {
                                        hasHostAnchorPos = true;
                                        hostFirstPos = snap.position;
                                    }
                                    hostAnchorPos = snap.position;
                                    hostLastPos = snap.position;
                                    if (snap.activeActionId != 0) {
                                        hostAnchorActionId = snap.activeActionId;
                                    }
                                }
                            }
                        } else if (mt == MessageType::EnemySnapshot) {
                            EnemySnapshotMsg es{};
                            if (ingress.validateSender(d.peer, true, mt)) {
                                (void)decodeMessage(sr, es);
                            }
                        } else if (mt == MessageType::Pong) {
                            PongMsg pong{};
                            (void)decodeMessage(sr, pong);
                        }
                    }
                }

                for (const auto& bulk : rx.completedBulk) {
                    BinaryReader br(bulk.data);
                    const MessageType mt = static_cast<MessageType>(bulk.innerMessageType);
                    if (mt == MessageType::CharacterProfile) {
                        CharacterProfileMsg cp{};
                        if (!decodeMessage(br, cp) || !ingress.validateSender(d.peer, true, mt, cp.playerId)) {
                            errors.push_back("Invalid bulk CharacterProfile from host");
                        }
                    } else if (mt == MessageType::PawnVoiceProfile) {
                        PawnVoiceProfileMsg vp{};
                        if (!decodeMessage(br, vp) || !ingress.validateSender(d.peer, true, mt, vp.ownerPlayerId)) {
                            errors.push_back("Invalid bulk PawnVoiceProfile from host");
                        }
                    }
                }

                for (const auto& ev : rx.orderedEvents) {
                    BinaryReader er(ev.payload);
                    MessageType mt = MessageType::Invalid;
                    if (!readMessageType(er, mt)) continue;

                    switch (mt) {
                    case MessageType::Welcome: {
                        WelcomeMsg w{};
                        if (!ingress.validateSender(d.peer, true, mt) || !decodeMessage(er, w)) {
                            errors.push_back("Invalid WelcomeMsg");
                            break;
                        }
                        const bool firstWelcome = !welcomeReceived;
                        welcomeReceived = true;
                        if (firstWelcome) {
                            welcomeAtMs = nowMs;
                        }
                        sessionId = w.sessionId;
                        assignedPlayerId = w.assignedPlayerId;
                        tickOffset = w.serverTick - static_cast<SimTick>((elapsedMs * 30ULL) / 1000ULL);
                        channel.setSessionContext(w.sessionId, w.epoch);
                        channel.setAllowPreSessionHandshake(false);

                        if (firstWelcome) {
                            if (!session.onWelcomeReceived(w)) {
                                errors.push_back("live_peer onWelcomeReceived failed");
                            }
                            session.onProfilesExchanged();
                        }
                        session.recordHostPacketReceived(nowMs);

                        if (!opts.tokenOutFile.empty() && isValidReconnectToken(w.reconnectToken)) {
                            if (!writeTokenFile(opts.tokenOutFile, w.reconnectToken)) {
                                errors.push_back("Failed to write token out file");
                            }
                        }

                        if (!profilesSent) {
                            profilesSent = true;
                            const auto cp = makeCharProfile(w.assignedPlayerId, opts.name);
                            const auto vp = makePawnVoiceProfile(w.assignedPlayerId, opts.pawnName, opts.pawnVoice);
                            sendBulk(transport, hostPeer, channel, MessageType::CharacterProfile, cp, nowMs);
                            sendBulk(transport, hostPeer, channel, MessageType::PawnVoiceProfile, vp, nowMs);
                            StageReadyMsg sr{w.epoch, w.assignedPlayerId, 0u};
                            sendEvent(transport, hostPeer, channel, sr, nowMs);
                        }
                        maybeUpdateStatus();
                        break;
                    }
                    case MessageType::Reject: {
                        RejectMsg rj{};
                        if (decodeMessage(er, rj)) {
                            errors.push_back("Rejected by host: " + rj.reason);
                        } else {
                            errors.push_back("Rejected by host");
                        }
                        rejected = true;
                        break;
                    }
                    case MessageType::ReseatPrepare: {
                        ReseatPrepareMsg prep{};
                        if (!ingress.validateSender(d.peer, true, mt) || !decodeMessage(er, prep)) {
                            errors.push_back("Invalid ReseatPrepareMsg");
                            break;
                        }
                        const bool ok = session.onReseatPrepareReceived(prep, nowMs);
                        ReseatAckMsg ack{prep.newEpoch, assignedPlayerId, ok, ok ? "" : "Invalid reseat epoch"};
                        sendEvent(transport, hostPeer, channel, ack, nowMs);
                        if (ok) {
                            session.markLocalReseatAcked();
                        }
                        break;
                    }
                    case MessageType::ReseatCommit: {
                        ReseatCommitMsg commit{};
                        if (!ingress.validateSender(d.peer, true, mt) || !decodeMessage(er, commit)) {
                            errors.push_back("Invalid ReseatCommitMsg");
                            break;
                        }
                        if (session.state() == SessionState::Reseating &&
                            session.barrier().pendingEpoch == commit.newEpoch) {
                            if (!session.commitReseat()) {
                                errors.push_back("live_peer commitReseat failed");
                                break;
                            }
                            channel.setSessionContext(session.sessionId(), session.epoch());
                            ++reseatCommits;
                            maybeUpdateStatus();
                        }
                        break;
                    }
                    case MessageType::ReseatRollback: {
                        ReseatRollbackMsg rb{};
                        if (ingress.validateSender(d.peer, true, mt) && decodeMessage(er, rb)) {
                            if (session.barrier().active) {
                                session.rollbackReseat();
                            }
                        }
                        break;
                    }
                    case MessageType::Ping: {
                        PingMsg ping{};
                        if (ingress.validateSender(d.peer, true, mt) && decodeMessage(er, ping)) {
                            PongMsg pong{ping.nonce, ping.clientTimeMs, estServerTick};
                            sendEvent(transport, hostPeer, channel, pong, nowMs);
                        }
                        break;
                    }
                    case MessageType::Pong: {
                        PongMsg pong{};
                        if (ingress.validateSender(d.peer, true, mt) && decodeMessage(er, pong)) {
                            tickOffset = pong.serverTick - static_cast<SimTick>((elapsedMs * 30ULL) / 1000ULL);
                        }
                        break;
                    }
                    case MessageType::VoiceGrant: {
                        VoiceGrantMsg grant{};
                        if (ingress.validateSender(d.peer, true, mt) && decodeMessage(er, grant)) {
                            ++voiceGrantsReceived;
                            voiceGrantUtteranceIds.push_back(grant.intent.utteranceId);
                        }
                        break;
                    }
                    case MessageType::LeaveNotice: {
                        LeaveNoticeMsg ln{};
                        if (ingress.validateSender(d.peer, true, mt, ln.playerId) && decodeMessage(er, ln)) {
                            hostClosingReceived = true;
                            hostClosingAtMs = nowMs;
                        }
                        break;
                    }
                    case MessageType::StageTransitionBarrier: {
                        StageTransitionBarrierMsg stb{};
                        if (ingress.validateSender(d.peer, true, mt) && decodeMessage(er, stb) && !stb.isRelease) {
                            StageReadyMsg sr{stb.epoch, assignedPlayerId, stb.targetAreaId};
                            sendEvent(transport, hostPeer, channel, sr, nowMs);
                        }
                        break;
                    }
                    default:
                        break;
                    }
                }
            }

            if (rejected) break;

            if (welcomeReceived && !leaveSent && !hostClosingReceived) {
                if (nowMs >= lastPingMs + 2000) {
                    lastPingMs = nowMs;
                    PingMsg ping{pingNonce++, nowMs};
                    sendEvent(transport, hostPeer, channel, ping, nowMs);
                }

                if (session.state() == SessionState::Active && nowMs >= lastSnapshotMs + 50) {
                    lastSnapshotMs = nowMs;
                    ActorSnapshotMsg snap{};
                    snap.netId = NetId{assignedPlayerId, ActorKind::Arisen, 0};
                    snap.tick = estServerTick;
                    if (hasHostAnchorPos) {
                        const float tSec = static_cast<float>(elapsedMs) * 0.001f;
                        const float radius = 2.5f + 0.5f * static_cast<float>(assignedPlayerId);
                        const float theta = tSec * 0.9f + static_cast<float>(assignedPlayerId) * 1.57f;
                        const float vx = -radius * 0.9f * std::sin(theta);
                        const float vz = radius * 0.9f * std::cos(theta);
                        const float yaw = std::atan2(vx, vz);
                        snap.position = Vec3{
                            hostAnchorPos.x + radius * std::cos(theta),
                            hostAnchorPos.y,
                            hostAnchorPos.z + radius * std::sin(theta)};
                        snap.velocity = Vec3{vx, 0.0f, vz};
                        snap.rotation = Quat{0.0f, std::sin(yaw * 0.5f), 0.0f, std::cos(yaw * 0.5f)};
                    } else {
                        const PlayerId fallbackId = (assignedPlayerId != kInvalidPlayerId)
                            ? assignedPlayerId
                            : opts.playerId;
                        snap.position = Vec3{static_cast<float>(fallbackId) * 2.0f, 0.0f, 0.0f};
                        snap.velocity = Vec3{0.0f, 0.0f, 0.0f};
                        snap.rotation = Quat{0.0f, 0.0f, 0.0f, 1.0f};
                    }
                    snap.locomotionState = 2u;
                    snap.activeActionId = hostAnchorActionId;
                    snap.hp = 1000.0f;
                    snap.maxHp = 1000.0f;
                    snap.stamina = 1000.0f;
                    snap.maxStamina = 1000.0f;
                    snap.flags = 1u;
                    sendState(transport, hostPeer, channel, snap);
                    ++snapshotsSent;
                }

                if (!firstVoiceSent && session.state() == SessionState::Active && nowMs >= welcomeAtMs + 1500) {
                    firstVoiceSent = true;
                    firstVoiceSentAtMs = nowMs;
                    VoiceIntentMsg vi{};
                    vi.ownerPlayerId = assignedPlayerId;
                    vi.utteranceId = 100u + assignedPlayerId;
                    vi.lineKey = 5000ULL + assignedPlayerId;
                    vi.trigger = VoiceTriggerClass::CombatCallout;
                    vi.priority = VoicePriority::Combat;
                    vi.subjectNetId = NetId{assignedPlayerId, ActorKind::Arisen, 0};
                    vi.expiresAtTick = estServerTick + 45u;
                    vi.fromLiveAiPawn = (session.layout().activeHumanCount <= 2);
                    sendEvent(transport, hostPeer, channel, vi, nowMs);
                }

                if (firstVoiceSent && !secondVoiceSent &&
                    session.state() == SessionState::Active &&
                    session.layout().activeHumanCount >= 4 &&
                    nowMs >= firstVoiceSentAtMs + 4200) {
                    secondVoiceSent = true;
                    VoiceIntentMsg vi{};
                    vi.ownerPlayerId = assignedPlayerId;
                    vi.utteranceId = 200u + assignedPlayerId;
                    vi.lineKey = 6000ULL + assignedPlayerId;
                    vi.trigger = VoiceTriggerClass::AreaEntered;
                    vi.priority = VoicePriority::Discovery;
                    vi.subjectNetId = NetId{assignedPlayerId, ActorKind::Arisen, 0};
                    vi.expiresAtTick = estServerTick + 45u;
                    vi.fromLiveAiPawn = false;
                    sendEvent(transport, hostPeer, channel, vi, nowMs);
                }
            }

            (void)session.tick(nowMs);

            for (const auto& d : channel.pumpOutbound(nowMs)) {
                (void)transport.send(hostPeer, d);
            }
            if (channel.needsAckFlush(nowMs)) {
                (void)transport.send(hostPeer, channel.packAckOnly());
            }
            if (nowMs >= lastResendTickMs + 25) {
                lastResendTickMs = nowMs;
                for (const auto& d : channel.collectResends(nowMs)) {
                    (void)transport.send(hostPeer, d);
                }
            }
            if (channel.isPeerDead()) {
                errors.push_back("Host link lost (max resends exceeded)");
                break;
            }

            transport.flush(nowMs);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }

        maybeUpdateStatus();
    }
    transportPtr.reset();

    const uint64_t packetsRetransmitted = channel.packetsRetransmitted();
    if (!writeLivePeerResultJson(
            opts.resultFile,
            opts,
            localNonce,
            welcomeReceived,
            sessionId,
            assignedPlayerId,
            session,
            reseatCommits,
            snapshotsSent,
            snapshotsReceived,
            voiceGrantsReceived,
            voiceGrantUtteranceIds,
            hasHostAnchorPos,
            hostFirstPos,
            hostLastPos,
            packetsRetransmitted,
            errors)) {
        std::cerr << "live_peer guest failed to write result file: " << opts.resultFile.string() << "\n";
        return 1;
    }
    return errors.empty() ? 0 : 1;
}

class BotAdapter final : public IGameAdapter {
public:
    BotAdapter(bool isHost, PlayerId localPlayerId, GameId game, std::string name, std::string pawnName)
        : isHost_(isHost),
          localPlayerId_(localPlayerId),
          build_{game, {}, GameBuildId{}.modVersion},
          name_(std::move(name)),
          pawnName_(std::move(pawnName)) {
        if (isHost_) {
            const NetId e1{0u, ActorKind::Enemy, 1u};
            const NetId e2{0u, ActorKind::Enemy, 2u};
            hostEnemyOrder_ = {e1, e2};
            enemies_[e1] = EnemySnapshotMsg{
                e1, 500u, 1u, Vec3{45.0f, 0.0f, 50.0f}, {}, {}, 0u, 0u, 1000.0f, 1000.0f, 1u};
            enemies_[e2] = EnemySnapshotMsg{
                e2, 501u, 1u, Vec3{55.0f, 0.0f, 50.0f}, {}, {}, 0u, 0u, 1000.0f, 1000.0f, 1u};
        }
    }

    GameBuildId build() const override { return build_; }
    bool isBuildVerified() const override { return true; }
    bool atSafePoint() const override { return true; }

    ActorHandle spawnPuppet(const CharacterProfileMsg& desc, LocalEngineSlot seat) override {
        (void)desc;
        (void)seat;
        const ActorHandle h = nextHandle_++;
        activeHandles_.insert(h);
        return h;
    }

    void despawnPuppet(ActorHandle handle) override {
        activeHandles_.erase(handle);
    }

    void applyState(ActorHandle handle, const ActorStateSample& state) override {
        (void)handle;
        (void)state;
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
        const float base = static_cast<float>(id.ownerPlayerId) * 4.0f;
        s.position = Vec3{base, 0.0f, 10.0f};
        s.rotation = Quat{0.0f, 0.0f, 0.0f, 1.0f};
        s.locomotionState = 1u;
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
        voiceGrantUtteranceIds_.push_back(grant.intent.utteranceId);
        return true;
    }

    bool applyLocalRewards(const LocalRewardGrant& reward) override {
        arisenXp_ += reward.arisenXp;
        pawnXp_ += reward.mainPawnXp;
        arisenDcp_ += reward.arisenDcp;
        pawnDcp_ += reward.mainPawnDcp;
        gold_ += reward.gold;
        return true;
    }

    bool spawnInstancedLoot(const InstancedLootRoll& loot) override {
        spawnedLoots_.push_back(loot);
        return true;
    }

    bool applyQuestAdvance(const QuestSyncEventMsg& event) override {
        questStages_[event.questId] = event.toStage;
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
        CharacterProfileMsg p{};
        p.playerId = localPlayerId_;
        p.kind = kind;
        p.displayName = (kind == ActorKind::Arisen) ? name_ : pawnName_;
        p.level = static_cast<uint16_t>(20u + localPlayerId_ + profileVersion_ * 5u);
        p.vocationId = static_cast<uint16_t>(1u + ((localPlayerId_ + profileVersion_) % 9u));
        p.equipIds = {
            static_cast<uint32_t>(1001u + localPlayerId_ + profileVersion_),
            static_cast<uint32_t>(2001u + localPlayerId_),
            static_cast<uint32_t>(3001u + localPlayerId_),
        };
        p.skillIds = {
            static_cast<uint32_t>(10u + localPlayerId_),
            static_cast<uint32_t>(20u + localPlayerId_),
        };
        p.appearanceBlob.resize(128);
        for (size_t i = 0; i < p.appearanceBlob.size(); ++i) {
            p.appearanceBlob[i] = static_cast<std::byte>(
                (i * 19u + localPlayerId_ * 13u + profileVersion_ * 7u + static_cast<uint32_t>(kind)) & 0xFFu);
        }
        return p;
    }

    bool applyRemoteProfile(ActorHandle handle, const CharacterProfileMsg& profile) override {
        (void)handle;
        (void)profile;
        ++profilesAppliedCount_;
        return true;
    }

    bool sampleHostEnemies(std::vector<EnemySnapshotMsg>& out) override {
        if (!isHost_) return false;
        const SimTick t = enemySampleTick_++;
        for (const NetId id : hostEnemyOrder_) {
            const auto it = enemies_.find(id);
            if (it != enemies_.end() && (it->second.flags & 1u) != 0u) {
                it->second.tick = t;
                out.push_back(it->second);
            }
        }
        return !out.empty();
    }

    bool applyEnemySnapshot(const EnemySnapshotMsg& snap) override {
        enemies_[snap.enemyNetId] = snap;
        ++enemySnapshotsAppliedCount_;
        return true;
    }

    bool applyDamageApplied(const DamageAppliedMsg& dmg) override {
        const auto it = enemies_.find(dmg.targetNetId);
        if (it != enemies_.end()) {
            it->second.hp = std::max(0.0f, dmg.newHp);
            if (it->second.hp <= 0.0f) {
                it->second.flags = static_cast<uint8_t>(it->second.flags & ~1u);
            }
        }
        ++damagesAppliedCount_;
        return true;
    }

    bool applyClimbState(ActorHandle climberHandle, const ClimbStateMsg& climb) override {
        (void)climberHandle;
        (void)climb;
        ++climbsAppliedCount_;
        return true;
    }

    std::optional<uint32_t> localQuestStage(uint32_t questId) const override {
        const auto it = questStages_.find(questId);
        if (it == questStages_.end()) return std::nullopt;
        return it->second;
    }

    void incrementProfileVersion() { ++profileVersion_; }

    void markEnemyDead(NetId id) {
        const auto it = enemies_.find(id);
        if (it != enemies_.end()) {
            it->second.hp = 0.0f;
            it->second.flags = static_cast<uint8_t>(it->second.flags & ~1u);
        }
    }

    uint64_t arisenXp() const noexcept { return arisenXp_; }
    uint64_t pawnXp() const noexcept { return pawnXp_; }
    uint64_t arisenDcp() const noexcept { return arisenDcp_; }
    uint64_t pawnDcp() const noexcept { return pawnDcp_; }
    uint64_t gold() const noexcept { return gold_; }
    const std::vector<InstancedLootRoll>& spawnedLoots() const noexcept { return spawnedLoots_; }
    const std::vector<UtteranceId>& voiceGrantUtteranceIds() const noexcept { return voiceGrantUtteranceIds_; }

private:
    bool isHost_{false};
    PlayerId localPlayerId_{1};
    GameBuildId build_{};
    std::string name_;
    std::string pawnName_;
    ActorHandle nextHandle_{100};
    std::unordered_set<ActorHandle> activeHandles_;
    bool mainPawnParked_{false};
    SaveMode saveMode_{SaveMode::VanillaSinglePlayer};
    bool riftUploadsBlocked_{false};
    uint32_t profileVersion_{0};
    SimTick enemySampleTick_{1};
    std::array<NetId, 2> hostEnemyOrder_{};
    std::unordered_map<NetId, EnemySnapshotMsg, NetIdHash> enemies_;
    std::unordered_map<uint32_t, uint32_t> questStages_;
    std::vector<UtteranceId> voiceGrantUtteranceIds_;
    std::vector<InstancedLootRoll> spawnedLoots_;
    uint64_t arisenXp_{0};
    uint64_t pawnXp_{0};
    uint64_t arisenDcp_{0};
    uint64_t pawnDcp_{0};
    uint64_t gold_{0};
    uint64_t profilesAppliedCount_{0};
    uint64_t enemySnapshotsAppliedCount_{0};
    uint64_t damagesAppliedCount_{0};
    uint64_t climbsAppliedCount_{0};
};

bool writeCombatLootSoakResultJson(
    const fs::path& p,
    const SessionRunnerStatus& sessionView,
    const SessionRunnerStatus& counters,
    uint32_t localConnectionNonce,
    bool reached4p,
    Epoch epochAt4p,
    const std::array<PartySlotRole, kMaxPartySize>& slotRolesAt4p,
    const BotAdapter& adapter,
    const std::vector<std::string>& errors) {
    if (p.empty()) return true;
    std::ostringstream os;
    os << "{\n";
    os << "  \"scenario\": \"combat_loot_soak\",\n";
    os << "  \"playerId\": " << sessionView.localPlayerId << ",\n";
    os << "  \"sessionId\": " << sessionView.sessionId << ",\n";
    os << "  \"localConnectionNonce\": " << localConnectionNonce << ",\n";
    os << "  \"epoch\": " << sessionView.epoch << ",\n";
    os << "  \"activeHumanCount\": " << static_cast<uint32_t>(sessionView.activeHumanCount) << ",\n";
    os << "  \"reached4p\": " << (reached4p ? "true" : "false") << ",\n";
    os << "  \"epochAt4p\": " << epochAt4p << ",\n";
    os << "  \"reached3pAfterLeave\": false,\n";
    os << "  \"epochAt3pAfterLeave\": 0,\n";
    os << "  \"reached4pReconnect\": false,\n";
    os << "  \"epochAt4pReconnect\": 0,\n";
    os << "  \"localMainPawnMode\": \""
       << (sessionView.localMainPawnMode == MainPawnMode::ParkedGhostSpeaker
               ? "ParkedGhostSpeaker"
               : "LiveAI")
       << "\",\n";
    os << "  \"slotRoles\": ";
    writeRoleArray(os, sessionView.slotRoles);
    os << ",\n";
    os << "  \"slotOwners\": [0, 0, 0, 0],\n";
    os << "  \"slotRolesAt4p\": ";
    writeRoleArray(os, slotRolesAt4p);
    os << ",\n";
    os << "  \"slotRolesAt3p\": [\"Empty\", \"Empty\", \"Empty\", \"Empty\"],\n";
    os << "  \"slotRolesAt4pReconnect\": [\"Empty\", \"Empty\", \"Empty\", \"Empty\"],\n";
    os << "  \"voiceGrantUtteranceIds\": [";
    const auto& voiceIds = adapter.voiceGrantUtteranceIds();
    for (size_t i = 0; i < voiceIds.size(); ++i) {
        os << voiceIds[i];
        if (i + 1 < voiceIds.size()) os << ", ";
    }
    os << "],\n";
    os << "  \"arisenXp\": " << adapter.arisenXp() << ",\n";
    os << "  \"pawnXp\": " << adapter.pawnXp() << ",\n";
    os << "  \"arisenDcp\": " << adapter.arisenDcp() << ",\n";
    os << "  \"pawnDcp\": " << adapter.pawnDcp() << ",\n";
    os << "  \"gold\": " << adapter.gold() << ",\n";
    os << "  \"lootRolls\": [";
    const auto& loots = adapter.spawnedLoots();
    for (size_t i = 0; i < loots.size(); ++i) {
        const auto& lr = loots[i];
        os << "{\"eventId\": " << lr.eventId
           << ", \"lootTableId\": " << lr.lootTableId
           << ", \"deterministicSeed\": \"" << lr.deterministicSeed << "\""
           << ", \"rollValue\": " << lr.rollValue << "}";
        if (i + 1 < loots.size()) os << ", ";
    }
    os << "],\n";
    os << "  \"lootSeeds\": [";
    for (size_t i = 0; i < loots.size(); ++i) {
        os << "\"" << loots[i].deterministicSeed << "\"";
        if (i + 1 < loots.size()) os << ", ";
    }
    os << "],\n";
    os << "  \"profilesApplied\": " << counters.profilesApplied << ",\n";
    os << "  \"enemySnapshotsSent\": " << counters.enemySnapshotsSent << ",\n";
    os << "  \"enemySnapshotsReceived\": " << counters.enemySnapshotsReceived << ",\n";
    os << "  \"hitsApplied\": " << counters.hitsApplied << ",\n";
    os << "  \"climbStatesApplied\": " << counters.climbStatesApplied << ",\n";
    os << "  \"lootDropsApplied\": " << counters.lootDropsApplied << ",\n";
    os << "  \"questsSynced\": " << counters.questsSynced << ",\n";
    os << "  \"rewardsApplied\": " << counters.rewardsApplied << ",\n";
    os << "  \"packetsSent\": " << counters.packetsSent << ",\n";
    os << "  \"packetsReceived\": " << counters.packetsReceived << ",\n";
    os << "  \"packetsRetransmitted\": " << counters.packetsRetransmitted << ",\n";
    os << "  \"rejectedSpoofCount\": " << counters.rejectedSpoofs << ",\n";
    os << "  \"errors\": [";
    for (size_t i = 0; i < errors.size(); ++i) {
        os << "\"" << jsonEscape(errors[i]) << "\"";
        if (i + 1 < errors.size()) os << ", ";
    }
    os << "]\n";
    os << "}\n";
    return writeAtomicTextFile(p, os.str());
}

int runCombatLootSoak(const BotOptions& opts) {
    if (!opts.isHost && opts.hostPort == 0) {
        std::cerr << "combat_loot_soak guest requires --host-port\n";
        return 2;
    }

    const PlayerId hintPlayerId = (opts.playerId != 0) ? opts.playerId : (opts.isHost ? 1u : 2u);
    FaultProfile faults = opts.faults;
    faults.seed ^= static_cast<uint64_t>(opts.port) * 0x9E3779B97F4A7C15ULL + hintPlayerId;

    auto transportPtr = bindLoopbackTransportWithRetry(opts.port, faults);
    if (!transportPtr || !transportPtr->isValid()) {
        std::cerr << "combat_loot_soak failed to bind UDP port " << opts.port << "\n";
        return 1;
    }
    UdpLoopbackTransport& transport = *transportPtr;

    const uint32_t localNonce = makeProcessConnectionNonce(hintPlayerId);
    const PeerId hostPeer = opts.isHost
        ? kInvalidPeerId
        : UdpLoopbackTransport::makeLoopbackPeerId(opts.hostPort);

    std::vector<std::string> errors;

    BotAdapter adapter(opts.isHost, hintPlayerId, opts.game, opts.name, opts.pawnName);
    SessionRunnerConfig cfg{};
    cfg.isHost = opts.isHost;
    cfg.build = GameBuildId{opts.game, {}, GameBuildId{}.modVersion};
    cfg.requestedPlayerId = hintPlayerId;
    cfg.hostPeerId = hostPeer;
    cfg.playerName = opts.name;
    cfg.pawnName = opts.pawnName;
    cfg.pawnVoiceTypeId = opts.pawnVoice;
    cfg.reconnectToken = opts.reconnectToken;
    cfg.connectionNonce = localNonce;
    cfg.questPolicy = QuestSyncPolicy::MatchingForwardSafe;
    cfg.sessionCfg.hostSpeaksIn3P = false;
    cfg.sessionCfg.idleTimeoutMs = 15000;
    cfg.sessionCfg.reconnectHoldMs = 60000;
    if (opts.isHost) {
        cfg.tokenGenerator = [&errors]() -> uint64_t {
            const uint64_t tok = makeSecureReconnectToken(errors);
            return tok != 0 ? tok : 1ULL;
        };
    }

    CoopSessionRunner runner(transport, adapter, cfg);
    CanonicalPartySnapshot baseline{};
    baseline.snapshotId = 1;
    baseline.arisenLevel = 25;
    baseline.mainPawnLevel = 24;

    const uint64_t startMs = UdpLoopbackTransport::steadyNowMs();
    if (!runner.start(startMs, true, baseline)) {
        errors.push_back("CoopSessionRunner::start failed");
    }

    if (!writeReadyFile(opts.readyFile, transport.boundPort(), localNonce)) {
        errors.push_back("Failed to write ready file");
    }

    const NetId enemy1{0u, ActorKind::Enemy, 1u};
    const NetId enemy2{0u, ActorKind::Enemy, 2u};
    const uint64_t expectedGuests = (opts.expectedPlayers > 1u) ? (opts.expectedPlayers - 1u) : 0u;

    SessionRunnerStatus lastActiveStatus{};
    bool hasActiveStatus = false;
    bool reached4p = false;
    Epoch epochAt4p = 0;
    std::array<PartySlotRole, kMaxPartySize> slotRolesAt4p{};
    uint64_t active4pAtMs = 0;

    bool profilesRefreshed = false;
    bool killLootQuestEmitted = false;
    uint64_t hostEmittedAtMs = 0;

    bool guestCombatSent = false;
    bool guestDetachSent = false;
    uint64_t guestAttachSentAtMs = 0;
    bool statusWritten = false;

    while (runner.isRunning() || !hasActiveStatus) {
        const uint64_t nowMs = UdpLoopbackTransport::steadyNowMs();
        const uint64_t elapsedMs = (nowMs >= startMs) ? (nowMs - startMs) : 0;

        if (!runner.isRunning()) {
            break;
        }

        runner.tick(nowMs);
        transport.flush(nowMs);

        const SessionRunnerStatus st = runner.status();
        if (st.state == SessionState::Active) {
            lastActiveStatus = st;
            hasActiveStatus = true;

            if (!reached4p && st.activeHumanCount >= opts.expectedPlayers) {
                reached4p = true;
                epochAt4p = st.epoch;
                slotRolesAt4p = st.slotRoles;
                active4pAtMs = nowMs;
            }
        }

        if (reached4p && st.state == SessionState::Active) {
            if (opts.isHost) {
                if (!profilesRefreshed && st.enemySnapshotsSent >= 2 && nowMs >= active4pAtMs + 200) {
                    adapter.incrementProfileVersion();
                    if (!runner.refreshLocalProfiles()) {
                        errors.push_back("Host refreshLocalProfiles failed");
                    }
                    profilesRefreshed = true;
                }

                const bool guestCombatDone =
                    (st.hitsApplied >= expectedGuests && st.climbStatesApplied >= expectedGuests * 2u);
                if (profilesRefreshed && !killLootQuestEmitted &&
                    (guestCombatDone || nowMs >= active4pAtMs + 3000)) {
                    adapter.markEnemyDead(enemy1);

                    EnemyKilledMsg killed{};
                    killed.eventId = 2001ULL;
                    killed.enemyNetId = enemy1;
                    killed.enemyArchetypeId = 500u;
                    killed.xpReward = 500u;
                    killed.dcpReward = 120u;
                    killed.goldDropBase = 250u;
                    killed.deathPosition = Vec3{45.0f, 0.0f, 50.0f};
                    if (!runner.emitEnemyKilled(killed)) {
                        errors.push_back("Host emitEnemyKilled failed");
                    }

                    InstancedLootDropMsg loot{};
                    loot.eventId = 2002ULL;
                    loot.lootTableId = 7u;
                    loot.sourceArchetypeId = 500u;
                    loot.position = killed.deathPosition;
                    loot.bonusSeed = 42u;
                    if (!runner.emitInstancedLoot(loot)) {
                        errors.push_back("Host emitInstancedLoot failed");
                    }

                    QuestSyncEventMsg quest{};
                    quest.eventId = 2003ULL;
                    quest.questId = 42u;
                    quest.fromStage = 0u;
                    quest.toStage = 1u;
                    quest.eventKind = 0u;
                    if (!runner.emitQuestSync(quest)) {
                        errors.push_back("Host emitQuestSync failed");
                    }

                    killLootQuestEmitted = true;
                    hostEmittedAtMs = nowMs;
                }

                if (killLootQuestEmitted && !statusWritten && !opts.statusFile.empty()) {
                    statusWritten = true;
                    (void)writeStatusFile(
                        opts.statusFile, st.epoch, st.activeHumanCount, false, false);
                }

                if (killLootQuestEmitted && nowMs >= hostEmittedAtMs + 1500) {
                    break;
                }
            } else {
                if (!guestCombatSent && (st.enemySnapshotsReceived > 0 || nowMs >= active4pAtMs + 400)) {
                    if (!runner.submitLocalActionEvent(100u + st.localPlayerId, 1u, Vec3{1.0f, 0.0f, 0.0f})) {
                        errors.push_back("Guest submitLocalActionEvent failed");
                    }
                    if (!runner.submitLocalHitIntent(enemy1, 10u, 1u, 150.0f, Vec3{45.0f, 1.0f, 50.0f})) {
                        errors.push_back("Guest submitLocalHitIntent failed");
                    }
                    if (!runner.submitLocalClimbState(enemy2, 5u, Vec3{0.5f, 2.0f, -0.3f}, true)) {
                        errors.push_back("Guest submitLocalClimbState(attach) failed");
                    }
                    guestCombatSent = true;
                    guestAttachSentAtMs = nowMs;
                }

                if (guestCombatSent && !guestDetachSent && nowMs >= guestAttachSentAtMs + 250) {
                    if (!runner.submitLocalClimbState(enemy2, 5u, Vec3{0.5f, 2.0f, -0.3f}, false)) {
                        errors.push_back("Guest submitLocalClimbState(detach) failed");
                    }
                    guestDetachSent = true;
                }

                if (!statusWritten && !opts.statusFile.empty() &&
                    guestDetachSent && st.rewardsApplied > 0 && st.lootDropsApplied > 0 && st.questsSynced > 0) {
                    statusWritten = true;
                    (void)writeGuestStatusFile(
                        opts.statusFile,
                        st.localPlayerId,
                        localNonce,
                        st.epoch,
                        st.activeHumanCount,
                        true,
                        adapter.voiceGrantUtteranceIds().size());
                }
            }
        }

        if (elapsedMs >= opts.durationMs) {
            break;
        }
        if (!opts.stopFile.empty()) {
            std::error_code ec;
            if (fs::exists(opts.stopFile, ec)) {
                break;
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    if (runner.isRunning()) {
        runner.stop(UdpLoopbackTransport::steadyNowMs());
    }

    if (opts.isHost) {
        const uint64_t drainWaitMs =
            static_cast<uint64_t>(faults.baseLatencyMs) + static_cast<uint64_t>(faults.jitterMs) + 120ULL;
        const uint64_t drainDeadline = UdpLoopbackTransport::steadyNowMs() + drainWaitMs;
        while (UdpLoopbackTransport::steadyNowMs() <= drainDeadline) {
            transport.flush(UdpLoopbackTransport::steadyNowMs());
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    const SessionRunnerStatus finalCounters = runner.status();
    const SessionRunnerStatus& sessionView = hasActiveStatus ? lastActiveStatus : finalCounters;
    for (const auto& err : finalCounters.errors) {
        errors.push_back(err);
    }

    transportPtr.reset();

    if (!writeCombatLootSoakResultJson(
            opts.resultFile,
            sessionView,
            finalCounters,
            localNonce,
            reached4p,
            epochAt4p,
            slotRolesAt4p,
            adapter,
            errors)) {
        std::cerr << "combat_loot_soak failed to write result file: " << opts.resultFile.string() << "\n";
        return 1;
    }
    return errors.empty() ? 0 : 1;
}

GameBuildId makeVerifiedGameBuild(GameId game, std::vector<std::string>& errors) {
    GameBuildId build{};
    build.game = game;
    build.modVersion = GameBuildId{}.modVersion;
    const std::string_view expectedHex =
        (game == GameId::DD1_DarkArisen) ? kDd1ExpectedExeSha256Hex : kDd2ExpectedExeSha256Hex;
    if (!fromHex(expectedHex, build.exeSha256)) {
        errors.push_back("Failed to parse expected executable SHA-256");
    }
    return build;
}

struct Dd2FriendAppearanceBlob {
    char tag[4]{'D', 'D', '2', 'M'};
    uint32_t version{1};
    std::array<uint32_t, 40> styles{};
    uint32_t visor{0};
    uint32_t right{0};
    uint32_t left{0};
    uint32_t charaId{0};
};
static_assert(sizeof(Dd2FriendAppearanceBlob) == 184 && std::is_trivially_copyable_v<Dd2FriendAppearanceBlob>);

struct Dd1FriendPodPatchHeader {
    char magic[4]{'D', 'D', '1', 'P'};
    uint16_t offset{0x24};
    uint16_t length{40};
};
static_assert(sizeof(Dd1FriendPodPatchHeader) == 8 && std::is_trivially_copyable_v<Dd1FriendPodPatchHeader>);

std::vector<std::byte> makeValidGameAppearanceBlob(
    GameId game,
    PlayerId playerId,
    uint32_t rightEquipId,
    uint32_t leftEquipId) {
    if (game == GameId::DD1_DarkArisen) {
        Dd1FriendPodPatchHeader header{};
        std::array<uint32_t, 10> appearance{};
        appearance.fill(UINT32_MAX);
        std::vector<std::byte> blob(sizeof(header) + sizeof(appearance));
        std::memcpy(blob.data(), &header, sizeof(header));
        std::memcpy(blob.data() + sizeof(header), appearance.data(), sizeof(appearance));
        return blob;
    }
    // For DD2, avoid sending synthetic all-zero style/weapon enums that fail live enum validation.
    (void)playerId;
    (void)rightEquipId;
    (void)leftEquipId;
    return {};
}

class FriendBotAdapter final : public IGameAdapter {
public:
    FriendBotAdapter(
        bool isHost,
        PlayerId localPlayerId,
        GameBuildId build,
        std::string name,
        std::string pawnName)
        : isHost_(isHost),
          localPlayerId_(localPlayerId),
          build_(build),
          name_(std::move(name)),
          pawnName_(std::move(pawnName)) {
        if (isHost_) {
            spawnNextHostEnemy(Vec3{45.0f, 0.0f, 50.0f});
        }
    }

    void setElapsedMs(uint64_t elapsedMs) noexcept { elapsedMs_ = elapsedMs; }
    void setLocalPlayerId(PlayerId id) noexcept {
        if (id != kInvalidPlayerId) localPlayerId_ = id;
    }

    GameBuildId build() const override { return build_; }
    bool isBuildVerified() const override { return true; }
    bool atSafePoint() const override { return true; }

    ActorHandle spawnPuppet(const CharacterProfileMsg& desc, LocalEngineSlot seat) override {
        (void)seat;
        const ActorHandle h = nextHandle_++;
        activePuppets_[h] = PuppetMeta{desc.playerId, desc.kind};
        return h;
    }

    void despawnPuppet(ActorHandle handle) override {
        activePuppets_.erase(handle);
    }

    void applyState(ActorHandle handle, const ActorStateSample& state) override {
        ++snapshotsApplied_;
        const auto it = activePuppets_.find(handle);
        const bool isPrimaryRemote =
            (it != activePuppets_.end()) &&
            (it->second.kind == ActorKind::Arisen) &&
            (isHost_ ? (it->second.playerId >= 2u) : (it->second.playerId == 1u));
        if (isPrimaryRemote && isFiniteVec3(state.position) && isNonZeroVec3(state.position)) {
            if (!hasAnchor_) {
                hasAnchor_ = true;
                firstAnchorPos_ = state.position;
            }
            anchorPos_ = state.position;
            lastAnchorPos_ = state.position;
            if (state.areaId != 0) anchorAreaId_ = state.areaId;
            if (it->second.playerId == 1u) {
                p1ActiveActionId_ = state.activeActionId;
            }
        }
    }

    ActorStateSample sampleLocal(NetId id) override {
        ActorStateSample s{};
        if (id.kind == ActorKind::Enemy) {
            const auto it = hostEnemies_.find(id);
            if (it != hostEnemies_.end()) {
                s.position = it->second.position;
                s.hp = it->second.hp;
                s.maxHp = it->second.maxHp;
                s.flags = it->second.flags;
                s.fullBody = it->second.fullBody;
            }
            return s;
        }

        const float tSec = static_cast<float>(elapsedMs_) * 0.001f;
        const float rolePhase = (id.kind == ActorKind::MainPawn) ? 0.85f : 0.0f;
        const float radius = (id.kind == ActorKind::MainPawn) ? 3.5f : (2.2f + 0.4f * static_cast<float>(id.ownerPlayerId));
        const float theta = tSec * 0.9f + static_cast<float>(id.ownerPlayerId) * 1.57f + rolePhase;
        const float vx = -radius * 0.9f * std::sin(theta);
        const float vz = radius * 0.9f * std::cos(theta);
        const float yaw = std::atan2(vx, vz);

        if (hasAnchor_) {
            s.position = Vec3{
                anchorPos_.x + radius * std::cos(theta),
                anchorPos_.y,
                anchorPos_.z + radius * std::sin(theta),
            };
        } else {
            const float base = static_cast<float>(id.ownerPlayerId) * 3.0f + (id.kind == ActorKind::MainPawn ? 1.5f : 0.0f);
            s.position = Vec3{
                base + radius * std::cos(theta),
                0.0f,
                10.0f + radius * std::sin(theta),
            };
        }
        s.velocity = Vec3{vx, 0.0f, vz};
        s.rotation = Quat{0.0f, std::sin(yaw * 0.5f), 0.0f, std::cos(yaw * 0.5f)};
        s.locomotionState = 2u;
        s.activeActionId = 1001u + ((static_cast<uint32_t>(tSec) / 2u) % 3u);
        s.hp = 1000.0f;
        s.maxHp = 1000.0f;
        s.stamina = 900.0f;
        s.maxStamina = 1000.0f;
        s.flags = 1u;
        s.vocationId = static_cast<uint16_t>(1u + (id.ownerPlayerId % 4u));
        s.motionSeq = ++motionSeq_;
        s.areaId = anchorAreaId_;
        s.fullBody.bankId = 1u;
        s.fullBody.motionId = 101u + ((static_cast<uint32_t>(tSec) / 2u) % 3u);
        s.fullBody.frame = std::fmod(tSec * 30.0f, 60.0f);
        s.fullBody.speed = 1.0f;
        s.fullBody.flags = 3u; // bit0=valid, bit1=loop
        if (id.kind == ActorKind::Arisen && id.ownerPlayerId == localPlayerId_) {
            hasLocalArisenSample_ = true;
            lastLocalArisenPos_ = s.position;
            lastLocalActiveActionId_ = s.activeActionId;
        }
        return s;
    }

    bool parkMainPawn(bool parkedAsGhostSpeaker) override {
        mainPawnParked_ = parkedAsGhostSpeaker;
        return true;
    }

    bool playVoice(ActorHandle speakerHandle, const VoiceGrantMsg& grant) override {
        (void)speakerHandle;
        voiceGrantUtteranceIds_.push_back(grant.intent.utteranceId);
        return true;
    }

    bool applyLocalRewards(const LocalRewardGrant& reward) override {
        arisenXp_ += reward.arisenXp;
        pawnXp_ += reward.mainPawnXp;
        arisenDcp_ += reward.arisenDcp;
        pawnDcp_ += reward.mainPawnDcp;
        gold_ += reward.gold;
        ++enemyKillsReceived_;
        return true;
    }

    bool spawnInstancedLoot(const InstancedLootRoll& loot) override {
        spawnedLoots_.push_back(loot);
        return true;
    }

    bool applyQuestAdvance(const QuestSyncEventMsg& event) override {
        questStages_[event.questId] = event.toStage;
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
        CharacterProfileMsg p{};
        p.playerId = localPlayerId_;
        p.kind = kind;
        p.displayName = (kind == ActorKind::Arisen) ? name_ : pawnName_;
        p.level = static_cast<uint16_t>(25u + (localPlayerId_ % 20u));
        p.vocationId = static_cast<uint16_t>(1u + (localPlayerId_ % 4u));
        p.equipIds = {
            static_cast<uint32_t>(101u + localPlayerId_),
            static_cast<uint32_t>(201u + localPlayerId_),
            static_cast<uint32_t>(301u + localPlayerId_),
        };
        p.skillIds = {
            static_cast<uint32_t>(10u + localPlayerId_),
            static_cast<uint32_t>(20u + localPlayerId_),
        };
        p.appearanceBlob = makeValidGameAppearanceBlob(build_.game, localPlayerId_, p.equipIds[0], p.equipIds[1]);
        p.revision = 1u;
        return p;
    }

    bool applyRemoteProfile(ActorHandle handle, const CharacterProfileMsg& profile) override {
        (void)handle;
        (void)profile;
        ++profilesAppliedCount_;
        return true;
    }

    bool sampleHostEnemies(std::vector<EnemySnapshotMsg>& out) override {
        if (!isHost_) return false;
        const float tSec = static_cast<float>(elapsedMs_) * 0.001f;
        const SimTick t = enemySampleTick_++;
        for (const NetId id : hostEnemyOrder_) {
            const auto it = hostEnemies_.find(id);
            if (it != hostEnemies_.end() && (it->second.flags & 1u) != 0u) {
                if (hasAnchor_) {
                    it->second.position = Vec3{
                        anchorPos_.x + 4.5f + 0.7f * std::cos(tSec * 0.6f),
                        anchorPos_.y,
                        anchorPos_.z + 4.5f + 0.7f * std::sin(tSec * 0.6f),
                    };
                }
                it->second.tick = t;
                it->second.fullBody.frame = std::fmod(tSec * 30.0f, 60.0f);
                out.push_back(it->second);
            }
        }
        return !out.empty();
    }

    bool applyEnemySnapshot(const EnemySnapshotMsg& snap) override {
        remoteEnemies_[snap.enemyNetId] = snap;
        ++enemySnapshotsReceived_;
        return true;
    }

    bool applyDamageApplied(const DamageAppliedMsg& dmg) override {
        ++damagesReceived_;
        const auto it = hostEnemies_.find(dmg.targetNetId);
        if (it != hostEnemies_.end()) {
            it->second.hp = std::max(0.0f, dmg.newHp);
            if (it->second.hp <= 0.0f) {
                it->second.flags = static_cast<uint8_t>(it->second.flags & ~1u);
            }
        }
        const auto rit = remoteEnemies_.find(dmg.targetNetId);
        if (rit != remoteEnemies_.end()) {
            rit->second.hp = std::max(0.0f, dmg.newHp);
            if (rit->second.hp <= 0.0f) {
                rit->second.flags = static_cast<uint8_t>(rit->second.flags & ~1u);
            }
        }
        return true;
    }

    bool applyWorldState(const WorldStateSyncMsg& state) override {
        ++worldStatesReceived_;
        if ((state.flags & 4u) != 0u && isFiniteVec3(state.hostPos) && isNonZeroVec3(state.hostPos)) {
            if (!hasAnchor_ && !isHost_) {
                hasAnchor_ = true;
                firstAnchorPos_ = state.hostPos;
                anchorPos_ = state.hostPos;
                lastAnchorPos_ = state.hostPos;
            }
            if (state.areaId != 0) anchorAreaId_ = state.areaId;
        }
        return true;
    }

    bool applyDialogueEvent(const DialogueEventMsg& event) override {
        (void)event;
        ++dialogueEventsReceived_;
        return true;
    }

    bool applyDuplicatedItemPickup(const ItemPickupDupMsg& pickup) override {
        (void)pickup;
        ++pickupsReceived_;
        return true;
    }

    bool applyDuplicatedReward(const RewardDupMsg& reward) override {
        (void)reward;
        ++rewardsReceived_;
        return true;
    }

    std::optional<EnemySnapshotMsg> firstAliveRemoteEnemy() const {
        for (const auto& [id, snap] : remoteEnemies_) {
            (void)id;
            if ((snap.flags & 1u) != 0u && snap.hp > 0.0f) return snap;
        }
        return std::nullopt;
    }

    std::optional<EnemySnapshotMsg> nearestAliveRemoteEnemyWithin(Vec3 pos, float maxDistanceM) const {
        const float maxDistSq = maxDistanceM * maxDistanceM;
        std::optional<EnemySnapshotMsg> best;
        float bestDistSq = maxDistSq;
        for (const auto& [id, snap] : remoteEnemies_) {
            (void)id;
            if ((snap.flags & 1u) == 0u || snap.hp <= 0.0f) continue;
            const float dx = snap.position.x - pos.x;
            const float dy = snap.position.y - pos.y;
            const float dz = snap.position.z - pos.z;
            const float distSq = dx * dx + dy * dy + dz * dz;
            if (distSq <= bestDistSq) {
                bestDistSq = distSq;
                best = snap;
            }
        }
        return best;
    }

    bool hasLocalArisenSample() const noexcept { return hasLocalArisenSample_; }
    const Vec3& lastLocalArisenPos() const noexcept { return lastLocalArisenPos_; }
    uint32_t lastLocalActiveActionId() const noexcept { return lastLocalActiveActionId_; }
    uint32_t p1ActiveActionId() const noexcept { return p1ActiveActionId_; }

    std::optional<EnemySnapshotMsg> activeHostEnemy() const {
        for (const NetId id : hostEnemyOrder_) {
            const auto it = hostEnemies_.find(id);
            if (it != hostEnemies_.end() && (it->second.flags & 1u) != 0u && it->second.hp > 0.0f) {
                return it->second;
            }
        }
        return std::nullopt;
    }

    NetId spawnNextHostEnemy(Vec3 basePos) {
        const NetId id{0u, ActorKind::Enemy, nextEnemyIndex_++};
        EnemySnapshotMsg e{};
        e.enemyNetId = id;
        e.archetypeId = 500u;
        e.tick = enemySampleTick_++;
        e.position = hasAnchor_ ? Vec3{anchorPos_.x + 4.5f, anchorPos_.y, anchorPos_.z + 4.5f} : basePos;
        e.rotation = Quat{0.0f, 0.0f, 0.0f, 1.0f};
        e.hp = 500.0f;
        e.maxHp = 500.0f;
        e.flags = 1u;
        e.fullBody = MotionSample{1u, 201u, 0.0f, 1.0f, 3u};
        hostEnemies_[id] = e;
        hostEnemyOrder_.push_back(id);
        return id;
    }

    void markHostEnemyDead(NetId id) {
        const auto it = hostEnemies_.find(id);
        if (it != hostEnemies_.end()) {
            it->second.hp = 0.0f;
            it->second.flags = static_cast<uint8_t>(it->second.flags & ~1u);
        }
    }

    bool hasAnchor() const noexcept { return hasAnchor_; }
    const Vec3& anchorPos() const noexcept { return anchorPos_; }
    const Vec3& firstAnchorPos() const noexcept { return firstAnchorPos_; }
    const Vec3& lastAnchorPos() const noexcept { return lastAnchorPos_; }
    uint32_t anchorAreaId() const noexcept { return anchorAreaId_; }
    const std::vector<UtteranceId>& voiceGrantUtteranceIds() const noexcept { return voiceGrantUtteranceIds_; }
    uint64_t snapshotsApplied() const noexcept { return snapshotsApplied_; }
    uint64_t worldStatesReceived() const noexcept { return worldStatesReceived_; }
    uint64_t dialogueEventsReceived() const noexcept { return dialogueEventsReceived_; }
    uint64_t enemySnapshotsReceived() const noexcept { return enemySnapshotsReceived_; }
    uint64_t damagesReceived() const noexcept { return damagesReceived_; }
    uint64_t enemyKillsReceived() const noexcept { return enemyKillsReceived_; }
    uint64_t pickupsReceived() const noexcept { return pickupsReceived_; }
    uint64_t rewardsReceived() const noexcept { return rewardsReceived_; }
    uint64_t profilesAppliedCount() const noexcept { return profilesAppliedCount_; }

private:
    struct PuppetMeta {
        PlayerId playerId{kInvalidPlayerId};
        ActorKind kind{ActorKind::Unknown};
    };

    static bool isFiniteVec3(const Vec3& v) noexcept {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    static bool isNonZeroVec3(const Vec3& v) noexcept {
        return (std::fabs(v.x) + std::fabs(v.y) + std::fabs(v.z)) > 0.01f;
    }

    bool isHost_{false};
    PlayerId localPlayerId_{1};
    GameBuildId build_{};
    std::string name_;
    std::string pawnName_;
    uint64_t elapsedMs_{0};
    uint16_t motionSeq_{0};
    ActorHandle nextHandle_{100};
    std::unordered_map<ActorHandle, PuppetMeta> activePuppets_;
    bool mainPawnParked_{false};
    SaveMode saveMode_{SaveMode::VanillaSinglePlayer};
    bool riftUploadsBlocked_{false};
    bool hasAnchor_{false};
    Vec3 anchorPos_{};
    Vec3 firstAnchorPos_{};
    Vec3 lastAnchorPos_{};
    uint32_t anchorAreaId_{0};
    SimTick enemySampleTick_{1};
    uint16_t nextEnemyIndex_{1};
    std::vector<NetId> hostEnemyOrder_;
    std::unordered_map<NetId, EnemySnapshotMsg, NetIdHash> hostEnemies_;
    std::unordered_map<NetId, EnemySnapshotMsg, NetIdHash> remoteEnemies_;
    std::unordered_map<uint32_t, uint32_t> questStages_;
    std::vector<UtteranceId> voiceGrantUtteranceIds_;
    std::vector<InstancedLootRoll> spawnedLoots_;
    uint64_t arisenXp_{0};
    uint64_t pawnXp_{0};
    uint64_t arisenDcp_{0};
    uint64_t pawnDcp_{0};
    uint64_t gold_{0};
    uint64_t snapshotsApplied_{0};
    uint64_t worldStatesReceived_{0};
    uint64_t dialogueEventsReceived_{0};
    uint64_t enemySnapshotsReceived_{0};
    uint64_t damagesReceived_{0};
    uint64_t enemyKillsReceived_{0};
    uint64_t pickupsReceived_{0};
    uint64_t rewardsReceived_{0};
    uint64_t profilesAppliedCount_{0};
    bool hasLocalArisenSample_{false};
    Vec3 lastLocalArisenPos_{};
    uint32_t lastLocalActiveActionId_{0};
    uint32_t p1ActiveActionId_{0};
};

int runFriendGuest(const BotOptions& opts) {
    if (opts.hostPort == 0) {
        std::cerr << "friend_guest requires --host-port\n";
        return 2;
    }

    const PlayerId hintPlayerId = (opts.playerId != 0) ? opts.playerId : 2u;
    FaultProfile faults = opts.faults;
    faults.seed ^= static_cast<uint64_t>(opts.port) * 0xBF58476D1CE4E5B9ULL + hintPlayerId;

    auto transportPtr = bindLoopbackTransportWithRetry(opts.port, faults);
    if (!transportPtr || !transportPtr->isValid()) {
        std::cerr << "friend_guest failed to bind UDP port " << opts.port << "\n";
        return 1;
    }
    UdpLoopbackTransport& transport = *transportPtr;

    std::vector<std::string> errors;
    const uint32_t localNonce = makeProcessConnectionNonce(hintPlayerId);
    const PeerId hostPeer = UdpLoopbackTransport::makeLoopbackPeerId(opts.hostPort);

    FriendBotAdapter adapter(false, hintPlayerId, makeVerifiedGameBuild(opts.game, errors), opts.name, opts.pawnName);
    SessionRunnerConfig cfg{};
    cfg.isHost = false;
    cfg.build = adapter.build();
    cfg.requestedPlayerId = hintPlayerId;
    cfg.hostPeerId = hostPeer;
    cfg.playerName = opts.name;
    cfg.pawnName = opts.pawnName;
    cfg.pawnVoiceTypeId = opts.pawnVoice;
    cfg.reconnectToken = opts.reconnectToken;
    cfg.connectionNonce = localNonce;
    cfg.sessionCfg.hostSpeaksIn3P = false;
    cfg.sessionCfg.idleTimeoutMs = 20000;
    cfg.sessionCfg.reconnectHoldMs = 60000;

    CoopSessionRunner runner(transport, adapter, cfg);
    CanonicalPartySnapshot baseline{};
    baseline.snapshotId = 1;
    baseline.arisenLevel = 25;
    baseline.mainPawnLevel = 24;

    const uint64_t startMs = UdpLoopbackTransport::steadyNowMs();
    if (!runner.start(startMs, true, baseline)) {
        errors.push_back("friend_guest CoopSessionRunner::start failed");
    }

    if (!writeReadyFile(opts.readyFile, transport.boundPort(), localNonce)) {
        errors.push_back("Failed to write ready file");
    }

    bool welcomeSeen = false;
    Epoch lastWrittenEpoch = 0;
    bool lastWrittenWelcome = false;
    uint64_t activeAtMs = 0;
    uint64_t lastPickupAtMs = 0;
    uint64_t lastVoiceAtMs = 0;
    uint64_t lastHitAtMs = 0;
    uint64_t pickupsSent = 0;
    uint64_t voiceIntentsSent = 0;
    uint64_t hitIntentsSent = 0;
    SessionRunnerStatus lastActiveStatus{};
    bool hasActiveStatus = false;

    while (runner.isRunning()) {
        const uint64_t nowMs = UdpLoopbackTransport::steadyNowMs();
        const uint64_t elapsedMs = (nowMs >= startMs) ? (nowMs - startMs) : 0;
        adapter.setElapsedMs(elapsedMs);

        runner.tick(nowMs);
        const SessionRunnerStatus st = runner.status();
        if (st.localPlayerId != kInvalidPlayerId) {
            adapter.setLocalPlayerId(st.localPlayerId);
        }
        const bool isWelcomed = (st.sessionId != 0 && st.localPlayerId != kInvalidPlayerId);
        if (isWelcomed) welcomeSeen = true;

        if (!opts.statusFile.empty() && (isWelcomed != lastWrittenWelcome || st.epoch != lastWrittenEpoch)) {
            lastWrittenWelcome = isWelcomed;
            lastWrittenEpoch = st.epoch;
            (void)writeLivePeerStatusFile(
                opts.statusFile,
                opts.playerId,
                localNonce,
                isWelcomed,
                st.sessionId,
                st.localPlayerId,
                st.epoch,
                st.activeHumanCount,
                0u,
                st.snapshotsSent,
                st.snapshotsReceived,
                st.voiceGrantsApplied);
        }

        if (st.state == SessionState::Active) {
            lastActiveStatus = st;
            hasActiveStatus = true;
            if (activeAtMs == 0) activeAtMs = nowMs;

            if (nowMs >= activeAtMs + 1000 && nowMs >= lastPickupAtMs + 2500 && pickupsSent < 6) {
                static constexpr std::array<uint8_t, 3> kSourceTypes{1u, 2u, 4u};
                static constexpr std::array<int32_t, 3> kItemIds{1, 2, 3};
                const size_t idx = static_cast<size_t>(pickupsSent % kSourceTypes.size());
                const int32_t count = (kSourceTypes[idx] == 4u) ? 10 : 1;
                if (runner.submitItemPickupDup(kItemIds[idx], count, kSourceTypes[idx])) {
                    ++pickupsSent;
                    lastPickupAtMs = nowMs;
                }
            }

            if (nowMs >= activeAtMs + 1500 && nowMs >= lastVoiceAtMs + 3500 && voiceIntentsSent < 4) {
                const bool useLiveAi = (st.localMainPawnMode == MainPawnMode::LiveAI);
                const NetId subj{st.localPlayerId, ActorKind::Arisen, 0};
                if (runner.submitLocalVoiceIntent(
                        VoiceTriggerClass::CombatCallout,
                        VoicePriority::Combat,
                        5000ULL + st.localPlayerId * 100ULL + voiceIntentsSent,
                        subj,
                        useLiveAi)) {
                    ++voiceIntentsSent;
                    lastVoiceAtMs = nowMs;
                }
            }

            if (nowMs >= activeAtMs + 1200 && nowMs >= lastHitAtMs + 1500 && adapter.hasLocalArisenSample()) {
                const bool localAttacking = (adapter.lastLocalActiveActionId() != 0);
                const bool mirrorAttacking = (opts.combatMirror && adapter.p1ActiveActionId() != 0);
                if (localAttacking || mirrorAttacking) {
                    if (const auto enemy = adapter.nearestAliveRemoteEnemyWithin(adapter.lastLocalArisenPos(), 4.5f)) {
                        const uint32_t skillId =
                            (adapter.lastLocalActiveActionId() != 0)
                                ? adapter.lastLocalActiveActionId()
                                : (adapter.p1ActiveActionId() != 0 ? adapter.p1ActiveActionId() : 10u);
                        if (runner.submitLocalHitIntent(enemy->enemyNetId, skillId, 1u, 25.0f, enemy->position)) {
                            ++hitIntentsSent;
                            lastHitAtMs = nowMs;
                        }
                    }
                }
            }
        }

        transport.flush(nowMs);

        bool stopRequested = (elapsedMs >= opts.durationMs);
        if (!stopRequested && !opts.stopFile.empty()) {
            std::error_code ec;
            if (fs::exists(opts.stopFile, ec)) {
                stopRequested = true;
            }
        }
        if (stopRequested) break;

        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    if (runner.isRunning()) {
        runner.stop(UdpLoopbackTransport::steadyNowMs());
        const uint64_t drainDeadline = UdpLoopbackTransport::steadyNowMs() + 250;
        while (UdpLoopbackTransport::steadyNowMs() < drainDeadline) {
            transport.flush(UdpLoopbackTransport::steadyNowMs());
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    const SessionRunnerStatus finalCounters = runner.status();
    const SessionRunnerStatus& sessionView = hasActiveStatus ? lastActiveStatus : finalCounters;
    for (const auto& err : finalCounters.errors) {
        errors.push_back(err);
    }
    transportPtr.reset();

    if (!opts.resultFile.empty()) {
        std::ostringstream os;
        os << "{\n";
        os << "  \"scenario\": \"friend_guest\",\n";
        os << "  \"playerId\": " << hintPlayerId << ",\n";
        os << "  \"localConnectionNonce\": " << localNonce << ",\n";
        os << "  \"welcomeReceived\": " << (welcomeSeen ? "true" : "false") << ",\n";
        os << "  \"sessionId\": " << sessionView.sessionId << ",\n";
        os << "  \"assignedPlayerId\": " << sessionView.localPlayerId << ",\n";
        os << "  \"epoch\": " << sessionView.epoch << ",\n";
        os << "  \"activeHumanCount\": " << static_cast<uint32_t>(sessionView.activeHumanCount) << ",\n";
        os << "  \"slotRoles\": ";
        writeRoleArray(os, sessionView.slotRoles);
        os << ",\n";
        os << "  \"snapshotsSent\": " << finalCounters.snapshotsSent << ",\n";
        os << "  \"snapshotsReceived\": " << finalCounters.snapshotsReceived << ",\n";
        os << "  \"hasHostAnchorPos\": " << (adapter.hasAnchor() ? "true" : "false") << ",\n";
        os << "  \"hostFirstPos\": [" << adapter.firstAnchorPos().x << ", " << adapter.firstAnchorPos().y << ", " << adapter.firstAnchorPos().z << "],\n";
        os << "  \"hostLastPos\": [" << adapter.lastAnchorPos().x << ", " << adapter.lastAnchorPos().y << ", " << adapter.lastAnchorPos().z << "],\n";
        os << "  \"worldStatesReceived\": " << adapter.worldStatesReceived() << ",\n";
        os << "  \"dialogueEventsReceived\": " << adapter.dialogueEventsReceived() << ",\n";
        os << "  \"enemySnapshotsReceived\": " << finalCounters.enemySnapshotsReceived << ",\n";
        os << "  \"pickupsReceived\": " << adapter.pickupsReceived() << ",\n";
        os << "  \"rewardsReceived\": " << adapter.rewardsReceived() << ",\n";
        os << "  \"profilesReceived\": " << finalCounters.profilesReceived << ",\n";
        os << "  \"profilesApplied\": " << finalCounters.profilesApplied << ",\n";
        os << "  \"voiceGrantsReceived\": " << finalCounters.voiceGrantsApplied << ",\n";
        os << "  \"pickupsSent\": " << pickupsSent << ",\n";
        os << "  \"voiceIntentsSent\": " << voiceIntentsSent << ",\n";
        os << "  \"hitIntentsSent\": " << hitIntentsSent << ",\n";
        os << "  \"voiceGrantUtteranceIds\": [";
        const auto& voiceIds = adapter.voiceGrantUtteranceIds();
        for (size_t i = 0; i < voiceIds.size(); ++i) {
            os << voiceIds[i];
            if (i + 1 < voiceIds.size()) os << ", ";
        }
        os << "],\n";
        os << "  \"packetsSent\": " << finalCounters.packetsSent << ",\n";
        os << "  \"packetsReceived\": " << finalCounters.packetsReceived << ",\n";
        os << "  \"packetsRetransmitted\": " << finalCounters.packetsRetransmitted << ",\n";
        os << "  \"errors\": [";
        for (size_t i = 0; i < errors.size(); ++i) {
            os << "\"" << jsonEscape(errors[i]) << "\"";
            if (i + 1 < errors.size()) os << ", ";
        }
        os << "]\n";
        os << "}\n";
        if (!writeAtomicTextFile(opts.resultFile, os.str())) {
            std::cerr << "friend_guest failed to write result file: " << opts.resultFile.string() << "\n";
            return 1;
        }
    }
    return errors.empty() ? 0 : 1;
}

int runFriendHost(const BotOptions& opts) {
    const PlayerId hostPlayerId = (opts.playerId != 0) ? opts.playerId : 1u;
    FaultProfile faults = opts.faults;
    faults.seed ^= static_cast<uint64_t>(opts.port) * 0x9E3779B97F4A7C15ULL;

    auto transportPtr = bindLoopbackTransportWithRetry(opts.port, faults);
    if (!transportPtr || !transportPtr->isValid()) {
        std::cerr << "friend_host failed to bind UDP port " << opts.port << "\n";
        return 1;
    }
    UdpLoopbackTransport& transport = *transportPtr;
    const uint16_t boundPort = transport.boundPort();

    std::vector<std::string> errors;
    const uint32_t localNonce = makeProcessConnectionNonce(hostPlayerId);
    const GameBuildId verifiedBuild = makeVerifiedGameBuild(opts.game, errors);

    FriendBotAdapter adapter(true, hostPlayerId, verifiedBuild, opts.name, opts.pawnName);
    SessionRunnerConfig cfg{};
    cfg.isHost = true;
    cfg.build = verifiedBuild;
    cfg.requestedPlayerId = hostPlayerId;
    cfg.playerName = opts.name;
    cfg.pawnName = opts.pawnName;
    cfg.pawnVoiceTypeId = opts.pawnVoice;
    cfg.connectionNonce = localNonce;
    cfg.sessionCfg.hostSpeaksIn3P = false;
    cfg.sessionCfg.idleTimeoutMs = 20000;
    cfg.sessionCfg.reconnectHoldMs = 60000;
    cfg.tokenGenerator = [&errors]() -> uint64_t {
        const uint64_t tok = makeSecureReconnectToken(errors);
        return tok != 0 ? tok : 1ULL;
    };

    CoopSessionRunner runner(transport, adapter, cfg);
    CanonicalPartySnapshot baseline{};
    baseline.snapshotId = 1;
    baseline.arisenLevel = 30;
    baseline.mainPawnLevel = 29;

    const uint64_t startMs = UdpLoopbackTransport::steadyNowMs();
    if (!runner.start(startMs, true, baseline)) {
        errors.push_back("friend_host CoopSessionRunner::start failed");
    }

    struct SimPeerUnit {
        std::unique_ptr<UdpLoopbackTransport> transport;
        std::unique_ptr<FriendBotAdapter> adapter;
        std::unique_ptr<CoopSessionRunner> runner;
    };
    std::vector<SimPeerUnit> simPeers;
    const uint32_t simCount = std::min<uint32_t>(opts.simPeers, 2u);
    for (uint32_t sp = 0; sp < simCount; ++sp) {
        const PlayerId spId = static_cast<PlayerId>(3u + sp);
        SimPeerUnit unit;
        unit.transport = std::make_unique<UdpLoopbackTransport>(uint16_t{0}, faults);
        if (!unit.transport->isValid()) {
            errors.push_back("friend_host failed to bind sim peer transport");
            continue;
        }
        unit.adapter = std::make_unique<FriendBotAdapter>(
            false, spId, verifiedBuild,
            "SimFriend" + std::to_string(spId),
            "SimPawn" + std::to_string(spId));
        SessionRunnerConfig spCfg{};
        spCfg.isHost = false;
        spCfg.build = verifiedBuild;
        spCfg.requestedPlayerId = spId;
        spCfg.hostPeerId = UdpLoopbackTransport::makeLoopbackPeerId(boundPort);
        spCfg.playerName = "SimFriend" + std::to_string(spId);
        spCfg.pawnName = "SimPawn" + std::to_string(spId);
        spCfg.pawnVoiceTypeId = 20u + sp;
        spCfg.connectionNonce = makeProcessConnectionNonce(spId);
        spCfg.sessionCfg.idleTimeoutMs = 20000;
        unit.runner = std::make_unique<CoopSessionRunner>(*unit.transport, *unit.adapter, spCfg);
        (void)unit.runner->start(startMs, true, baseline);
        simPeers.push_back(std::move(unit));
    }

    if (!writeReadyFile(opts.readyFile, boundPort, localNonce)) {
        errors.push_back("Failed to write ready file");
    }

    uint64_t guestJoinedAtMs = 0;
    uint64_t lastWorldSyncAtMs = 0;
    uint64_t lastDialogueAtMs = 0;
    uint64_t dialogueEndDueAtMs = 0;
    uint32_t activeConversationId = 0;
    uint64_t lastEnemyActionAtMs = 0;
    uint64_t enemySpawnedAtMs = startMs;
    uint64_t lastPickupAtMs = 0;
    uint64_t lastRewardAtMs = 0;
    uint64_t lastVoiceAtMs = 0;

    uint32_t worldSyncRevision = 1;
    uint64_t nextEventId = 1;
    uint32_t enemyStep = 0;

    uint64_t worldStatesSent = 0;
    uint64_t dialogueEventsSent = 0;
    uint64_t damagesSent = 0;
    uint64_t enemyKillsSent = 0;
    uint64_t pickupsSent = 0;
    uint64_t rewardsSent = 0;
    uint64_t voiceGrantsSent = 0;
    SessionRunnerStatus lastActiveStatus{};
    bool hasActiveStatus = false;

    while (runner.isRunning()) {
        const uint64_t nowMs = UdpLoopbackTransport::steadyNowMs();
        const uint64_t elapsedMs = (nowMs >= startMs) ? (nowMs - startMs) : 0;
        adapter.setElapsedMs(elapsedMs);

        for (auto& sp : simPeers) {
            sp.adapter->setElapsedMs(elapsedMs);
            sp.runner->tick(nowMs);
            sp.transport->flush(nowMs);
        }

        runner.tick(nowMs);
        const SessionRunnerStatus st = runner.status();

        if (!opts.statusFile.empty()) {
            (void)writeStatusFile(
                opts.statusFile,
                st.epoch,
                st.activeHumanCount,
                false,
                false);
        }

        if (st.state == SessionState::Active && st.activeHumanCount >= 2u) {
            lastActiveStatus = st;
            hasActiveStatus = true;
            if (guestJoinedAtMs == 0) {
                guestJoinedAtMs = nowMs;
            }

            // 1. Periodic WorldStateSyncMsg (time, weather, host pose near guest)
            if (nowMs >= lastWorldSyncAtMs + 2000) {
                const auto hostPose = adapter.sampleLocal(NetId{hostPlayerId, ActorKind::Arisen, 0});
                WorldStateSyncMsg ws{};
                ws.revision = worldSyncRevision++;
                ws.day = 3;
                ws.hour = 14;
                ws.minute = 30;
                ws.weather = 1u;
                ws.hostPos = hostPose.position;
                ws.hostRot = hostPose.rotation;
                ws.areaId = adapter.anchorAreaId();
                ws.flags = 0x07u; // hasTime | hasWeather | hasHostPose
                if (runner.emitWorldStateSync(ws)) {
                    ++worldStatesSent;
                    lastWorldSyncAtMs = nowMs;
                }
            }

            // 2. DialogueEventMsg (start kind=0, followed later by end kind=1)
            if (activeConversationId != 0 && nowMs >= dialogueEndDueAtMs) {
                DialogueEventMsg endDlg{};
                endDlg.eventId = nextEventId++;
                endDlg.conversationId = activeConversationId;
                endDlg.kind = 1u;
                endDlg.talkEventId = 101u;
                endDlg.speakerCharaId = 1u;
                if (runner.emitDialogueEvent(endDlg)) {
                    ++dialogueEventsSent;
                }
                activeConversationId = 0;
            } else if (activeConversationId == 0 && nowMs >= guestJoinedAtMs + 800 && nowMs >= lastDialogueAtMs + 5000) {
                activeConversationId = 9000u + static_cast<uint32_t>(nextEventId);
                DialogueEventMsg startDlg{};
                startDlg.eventId = nextEventId++;
                startDlg.conversationId = activeConversationId;
                startDlg.kind = 0u;
                startDlg.talkEventId = 101u;
                startDlg.speakerCharaId = 1u;
                startDlg.voiceTriggerId = 1u;
                startDlg.speakerName = opts.name;
                startDlg.text = "Tis weak to fire, Arisen!";
                startDlg.durationMs = 3500u;
                if (runner.emitDialogueEvent(startDlg)) {
                    ++dialogueEventsSent;
                    lastDialogueAtMs = nowMs;
                    dialogueEndDueAtMs = nowMs + 2200;
                } else {
                    activeConversationId = 0;
                }
            }

            // 3. Host enemy damage + kill + respawn cycle
            if (nowMs >= guestJoinedAtMs + 1500 && nowMs >= lastEnemyActionAtMs + 1800) {
                if (const auto enemy = adapter.activeHostEnemy()) {
                    if (enemyStep % 2u == 0u) {
                        if (runner.submitLocalHitIntent(enemy->enemyNetId, 10u, 1u, 150.0f, enemy->position)) {
                            ++damagesSent;
                            lastEnemyActionAtMs = nowMs;
                            ++enemyStep;
                        }
                    } else if (nowMs >= enemySpawnedAtMs + 2500) {
                        adapter.markHostEnemyDead(enemy->enemyNetId);
                        EnemyKilledMsg killed{};
                        killed.eventId = 8000ULL + nextEventId++;
                        killed.enemyNetId = enemy->enemyNetId;
                        killed.enemyArchetypeId = enemy->archetypeId;
                        killed.xpReward = 250u;
                        killed.dcpReward = 60u;
                        killed.goldDropBase = 150u;
                        killed.deathPosition = enemy->position;
                        if (runner.emitEnemyKilled(killed)) {
                            ++enemyKillsSent;
                            lastEnemyActionAtMs = nowMs;
                            ++enemyStep;
                        }
                    }
                } else if (nowMs >= lastEnemyActionAtMs + 1500) {
                    const NetId newEnemy = adapter.spawnNextHostEnemy(Vec3{45.0f, 0.0f, 50.0f});
                    if (const auto created = adapter.activeHostEnemy()) {
                        (void)runner.upsertHostEnemy(*created);
                    }
                    (void)newEnemy;
                    enemySpawnedAtMs = nowMs;
                    lastEnemyActionAtMs = nowMs;
                }
            }

            // 4. Periodic ItemPickupDupMsg (origin = host playerId 1)
            if (nowMs >= guestJoinedAtMs + 1000 && nowMs >= lastPickupAtMs + 2200) {
                static constexpr std::array<uint8_t, 3> kSources{1u, 2u, 4u};
                static constexpr std::array<int32_t, 3> kItems{1, 2, 3};
                const size_t idx = static_cast<size_t>(pickupsSent % kSources.size());
                const int32_t count = (kSources[idx] == 4u) ? 25 : 1;
                if (runner.submitItemPickupDup(kItems[idx], count, kSources[idx])) {
                    ++pickupsSent;
                    lastPickupAtMs = nowMs;
                }
            }

            // 5. Periodic RewardDupMsg (kind=1 NonKillXp + DCP, origin = host playerId 1)
            if (nowMs >= guestJoinedAtMs + 1300 && nowMs >= lastRewardAtMs + 2500) {
                if (runner.submitRewardDup(1u, 120u, 45u)) {
                    ++rewardsSent;
                    lastRewardAtMs = nowMs;
                }
            }

            // 6. Periodic VoiceGrantMsg (via submitLocalVoiceIntent on host)
            if (nowMs >= guestJoinedAtMs + 1600 && nowMs >= lastVoiceAtMs + 3500) {
                const bool useLiveAi = (st.localMainPawnMode == MainPawnMode::LiveAI);
                const NetId subj{hostPlayerId, ActorKind::Arisen, 0};
                if (runner.submitLocalVoiceIntent(
                        VoiceTriggerClass::CombatCallout,
                        VoicePriority::Combat,
                        7000ULL + voiceGrantsSent,
                        subj,
                        useLiveAi)) {
                    ++voiceGrantsSent;
                    lastVoiceAtMs = nowMs;
                }
            }
        }

        transport.flush(nowMs);

        bool stopRequested = (elapsedMs >= opts.durationMs);
        if (!stopRequested && !opts.stopFile.empty()) {
            std::error_code ec;
            if (fs::exists(opts.stopFile, ec)) {
                stopRequested = true;
            }
        }
        if (stopRequested) break;

        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    for (auto& sp : simPeers) {
        if (sp.runner && sp.runner->isRunning()) {
            sp.runner->stop(UdpLoopbackTransport::steadyNowMs());
            sp.transport->flush(UdpLoopbackTransport::steadyNowMs());
        }
    }
    if (runner.isRunning()) {
        runner.stop(UdpLoopbackTransport::steadyNowMs());
        const uint64_t drainDeadline = UdpLoopbackTransport::steadyNowMs() + 250;
        while (UdpLoopbackTransport::steadyNowMs() < drainDeadline) {
            transport.flush(UdpLoopbackTransport::steadyNowMs());
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    const SessionRunnerStatus finalCounters = runner.status();
    const SessionRunnerStatus& sessionView = hasActiveStatus ? lastActiveStatus : finalCounters;
    for (const auto& err : finalCounters.errors) {
        errors.push_back(err);
    }
    simPeers.clear();
    transportPtr.reset();

    if (!opts.resultFile.empty()) {
        std::ostringstream os;
        os << "{\n";
        os << "  \"scenario\": \"friend_host\",\n";
        os << "  \"playerId\": " << hostPlayerId << ",\n";
        os << "  \"boundPort\": " << boundPort << ",\n";
        os << "  \"localConnectionNonce\": " << localNonce << ",\n";
        os << "  \"sessionId\": " << sessionView.sessionId << ",\n";
        os << "  \"epoch\": " << sessionView.epoch << ",\n";
        os << "  \"activeHumanCount\": " << static_cast<uint32_t>(sessionView.activeHumanCount) << ",\n";
        os << "  \"simPeers\": " << simCount << ",\n";
        os << "  \"slotRoles\": ";
        writeRoleArray(os, sessionView.slotRoles);
        os << ",\n";
        os << "  \"snapshotsSent\": " << finalCounters.snapshotsSent << ",\n";
        os << "  \"snapshotsReceived\": " << finalCounters.snapshotsReceived << ",\n";
        os << "  \"hasGuestAnchorPos\": " << (adapter.hasAnchor() ? "true" : "false") << ",\n";
        os << "  \"guestFirstPos\": [" << adapter.firstAnchorPos().x << ", " << adapter.firstAnchorPos().y << ", " << adapter.firstAnchorPos().z << "],\n";
        os << "  \"guestLastPos\": [" << adapter.lastAnchorPos().x << ", " << adapter.lastAnchorPos().y << ", " << adapter.lastAnchorPos().z << "],\n";
        os << "  \"worldStatesSent\": " << worldStatesSent << ",\n";
        os << "  \"dialogueEventsSent\": " << dialogueEventsSent << ",\n";
        os << "  \"enemySnapshotsSent\": " << finalCounters.enemySnapshotsSent << ",\n";
        os << "  \"damagesSent\": " << damagesSent << ",\n";
        os << "  \"enemyKillsSent\": " << enemyKillsSent << ",\n";
        os << "  \"pickupsSent\": " << pickupsSent << ",\n";
        os << "  \"rewardsSent\": " << rewardsSent << ",\n";
        os << "  \"voiceGrantsSent\": " << voiceGrantsSent << ",\n";
        os << "  \"profilesReceived\": " << finalCounters.profilesReceived << ",\n";
        os << "  \"profilesApplied\": " << finalCounters.profilesApplied << ",\n";
        os << "  \"pickupsReceived\": " << adapter.pickupsReceived() << ",\n";
        os << "  \"rewardsReceived\": " << adapter.rewardsReceived() << ",\n";
        os << "  \"hitsApplied\": " << finalCounters.hitsApplied << ",\n";
        os << "  \"packetsSent\": " << finalCounters.packetsSent << ",\n";
        os << "  \"packetsReceived\": " << finalCounters.packetsReceived << ",\n";
        os << "  \"packetsRetransmitted\": " << finalCounters.packetsRetransmitted << ",\n";
        os << "  \"errors\": [";
        for (size_t i = 0; i < errors.size(); ++i) {
            os << "\"" << jsonEscape(errors[i]) << "\"";
            if (i + 1 < errors.size()) os << ", ";
        }
        os << "]\n";
        os << "}\n";
        if (!writeAtomicTextFile(opts.resultFile, os.str())) {
            std::cerr << "friend_host failed to write result file: " << opts.resultFile.string() << "\n";
            return 1;
        }
    }
    return errors.empty() ? 0 : 1;
}

std::string bytesToHex(const std::vector<std::byte>& bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (std::byte b : bytes) {
        const uint8_t v = static_cast<uint8_t>(b);
        out.push_back(kHex[(v >> 4) & 0xFu]);
        out.push_back(kHex[v & 0xFu]);
    }
    return out;
}

bool hexToBytes(std::string_view hex, std::vector<std::byte>& out) {
    if ((hex.size() % 2) != 0) return false;
    out.clear();
    out.reserve(hex.size() / 2);
    auto nib = [](char c, uint8_t& v) -> bool {
        if (c >= '0' && c <= '9') { v = static_cast<uint8_t>(c - '0'); return true; }
        if (c >= 'a' && c <= 'f') { v = static_cast<uint8_t>(10 + (c - 'a')); return true; }
        if (c >= 'A' && c <= 'F') { v = static_cast<uint8_t>(10 + (c - 'A')); return true; }
        return false;
    };
    for (size_t i = 0; i < hex.size(); i += 2) {
        uint8_t hi = 0;
        uint8_t lo = 0;
        if (!nib(hex[i], hi) || !nib(hex[i + 1], lo)) return false;
        out.push_back(static_cast<std::byte>((hi << 4) | lo));
    }
    return true;
}

float safeFiniteFloat(float v) noexcept {
    return std::isfinite(v) ? v : 0.0f;
}

Vec3 applyLateralRightOffset(const Vec3& pos, const Quat& q, float lateralOffset) noexcept {
    if (std::fabs(lateralOffset) <= 1e-6f) {
        return pos;
    }
    const float fx = 2.0f * (q.x * q.z + q.w * q.y);
    const float fz = 1.0f - 2.0f * (q.x * q.x + q.y * q.y);
    float rx = fz;
    float rz = -fx;
    const float rlen = std::hypot(rx, rz);
    if (rlen > 1e-5f) {
        rx /= rlen;
        rz /= rlen;
    } else {
        rx = 1.0f;
        rz = 0.0f;
    }
    return Vec3{pos.x + rx * lateralOffset, pos.y, pos.z + rz * lateralOffset};
}

struct RecordedActorFrame {
    uint64_t tMs{0};
    ActorSnapshotMsg snap{};
};

struct RecordedEnemyFrame {
    uint64_t tMs{0};
    EnemySnapshotMsg snap{};
};

struct MirrorClip {
    uint32_t version{1};
    std::string game{"dd2"};
    bool hasProfile{false};
    CharacterProfileMsg profile{};
    bool hasPawnProfile{false};
    CharacterProfileMsg pawnProfile{};
    bool hasPawnVoice{false};
    PawnVoiceProfileMsg pawnVoice{};
    std::vector<RecordedActorFrame> actorFrames;
    std::vector<RecordedEnemyFrame> enemyFrames;
};

void writeJsonMotionSample(std::ostringstream& os, const MotionSample& m) {
    os << "{\"bankId\": " << m.bankId
       << ", \"motionId\": " << m.motionId
       << ", \"frame\": " << safeFiniteFloat(m.frame)
       << ", \"speed\": " << safeFiniteFloat(m.speed)
       << ", \"flags\": " << static_cast<uint32_t>(m.flags) << "}";
}

void writeJsonNetId(std::ostringstream& os, const NetId& id) {
    os << "{\"ownerPlayerId\": " << id.ownerPlayerId
       << ", \"kind\": " << static_cast<uint32_t>(id.kind)
       << ", \"index\": " << id.index << "}";
}

void writeJsonCharacterProfile(std::ostringstream& os, const CharacterProfileMsg& p) {
    os << "{\n";
    os << "    \"playerId\": " << p.playerId << ",\n";
    os << "    \"kind\": " << static_cast<uint32_t>(p.kind) << ",\n";
    os << "    \"displayName\": \"" << jsonEscape(p.displayName) << "\",\n";
    os << "    \"level\": " << p.level << ",\n";
    os << "    \"vocationId\": " << p.vocationId << ",\n";
    os << "    \"equipIds\": [";
    for (size_t i = 0; i < p.equipIds.size(); ++i) {
        os << p.equipIds[i];
        if (i + 1 < p.equipIds.size()) os << ", ";
    }
    os << "],\n";
    os << "    \"skillIds\": [";
    for (size_t i = 0; i < p.skillIds.size(); ++i) {
        os << p.skillIds[i];
        if (i + 1 < p.skillIds.size()) os << ", ";
    }
    os << "],\n";
    os << "    \"appearanceBlobHex\": \"" << bytesToHex(p.appearanceBlob) << "\",\n";
    os << "    \"revision\": " << p.revision << "\n";
    os << "  }";
}

bool writeMirrorClipJson(const fs::path& path, const MirrorClip& clip) {
    if (path.empty()) return true;
    std::ostringstream os;
    os << std::setprecision(9);
    os << "{\n";
    os << "  \"version\": " << clip.version << ",\n";
    os << "  \"game\": \"" << jsonEscape(clip.game) << "\",\n";
    os << "  \"profile\": ";
    if (clip.hasProfile) {
        writeJsonCharacterProfile(os, clip.profile);
    } else {
        os << "null";
    }
    os << ",\n";
    os << "  \"pawnProfile\": ";
    if (clip.hasPawnProfile) {
        writeJsonCharacterProfile(os, clip.pawnProfile);
    } else {
        os << "null";
    }
    os << ",\n";
    os << "  \"pawnVoice\": ";
    if (clip.hasPawnVoice) {
        os << "{\n";
        os << "    \"ownerPlayerId\": " << clip.pawnVoice.ownerPlayerId << ",\n";
        os << "    \"pawnName\": \"" << jsonEscape(clip.pawnVoice.pawnName) << "\",\n";
        os << "    \"voiceTypeId\": " << clip.pawnVoice.voiceTypeId << ",\n";
        os << "    \"pitchQ8\": " << clip.pawnVoice.pitchQ8 << ",\n";
        os << "    \"inclinationPrimary\": " << static_cast<uint32_t>(clip.pawnVoice.inclinationPrimary) << ",\n";
        os << "    \"inclinationSecondary\": " << static_cast<uint32_t>(clip.pawnVoice.inclinationSecondary) << ",\n";
        os << "    \"knowledgeVersion\": " << clip.pawnVoice.knowledgeVersion << ",\n";
        os << "    \"knowledgeBitsHex\": \"" << bytesToHex(clip.pawnVoice.knowledgeBits) << "\"\n";
        os << "  }";
    } else {
        os << "null";
    }
    os << ",\n";
    os << "  \"actorFrames\": [\n";
    for (size_t i = 0; i < clip.actorFrames.size(); ++i) {
        const auto& f = clip.actorFrames[i];
        const auto& s = f.snap;
        os << "    {\"tMs\": " << f.tMs << ", \"netId\": ";
        writeJsonNetId(os, s.netId);
        os << ", \"tick\": " << s.tick
           << ", \"position\": [" << safeFiniteFloat(s.position.x) << ", " << safeFiniteFloat(s.position.y) << ", " << safeFiniteFloat(s.position.z) << "]"
           << ", \"velocity\": [" << safeFiniteFloat(s.velocity.x) << ", " << safeFiniteFloat(s.velocity.y) << ", " << safeFiniteFloat(s.velocity.z) << "]"
           << ", \"rotation\": [" << safeFiniteFloat(s.rotation.x) << ", " << safeFiniteFloat(s.rotation.y) << ", " << safeFiniteFloat(s.rotation.z) << ", " << safeFiniteFloat(s.rotation.w) << "]"
           << ", \"locomotionState\": " << s.locomotionState
           << ", \"activeActionId\": " << s.activeActionId
           << ", \"actionStartTick\": " << s.actionStartTick
           << ", \"hp\": " << safeFiniteFloat(s.hp)
           << ", \"maxHp\": " << safeFiniteFloat(s.maxHp)
           << ", \"stamina\": " << safeFiniteFloat(s.stamina)
           << ", \"maxStamina\": " << safeFiniteFloat(s.maxStamina)
           << ", \"flags\": " << static_cast<uint32_t>(s.flags)
           << ", \"fullBody\": ";
        writeJsonMotionSample(os, s.fullBody);
        os << ", \"upperBody\": ";
        writeJsonMotionSample(os, s.upperBody);
        os << ", \"vocationId\": " << s.vocationId
           << ", \"motionSeq\": " << s.motionSeq
           << ", \"areaId\": " << s.areaId << "}";
        if (i + 1 < clip.actorFrames.size()) os << ",";
        os << "\n";
    }
    os << "  ],\n";
    os << "  \"enemyFrames\": [\n";
    for (size_t i = 0; i < clip.enemyFrames.size(); ++i) {
        const auto& f = clip.enemyFrames[i];
        const auto& s = f.snap;
        os << "    {\"tMs\": " << f.tMs << ", \"enemyNetId\": ";
        writeJsonNetId(os, s.enemyNetId);
        os << ", \"archetypeId\": " << s.archetypeId
           << ", \"tick\": " << s.tick
           << ", \"position\": [" << safeFiniteFloat(s.position.x) << ", " << safeFiniteFloat(s.position.y) << ", " << safeFiniteFloat(s.position.z) << "]"
           << ", \"velocity\": [" << safeFiniteFloat(s.velocity.x) << ", " << safeFiniteFloat(s.velocity.y) << ", " << safeFiniteFloat(s.velocity.z) << "]"
           << ", \"rotation\": [" << safeFiniteFloat(s.rotation.x) << ", " << safeFiniteFloat(s.rotation.y) << ", " << safeFiniteFloat(s.rotation.z) << ", " << safeFiniteFloat(s.rotation.w) << "]"
           << ", \"aiState\": " << s.aiState
           << ", \"activeActionId\": " << s.activeActionId
           << ", \"hp\": " << safeFiniteFloat(s.hp)
           << ", \"maxHp\": " << safeFiniteFloat(s.maxHp)
           << ", \"flags\": " << static_cast<uint32_t>(s.flags)
           << ", \"fullBody\": ";
        writeJsonMotionSample(os, s.fullBody);
        os << "}";
        if (i + 1 < clip.enemyFrames.size()) os << ",";
        os << "\n";
    }
    os << "  ]\n";
    os << "}\n";
    return writeAtomicTextFile(path, os.str());
}

struct JsonValue {
    using Array = std::vector<JsonValue>;
    using Object = std::unordered_map<std::string, JsonValue>;
    std::variant<std::nullptr_t, bool, double, std::string, Array, Object> data{nullptr};

    bool isNull() const noexcept { return std::holds_alternative<std::nullptr_t>(data); }
    const Object* asObject() const noexcept { return std::get_if<Object>(&data); }
    const Array* asArray() const noexcept { return std::get_if<Array>(&data); }
    const std::string* asString() const noexcept { return std::get_if<std::string>(&data); }
    std::optional<double> asNumber() const noexcept {
        if (const auto* d = std::get_if<double>(&data)) return *d;
        return std::nullopt;
    }
    const JsonValue* find(const std::string& key) const noexcept {
        const auto* obj = asObject();
        if (!obj) return nullptr;
        const auto it = obj->find(key);
        return it == obj->end() ? nullptr : &it->second;
    }
};

class MiniJsonParser {
public:
    explicit MiniJsonParser(std::string_view src) noexcept : src_(src) {}

    bool parse(JsonValue& out, std::string& err) {
        skipWs();
        if (!parseValue(out, err, 0)) return false;
        skipWs();
        if (pos_ != src_.size()) {
            err = "Trailing characters in JSON";
            return false;
        }
        return true;
    }

private:
    void skipWs() noexcept {
        while (pos_ < src_.size() && std::isspace(static_cast<unsigned char>(src_[pos_]))) {
            ++pos_;
        }
    }

    bool parseValue(JsonValue& out, std::string& err, int depth) {
        if (depth > 64) {
            err = "JSON nesting too deep";
            return false;
        }
        skipWs();
        if (pos_ >= src_.size()) {
            err = "Unexpected end of JSON";
            return false;
        }
        const char c = src_[pos_];
        if (c == '{') return parseObject(out, err, depth + 1);
        if (c == '[') return parseArray(out, err, depth + 1);
        if (c == '"') {
            std::string s;
            if (!parseString(s, err)) return false;
            out.data = std::move(s);
            return true;
        }
        if (c == 't' && src_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out.data = true;
            return true;
        }
        if (c == 'f' && src_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out.data = false;
            return true;
        }
        if (c == 'n' && src_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out.data = nullptr;
            return true;
        }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            return parseNumber(out, err);
        }
        err = std::string("Unexpected JSON token at byte ") + std::to_string(pos_);
        return false;
    }

    bool parseString(std::string& out, std::string& err) {
        if (pos_ >= src_.size() || src_[pos_] != '"') {
            err = "Expected '\"'";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            const char c = src_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= src_.size()) {
                    err = "Unterminated JSON escape";
                    return false;
                }
                const char esc = src_[pos_++];
                switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (pos_ + 4 > src_.size()) {
                        err = "Invalid \\u escape";
                        return false;
                    }
                    uint32_t cp = 0;
                    for (int k = 0; k < 4; ++k) {
                        const char hc = src_[pos_++];
                        cp <<= 4;
                        if (hc >= '0' && hc <= '9') cp |= static_cast<uint32_t>(hc - '0');
                        else if (hc >= 'a' && hc <= 'f') cp |= static_cast<uint32_t>(10 + hc - 'a');
                        else if (hc >= 'A' && hc <= 'F') cp |= static_cast<uint32_t>(10 + hc - 'A');
                        else {
                            err = "Invalid hex in \\u escape";
                            return false;
                        }
                    }
                    if (cp < 0x80u) {
                        out.push_back(static_cast<char>(cp));
                    } else if (cp < 0x800u) {
                        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
                        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                    } else {
                        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
                        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
                        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                    }
                    break;
                }
                default:
                    err = "Unknown JSON escape";
                    return false;
                }
            } else {
                out.push_back(c);
            }
        }
        err = "Unterminated JSON string";
        return false;
    }

    bool parseNumber(JsonValue& out, std::string& err) {
        const size_t start = pos_;
        if (src_[pos_] == '-') ++pos_;
        while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) ++pos_;
        if (pos_ < src_.size() && src_[pos_] == '.') {
            ++pos_;
            while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) ++pos_;
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
            while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) ++pos_;
        }
        const std::string token(src_.substr(start, pos_ - start));
        try {
            size_t parsed = 0;
            const double val = std::stod(token, &parsed);
            if (parsed != token.size()) {
                err = "Invalid JSON number: " + token;
                return false;
            }
            out.data = val;
            return true;
        } catch (...) {
            err = "Failed to parse JSON number: " + token;
            return false;
        }
    }

    bool parseArray(JsonValue& out, std::string& err, int depth) {
        ++pos_;
        JsonValue::Array arr;
        skipWs();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            out.data = std::move(arr);
            return true;
        }
        while (true) {
            JsonValue elem;
            if (!parseValue(elem, err, depth)) return false;
            arr.push_back(std::move(elem));
            skipWs();
            if (pos_ >= src_.size()) {
                err = "Unterminated JSON array";
                return false;
            }
            if (src_[pos_] == ']') {
                ++pos_;
                out.data = std::move(arr);
                return true;
            }
            if (src_[pos_] != ',') {
                err = "Expected ',' or ']' in JSON array";
                return false;
            }
            ++pos_;
        }
    }

    bool parseObject(JsonValue& out, std::string& err, int depth) {
        ++pos_;
        JsonValue::Object obj;
        skipWs();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            out.data = std::move(obj);
            return true;
        }
        while (true) {
            skipWs();
            std::string key;
            if (!parseString(key, err)) return false;
            skipWs();
            if (pos_ >= src_.size() || src_[pos_] != ':') {
                err = "Expected ':' after JSON key";
                return false;
            }
            ++pos_;
            JsonValue val;
            if (!parseValue(val, err, depth)) return false;
            obj.insert_or_assign(std::move(key), std::move(val));
            skipWs();
            if (pos_ >= src_.size()) {
                err = "Unterminated JSON object";
                return false;
            }
            if (src_[pos_] == '}') {
                ++pos_;
                out.data = std::move(obj);
                return true;
            }
            if (src_[pos_] != ',') {
                err = "Expected ',' or '}' in JSON object";
                return false;
            }
            ++pos_;
        }
    }

    std::string_view src_;
    size_t pos_{0};
};

template <typename T>
T jsonUInt(const JsonValue* obj, const std::string& key, T def = 0) {
    if (!obj) return def;
    if (const auto* v = obj->find(key)) {
        if (const auto n = v->asNumber()) {
            if (*n >= 0.0) return static_cast<T>(*n);
        }
    }
    return def;
}

float jsonFloat(const JsonValue* obj, const std::string& key, float def = 0.0f) {
    if (!obj) return def;
    if (const auto* v = obj->find(key)) {
        if (const auto n = v->asNumber()) {
            return static_cast<float>(*n);
        }
    }
    return def;
}

std::string jsonStr(const JsonValue* obj, const std::string& key, std::string def = {}) {
    if (!obj) return def;
    if (const auto* v = obj->find(key)) {
        if (const auto* s = v->asString()) return *s;
    }
    return def;
}

Vec3 jsonVec3(const JsonValue* obj, const std::string& key) {
    Vec3 out{};
    if (!obj) return out;
    if (const auto* v = obj->find(key)) {
        if (const auto* arr = v->asArray(); arr && arr->size() >= 3) {
            out.x = static_cast<float>((*arr)[0].asNumber().value_or(0.0));
            out.y = static_cast<float>((*arr)[1].asNumber().value_or(0.0));
            out.z = static_cast<float>((*arr)[2].asNumber().value_or(0.0));
        }
    }
    return out;
}

Quat jsonQuat(const JsonValue* obj, const std::string& key) {
    Quat out{};
    if (!obj) return out;
    if (const auto* v = obj->find(key)) {
        if (const auto* arr = v->asArray(); arr && arr->size() >= 4) {
            out.x = static_cast<float>((*arr)[0].asNumber().value_or(0.0));
            out.y = static_cast<float>((*arr)[1].asNumber().value_or(0.0));
            out.z = static_cast<float>((*arr)[2].asNumber().value_or(0.0));
            out.w = static_cast<float>((*arr)[3].asNumber().value_or(1.0));
        }
    }
    return out;
}

NetId jsonNetId(const JsonValue* obj, const std::string& key) {
    NetId out{};
    const auto* v = obj ? obj->find(key) : nullptr;
    if (!v) return out;
    out.ownerPlayerId = jsonUInt<PlayerId>(v, "ownerPlayerId", 0u);
    out.kind = static_cast<ActorKind>(jsonUInt<uint32_t>(v, "kind", 0u));
    out.index = jsonUInt<uint16_t>(v, "index", 0u);
    return out;
}

MotionSample jsonMotionSample(const JsonValue* obj, const std::string& key) {
    MotionSample out{};
    const auto* v = obj ? obj->find(key) : nullptr;
    if (!v) return out;
    out.bankId = jsonUInt<uint32_t>(v, "bankId", 0u);
    out.motionId = jsonUInt<uint32_t>(v, "motionId", 0u);
    out.frame = jsonFloat(v, "frame", 0.0f);
    out.speed = jsonFloat(v, "speed", 1.0f);
    out.flags = static_cast<uint8_t>(jsonUInt<uint32_t>(v, "flags", 0u));
    return out;
}

bool jsonCharacterProfile(const JsonValue* v, CharacterProfileMsg& out, std::string& err) {
    if (!v || !v->asObject()) {
        err = "CharacterProfile JSON entry is not an object";
        return false;
    }
    out.playerId = jsonUInt<PlayerId>(v, "playerId", 1u);
    out.kind = static_cast<ActorKind>(jsonUInt<uint32_t>(v, "kind", static_cast<uint32_t>(ActorKind::Arisen)));
    out.displayName = jsonStr(v, "displayName");
    out.level = jsonUInt<uint16_t>(v, "level", 1u);
    out.vocationId = jsonUInt<uint16_t>(v, "vocationId", 0u);
    out.revision = jsonUInt<uint32_t>(v, "revision", 1u);
    out.equipIds.clear();
    if (const auto* eq = v->find("equipIds"); eq && eq->asArray()) {
        for (const auto& elem : *eq->asArray()) {
            if (const auto n = elem.asNumber()) out.equipIds.push_back(static_cast<uint32_t>(*n));
        }
    }
    out.skillIds.clear();
    if (const auto* sk = v->find("skillIds"); sk && sk->asArray()) {
        for (const auto& elem : *sk->asArray()) {
            if (const auto n = elem.asNumber()) out.skillIds.push_back(static_cast<uint32_t>(*n));
        }
    }
    const std::string blobHex = jsonStr(v, "appearanceBlobHex");
    if (!blobHex.empty() && !hexToBytes(blobHex, out.appearanceBlob)) {
        err = "Invalid appearanceBlobHex in clip JSON";
        return false;
    }
    return true;
}

bool loadMirrorClipJson(const fs::path& path, MirrorClip& out, std::string& err) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        err = "Could not open clip file: " + path.string();
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();

    JsonValue root;
    MiniJsonParser parser(text);
    if (!parser.parse(root, err)) return false;
    if (!root.asObject()) {
        err = "Clip root is not a JSON object";
        return false;
    }

    out = MirrorClip{};
    out.version = jsonUInt<uint32_t>(&root, "version", 1u);
    out.game = jsonStr(&root, "game", "dd2");
    if (const auto* prof = root.find("profile"); prof && !prof->isNull()) {
        if (!jsonCharacterProfile(prof, out.profile, err)) return false;
        out.hasProfile = true;
    }
    if (const auto* pprof = root.find("pawnProfile"); pprof && !pprof->isNull()) {
        if (!jsonCharacterProfile(pprof, out.pawnProfile, err)) return false;
        out.hasPawnProfile = true;
    }
    if (const auto* pv = root.find("pawnVoice"); pv && !pv->isNull() && pv->asObject()) {
        out.pawnVoice.ownerPlayerId = jsonUInt<PlayerId>(pv, "ownerPlayerId", 1u);
        out.pawnVoice.pawnName = jsonStr(pv, "pawnName");
        out.pawnVoice.voiceTypeId = jsonUInt<uint32_t>(pv, "voiceTypeId", 1u);
        if (const auto* p = pv->find("pitchQ8"); p && p->asNumber()) {
            out.pawnVoice.pitchQ8 = static_cast<int16_t>(*p->asNumber());
        }
        out.pawnVoice.inclinationPrimary = static_cast<uint8_t>(jsonUInt<uint32_t>(pv, "inclinationPrimary", 1u));
        out.pawnVoice.inclinationSecondary = static_cast<uint8_t>(jsonUInt<uint32_t>(pv, "inclinationSecondary", 2u));
        out.pawnVoice.knowledgeVersion = jsonUInt<uint32_t>(pv, "knowledgeVersion", 1u);
        const std::string kHex = jsonStr(pv, "knowledgeBitsHex");
        if (!kHex.empty() && !hexToBytes(kHex, out.pawnVoice.knowledgeBits)) {
            err = "Invalid knowledgeBitsHex in clip JSON";
            return false;
        }
        out.hasPawnVoice = true;
    }
    if (const auto* af = root.find("actorFrames"); af && af->asArray()) {
        for (const auto& item : *af->asArray()) {
            if (!item.asObject()) continue;
            RecordedActorFrame rf{};
            rf.tMs = jsonUInt<uint64_t>(&item, "tMs", 0ULL);
            rf.snap.netId = jsonNetId(&item, "netId");
            rf.snap.tick = jsonUInt<SimTick>(&item, "tick", 0u);
            rf.snap.position = jsonVec3(&item, "position");
            rf.snap.velocity = jsonVec3(&item, "velocity");
            rf.snap.rotation = jsonQuat(&item, "rotation");
            rf.snap.locomotionState = jsonUInt<uint32_t>(&item, "locomotionState", 0u);
            rf.snap.activeActionId = jsonUInt<uint32_t>(&item, "activeActionId", 0u);
            rf.snap.actionStartTick = jsonUInt<uint32_t>(&item, "actionStartTick", 0u);
            rf.snap.hp = jsonFloat(&item, "hp", 0.0f);
            rf.snap.maxHp = jsonFloat(&item, "maxHp", 0.0f);
            rf.snap.stamina = jsonFloat(&item, "stamina", 0.0f);
            rf.snap.maxStamina = jsonFloat(&item, "maxStamina", 0.0f);
            rf.snap.flags = static_cast<uint8_t>(jsonUInt<uint32_t>(&item, "flags", 0u));
            rf.snap.fullBody = jsonMotionSample(&item, "fullBody");
            rf.snap.upperBody = jsonMotionSample(&item, "upperBody");
            rf.snap.vocationId = jsonUInt<uint16_t>(&item, "vocationId", 0u);
            rf.snap.motionSeq = jsonUInt<uint16_t>(&item, "motionSeq", 0u);
            rf.snap.areaId = jsonUInt<uint32_t>(&item, "areaId", 0u);
            out.actorFrames.push_back(rf);
        }
    }
    if (const auto* ef = root.find("enemyFrames"); ef && ef->asArray()) {
        for (const auto& item : *ef->asArray()) {
            if (!item.asObject()) continue;
            RecordedEnemyFrame rf{};
            rf.tMs = jsonUInt<uint64_t>(&item, "tMs", 0ULL);
            rf.snap.enemyNetId = jsonNetId(&item, "enemyNetId");
            rf.snap.archetypeId = jsonUInt<uint32_t>(&item, "archetypeId", 0u);
            rf.snap.tick = jsonUInt<SimTick>(&item, "tick", 0u);
            rf.snap.position = jsonVec3(&item, "position");
            rf.snap.velocity = jsonVec3(&item, "velocity");
            rf.snap.rotation = jsonQuat(&item, "rotation");
            rf.snap.aiState = jsonUInt<uint32_t>(&item, "aiState", 0u);
            rf.snap.activeActionId = jsonUInt<uint32_t>(&item, "activeActionId", 0u);
            rf.snap.hp = jsonFloat(&item, "hp", 0.0f);
            rf.snap.maxHp = jsonFloat(&item, "maxHp", 0.0f);
            rf.snap.flags = static_cast<uint8_t>(jsonUInt<uint32_t>(&item, "flags", 0u));
            rf.snap.fullBody = jsonMotionSample(&item, "fullBody");
            out.enemyFrames.push_back(rf);
        }
    }
    return true;
}

bool writeMirrorTrailStatusFile(
    const fs::path& p,
    PlayerId playerId,
    uint32_t connectionNonce,
    bool welcomeReceived,
    SessionId sessionId,
    PlayerId assignedPlayerId,
    Epoch epoch,
    uint8_t activeHumanCount,
    bool p1ProfileReceived,
    bool mirrorProfileSent,
    uint32_t mirrorProfileRevision,
    std::string_view p1DisplayName,
    std::string_view mirrorDisplayName,
    uint64_t p1SnapshotsTapped,
    size_t delayedQueueSize,
    uint64_t mirroredSnapshotsSent,
    uint64_t enemySnapshotsReceived,
    uint64_t hitIntentsSent) {
    if (p.empty()) return true;
    std::ostringstream os;
    os << "{\"playerId\": " << playerId
       << ", \"scenario\": \"mirror_trail\""
       << ", \"localConnectionNonce\": " << connectionNonce
       << ", \"welcomeReceived\": " << (welcomeReceived ? "true" : "false")
       << ", \"sessionId\": " << sessionId
       << ", \"assignedPlayerId\": " << assignedPlayerId
       << ", \"epoch\": " << epoch
       << ", \"activeHumanCount\": " << static_cast<uint32_t>(activeHumanCount)
       << ", \"p1ProfileReceived\": " << (p1ProfileReceived ? "true" : "false")
       << ", \"mirrorProfileSent\": " << (mirrorProfileSent ? "true" : "false")
       << ", \"mirrorProfileRevision\": " << mirrorProfileRevision
       << ", \"p1DisplayName\": \"" << jsonEscape(p1DisplayName) << "\""
       << ", \"mirrorDisplayName\": \"" << jsonEscape(mirrorDisplayName) << "\""
       << ", \"p1SnapshotsTapped\": " << p1SnapshotsTapped
       << ", \"delayedQueueSize\": " << delayedQueueSize
       << ", \"mirroredSnapshotsSent\": " << mirroredSnapshotsSent
       << ", \"enemySnapshotsReceived\": " << enemySnapshotsReceived
       << ", \"hitIntentsSent\": " << hitIntentsSent
       << "}\n";
    return writeAtomicTextFile(p, os.str());
}

int runMirrorTrailGuest(const BotOptions& opts) {
    if (opts.hostPort == 0) {
        std::cerr << "mirror_trail guest requires --host-port\n";
        return 2;
    }

    std::vector<std::string> errors;
    MirrorClip replayClip{};
    const bool useReplayClip = !opts.replayClipFile.empty();
    if (useReplayClip) {
        std::string clipErr;
        if (!loadMirrorClipJson(opts.replayClipFile, replayClip, clipErr)) {
            std::cerr << "mirror_trail failed to load --replay-clip: " << clipErr << "\n";
            return 1;
        }
    }

    FaultProfile faults = opts.faults;
    faults.seed ^= static_cast<uint64_t>(opts.port) * 0xBF58476D1CE4E5B9ULL + opts.playerId;

    auto transportPtr = bindLoopbackTransportWithRetry(opts.port, faults);
    if (!transportPtr || !transportPtr->isValid()) {
        std::cerr << "mirror_trail guest failed to bind UDP port " << opts.port << "\n";
        return 1;
    }

    const uint64_t startMs = UdpLoopbackTransport::steadyNowMs();
    const auto startSteady = std::chrono::steady_clock::now();
    const uint32_t localNonce = makeProcessConnectionNonce(opts.playerId != 0 ? opts.playerId : 2u);

    SessionConfig sessionCfg{};
    sessionCfg.hostSpeaksIn3P = false;
    SessionStateMachine session(sessionCfg);
    session.beginArming();
    if (!session.onBackupVerified(true)) {
        errors.push_back("mirror_trail backup verification failed");
    }
    if (!session.enterLobby(0, 0, false)) {
        errors.push_back("mirror_trail enterLobby failed");
    }
    session.beginHandshake();

    PeerReliabilityChannel channel(0, 0);
    channel.setConnectionNonce(localNonce);
    channel.setAllowPreSessionHandshake(true);

    IngressValidator ingress;
    bool welcomeReceived = false;
    SessionId sessionId = 0;
    PlayerId assignedPlayerId = kInvalidPlayerId;
    uint64_t reseatCommits = 0;
    uint64_t snapshotsReceived = 0;
    uint64_t p1SnapshotsTapped = 0;
    uint64_t mirroredSnapshotsSent = 0;
    uint64_t enemySnapshotsReceived = 0;
    uint64_t hitIntentsSent = 0;

    bool p1ProfileReceived = false;
    bool initialProfileSent = false;
    bool mirrorProfileSent = false;
    bool stageReadySent = false;
    uint32_t mirrorProfileRevision = 0;
    std::string p1DisplayName;
    std::string mirrorDisplayName = opts.name;
    size_t p1AppearanceBytes = 0;
    std::string p1ProfileMagic;
    CharacterProfileMsg p1ArisenProfile{};
    CharacterProfileMsg p1MainPawnProfile{};
    bool hasP1MainPawnProfile = false;
    PawnVoiceProfileMsg p1PawnVoiceProfile{};
    bool hasP1PawnVoiceProfile = false;

    Vec3 hostFirstPos{};
    Vec3 hostLastPos{};
    bool hasHostAnchorPos = false;

    uint32_t p1LastActionId = 0;
    uint32_t p1LastActionEventId = 0;
    uint64_t p1LastActionEventAtMs = 0;
    bool hasReplayedPos = false;
    Vec3 lastReplayedPos{};
    uint32_t lastReplayedActionId = 0;
    ActorSnapshotMsg lastReplayedSnap{};
    uint64_t lastHitAtMs = 0;
    EventId nextAttackEventId = 1;

    std::unordered_map<NetId, EnemySnapshotMsg, NetIdHash> remoteEnemies;

    struct DelayedSnapshot {
        std::chrono::steady_clock::time_point rxSteady;
        ActorSnapshotMsg snap;
    };
    std::deque<DelayedSnapshot> delayQueue;

    double firstTapToReplayDelayMs = -1.0;
    double minReplayDelayMs = -1.0;
    double totalReplayDelayMs = 0.0;

    MirrorClip recordedClip{};
    recordedClip.game = (opts.game == GameId::DD1_DarkArisen) ? "dd1" : "dd2";
    bool recordAnchored = false;
    std::chrono::steady_clock::time_point recordStartSteady{};
    uint64_t lastClipFlushMs = startMs;
    size_t lastFlushedFrameCount = 0;

    bool hasReplayStart = false;
    std::chrono::steady_clock::time_point replayStartSteady{};
    size_t replayCursor = 0;
    uint64_t lastHoldSnapMs = 0;

    Epoch lastWrittenEpoch = 0;
    bool lastWrittenWelcome = false;
    bool lastWrittenMirrorSent = false;
    uint32_t lastWrittenRevision = 0;
    uint64_t lastStatusWriteMs = 0;

    {
        UdpLoopbackTransport& transport = *transportPtr;
        const PeerId hostPeer = UdpLoopbackTransport::makeLoopbackPeerId(opts.hostPort);
        transport.accept(hostPeer);
        ingress.bindPeer(hostPeer, 1u);

        if (!writeReadyFile(opts.readyFile, transport.boundPort(), localNonce)) {
            errors.push_back("Failed to write ready file");
        }

        auto maybeUpdateStatus = [&](uint64_t nowMs, bool force = false) {
            if (opts.statusFile.empty()) return;
            const bool changed =
                (welcomeReceived != lastWrittenWelcome) ||
                (session.epoch() != lastWrittenEpoch) ||
                (mirrorProfileSent != lastWrittenMirrorSent) ||
                (mirrorProfileRevision != lastWrittenRevision);
            if (!force && !changed && nowMs < lastStatusWriteMs + 500) return;
            lastWrittenWelcome = welcomeReceived;
            lastWrittenEpoch = session.epoch();
            lastWrittenMirrorSent = mirrorProfileSent;
            lastWrittenRevision = mirrorProfileRevision;
            lastStatusWriteMs = nowMs;
            (void)writeMirrorTrailStatusFile(
                opts.statusFile,
                opts.playerId,
                localNonce,
                welcomeReceived,
                sessionId,
                assignedPlayerId,
                session.epoch(),
                session.layout().activeHumanCount,
                p1ProfileReceived,
                mirrorProfileSent,
                mirrorProfileRevision,
                p1DisplayName,
                mirrorDisplayName,
                p1SnapshotsTapped,
                delayQueue.size(),
                mirroredSnapshotsSent,
                enemySnapshotsReceived,
                hitIntentsSent);
        };

        auto sendMirrorProfiles = [&](const CharacterProfileMsg& srcProfile, bool isMirrorFromP1, uint64_t nowMs) {
            CharacterProfileMsg arisen = srcProfile;
            arisen.playerId = assignedPlayerId;
            arisen.kind = ActorKind::Arisen;
            if (isMirrorFromP1) {
                const std::string baseName = srcProfile.displayName.empty() ? opts.name : srcProfile.displayName;
                arisen.displayName = truncateUtf8(baseName + " (Mirror)", 64);
                arisen.revision = std::max<uint32_t>(mirrorProfileRevision + 1u, std::max<uint32_t>(2u, srcProfile.revision + 1u));
                mirrorProfileSent = true;
                mirrorDisplayName = arisen.displayName;
                mirrorProfileRevision = arisen.revision;
            } else {
                arisen.displayName = truncateUtf8(opts.name, 64);
                arisen.level = static_cast<uint16_t>(25u + (assignedPlayerId % 20u));
                arisen.vocationId = static_cast<uint16_t>(1u + (assignedPlayerId % 4u));
                arisen.equipIds = {101u + assignedPlayerId, 201u + assignedPlayerId, 301u + assignedPlayerId};
                arisen.skillIds = {10u + assignedPlayerId, 20u + assignedPlayerId};
                arisen.appearanceBlob.clear();
                arisen.revision = 1u;
                mirrorProfileRevision = 1u;
            }
            initialProfileSent = true;
            sendBulk(transport, hostPeer, channel, MessageType::CharacterProfile, arisen, nowMs);

            if (!stageReadySent) {
                CharacterProfileMsg pawnProf = hasP1MainPawnProfile ? p1MainPawnProfile : arisen;
                pawnProf.playerId = assignedPlayerId;
                pawnProf.kind = ActorKind::MainPawn;
                pawnProf.displayName = truncateUtf8(opts.pawnName, 64);
                sendBulk(transport, hostPeer, channel, MessageType::CharacterProfile, pawnProf, nowMs);

                PawnVoiceProfileMsg vp = hasP1PawnVoiceProfile
                    ? p1PawnVoiceProfile
                    : makePawnVoiceProfile(assignedPlayerId, opts.pawnName, opts.pawnVoice);
                vp.ownerPlayerId = assignedPlayerId;
                vp.pawnName = truncateUtf8(opts.pawnName, 64);
                sendBulk(transport, hostPeer, channel, MessageType::PawnVoiceProfile, vp, nowMs);

                StageReadyMsg sr{session.epoch(), assignedPlayerId, 0u};
                sendEvent(transport, hostPeer, channel, sr, nowMs);
                stageReadySent = true;
            }
        };

        // Send Hello with verified build ID & GameBuildId{}.modVersion
        {
            HelloMsg hello{};
            hello.build = makeVerifiedGameBuild(opts.game, errors);
            hello.playerName = opts.name;
            hello.versionTag = "dd-coop";
            hello.reconnectToken = opts.reconnectToken;
            sendEvent(transport, hostPeer, channel, hello, startMs);
        }

        bool leaveSent = false;
        bool hostClosingReceived = false;
        bool rejected = false;
        uint64_t welcomeAtMs = 0;
        uint64_t leaveSentAtMs = 0;
        uint64_t hostClosingAtMs = 0;
        uint64_t lastPingMs = startMs;
        uint64_t lastResendTickMs = startMs;
        uint32_t pingNonce = 1;
        SimTick tickOffset = 0;
        std::array<Datagram, 64> rxBuf{};

        while (!rejected) {
            const uint64_t nowMs = UdpLoopbackTransport::steadyNowMs();
            const auto steadyNow = std::chrono::steady_clock::now();
            const uint64_t elapsedMs = nowMs - startMs;
            const SimTick estServerTick =
                tickOffset + static_cast<SimTick>((elapsedMs * 30ULL) / 1000ULL);

            if (hostClosingReceived && nowMs >= hostClosingAtMs + 150) {
                break;
            }
            if (leaveSent &&
                ((channel.inFlightReliableCount() == 0 && nowMs >= leaveSentAtMs + 250) ||
                 nowMs >= leaveSentAtMs + 1500)) {
                break;
            }

            bool stopRequested = (elapsedMs >= opts.durationMs);
            if (!stopRequested && !opts.stopFile.empty()) {
                std::error_code ec;
                if (fs::exists(opts.stopFile, ec)) {
                    stopRequested = true;
                }
            }
            if (stopRequested && !leaveSent) {
                if (!welcomeReceived) {
                    break;
                }
                LeaveNoticeMsg ln{assignedPlayerId, 0};
                sendEvent(transport, hostPeer, channel, ln, nowMs);
                leaveSent = true;
                leaveSentAtMs = nowMs;
            }

            const size_t rxCount = transport.poll(rxBuf);
            for (size_t i = 0; i < rxCount; ++i) {
                const auto& d = rxBuf[i];
                if (d.peer != hostPeer) continue;
                auto rx = channel.onReceive(d.payload, nowMs);
                if (!rx.valid) continue;

                if (welcomeReceived) {
                    session.recordHostPacketReceived(nowMs);
                }

                if (!rx.statePayload.empty()) {
                    BinaryReader sr(rx.statePayload);
                    MessageType mt = MessageType::Invalid;
                    if (readMessageType(sr, mt)) {
                        if (mt == MessageType::ActorSnapshot) {
                            ActorSnapshotMsg snap{};
                            if (ingress.validateSender(d.peer, true, mt) && decodeMessage(sr, snap)) {
                                ++snapshotsReceived;
                                if (snap.netId.ownerPlayerId == 1u &&
                                    snap.netId.kind == ActorKind::Arisen &&
                                    std::isfinite(snap.position.x) &&
                                    std::isfinite(snap.position.y) &&
                                    std::isfinite(snap.position.z) &&
                                    std::isfinite(snap.rotation.x) &&
                                    std::isfinite(snap.rotation.y) &&
                                    std::isfinite(snap.rotation.z) &&
                                    std::isfinite(snap.rotation.w)) {
                                    ++p1SnapshotsTapped;
                                    if (!hasHostAnchorPos &&
                                        (std::fabs(snap.position.x) + std::fabs(snap.position.y) + std::fabs(snap.position.z)) > 0.01f) {
                                        hasHostAnchorPos = true;
                                        hostFirstPos = snap.position;
                                    }
                                    hostLastPos = snap.position;
                                    p1LastActionId = snap.activeActionId;

                                    if (!useReplayClip) {
                                        delayQueue.push_back(DelayedSnapshot{steadyNow, snap});
                                    }
                                    if (!opts.recordClipFile.empty()) {
                                        if (!recordAnchored) {
                                            recordAnchored = true;
                                            recordStartSteady = steadyNow;
                                        }
                                        const uint64_t relMs = static_cast<uint64_t>(
                                            std::chrono::duration_cast<std::chrono::milliseconds>(steadyNow - recordStartSteady).count());
                                        recordedClip.actorFrames.push_back(RecordedActorFrame{relMs, snap});
                                    }
                                }
                            }
                        } else if (mt == MessageType::EnemySnapshot) {
                            EnemySnapshotMsg es{};
                            if (ingress.validateSender(d.peer, true, mt) && decodeMessage(sr, es)) {
                                ++enemySnapshotsReceived;
                                auto it = remoteEnemies.find(es.enemyNetId);
                                if (it == remoteEnemies.end() || es.tick >= it->second.tick) {
                                    remoteEnemies[es.enemyNetId] = es;
                                }
                                if (!opts.recordClipFile.empty()) {
                                    if (!recordAnchored) {
                                        recordAnchored = true;
                                        recordStartSteady = steadyNow;
                                    }
                                    const uint64_t relMs = static_cast<uint64_t>(
                                        std::chrono::duration_cast<std::chrono::milliseconds>(steadyNow - recordStartSteady).count());
                                    recordedClip.enemyFrames.push_back(RecordedEnemyFrame{relMs, es});
                                }
                            }
                        } else if (mt == MessageType::Pong) {
                            PongMsg pong{};
                            (void)decodeMessage(sr, pong);
                        }
                    }
                }

                for (const auto& bulk : rx.completedBulk) {
                    BinaryReader br(bulk.data);
                    const MessageType mt = static_cast<MessageType>(bulk.innerMessageType);
                    if (mt == MessageType::CharacterProfile) {
                        CharacterProfileMsg cp{};
                        if (!decodeMessage(br, cp) || !ingress.validateSender(d.peer, true, mt, cp.playerId)) {
                            errors.push_back("Invalid bulk CharacterProfile from host");
                        } else if (cp.playerId == 1u && cp.kind == ActorKind::Arisen) {
                            p1ProfileReceived = true;
                            p1ArisenProfile = cp;
                            p1DisplayName = cp.displayName;
                            p1AppearanceBytes = cp.appearanceBlob.size();
                            if (cp.appearanceBlob.size() >= 4) {
                                p1ProfileMagic.assign(reinterpret_cast<const char*>(cp.appearanceBlob.data()), 4);
                            }
                            if (!opts.recordClipFile.empty()) {
                                recordedClip.hasProfile = true;
                                recordedClip.profile = cp;
                            }
                            if (welcomeReceived && !useReplayClip) {
                                sendMirrorProfiles(cp, true, nowMs);
                                maybeUpdateStatus(nowMs, true);
                            }
                        } else if (cp.playerId == 1u && cp.kind == ActorKind::MainPawn) {
                            hasP1MainPawnProfile = true;
                            p1MainPawnProfile = cp;
                            if (!opts.recordClipFile.empty()) {
                                recordedClip.hasPawnProfile = true;
                                recordedClip.pawnProfile = cp;
                            }
                        }
                    } else if (mt == MessageType::PawnVoiceProfile) {
                        PawnVoiceProfileMsg vp{};
                        if (!decodeMessage(br, vp) || !ingress.validateSender(d.peer, true, mt, vp.ownerPlayerId)) {
                            errors.push_back("Invalid bulk PawnVoiceProfile from host");
                        } else if (vp.ownerPlayerId == 1u) {
                            hasP1PawnVoiceProfile = true;
                            p1PawnVoiceProfile = vp;
                            if (!opts.recordClipFile.empty()) {
                                recordedClip.hasPawnVoice = true;
                                recordedClip.pawnVoice = vp;
                            }
                        }
                    }
                }

                for (const auto& ev : rx.orderedEvents) {
                    BinaryReader er(ev.payload);
                    MessageType mt = MessageType::Invalid;
                    if (!readMessageType(er, mt)) continue;

                    switch (mt) {
                    case MessageType::Welcome: {
                        WelcomeMsg w{};
                        if (!ingress.validateSender(d.peer, true, mt) || !decodeMessage(er, w)) {
                            errors.push_back("Invalid WelcomeMsg");
                            break;
                        }
                        const bool firstWelcome = !welcomeReceived;
                        welcomeReceived = true;
                        if (firstWelcome) {
                            welcomeAtMs = nowMs;
                        }
                        sessionId = w.sessionId;
                        assignedPlayerId = w.assignedPlayerId;
                        tickOffset = w.serverTick - static_cast<SimTick>((elapsedMs * 30ULL) / 1000ULL);
                        channel.setSessionContext(w.sessionId, w.epoch);
                        channel.setAllowPreSessionHandshake(false);

                        if (firstWelcome) {
                            if (!session.onWelcomeReceived(w)) {
                                errors.push_back("mirror_trail onWelcomeReceived failed");
                            }
                            session.onProfilesExchanged();
                        }
                        session.recordHostPacketReceived(nowMs);

                        if (!opts.tokenOutFile.empty() && isValidReconnectToken(w.reconnectToken)) {
                            if (!writeTokenFile(opts.tokenOutFile, w.reconnectToken)) {
                                errors.push_back("Failed to write token out file");
                            }
                        }

                        if (!initialProfileSent) {
                            if (useReplayClip && replayClip.hasProfile) {
                                p1ProfileReceived = true;
                                p1ArisenProfile = replayClip.profile;
                                p1DisplayName = replayClip.profile.displayName;
                                p1AppearanceBytes = replayClip.profile.appearanceBlob.size();
                                if (replayClip.profile.appearanceBlob.size() >= 4) {
                                    p1ProfileMagic.assign(
                                        reinterpret_cast<const char*>(replayClip.profile.appearanceBlob.data()), 4);
                                }
                                sendMirrorProfiles(replayClip.profile, true, nowMs);
                            } else if (p1ProfileReceived) {
                                sendMirrorProfiles(p1ArisenProfile, true, nowMs);
                            }
                        }
                        maybeUpdateStatus(nowMs, true);
                        break;
                    }
                    case MessageType::Reject: {
                        RejectMsg rj{};
                        if (decodeMessage(er, rj)) {
                            errors.push_back("Rejected by host: " + rj.reason);
                        } else {
                            errors.push_back("Rejected by host");
                        }
                        rejected = true;
                        break;
                    }
                    case MessageType::ReseatPrepare: {
                        ReseatPrepareMsg prep{};
                        if (!ingress.validateSender(d.peer, true, mt) || !decodeMessage(er, prep)) {
                            errors.push_back("Invalid ReseatPrepareMsg");
                            break;
                        }
                        const bool ok = session.onReseatPrepareReceived(prep, nowMs);
                        ReseatAckMsg ack{prep.newEpoch, assignedPlayerId, ok, ok ? "" : "Invalid reseat epoch"};
                        sendEvent(transport, hostPeer, channel, ack, nowMs);
                        if (ok) {
                            session.markLocalReseatAcked();
                        }
                        break;
                    }
                    case MessageType::ReseatCommit: {
                        ReseatCommitMsg commit{};
                        if (!ingress.validateSender(d.peer, true, mt) || !decodeMessage(er, commit)) {
                            errors.push_back("Invalid ReseatCommitMsg");
                            break;
                        }
                        if (session.state() == SessionState::Reseating &&
                            session.barrier().pendingEpoch == commit.newEpoch) {
                            if (!session.commitReseat()) {
                                errors.push_back("mirror_trail commitReseat failed");
                                break;
                            }
                            channel.setSessionContext(session.sessionId(), session.epoch());
                            ++reseatCommits;
                            maybeUpdateStatus(nowMs, true);
                        }
                        break;
                    }
                    case MessageType::ReseatRollback: {
                        ReseatRollbackMsg rb{};
                        if (ingress.validateSender(d.peer, true, mt) && decodeMessage(er, rb)) {
                            if (session.barrier().active) {
                                session.rollbackReseat();
                            }
                        }
                        break;
                    }
                    case MessageType::Ping: {
                        PingMsg ping{};
                        if (ingress.validateSender(d.peer, true, mt) && decodeMessage(er, ping)) {
                            PongMsg pong{ping.nonce, ping.clientTimeMs, estServerTick};
                            sendEvent(transport, hostPeer, channel, pong, nowMs);
                        }
                        break;
                    }
                    case MessageType::Pong: {
                        PongMsg pong{};
                        if (ingress.validateSender(d.peer, true, mt) && decodeMessage(er, pong)) {
                            tickOffset = pong.serverTick - static_cast<SimTick>((elapsedMs * 30ULL) / 1000ULL);
                        }
                        break;
                    }
                    case MessageType::ActionEvent: {
                        ActionEventMsg ae{};
                        if (ingress.validateSender(d.peer, true, mt) && decodeMessage(er, ae)) {
                            if (ae.netId.ownerPlayerId == 1u && ae.netId.kind == ActorKind::Arisen && ae.actionId != 0) {
                                p1LastActionEventId = ae.actionId;
                                p1LastActionEventAtMs = nowMs;
                            }
                        }
                        break;
                    }
                    case MessageType::DamageApplied: {
                        DamageAppliedMsg dmg{};
                        if (ingress.validateSender(d.peer, true, mt) && decodeMessage(er, dmg)) {
                            auto it = remoteEnemies.find(dmg.targetNetId);
                            if (it != remoteEnemies.end()) {
                                it->second.hp = std::max(0.0f, dmg.newHp);
                                if (it->second.hp <= 0.0f) {
                                    it->second.flags = static_cast<uint8_t>(it->second.flags & ~1u);
                                }
                            }
                        }
                        break;
                    }
                    case MessageType::LeaveNotice: {
                        LeaveNoticeMsg ln{};
                        if (ingress.validateSender(d.peer, true, mt, ln.playerId) && decodeMessage(er, ln)) {
                            hostClosingReceived = true;
                            hostClosingAtMs = nowMs;
                        }
                        break;
                    }
                    case MessageType::StageTransitionBarrier: {
                        StageTransitionBarrierMsg stb{};
                        if (ingress.validateSender(d.peer, true, mt) && decodeMessage(er, stb) && !stb.isRelease) {
                            StageReadyMsg sr{stb.epoch, assignedPlayerId, stb.targetAreaId};
                            sendEvent(transport, hostPeer, channel, sr, nowMs);
                        }
                        break;
                    }
                    default:
                        break;
                    }
                }
            }

            if (rejected) break;

            // Safety fallback if host did not send P1's CharacterProfileMsg within 2500ms after Welcome
            if (welcomeReceived && !initialProfileSent && nowMs >= welcomeAtMs + 2500) {
                CharacterProfileMsg emptyProf{};
                sendMirrorProfiles(emptyProf, false, nowMs);
                maybeUpdateStatus(nowMs, true);
            }

            if (welcomeReceived && !leaveSent && !hostClosingReceived) {
                if (nowMs >= lastPingMs + 2000) {
                    lastPingMs = nowMs;
                    PingMsg ping{pingNonce++, nowMs};
                    sendEvent(transport, hostPeer, channel, ping, nowMs);
                }

                if (session.state() == SessionState::Active) {
                    if (!useReplayClip) {
                        const int64_t requiredDelayUs = static_cast<int64_t>(opts.trailDelayMs) * 1000LL;
                        while (!delayQueue.empty()) {
                            const auto& front = delayQueue.front();
                            const int64_t heldUs =
                                std::chrono::duration_cast<std::chrono::microseconds>(steadyNow - front.rxSteady).count();
                            if (heldUs < requiredDelayUs) break;

                            ActorSnapshotMsg out = front.snap;
                            delayQueue.pop_front();

                            out.netId = NetId{assignedPlayerId, ActorKind::Arisen, 0};
                            out.tick = estServerTick;
                            out.actionStartTick = estServerTick;
                            out.position = applyLateralRightOffset(out.position, out.rotation, opts.lateralOffset);
                            sendState(transport, hostPeer, channel, out);

                            const double delayMs = static_cast<double>(heldUs) / 1000.0;
                            if (firstTapToReplayDelayMs < 0.0) firstTapToReplayDelayMs = delayMs;
                            if (minReplayDelayMs < 0.0 || delayMs < minReplayDelayMs) minReplayDelayMs = delayMs;
                            totalReplayDelayMs += delayMs;
                            ++mirroredSnapshotsSent;

                            hasReplayedPos = true;
                            lastReplayedPos = out.position;
                            lastReplayedActionId = out.activeActionId;
                            lastReplayedSnap = out;
                            lastHoldSnapMs = nowMs;
                        }
                    } else {
                        if (!hasReplayStart) {
                            hasReplayStart = true;
                            replayStartSteady = steadyNow;
                        }
                        const uint64_t replayElapsedMs = static_cast<uint64_t>(
                            std::max<int64_t>(0, std::chrono::duration_cast<std::chrono::milliseconds>(steadyNow - replayStartSteady).count()));
                        while (replayCursor < replayClip.actorFrames.size() &&
                               replayElapsedMs >= replayClip.actorFrames[replayCursor].tMs + opts.trailDelayMs) {
                            ActorSnapshotMsg out = replayClip.actorFrames[replayCursor].snap;
                            ++replayCursor;

                            out.netId = NetId{assignedPlayerId, ActorKind::Arisen, 0};
                            out.tick = estServerTick;
                            out.actionStartTick = estServerTick;
                            out.position = applyLateralRightOffset(out.position, out.rotation, opts.lateralOffset);
                            sendState(transport, hostPeer, channel, out);

                            const double delayMs = static_cast<double>(opts.trailDelayMs);
                            if (firstTapToReplayDelayMs < 0.0) firstTapToReplayDelayMs = delayMs;
                            if (minReplayDelayMs < 0.0 || delayMs < minReplayDelayMs) minReplayDelayMs = delayMs;
                            totalReplayDelayMs += delayMs;
                            ++mirroredSnapshotsSent;

                            hasReplayedPos = true;
                            lastReplayedPos = out.position;
                            lastReplayedActionId = out.activeActionId;
                            lastReplayedSnap = out;
                            lastHoldSnapMs = nowMs;
                        }
                        if (replayCursor >= replayClip.actorFrames.size() && hasReplayedPos && nowMs >= lastHoldSnapMs + 50) {
                            lastHoldSnapMs = nowMs;
                            ActorSnapshotMsg hold = lastReplayedSnap;
                            hold.netId = NetId{assignedPlayerId, ActorKind::Arisen, 0};
                            hold.tick = estServerTick;
                            hold.actionStartTick = estServerTick;
                            hold.velocity = Vec3{0.0f, 0.0f, 0.0f};
                            hold.locomotionState = 0u;
                            hold.activeActionId = 0u;
                            sendState(transport, hostPeer, channel, hold);
                        }
                    }

                    // Realistic combat hits: require --combat-mirror, distance <= 4.5 m to a received host enemy,
                    // AND active attack/action motion (activeActionId != 0 or P1 swinging).
                    if (opts.combatMirror && hasReplayedPos && nowMs >= lastHitAtMs + 1500) {
                        const bool p2Swinging = (lastReplayedActionId != 0);
                        const bool p1Swinging =
                            (p1LastActionId != 0) ||
                            (p1LastActionEventAtMs != 0 && nowMs <= p1LastActionEventAtMs + 600);
                        if (p2Swinging || p1Swinging) {
                            constexpr float kMaxHitDistanceM = 4.5f;
                            const float maxDistSq = kMaxHitDistanceM * kMaxHitDistanceM;
                            std::optional<EnemySnapshotMsg> nearestEnemy;
                            float bestDistSq = maxDistSq;
                            for (const auto& [eid, es] : remoteEnemies) {
                                (void)eid;
                                if ((es.flags & 1u) == 0u || es.hp <= 0.0f) continue;
                                const float dx = es.position.x - lastReplayedPos.x;
                                const float dy = es.position.y - lastReplayedPos.y;
                                const float dz = es.position.z - lastReplayedPos.z;
                                const float distSq = dx * dx + dy * dy + dz * dz;
                                if (distSq <= bestDistSq) {
                                    bestDistSq = distSq;
                                    nearestEnemy = es;
                                }
                            }
                            if (nearestEnemy.has_value()) {
                                const uint32_t skillId =
                                    (lastReplayedActionId != 0)
                                        ? lastReplayedActionId
                                        : (p1LastActionId != 0 ? p1LastActionId
                                                               : (p1LastActionEventId != 0 ? p1LastActionEventId : 10u));
                                HitIntentMsg hi{};
                                hi.attackEventId = nextAttackEventId++;
                                hi.attackerNetId = NetId{assignedPlayerId, ActorKind::Arisen, 0};
                                hi.targetNetId = nearestEnemy->enemyNetId;
                                hi.skillOrAttackId = skillId;
                                hi.hitZoneId = 1u;
                                hi.rawDamageEstimate = 25.0f;
                                hi.hitPoint = nearestEnemy->position;
                                sendEvent(transport, hostPeer, channel, hi, nowMs);
                                ++hitIntentsSent;
                                lastHitAtMs = nowMs;
                            }
                        }
                    }
                }
            }

            (void)session.tick(nowMs);
            maybeUpdateStatus(nowMs, false);

            if (!opts.recordClipFile.empty() && nowMs >= lastClipFlushMs + 2000) {
                const size_t totalRecorded = recordedClip.actorFrames.size() + recordedClip.enemyFrames.size();
                if (totalRecorded > lastFlushedFrameCount) {
                    lastClipFlushMs = nowMs;
                    lastFlushedFrameCount = totalRecorded;
                    (void)writeMirrorClipJson(opts.recordClipFile, recordedClip);
                }
            }

            for (const auto& d : channel.pumpOutbound(nowMs)) {
                (void)transport.send(hostPeer, d);
            }
            if (channel.needsAckFlush(nowMs)) {
                (void)transport.send(hostPeer, channel.packAckOnly());
            }
            if (nowMs >= lastResendTickMs + 25) {
                lastResendTickMs = nowMs;
                for (const auto& d : channel.collectResends(nowMs)) {
                    (void)transport.send(hostPeer, d);
                }
            }
            if (channel.isPeerDead()) {
                errors.push_back("Host link lost (max resends exceeded)");
                break;
            }

            transport.flush(nowMs);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }

        maybeUpdateStatus(UdpLoopbackTransport::steadyNowMs(), true);
        (void)startSteady;
    }
    transportPtr.reset();

    if (!opts.recordClipFile.empty()) {
        if (!writeMirrorClipJson(opts.recordClipFile, recordedClip)) {
            errors.push_back("Failed to write --record-clip file: " + opts.recordClipFile.string());
        }
    }

    const double avgReplayDelayMs =
        (mirroredSnapshotsSent > 0) ? (totalReplayDelayMs / static_cast<double>(mirroredSnapshotsSent)) : 0.0;

    if (!opts.resultFile.empty()) {
        const auto& layout = session.layout();
        std::ostringstream os;
        os << "{\n";
        os << "  \"playerId\": " << opts.playerId << ",\n";
        os << "  \"scenario\": \"mirror_trail\",\n";
        os << "  \"localConnectionNonce\": " << localNonce << ",\n";
        os << "  \"welcomeReceived\": " << (welcomeReceived ? "true" : "false") << ",\n";
        os << "  \"sessionId\": " << sessionId << ",\n";
        os << "  \"assignedPlayerId\": " << assignedPlayerId << ",\n";
        os << "  \"epoch\": " << session.epoch() << ",\n";
        os << "  \"activeHumanCount\": " << static_cast<uint32_t>(layout.activeHumanCount) << ",\n";
        os << "  \"slotRoles\": [";
        for (size_t i = 0; i < kMaxPartySize; ++i) {
            os << "\"" << slotRoleToString(layout.slots[i].role) << "\"";
            if (i + 1 < kMaxPartySize) os << ", ";
        }
        os << "],\n";
        os << "  \"reseatCommits\": " << reseatCommits << ",\n";
        os << "  \"trailDelayMs\": " << opts.trailDelayMs << ",\n";
        os << "  \"lateralOffset\": " << opts.lateralOffset << ",\n";
        os << "  \"combatMirror\": " << (opts.combatMirror ? "true" : "false") << ",\n";
        os << "  \"p1ProfileReceived\": " << (p1ProfileReceived ? "true" : "false") << ",\n";
        os << "  \"p1ProfileAppearanceBytes\": " << p1AppearanceBytes << ",\n";
        os << "  \"p1ProfileMagic\": \"" << jsonEscape(p1ProfileMagic) << "\",\n";
        os << "  \"p1DisplayName\": \"" << jsonEscape(p1DisplayName) << "\",\n";
        os << "  \"mirrorProfileSent\": " << (mirrorProfileSent ? "true" : "false") << ",\n";
        os << "  \"mirrorProfileRevision\": " << mirrorProfileRevision << ",\n";
        os << "  \"mirrorDisplayName\": \"" << jsonEscape(mirrorDisplayName) << "\",\n";
        os << "  \"snapshotsReceived\": " << snapshotsReceived << ",\n";
        os << "  \"p1SnapshotsTapped\": " << p1SnapshotsTapped << ",\n";
        os << "  \"mirroredSnapshotsSent\": " << mirroredSnapshotsSent << ",\n";
        os << "  \"snapshotsSent\": " << mirroredSnapshotsSent << ",\n";
        os << "  \"firstTapToReplayDelayMs\": " << firstTapToReplayDelayMs << ",\n";
        os << "  \"minReplayDelayMs\": " << minReplayDelayMs << ",\n";
        os << "  \"avgReplayDelayMs\": " << avgReplayDelayMs << ",\n";
        os << "  \"enemySnapshotsReceived\": " << enemySnapshotsReceived << ",\n";
        os << "  \"hitIntentsSent\": " << hitIntentsSent << ",\n";
        os << "  \"hasHostAnchorPos\": " << (hasHostAnchorPos ? "true" : "false") << ",\n";
        os << "  \"hostFirstPos\": [" << hostFirstPos.x << ", " << hostFirstPos.y << ", " << hostFirstPos.z << "],\n";
        os << "  \"hostLastPos\": [" << hostLastPos.x << ", " << hostLastPos.y << ", " << hostLastPos.z << "],\n";
        os << "  \"recordedClipFrames\": " << recordedClip.actorFrames.size() << ",\n";
        os << "  \"recordedEnemyFrames\": " << recordedClip.enemyFrames.size() << ",\n";
        os << "  \"packetsRetransmitted\": " << channel.packetsRetransmitted() << ",\n";
        os << "  \"errors\": [";
        for (size_t i = 0; i < errors.size(); ++i) {
            os << "\"" << jsonEscape(errors[i]) << "\"";
            if (i + 1 < errors.size()) os << ", ";
        }
        os << "]\n";
        os << "}\n";
        if (!writeAtomicTextFile(opts.resultFile, os.str())) {
            std::cerr << "mirror_trail guest failed to write result file: " << opts.resultFile.string() << "\n";
            return 1;
        }
    }
    return errors.empty() ? 0 : 1;
}

class ClipReplayHostAdapter final : public IGameAdapter {
public:
    ClipReplayHostAdapter(GameBuildId build, PlayerId localPlayerId, std::string name, std::string pawnName, MirrorClip clip)
        : build_(build),
          localPlayerId_(localPlayerId),
          name_(std::move(name)),
          pawnName_(std::move(pawnName)),
          clip_(std::move(clip)) {
        for (const auto& ef : clip_.enemyFrames) {
            latestEnemies_[ef.snap.enemyNetId] = ef.snap;
        }
    }

    void setElapsedMs(uint64_t elapsedMs) noexcept { elapsedMs_ = elapsedMs; }
    GameBuildId build() const override { return build_; }
    bool isBuildVerified() const override { return true; }
    bool atSafePoint() const override { return true; }

    ActorHandle spawnPuppet(const CharacterProfileMsg& desc, LocalEngineSlot seat) override {
        (void)desc;
        (void)seat;
        const ActorHandle h = nextHandle_++;
        activeHandles_.insert(h);
        return h;
    }

    void despawnPuppet(ActorHandle handle) override { activeHandles_.erase(handle); }
    void applyState(ActorHandle handle, const ActorStateSample& state) override {
        (void)handle;
        (void)state;
        ++snapshotsApplied_;
    }

    ActorStateSample sampleLocal(NetId id) override {
        ActorStateSample s{};
        if (id.kind == ActorKind::Enemy) {
            const auto it = latestEnemies_.find(id);
            if (it != latestEnemies_.end()) {
                s.position = it->second.position;
                s.hp = it->second.hp;
                s.maxHp = it->second.maxHp;
                s.flags = it->second.flags;
                s.fullBody = it->second.fullBody;
            }
            return s;
        }
        if (id.kind == ActorKind::Arisen && !clip_.actorFrames.empty()) {
            const RecordedActorFrame* chosen = &clip_.actorFrames.front();
            for (const auto& af : clip_.actorFrames) {
                if (af.tMs <= elapsedMs_) chosen = &af;
                else break;
            }
            const auto& src = chosen->snap;
            s.position = src.position;
            s.velocity = src.velocity;
            s.rotation = src.rotation;
            s.locomotionState = src.locomotionState;
            s.activeActionId = src.activeActionId;
            s.hp = src.hp;
            s.maxHp = src.maxHp;
            s.stamina = src.stamina;
            s.maxStamina = src.maxStamina;
            s.flags = src.flags;
            s.fullBody = src.fullBody;
            s.upperBody = src.upperBody;
            s.vocationId = src.vocationId;
            s.motionSeq = src.motionSeq;
            s.areaId = src.areaId;
            return s;
        }
        s.position = Vec3{45.0f, 0.0f, 50.0f};
        s.rotation = Quat{0.0f, 0.0f, 0.0f, 1.0f};
        s.hp = 1000.0f;
        s.maxHp = 1000.0f;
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

    CharacterProfileMsg captureLocalProfile(ActorKind kind) override {
        if (kind == ActorKind::Arisen && clip_.hasProfile) {
            CharacterProfileMsg p = clip_.profile;
            p.playerId = localPlayerId_;
            return p;
        }
        if (kind == ActorKind::MainPawn && clip_.hasPawnProfile) {
            CharacterProfileMsg p = clip_.pawnProfile;
            p.playerId = localPlayerId_;
            return p;
        }
        CharacterProfileMsg p{};
        p.playerId = localPlayerId_;
        p.kind = kind;
        p.displayName = (kind == ActorKind::Arisen) ? name_ : pawnName_;
        p.level = 30u;
        p.vocationId = 1u;
        p.revision = 1u;
        return p;
    }

    bool sampleHostEnemies(std::vector<EnemySnapshotMsg>& out) override {
        if (clip_.enemyFrames.empty()) return false;
        std::unordered_map<NetId, EnemySnapshotMsg, NetIdHash> current;
        for (const auto& ef : clip_.enemyFrames) {
            if (ef.tMs <= elapsedMs_ || !current.contains(ef.snap.enemyNetId)) {
                current[ef.snap.enemyNetId] = ef.snap;
            }
        }
        for (auto& [id, snap] : current) {
            (void)id;
            latestEnemies_[snap.enemyNetId] = snap;
            out.push_back(snap);
        }
        return !out.empty();
    }

    uint64_t snapshotsApplied() const noexcept { return snapshotsApplied_; }

private:
    GameBuildId build_{};
    PlayerId localPlayerId_{1};
    std::string name_;
    std::string pawnName_;
    MirrorClip clip_;
    uint64_t elapsedMs_{0};
    ActorHandle nextHandle_{100};
    std::unordered_set<ActorHandle> activeHandles_;
    std::unordered_map<NetId, EnemySnapshotMsg, NetIdHash> latestEnemies_;
    uint64_t snapshotsApplied_{0};
};

int runMirrorTrailHost(const BotOptions& opts) {
    if (opts.replayClipFile.empty()) {
        std::cerr << "--scenario mirror_trail --role host requires --replay-clip <path>\n";
        return 2;
    }
    MirrorClip clip{};
    std::string clipErr;
    if (!loadMirrorClipJson(opts.replayClipFile, clip, clipErr)) {
        std::cerr << "mirror_trail host failed to load --replay-clip: " << clipErr << "\n";
        return 1;
    }

    const PlayerId hostPlayerId = (opts.playerId != 0) ? opts.playerId : 1u;
    FaultProfile faults = opts.faults;
    faults.seed ^= static_cast<uint64_t>(opts.port) * 0x9E3779B97F4A7C15ULL;

    auto transportPtr = bindLoopbackTransportWithRetry(opts.port, faults);
    if (!transportPtr || !transportPtr->isValid()) {
        std::cerr << "mirror_trail host failed to bind UDP port " << opts.port << "\n";
        return 1;
    }
    UdpLoopbackTransport& transport = *transportPtr;
    const uint16_t boundPort = transport.boundPort();

    std::vector<std::string> errors;
    const uint32_t localNonce = makeProcessConnectionNonce(hostPlayerId);
    const GameBuildId verifiedBuild = makeVerifiedGameBuild(opts.game, errors);
    ClipReplayHostAdapter adapter(verifiedBuild, hostPlayerId, opts.name, opts.pawnName, std::move(clip));

    SessionRunnerConfig cfg{};
    cfg.isHost = true;
    cfg.build = verifiedBuild;
    cfg.requestedPlayerId = hostPlayerId;
    cfg.playerName = opts.name;
    cfg.pawnName = opts.pawnName;
    cfg.pawnVoiceTypeId = opts.pawnVoice;
    cfg.connectionNonce = localNonce;
    cfg.sessionCfg.hostSpeaksIn3P = false;
    cfg.sessionCfg.idleTimeoutMs = 20000;
    cfg.sessionCfg.reconnectHoldMs = 60000;
    cfg.tokenGenerator = [&errors]() -> uint64_t {
        const uint64_t tok = makeSecureReconnectToken(errors);
        return tok != 0 ? tok : 1ULL;
    };

    CoopSessionRunner runner(transport, adapter, cfg);
    CanonicalPartySnapshot baseline{};
    baseline.snapshotId = 1;
    baseline.arisenLevel = 30;
    baseline.mainPawnLevel = 29;

    const uint64_t startMs = UdpLoopbackTransport::steadyNowMs();
    if (!runner.start(startMs, true, baseline)) {
        errors.push_back("mirror_trail host CoopSessionRunner::start failed");
    }
    if (!writeReadyFile(opts.readyFile, boundPort, localNonce)) {
        errors.push_back("Failed to write ready file");
    }

    while (runner.isRunning()) {
        const uint64_t nowMs = UdpLoopbackTransport::steadyNowMs();
        const uint64_t elapsedMs = (nowMs >= startMs) ? (nowMs - startMs) : 0;
        adapter.setElapsedMs(elapsedMs);
        runner.tick(nowMs);
        transport.flush(nowMs);

        if (!opts.statusFile.empty()) {
            const SessionRunnerStatus st = runner.status();
            (void)writeStatusFile(opts.statusFile, st.epoch, st.activeHumanCount, false, false);
        }

        bool stopRequested = (elapsedMs >= opts.durationMs);
        if (!stopRequested && !opts.stopFile.empty()) {
            std::error_code ec;
            if (fs::exists(opts.stopFile, ec)) {
                stopRequested = true;
            }
        }
        if (stopRequested) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    if (runner.isRunning()) {
        runner.stop(UdpLoopbackTransport::steadyNowMs());
        const uint64_t drainDeadline = UdpLoopbackTransport::steadyNowMs() + 250;
        while (UdpLoopbackTransport::steadyNowMs() < drainDeadline) {
            transport.flush(UdpLoopbackTransport::steadyNowMs());
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    const SessionRunnerStatus finalCounters = runner.status();
    for (const auto& err : finalCounters.errors) {
        errors.push_back(err);
    }
    transportPtr.reset();

    if (!opts.resultFile.empty()) {
        std::ostringstream os;
        os << "{\n";
        os << "  \"scenario\": \"mirror_trail\",\n";
        os << "  \"role\": \"host\",\n";
        os << "  \"boundPort\": " << boundPort << ",\n";
        os << "  \"snapshotsSent\": " << finalCounters.snapshotsSent << ",\n";
        os << "  \"snapshotsReceived\": " << finalCounters.snapshotsReceived << ",\n";
        os << "  \"enemySnapshotsSent\": " << finalCounters.enemySnapshotsSent << ",\n";
        os << "  \"errors\": [";
        for (size_t i = 0; i < errors.size(); ++i) {
            os << "\"" << jsonEscape(errors[i]) << "\"";
            if (i + 1 < errors.size()) os << ", ";
        }
        os << "]\n";
        os << "}\n";
        if (!writeAtomicTextFile(opts.resultFile, os.str())) {
            std::cerr << "mirror_trail host failed to write result file\n";
            return 1;
        }
    }
    return errors.empty() ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    BotOptions opts{};

    auto needVal = [&](int& i, std::string_view flag, std::string& val) -> bool {
        if (i + 1 >= argc) {
            std::cerr << "Missing value for " << flag << "\n";
            return false;
        }
        val = argv[++i];
        return true;
    };

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        std::string val;
        if (arg == "--role") {
            if (!needVal(i, arg, val)) return 2;
            if (val == "host") opts.isHost = true;
            else if (val == "guest") opts.isHost = false;
            else {
                std::cerr << "Invalid --role: " << val << "\n";
                return 2;
            }
            opts.roleSet = true;
        } else if (arg == "--port") {
            if (!needVal(i, arg, val)) return 2;
            opts.port = static_cast<uint16_t>(std::stoul(val));
        } else if (arg == "--host-port") {
            if (!needVal(i, arg, val)) return 2;
            opts.hostPort = static_cast<uint16_t>(std::stoul(val));
        } else if (arg == "--player-id") {
            if (!needVal(i, arg, val)) return 2;
            opts.playerId = static_cast<PlayerId>(std::stoul(val));
        } else if (arg == "--name") {
            if (!needVal(i, arg, opts.name)) return 2;
        } else if (arg == "--pawn-name") {
            if (!needVal(i, arg, opts.pawnName)) return 2;
        } else if (arg == "--pawn-voice") {
            if (!needVal(i, arg, val)) return 2;
            opts.pawnVoice = static_cast<uint32_t>(std::stoul(val));
        } else if (arg == "--fault-loss") {
            if (!needVal(i, arg, val)) return 2;
            opts.faults.dropRate = std::stof(val);
        } else if (arg == "--fault-latency") {
            if (!needVal(i, arg, val)) return 2;
            opts.faults.baseLatencyMs = static_cast<uint32_t>(std::stoul(val));
        } else if (arg == "--fault-jitter") {
            if (!needVal(i, arg, val)) return 2;
            opts.faults.jitterMs = static_cast<uint32_t>(std::stoul(val));
        } else if (arg == "--fault-reorder") {
            if (!needVal(i, arg, val)) return 2;
            opts.faults.reorderRate = std::stof(val);
        } else if (arg == "--fault-dup") {
            if (!needVal(i, arg, val)) return 2;
            opts.faults.dupRate = std::stof(val);
        } else if (arg == "--game") {
            if (!needVal(i, arg, val)) return 2;
            if (val == "dd1") opts.game = GameId::DD1_DarkArisen;
            else if (val == "dd2") opts.game = GameId::DD2;
            else {
                std::cerr << "Invalid --game: " << val << "\n";
                return 2;
            }
        } else if (arg == "--scenario") {
            if (!needVal(i, arg, opts.scenario)) return 2;
            if (opts.scenario == "soak4p" || opts.scenario == "combat_loot_soak") {
                opts.expectedPlayers = 4;
            }
        } else if (arg == "--expected-players") {
            if (!needVal(i, arg, val)) return 2;
            opts.expectedPlayers = static_cast<uint32_t>(std::stoul(val));
        } else if (arg == "--sim-peers") {
            if (!needVal(i, arg, val)) return 2;
            opts.simPeers = static_cast<uint32_t>(std::stoul(val));
        } else if (arg == "--ready-file") {
            if (!needVal(i, arg, val)) return 2;
            opts.readyFile = fs::path(val);
        } else if (arg == "--result-file") {
            if (!needVal(i, arg, val)) return 2;
            opts.resultFile = fs::path(val);
        } else if (arg == "--token-out-file") {
            if (!needVal(i, arg, val)) return 2;
            opts.tokenOutFile = fs::path(val);
        } else if (arg == "--status-file") {
            if (!needVal(i, arg, val)) return 2;
            opts.statusFile = fs::path(val);
        } else if (arg == "--stop-file") {
            if (!needVal(i, arg, val)) return 2;
            opts.stopFile = fs::path(val);
        } else if (arg == "--reconnect-token") {
            if (!needVal(i, arg, val)) return 2;
            opts.reconnectToken = std::stoull(val, nullptr, 0);
        } else if (arg == "--expect-reconnect") {
            opts.expectReconnect = true;
        } else if (arg == "--crash-stay-alive") {
            opts.crashStayAlive = true;
        } else if (arg == "--leave-after-ms") {
            if (!needVal(i, arg, val)) return 2;
            opts.leaveAfterMs = static_cast<uint64_t>(std::stoull(val));
        } else if (arg == "--reconnect-after-ms") {
            if (!needVal(i, arg, val)) return 2;
            opts.reconnectAfterMs = static_cast<uint64_t>(std::stoull(val));
        } else if (arg == "--duration-ms") {
            if (!needVal(i, arg, val)) return 2;
            opts.durationMs = static_cast<uint64_t>(std::stoull(val));
        } else if (arg == "--trail-delay-ms") {
            if (!needVal(i, arg, val)) return 2;
            opts.trailDelayMs = static_cast<uint64_t>(std::stoull(val));
        } else if (arg == "--lateral-offset") {
            if (!needVal(i, arg, val)) return 2;
            opts.lateralOffset = std::stof(val);
        } else if (arg == "--record-clip") {
            if (!needVal(i, arg, val)) return 2;
            opts.recordClipFile = fs::path(val);
        } else if (arg == "--replay-clip") {
            if (!needVal(i, arg, val)) return 2;
            opts.replayClipFile = fs::path(val);
        } else if (arg == "--combat-mirror") {
            opts.combatMirror = true;
        } else {
            std::cerr << "Unknown option: " << arg << "\n";
            printUsage();
            return 2;
        }
    }

    if (!opts.roleSet) {
        printUsage();
        return 2;
    }

    if (opts.scenario == "combat_loot_soak") {
        return runCombatLootSoak(opts);
    }

    if (opts.scenario == "live_peer") {
        if (opts.isHost) {
            std::cerr << "--scenario live_peer only supports --role guest\n";
            return 2;
        }
        return runLivePeerGuest(opts);
    }

    if (opts.scenario == "friend_guest") {
        if (opts.isHost) {
            std::cerr << "--scenario friend_guest only supports --role guest\n";
            return 2;
        }
        return runFriendGuest(opts);
    }

    if (opts.scenario == "friend_host") {
        if (!opts.isHost) {
            std::cerr << "--scenario friend_host only supports --role host\n";
            return 2;
        }
        return runFriendHost(opts);
    }

    if (opts.scenario == "mirror_trail") {
        return opts.isHost ? runMirrorTrailHost(opts) : runMirrorTrailGuest(opts);
    }

    return opts.isHost ? runHost(opts) : runGuest(opts);
}
