#include "dd2_gameplay_hooks.hpp"
#include "tdb_probe.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <format>
#include <mutex>
#include <utility>

namespace ddcoop::dd2 {
namespace {
using sdk::Object;
using sdk::Type;
using Address = unsigned long long;
constexpr int pass = REFRAMEWORK_HOOK_CALL_ORIGINAL;
enum class Role { Idle, Host, Guest };
std::atomic<Role> role{};
std::atomic_bool playing{};
std::atomic<uint32_t> hostPlayerCharaId{};
std::mutex queueMutex;
Dd2GameplayHooks::Observations pending;
struct Expected { int32_t id, count; uint64_t expireMs; };
std::deque<Expected> ledger;
thread_local unsigned pickupDepth{}, expDepth{}, subtitleDepth{};
thread_local unsigned talkDepth{};
thread_local std::array<bool, 32> blocked{};
sdk::Method charaId{}, shop{}, inn{}, quest{};

uint32_t number(void* arg) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg)); }

// Large value arguments in the Windows x64 hook ABI are pointers to unboxed copies.
// Reject unreadable arguments without dereferencing an address from a hook directly.
template<class T>
bool copyArgument(void* address, T& value) noexcept {
    SIZE_T bytes{};
    return address && ReadProcessMemory(GetCurrentProcess(), address, &value, sizeof(value), &bytes) &&
           bytes == sizeof(value);
}

int pickup(int argc, void** argv, Type*, Address) noexcept {
    ++pickupDepth;
    if (pickupDepth != 1 || replicatedGrantDepth || role == Role::Idle ||
        !argv || argc < 6 || !argv[1]) return pass;
    try {
        const int32_t id = static_cast<int32_t>(number(argv[2]));
        const int32_t count = static_cast<int32_t>(number(argv[3]));
        if (id < 1 || count < 1 || count > 99) return pass;
        std::array<std::byte, 40> option{};
        if (!copyArgument(argv[5], option)) return pass;
        uint32_t event{};
        std::memcpy(&event, option.data() + 0x20, sizeof(event));
        if (event != 2 && event != 4 && event != 16 && !(event == 1 && playing)) return pass;
        std::lock_guard lock(queueMutex);
        const auto now = GetTickCount64();
        std::erase_if(ledger, [now](const auto& entry) { return entry.expireMs <= now; });
        for (auto it = ledger.begin(); it != ledger.end(); ++it) {
            if (it->id == id && it->count == count) {
                ledger.erase(it);
                return pass;
            }
        }
        if (role != Role::Idle && pending.pickups.size() < 256) pending.pickups.push_back({id, count, event});
    } catch (...) {}
    return pass;
}

void afterPickup(void**, Type, Address) noexcept {
    if (pickupDepth) --pickupDepth;
}

template<bool IsKill>
int experienceStatic(int argc, void** argv, Type*, Address) noexcept {
    ++expDepth;
    constexpr int minArgs = IsKill ? 5 : 4;
    const uint32_t localId = hostPlayerCharaId.load();
    if (replicatedExpDepth || role != Role::Host || !localId || !argv || argc < minArgs) return pass;
    try {
        if (number(argv[1]) != localId) return pass;
        const auto xp = number(argv[2]), dcp = number(argv[3]);
        const bool isKill = IsKill && argv[4] != nullptr;
        logLine(std::format("event=dd2_exp_hook depth={} charaId={} xp={} dcp={} kill={}",
                            expDepth, localId, xp, dcp, isKill));
        if (expDepth != 1 || xp > INT32_MAX || dcp > INT32_MAX || (!xp && !dcp)) return pass;
        std::lock_guard lock(queueMutex);
        if (role == Role::Host && pending.rewards.size() < 128)
            pending.rewards.push_back({xp, dcp, isKill});
    } catch (...) {}
    return pass;
}

void afterExperience(void**, Type, Address) noexcept {
    if (expDepth) --expDepth;
}

// This decision is synchronous. Use only pre-resolved metadata and this invocation's objects,
// never the update thread's caches or a retained manager pointer.
template<class T>
std::optional<T> query(sdk::Method method, Object self, std::span<void*> args = {}) {
    const auto* api = reframework::API::get()->sdk();
    if (!method || !self || !api->managed_object->is_managed_object(self)) return {};
    const auto type = api->managed_object->get_type_definition(self);
    const auto owner = api->method->get_declaring_type(method);
    if (!type || (type != owner && !api->type_definition->is_derived_from(type, owner))) return {};
    alignas(128) reframework::InvokeRet out{};
    if (api->method->invoke(method, self, args.data(), static_cast<unsigned>(args.size_bytes()), &out, sizeof(out))
        != REFRAMEWORK_ERROR_NONE || out.exception_thrown) return {};
    T result{};
    std::memcpy(&result, out.bytes.data(), sizeof(result));
    return result;
}

