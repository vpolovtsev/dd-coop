#include "ddcoop/game_adapter.hpp"
#include "ddcoop/platform/steam_messages.hpp"
#include "ddcoop/session_runner.hpp"
#include "messages_abi.hpp"
#include "mock_steam.hpp"

#include <cstring>
#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mock {
using namespace ddcoop::platform;
using Backend = SteamMessagesTransport::Backend;

struct Network {
    int relay = 100;
    int auth = 100;
    int sendResult = 1;
    bool readFailure{};
    bool pending{};
    int inits{}, probes{}, accepts{}, closes{}, sends{}, releases{};
    PeerId lastClosed{};
    std::deque<MessagePrefix> incoming;
} network;

constexpr Identity id(PeerId peer) { return {16, 8, peer, {}}; }

void setup() {
    reset();
    network = Network{};
    auto accessor = []() -> void* { return &network; };
    steam.add("SteamAPI_SteamNetworkingMessages_SteamAPI_v002", accessor);
    steam.add("SteamAPI_SteamNetworkingSockets_SteamAPI_v012", accessor);
    steam.add("SteamAPI_SteamNetworkingUtils_SteamAPI_v004", accessor);
    steam.add("SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess", [](void* p) {
        CHECK(p == &network);
        ++network.inits;
    });
    steam.add("SteamAPI_ISteamNetworkingUtils_GetRelayNetworkStatus", [](void*, void*) {
        CHECK(network.inits == 1);
        ++network.probes;
        return network.relay;
    });
    steam.add("SteamAPI_ISteamNetworkingSockets_GetAuthenticationStatus", [](void*, void*) {
        return network.auth;
    });
    steam.add("SteamAPI_ISteamNetworkingMessages_SendMessageToUser",
        [](void*, const Identity* remote, const void* payload, uint32_t size, int flags, int ch) {
            CHECK(remote->peer() == buddy || remote->peer() == guest);
            CHECK(flags == 1 && ch == channel && size == bytes.size());
            CHECK(!std::memcmp(payload, bytes.data(), size));
            ++network.sends;
            return network.sendResult;
        });
    steam.add("SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel",
        [](void*, int ch, MessagePrefix** out, int capacity) {
            CHECK(ch == channel && capacity == 1);
            if (network.readFailure) return -1;
            if (network.incoming.empty()) return 0;
            *out = &network.incoming.front();
            return 1;
        });
    steam.add("SteamAPI_SteamNetworkingMessage_t_Release", [](MessagePrefix* message) {
        CHECK(message == &network.incoming.front());
        network.incoming.pop_front();
        ++network.releases;
    });
    steam.add("SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser", [](void*, const Identity* remote) {
        CHECK(remote->peer() == buddy);
        ++network.accepts;
        return network.pending;
    });
    steam.add("SteamAPI_ISteamNetworkingMessages_CloseSessionWithUser", [](void*, const Identity* remote) {
        CHECK(remote->peer() == buddy || remote->peer() == guest);
        network.lastClosed = remote->peer();
        ++network.closes;
        return true;
    });
    steam.add("SteamAPI_ISteamNetworkingMessages_GetSessionConnectionInfo",
        [](void*, const Identity* remote, void*, RealTimeStatus* status) {
            CHECK(remote->peer() == buddy || remote->peer() == guest);
            status->ping = 48;
            status->quality = 0.75f;
            return 3;
        });
}

void enter(SteamMessagesLobby& lobby, const char* backend = "messages") {
    steam.metadata["net_backend"] = backend;
    CHECK(lobby.joinLobby(room));
    steam.deliver(LobbyEnter{room, 0, false, 1});
    std::vector<LobbyEvent> events;
    CHECK(lobby.pollEvents(events) == 1 && lobby.isInLobby());
}

void create(SteamMessagesLobby& lobby, const char* expectedBackend) {
    CHECK(lobby.createLobby(4, "v2"));
    steam.deliver(LobbyCreated{1, room});
    std::vector<LobbyEvent> events;
    CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::Created);
    CHECK(lobby.isHost() && steam.metadata.at("version") == "v2");
    CHECK(steam.metadata.at("net_backend") == expectedBackend);
}

