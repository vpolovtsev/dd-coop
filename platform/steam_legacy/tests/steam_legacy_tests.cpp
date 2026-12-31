#include "ddcoop/game_adapter.hpp"
#include "ddcoop/platform/steam_legacy.hpp"
#include "ddcoop/session_runner.hpp"
#include "mock_steam.hpp"

#include <cstring>
#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mock {
void lateJoinRetries() {
    using namespace ddcoop::platform;
    std::vector<LobbyEvent> events;
    reset();
    {
        SteamLegacyLobby lobby(steam.module());
        retryWithLateJoin(lobby, room);
        CHECK(!steam.leaves);
        steam.deliver(LobbyEnter{room, 0, false, 2});
        CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::JoinFailed);
        CHECK(!lobby.isInLobby() && steam.leaves == 1 && steam.lastLeft == room);
    }
    CHECK(steam.leaves == 1);

    reset();
    {
        SteamLegacyLobby lobby(steam.module());
        retryWithLateJoin(lobby, room);
        CHECK(!steam.leaves);
        steam.deliver(LobbyEnter{room, 0, false, 1});
        CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::Joined);
        CHECK(lobby.lobbyId() == room && !steam.leaves);
    }
    CHECK(steam.leaves == 1 && steam.lastLeft == room);

    reset();
    {
        SteamLegacyLobby lobby(steam.module());
        retryWithLateJoin(lobby, room + 1);
        CHECK(steam.leaves == 1 && steam.lastLeft == room);
        steam.deliver(LobbyEnter{room + 1, 0, false, 1});
        CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::Joined);
        CHECK(lobby.lobbyId() == room + 1 && steam.leaves == 1);
    }
    CHECK(steam.leaves == 2 && steam.lastLeft == room + 1);
}

void legacyPeerFailure() {
    using namespace ddcoop::platform;
    reset();
    steam.roster = {me, buddy, guest};
    SteamLegacyLobby lobby(steam.module());
    SteamLegacyTransport net(lobby);
    CHECK(lobby.createLobby(4, "v1"));
    steam.deliver(LobbyCreated{1, room});
    net.poll({});
    CHECK(steam.metadata.at("net_backend") == "legacy");
    net.accept(buddy);
    net.accept(guest);
    CHECK(net.stats(buddy).connected && net.stats(guest).connected);
    steam.emit(P2PSessionConnectFail{stranger, 4});
    steam.emit(P2PSessionConnectFail{guest, 4});
    net.poll({});
    CHECK(steam.closes == 1 && steam.connected.contains(buddy) && !steam.connected.contains(guest));
    CHECK(net.stats(buddy).connected && net.send(buddy, bytes) && !net.stats(guest).connected);
    CHECK(net.sessionFailureCount(guest) == 1 && net.stats(guest).packetsDropped == 1);
    CHECK(!net.sessionFailureCount(buddy) && !net.sessionFailureCount(stranger));
    net.accept(guest);
    steam.roster = {me, buddy};
    steam.emit(P2PSessionConnectFail{guest, 4});
    net.poll({});
    CHECK(net.sessionFailureCount(guest) == 2 && steam.closes == 2 && net.stats(buddy).connected);
    lobby.leaveLobby();
    CHECK(!net.sessionFailureCount(guest) && steam.closes == 3 && steam.connected.empty());
}

struct DualLegacyPeer {
    PeerId localId{};
    std::unordered_map<int, CCallbackBase*> callbacks;
    CCallbackBase* callResult{};
    SteamAPICall_t callToken{};
    std::deque<std::pair<PeerId, std::vector<std::byte>>> incoming;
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

struct DualLegacyNet {
    DualLegacyPeer host{me};
    DualLegacyPeer guest{buddy};
    DualLegacyPeer* activeBind{};
    std::unordered_map<SteamAPICall_t, DualLegacyPeer*> callOwners;
    SteamAPICall_t nextToken{0x5500000000000001ULL};
    std::unordered_map<std::string, std::string> metadata;
    std::vector<PeerId> roster;
    std::unordered_map<std::string, Proc> exports;

    DualLegacyPeer* findPeer(PeerId id) {
        if (id == host.localId) return &host;
        if (id == guest.localId) return &guest;
        return nullptr;
    }