int canTalk(int argc, void** argv, Type*, Address) noexcept {
    const auto index = talkDepth++;
    if (index >= blocked.size()) return pass;
    blocked[index] = false;
    if (role != Role::Guest || !argv || argc < 3) return pass;
    try {
        const auto id = query<uint32_t>(charaId, static_cast<Object>(argv[2]));
        const auto manager = static_cast<Object>(argv[1]);
        if (!id || !*id) return pass;
        void* args[]{reinterpret_cast<void*>(static_cast<uintptr_t>(*id))};
        if (query<int32_t>(shop, manager, args).value_or(1) > 0 ||
            query<Object>(inn, manager, args) != nullptr ||
            !query<uint8_t>(quest, manager, args).value_or(0)) return pass;
        blocked[index] = true;
        return REFRAMEWORK_HOOK_SKIP_ORIGINAL;
    } catch (...) { return pass; }
}

void afterTalk(void** result, Type, Address) noexcept {
    if (talkDepth && --talkDepth < blocked.size() && blocked[talkDepth] && result) *result = nullptr;
}

template<bool end>
int subtitle(int argc, void** argv, Type*, Address) noexcept {
    if constexpr (!end) {
        if (++subtitleDepth != 1) return pass;
    }
    if (role == Role::Idle || (end && role != Role::Host) || !argv || argc < (end ? 4 : 16)) return pass;
    try {
        DialogueEventMsg line;
        line.kind = end ? 1 : 0;
        if (!copyArgument(argv[end ? 2 : 4], line.messageGuid)) return pass;
        if constexpr (!end) {
            line.speakerCharaId = number(argv[3]);
            line.voiceTriggerId = number(argv[9]);
        }
        uint32_t hash = 2166136261u;
        for (auto byte : line.messageGuid) hash = (hash ^ byte) * 16777619u;
        line.conversationId = hash ? hash : 1;
        std::lock_guard lock(queueMutex);
        // Compare only numeric identities on UpdateBehavior. Never dereference a saved hook argument.
        const auto container = end ? uintptr_t{} : reinterpret_cast<uintptr_t>(argv[12]);
        if ((role == Role::Host || (role == Role::Guest && container && line.voiceTriggerId)) &&
            pending.dialogue.size() < 128) pending.dialogue.push_back({std::move(line), container});
    } catch (...) {}
    return pass;
}

void afterSubtitle(void**, Type, Address) noexcept {
    if (subtitleDepth) --subtitleDepth;
}
} // namespace