void pinnedBackend() {
    setup();
    network.relay = -102;
    SteamMessagesLobby lobby(steam.module());
    SteamMessagesTransport net(lobby);
    net.poll({});
    CHECK(!network.probes && net.fallbackReason() == FallbackReason::None);
    network.relay = 100;
    create(lobby, "messages");
    CHECK(network.probes == 1 && !net.isRelayDegraded() && net.lastRelayStatus() == 100);
    CHECK(!lobby.setMetadata("net_backend", "legacy"));
    CHECK(net.send(buddy, bytes));
    network.relay = -100;
    network.sendResult = 2;
    CHECK(!net.send(buddy, bytes) && net.isRelayDegraded() && net.lastRelayStatus() == -100);
    CHECK(net.stats(buddy).connected && !network.closes && !steam.sends);
    CHECK(net.backend() == Backend::Messages && net.fallbackReason() == FallbackReason::None);
    CHECK(lobby.getMetadata("net_backend") == "messages");
    network.sendResult = 1;
    CHECK(net.send(buddy, bytes) && network.sends == 3);
    std::vector<LobbyEvent> events;
    lobby.leaveLobby();
    CHECK(lobby.pollEvents(events) == 1 && !net.isRelayDegraded() && !net.lastRelayStatus());

    create(lobby, "legacy");
    CHECK(net.backend() == Backend::LegacyP2P && net.fallbackReason() == FallbackReason::RelayUnavailable);
    network.relay = 100;
    CHECK(net.send(buddy, bytes) && steam.sends == 1 && network.sends == 3);
    lobby.leaveLobby();
    CHECK(lobby.pollEvents(events) == 1 && net.fallbackReason() == FallbackReason::None);

    steam.roster = {buddy, me};
    enter(lobby, "legacy");
    CHECK(!lobby.isHost() && net.backend() == Backend::LegacyP2P);
    CHECK(net.fallbackReason() == FallbackReason::None && net.send(buddy, bytes) && steam.sends == 2);
    steam.metadata["net_backend"] = "messages";
    steam.emit(LobbyDataUpdate{room, room, 1});
    CHECK(lobby.pollEvents(events) == 1 && net.backend() == Backend::LegacyP2P);
    lobby.leaveLobby();
    CHECK(lobby.pollEvents(events) == 1);

    network.relay = -102;
    enter(lobby);
    CHECK(net.backend() == Backend::Messages && net.isRelayDegraded() && net.lastRelayStatus() == -102);
    CHECK(net.fallbackReason() == FallbackReason::None && net.send(buddy, bytes) && network.sends == 4);
}

void backendMetadataFailure() {
    setup();
    steam.add("SteamAPI_ISteamMatchmaking_SetLobbyData",
        [](void*, uint64_t, const char* key, const char*) { return std::string_view(key) != "net_backend"; });
    SteamMessagesLobby lobby(steam.module());
    CHECK(lobby.createLobby(4, "v2"));
    steam.deliver(LobbyCreated{1, room});
    std::vector<LobbyEvent> events;
    CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::JoinFailed);
    CHECK(!lobby.isInLobby() && steam.leaves == 1);
    steam.metadata["net_backend"] = "unknown";
    CHECK(lobby.joinLobby(room));
    steam.deliver(LobbyEnter{room, 0, false, 1});
    CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::JoinFailed);
    CHECK(!lobby.isInLobby() && steam.leaves == 2);
}

void messagesShutdown() {
    setup();
    SteamMessagesLobby lobby(steam.module());
    SteamMessagesTransport net(lobby);
    enter(lobby);
    CHECK(net.send(buddy, bytes));
    network.relay = -102; // A worker must not probe.
    std::thread worker([&] {
        CHECK(net.backend() == Backend::Unavailable);
        CHECK(!net.isRelayDegraded() && !net.lastRelayStatus());
        checkInactive(lobby, net);
    });
    worker.join();
    CHECK(net.backend() == Backend::Messages && network.sends == 1 && !network.closes);
    lobby.shutdown();
    CHECK(net.backend() == Backend::Unavailable && steam.callbacks.empty() && steam.leaves == 1);
    CHECK(network.closes == 1 && !steam.closes);
    checkInactive(lobby, net);
    CHECK(network.closes == 1 && steam.leaves == 1);
}

