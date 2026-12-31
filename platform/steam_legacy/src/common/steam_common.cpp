#include "runtime.hpp"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <iterator>

namespace ddcoop::platform::steam_detail {
namespace {
std::atomic<uint64_t> wrongThreadDetaches{};
constexpr char backendKey[] = "net_backend";
} // namespace

Proc lookupLoaded(void* handle, const char* name) {
    return std::bit_cast<Proc>(GetProcAddress(static_cast<HMODULE>(handle), name));
}

bool Runtime::bind(Module module, void* client, Versions versions) {
    int (__cdecl* getUserHandle)(){};
    int (__cdecl* getPipe)(){};
    using Getter = void* (__cdecl*)(void*, int, int, const char*);
    Getter getUser{}, getFriends{}, getMatchmaking{}, getNetworking{};
    void* (__cdecl* getUtils)(void*, int, const char*){};
    PeerId (__cdecl* getId)(void*){};
    if (!client ||
        !module.bind(getUserHandle, "SteamAPI_GetHSteamUser") ||
        !module.bind(getPipe, "SteamAPI_GetHSteamPipe") ||
        !module.bind(getUser, "SteamAPI_ISteamClient_GetISteamUser") ||
        !module.bind(getFriends, "SteamAPI_ISteamClient_GetISteamFriends") ||
        !module.bind(getMatchmaking, "SteamAPI_ISteamClient_GetISteamMatchmaking") ||
        !module.bind(getNetworking, "SteamAPI_ISteamClient_GetISteamNetworking") ||
        !module.bind(getUtils, "SteamAPI_ISteamClient_GetISteamUtils") ||
        !module.bind(getId, "SteamAPI_ISteamUser_GetSteamID") ||
        !module.bind(api.subscribe, "SteamAPI_RegisterCallback") ||
        !module.bind(api.unsubscribe, "SteamAPI_UnregisterCallback") ||
        !module.bind(api.track, "SteamAPI_RegisterCallResult") ||
        !module.bind(api.untrack, "SteamAPI_UnregisterCallResult") ||
        !module.bind(api.create, "SteamAPI_ISteamMatchmaking_CreateLobby") ||
        !module.bind(api.join, "SteamAPI_ISteamMatchmaking_JoinLobby") ||
        !module.bind(api.leave, "SteamAPI_ISteamMatchmaking_LeaveLobby") ||
        !module.bind(api.invite, "SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialog") ||
        !module.bind(api.setData, "SteamAPI_ISteamMatchmaking_SetLobbyData") ||
        !module.bind(api.getData, "SteamAPI_ISteamMatchmaking_GetLobbyData") ||
        !module.bind(api.count, "SteamAPI_ISteamMatchmaking_GetNumLobbyMembers") ||
        !module.bind(api.member, "SteamAPI_ISteamMatchmaking_GetLobbyMemberByIndex") ||
        !module.bind(api.owner, "SteamAPI_ISteamMatchmaking_GetLobbyOwner") ||
        !module.bind(api.send, "SteamAPI_ISteamNetworking_SendP2PPacket") ||
        !module.bind(api.read, "SteamAPI_ISteamNetworking_ReadP2PPacket") ||
        !module.bind(api.accept, "SteamAPI_ISteamNetworking_AcceptP2PSessionWithUser") ||
        !module.bind(api.close, "SteamAPI_ISteamNetworking_CloseP2PSessionWithUser") ||
        !module.bind(api.state, "SteamAPI_ISteamNetworking_GetP2PSessionState"))
        return false;

    const int user = getUserHandle();
    const int pipe = getPipe();
    if (!user || !pipe) return false;
    void* account = getUser(client, user, pipe, versions.user);
    api.friends = getFriends(client, user, pipe, versions.friends);
    api.matchmaking = getMatchmaking(client, user, pipe, "SteamMatchMaking009");
    api.networking = getNetworking(client, user, pipe, versions.networking);
    api.utils = getUtils(client, pipe, versions.utils);
    if (!account || !api.friends || !api.matchmaking || !api.networking || !api.utils) return false;
    local = getId(account);
    if (!local) return false;

    // Older or partial bindings can still handle callbacks already dispatched.
    module.bind(api.completed, "SteamAPI_ISteamUtils_IsAPICallCompleted");
    module.bind(api.getResult, "SteamAPI_ISteamUtils_GetAPICallResult");
    ownerThreadId_ = std::this_thread::get_id();
    listen(chat);
    listen(data);
    listen(invitation);
    listen(request);
    listen(failure);
    return true;
}

void Runtime::listen(CCallbackBase& listener) {
    listeners.push_back(&listener);
    api.subscribe(&listener, listener.m_iCallback);
}

Runtime::~Runtime() {
    shutdown();
}

void Runtime::collectLateResults() {
    if (!api.completed || !api.getResult) return;
    // Unregistering a CCallResult does not cancel the Steam operation. Only
    // inspect our own expired calls. A racing callback can claim a token first.
    for (const auto& result : queue.retired()) {
        bool failed = false;
        if (!api.completed(api.utils, result.call, &failed)) continue;
        if (!queue.claim(result) || failed) continue;
        const auto collect = [&]<class T>(T payload) {
            if (api.getResult(api.utils, result.call, &payload, sizeof(T), T::id, &failed) && !failed) {
                auto item = signal(payload);
                item.call = result.call;
                finish(item);
            }
        };
        if (result.id == LobbyCreated::id) collect(LobbyCreated{});
        else collect(LobbyEnter{});
    }
}

void Runtime::shutdown() {
    if (!onOwnerThread() || shutDown_) return;
    shutDown_ = true;
    if (auto call = created.handle().exchange(0)) api.untrack(&created, call);
    if (auto call = entered.handle().exchange(0)) api.untrack(&entered, call);
    for (auto* callback : listeners) api.unsubscribe(callback);
    listeners.clear();
    // The game may already have dispatched a successful result since the
    // last poll. Release that membership even when the owner is shutting down.
    cancelled = true;
    collectLateResults();
    for (const auto& item : queue.take())
        if (item.id == LobbyCreated::id || item.id == LobbyEnter::id) finish(item);
    pendingCallHandle_ = 0;
    leave(false);
    events.clear();
}

void Runtime::checkTimeout() {
    if (!pendingCallHandle_ || now() - started < pendingTimeout) return;
    const auto retire = [this](auto& result) {
        if (auto call = queue.retire(result.handle(), result.m_iCallback)) api.untrack(&result, call);
    };
    if (joining) retire(entered);
    else retire(created);
    pendingCallHandle_ = 0;
    cancelled = true;
    clearLateAdmission();
    events.push_back({LobbyEventType::JoinFailed, joining, local, {}, {}, "Steam lobby request timed out"});
}

void Runtime::clearLateAdmission(uint64_t handledLobby) {
    if (lateAdmittedLobby_ && lateAdmittedLobby_ != handledLobby)
        api.leave(api.matchmaking, lateAdmittedLobby_);
    lateAdmittedLobby_ = 0;
}

void Runtime::leave(bool notify) {
    // Steam can't cancel an in-flight join/create. Leave any successful late
    // result without ever admitting that lobby.
    if (pendingCallHandle_) cancelled = true;
    clearLateAdmission();
    while (!sessions.empty()) close(*sessions.begin());
    links.clear();
    if (!lobby) return;
    api.leave(api.matchmaking, lobby);
    if (notify) events.push_back({LobbyEventType::Left, lobby, local});
    lobby = 0;
    pinnedHost_ = 0;
    cachedMembers_.clear();
    membersCacheDirty_ = true;
    membersRefreshedAt_ = {};
    usingMessages = messages != nullptr;
    fallbackReason = FallbackReason::None;
    relayDegraded_ = false;
    lastRelayStatus = 0;
}

const char* Runtime::configureLobby(bool creating) {
    if (creating) {
        // Only this initial sample can change a DD2 host's backend.
        const auto reason = updateRelayStatus();
        if (allowFallback) {
            fallbackReason = messages ? reason : FallbackReason::InterfaceUnavailable;
            usingMessages = fallbackReason == FallbackReason::None;
        }
        if (!api.setData(api.matchmaking, lobby, backendKey, usingMessages ? "messages" : "legacy"))
            return "Cannot set lobby networking backend";
        if (!api.setData(api.matchmaking, lobby, "version", version.c_str()))
            return "Cannot set lobby version";
        return nullptr;
    }

    const char* value = api.getData(api.matchmaking, lobby, backendKey);
    const std::string_view backend = value ? value : "";
    // Untagged lobbies predate backend negotiation. Use a common legacy default.
    if (!backend.empty() && backend != "legacy" && backend != "messages")
        return "Unknown lobby networking backend";
    if (backend == "messages" && !messages)
        return "Lobby requires SteamNetworkingMessages002 which is unavailable locally";
    usingMessages = backend == "messages";
    updateRelayStatus();
    return nullptr;
}

void Runtime::finish(const Signal& item) {
    const bool success = !item.ioFailure && item.status == 1 && item.lobby;
    if (!pendingCallHandle_ || item.call != pendingCallHandle_) {
        if (!success || item.lobby == lobby) return;
        // LeaveLobby acts on membership, not on an individual JoinLobby call.
        // Keep this membership only until the retry can take responsibility for it.
        if (pendingCallHandle_ && !cancelled && joining == item.lobby)
            lateAdmittedLobby_ = item.lobby;
        else
            api.leave(api.matchmaking, item.lobby);
        return;
    }
    pendingCallHandle_ = 0;
    // A successful result below either adopts the membership or leaves it itself.
    clearLateAdmission(success ? item.lobby : 0);
    if (cancelled) {
        cancelled = false;
        if (success) api.leave(api.matchmaking, item.lobby);
        return;
    }
    const bool creating = item.id == LobbyCreated::id;
    if (!success || (!creating && joining != item.lobby)) {
        if (success) api.leave(api.matchmaking, item.lobby);
        events.push_back({LobbyEventType::JoinFailed, creating ? item.lobby : joining, local,
                          {}, {}, item.ioFailure ? "Steam I/O failure" :
                          "Steam lobby response " + std::to_string(item.status)});
        return;
    }
    lobby = item.lobby;
    // Steam can rotate lobby ownership. Session authority stays with the
    // original host until we leave, even after a host departure notification.
    pinnedHost_ = creating ? local : api.owner(api.matchmaking, lobby);
    if (!pinnedHost_) {
        events.push_back({LobbyEventType::JoinFailed, lobby, local, {}, {}, "Invalid Steam lobby owner"});
        leave(false);
        return;
    }
    if (const char* error = configureLobby(creating)) {
        events.push_back({LobbyEventType::JoinFailed, lobby, local, {}, {}, error});
        leave(false);
        return;
    }
    membersCacheDirty_ = true;
    events.push_back({creating ? LobbyEventType::Created : LobbyEventType::Joined, lobby, local});
}

void Runtime::drain() {
    checkTimeout();
    collectLateResults();
    updateRelayStatus();
    for (const auto& item : queue.take()) {
        switch (item.id) {
        case LobbyCreated::id:
        case LobbyEnter::id:
            finish(item);
            break;
        case GameLobbyJoinRequested::id:
            if (item.lobby) events.push_back({LobbyEventType::InviteReceived, item.lobby, item.peer});
            break;
        case LobbyDataUpdate::id:
            if (lobby && item.lobby == lobby && item.status)
                events.push_back({LobbyEventType::MetadataChanged, lobby, item.peer});
            break;
        case LobbyChatUpdate::id:
            if (!lobby || item.lobby != lobby || !item.peer) break;
            membersCacheDirty_ = true;
            if (item.status & 0x1e) { // left, disconnected, kicked or banned
                if (sessions.contains(item.peer)) close(item.peer);
                if (item.peer != local || item.peer == pinnedHost_)
                    events.push_back({LobbyEventType::MemberLeft, lobby, item.peer});
                if (item.peer == local) leave(true);
            } else if (item.status & 1) {
                events.push_back({LobbyEventType::MemberJoined, lobby, item.peer});
            }
            break;
        case P2PSessionRequest::id:
            if (!usingMessages) accept(item.peer);
            break;
        case messageRequest:
            if (usingMessages) accept(item.peer);
            break;
        case messageFailed:
            if (usingMessages) sessionFailed(item.peer);
            break;
        case P2PSessionConnectFail::id:
            if (!usingMessages) sessionFailed(item.peer);
            break;
        }
    }
}

namespace {
template<class Char>
uint64_t parse(std::basic_string_view<Char> line) noexcept {
    const auto space = [](Char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    bool wantId = false;
    while (!line.empty()) {
        if (space(line.front())) {
            line.remove_prefix(1);
            continue;
        }
        bool quoted = false;
        size_t n = 0;
        while (n < line.size() && (quoted || !space(line[n]))) {
            if (line[n] == '"') quoted = !quoted;
            ++n;
        }
        if (quoted) return 0;
        auto token = line.substr(0, n);
        line.remove_prefix(n);
        if (token.size() >= 2 && token.front() == '"' && token.back() == '"')
            token = token.substr(1, token.size() - 2);
        if (!wantId) {
            constexpr std::string_view flag = "+connect_lobby";
            wantId = std::equal(token.begin(), token.end(), flag.begin(), flag.end());
            continue;
        }
        uint64_t id = 0;
        for (Char c : token) {
            if (c < '0' || c > '9') return 0;
            const auto digit = static_cast<uint64_t>(c - '0');
            if (id > (UINT64_MAX - digit) / 10) return 0;
            id = id * 10 + digit;
        }
        return id;
    }
    return 0;
}
} // namespace

Lobby::Lobby(std::unique_ptr<Runtime> runtime) : runtime_(std::move(runtime)) {}
Lobby::~Lobby() {
    // Steam holds raw pointers into Runtime and its Messages object. An
    // off-thread destructor cannot unregister them or wait for dispatch.
    if (!runtime_->onOwnerThread() && !runtime_->shutDown_ && !runtime_->listeners.empty()) {
        (void)runtime_.release();
        wrongThreadDetaches.fetch_add(1, std::memory_order_relaxed);
    }
}
uint64_t Lobby::wrongThreadLeakCount() noexcept {
    return wrongThreadDetaches.load(std::memory_order_relaxed);
}
bool Lobby::isValid() const noexcept { return runtime_->active(); }
void Lobby::shutdown() { runtime_->shutdown(); }
void Lobby::setPendingTimeoutMs(uint32_t timeoutMs) {
    if (isValid() && !runtime_->pendingCallHandle_)
        runtime_->pendingTimeout = std::chrono::milliseconds(timeoutMs);
}
void Lobby::setClockForTesting(Clock::time_point (*now)()) {
    if (isValid() && !runtime_->pendingCallHandle_) runtime_->now = now ? now : &Clock::now;
}
uint64_t Lobby::parseConnectLobby(std::wstring_view line) noexcept { return parse(line); }
uint64_t Lobby::parseConnectLobby(std::string_view line) noexcept { return parse(line); }

bool Lobby::createLobby(uint32_t maxMembers, const std::string& versionTag) {
    auto& r = *runtime_;
    if (!isValid() || r.lobby || r.pendingCallHandle_ || !maxMembers || maxMembers > kMaxPartySize ||
        versionTag.find('\0') != std::string::npos) return false;
    r.version = versionTag;
    constexpr int friendsOnly = 1;
    const auto call = r.api.create(r.api.matchmaking, friendsOnly, static_cast<int>(maxMembers));
    if (!call) return false;
    r.track(r.created, call, 0);
    return true;
}

bool Lobby::joinLobby(uint64_t id) {
    auto& r = *runtime_;
    if (!isValid() || r.lobby || r.pendingCallHandle_ || !id) return false;
    const auto call = r.api.join(r.api.matchmaking, id);
    if (!call) return false;
    r.track(r.entered, call, id);
    return true;
}

void Lobby::leaveLobby() {
    if (isValid()) runtime_->leave(true);
}

bool Lobby::openInviteOverlay() {
    if (!isInLobby()) return false;
    runtime_->api.invite(runtime_->api.friends, lobbyId());
    return true;
}

bool Lobby::setMetadata(const std::string& key, const std::string& value) {
    const auto& api = runtime_->api;
    return isHost() && !key.empty() && key != backendKey && key.find('\0') == std::string::npos &&
           value.find('\0') == std::string::npos &&
           api.setData(api.matchmaking, lobbyId(), key.c_str(), value.c_str());
}

std::string Lobby::getMetadata(const std::string& key) const {
    if (!isInLobby() || key.empty() || key.find('\0') != std::string::npos) return {};
    const auto& api = runtime_->api;
    const auto* value = api.getData(api.matchmaking, lobbyId(), key.c_str());
    return value ? value : "";
}

bool Lobby::isInLobby() const { return lobbyId() != 0; }
bool Lobby::isHost() const { return isInLobby() && hostPeerId() == runtime_->local; }
uint64_t Lobby::lobbyId() const { return isValid() ? runtime_->lobby : 0; }

PeerId Lobby::hostPeerId() const {
    return isInLobby() ? runtime_->pinnedHost_ : 0;
}

std::vector<PeerId> Lobby::members() const {
    const auto& api = runtime_->api;
    std::vector<PeerId> result;
    const int count = isInLobby() ? api.count(api.matchmaking, lobbyId()) : 0;
    for (int i = 0; i < count; ++i)
        if (auto peer = api.member(api.matchmaking, lobbyId(), i)) result.push_back(peer);
    return result;
}

size_t Lobby::pollEvents(std::vector<LobbyEvent>& out) {
    if (!isValid()) return 0;
    runtime_->drain();
    auto& events = runtime_->events;
    const auto n = events.size();
    out.insert(out.end(), std::make_move_iterator(events.begin()), std::make_move_iterator(events.end()));
    events.clear();
    return n;
}

} // namespace ddcoop::platform::steam_detail
