#pragma once

#include "runtime.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <thread>

namespace mock {
using namespace ddcoop;
using namespace ddcoop::platform::steam_detail;

inline std::atomic<int> checks{};
#define CHECK(expr) do { ++::mock::checks; if (!(expr)) { \
    std::fprintf(stderr, "%s(%d) failed: %s\n", __FILE__, __LINE__, #expr); std::abort(); \
} } while (false)

constexpr PeerId me = 76561198000000001ULL, buddy = me + 1, stranger = me + 2, guest = me + 3;
constexpr uint64_t room = 109775240999999999ULL;
constexpr SteamAPICall_t call = 0x1234567800000011ULL;
constexpr std::array bytes{std::byte{42}, std::byte{13}};

// Invoke the same slots as the DLL through the raw MSVC ABI, independently
// of virtual dispatch generated from the adapter's class declaration.
template<class F>
F slot(CCallbackBase* cb, size_t index) {
    const Proc* table{};
    std::memcpy(&table, cb, sizeof(table));
    return std::bit_cast<F>(table[index]);
}

struct Fake {
    std::unordered_map<std::string, Proc> exports;
    std::unordered_map<int, CCallbackBase*> callbacks;
    CCallbackBase* result{};
    SteamAPICall_t token{call};
    std::unordered_map<std::string, std::string> metadata;
    std::vector<PeerId> roster{me, buddy};
    std::deque<std::pair<PeerId, size_t>> packets;
    std::vector<std::string> versions;
    int accepts{}, closes{}, sends{}, leaves{}, invites{};
    uint64_t expectedJoin{room};
    uint64_t lastLeft{};
    std::unordered_set<PeerId> connected;
    uint32_t appId{2054970};

    Module module() {
        return {this, [](void* p, const char* name) -> Proc {
            const auto& functions = static_cast<Fake*>(p)->exports;
            const auto it = functions.find(name);
            return it == functions.end() ? nullptr : it->second;
        }};
    }

    template<class F>
    void add(const char* name, F function) {
        exports[name] = std::bit_cast<Proc>(+function);
    }

    template<class T>
    void emit(T data) const {
        auto* cb = callbacks.at(T::id);
        CHECK(slot<int (__thiscall*)(CCallbackBase*)>(cb, 2)(cb) == sizeof(T));
        slot<void (__thiscall*)(CCallbackBase*, void*)>(cb, 1)(cb, &data);
    }

    template<class T>
    void deliver(T data, bool ioFailure = false) {
        CHECK(result && result->m_iCallback == T::id);
        CHECK(result->GetCallbackSizeBytes() == sizeof(T));
        using Run = void (__thiscall*)(CCallbackBase*, void*, bool, uint64_t);
        auto run = slot<Run>(result, 0);
        run(result, &data, false, call - 1); // unrelated completion
        run(result, ioFailure ? nullptr : &data, ioFailure, token);
        result = nullptr;
    }
};
inline Fake steam;

