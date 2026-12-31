#pragma once

#include "callbacks.hpp"
#include "ddcoop/platform/steam_common.hpp"

#include <array>
#include <bit>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace ddcoop::platform::steam_detail {

// The resolver is the only substitution point needed by the offline tests.
using Proc = void (__cdecl*)();
struct Module {
    void* handle;
    Proc (*lookup)(void*, const char*);

    template<class F>
    bool bind(F& slot, const char* name) const {
        slot = handle ? std::bit_cast<F>(lookup(handle, name)) : nullptr;
        return slot != nullptr;
    }
};
Proc lookupLoaded(void* handle, const char* name);

struct Versions {
    const char* user;
    const char* friends;
    const char* networking;
    const char* utils;
};

// A dedicated channel keeps our polls off the game's default channel.
inline constexpr int channel = 0x4444;
struct P2PState {
    uint8_t active, connecting, error, relay;
    int bytesQueued, packetsQueued;
    uint32_t ip;
    uint16_t port;
};
static_assert(sizeof(P2PState) == 20 && offsetof(P2PState, port) == 16);

// Flat C wrappers own any hidden CSteamID return buffers, including on x86.
struct Api {
    void* matchmaking{};
    void* friends{};
    void* networking{};
    void* utils{};

    void (__cdecl* subscribe)(CCallbackBase*, int){};
    void (__cdecl* unsubscribe)(CCallbackBase*){};
    void (__cdecl* track)(CCallbackBase*, SteamAPICall_t){};
    void (__cdecl* untrack)(CCallbackBase*, SteamAPICall_t){};
    bool (__cdecl* completed)(void*, SteamAPICall_t, bool*){};
    bool (__cdecl* getResult)(void*, SteamAPICall_t, void*, int, int, bool*){};
    SteamAPICall_t (__cdecl* create)(void*, int, int){};
    SteamAPICall_t (__cdecl* join)(void*, uint64_t){};
    void (__cdecl* leave)(void*, uint64_t){};
    void (__cdecl* invite)(void*, uint64_t){};
    bool (__cdecl* setData)(void*, uint64_t, const char*, const char*){};
    const char* (__cdecl* getData)(void*, uint64_t, const char*){};
    int (__cdecl* count)(void*, uint64_t){};
    PeerId (__cdecl* member)(void*, uint64_t, int){};
    PeerId (__cdecl* owner)(void*, uint64_t){};

    bool (__cdecl* send)(void*, PeerId, const void*, uint32_t, int, int){};
    bool (__cdecl* read)(void*, void*, uint32_t, uint32_t*, PeerId*, int){};
    bool (__cdecl* accept)(void*, PeerId){};
    bool (__cdecl* close)(void*, PeerId){};
    bool (__cdecl* state)(void*, PeerId, P2PState*){};
};

inline constexpr int messageRequest = 1251;
inline constexpr int messageFailed = 1252;
enum class ReadResult { Empty, Packet, Failed };

struct Messages {
    virtual ~Messages() = default;
    virtual FallbackReason localFailure(int& lastRelayStatus) const = 0;
    virtual bool send(PeerId peer, std::span<const std::byte> data) = 0;
    virtual ReadResult read(Datagram& packet) = 0;
    virtual bool accept(PeerId peer) = 0;
    virtual void close(PeerId peer) = 0;
    virtual void stats(PeerId peer, LinkStats& result) const = 0;
};

struct Runtime {
    ~Runtime();
    bool bind(Module module, void* client, Versions versions);
    bool onOwnerThread() const noexcept {
        return std::this_thread::get_id() == ownerThreadId_;
    }
    bool active() const noexcept { return onOwnerThread() && !shutDown_ && local != 0; }
    void shutdown();
    template<class T>
    void track(CCallResult<T>& result, SteamAPICall_t call, uint64_t target) {
        joining = target;
        cancelled = false;
        started = now();
        pendingCallHandle_ = call;
        result.handle().store(call);
        api.track(&result, call);
    }
    void collectLateResults();
    void checkTimeout();
    void listen(CCallbackBase& listener);
    void drain();
    void finish(const Signal& item);
    void clearLateAdmission(uint64_t handledLobby = 0);
    void leave(bool notify);
    void refreshMembersCache() const;
    bool allowed(PeerId peer) const;
    void accept(PeerId peer);
    void close(PeerId peer);
    void sessionFailed(PeerId peer);
    const char* configureLobby(bool creating);
    FallbackReason updateRelayStatus();
    ReadResult read(Datagram& packet);

    // Immutable after binding. Test affinity before reading any mutable state.
    std::thread::id ownerThreadId_{};
    bool shutDown_{};
    Api api;
    PeerId local{};
    uint64_t lobby{};
    PeerId pinnedHost_{};
    uint64_t joining{};
    SteamAPICall_t pendingCallHandle_{};
    uint64_t lateAdmittedLobby_{};
    bool cancelled{};
    Lobby::Clock::time_point (*now)() = &Lobby::Clock::now;
    std::chrono::milliseconds pendingTimeout{15000};
    Lobby::Clock::time_point started{};
    std::string version;
    std::vector<LobbyEvent> events;
    struct Link {
        LinkStats stats;
        uint64_t sessionFailures{};
    };
    std::unordered_map<PeerId, Link> links;
    std::unordered_set<PeerId> sessions;
    mutable std::unordered_set<PeerId> cachedMembers_;
    mutable Lobby::Clock::time_point membersRefreshedAt_{};
    mutable bool membersCacheDirty_{true};

    mutable Inbox queue;
    CreateResult created{queue};
    CCallResult<LobbyEnter> entered{queue};
    Callback<LobbyChatUpdate> chat{queue};
    Callback<LobbyDataUpdate> data{queue};
    Callback<GameLobbyJoinRequested> invitation{queue};
    Callback<P2PSessionRequest> request{queue};
    Callback<P2PSessionConnectFail> failure{queue};
    std::vector<CCallbackBase*> listeners;

    std::unique_ptr<Messages> messages;
    bool allowFallback{};
    bool usingMessages{};
    bool relayDegraded_{};
    int lastRelayStatus{};
    FallbackReason fallbackReason{FallbackReason::None};
};

} // namespace ddcoop::platform::steam_detail