void primary() {
    setup();
    network.relay = -10; // retrying
    network.auth = 2;    // waiting
    SteamMessagesLobby lobby(steam.module());
    SteamMessagesTransport net(lobby);
    CHECK(net.backend() == Backend::Messages && network.inits == 1);
    enter(lobby);
    net.accept(buddy);
    CHECK(net.backend() == Backend::Messages && !steam.accepts);
    network.pending = true;
    steam.emit(MessagesRequest{id(stranger)});
    steam.emit(MessagesRequest{id(buddy)});
    steam.emit(MessagesFailure{id(stranger), {}});
    steam.emit(P2PSessionRequest{stranger});
    CHECK(network.accepts == 1);
    network.incoming = {{bytes.data(), 2, 0, id(stranger)}, {bytes.data(), 2, 0, {1, 8, buddy, {}}},
                        {bytes.data(), 1201, 0, id(buddy)}, {nullptr, 2, 0, id(buddy)},
                        {bytes.data(), 2, 0, id(buddy)}};
    std::array<Datagram, 2> out{};
    CHECK(net.poll(out) == 1 && out[0].peer == buddy && out[0].payload.at(1) == bytes[1]);
    CHECK(network.releases == 5 && network.incoming.empty() && network.accepts == 2);
    CHECK(!net.send(stranger, bytes) && net.send(buddy, bytes));
    CHECK(network.sends == 1 && !steam.sends && net.backend() == Backend::Messages);
    const auto stats = net.stats(buddy);
    CHECK(stats.connected && stats.rttMs == 48 && stats.lossRatio == 0.25f);
    CHECK(stats.packetsReceived == 1 && stats.bytesReceived == 2 && stats.packetsDropped == 2);
    network.sendResult = 25;
    CHECK(!net.send(buddy, bytes) && net.backend() == Backend::Messages);
    network.sendResult = 2;
    CHECK(!net.send(buddy, bytes) && net.backend() == Backend::Messages);
    CHECK(!network.closes && !steam.sends && network.sends == 3);
    CHECK(net.fallbackReason() == FallbackReason::None && !net.sessionFailureCount(buddy));
    CHECK(!net.sessionFailureCount(stranger) && net.stats(buddy).packetsDropped == 4);
}

void messagesPeerFailure() {
    setup();
    steam.roster = {me, buddy, guest};
    SteamMessagesLobby lobby(steam.module());
    SteamMessagesTransport net(lobby);
    enter(lobby);
    CHECK(net.send(buddy, bytes) && net.send(guest, bytes));
    steam.emit(MessagesFailure{id(guest), {}});
    CHECK(!network.closes && !net.sessionFailureCount(guest));
    net.poll({});
    CHECK(network.closes == 1 && network.lastClosed == guest && !steam.closes);
    CHECK(net.backend() == Backend::Messages && net.fallbackReason() == FallbackReason::None);
    CHECK(!net.stats(guest).connected && net.sessionFailureCount(guest) == 1);
    CHECK(net.stats(buddy).connected && !net.sessionFailureCount(buddy));
    CHECK(net.send(buddy, bytes) && network.sends == 3 && !steam.sends);
    network.incoming.push_back({bytes.data(), 2, 0, id(buddy)});
    std::array<Datagram, 1> out{};
    CHECK(net.poll(out) == 1 && out[0].peer == buddy && network.releases == 1);
    CHECK(net.send(guest, bytes));
    steam.emit(MessagesFailure{id(guest), {}});
    net.poll({});
    CHECK(net.sessionFailureCount(guest) == 2 && network.closes == 2 && network.lastClosed == guest);
    CHECK(net.stats(buddy).connected && net.backend() == Backend::Messages);

    network.relay = -102;
    net.poll({});
    CHECK(network.closes == 2 && network.lastClosed == guest && net.stats(buddy).connected);
    CHECK(net.backend() == Backend::Messages && net.fallbackReason() == FallbackReason::None);
    CHECK(net.isRelayDegraded() && net.lastRelayStatus() == -102);
    network.relay = 100;
    steam.emit(P2PSessionConnectFail{buddy, 4}); // Ignore failures from the other backend.
    net.poll({});
    CHECK(!net.isRelayDegraded() && net.lastRelayStatus() == 100);
    CHECK(net.send(buddy, bytes) && network.sends == 5 && !steam.sends && !steam.closes);
    CHECK(net.sessionFailureCount(guest) == 2 && !net.sessionFailureCount(buddy));
    std::thread([&] {
        CHECK(!net.sessionFailureCount(guest) && net.fallbackReason() == FallbackReason::None);
    }).join();
    lobby.leaveLobby();
    CHECK(!net.sessionFailureCount(guest) && net.fallbackReason() == FallbackReason::None);
    net.shutdown();
    CHECK(net.fallbackReason() == FallbackReason::None);
}

void lateJoinRetries() {
    std::vector<LobbyEvent> events;
    setup();
    {
        SteamMessagesLobby lobby(steam.module());
        retryWithLateJoin(lobby, room);
        CHECK(!steam.leaves);
        steam.deliver(LobbyEnter{room, 0, false, 2});
        CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::JoinFailed);
        CHECK(!lobby.isInLobby() && steam.leaves == 1 && steam.lastLeft == room);
    }
    CHECK(steam.leaves == 1);

    setup();
    {
        steam.metadata["net_backend"] = "messages";
        SteamMessagesLobby lobby(steam.module());
        retryWithLateJoin(lobby, room);
        CHECK(!steam.leaves);
        steam.deliver(LobbyEnter{room, 0, false, 1});
        CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::Joined);
        CHECK(lobby.lobbyId() == room && !steam.leaves);
    }
    CHECK(steam.leaves == 1 && steam.lastLeft == room);

    setup();
    {
        steam.metadata["net_backend"] = "messages";
        SteamMessagesLobby lobby(steam.module());
        retryWithLateJoin(lobby, room + 1);
        CHECK(steam.leaves == 1 && steam.lastLeft == room);
        steam.deliver(LobbyEnter{room + 1, 0, false, 1});
        CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::Joined);
        CHECK(lobby.lobbyId() == room + 1 && steam.leaves == 1);
    }
    CHECK(steam.leaves == 2 && steam.lastLeft == room + 1);
}