inline void reset() {
    steam = Fake{};
    auto getter = [](void* self, int user, int pipe, const char* version) -> void* {
        CHECK(self == &steam && user == 7 && pipe == 8);
        steam.versions.emplace_back(version);
        return self;
    };
    steam.add("SteamClient", []() -> void* { return &steam; });
    steam.add("SteamInternal_CreateInterface", [](const char* name) -> void* {
        CHECK(std::string_view(name) == "SteamClient020");
        return &steam;
    });
    steam.add("SteamAPI_GetHSteamUser", [] { return 7; });
    steam.add("SteamAPI_GetHSteamPipe", [] { return 8; });
    steam.add("SteamAPI_ISteamClient_GetISteamUser", getter);
    steam.add("SteamAPI_ISteamClient_GetISteamFriends", getter);
    steam.add("SteamAPI_ISteamClient_GetISteamMatchmaking", getter);
    steam.add("SteamAPI_ISteamClient_GetISteamNetworking", getter);
    steam.add("SteamAPI_ISteamClient_GetISteamUtils", [](void* self, int pipe, const char* name) {
        CHECK(pipe == 8);
        steam.versions.emplace_back(name);
        return self;
    });
    steam.add("SteamAPI_ISteamUser_GetSteamID", [](void*) { return me; });
    steam.add("SteamAPI_ISteamUtils_GetAppID", [](void*) { return steam.appId; });
    steam.add("SteamAPI_RegisterCallback", [](CCallbackBase* cb, int id) {
        CHECK(cb->m_iCallback == id && cb->m_nCallbackFlags == 0);
        cb->m_nCallbackFlags = 1;
        CHECK(steam.callbacks.emplace(id, cb).second);
    });
    steam.add("SteamAPI_UnregisterCallback", [](CCallbackBase* cb) {
        CHECK(cb->m_nCallbackFlags == 1 && steam.callbacks.erase(cb->m_iCallback) == 1);
        cb->m_nCallbackFlags = 0;
    });
    steam.add("SteamAPI_RegisterCallResult", [](CCallbackBase* cb, uint64_t token) {
        CHECK(!steam.result && token == steam.token);
        steam.result = cb;
    });
    steam.add("SteamAPI_UnregisterCallResult", [](CCallbackBase* cb, uint64_t token) {
        CHECK(steam.result == cb && token == steam.token);
        steam.result = nullptr;
    });
    steam.add("SteamAPI_ISteamMatchmaking_CreateLobby", [](void*, int type, int count) {
        CHECK(type == 1 && count == 4);
        return ++steam.token;
    });
    steam.add("SteamAPI_ISteamMatchmaking_JoinLobby", [](void*, uint64_t id) {
        CHECK(id == steam.expectedJoin);
        return ++steam.token;
    });
    steam.add("SteamAPI_ISteamMatchmaking_LeaveLobby", [](void*, uint64_t id) {
        CHECK(id == room || id == room + 1);
        steam.lastLeft = id;
        ++steam.leaves;
    });
    steam.add("SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialog", [](void*, uint64_t id) {
        CHECK(id == room);
        ++steam.invites;
    });
    steam.add("SteamAPI_ISteamMatchmaking_SetLobbyData",
        [](void*, uint64_t id, const char* key, const char* value) {
            CHECK(id == room);
            steam.metadata[key] = value;
            return true;
        });
    steam.add("SteamAPI_ISteamMatchmaking_GetLobbyData", [](void*, uint64_t, const char* key) {
        auto it = steam.metadata.find(key);
        return it == steam.metadata.end() ? "" : it->second.c_str();
    });
    steam.add("SteamAPI_ISteamMatchmaking_GetNumLobbyMembers", [](void*, uint64_t id) {
        CHECK(id == room);
        return static_cast<int>(steam.roster.size());
    });
    steam.add("SteamAPI_ISteamMatchmaking_GetLobbyMemberByIndex", [](void*, uint64_t, int index) {
        return steam.roster.at(static_cast<size_t>(index));
    });
    steam.add("SteamAPI_ISteamMatchmaking_GetLobbyOwner", [](void*, uint64_t) {
        return steam.roster.empty() ? PeerId{} : steam.roster.front();
    });
    steam.add("SteamAPI_ISteamNetworking_SendP2PPacket",
        [](void*, PeerId peer, const void* ptr, uint32_t size, int mode, int ch) {
            CHECK(peer == buddy && mode == 0 && ch == channel);
            CHECK(size == bytes.size() && !std::memcmp(ptr, bytes.data(), size));
            ++steam.sends;
            return true;
        });
    steam.add("SteamAPI_ISteamNetworking_ReadP2PPacket",
        [](void*, void* dest, uint32_t cap, uint32_t* size, PeerId* peer, int ch) {
            CHECK(ch == channel);
            if (steam.packets.empty()) return false;
            const auto [sender, length] = steam.packets.front();
            steam.packets.pop_front();
            *peer = sender;
            *size = static_cast<uint32_t>(std::min<size_t>(length, cap));
            std::memset(dest, 42, *size);
            return true;
        });
    steam.add("SteamAPI_ISteamNetworking_AcceptP2PSessionWithUser", [](void*, PeerId peer) {
        CHECK(peer == buddy || peer == guest);
        ++steam.accepts;
        steam.connected.insert(peer);
        return true;
    });
    steam.add("SteamAPI_ISteamNetworking_CloseP2PSessionWithUser", [](void*, PeerId peer) {
        CHECK(peer == buddy || peer == guest);
        ++steam.closes;
        steam.connected.erase(peer);
        return true;
    });
    steam.add("SteamAPI_ISteamNetworking_GetP2PSessionState", [](void*, PeerId peer, P2PState* state) {
        CHECK(peer == buddy || peer == guest);
        state->active = steam.connected.contains(peer);
        return true;
    });
}