    Module module() {
        return {this, [](void* p, const char* name) -> Proc {
            const auto& ex = static_cast<DualLegacyNet*>(p)->exports;
            const auto it = ex.find(name);
            return it == ex.end() ? nullptr : it->second;
        }};
    }
};

inline DualLegacyNet* g_dualLegacyNet = nullptr;

void testSessionRunnerOverSteamLegacy() {
    using namespace ddcoop;
    using namespace ddcoop::platform;

    class InlineMockAdapter final : public IGameAdapter {
    public:
        explicit InlineMockAdapter(PlayerId id) : id_(id) {}
        GameBuildId build() const override { return {GameId::DD1_DarkArisen, {}, 1}; }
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

    DualLegacyNet net;
    g_dualLegacyNet = &net;

    auto addExport = [&](const char* name, auto fn) {
        net.exports[name] = std::bit_cast<Proc>(+fn);
    };
    auto getter = [](void* client, int user, int pipe, const char*) -> void* {
        CHECK(user == 7 && pipe == 8);
        return client;
    };

    addExport("SteamClient", []() -> void* { return g_dualLegacyNet->activeBind; });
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
        return static_cast<DualLegacyPeer*>(account)->localId;
    });
    addExport("SteamAPI_ISteamUtils_GetAppID", [](void*) -> uint32_t { return 367500u; });
    addExport("SteamAPI_RegisterCallback", [](CCallbackBase* cb, int id) {
        cb->m_iCallback = id;
        cb->m_nCallbackFlags = 1;
        CHECK(g_dualLegacyNet->activeBind->callbacks.emplace(id, cb).second);
    });
    addExport("SteamAPI_UnregisterCallback", [](CCallbackBase* cb) {
        for (auto* peer : {&g_dualLegacyNet->host, &g_dualLegacyNet->guest}) {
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
        auto* owner = g_dualLegacyNet->callOwners.at(token);
        owner->callResult = cb;
        owner->callToken = token;
    });
    addExport("SteamAPI_UnregisterCallResult", [](CCallbackBase* cb, uint64_t token) {
        auto* owner = g_dualLegacyNet->callOwners.at(token);
        if (owner->callResult == cb) {
            owner->callResult = nullptr;
            owner->callToken = 0;
        }
    });
    addExport("SteamAPI_ISteamMatchmaking_CreateLobby", [](void* mm, int, int) {
        const auto tok = ++g_dualLegacyNet->nextToken;
        g_dualLegacyNet->callOwners[tok] = static_cast<DualLegacyPeer*>(mm);
        return tok;
    });
    addExport("SteamAPI_ISteamMatchmaking_JoinLobby", [](void* mm, uint64_t) {
        const auto tok = ++g_dualLegacyNet->nextToken;
        g_dualLegacyNet->callOwners[tok] = static_cast<DualLegacyPeer*>(mm);
        return tok;
    });
    addExport("SteamAPI_ISteamMatchmaking_LeaveLobby", [](void*, uint64_t) {});
    addExport("SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialog", [](void*, uint64_t) {});
    addExport("SteamAPI_ISteamMatchmaking_SetLobbyData",
        [](void*, uint64_t, const char* key, const char* value) {
            g_dualLegacyNet->metadata[key] = value;
            return true;
        });
    addExport("SteamAPI_ISteamMatchmaking_GetLobbyData", [](void*, uint64_t, const char* key) {
        const auto it = g_dualLegacyNet->metadata.find(key);
        return it == g_dualLegacyNet->metadata.end() ? "" : it->second.c_str();
    });
    addExport("SteamAPI_ISteamMatchmaking_GetNumLobbyMembers", [](void*, uint64_t) {
        return static_cast<int>(g_dualLegacyNet->roster.size());
    });
    addExport("SteamAPI_ISteamMatchmaking_GetLobbyMemberByIndex", [](void*, uint64_t, int index) {
        return g_dualLegacyNet->roster.at(static_cast<size_t>(index));
    });
    addExport("SteamAPI_ISteamMatchmaking_GetLobbyOwner", [](void*, uint64_t) {
        return g_dualLegacyNet->roster.empty() ? PeerId{} : g_dualLegacyNet->roster.front();
    });
    addExport("SteamAPI_ISteamNetworking_SendP2PPacket",
        [](void* p, PeerId peer, const void* ptr, uint32_t size, int, int) {
            auto* sender = static_cast<DualLegacyPeer*>(p);
            auto* target = g_dualLegacyNet->findPeer(peer);
            if (!target || !ptr || size == 0) return false;
            const auto* raw = static_cast<const std::byte*>(ptr);
            target->incoming.emplace_back(sender->localId, std::vector<std::byte>(raw, raw + size));
            return true;
        });
    addExport("SteamAPI_ISteamNetworking_ReadP2PPacket",
        [](void* p, void* dest, uint32_t cap, uint32_t* size, PeerId* peer, int) {
            auto* self = static_cast<DualLegacyPeer*>(p);
            if (self->incoming.empty()) return false;
            auto [from, payload] = std::move(self->incoming.front());
            self->incoming.pop_front();
            *peer = from;
            *size = static_cast<uint32_t>(std::min<size_t>(payload.size(), cap));
            std::memcpy(dest, payload.data(), *size);
            return true;
        });
    addExport("SteamAPI_ISteamNetworking_AcceptP2PSessionWithUser", [](void* p, PeerId peer) {
        static_cast<DualLegacyPeer*>(p)->connected.insert(peer);
        return true;
    });
    addExport("SteamAPI_ISteamNetworking_CloseP2PSessionWithUser", [](void* p, PeerId peer) {
        static_cast<DualLegacyPeer*>(p)->connected.erase(peer);
        return true;
    });
    addExport("SteamAPI_ISteamNetworking_GetP2PSessionState", [](void* p, PeerId peer, P2PState* state) {
        state->active = static_cast<DualLegacyPeer*>(p)->connected.contains(peer);
        state->error = 0;
        return true;
    });

    net.activeBind = &net.host;
    SteamLegacyLobby hostLobby(net.module());
    SteamLegacyTransport hostTransport(hostLobby);

    net.activeBind = &net.guest;
    SteamLegacyLobby guestLobby(net.module());
    SteamLegacyTransport guestTransport(guestLobby);
    net.activeBind = nullptr;

    CHECK(hostLobby.isValid() && hostTransport.isValid());
    CHECK(guestLobby.isValid() && guestTransport.isValid());

    net.roster = {me};
    CHECK(hostLobby.createLobby(4, "dd-coop-1"));
    net.host.deliver(LobbyCreated{1, room});
    std::vector<LobbyEvent> hostEvents;
    CHECK(hostLobby.pollEvents(hostEvents) == 1);
    CHECK(hostEvents.back().type == LobbyEventType::Created);

    CHECK(guestLobby.joinLobby(room));
    net.roster = {me, buddy};
    net.guest.deliver(LobbyEnter{room, 0, false, 1});
    std::vector<LobbyEvent> guestEvents;
    CHECK(guestLobby.pollEvents(guestEvents) == 1);
    CHECK(guestEvents.back().type == LobbyEventType::Joined);

    net.host.emit(LobbyChatUpdate{room, buddy, buddy, 1});
    CHECK(hostLobby.pollEvents(hostEvents) == 1);
    CHECK(hostEvents.back().type == LobbyEventType::MemberJoined);
    hostTransport.accept(hostEvents.back().peer);

    {
        InlineMockAdapter hostAdapter(1u);
        InlineMockAdapter guestAdapter(2u);

        SessionRunnerConfig hostCfg{};
        hostCfg.isHost = true;
        hostCfg.build = {GameId::DD1_DarkArisen, {}, 1};
        hostCfg.playerName = "HostArisen";
        hostCfg.pawnName = "Serene";
        hostCfg.pawnVoiceTypeId = 11u;
        hostCfg.connectionNonce = 101u;

        SessionRunnerConfig guestCfg{};
        guestCfg.isHost = false;
        guestCfg.build = {GameId::DD1_DarkArisen, {}, 1};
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

    CHECK(SteamLegacyLobby::wrongThreadLeakCount() == 0);
    CHECK(net.host.callbacks.empty() && net.guest.callbacks.empty());
    g_dualLegacyNet = nullptr;
}
} // namespace mock

int main() {
    using namespace ddcoop::platform;
    mock::commonTests<SteamLegacyLobby, SteamLegacyTransport>();
    mock::lateJoinRetries();
    mock::missingMessages<SteamLegacyLobby>();
    mock::testSessionRunnerOverSteamLegacy();
    mock::reset();
    mock::wrongThreadDestruction<SteamLegacyLobby>();
    mock::legacyPeerFailure();
    mock::report();
}
