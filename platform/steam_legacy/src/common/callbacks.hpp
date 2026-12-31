#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace ddcoop::platform::steam_detail {

using SteamAPICall_t = uint64_t;

#pragma pack(push, 8)
// Keep declaration order. MSVC reverses the two overloaded Run slots.
// A virtual destructor here would break Steam's callback ABI.
struct CCallbackBase {
    virtual void Run(void*) = 0;
    virtual void Run(void*, bool, SteamAPICall_t) = 0;
    virtual int GetCallbackSizeBytes() = 0;
    uint8_t m_nCallbackFlags{};
    int m_iCallback{};

protected:
    ~CCallbackBase() = default;
};
static_assert(sizeof(CCallbackBase) == (sizeof(void*) == 4 ? 12 : 16));
static_assert(offsetof(CCallbackBase, m_nCallbackFlags) == sizeof(void*));
static_assert(offsetof(CCallbackBase, m_iCallback) == sizeof(void*) + 4);

struct LobbyCreated {
    static constexpr int id = 513;
    int result;
    uint64_t lobby;
};
struct LobbyEnter {
    static constexpr int id = 504;
    uint64_t lobby;
    uint32_t permissions;
    bool locked;
    uint32_t response;
};
struct LobbyChatUpdate {
    static constexpr int id = 506;
    uint64_t lobby, changed, actor;
    uint32_t flags;
};
struct LobbyDataUpdate {
    static constexpr int id = 505;
    uint64_t lobby, member;
    uint8_t success;
};
// CSteamID itself is byte-packed in the SDK, unlike uint64 lobby fields.
#pragma pack(push, 1)
struct GameLobbyJoinRequested {
    static constexpr int id = 333;
    uint64_t lobby, inviter;
};
struct P2PSessionRequest {
    static constexpr int id = 1202;
    uint64_t remote;
};
struct P2PSessionConnectFail {
    static constexpr int id = 1203;
    uint64_t remote;
    uint8_t error;
};
#pragma pack(pop)

static_assert(sizeof(LobbyCreated) == 16 && offsetof(LobbyCreated, lobby) == 8);
static_assert(sizeof(LobbyEnter) == 24 && offsetof(LobbyEnter, response) == 16);
static_assert(sizeof(LobbyChatUpdate) == 32 && offsetof(LobbyChatUpdate, flags) == 24);
static_assert(sizeof(LobbyDataUpdate) == 24 && offsetof(LobbyDataUpdate, success) == 16);
static_assert(sizeof(GameLobbyJoinRequested) == 16);
static_assert(sizeof(P2PSessionRequest) == 8 && sizeof(P2PSessionConnectFail) == 9);

struct Signal {
    int id;
    uint64_t lobby{};
    uint64_t peer{};
    uint32_t status{};
    bool ioFailure{};
    SteamAPICall_t call{};
};

struct RetiredCall {
    SteamAPICall_t call;
    int id;
    bool operator==(const RetiredCall&) const = default;
};

inline Signal signal(const LobbyCreated& p) { return {p.id, p.lobby, 0, static_cast<uint32_t>(p.result)}; }
inline Signal signal(const LobbyEnter& p) { return {p.id, p.lobby, 0, p.response}; }
inline Signal signal(const LobbyChatUpdate& p) { return {p.id, p.lobby, p.changed, p.flags}; }
inline Signal signal(const LobbyDataUpdate& p) { return {p.id, p.lobby, p.member, p.success}; }
inline Signal signal(const GameLobbyJoinRequested& p) { return {p.id, p.lobby, p.inviter}; }
inline Signal signal(const P2PSessionRequest& p) { return {p.id, 0, p.remote}; }
inline Signal signal(const P2PSessionConnectFail& p) { return {p.id, 0, p.remote, p.error}; }

// Copy only scalar fields. No Steam calls, user handlers or borrowed payloads
// cross the callback boundary. Release the lock before doing any Steam work.
class Inbox {
public:
    template<class T>
    void enqueue(T* data, bool failed, SteamAPICall_t call = 0) noexcept {
        try {
            Signal item = failed || !data ? Signal{T::id} : signal(*data);
            item.ioFailure = failed || !data;
            item.call = call;
            if constexpr (T::id == LobbyChatUpdate::id) {
                membersDirty_.store(true, std::memory_order_release);
            }
            std::lock_guard lock(mutex_);
            items_.push_back(item);
        } catch (...) {
            // Never unwind through the host's Steam dispatcher.
        }
    }

    // A dispatch can race unregistration. Move the token under the same
    // lock that a late Run uses to claim it. Never call Steam under this lock.
    SteamAPICall_t retire(std::atomic_ref<SteamAPICall_t> handle, int id) {
        std::lock_guard lock(mutex_);
        const auto call = handle.exchange(0);
        if (call) retired_.push_back({call, id});
        return call;
    }

    bool claim(RetiredCall result) {
        std::lock_guard lock(mutex_);
        const auto it = std::find(retired_.begin(), retired_.end(), result);
        if (it == retired_.end()) return false;
        retired_.erase(it);
        return true;
    }

    std::vector<RetiredCall> retired() {
        std::lock_guard lock(mutex_);
        return retired_;
    }

    std::vector<Signal> take() {
        std::vector<Signal> batch;
        std::lock_guard lock(mutex_);
        batch.swap(items_);
        return batch;
    }

    bool consumeMembersDirty() noexcept {
        return membersDirty_.exchange(false, std::memory_order_acq_rel);
    }

private:
    std::mutex mutex_;
    std::vector<Signal> items_;
    std::vector<RetiredCall> retired_;
    std::atomic<bool> membersDirty_{false};
};

template<class T>
struct Callback final : CCallbackBase {
    explicit Callback(Inbox& inbox) : queue(inbox) { m_iCallback = T::id; }
    void Run(void* p) override { queue.enqueue(static_cast<T*>(p), false); }
    void Run(void* p, bool failed, SteamAPICall_t) override {
        queue.enqueue(static_cast<T*>(p), failed);
    }
    int GetCallbackSizeBytes() override { return sizeof(T); }
    Inbox& queue;
};

template<class T>
struct CCallResult final : CCallbackBase {
    explicit CCallResult(Inbox& inbox) : m_pObj(&inbox) { m_iCallback = T::id; }

    void Run(void* p) override { Run(p, false, handle().load()); }
    void Run(void* p, bool failed, SteamAPICall_t call) override {
        if (!call) return;
        auto expected = call;
        if (!handle().compare_exchange_strong(expected, 0) && !m_pObj->claim({call, T::id})) return;
        (m_pObj->*m_Func)(static_cast<T*>(p), failed, call);
    }
    int GetCallbackSizeBytes() override { return sizeof(T); }

    std::atomic_ref<SteamAPICall_t> handle() { return std::atomic_ref(m_hAPICall); }

    SteamAPICall_t m_hAPICall{};
    Inbox* m_pObj;
    void (Inbox::*m_Func)(T*, bool, SteamAPICall_t) = &Inbox::enqueue<T>;
};
#pragma pack(pop)

using CreateResult = CCallResult<LobbyCreated>;
static_assert(sizeof(CreateResult) == (sizeof(void*) == 4 ? 32 : 40));
static_assert(sizeof(CCallResult<LobbyEnter>) == sizeof(CreateResult));
static_assert(offsetof(CreateResult, m_hAPICall) == 16);
static_assert(offsetof(CreateResult, m_pObj) == 24);
static_assert(offsetof(CreateResult, m_Func) == 24 + sizeof(void*));
static_assert(alignof(CreateResult) == 8);

} // namespace ddcoop::platform::steam_detail