template<class L, class T>
void checkInactive(L& lobby, T& net) {
    std::vector<LobbyEvent> events;
    std::array<Datagram, 1> packets{};
    CHECK(!lobby.isValid() && !net.isValid() && !net.localPeerId());
    CHECK(!lobby.createLobby(4, "v2") && !lobby.joinLobby(room));
    CHECK(!lobby.isInLobby() && !lobby.isHost() && !lobby.lobbyId() && !lobby.hostPeerId());
    CHECK(lobby.members().empty() && !lobby.openInviteOverlay());
    CHECK(!lobby.setMetadata("version", "bad") && lobby.getMetadata("version").empty());
    CHECK(!net.send(buddy, bytes) && !net.poll(packets) && !lobby.pollEvents(events));
    CHECK(events.empty() && packets[0].payload.empty() && !net.stats(buddy).connected);
    net.accept(buddy);
    net.close(buddy);
    lobby.leaveLobby();
    lobby.shutdown();
    net.shutdown();
}

template<class L, class T>
void lifetimeTests() {
    reset();
    {
        L lobby(steam.module());
        T net(lobby);
        const auto offThread = [&] { checkInactive(lobby, net); };
        std::thread(offThread).join();
        CHECK(lobby.createLobby(4, "v1"));
        std::thread(offThread).join();
        CHECK(steam.result && !steam.callbacks.empty());
        steam.deliver(LobbyCreated{1, room});
        std::vector<LobbyEvent> events;
        CHECK(lobby.pollEvents(events) == 1 && lobby.isHost());
        net.accept(buddy);
        steam.packets.emplace_back(buddy, 2);
        steam.emit(GameLobbyJoinRequested{room, buddy});
        std::thread(offThread).join();
        CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::InviteReceived);
        CHECK(lobby.isHost() && lobby.getMetadata("version") == "v1" && !steam.invites);
        CHECK(steam.accepts == 1 && !steam.sends && !steam.closes && !steam.leaves);
        CHECK(steam.packets.size() == 1 && net.stats(buddy).connected);
        net.shutdown();
        CHECK(steam.callbacks.empty() && steam.closes == 1 && steam.leaves == 1);
        checkInactive(lobby, net);
    }
    CHECK(steam.leaves == 1 && steam.closes == 1);
    reset();
    {
        L lobby(steam.module());
        T net(lobby);
        CHECK(lobby.joinLobby(room));
        lobby.shutdown();
        CHECK(!steam.result && steam.callbacks.empty() && !steam.leaves);
        checkInactive(lobby, net);
    }
}

template<class L>
void wrongThreadDestruction() {
    // Only the mock can guarantee that dispatch has stopped and recover the
    // intentionally detached runtime for owner-thread cleanup.
    struct Observer final : Transport {
        explicit Observer(Lobby& lobby) : Transport(lobby) {}
        Runtime* get() const { return &runtime_; }
    };
    const auto before = L::wrongThreadLeakCount();
    auto lobby = std::make_unique<L>(steam.module());
    Runtime* runtime = Observer(*lobby).get();
    CHECK(lobby->joinLobby(room));
    const auto registered = steam.callbacks;
    auto* result = steam.result;
    std::thread([&] { lobby.reset(); }).join();
    CHECK(L::wrongThreadLeakCount() == before + 1);
    CHECK(!registered.empty() && steam.callbacks == registered && steam.result == result);
    CHECK(!steam.leaves && !steam.closes);
    {
        std::unique_ptr<Runtime> detached(runtime);
        steam.emit(GameLobbyJoinRequested{room, buddy});
        steam.deliver(LobbyEnter{room, 0, false, 1});
        detached->drain();
        CHECK(detached->events.size() == 2 && detached->lobby == room);
    }
    CHECK(steam.callbacks.empty() && steam.leaves == 1);
    reset();
    lobby = std::make_unique<L>(steam.module());
    lobby->shutdown();
    std::thread([&] { lobby.reset(); }).join();
    CHECK(steam.callbacks.empty() && L::wrongThreadLeakCount() == before + 1);
}