void messagesHostDeparture() {
    setup();
    steam.roster = {guest, me, buddy};
    SteamMessagesLobby lobby(steam.module());
    SteamMessagesTransport net(lobby);
    enter(lobby);
    CHECK(lobby.hostPeerId() == guest && net.send(guest, bytes) && net.send(buddy, bytes));
    steam.roster = {me, buddy};
    steam.emit(LobbyChatUpdate{room, guest, guest, 4});
    std::vector<LobbyEvent> events;
    CHECK(lobby.pollEvents(events) == 1 && events.front().type == LobbyEventType::MemberLeft);
    CHECK(events.front().peer == guest && lobby.hostPeerId() == guest && !lobby.isHost());
    CHECK(lobby.isInLobby() && !steam.leaves && network.closes == 1 && network.lastClosed == guest);
    CHECK(net.send(buddy, bytes) && net.backend() == Backend::Messages);
    lobby.shutdown();
    CHECK(!lobby.hostPeerId() && network.closes == 2 && steam.leaves == 1);
}

void fallbackTests() {
    reset();
    {
        SteamMessagesLobby lobby(steam.module());
        SteamMessagesTransport net(lobby);
        CHECK(net.fallbackReason() == FallbackReason::None);
        create(lobby, "legacy");
        CHECK(net.backend() == Backend::LegacyP2P && net.fallbackReason() == FallbackReason::InterfaceUnavailable);
    }
    reset();
    steam.appId = 480;
    {
        SteamMessagesLobby lobby(steam.module());
        SteamMessagesTransport net(lobby);
        CHECK(!lobby.isValid() && net.backend() == Backend::Unavailable && steam.callbacks.empty());
    }
    setup();
    network.auth = -101;
    {
        SteamMessagesLobby lobby(steam.module());
        SteamMessagesTransport net(lobby);
        create(lobby, "legacy");
        CHECK(net.backend() == Backend::LegacyP2P && net.fallbackReason() == FallbackReason::AuthenticationUnavailable);
    }
    setup();
    {
        SteamMessagesLobby lobby(steam.module());
        SteamMessagesTransport net(lobby);
        network.relay = -102;
        net.poll({});
        CHECK(net.backend() == Backend::Messages && !network.probes);
        create(lobby, "legacy");
        CHECK(net.backend() == Backend::LegacyP2P && network.probes == 1);
    }
    setup();
    {
        SteamMessagesLobby lobby(steam.module());
        SteamMessagesTransport net(lobby);
        enter(lobby);
        network.readFailure = true;
        steam.packets.emplace_back(buddy, 3);
        std::array<Datagram, 1> out{};
        CHECK(!net.poll(out) && net.backend() == Backend::Messages && steam.packets.size() == 1);
        CHECK(net.fallbackReason() == FallbackReason::None);
    }
    setup();
    {
        SteamMessagesLobby lobby(steam.module());
        SteamMessagesTransport net(lobby);
        enter(lobby);
        steam.emit(P2PSessionRequest{buddy});
        net.poll({});
        CHECK(net.backend() == Backend::Messages && !steam.accepts && !network.closes);
    }
    setup();
    steam.appId = 480;
    {
        SteamMessagesLobby lobby(steam.module());
        SteamMessagesTransport net(lobby);
        enter(lobby);
        network.sendResult = 2;
        CHECK(!net.send(buddy, bytes) && !steam.sends && net.backend() == Backend::Messages);
    }
    CHECK(steam.callbacks.empty());
}

struct DualMsgItem {
    MessagePrefix prefix{};
    std::vector<std::byte> payload;
};

struct DualMessagesPeer {
    PeerId localId{};
    std::unordered_map<int, CCallbackBase*> callbacks;
    CCallbackBase* callResult{};
    SteamAPICall_t callToken{};
    std::deque<DualMsgItem> incomingMessages;
    std::deque<std::pair<PeerId, std::vector<std::byte>>> incomingP2P;
    std::unordered_set<PeerId> connected;

    template<class T>
    void deliver(T data) {
        CHECK(callResult && callResult->m_iCallback == T::id);
        CHECK(callResult->GetCallbackSizeBytes() == sizeof(T));
        using Run = void(__thiscall*)(CCallbackBase*, void*, bool, uint64_t);
        slot<Run>(callResult, 0)(callResult, &data, false, callToken);
        callResult = nullptr;
        callToken = 0;
    }