void Dd2GameplayHooks::install() {
    if (installedCount() || !sdk::tdbReady()) return;
    const auto* api = reframework::API::get()->sdk();
    size_t next{};
    const auto add = [&](const char* owner, const char* signature, const char* result, REFPreHookFn pre,
                         REFPostHookFn post = nullptr) {
        auto& hook = hooks_.at(next++);
        hook.method = sdk::findMethod(owner, signature, result);
        if (hook.method) hook.id = api->functions->add_hook(hook.method, pre, post, false);
        logLine(std::format("event=dd2_gameplay_hook method={}::{} installed={}", owner, signature, hook.id != 0));
    };

    const auto* types = api->type_definition;
    const auto option = sdk::findType("app.ItemDefine.GetItemOption");
    const auto field = option ? types->find_field(option, "EventType") : nullptr;
    const auto event = sdk::findType("app.ItemManager.GetItemEventType");
    if (field && event && types->is_valuetype(option) && types->get_valuetype_size(option) == 40 &&
        api->field->get_type(field) == event && types->get_valuetype_size(event) == 4 &&
        api->field->get_offset_from_base(field) == 0x30 && api->field->get_offset_from_fieldptr(field) == 0x20) {
        add("app.ItemManager", "getItem(System.Int32,System.Int32,app.Character,app.ItemDefine.GetItemOption)",
            "System.Void", pickup, afterPickup);
        add("app.ItemManager", "getItem(System.Int32,System.Int32,app.CharacterID,app.ItemDefine.GetItemOption)",
            "System.Void", pickup, afterPickup);
    } else logLine("error=dd2_item_option_layout");
    const auto addStatic = [&](const char* owner, const char* signature, const char* result, REFPreHookFn pre,
                               REFPostHookFn post = nullptr) {
        auto& hook = hooks_.at(next++);
        hook.method = sdk::findStaticMethod(owner, signature, result);
        if (hook.method) hook.id = api->functions->add_hook(hook.method, pre, post, false);
        logLine(std::format("event=dd2_gameplay_hook method={}::{} installed={}", owner, signature, hook.id != 0));
    };
    addStatic("app.ExpDispenser", "addExpAndJobPoint(app.CharacterID,System.Int32,System.Int32)",
              "System.Void", experienceStatic<false>, afterExperience);
    addStatic("app.ExpDispenser", "addExpAndJobPoint(app.CharacterID,System.Int32,System.Int32,app.Character)",
              "System.Void", experienceStatic<true>, afterExperience);

    constexpr auto talk = "app.TalkEventManager";
    charaId = sdk::findMethod("app.Character", "get_CharaID()", "app.CharacterID");
    shop = sdk::findMethod(talk, "getShopId(app.CharacterID)", "System.Int32");
    inn = sdk::findMethod(talk, "getInnParam(app.CharacterID)", "app.NpcShopInnParam");
    quest = sdk::findMethod(talk, "isQuestTalkEventInteractableCharacter(app.CharacterID)", "System.Boolean");
    add(talk, "canTalkEventInteract(app.Character)", "System.Boolean", canTalk, afterTalk);

    const auto guid = sdk::findType("System.Guid");
    if (!guid || types->get_valuetype_size(guid) != sizeof(sdk::Guid)) {
        logLine("error=dd2_guid_layout");
        return;
    }
    for (auto name : {"addTalkSubtitleEventMessage", "addTalkSubtitleMessage"}) {
        const auto signature = std::string(name) +
            "(via.GameObject,app.CharacterID,System.Guid,via.gui.GenderType,via.gui.GenderType,System.Boolean,"
            "System.Boolean,System.UInt32,System.Single,app.WwiseVoiceController,app.WwiseContainerApp,"
            "System.Action`1<soundlib.SoundManager.RequestInfo>,System.Action`1<soundlib.SoundManager.RequestInfo>,System.Boolean)";
        add("app.GuiManager", signature.c_str(), "System.Boolean", subtitle<false>, afterSubtitle);
    }
    add("app.GuiManager", "endTalkSubtitleEvent(System.Guid,app.WwiseContainerApp)", "System.Void", subtitle<true>);
}

size_t Dd2GameplayHooks::installedCount() const noexcept {
    return static_cast<size_t>(std::ranges::count_if(hooks_, [](const Hook& hook) { return hook.id != 0; }));
}

void Dd2GameplayHooks::uninstall() noexcept {
    role = Role::Idle;
    for (auto& hook : hooks_) {
        if (!hook.id) continue;
        try {
            const auto* functions = reframework::API::get()->sdk()->functions;
            if (!functions || !functions->remove_hook) return;
            // REFramework's remove_hook returns void. Retain the ID on failure for another attempt.
            functions->remove_hook(hook.method, hook.id);
            hook = {};
        } catch (...) { logLine("error=dd2_gameplay_unhook"); }
    }
}

void Dd2GameplayHooks::setSession(bool active, bool host, bool inPlay) {
    playing = active && inPlay;
    const auto next = !active ? Role::Idle : host ? Role::Host : Role::Guest;
    if (next == Role::Host && inPlay) {
        hostPlayerCharaId = sdk::characterId(sdk::manualPlayer()).value_or(0);
    }
    if (role.exchange(next) != next) {
        std::lock_guard lock(queueMutex);
        ledger.clear();
        pending = {};
        if (next != Role::Host) hostPlayerCharaId = 0;
    }
}

Dd2GameplayHooks::Observations Dd2GameplayHooks::drain() {
    std::lock_guard lock(queueMutex);
    return std::exchange(pending, {});
}

void Dd2GameplayHooks::expectGrant(int32_t id, int32_t count) {
    std::lock_guard lock(queueMutex);
    if (ledger.size() >= 128) ledger.pop_front();
    ledger.push_back({id, count, GetTickCount64() + 350});
}

} // namespace ddcoop::dd2