template<class L>
void missingMessages() {
    reset();
    steam.roster = {buddy, me};
    steam.metadata["net_backend"] = "messages";
    L lobby(steam.module());
    std::vector<LobbyEvent> events;
    CHECK(lobby.joinLobby(room));
    steam.deliver(LobbyEnter{room, 0, false, 1});
    CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::JoinFailed);
    CHECK(events.back().error == "Lobby requires SteamNetworkingMessages002 which is unavailable locally");
    CHECK(!lobby.isInLobby() && !lobby.hostPeerId() && steam.leaves == 1);
    steam.metadata["net_backend"] = "legacy";
    CHECK(lobby.joinLobby(room));
    steam.deliver(LobbyEnter{room, 0, false, 1});
    CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::Joined);
}

inline Lobby::Clock::time_point fakeNow{};

inline void retryWithLateJoin(Lobby& lobby, uint64_t target) {
    using namespace std::chrono_literals;
    std::vector<LobbyEvent> events;
    lobby.setClockForTesting([] { return fakeNow; });
    lobby.setPendingTimeoutMs(5);
    CHECK(lobby.joinLobby(room));
    auto* expired = steam.result;
    const auto firstCall = steam.token;
    fakeNow += 5ms;
    CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::JoinFailed);
    CHECK(!steam.result && !steam.leaves);

    steam.expectedJoin = target;
    CHECK(lobby.joinLobby(target) && steam.token != firstCall);
    LobbyEnter late{room, 0, false, 1};
    expired->Run(&late, false, firstCall);
    CHECK(!lobby.pollEvents(events) && !lobby.isInLobby() && steam.result);
}

template<class L>
void abandonedRetries() {
    using namespace std::chrono_literals;
    reset();
    {
        L lobby(steam.module());
        retryWithLateJoin(lobby, room);
        CHECK(!steam.leaves);
        fakeNow += 5ms;
        std::vector<LobbyEvent> events;
        CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::JoinFailed);
        CHECK(!steam.result && steam.leaves == 1 && steam.lastLeft == room);
    }
    CHECK(steam.leaves == 1);

    reset();
    {
        L lobby(steam.module());
        retryWithLateJoin(lobby, room);
        CHECK(!steam.leaves);
        lobby.leaveLobby();
        CHECK(steam.leaves == 1 && steam.lastLeft == room);
    }
    CHECK(steam.leaves == 1);

    for (bool queuedSuccess : {false, true}) {
        reset();
        L lobby(steam.module());
        retryWithLateJoin(lobby, room);
        CHECK(!steam.leaves);
        if (queuedSuccess) steam.deliver(LobbyEnter{room, 0, false, 1});
        lobby.shutdown();
        CHECK(!steam.result && steam.leaves == 1 && steam.lastLeft == room);
    }
}

template<class L, class T>
void timeoutTests() {
    using namespace std::chrono_literals;
    reset();
    L lobby(steam.module());
    T net(lobby);
    std::vector<LobbyEvent> events;
    lobby.setClockForTesting([] { return fakeNow; });
    CHECK(lobby.joinLobby(room));
    auto* lateJoin = steam.result;
    const auto oldCall = steam.token;
    fakeNow += 14999ms;
    CHECK(!lobby.pollEvents(events) && steam.result);
    fakeNow += 1ms;
    std::thread([&] { CHECK(!net.poll({}) && !net.send(buddy, bytes)); }).join();
    CHECK(steam.result && !net.send(buddy, bytes) && !steam.result);
    CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::JoinFailed);
    CHECK(events.back().lobbyId == room && events.back().peer == me && !events.back().error.empty());
    lobby.setPendingTimeoutMs(5);
    CHECK(lobby.joinLobby(room));
    LobbyEnter success{room, 0, false, 1};
    lateJoin->Run(&success, false, oldCall);
    CHECK(!lobby.pollEvents(events) && !steam.leaves && !lobby.isInLobby() && steam.result);
    CHECK(!lobby.joinLobby(room) && !lobby.createLobby(4, "busy"));
    steam.deliver(success);
    CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::Joined);
    lobby.leaveLobby();
    CHECK(lobby.pollEvents(events) == 1 && steam.leaves == 1);

    CHECK(lobby.joinLobby(room));
    lateJoin = steam.result;
    fakeNow += 5ms;
    CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::JoinFailed);
    lateJoin->Run(&success, false, steam.token);
    CHECK(!lobby.pollEvents(events) && steam.leaves == 2 && !lobby.isInLobby());

    CHECK(lobby.createLobby(4, "expired"));
    auto* lateCreate = steam.result;
    fakeNow += 6ms;
    CHECK(!net.poll({}) && !steam.result);
    LobbyCreated created{1, room};
    lateCreate->Run(&created, false, steam.token);
    CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::JoinFailed);
    CHECK(!events.back().lobbyId && !lobby.isInLobby() && steam.metadata.empty() && steam.leaves == 3);
    CHECK(lobby.createLobby(4, "queued"));
    fakeNow += 5ms;
    steam.deliver(created);
    CHECK(!net.send(buddy, bytes) && steam.leaves == 4);
    CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::JoinFailed);
    CHECK(!lobby.isInLobby() && steam.metadata.empty() && steam.leaves == 4);
    CHECK(lobby.createLobby(4, "retry"));
    steam.deliver(created);
    CHECK(lobby.pollEvents(events) == 1 && lobby.getMetadata("version") == "retry");
}