    template<class T>
    void emit(T data) const {
        auto* cb = callbacks.at(T::id);
        CHECK(slot<int(__thiscall*)(CCallbackBase*)>(cb, 2)(cb) == sizeof(T));
        slot<void(__thiscall*)(CCallbackBase*, void*)>(cb, 1)(cb, &data);
    }
};

struct DualMessagesNet {
    DualMessagesPeer host{me};
    DualMessagesPeer guest{buddy};
    DualMessagesPeer* activeBind{};
    std::unordered_map<SteamAPICall_t, DualMessagesPeer*> callOwners;
    SteamAPICall_t nextToken{0x6600000000000001ULL};
    std::unordered_map<std::string, std::string> metadata;
    std::vector<PeerId> roster;
    std::unordered_map<std::string, Proc> exports;

    DualMessagesPeer* findPeer(PeerId id) {
        if (id == host.localId) return &host;
        if (id == guest.localId) return &guest;
        return nullptr;
    }

    Module module() {
        return {this, [](void* p, const char* name) -> Proc {
            const auto& ex = static_cast<DualMessagesNet*>(p)->exports;
            const auto it = ex.find(name);
            return it == ex.end() ? nullptr : it->second;
        }};
    }
};

inline DualMessagesNet* g_dualMessagesNet = nullptr;