template<class L, class T>
void unregisteredResults(bool retryJoin) {
    reset();
    steam.add("SteamAPI_ISteamUtils_IsAPICallCompleted", [](void* utils, SteamAPICall_t token, bool* failed) {
        CHECK(utils == &steam && token > call && token <= call + 2);
        *failed = false;
        return steam.token == call + 3;
    });
    steam.add("SteamAPI_ISteamUtils_GetAPICallResult",
        [](void* utils, SteamAPICall_t token, void* payload, int size, int id, bool* failed) {
            CHECK(utils == &steam);
            if (token == call + 1) {
                CHECK(id == LobbyCreated::id && size == sizeof(LobbyCreated));
                *static_cast<LobbyCreated*>(payload) = LobbyCreated{1, room + 1};
            } else {
                CHECK(token == call + 2 && id == LobbyEnter::id && size == sizeof(LobbyEnter));
                *static_cast<LobbyEnter*>(payload) = LobbyEnter{room, 0, false, 1};
            }
            *failed = false;
            return true;
        });
    L lobby(steam.module());
    T net(lobby);
    std::vector<LobbyEvent> events;
    lobby.setPendingTimeoutMs(0);
    CHECK(lobby.createLobby(4, "expired"));
    CHECK(lobby.pollEvents(events) == 1 && !steam.result);
    CHECK(lobby.joinLobby(room));
    CHECK(!net.poll({}) && !steam.result && !steam.leaves);
    lobby.setPendingTimeoutMs(15000);
    CHECK(retryJoin ? lobby.joinLobby(room) : lobby.createLobby(4, "retry"));
    CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::JoinFailed);
    CHECK(steam.metadata.empty() && steam.result);
    if (retryJoin) {
        CHECK(steam.leaves == 1 && steam.lastLeft == room + 1);
        steam.deliver(LobbyEnter{room, 0, false, 1});
        CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::Joined);
    } else {
        CHECK(steam.leaves == 2 && steam.lastLeft == room);
        steam.deliver(LobbyCreated{1, room});
        CHECK(lobby.pollEvents(events) == 1 && lobby.isHost() && lobby.getMetadata("version") == "retry");
    }
    CHECK(!lobby.pollEvents(events) && steam.leaves == (retryJoin ? 1 : 2));
}

template<class L, class T>
void pinnedHostTests() {
    reset();
    L lobby(steam.module());
    T net(lobby);
    std::vector<LobbyEvent> events;
    const auto join = [&] {
        CHECK(lobby.joinLobby(room));
        steam.deliver(LobbyEnter{room, 0, false, 1});
        CHECK(lobby.pollEvents(events) == 1);
    };
    steam.roster = {buddy, me};
    join();
    CHECK(lobby.hostPeerId() == buddy && !lobby.isHost());
    CHECK(net.send(buddy, bytes));
    steam.roster = {me, buddy}; // Steam promoted us without a member change.
    CHECK(lobby.hostPeerId() == buddy && !lobby.isHost() && !lobby.setMetadata("map", "bad"));
    CHECK(net.send(buddy, bytes) && steam.sends == 2 && !steam.closes);
    CHECK(!lobby.pollEvents(events) && lobby.hostPeerId() == buddy);

    steam.roster = {me};
    steam.emit(LobbyChatUpdate{room, buddy, buddy, 2});
    CHECK(!net.poll({}) && lobby.isInLobby() && !steam.leaves && steam.closes == 1);
    CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::MemberLeft);
    CHECK(events.back().lobbyId == room && events.back().peer == buddy);
    CHECK(lobby.hostPeerId() == buddy && !lobby.isHost() && !net.send(buddy, bytes));
    lobby.leaveLobby();
    CHECK(!lobby.hostPeerId() && !lobby.isInLobby() && steam.leaves == 1);
    CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::Left);
    steam.roster.clear();
    join();
    CHECK(events.back().type == LobbyEventType::JoinFailed && !lobby.isInLobby() && steam.leaves == 2);
    steam.roster = {buddy, me}; // Creation pins the local ID without querying the live owner.
    CHECK(lobby.createLobby(4, "fresh"));
    steam.deliver(LobbyCreated{1, room});
    CHECK(lobby.pollEvents(events) == 1 && lobby.hostPeerId() == me && lobby.isHost());
    steam.emit(LobbyChatUpdate{room, me, buddy, 8});
    CHECK(lobby.pollEvents(events) == 2);
    CHECK(events[events.size() - 2].type == LobbyEventType::MemberLeft && events[events.size() - 2].peer == me);
    CHECK(events.back().type == LobbyEventType::Left && !lobby.hostPeerId() && steam.leaves == 3);
}

template<class L, class T>
void commonTests() {
    lifetimeTests<L, T>();
    timeoutTests<L, T>();
    abandonedRetries<L>();
    unregisteredResults<L, T>(false);
    unregisteredResults<L, T>(true);
    pinnedHostTests<L, T>();
    CHECK(L::parseConnectLobby(L"\"game path\" +connect_lobby \"109775240999999999\" -x") == room);
    CHECK(L::parseConnectLobby("+connect_lobby\t18446744073709551615") == UINT64_MAX);
    CHECK(!L::parseConnectLobby("+connect_lobby 18446744073709551616"));
    CHECK(!L::parseConnectLobby("x+connect_lobby 5"));
    CHECK(!L::parseConnectLobby("+connect_lobby 99x"));
    CHECK(!L::parseConnectLobby("+connect_lobby -1"));
    CHECK(!L::parseConnectLobby("+connect_lobby"));
    {
        L absent;
        T transport(absent);
        CHECK(!absent.isValid() && !transport.isValid());
        CHECK(!transport.send(buddy, bytes) && !absent.joinLobby(room));
    }
    reset();
    steam.exports.erase("SteamAPI_ISteamMatchmaking_GetLobbyOwner");
    CHECK(!L(steam.module()).isValid() && steam.callbacks.empty());
    reset();
    {
        // On DD2 a missing Messages table must still support legacy P2P.
        L lobby(steam.module());
        T net(lobby);
        CHECK(net.isValid() && net.localPeerId() == me);
        const std::vector<std::string> expected = sizeof(void*) == 4 ?
            std::vector<std::string>{"SteamUser018", "SteamFriends015", "SteamMatchMaking009",
                                     "SteamNetworking005", "SteamUtils007"} :
            std::vector<std::string>{"SteamUser021", "SteamFriends017", "SteamMatchMaking009",
                                     "SteamNetworking006", "SteamUtils010"};
        CHECK(steam.versions == expected);
        CHECK(!lobby.createLobby(0, "") && !lobby.createLobby(5, ""));
        CHECK(!lobby.openInviteOverlay() && !net.send(buddy, bytes));
        CHECK(lobby.createLobby(4, "v1") && !lobby.joinLobby(room));
        std::thread producer([] {
            steam.deliver(LobbyCreated{1, room});
            steam.emit(LobbyChatUpdate{room + 1, stranger, me, 1});
            steam.emit(LobbyChatUpdate{room, buddy, buddy, 1});
            steam.emit(LobbyDataUpdate{room, room, 1});
            steam.emit(GameLobbyJoinRequested{room + 1, buddy});
            steam.emit(P2PSessionRequest{stranger});
            steam.emit(P2PSessionRequest{buddy});
        });
        producer.join();
        CHECK(!lobby.isInLobby() && steam.metadata.empty() && !steam.accepts);
        std::vector<LobbyEvent> events;
        CHECK(lobby.pollEvents(events) == 4);
        CHECK(events[0].type == LobbyEventType::Created && events[1].type == LobbyEventType::MemberJoined);
        CHECK(events[2].type == LobbyEventType::MetadataChanged && events[3].type == LobbyEventType::InviteReceived);
        CHECK(events[3].peer == buddy && events[3].lobbyId == room + 1);
        CHECK(lobby.isHost() && lobby.members() == steam.roster && lobby.getMetadata("version") == "v1");
        CHECK(!lobby.setMetadata("net_backend", "messages") && lobby.getMetadata("net_backend") == "legacy");
        CHECK(lobby.setMetadata("map", "forest") && lobby.getMetadata("map") == "forest");
        CHECK(lobby.openInviteOverlay() && steam.invites == 1);
        net.accept(stranger);
        CHECK(steam.accepts == 1 && net.stats(buddy).connected);
        CHECK(!net.send(stranger, bytes) && !net.send(me, bytes) && !net.send(buddy, {}));
        CHECK(!net.send(buddy, std::array<std::byte, kMaxDatagramBytes + 1>{}));
        CHECK(net.send(buddy, bytes) && steam.sends == 1);
        steam.packets = {{stranger, 1}, {buddy, 4096}, {buddy, 0}, {buddy, 1200}, {buddy, 3}};
        std::array<Datagram, 1> out{};
        CHECK(net.poll(out) == 1 && out[0].peer == buddy && out[0].payload.size() == 1200);
        CHECK(net.poll(out) == 1 && out[0].payload.size() == 3 && out[0].receivedAtMs);
        CHECK(net.poll(out) == 0);
        const auto stats = net.stats(buddy);
        CHECK(stats.packetsSent == 1 && stats.bytesSent == 2 && stats.bytesReceived == 1203);
        CHECK(stats.packetsReceived == 2 && stats.packetsDropped == 2);
        steam.emit(P2PSessionConnectFail{buddy, 4});
        net.poll({});
        CHECK(steam.closes == 1 && !net.stats(buddy).connected);
        CHECK(net.sessionFailureCount(buddy) == 1 && !net.sessionFailureCount(stranger));
        steam.roster = {me};
        steam.emit(LobbyChatUpdate{room, buddy, me, 8});
        steam.emit(P2PSessionRequest{buddy});
        steam.packets.emplace_back(buddy, 8);
        CHECK(!net.send(buddy, bytes) && !net.poll(out) && steam.accepts == 1);
        CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::MemberLeft);
        lobby.leaveLobby();
        CHECK(!lobby.isInLobby() && steam.leaves == 1 && lobby.pollEvents(events) == 1);
        CHECK(lobby.joinLobby(room));
        steam.deliver(LobbyEnter{}, true);
        CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::JoinFailed);
        CHECK(lobby.joinLobby(room));
        lobby.leaveLobby();
        steam.deliver(LobbyEnter{room, 0, false, 1});
        CHECK(!lobby.pollEvents(events) && steam.leaves == 2 && !lobby.isInLobby());
        steam.roster = {buddy, me};
        CHECK(lobby.joinLobby(room));
        steam.deliver(LobbyEnter{room, 0, false, 1});
        CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::Joined);
        CHECK(!lobby.isHost() && !lobby.setMetadata("map", "no"));
        steam.emit(LobbyChatUpdate{room, me, buddy, 4});
        CHECK(lobby.pollEvents(events) == 1 && events.back().type == LobbyEventType::Left);
        CHECK(lobby.joinLobby(room)); // destructor must unregister this call
    }
    CHECK(!steam.result && steam.callbacks.empty());
    reset();
    {
        L lobby(steam.module());
        std::vector<LobbyEvent> events;
        std::atomic<bool> done{};
        std::thread producer([&done] {
            for (int i = 0; i < 256; ++i)
                steam.emit(GameLobbyJoinRequested{room + static_cast<uint64_t>(i), buddy});
            done = true;
        });
        while (!done) {
            lobby.pollEvents(events);
            std::this_thread::yield();
        }
        producer.join();
        lobby.pollEvents(events);
        CHECK(events.size() == 256 && events.front().lobbyId == room && events.back().lobbyId == room + 255);
        CHECK(lobby.joinLobby(room));
        steam.deliver(LobbyEnter{room, 0, false, 1}); // shutdown before the next poll
    }
    CHECK(steam.leaves == 1 && steam.callbacks.empty());
}

inline void report() {
    std::printf("PASS: %d checks, CCallbackBase=%zu CCallResult=%zu\n",
                checks.load(), sizeof(CCallbackBase), sizeof(CreateResult));
}
} // namespace mock