void testSessionRunnerOverSteamMessages() {
    using namespace ddcoop;
    using namespace ddcoop::platform;

    class InlineMockAdapter final : public IGameAdapter {
    public:
        explicit InlineMockAdapter(PlayerId id) : id_(id) {}
        GameBuildId build() const override { return {GameId::DD2, {}, 1}; }
        bool isBuildVerified() const override { return true; }
        bool atSafePoint() const override { return true; }
        ActorHandle spawnPuppet(const CharacterProfileMsg&, LocalEngineSlot) override { return nextHandle_++; }
        void despawnPuppet(ActorHandle) override {}
        void applyState(ActorHandle, const ActorStateSample&) override {}
        ActorStateSample sampleLocal(NetId id) override {
            ActorStateSample s{};
            s.position = Vec3{static_cast<float>(id.ownerPlayerId) * 5.0f, 0.0f, 2.0f};
            s.rotation = Quat{0.0f, 0.0f, 0.0f, 1.0f};
            s.hp = 500.0f;
            s.maxHp = 500.0f;
            s.flags = 1u;
            return s;
        }
        bool parkMainPawn(bool) override { return true; }
        bool playVoice(ActorHandle, const VoiceGrantMsg& grant) override {
            playedVoices.push_back(grant);
            return true;
        }
        bool applyLocalRewards(const LocalRewardGrant&) override { return true; }
        bool spawnInstancedLoot(const InstancedLootRoll&) override { return true; }
        bool applyQuestAdvance(const QuestSyncEventMsg&) override { return true; }
        bool setSaveMode(SaveMode) override { return true; }
        bool setRiftUploadsBlocked(bool) override { return true; }

        PlayerId id_{1};
        ActorHandle nextHandle_{100};
        std::vector<VoiceGrantMsg> playedVoices;
    };

    DualMessagesNet net;
    g_dualMessagesNet = &net;

    auto addExport = [&](const char* name, auto fn) {
        net.exports[name] = std::bit_cast<Proc>(+fn);
    };
    auto getter = [](void* client, int user, int pipe, const char*) -> void* {
        CHECK(user == 7 && pipe == 8);
        return client;
    };

    addExport("SteamInternal_CreateInterface", [](const char* name) -> void* {
        CHECK(std::string_view(name) == "SteamClient020");
        return g_dualMessagesNet->activeBind;
    });
    addExport("SteamAPI_GetHSteamUser", []() { return 7; });
    addExport("SteamAPI_GetHSteamPipe", []() { return 8; });
    addExport("SteamAPI_ISteamClient_GetISteamUser", getter);
    addExport("SteamAPI_ISteamClient_GetISteamFriends", getter);
    addExport("SteamAPI_ISteamClient_GetISteamMatchmaking", getter);
    addExport("SteamAPI_ISteamClient_GetISteamNetworking", getter);
    addExport("SteamAPI_ISteamClient_GetISteamUtils", [](void* client, int pipe, const char*) -> void* {
        CHECK(pipe == 8);
        return client;
    });
    addExport("SteamAPI_ISteamUser_GetSteamID", [](void* account) {
        return static_cast<DualMessagesPeer*>(account)->localId;
    });
    addExport("SteamAPI_ISteamUtils_GetAppID", [](void*) -> uint32_t { return 2054970u; });
    addExport("SteamAPI_RegisterCallback", [](CCallbackBase* cb, int id) {
        cb->m_iCallback = id;
        cb->m_nCallbackFlags = 1;
        CHECK(g_dualMessagesNet->activeBind->callbacks.emplace(id, cb).second);
    });
    addExport("SteamAPI_UnregisterCallback", [](CCallbackBase* cb) {
        for (auto* peer : {&g_dualMessagesNet->host, &g_dualMessagesNet->guest}) {
            auto it = peer->callbacks.find(cb->m_iCallback);
            if (it != peer->callbacks.end() && it->second == cb) {
                peer->callbacks.erase(it);
                cb->m_nCallbackFlags = 0;
                return;
            }
        }
        CHECK(false);
    });
    addExport("SteamAPI_RegisterCallResult", [](CCallbackBase* cb, uint64_t token) {
        auto* owner = g_dualMessagesNet->callOwners.at(token);
        owner->callResult = cb;
        owner->callToken = token;
    });
    addExport("SteamAPI_UnregisterCallResult", [](CCallbackBase* cb, uint64_t token) {
        auto* owner = g_dualMessagesNet->callOwners.at(token);
        if (owner->callResult == cb) {
            owner->callResult = nullptr;
            owner->callToken = 0;
        }
    });
    addExport("SteamAPI_ISteamMatchmaking_CreateLobby", [](void* mm, int, int) {
        const auto tok = ++g_dualMessagesNet->nextToken;
        g_dualMessagesNet->callOwners[tok] = static_cast<DualMessagesPeer*>(mm);
        return tok;
    });
    addExport("SteamAPI_ISteamMatchmaking_JoinLobby", [](void* mm, uint64_t) {
        const auto tok = ++g_dualMessagesNet->nextToken;
        g_dualMessagesNet->callOwners[tok] = static_cast<DualMessagesPeer*>(mm);
        return tok;
    });
    addExport("SteamAPI_ISteamMatchmaking_LeaveLobby", [](void*, uint64_t) {});
    addExport("SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialog", [](void*, uint64_t) {});
    addExport("SteamAPI_ISteamMatchmaking_SetLobbyData",
        [](void*, uint64_t, const char* key, const char* value) {
            g_dualMessagesNet->metadata[key] = value;
            return true;
        });
    addExport("SteamAPI_ISteamMatchmaking_GetLobbyData", [](void*, uint64_t, const char* key) {
        const auto it = g_dualMessagesNet->metadata.find(key);
        return it == g_dualMessagesNet->metadata.end() ? "" : it->second.c_str();
    });
    addExport("SteamAPI_ISteamMatchmaking_GetNumLobbyMembers", [](void*, uint64_t) {
        return static_cast<int>(g_dualMessagesNet->roster.size());
    });
    addExport("SteamAPI_ISteamMatchmaking_GetLobbyMemberByIndex", [](void*, uint64_t, int index) {
        return g_dualMessagesNet->roster.at(static_cast<size_t>(index));
    });
    addExport("SteamAPI_ISteamMatchmaking_GetLobbyOwner", [](void*, uint64_t) {
        return g_dualMessagesNet->roster.empty() ? PeerId{} : g_dualMessagesNet->roster.front();
    });
    addExport("SteamAPI_ISteamNetworking_SendP2PPacket",
        [](void* p, PeerId peer, const void* ptr, uint32_t size, int, int) {
            auto* sender = static_cast<DualMessagesPeer*>(p);
            auto* target = g_dualMessagesNet->findPeer(peer);
            if (!target || !ptr || size == 0) return false;
            const auto* raw = static_cast<const std::byte*>(ptr);
            target->incomingP2P.emplace_back(sender->localId, std::vector<std::byte>(raw, raw + size));
            return true;
        });
    addExport("SteamAPI_ISteamNetworking_ReadP2PPacket",
        [](void* p, void* dest, uint32_t cap, uint32_t* size, PeerId* peer, int) {
            auto* self = static_cast<DualMessagesPeer*>(p);
            if (self->incomingP2P.empty()) return false;
            auto [from, payload] = std::move(self->incomingP2P.front());
            self->incomingP2P.pop_front();
            *peer = from;
            *size = static_cast<uint32_t>(std::min<size_t>(payload.size(), cap));
            std::memcpy(dest, payload.data(), *size);
            return true;
        });
    addExport("SteamAPI_ISteamNetworking_AcceptP2PSessionWithUser", [](void* p, PeerId peer) {
        static_cast<DualMessagesPeer*>(p)->connected.insert(peer);
        return true;
    });
    addExport("SteamAPI_ISteamNetworking_CloseP2PSessionWithUser", [](void* p, PeerId peer) {
        static_cast<DualMessagesPeer*>(p)->connected.erase(peer);
        return true;
    });
    addExport("SteamAPI_ISteamNetworking_GetP2PSessionState", [](void* p, PeerId peer, P2PState* state) {
        state->active = static_cast<DualMessagesPeer*>(p)->connected.contains(peer);
        state->error = 0;
        return true;
    });

    auto bindAccessor = []() -> void* { return g_dualMessagesNet->activeBind; };
    addExport("SteamAPI_SteamNetworkingMessages_SteamAPI_v002", bindAccessor);
    addExport("SteamAPI_SteamNetworkingSockets_SteamAPI_v012", bindAccessor);
    addExport("SteamAPI_SteamNetworkingUtils_SteamAPI_v004", bindAccessor);
    addExport("SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess", [](void*) {});
    addExport("SteamAPI_ISteamNetworkingUtils_GetRelayNetworkStatus", [](void*, void*) { return 100; });
    addExport("SteamAPI_ISteamNetworkingSockets_GetAuthenticationStatus", [](void*, void*) { return 100; });
    addExport("SteamAPI_ISteamNetworkingMessages_SendMessageToUser",
        [](void* p, const Identity* remote, const void* payload, uint32_t size, int, int ch) {
            CHECK(ch == channel);
            auto* sender = static_cast<DualMessagesPeer*>(p);
            auto* target = g_dualMessagesNet->findPeer(remote->peer());
            if (!target || !payload || size == 0) return 0;
            const auto* raw = static_cast<const std::byte*>(payload);
            target->incomingMessages.emplace_back();
            auto& item = target->incomingMessages.back();
            item.payload.assign(raw, raw + size);
            item.prefix.bytes = item.payload.data();
            item.prefix.size = static_cast<int>(item.payload.size());
            item.prefix.remote = id(sender->localId);
            return 1;
        });
    addExport("SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel",
        [](void* p, int ch, MessagePrefix** out, int capacity) {
            CHECK(ch == channel && capacity >= 1);
            auto* self = static_cast<DualMessagesPeer*>(p);
            if (self->incomingMessages.empty()) return 0;
            *out = &self->incomingMessages.front().prefix;
            return 1;
        });
    addExport("SteamAPI_SteamNetworkingMessage_t_Release", [](MessagePrefix* message) {
        for (auto* peer : {&g_dualMessagesNet->host, &g_dualMessagesNet->guest}) {
            if (!peer->incomingMessages.empty() && &peer->incomingMessages.front().prefix == message) {
                peer->incomingMessages.pop_front();
                return;
            }
        }
        CHECK(false);
    });
    addExport("SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser", [](void* p, const Identity* remote) {
        static_cast<DualMessagesPeer*>(p)->connected.insert(remote->peer());
        return true;
    });
    addExport("SteamAPI_ISteamNetworkingMessages_CloseSessionWithUser", [](void* p, const Identity* remote) {
        static_cast<DualMessagesPeer*>(p)->connected.erase(remote->peer());
        return true;
    });
    addExport("SteamAPI_ISteamNetworkingMessages_GetSessionConnectionInfo",
        [](void* p, const Identity* remote, void*, RealTimeStatus* status) {
            status->ping = 12;
            status->quality = 1.0f;
            return static_cast<DualMessagesPeer*>(p)->connected.contains(remote->peer()) ? 3 : 0;
        });

    net.activeBind = &net.host;
    SteamMessagesLobby hostLobby(net.module());
    SteamMessagesTransport hostTransport(hostLobby);

    net.activeBind = &net.guest;
    SteamMessagesLobby guestLobby(net.module());
    SteamMessagesTransport guestTransport(guestLobby);
    net.activeBind = nullptr;

    CHECK(hostLobby.isValid() && hostTransport.isValid());
    CHECK(guestLobby.isValid() && guestTransport.isValid());
    CHECK(hostTransport.backend() == Backend::Messages || hostTransport.backend() == Backend::LegacyP2P);
    CHECK(guestTransport.backend() == Backend::Messages || guestTransport.backend() == Backend::LegacyP2P);

    net.roster = {me};
    CHECK(hostLobby.createLobby(4, "dd-coop-2"));
    net.host.deliver(LobbyCreated{1, room});
    std::vector<LobbyEvent> hostEvents;
    CHECK(hostLobby.pollEvents(hostEvents) == 1);
    CHECK(hostEvents.back().type == LobbyEventType::Created);
    CHECK(hostTransport.backend() == Backend::Messages || hostTransport.backend() == Backend::LegacyP2P);

    CHECK(guestLobby.joinLobby(room));
    net.roster = {me, buddy};
    net.guest.deliver(LobbyEnter{room, 0, false, 1});
    std::vector<LobbyEvent> guestEvents;
    CHECK(guestLobby.pollEvents(guestEvents) == 1);
    CHECK(guestEvents.back().type == LobbyEventType::Joined);
    CHECK(guestTransport.backend() == Backend::Messages || guestTransport.backend() == Backend::LegacyP2P);

    net.host.emit(LobbyChatUpdate{room, buddy, buddy, 1});
    CHECK(hostLobby.pollEvents(hostEvents) == 1);
    CHECK(hostEvents.back().type == LobbyEventType::MemberJoined);
    hostTransport.accept(hostEvents.back().peer);

    {
        InlineMockAdapter hostAdapter(1u);
        InlineMockAdapter guestAdapter(2u);

        SessionRunnerConfig hostCfg{};
        hostCfg.isHost = true;
        hostCfg.build = {GameId::DD2, {}, 1};
        hostCfg.playerName = "HostArisen";
        hostCfg.pawnName = "Serene";
        hostCfg.pawnVoiceTypeId = 11u;
        hostCfg.connectionNonce = 101u;

        SessionRunnerConfig guestCfg{};
        guestCfg.isHost = false;
        guestCfg.build = {GameId::DD2, {}, 1};
        guestCfg.requestedPlayerId = 2u;
        guestCfg.hostPeerId = me;
        guestCfg.playerName = "GuestArisen";
        guestCfg.pawnName = "Rook";
        guestCfg.pawnVoiceTypeId = 22u;
        guestCfg.connectionNonce = 202u;

        CanonicalPartySnapshot baseline{};
        baseline.snapshotId = 1;

        CoopSessionRunner hostRunner(hostTransport, hostAdapter, hostCfg);
        CoopSessionRunner guestRunner(guestTransport, guestAdapter, guestCfg);

        uint64_t nowMs = 1000;
        CHECK(hostRunner.start(nowMs, true, baseline));
        CHECK(guestRunner.start(nowMs, true, baseline));

        bool active2p = false;
        for (int step = 0; step < 250; ++step) {
            nowMs += 20;
            hostRunner.tick(nowMs);
            guestRunner.tick(nowMs);
            if (hostRunner.status().state == SessionState::Active &&
                hostRunner.status().activeHumanCount == 2 &&
                hostRunner.status().connectedPeers == 1 &&
                guestRunner.status().state == SessionState::Active &&
                guestRunner.status().activeHumanCount == 2) {
                active2p = true;
                break;
            }
        }
        CHECK(active2p);

        for (int step = 0; step < 15; ++step) {
            nowMs += 25;
            hostRunner.tick(nowMs);
            guestRunner.tick(nowMs);
        }
        CHECK(hostRunner.status().snapshotsSent > 0);
        CHECK(guestRunner.status().snapshotsSent > 0);
        CHECK(hostRunner.status().snapshotsReceived > 0);
        CHECK(guestRunner.status().snapshotsReceived > 0);

        CHECK(guestRunner.submitLocalVoiceIntent(
            VoiceTriggerClass::EnemySighted, VoicePriority::Combat, 42u, {}, true));

        bool voiceApplied = false;
        for (int step = 0; step < 100; ++step) {
            nowMs += 20;
            hostRunner.tick(nowMs);
            guestRunner.tick(nowMs);
            if (hostRunner.status().voiceGrantsApplied >= 1 &&
                guestRunner.status().voiceGrantsApplied >= 1) {
                voiceApplied = true;
                break;
            }
        }
        CHECK(voiceApplied);
        CHECK(!hostAdapter.playedVoices.empty());
        CHECK(!guestAdapter.playedVoices.empty());
        CHECK(hostAdapter.playedVoices.back().speakerLabel == "GuestArisen (Rook)");

        guestRunner.stop(nowMs);
        hostRunner.stop(nowMs);
    }

    guestLobby.leaveLobby();
    hostLobby.leaveLobby();
    guestTransport.shutdown();
    hostTransport.shutdown();
    guestLobby.shutdown();
    hostLobby.shutdown();

    CHECK(SteamMessagesLobby::wrongThreadLeakCount() == 0);
    CHECK(net.host.callbacks.empty() && net.guest.callbacks.empty());
    g_dualMessagesNet = nullptr;
}
} // namespace mock

int main() {
    using namespace ddcoop::platform;
    mock::commonTests<SteamMessagesLobby, SteamMessagesTransport>();
    mock::lateJoinRetries();
    mock::missingMessages<SteamMessagesLobby>();
    mock::setup();
    mock::testSessionRunnerOverSteamMessages();
    mock::setup();
    mock::wrongThreadDestruction<SteamMessagesLobby>();
    mock::pinnedBackend();
    mock::backendMetadataFailure();
    mock::messagesShutdown();
    mock::messagesPeerFailure();
    mock::messagesHostDeparture();
    mock::primary();
    CHECK(mock::steam.callbacks.empty());
    mock::fallbackTests();
    mock::report();
}
