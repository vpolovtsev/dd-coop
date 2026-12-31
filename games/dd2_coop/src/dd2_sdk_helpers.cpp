#include "dd2_sdk_helpers.hpp"
#include "tdb_probe.hpp"
#include "dd2_gameplay_hooks.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <format>
#include <map>
#include <tuple>
#include <unordered_map>

namespace ddcoop::dd2::sdk {
namespace {

thread_local unsigned updateDepth{};
thread_local Object enemyArray{};
thread_local std::vector<Object> enemySlots;
thread_local std::vector<Object> liveSlots;
thread_local uint64_t frameMs{};
struct VelocityHistory {
    Vec3 position{}, velocity{};
    uint64_t ms{};
};
thread_local std::unordered_map<uintptr_t, VelocityHistory> motionHistory;

const REFrameworkSDKData& api() {
    return *reframework::API::get()->sdk();
}

std::string fullName(Type type) {
    if (!type) return {};
    char name[512]{};
    unsigned length{};
    if (api().type_definition->get_full_name(type, name, sizeof(name), &length) != REFRAMEWORK_ERROR_NONE ||
        length > sizeof(name)) return {};
    if (length && name[length - 1] == '\0') --length;
    return {name, length};
}

bool matches(Method method, Type owner, std::string_view signature, std::string_view result, bool isStatic) {
    const auto* m = api().method;
    if (!method || m->is_static(method) != isStatic || m->get_declaring_type(method) != owner) return false;
    const auto* name = m->get_name(method);
    if (!name || signature.substr(0, signature.find('(')) != name ||
        fullName(m->get_return_type(method)) != result) return false;

    constexpr unsigned kMaxMethodParameters = 32;
    const auto count = m->get_num_params(method);
    REFrameworkMethodParameter params[kMaxMethodParameters]{};
    unsigned char modifiers[kMaxMethodParameters]{};
    unsigned written{};
    if (count > std::size(params)) return false;
    if (count) {
        if (m->get_params(method, params, sizeof(params), &written) != REFRAMEWORK_ERROR_NONE ||
            written != count) return false;
        if (m->get_param_modifiers &&
            (m->get_param_modifiers(method, modifiers, sizeof(modifiers), &written) != REFRAMEWORK_ERROR_NONE ||
             written != count || std::ranges::any_of(modifiers, [](auto v) { return v != 0; }))) return false;
    }
    std::string actual{name};
    actual += '(';
    for (unsigned i = 0; i < count; ++i) {
        if (i) actual += ',';
        actual += fullName(params[i].t);
    }
    return actual + ')' == signature;
}

Method resolve(Type owner, const char* signature, const char* result, bool isStatic = false) {
    if (!owner) return nullptr;
    const auto* types = api().type_definition;
    const std::string_view spec(signature);
    const std::string name(spec.substr(0, spec.find('(')));
    auto method = types->find_method(owner, name.c_str());
    if (matches(method, owner, spec, result, isStatic)) return method;
    // A bare-name lookup may choose another overload.
    const auto exact = types->find_method(owner, signature);
    if (matches(exact, owner, spec, result, isStatic)) return exact;
    const auto count = types->get_num_methods(owner);
    if (!count || count > 65536) return nullptr;
    std::vector<Method> candidates(count);
    unsigned written{};
    if (types->get_methods(owner, candidates.data(), static_cast<unsigned>(count * sizeof(Method)), &written) !=
        REFRAMEWORK_ERROR_NONE || written != count) return nullptr;
    for (auto candidate : candidates) {
        if (matches(candidate, owner, spec, result, isStatic)) return candidate;
    }
    return nullptr;
}

bool instanceOf(Object object, Type expected) {
    if (!object || !expected || !api().managed_object->is_managed_object(object)) return false;
    const auto actual = api().managed_object->get_type_definition(object);
    return actual && (actual == expected || api().type_definition->is_derived_from(actual, expected));
}

struct TransformMethods {
    Method position{}, setPosition{}, rotation{}, setRotation{}, safeWarp{};
    bool universal{};
};
TransformMethods transform;
std::unordered_map<uint32_t, uint64_t> lastWarpMs;

void* slot(uint32_t v) { return reinterpret_cast<void*>(static_cast<uintptr_t>(v)); }
void* scalar(float v) { return slot(std::bit_cast<uint32_t>(v)); }

bool call(Object obj, const char* owner, const char* signature, std::span<void*> args = {}) {
    reframework::InvokeRet ignored{};
    return invokeMethod(findMethod(owner, signature, "System.Void"), obj, ignored, args);
}
uint64_t warpCount{};

constexpr auto kFlow = "app.MainFlowManager";
constexpr auto kPawn = "app.PawnManager";
constexpr auto kEnemy = "app.Ch200000";
constexpr auto kEnemyManager = "app.EnemyManager";
constexpr auto kCharacterList = "System.Collections.Generic.List`1<app.Character>";
constexpr auto kIds = "System.Collections.Generic.List`1<app.CharacterID>";
constexpr auto kQuest = "app.QuestManager";
constexpr auto kQuestIds = "System.Collections.Generic.List`1<app.QuestDefine.ID>";
constexpr auto kItems = "app.ItemManager";
struct GameMethods {
    Method originalMaxHp{}, reducedMaxHp{}, originalHpRatio{}, hit{}, staminaManager{};
    Method hitHp{}, currentHp{}, stamina{}, currentStamina{};
    Method hp{}, step{}, characterId{}, savedParty{}, count{}, item{};
    Method weaponJob{}, rightWeapon{}, leftWeapon{};
    Method allEnemies{}, isDead{}, setHp{};
    Method addExp{}, expNotice{}, goldNotice{}, itemNotice{};
    Method getItem{}, itemData{}, getEnable{};
    Method pawnWarp{}, moveTarget{}, currentTargetMovePos{}, activeOrder{}, setActiveOrder{}, updateActiveOrder{};
    std::optional<uint32_t> comeOrder;
    Method motion{}, layer{}, motionId{}, bankId{}, layerCount{}, hasMotion{}, frame{}, speed{}, endFrame{};
    Method change{}, changeBlended{}, setFrame{}, setSpeed{}, loop{}, running{}, blend{}, setBlend{};
    Method stopUpdate{}, interp{}, componentEnabled{};
    Method rootMotion{}, setRootMotion{}, climb{}, climbOrStand{}, comeback{};
    std::optional<uint32_t> blendMode, blendCurve, rootOff;
    Method activeQuests{}, questResult{}, clearCount{}, questCount{}, questItem{};
    Method playing{}, inGame{}, title{}, flowPhase{}, titleEnvComplete{};
    Method uiTitleUpdate{}, uiTitleLatest{}, uiTitleSetFlow{};
    Method autosave{}, checkSaveValid{}, isSlotManual{}, online{};
    bool idsVerified{};
};
GameMethods game;

struct alignas(16) Vector { float x, y, z, padding; };
struct alignas(16) Position { double x, y, z, padding; };

static_assert(sizeof(Position) == 32 && sizeof(Vector) == 16 && sizeof(Quat) == 16);

std::optional<Position> readPosition(Object object) {
    if (transform.universal) return read<Position>(transform.position, object);
    const auto p = read<Vec3>(transform.position, object);
    if (!p) return std::nullopt;
    return Position{p->x, p->y, p->z, 0};
}

bool finite(Vec3 v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

std::optional<float> readFloat(Method method, Object self) {
    if (!self || !method) return std::nullopt;
    const auto* m = api().method;
    if (!onUpdate() || !api().functions->get_vm_context || !m->get_function ||
        m->get_num_params(method) != 0 || !instanceOf(self, m->get_declaring_type(method))) {
        return std::nullopt;
    }
    using Fn = float (*)(REFrameworkVMContextHandle, Object);
    const auto fn = reinterpret_cast<Fn>(m->get_function(method));
    const auto vm = api().functions->get_vm_context();
    const auto hasException = api().vm_context->has_exception;
    if (!fn || !vm || !hasException || hasException(vm)) return std::nullopt;
    const float value = fn(vm, self);
    if (hasException(vm)) {
        static std::atomic_flag logged;
        if (!logged.test_and_set()) logLine("error=dd2_float_getter_exception");
        // The SDK does not expose the prior reference count required for cleanup.
        return std::nullopt;
    }
    if (std::isfinite(value)) return value;
    return std::nullopt;
}

std::optional<float> readNonNeg(Method method, Object self) {
    const auto value = readFloat(method, self);
    if (value && *value >= 0.0f) return value;
    return std::nullopt;
}

template <typename Fn, typename... Args>
bool invokeDirectVoid(Method method, Object self, unsigned expectedParams, const char* errTag, Args... args) {
    if (!self || !method) return false;
    const auto* m = api().method;
    if (!onUpdate() || !api().functions->get_vm_context || !m->get_function || m->is_static(method) ||
        m->get_num_params(method) != expectedParams || !instanceOf(self, m->get_declaring_type(method))) {
        return false;
    }
    const auto fn = reinterpret_cast<Fn>(m->get_function(method));
    const auto vm = api().functions->get_vm_context();
    const auto hasException = api().vm_context->has_exception;
    if (!fn || !vm || !hasException || hasException(vm)) return false;
    fn(vm, self, args...);
    if (hasException(vm)) {
        static std::atomic_flag logged;
        if (!logged.test_and_set()) logLine(errTag);
        return false;
    }
    return true;
}

bool writeFloat(Method method, Object self, float value) {
    if (!std::isfinite(value)) return false;
    using Fn = void (*)(REFrameworkVMContextHandle, Object, float);
    return invokeDirectVoid<Fn>(method, self, 1, "error=dd2_float_setter_exception", value);
}

bool writeFloatBool(Method method, Object self, float a, bool b) {
    if (!std::isfinite(a)) return false;
    using Fn = void (*)(REFrameworkVMContextHandle, Object, float, bool);
    return invokeDirectVoid<Fn>(method, self, 2, "error=dd2_float_bool_setter_exception", a, b);
}

bool callChangeMotionBlended(Method method, Object self, uint32_t bank, uint32_t mot, float startFrame,
                             float interpFrame, uint32_t mode, uint32_t curve) {
    if (!std::isfinite(startFrame) || !std::isfinite(interpFrame)) return false;
    using Fn = void (*)(REFrameworkVMContextHandle, Object, uint32_t, uint32_t, float, float, uint32_t, uint32_t);
    return invokeDirectVoid<Fn>(method, self, 6, "error=dd2_change_motion_blended_exception",
                                bank, mot, startFrame, interpFrame, mode, curve);
}

bool callChangeMotionSimple(Method method, Object self, uint32_t bank, uint32_t mot, float startFrame) {
    if (!std::isfinite(startFrame)) return false;
    using Fn = void (*)(REFrameworkVMContextHandle, Object, uint32_t, uint32_t, float);
    return invokeDirectVoid<Fn>(method, self, 3, "error=dd2_change_motion_simple_exception",
                                bank, mot, startFrame);
}

uint32_t seekLogCount{};
uint32_t changeLogCount{};

bool validRotation(Quat q) {
    const auto norm = q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w;
    return norm > 0.9f && norm < 1.1f;
}

} // namespace

UpdateScope::UpdateScope() noexcept {
    if (++updateDepth == 1) {
        frameMs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }
}
UpdateScope::~UpdateScope() {
    if (--updateDepth == 0 && enemyArray) {
        enemySlots.clear();
        liveSlots.clear();
        api().managed_object->release(enemyArray);
        enemyArray = nullptr;
    }
}
bool onUpdate() noexcept { return updateDepth != 0; }

bool tdbReady() {
    if (!onUpdate()) return false;
    const auto tdb = api().functions->get_tdb();
    return tdb && api().tdb->get_num_types(tdb) != 0;
}

// Only metadata survives an update. REFramework guarantees stable TDB handles.
Type findType(const char* name) {
    if (!onUpdate()) return nullptr;
    static std::map<std::string, Type, std::less<>> cache;
    if (const auto it = cache.find(name); it != cache.end()) return it->second;
    const auto tdb = api().functions->get_tdb();
    const auto type = tdb ? api().tdb->find_type(tdb, name) : nullptr;
    if (type) cache.emplace(name, type);
    return type;
}

static Method declaredMethod(Type owner, const char* signature, const char* result) {
    if (!owner) return nullptr;
    using Key = std::tuple<Type, std::string, std::string>;
    static std::map<Key, Method, std::less<>> cache;
    const auto key = std::tuple{owner, std::string_view(signature), std::string_view(result)};
    if (const auto it = cache.find(key); it != cache.end()) return it->second;
    auto method = resolve(owner, signature, result);
    cache.emplace(Key{owner, signature, result}, method);
    return method;
}

Method findMethod(const char* type, const char* signature, const char* result) {
    return declaredMethod(findType(type), signature, result);
}

Method findStaticMethod(const char* type, const char* signature, const char* result) {
    const auto owner = findType(type);
    if (!owner) return nullptr;
    using Key = std::tuple<Type, std::string, std::string>;
    static std::map<Key, Method, std::less<>> cache;
    const auto key = std::tuple{owner, std::string_view(signature), std::string_view(result)};
    if (const auto it = cache.find(key); it != cache.end()) return it->second;
    auto method = resolve(owner, signature, result, true);
    cache.emplace(Key{owner, signature, result}, method);
    return method;
}

Method findInheritedMethod(const char* type, const char* signature, const char* result) {
    auto owner = findType(type);
    if (!owner) return nullptr;
    const auto parent = api().type_definition->get_parent_type;
    for (unsigned depth = 0; owner && depth < 16; ++depth) {
        if (const auto method = declaredMethod(owner, signature, result)) return method;
        owner = parent ? parent(owner) : nullptr;
    }
    return nullptr;
}

Method resolveOnlineErrorInvoke(Object onError) {
    // Hooks can run off the update thread. Use only uncached, read-only TDB queries.
    const auto* objects = api().managed_object;
    if (!onError || !objects || !objects->is_managed_object(onError)) return nullptr;
    const auto type = objects->get_type_definition(onError);
    return type ? resolve(type, "Invoke(app.network.NetworkError.ErrorCause)", "System.Void") : nullptr;
}

Object getManagedSingleton(const char* type) {
    if (!onUpdate()) return nullptr;
    return api().functions->get_managed_singleton(type);
}

bool invokeMethod(Method method, Object self, reframework::InvokeRet& result, std::span<void*> args) {
    if (!onUpdate() || !method) return false;
    const auto* m = api().method;
    // API.h passes thisptr separately from the array of 8-byte argument slots.
    if (args.size() != m->get_num_params(method) || m->is_static(method) != (self == nullptr) ||
        (self && !instanceOf(self, m->get_declaring_type(method)))) return false;
    alignas(128) reframework::InvokeRet out{};
    const auto rc = m->invoke(method, self, args.data(), static_cast<unsigned>(args.size_bytes()), &out, sizeof(out));
    if (rc != REFRAMEWORK_ERROR_NONE || out.exception_thrown) return false;
    result = out;
    return true;
}

Object getObject(Object self, const char* owner, const char* signature, const char* result, std::span<void*> args) {
    if (!self) return nullptr;
    const auto object = read<Object>(findMethod(owner, signature, result), self, args).value_or(nullptr);
    return instanceOf(object, findType(result)) ? object : nullptr;
}

bool isSaveDataManagerBusy() {
    const auto manager = getManagedSingleton("app.SaveDataManager");
    const auto busy = findMethod("app.SaveDataManager", "get_IsBusy()", "System.Boolean");
    // An inconclusive query cannot authorize quitting during startup or a scene change.
    return read<uint8_t>(busy, manager).value_or(1) != 0;
}

namespace {
std::vector<REFrameworkFieldHandle> fieldsOf(Type type);

// The signature dump does not specify literal values. Only accept named constants
// of the exact enum type, including zero-valued literals.
std::optional<uint32_t> enumLiteral(const char* name, std::initializer_list<const char*> choices) {
    const auto type = findType(name);
    const auto* fields = api().field;
    if (!type || !api().type_definition->is_enum(type) || !fields || !fields->get_init_data ||
        !fields->is_literal || !fields->is_static || !fields->get_type || !fields->get_name) return {};
    const auto size = api().type_definition->get_valuetype_size(type);
    if (size != 1 && size != 2 && size != 4) return {};
    const auto literals = fieldsOf(type);
    for (auto choice : choices) {
        for (auto field : literals) {
            if (!field || !fields->is_static(field) || !fields->is_literal(field) ||
                fields->get_type(field) != type) continue;
            const auto label = fields->get_name(field);
            if (!label || _stricmp(label, choice) != 0) continue;
            const auto data = fields->get_init_data(field);
            if (!data) continue;
            uint32_t value{};
            std::memcpy(&value, data, size);
            logLine(std::format("event=dd2_motion_enum type={} literal={} value={}", name, label, value));
            return value;
        }
    }
    logLine(std::format("event=dd2_motion_enum type={} literal=unresolved", name));
    return {};
}
} // namespace

void verifyTransformMethods() {
    const auto check = [](const char* owner, const char* signature, const char* result, bool isStatic = false) {
        const auto method = isStatic ? resolve(findType(owner), signature, result, true)
                                     : findMethod(owner, signature, result);
        logLine(std::format("event=dd2_method method={}::{} return={} verified={}",
                            owner, signature, result, method != nullptr));
        return method;
    };
    const auto sizeOf = [](const char* name) {
        const auto type = findType(name);
        return type ? api().type_definition->get_valuetype_size(type) : 0u;
    };
    const auto enum32 = [&](const char* name) {
        const auto type = findType(name);
        const auto* types = api().type_definition;
        const bool isEnum = type && types->is_enum(type);
        auto underlying = isEnum ? fullName(types->get_underlying_type(type)) : std::string{};
        if (isEnum && (underlying.empty() || underlying == name) && types->find_field) {
            const auto field = types->find_field(type, "value__");
            if (field && !api().field->is_static(field)) underlying = fullName(api().field->get_type(field));
        }
        const auto size = sizeOf(name);
        const bool ok = size == sizeof(uint32_t) && (underlying == "System.Int32" || underlying == "System.UInt32");
        logLine(std::format("event=dd2_enum type={} underlying={} bytes={} verified={}", name, underlying, size, ok));
        return ok;
    };
    constexpr auto owner = "via.Transform";
    const auto universal = check(owner, "get_UniversalPosition()", "via.Position");
    const auto setUniversal = check(owner, "set_UniversalPosition(via.Position)", "System.Void");
    const auto position = check(owner, "get_Position()", "via.vec3");
    const auto setPosition = check(owner, "set_Position(via.vec3)", "System.Void");
    const auto rotation = check(owner, "get_Rotation()", "via.Quaternion");
    const auto setRotation = check(owner, "set_Rotation(via.Quaternion)", "System.Void");
    const auto warp = check(kPawn, "safeWarp(app.Character,via.Position,via.Quaternion)", "System.Void");
    const auto vecSize = sizeOf("via.vec3");
    const auto posSize = sizeOf("via.Position");
    const auto quatSize = sizeOf("via.Quaternion");
    transform = {};
    if (universal && setUniversal && (posSize == 24 || posSize == 32)) {
        transform.universal = true;
        transform.position = universal;
        transform.setPosition = setUniversal;
    } else if (position && (vecSize == 12 || vecSize == 16)) {
        transform.position = position;
        transform.setPosition = setPosition;
    }
    if (quatSize == sizeof(Quat)) {
        transform.rotation = rotation;
        transform.setRotation = setRotation;
        // Origin-relative vec3 coordinates must never be sent to safeWarp.
        if (transform.universal) transform.safeWarp = warp;
    }
    logLine(std::format("event=dd2_transform via.Position={} via.vec3={} via.Quaternion={} usesUniversalPosition={}",
                        posSize, vecSize, quatSize, transform.universal));

    game.hp = check("app.Character", "get_Hp()", "System.Single");
    game.originalMaxHp = check("app.Character", "get_OriginalMaxHp()", "System.Single");
    game.reducedMaxHp = check("app.Character", "get_ReducedMaxHp()", "System.Single");
    game.originalHpRatio = check("app.Character", "get_OriginalHpRatio()", "System.Single");
    game.hit = check("app.Character", "get_Hit()", "app.HitController");
    game.staminaManager = check("app.Character", "get_StaminaManager()", "app.StaminaManager");
    game.hitHp = findInheritedMethod("app.HitController", "get_Hp()", "System.Single");
    game.currentHp = findInheritedMethod("app.HitController", "get_CurrentHp()", "System.Single");
    game.stamina = findInheritedMethod("app.StaminaManager", "get_RemainingAmount()", "System.Single");
    game.currentStamina = findInheritedMethod("app.StaminaManager", "get_MaxValue()", "System.Single");
    game.step = check("app.Character", "get_LocomotionStep()", "app.LocomotionAction.EnumStep");
    if (!enum32("app.LocomotionAction.EnumStep")) game.step = nullptr;
    constexpr auto layerType = "via.motion.TreeLayer";
    game.layerCount = check("via.motion.Motion", "getLayerCount()", "System.UInt32");
    game.hasMotion = check("via.motion.Motion", "hasMotion(System.UInt32,System.UInt32)", "System.Boolean");
    game.rootMotion = check("via.motion.Motion", "get_RootMotion()", "via.motion.RootPlayMode");
    game.setRootMotion = check("via.motion.Motion", "set_RootMotion(via.motion.RootPlayMode)", "System.Void");
    game.rootOff = enumLiteral("via.motion.RootPlayMode", {"None", "Off", "Disabled", "Disable", "Ignore"});
    game.frame = check(layerType, "get_Frame()", "System.Single");
    game.speed = check(layerType, "get_Speed()", "System.Single");
    game.endFrame = check(layerType, "get_EndFrame()", "System.Single");
    game.change = check(layerType, "changeMotion(System.UInt32,System.UInt32,System.Single)", "System.Void");
    game.changeBlended = check(layerType, "changeMotion(System.UInt32,System.UInt32,System.Single,System.Single,via.motion.InterpolationMode,via.motion.InterpolationCurve)", "System.Void");
    game.blendMode = enumLiteral("via.motion.InterpolationMode",
                                 {"Normal", "CrossFade", "Blend", "Standard", "Default", "Linear", "Lerp"});
    game.blendCurve = enumLiteral("via.motion.InterpolationCurve",
                                  {"Smooth", "EaseInOut", "Linear", "Normal", "Default"});
    game.loop = check(layerType, "get_Loop()", "System.Boolean");
    game.running = check(layerType, "get_Running()", "System.Boolean");
    game.blend = check(layerType, "get_BlendRate()", "System.Single");
    game.setBlend = check(layerType, "set_BlendRate(System.Single)", "System.Void");
    game.setFrame = check(layerType, "set_Frame(System.Single)", "System.Void");
    game.setSpeed = check(layerType, "set_Speed(System.Single)", "System.Void");
    game.stopUpdate = check(layerType, "get_StopUpdate()", "System.Boolean");
    game.interp = check(layerType, "get_Interpolating()", "System.Boolean");
    game.componentEnabled = check("via.Component", "get_Enabled()", "System.Boolean");
    check("app.ActionManager", "clear(System.UInt32)", "System.Void");
    check("app.LocomotionController", "set_DiscreteSpeedType(app.LocomotionSpeedTypeEnum)", "System.Void");
    game.motion = check("app.Character", "get_Motion()", "via.motion.Motion");
    game.layer = check("via.motion.Motion", "getLayer(System.UInt32)", "via.motion.TreeLayer");
    game.motionId = check("via.motion.TreeLayer", "get_MotionID()", "System.UInt32");
    game.bankId = check("via.motion.TreeLayer", "get_MotionBankID()", "System.UInt32");
    game.climb = check("app.Character", "get_IsClimbOnCharacter()", "System.Boolean");
    game.climbOrStand = check("app.Character", "get_IsClimbOrStandOnCharacter()", "System.Boolean");
    game.comeback = check(kPawn, "comebackMainPawn()", "System.Void");
    game.pawnWarp = check("app.Pawn", "onPawnWarp()", "System.Void");
    game.moveTarget = check("app.Pawn", "updateMoveTarget()", "System.Void");
    game.currentTargetMovePos = check("app.Pawn", "updateCurrentTargetMovePos()", "System.Void");
    constexpr auto orderType = "app.PawnOrderController.PawnOrder";
    game.comeOrder.reset();
    if (enum32(orderType)) {
        game.activeOrder = check("app.Pawn", "get_ActiveOrder()", orderType);
        game.setActiveOrder = check("app.Pawn", "set_ActiveOrder(app.PawnOrderController.PawnOrder)", "System.Void");
        game.updateActiveOrder = check("app.Pawn", "updateActiveOrder()", "System.Void");
        const auto type = findType(orderType);
        const auto* fields = api().field;
        const auto find = api().type_definition->find_field;
        const auto field = find ? find(type, "Come") : nullptr;
        if (field && fields && fields->is_static && fields->is_static(field) &&
            fields->is_literal && fields->is_literal(field) && fields->get_type && fields->get_type(field) == type &&
            fields->get_init_data) {
            if (const auto raw = fields->get_init_data(field)) {
                uint32_t value{};
                std::memcpy(&value, raw, sizeof(value));
                if (value != 0) game.comeOrder = value;
            }
        }
    }
    logLine(std::format("event=dd2_pawn_order literal=Come verified={}", game.comeOrder.has_value()));
    game.characterId = check("app.Character", "get_CharaID()", "app.CharacterID");
    game.idsVerified = enum32("app.CharacterID");
    if (enum32("app.Character.JobEnum")) {
        game.weaponJob = check("app.Character", "getWeaponJob()", "app.Character.JobEnum");
    }
    if (enum32("app.WeaponID")) {
        game.rightWeapon = check("app.Character", "get_RightWeaponID()", "app.WeaponID");
        game.leftWeapon = check("app.Character", "get_LeftWeaponID()", "app.WeaponID");
    }
    game.allEnemies = check(kEnemyManager, "getAllEnemies()", "app.Ch200000[]");
    game.isDead = check("app.Character", "get_IsDead()", "System.Boolean");
    game.setHp = check("app.HitController", "setHpValue(System.Single,System.Boolean)", "System.Void");
    game.addExp = check("app.ExpDispenser", "addExpAndJobPoint(app.CharacterID,System.Int32,System.Int32)",
                        "System.Void", true);
    game.expNotice = check("app.GuiManager", "addExpNotice(System.Int32,System.Int32)", "System.Void");
    game.goldNotice = check("app.GuiManager", "addGetGoldNotice(System.Int32)", "System.Void");
    game.itemNotice = check("app.GuiManager", "addGetItemNotice(System.Int32,System.Int32)", "System.Void");
    game.getItem = check(kItems, "getItem(System.Int32,System.Int32,app.Character)", "System.Void");
    game.itemData = check(kItems, "getItemData(System.Int32)", "app.ItemCommonParam");
    game.getEnable = check(kItems, "isGetEnable(System.Int32,System.Int32,app.CharacterID)", "System.Boolean");
    game.activeQuests = check(kQuest, "getActiveQuestIDList()", kQuestIds);
    game.questResult = check(kQuest, "getQuestResultNo(app.QuestDefine.ID)", "System.Int32");
    game.clearCount = check(kQuest, "getClearRecordCount(app.QuestDefine.ID)", "System.Int32");
    game.questCount = check(kQuestIds, "get_Count()", "System.Int32");
    game.questItem = check(kQuestIds, "get_Item(System.Int32)", "app.QuestDefine.ID");
    if (!enum32("app.QuestDefine.ID")) game.activeQuests = nullptr;
    game.savedParty = check(kPawn, "get_SavedPartyPawnList()", kIds);
    // Closed generic list methods are outside the manager dump. Match their TDB signatures too.
    game.count = check(kIds, "get_Count()", "System.Int32");
    game.item = check(kIds, "get_Item(System.Int32)", "app.CharacterID");
    game.playing = check(kFlow, "get_IsGamePlaying()", "System.Boolean");
    game.inGame = check(kFlow, "get_IsInGamePhase()", "System.Boolean");
    game.title = check(kFlow, "get_IsTitleMenuPhase()", "System.Boolean");
    game.flowPhase = check(kFlow, "get_FlowPhase()", "app.MainFlowManager.Phase");
    if (!enum32("app.MainFlowManager.Phase")) game.flowPhase = nullptr;
    game.titleEnvComplete = check(kFlow, "get_IsLoadedTitleEnvComplete()", "System.Boolean");
    game.uiTitleUpdate = check("app.ui030201", "update()", "System.Void");
    game.uiTitleLatest = check("app.ui030201", "getLatestStartType()", "app.MainFlowManager.StartType");
    if (!enum32("app.MainFlowManager.StartType")) game.uiTitleLatest = nullptr;
    game.uiTitleSetFlow = check("app.ui030201", "setFlowId(app.ui030201.FlowId,System.Boolean)", "System.Void");
    if (!enum32("app.ui030201.FlowId")) game.uiTitleSetFlow = nullptr;
    game.autosave = check(kFlow,
        "requestDataSaveAuto(app.MainFlowManager.AutoSaveRequestType,System.Int32,System.Action,System.Action)",
        "System.Void");
    game.checkSaveValid = check(kFlow,
        "IsCheckRequestSaveValid(app.MainFlowManager.AutoSaveRequestType)", "System.Boolean");
    game.isSlotManual = check(kFlow,
        "IsSlotManual(app.MainFlowManager.AutoSaveRequestType)", "System.Boolean");
    if (!enum32("app.MainFlowManager.AutoSaveRequestType")) game.autosave = nullptr;
    game.online = check("app.NetworkManager",
        "requestOnlinePlay(System.Action,System.Action`1<app.network.NetworkError.ErrorCause>,System.Boolean,System.Boolean)",
        "System.Void");
}

bool usesUniversalPosition() noexcept { return transform.universal; }

static Object pawnCharacter(Object pawn) {
    const auto cached = getObject(pawn, "app.Pawn", "get_CachedCharacter()", "app.Character");
    return cached ? cached : getObject(pawn, "app.Pawn", "get_Owner()", "app.Character");
}

Object partyPawnCharacter(uint32_t id) {
    if (!onUpdate() || !game.idsVerified || !id) return nullptr;
    void* args[]{reinterpret_cast<void*>(static_cast<uintptr_t>(id)), nullptr};
    const auto pawn = getObject(getManagedSingleton(kPawn), kPawn,
                                "getPartyPawn(app.CharacterID,System.Boolean)", "app.Pawn", args);
    const auto character = pawnCharacter(pawn);
    return characterId(character) == id ? character : nullptr;
}

// PawnCharacterList can include non-party pawns. Keep them eligible for restoration only.
PawnCharacters findPawns(uintptr_t previous) {
    PawnCharacters result{};
    const auto manager = getManagedSingleton(kPawn);
    result.manager = manager;
    const auto main = getObject(manager, kPawn, "get_MainPawn()", "app.Pawn");
    // Retain the direct Main Pawn lookup for scenes where it is absent from the list.
    if (main) {
        result.main = pawnCharacter(main);
        if (previous && reinterpret_cast<uintptr_t>(result.main) == previous) {
            result.previous = result.main;
            return result;
        }
    }
    const auto list = getObject(manager, kPawn, "get_PawnCharacterList()", kCharacterList);
    if (!list) return result;
    const auto count = read<int32_t>(findMethod(kCharacterList, "get_Count()", "System.Int32"), list);
    if (!count || *count < 0 || *count > 64) return result;
    bool complete = true;
    for (int32_t i = 0; i < *count; ++i) {
        void* index[]{reinterpret_cast<void*>(static_cast<uintptr_t>(i))};
        auto character = getObject(list, kCharacterList, "get_Item(System.Int32)", "app.Character", index);
        if (!character) {
            complete = false;
            continue;
        }
        if (previous) {
            if (reinterpret_cast<uintptr_t>(character) == previous) {
                result.previous = character;
                break;
            }
            continue;
        }
        if (!main || result.main == character) continue;
        void* args[]{character, nullptr};
        const auto pawn = getObject(manager, kPawn, "getPartyPawn(app.Character,System.Boolean)",
                                    "app.Pawn", args);
        if (pawn == main) result.main = character;
        else if (pawn && result.count < result.support.size()) result.support[result.count++] = character;
    }
    if (previous && !result.previous && complete) {
        result.listComplete = read<int32_t>(findMethod(kCharacterList, "get_Count()", "System.Int32"), list) == count;
    }
    return result;
}

std::optional<uint32_t> characterId(Object character) {
    if (!game.idsVerified) return std::nullopt;
    return read<uint32_t>(game.characterId, character);
}

Object manualPlayer() {
    return getObject(getManagedSingleton("app.CharacterManager"), "app.CharacterManager",
                     "get_ManualPlayer()", "app.Character");
}

namespace {
constexpr auto kMeta = "app.CharacterEditDefine.MetaData";
constexpr auto kSwapper = "app.PartSwapper";
constexpr auto kVisor = "app.CharacterEditDefine.VisorSwitch";
constexpr auto kPersonal = "app.PlayerPersonalDataContext";
constexpr auto kHuman = "app.Human";

std::string managedString(Object value) {
    if (!instanceOf(value, findType("System.String"))) return {};
    const auto bytes = api().managed_object->get_size(value);
    if (bytes < 0x14) return {};
    const auto raw = reinterpret_cast<const std::byte*>(value);
    int len{};
    std::memcpy(&len, raw + 0x10, sizeof(len));
    len = std::clamp(len, 0, 128);
    if (!len || 0x14 + sizeof(wchar_t) * len > bytes) return {};
    char utf8[512]{};
    const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, reinterpret_cast<const wchar_t*>(raw + 0x14),
                                      len, utf8, sizeof(utf8), nullptr, nullptr);
    return std::string(utf8, static_cast<size_t>(n));
}

std::vector<REFrameworkFieldHandle> fieldsOf(Type type) {
    if (!type) return {};
    const auto* types = api().type_definition;
    const auto count = types->get_num_fields(type);
    if (!count || count > 65536) return {};
    std::vector<REFrameworkFieldHandle> fields(count);
    unsigned written{};
    if (types->get_fields(type, fields.data(), static_cast<unsigned>(count * sizeof(fields[0])), &written) !=
        REFRAMEWORK_ERROR_NONE || count != written) return {};
    return fields;
}

Object objectField(Object obj, REFrameworkFieldHandle field) {
    const auto* f = api().field;
    if (!field || f->is_static(field) != (obj == nullptr) ||
        (obj && !instanceOf(obj, f->get_declaring_type(field)))) return nullptr;
    const auto type = f->get_type(field);
    if (!type || api().type_definition->is_valuetype(type)) return nullptr;
    const auto data = f->get_data_raw(field, obj, false);
    Object result{};
    if (data) std::memcpy(&result, data, sizeof(result));
    return instanceOf(result, type) ? result : nullptr;
}

Object personalContext(Object holder) {
    const auto* types = api().type_definition;
    const auto personal = findType(kPersonal);
    if (!holder || !personal || !types->get_runtime_type) return nullptr;
    void* args[]{types->get_runtime_type(personal)};
    if (!args[0]) return nullptr;
    // getContext<!!0> is open generic. Query the already constructed dictionaries by runtime Type.
    for (auto name : {"RestoredContexts", "Contexts"}) {
        const auto field = types->find_field(findType("app.ContextHolder"), name);
        const auto dict = objectField(holder, field);
        if (!dict) continue;
        const auto type = api().field->get_type(field);
        if (!read<uint8_t>(declaredMethod(type, "ContainsKey(System.Type)", "System.Boolean"), dict, args).value_or(0))
            continue;
        const auto result = name[0] == 'R' ? "app.Context" : "app.ContextHolder.ContextInfoBase";
        const auto value = read<Object>(declaredMethod(type, "get_Item(System.Type)", result), dict, args).value_or(nullptr);
        if (instanceOf(value, personal)) return value;
        if (!instanceOf(value, findType(result))) continue;
        for (auto t = api().managed_object->get_type_definition(value); t; t = types->get_parent_type(t)) {
            for (auto f : fieldsOf(t)) {
                const auto ft = api().field->get_type(f);
                if (ft != personal && ft != findType("app.Context") && ft != findType("System.Object")) continue;
                if (const auto context = objectField(value, f); instanceOf(context, personal)) return context;
            }
        }
    }
    return nullptr;
}

uint16_t vocation(Object character) {
    const auto human = getObject(character, "app.Character", "get_Human()", kHuman);
    const auto context = getObject(human, kHuman, "get_JobContext()", "app.JobContext");
    auto job = read<uint32_t>(findMethod("app.JobContext", "get_Job()", "app.Character.JobEnum"), context);
    if (!job || !*job) job = read<uint32_t>(game.weaponJob, character);
    return job && *job <= UINT16_MAX ? static_cast<uint16_t>(*job) : 0;
}

struct AppearanceBlob {
    char tag[4]{'D', 'D', '2', 'M'};
    uint32_t version{1};
    VisualState visual{};
};
static_assert(sizeof(AppearanceBlob) == 184 && std::is_trivially_copyable_v<AppearanceBlob>);

bool metaLayout() {
    static const bool valid = [] {
        const auto type = findType(kMeta);
        const auto visor = findType(kVisor);
        const auto* t = api().type_definition;
        if (!type || !visor || t->get_size(type) != 184 || t->is_valuetype(type) ||
            t->get_valuetype_size(visor) != 1) return false;
        unsigned next = 0x10;
        for (auto f : fieldsOf(type)) {
            if (api().field->is_static(f)) continue;
            const auto ft = api().field->get_type(f);
            if (!ft || api().field->get_offset_from_base(f) != next ||
                t->get_valuetype_size(ft) != (next == 0x10 ? 8u : 4u)) return false;
            next += next == 0x10 ? 8 : 4;
        }
        return next == 0xb8;
    }();
    return valid;
}

// IDs in a received blob are untrusted. Resolve enum literals on the local build before
// asking the renderer to load anything, including hashed weapon IDs with the high bit set.
bool knownEnum(Type type, uint32_t value) {
    if (!type || !api().type_definition->is_enum(type)) return false;
    const auto size = api().type_definition->get_valuetype_size(type);
    if (!size || size > sizeof(value)) return false;
    static std::map<Type, std::vector<uint32_t>> literals;
    auto [it, inserted] = literals.try_emplace(type);
    if (inserted) {
        const auto* fields = api().field;
        for (auto f : fieldsOf(type)) {
            if (!fields->is_static(f) || !fields->is_literal(f) || fields->get_type(f) != type) continue;
            const void* raw = fields->get_init_data(f);
            if (!raw) raw = fields->get_data_raw(f, nullptr, false);
            if (!raw) continue;
            uint32_t id{};
            std::memcpy(&id, raw, size);
            it->second.push_back(id);
        }
        std::ranges::sort(it->second);
    }
    return std::ranges::binary_search(it->second, value);
}

bool validVisual(const VisualState& visual) {
    if (!metaLayout() || !knownEnum(findType(kVisor), visual.visor) ||
        !knownEnum(findType("app.WeaponID"), visual.right) ||
        !knownEnum(findType("app.WeaponID"), visual.left)) return false;
    const auto* fields = api().field;
    for (auto f : fieldsOf(findType(kMeta))) {
        if (fields->is_static(f)) continue;
        const auto offset = fields->get_offset_from_base(f);
        if (offset == 0x10) continue;
        const auto type = fields->get_type(f);
        if (!knownEnum(type, visual.styles[(offset - 0x18) / 4])) return false;
    }
    return true;
}

std::optional<VisualState> readVisual(Object character) {
    const auto swapper = getObject(character, "app.Character", "get_HumanPartSwapper()", kSwapper);
    const auto meta = getObject(swapper, kSwapper, "get_Meta()", kMeta);
    const auto visor = read<uint8_t>(findMethod(kSwapper, "get_VisorSwitch()", kVisor), swapper);
    const auto right = read<uint32_t>(game.rightWeapon, character);
    const auto left = read<uint32_t>(game.leftWeapon, character);
    const auto id = characterId(character);
    if (!meta || !metaLayout() || api().managed_object->get_size(meta) < 184 ||
        !id || !right || !left || !visor) return std::nullopt;
    VisualState result{{}, *visor, *right, *left, *id};
    std::memcpy(result.styles.data(), reinterpret_cast<const std::byte*>(meta) + 0x18, sizeof(result.styles));
    return result;
}

using Fingerprint = std::pair<std::vector<int32_t>, std::vector<uint32_t>>;
std::optional<Fingerprint> fingerprint(Object character) {
    constexpr auto listType = "System.Collections.Generic.List`1<System.Int32>";
    void* args[]{character};
    const auto equip = getObject(getManagedSingleton(kItems), kItems, "getEquipData(app.Character)",
                                 "app.ReadOnlyEquipData", args);
    const auto list = getObject(equip, "app.ReadOnlyEquipData", "getItemIds()", listType);
    const auto countMethod = findMethod(listType, "get_Count()", "System.Int32");
    const auto itemMethod = findMethod(listType, "get_Item(System.Int32)", "System.Int32");
    const auto count = read<int32_t>(countMethod, list);
    const auto ids = readCanonicalPartyIds();
    if (!ids || !count || *count < 0 || *count > 128) return std::nullopt;
    Fingerprint result{{}, *ids};
    for (int32_t i = 0; i < *count; ++i) {
        void* index[]{slot(static_cast<uint32_t>(i))};
        const auto id = read<int32_t>(itemMethod, list, index);
        if (!id) return std::nullopt;
        result.first.push_back(*id);
    }
    if (read<int32_t>(countMethod, list) != count) return std::nullopt;
    return result;
}

bool restoreMeta(Object character, const VisualState& state) {
    const auto swapper = getObject(character, "app.Character", "get_HumanPartSwapper()", kSwapper);
    const auto* types = api().type_definition;
    if (!swapper || !metaLayout() || !types->create_instance || state.visor > UINT8_MAX) return false;
    // Only this new instance is writable. Never use get_Meta() as the destination.
    const auto meta = types->create_instance(findType(kMeta), 0);
    if (!instanceOf(meta, findType(kMeta)) || api().managed_object->get_size(meta) < 184) return false;
    api().managed_object->add_ref(meta);
    struct Release {
        Object obj;
        ~Release() { api().managed_object->release(obj); }
    } release{meta};
    if (!call(meta, kMeta, ".ctor()")) return false;
    auto bytes = reinterpret_cast<std::byte*>(meta);
    std::memset(bytes + 0x10, 0, 8); // _Locked
    std::memcpy(bytes + 0x18, state.styles.data(), sizeof(state.styles));
    void* args[]{meta, slot(state.visor)};
    return call(swapper, kSwapper, "restore(app.CharacterEditDefine.MetaData,app.CharacterEditDefine.VisorSwitch)", args);
}
} // namespace

CharacterProfileMsg captureProfile(Object character, ActorKind kind) {
    if (!characterId(character)) return {};
    CharacterProfileMsg profile;
    profile.kind = kind;
    const auto holder = getObject(character, "app.Character", "get_Context()", "app.ContextHolder");
    const auto human = getObject(character, "app.Character", "get_Human()", kHuman);
    if (kind == ActorKind::Arisen) {
        const auto personal = personalContext(holder);
        profile.displayName = managedString(getObject(personal, kPersonal, "get_NameProp()", "System.String"));
        if (profile.displayName.empty())
            profile.displayName = managedString(getObject(personal, kPersonal, "get_NickNameProp()", "System.String"));
    } else {
        const auto data = getObject(human, kHuman, "get_PawnDataContext()", "app.PawnDataContext");
        profile.displayName = managedString(getObject(data, "app.PawnDataContext", "get_Name()", "System.String"));
    }
    const auto status = getObject(human, kHuman, "get_StatusContext()", "app.HumanStatusContext");
    auto level = read<int32_t>(findMethod("app.HumanStatusContext", "get_Level()", "System.Int32"), status);
    if (!level || *level <= 0) level = read<int32_t>(findMethod("app.ContextHolder", "get_Level()", "System.Int32"), holder);
    profile.level = static_cast<uint16_t>(std::clamp(level.value_or(1), 1, 65535));
    profile.vocationId = vocation(character);
    if (const auto visual = readVisual(character)) {
        AppearanceBlob blob;
        blob.visual = *visual;
        const auto bytes = std::as_bytes(std::span{&blob, 1});
        profile.appearanceBlob.assign(bytes.begin(), bytes.end());
    }
    const auto right = read<uint32_t>(game.rightWeapon, character);
    const auto left = read<uint32_t>(game.leftWeapon, character);
    if (right && left) {
        profile.equipIds = {*right, *left};
        if (const auto gear = fingerprint(character)) {
            for (auto item : gear->first) {
                if (profile.equipIds.size() == 64) break;
                profile.equipIds.push_back(static_cast<uint32_t>(item));
            }
        }
    }
    uint32_t hash = 2166136261u;
    const auto mix = [&](auto span) {
        for (auto byte : std::as_bytes(span)) hash = (hash ^ std::to_integer<uint8_t>(byte)) * 16777619u;
    };
    mix(std::span{profile.displayName});
    mix(std::span{&profile.level, 1});
    mix(std::span{&profile.vocationId, 1});
    mix(std::span{profile.equipIds});
    mix(std::span{profile.appearanceBlob});
    profile.revision = hash ? hash : 1;
    return profile;
}

bool restoreVisuals(Object character, const VisualState& original) {
    if (characterId(character) != original.charaId) return false;
    const bool restored = restoreMeta(character, original);
    void* args[]{character};
    return call(getManagedSingleton(kItems), kItems, "applyEquipDataForCharacter(app.Character)", args) && restored;
}

bool swapVisuals(Object character, const CharacterProfileMsg& profile, std::optional<VisualState>& original,
                 bool& disabled) {
    if (disabled || profile.appearanceBlob.size() != sizeof(AppearanceBlob) || isSaveDataManagerBusy()) return false;
    AppearanceBlob blob;
    std::memcpy(&blob, profile.appearanceBlob.data(), sizeof(blob));
    const auto& visual = blob.visual;
    if (std::memcmp(blob.tag, "DD2M", 4) || blob.version != 1 || visual.visor > UINT8_MAX ||
        profile.equipIds.size() < 2 || visual.right != profile.equipIds[0] || visual.left != profile.equipIds[1]) return false;
    if (!validVisual(visual)) {
        logLine("error=dd2_invalid_visual_enum");
        return false;
    }
    const auto before = fingerprint(character);
    if (!before) return false;
    if (!original) original = readVisual(character);
    if (!original || original->charaId != characterId(character)) return false;
    void* args[]{character, slot(visual.right), slot(visual.left), slot(1), nullptr, nullptr};
    const bool applied = restoreMeta(character, visual) && call(getManagedSingleton(kItems), kItems,
        "setWeaponModel(app.Character,app.WeaponID,app.WeaponID,System.Boolean,System.Boolean,System.Boolean)", args);
    if (fingerprint(character) != before) {
        disabled = true;
        logLine("ERROR dd2_visual_fingerprint_changed swaps_disabled=true");
    }
    if (disabled || !applied) {
        if (restoreVisuals(character, *original)) original.reset();
        return false;
    }
    return true;
}

namespace {
// The dump has no array accessors. Establish the extent of a reference array
// using the SDK's own allocation and size functions, without hard-coded offsets.
size_t enemyArrayHeader(Type element, Type arrayType) {
    const auto* objects = api().managed_object;
    const auto create = api().functions->create_managed_array;
    if (!create || api().type_definition->is_valuetype(element)) return 0;
    const auto sizeFor = [&](unsigned count) -> size_t {
        const auto probe = create(element, count);
        if (!instanceOf(probe, arrayType)) return 0;
        objects->add_ref(probe);
        const auto bytes = objects->get_size(probe);
        objects->release(probe);
        return bytes;
    };
    const auto header = sizeFor(0);
    if (!header || header % alignof(Object) || sizeFor(1) != header + sizeof(Object) ||
        sizeFor(2) != header + 2 * sizeof(Object)) return 0;
    return header;
}
} // namespace

std::span<const Object> enemies(bool includeDead) {
    if (!onUpdate() || !game.allEnemies || !game.isDead) return {};
    if (enemyArray) return includeDead ? enemySlots : liveSlots;
    const auto* objects = api().managed_object;
    const auto element = findType(kEnemy);
    const auto arrayType = api().method->get_return_type(game.allEnemies);
    if (!element || !arrayType || !objects->get_vm_obj_type || !objects->get_size ||
        !objects->add_ref || !objects->release) return {};
    const auto array = read<Object>(game.allEnemies, getManagedSingleton(kEnemyManager)).value_or(nullptr);
    if (!instanceOf(array, arrayType) || objects->get_vm_obj_type(array) != REFRAMEWORK_VM_OBJ_TYPE_ARRAY) return {};
    // Pin the manager's snapshot only until the outermost UpdateScope ends.
    objects->add_ref(array);
    enemyArray = array;
    static const size_t header = enemyArrayHeader(element, arrayType);
    if (!header) {
        static std::atomic_flag logged;
        if (!logged.test_and_set()) logLine("error=dd2_enemy_array_layout_unavailable");
        return {};
    }
    const size_t bytes = objects->get_size(array);
    if (bytes < header || (bytes - header) % sizeof(Object)) return {};
    const size_t count = (bytes - header) / sizeof(Object);
    if (!count || count > 1024) return {};
    enemySlots.resize(count);
    std::memcpy(enemySlots.data(), reinterpret_cast<const std::byte*>(array) + header, bytes - header);
    liveSlots.resize(count);
    for (size_t i = 0; i < count; ++i) {
        auto& enemy = enemySlots[i];
        enemy = instanceOf(enemy, element) ? getObject(enemy, kEnemy, "get_Chara()", "app.Character") : nullptr;
        if (!instanceOf(enemy, findType("app.Character"))) enemy = nullptr;
        const auto dead = read<uint8_t>(game.isDead, enemy);
        if (!dead) enemy = nullptr;
        liveSlots[i] = dead.value_or(1) ? nullptr : enemy;
    }
    return includeDead ? enemySlots : liveSlots;
}

bool isEnemyDead(Object enemy) {
    return read<uint8_t>(game.isDead, enemy).value_or(0) != 0;
}

std::optional<float> enemyHp(Object enemy) {
    // An unavailable getter must never turn into a zero-HP kill or hit.
    if (const auto hp = readNonNeg(game.hp, enemy)) return hp;
    const auto hit = read<Object>(game.hit, enemy).value_or(nullptr);
    if (const auto hp = readNonNeg(game.hitHp, hit)) return hp;
    return readNonNeg(game.currentHp, hit);
}

std::optional<Vec3> characterPosition(Object character) {
    const auto object = getObject(character, "app.Character", "get_Transform()", "via.Transform");
    const auto p = readPosition(object);
    if (!p) return std::nullopt;
    const Vec3 position{static_cast<float>(p->x), static_cast<float>(p->y), static_cast<float>(p->z)};
    if (!finite(position)) return std::nullopt;
    return position;
}

bool setEnemyHp(Object enemy, float hp) {
    if (!onUpdate() || !std::isfinite(hp) || hp < 0.0f || !instanceOf(enemy, findType("app.Character"))) return false;
    const auto maxHp = sampleTransform(enemy).maxHp;
    if (!(maxHp > 0.0f && hp <= maxHp)) return false;
    const auto hit = read<Object>(game.hit, enemy).value_or(nullptr);
    return writeFloatBool(game.setHp, hit, hp, false);
}

NativeRewardResult addExpAndJobPoint(uint32_t charaId, int32_t xp, int32_t dcp) {
    if (!onUpdate() || !game.addExp || !game.idsVerified || !charaId ||
        !isGamePlaying()) return NativeRewardResult::Failed;
    // A save can start between the adapter's check and this final native guard.
    if (isSaveDataManagerBusy()) return NativeRewardResult::Busy;
    xp = std::max(0, xp);
    dcp = std::max(0, dcp);
    if (!xp && !dcp) return NativeRewardResult::Failed;
    void* args[]{reinterpret_cast<void*>(static_cast<uintptr_t>(charaId)),
                 reinterpret_cast<void*>(static_cast<uintptr_t>(xp)),
                 reinterpret_cast<void*>(static_cast<uintptr_t>(dcp))};
    reframework::InvokeRet ignored{};
    ReplicationScope guard(replicatedExpDepth);
    return invokeMethod(game.addExp, nullptr, ignored, args) ? NativeRewardResult::Applied : NativeRewardResult::Failed;
}

bool addExpNotice(int32_t arisenXp, int32_t pawnXp) {
    const auto gui = getManagedSingleton("app.GuiManager");
    if (!gui || arisenXp < 0 || pawnXp < 0) return false;
    void* args[]{reinterpret_cast<void*>(static_cast<uintptr_t>(arisenXp)),
                 reinterpret_cast<void*>(static_cast<uintptr_t>(pawnXp))};
    reframework::InvokeRet ignored{};
    return invokeMethod(game.expNotice, gui, ignored, args);
}

bool addGetGoldNotice(int32_t gold) {
    if (gold <= 0) return false;
    void* args[]{reinterpret_cast<void*>(static_cast<uintptr_t>(gold))};
    reframework::InvokeRet ignored{};
    return invokeMethod(game.goldNotice, getManagedSingleton("app.GuiManager"), ignored, args);
}

bool addGetItemNotice(int32_t itemId, int32_t count) {
    if (itemId <= 0 || count <= 0) return false;
    void* args[]{reinterpret_cast<void*>(static_cast<uintptr_t>(itemId)),
                 reinterpret_cast<void*>(static_cast<uintptr_t>(count))};
    reframework::InvokeRet ignored{};
    return invokeMethod(game.itemNotice, getManagedSingleton("app.GuiManager"), ignored, args);
}

std::optional<ItemInfo> verifiedItem(int32_t itemId) {
    if (itemId <= 0) return std::nullopt;
    void* args[]{slot(static_cast<uint32_t>(itemId))};
    constexpr auto param = "app.ItemCommonParam";
    const auto data = read<Object>(game.itemData, getManagedSingleton(kItems), args).value_or(nullptr);
    if (!instanceOf(data, findType(param)) ||
        read<int32_t>(findMethod(param, "get_Id()", "System.Int32"), data) != itemId ||
        read<uint8_t>(findMethod(param, "get_IsKey()", "System.Boolean"), data).value_or(1)) return std::nullopt;
    const auto cash = read<uint8_t>(findMethod(param, "get_IsCash()", "System.Boolean"), data);
    if (!cash) return std::nullopt;
    return ItemInfo{*cash != 0};
}

bool canGrantItem(int32_t itemId, int32_t count, uint32_t charaId) {
    if (!onUpdate() || !game.idsVerified || !charaId || itemId <= 0 || count <= 0) return false;
    const auto manager = getManagedSingleton(kItems);
    void* args[]{reinterpret_cast<void*>(static_cast<uintptr_t>(itemId)),
                 reinterpret_cast<void*>(static_cast<uintptr_t>(count)),
                 reinterpret_cast<void*>(static_cast<uintptr_t>(charaId))};
    if (count > 99 || !verifiedItem(itemId)) return false;
    return read<uint8_t>(game.getEnable, manager, args).value_or(0) != 0;
}

bool grantVerifiedItem(int32_t itemId, int32_t count) {
    if (!onUpdate() || !isGamePlaying() || isSaveDataManagerBusy() || itemId <= 0 || count <= 0) return false;
    const auto player = manualPlayer();
    const auto id = characterId(player);
    if (!id || !canGrantItem(itemId, count, *id)) return false;
    void* args[]{reinterpret_cast<void*>(static_cast<uintptr_t>(itemId)),
                 reinterpret_cast<void*>(static_cast<uintptr_t>(count)), player};
    reframework::InvokeRet ignored{};
    ReplicationScope guard(replicatedGrantDepth);
    Dd2GameplayHooks::expectGrant(itemId, count);
    return invokeMethod(game.getItem, getManagedSingleton(kItems), ignored, args);
}

namespace {
Object treeLayer(Object motion, uint32_t index) {
    if (index >= read<uint32_t>(game.layerCount, motion).value_or(0)) return nullptr;
    void* args[]{slot(index)};
    return read<Object>(game.layer, motion, args).value_or(nullptr);
}

bool writeScalar(Method method, Object self, void* value) {
    reframework::InvokeRet out{};
    void* args[]{value};
    return invokeMethod(method, self, out, args);
}

void updateUpperBlend(Object layer, MotionOverrides& state, bool active) {
    const auto identity = reinterpret_cast<uintptr_t>(layer);
    if (identity != state.upperLayer) {
        state.upperLayer = identity;
        state.upperBlend.reset();
    }
    if (active) {
        if (state.upperBlend && writeFloat(game.setBlend, layer, *state.upperBlend))
            state.upperBlend.reset();
        return;
    }
    if (!game.setBlend) return;
    if (!state.upperBlend) {
        state.upperBlend = readNonNeg(game.blend, layer);
        if (!state.upperBlend) return;
        state.releaseStartMs = frameMs;
    }
    const float fraction = std::min(1.0f, static_cast<float>(frameMs - state.releaseStartMs) / 130.0f);
    writeFloat(game.setBlend, layer, *state.upperBlend * (1.0f - fraction));
}

bool changeMotion(Object layer, const MotionSample& sample, Playback playback) {
    const auto endFrame = readNonNeg(game.endFrame, layer).value_or(0.0f);
    const bool loop = endFrame > 0.0f && (sample.flags & 2) != 0;
    const float startFrame = loop ? std::fmod(sample.frame, endFrame)
                                  : (endFrame > 0.0f ? std::min(sample.frame, endFrame) : sample.frame);
    if (game.changeBlended && game.blendMode && game.blendCurve) {
        const float frames = playback == Playback::Action ? 3.5f : 8.0f;
        if (callChangeMotionBlended(game.changeBlended, layer, sample.bankId, sample.motionId,
                                    startFrame, frames, *game.blendMode, *game.blendCurve)) return true;
    }
    return callChangeMotionSimple(game.change, layer, sample.bankId, sample.motionId, startFrame);
}

void logMotionDiag(const char* event, Object motion, Object layer, uint32_t index,
                   const MotionSample& sample, float localBefore, float target, float after,
                   float endFrame, bool loop, bool ok) {
    const bool running = read<uint8_t>(game.running, layer).value_or(0) != 0;
    const float spd = readFloat(game.speed, layer).value_or(-1.0f);
    const float blend = readNonNeg(game.blend, layer).value_or(-1.0f);
    const bool stopUpdate = read<uint8_t>(game.stopUpdate, layer).value_or(0) != 0;
    const bool interp = read<uint8_t>(game.interp, layer).value_or(0) != 0;
    const bool motionEnabled = read<uint8_t>(game.componentEnabled, motion).value_or(0) != 0;
    logLine(std::format(
        "event={} layer={} bank={} mot={} remote={:.2f} local={:.2f} target={:.2f} after={:.2f} end={:.2f} loop={} ok={} running={} speed={:.2f} blend={:.2f} stopUpdate={} interp={} motionEnabled={}",
        event, index, sample.bankId, sample.motionId, sample.frame, localBefore, target, after,
        endFrame, loop, ok, running, spd, blend, stopUpdate, interp, motionEnabled));
}
} // namespace

void suppressRootMotion(Object character, MotionOverrides& state) {
    if (!game.rootOff || !game.rootMotion || !game.setRootMotion) return;
    const auto motion = read<Object>(game.motion, character).value_or(nullptr);
    if (!motion) return;
    const auto identity = reinterpret_cast<uintptr_t>(motion);
    if (state.motion != identity) {
        state.motion = identity;
        state.rootMode.reset();
    }
    const auto current = read<uint32_t>(game.rootMotion, motion);
    if (!current || *current == *game.rootOff) return;
    if (!writeScalar(game.setRootMotion, motion, slot(*game.rootOff))) return;
    if (!state.rootMode) state.rootMode = current;
}

void restoreMotionOverrides(Object character, MotionOverrides& state) {
    if (!state.rootMode && !state.upperBlend) return;
    const auto motion = read<Object>(game.motion, character).value_or(nullptr);
    if (!motion) return; // Retain ownership for deferred restoration.
    if (state.rootMode && (state.motion != reinterpret_cast<uintptr_t>(motion) ||
        writeScalar(game.setRootMotion, motion, slot(*state.rootMode)))) state.rootMode.reset();
    if (state.upperBlend) {
        if (const auto layer = treeLayer(motion, 1)) updateUpperBlend(layer, state, true);
    }
}

MotionSample sampleMotionLayer(Object character, uint32_t index) {
    const auto layer = treeLayer(read<Object>(game.motion, character).value_or(nullptr), index);
    if (!layer) return {};
    if (index && (!read<uint8_t>(game.running, layer).value_or(1) ||
                  readNonNeg(game.blend, layer).value_or(1.0f) <= 0.001f)) return {};
    const auto id = read<uint32_t>(game.motionId, layer);
    const auto bank = read<uint32_t>(game.bankId, layer);
    const auto frame = readNonNeg(game.frame, layer);
    const auto speed = readFloat(game.speed, layer);
    if (!id || !bank || *id == UINT32_MAX || *bank == UINT32_MAX || !frame || !speed) return {};
    const bool loop = read<uint8_t>(game.loop, layer).value_or(0) != 0;
    return {*bank, *id, *frame, *speed, static_cast<uint8_t>(1 | (loop ? 2 : 0) | (index ? 4 : 0))};
}

bool applyMotionLayer(Object character, uint32_t index, const MotionSample& sample, MotionStats& stats,
                      Playback playback, MotionOverrides* overrides) {
    const bool active = (sample.flags & 1) && (!index || (sample.flags & 4)) &&
        sample.motionId != UINT32_MAX && sample.bankId != UINT32_MAX &&
        std::isfinite(sample.frame) && sample.frame >= 0 && sample.frame <= 100000 &&
        std::isfinite(sample.speed) && std::abs(sample.speed) <= 16;
    if (!active && !index) return false;
    const auto motion = read<Object>(game.motion, character).value_or(nullptr);
    if (!motion) return false;
    const auto layer = treeLayer(motion, index);
    if (!layer) return false;
    bool available = false;
    if (active) {
        void* args[]{slot(sample.bankId), slot(sample.motionId)};
        ++stats.bankChecks;
        available = read<uint8_t>(game.hasMotion, motion, args).value_or(0) != 0;
        if (available) ++stats.bankHits;
    }
    if (playback == Playback::Probe) {
        return available && game.setSpeed && (game.change ||
            (game.changeBlended && game.blendMode && game.blendCurve));
    }
    if (index == 1 && overrides) updateUpperBlend(layer, *overrides, available);
    if (!available) return false;

    float speed = sample.speed;
    if (read<uint32_t>(game.motionId, layer) != sample.motionId ||
        read<uint32_t>(game.bankId, layer) != sample.bankId) {
        const float before = readNonNeg(game.frame, layer).value_or(-1.0f);
        const bool changed = changeMotion(layer, sample, playback);
        const bool spdOk = changed && writeFloat(game.setSpeed, layer, speed);
        if (changeLogCount < 6) {
            const float after = readNonNeg(game.frame, layer).value_or(-1.0f);
            const auto endFrame = readNonNeg(game.endFrame, layer).value_or(0.0f);
            const bool loop = endFrame > 0 && read<uint8_t>(game.loop, layer).value_or(0);
            logMotionDiag("dd2_motion_change", motion, layer, index, sample, before, sample.frame,
                          after, endFrame, loop, spdOk);
            ++changeLogCount;
        }
        return spdOk;
    } else if (playback != Playback::Learned) {
        // Learned gaits have no remote phase. Let their local loops run freely.
        if (const auto localFrame = readNonNeg(game.frame, layer)) {
            const auto endFrame = readNonNeg(game.endFrame, layer).value_or(0.0f);
            const bool loop = endFrame > 0 && read<uint8_t>(game.loop, layer).value_or(0);
            const float target = loop ? std::fmod(sample.frame, endFrame) :
                (endFrame > 0 ? std::min(sample.frame, endFrame) : sample.frame);
            const float err = loop ? std::remainder(target - *localFrame, endFrame)
                                   : (target - *localFrame);
            if (std::abs(err) > 8.0f) {
                const bool setOk = writeFloat(game.setFrame, layer, target);
                if (seekLogCount < 12) {
                    const float after = readNonNeg(game.frame, layer).value_or(-1.0f);
                    logMotionDiag("dd2_motion_seek", motion, layer, index, sample, *localFrame,
                                  target, after, endFrame, loop, setOk);
                    ++seekLogCount;
                }
                if (!setOk) return false;
                ++stats.motionHardSeeks;
            } else {
                speed = sample.speed + std::clamp(err * 0.1f, -0.25f, 0.25f);
            }
        }
    }
    return writeFloat(game.setSpeed, layer, speed);
}

void resetMotionSpeed(Object character, uint32_t index) {
    const auto layer = treeLayer(read<Object>(game.motion, character).value_or(nullptr), index);
    if (!layer) return;
    writeFloat(game.setSpeed, layer, 1.0f);
}

void applyLocomotion(Object character, const ActorStateSample& state) {
    constexpr auto type = "app.LocomotionController";
    const auto ctrl = getObject(character, "app.Character", "get_LocomotionCtrl()", type);
    if (!ctrl || !finite(state.velocity)) return;
    const auto v = state.velocity;
    const float speed = std::hypot(v.x, v.z);
    const auto q = state.rotation;
    const float facing = std::atan2(2 * (q.x*q.z + q.w*q.y), 1 - 2 * (q.x*q.x + q.y*q.y));
    const float angle = speed < 0.1f ? 0 : std::remainder((std::atan2(v.x, v.z) - facing) * 57.29578f, 360.0f);
    // TDB LocomotionSpeedTypeEnum runs from Idle=0 to Dash=3. Interpolate between gaits.
    const float gait = std::clamp(speed / 2.0f, 0.0f, 3.0f);
    void* weaponArg[]{slot((state.flags & 2u) != 0)};
    if (!writeFloat(findMethod(type, "set_SpeedType(System.Single)", "System.Void"), ctrl, gait)) {
        void* discrete[]{slot(static_cast<uint32_t>(std::round(gait)))};
        call(ctrl, type, "set_DiscreteSpeedType(app.LocomotionSpeedTypeEnum)", discrete);
    }
    writeFloat(findMethod(type, "set_TargetMoveAngleDeg(System.Single)", "System.Void"), ctrl, angle);
    call(ctrl, type, "set_IsDrawWeapon(System.Boolean)", weaponArg);
}

Object component(Object character, const char* type) {
    const auto go = getObject(character, "via.Component", "get_GameObject()", "via.GameObject");
    const auto target = findType(type);
    const auto* types = api().type_definition;
    if (!go || !target || !types->get_runtime_type) return nullptr;
    // Engine base types are outside the game dump. Verify the reflected overload and its return type.
    static const Method getComponent = []() -> Method {
        const auto owner = findType("via.GameObject");
        if (!owner) return nullptr;
        const auto candidate = api().type_definition->find_method(owner, "getComponent(System.Type)");
        if (!candidate) return nullptr;
        const auto result = api().method->get_return_type(candidate);
        if (!result || api().type_definition->is_valuetype(result)) return nullptr;
        return matches(candidate, owner, "getComponent(System.Type)", fullName(result), false) ? candidate : nullptr;
    }();
    void* args[]{types->get_runtime_type(target)};
    if (!args[0]) return nullptr;
    const auto obj = read<Object>(getComponent, go, args).value_or(nullptr);
    return instanceOf(obj, target) ? obj : nullptr;
}

Object playerExpRecipient() {
    const auto human = getObject(manualPlayer(), "app.Character", "get_Human()", kHuman);
    return getObject(human, kHuman, "get_GetExpRecipient()", "app.ExpDispenser.ExpRecipient");
}

std::string localizedMessage(Guid guid) {
    const auto type = findType("System.Guid");
    if (!type || api().type_definition->get_valuetype_size(type) != sizeof(Guid)) return {};
    alignas(16) auto copy = guid;
    void* args[]{&copy};
    const auto method = findStaticMethod("app.MessageManager", "getMessage(System.Guid)", "System.String");
    return managedString(read<Object>(method, nullptr, args).value_or(nullptr));
}

bool playDialogue(const DialogueEventMsg& line) {
    const auto type = findType("System.Guid");
    if (!type || api().type_definition->get_valuetype_size(type) != sizeof(Guid) || !line.voiceTriggerId) return false;
    constexpr auto sound = "app.SoundVoiceManager";
    constexpr auto holder = "app.CharacterListHolder";
    constexpr auto voice = "app.WwiseVoiceController";
    void* who[]{slot(line.speakerCharaId)};
    const auto speaker = getObject(getManagedSingleton(holder), holder, "getCharacter(app.CharacterID)", "app.Character", who);
    const auto controller = component(speaker, voice);
    if (!controller) return false;
    alignas(16) auto guid = line.messageGuid;
    void* args[]{&guid, who[0]};
    for (auto getter : {"getNpcVoiceContainer(System.Guid,app.CharacterID)",
                        "getCharacterVoiceContainer(System.Guid,app.CharacterID)"}) {
        const auto container = getObject(getManagedSingleton(sound), sound, getter, "app.WwiseContainerApp", args);
        if (!container) continue;
        void* trigger[]{container, slot(line.voiceTriggerId), nullptr};
        const auto method = findMethod(voice, "trigger(app.WwiseContainerApp,System.UInt32,System.Boolean)", "System.UInt32");
        if (read<uint32_t>(method, controller, trigger).value_or(0)) return true;
    }
    return false;
}

namespace {
constexpr auto kSound = "app.SoundVoiceManager";
constexpr auto kGender = "app.Gender";
constexpr auto kPersonality = "app.PersonalityDefine.PersonalityID";
constexpr auto kVoicePersonality = "app.SoundVoiceManager.PawnPersonalityType";
constexpr auto kTone = "app.SoundVoiceManager.VoiceToneType";

// The dump names the enums but doesn't list their constants. Check the live literal table
// before passing values from a peer to the catalog. Never assume PersonalityID is a voice ID.
bool voiceEnumValue(const char* name, uint32_t value) {
    const auto type = findType(name);
    const auto* types = api().type_definition;
    const auto* fields = api().field;
    if (!type || !types->is_enum(type) || !fields->get_init_data || !fields->is_literal) return false;
    const auto bytes = types->get_valuetype_size(type);
    if (bytes != 1 && bytes != 2 && bytes != 4) return false;
    for (const auto field : fieldsOf(type)) {
        if (!field || !fields->is_literal(field) || fields->get_type(field) != type) continue;
        const auto data = fields->get_init_data(field);
        if (!data) continue;
        uint32_t literal{};
        std::memcpy(&literal, data, bytes);
        if (literal == value) return true;
    }
    return false;
}
} // namespace

std::optional<uint32_t> capturePawnVoice(Object character) {
    constexpr auto context = "app.PawnDataContext";
    const auto human = getObject(character, "app.Character", "get_Human()", kHuman);
    const auto data = getObject(human, kHuman, "get_PawnDataContext()", context);
    if (!data) return {};
    const auto gender = read<uint32_t>(findMethod(context, "get_VoiceGender()", kGender), data);
    const auto tone = read<uint32_t>(findMethod(context, "get_VoiceToneType()", kTone), data);
    const auto personality = read<uint32_t>(findMethod(context, "get_Personality()", kPersonality), data);
    if (!gender || !tone || !personality || *gender > 255 || *tone > 255 ||
        !voiceEnumValue(kGender, *gender) || !voiceEnumValue(kTone, *tone) ||
        !voiceEnumValue(kPersonality, *personality)) return {};
    void* args[]{slot(*personality)};
    const auto convert = findStaticMethod(kSound, "convertPawnPersonalityToVoice(app.PersonalityDefine.PersonalityID)",
                                          kVoicePersonality);
    const auto voice = read<uint32_t>(convert, nullptr, args);
    if (!voice || *voice > 255 || !voiceEnumValue(kVoicePersonality, *voice)) return {};
    // Keep PawnVoiceProfileMsg unchanged. Old clients use this opaque ID for spatial voice selection.
    return kPawnVoiceTag | (*gender << 16) | (*voice << 8) | *tone;
}

Object pawnTalkContainer(uint32_t voiceTypeId) {
    if ((voiceTypeId & 0xFF000000u) != kPawnVoiceTag) return nullptr;
    const auto gender = (voiceTypeId >> 16) & 255u;
    const auto personality = (voiceTypeId >> 8) & 255u;
    const auto tone = voiceTypeId & 255u;
    if (!voiceEnumValue(kGender, gender) || !voiceEnumValue(kVoicePersonality, personality) ||
        !voiceEnumValue(kTone, tone)) return nullptr;
    const auto manager = getManagedSingleton(kSound);
    void* args[]{slot(gender), slot(personality), slot(tone), nullptr};
    // requestCreatePawnVoice requires an instance ID and a managed completion callback.
    // Borrow only a resident talk container. Never register or replace the rental's own voice.
    const auto ready = findMethod(kSound, "checkSetupPawnTalk(app.Gender,app.SoundVoiceManager.PawnPersonalityType,"
        "app.SoundVoiceManager.VoiceToneType)", "System.Boolean");
    if (!read<uint8_t>(ready, manager, std::span{args}.first<3>()).value_or(0)) return nullptr;
    return getObject(manager, kSound, "getPawnTalkContainer(app.Gender,app.SoundVoiceManager.PawnPersonalityType,"
        "app.SoundVoiceManager.VoiceToneType,System.Boolean)", "app.WwiseContainerApp", args);
}

bool playPawnVoice(Object character, const VoiceGrantMsg& grant) {
    constexpr auto voice = "app.WwiseVoiceController";
    const auto key = grant.intent.lineKey;
    const auto trigger = static_cast<uint32_t>(key);
    if (!character || !isPawnTalkLine(grant.intent)) return false;
    const auto controller = component(character, voice);
    if (!controller || read<uint8_t>(findMethod(voice, "get_IsPlayingVoice()", "System.Boolean"),
                                    controller).value_or(1)) return false;
    const auto container = pawnTalkContainer(static_cast<uint32_t>(key >> 32));
    if (!container) return false;
    void* args[]{container, slot(trigger), nullptr};
    const auto method = findMethod(voice, "trigger(app.WwiseContainerApp,System.UInt32,System.Boolean)", "System.UInt32");
    return read<uint32_t>(method, controller, args).value_or(0) != 0;
}

namespace {
constexpr auto kTime = "app.TimeManager";
constexpr auto kWeather = "app.WeatherManager";

// The dump names State but does not enumerate it. Read the actual look's State through TDB.
std::optional<uint32_t> weatherState(Object manager) {
    const auto type = findType("app.WeatherManager.WeatherLookData");
    const auto state = findType("app.WeatherManager.WeatherLookData.State");
    const auto* types = api().type_definition;
    const auto* fields = api().field;
    if (!manager || !type || !state || !types->is_enum(state)) return {};
    const auto field = types->find_field(findType(kWeather), "_WeatherLookData");
    if (!field || fields->get_type(field) != type || fields->is_static(field)) return {};
    const bool valueType = types->is_valuetype(type);
    void* data = valueType ? fields->get_data_raw(field, manager, false) : objectField(manager, field);
    if (!data) return {};
    for (auto f : fieldsOf(type)) {
        if (fields->is_static(f) || fields->get_type(f) != state) continue;
        const auto ptr = fields->get_data_raw(f, data, valueType);
        const auto size = types->get_valuetype_size(state);
        if (!ptr || !size || size > 4) return {};
        uint32_t value{};
        std::memcpy(&value, ptr, size);
        return value;
    }
    return {};
}
} // namespace

WorldStateSyncMsg sampleWorld() {
    WorldStateSyncMsg state;
    const auto time = getManagedSingleton(kTime);
    const auto day = read<int32_t>(findMethod(kTime, "get_InGameDay()", "System.Int32"), time);
    const auto hour = read<int32_t>(findMethod(kTime, "get_InGameHour()", "System.Int32"), time);
    const auto minute = read<int32_t>(findMethod(kTime, "get_InGameMinute()", "System.Int32"), time);
    if (day && hour && minute) {
        state.day = *day;
        state.hour = *hour;
        state.minute = *minute;
        state.flags |= 1;
    }
    const auto weather = read<uint32_t>(findMethod(kWeather, "get_NowWeatherEnum()", "app.WeatherManager.WeatherEnum"),
                                        getManagedSingleton(kWeather));
    if (weather && *weather > 0 && *weather < 16) {
        state.weather = *weather;
        state.flags |= 2;
    }
    const auto pose = sampleTransform(manualPlayer());
    if (transform.universal && (pose.flags & 1) && validPose(pose.position, pose.rotation)) {
        state.hostPos = pose.position;
        state.hostRot = pose.rotation;
        state.flags |= 4;
    }
    return state;
}

bool applyWorldLook(const WorldStateSyncMsg& state) {
    if (!isGamePlaying() || isSaveDataManagerBusy()) return false;
    if ((state.flags & 1) && state.day >= 0 && state.day <= 1000000 &&
        state.hour >= 0 && state.hour < 24 && state.minute >= 0 && state.minute < 60) {
        void* args[]{slot(static_cast<uint32_t>(state.day)), slot(static_cast<uint32_t>(state.hour)),
                     slot(static_cast<uint32_t>(state.minute)), nullptr};
        call(getManagedSingleton(kTime), kTime, "setTimeLook(System.Int32,System.Int32,System.Int32,System.Boolean)", args);
    }
    if (!(state.flags & 2) || !state.weather || state.weather >= 16) return false;
    const auto manager = getManagedSingleton(kWeather);
    const auto area = read<uint32_t>(findMethod(kWeather, "get_NowArea()", "app.WeatherArea"), manager);
    if (!area || !weatherState(manager) ||
        !findMethod(kWeather, "deactivateWeatherLook(app.WeatherManager.WeatherLookData.State)", "System.Void")) return false;
    void* args[]{slot(state.weather), slot(*area)};
    return call(manager, kWeather, "changeWeatherLook(app.WeatherManager.WeatherEnum,app.WeatherArea)", args);
}

bool releaseTimeLook() {
    const auto time = getManagedSingleton(kTime);
    const auto day = read<int32_t>(findMethod(kTime, "get_InGameDay()", "System.Int32"), time);
    const auto hour = read<int32_t>(findMethod(kTime, "get_InGameHour()", "System.Int32"), time);
    const auto minute = read<int32_t>(findMethod(kTime, "get_InGameMinute()", "System.Int32"), time);
    if (!day || !hour || !minute || *day < 0 || *day > 1000000 ||
        *hour < 0 || *hour >= 24 || *minute < 0 || *minute >= 60) return false;
    void* args[]{slot(static_cast<uint32_t>(*day)), slot(static_cast<uint32_t>(*hour)),
                 slot(static_cast<uint32_t>(*minute)), nullptr};
    return call(time, kTime, "setTimeLook(System.Int32,System.Int32,System.Int32,System.Boolean)", args);
}

bool releaseWeather() {
    const auto manager = getManagedSingleton(kWeather);
    const auto state = weatherState(manager);
    if (!state) return false;
    void* args[]{slot(*state)};
    return call(manager, kWeather, "deactivateWeatherLook(app.WeatherManager.WeatherLookData.State)", args);
}

bool warpToHost(Vec3 position, Quat rotation) {
    if (!transform.universal || !validPose(position, rotation) || !isGamePlaying() || isSaveDataManagerBusy()) return false;
    const auto type = findType("app.CharacterWarpOption");
    const auto field = type ? api().type_definition->find_field(type, "ClearPosRotHistory") : nullptr;
    if (!field || api().field->get_offset_from_base(field) != 0x10 || api().field->get_type(field) != type) return false;
    const auto option = objectField(nullptr, field);
    if (!option) return false;
    Position world{position.x, position.y, position.z, 0};
    alignas(16) auto rot = rotation;
    void* args[]{&world, &rot, option};
    if (!call(manualPlayer(), "app.Character", "warp(via.Position,via.Quaternion,app.CharacterWarpOption)", args)) return false;
    comebackMainPawn();
    return true;
}

bool resetPawnLostTimer(uint32_t id) {
    void* args[]{slot(id)};
    return id && call(getManagedSingleton(kPawn), kPawn, "resetPawnLostTimer(app.CharacterID)", args);
}

bool isClimbingCharacter(Object character) {
    return read<uint8_t>(game.climb, character).value_or(0) != 0 ||
           read<uint8_t>(game.climbOrStand, character).value_or(0) != 0;
}

bool comebackMainPawn() {
    reframework::InvokeRet ignored{};
    return invokeMethod(game.comeback, getManagedSingleton(kPawn), ignored);
}

static Object verifiedMainPawn(Object character) {
    if (!onUpdate() || !isGamePlaying() || !instanceOf(character, findType("app.Character"))) return nullptr;
    // app.Pawn is a separate object. Recheck the association after comebackMainPawn.
    const auto manager = getManagedSingleton(kPawn);
    const auto pawn = getObject(manager, kPawn, "get_MainPawn()", "app.Pawn");
    if (!pawn) return nullptr;
    if (pawnCharacter(pawn) != character) {
        void* args[]{character, nullptr};
        if (getObject(manager, kPawn, "getPartyPawn(app.Character,System.Boolean)", "app.Pawn", args) != pawn)
            return nullptr;
    }
    return pawn;
}

static FollowWake readFollowState(Object pawn, Object character, Object player) {
    FollowWake wake;
    const auto from = characterPosition(character);
    const auto to = characterPosition(player);
    if (from && to) wake.distToPlayer = std::hypot(from->x - to->x, from->y - to->y, from->z - to->z);
    const auto flag = [pawn](const char* signature) -> std::optional<bool> {
        const auto value = read<uint8_t>(findMethod("app.Pawn", signature, "System.Boolean"), pawn);
        if (!value) return std::nullopt;
        return *value != 0;
    };
    wake.naviConnect = flag("get_IsNaviConnectToPL()");
    wake.failedToWp = flag("get_IsFailedToWayPointUntilWarp()");
    wake.playerNaviDist = readNonNeg(findMethod("app.Pawn", "get_PlayerNaviDistance()", "System.Single"), pawn);
    wake.activeOrder = read<int32_t>(game.activeOrder, pawn);
    return wake;
}

FollowWake sampleMainPawnFollow(Object character) {
    const auto pawn = verifiedMainPawn(character);
    return pawn ? readFollowState(pawn, character, manualPlayer()) : FollowWake{};
}

FollowWake wakeMainPawnFollow(Object character) {
    const auto pawn = verifiedMainPawn(character);
    if (!pawn) return {};
    const auto player = manualPlayer();
    const auto target = getObject(player, "via.Component", "get_GameObject()", "via.GameObject");
    const auto nav = getObject(pawn, "app.Pawn", "get_CachedNavigationAI()", "app.NavigationAI");
    reframework::InvokeRet ignored{};
    const bool reset = invokeMethod(findMethod("app.NavigationAI", "resetOldFailedData()", "System.Void"),
                                    nav, ignored);
    void* args[]{target};
    const bool follow = target && invokeMethod(findMethod("app.Pawn", "setFollowObject(via.GameObject)", "System.Void"),
                                                pawn, ignored, args);
    const bool start = target && invokeMethod(findMethod("app.NavigationAI", "setNavigationStart(via.GameObject)",
                                                         "System.Void"), nav, ignored, args);
    // Notify the pawn AI and refresh its targets without writing a transform.
    const bool warp = invokeMethod(game.pawnWarp, pawn, ignored);
    const bool move = invokeMethod(game.moveTarget, pawn, ignored);
    const bool current = invokeMethod(game.currentTargetMovePos, pawn, ignored);
    auto wake = readFollowState(pawn, character, player);
    wake.resetOk = reset;
    wake.followOk = follow;
    wake.navStartOk = start;
    wake.pawnWarpOk = warp;
    wake.moveTargetOk = move && current;
    if (game.comeOrder && game.setActiveOrder && game.updateActiveOrder && wake.activeOrder == 0 &&
        wake.distToPlayer.value_or(0.0f) > 6.0f) {
        void* order[]{reinterpret_cast<void*>(static_cast<uintptr_t>(*game.comeOrder))};
        wake.orderComeOk = invokeMethod(game.setActiveOrder, pawn, ignored, order) &&
                           invokeMethod(game.updateActiveOrder, pawn, ignored);
        wake.activeOrder = read<int32_t>(game.activeOrder, pawn);
    }
    return wake;
}

std::vector<ActiveQuestState> sampleActiveQuests() {
    if (!onUpdate() || !game.activeQuests || !game.questCount || !game.questItem ||
        !game.questResult || !game.clearCount) return {};
    const auto manager = getManagedSingleton(kQuest);
    const auto list = read<Object>(game.activeQuests, manager).value_or(nullptr);
    const auto count = read<int32_t>(game.questCount, list);
    if (!count || *count <= 0) return {};
    std::vector<ActiveQuestState> states;
    for (int32_t i = 0; i < std::min(*count, 64); ++i) {
        void* index[]{reinterpret_cast<void*>(static_cast<uintptr_t>(i))};
        const auto id = read<uint32_t>(game.questItem, list, index);
        if (!id || *id == UINT32_MAX) continue;
        void* args[]{reinterpret_cast<void*>(static_cast<uintptr_t>(*id))};
        const auto result = read<int32_t>(game.questResult, manager, args);
        const auto clears = read<int32_t>(game.clearCount, manager, args);
        if (!result || !clears || *clears < 0) continue;
        // Result numbers are a progress proxy. Reserve the upper half for clear records
        // so a first clear advances even when the result number resets.
        const bool complete = *clears > 0;
        const auto stage = complete ? (0x80000000u | static_cast<uint32_t>(*clears))
                                    : static_cast<uint32_t>(std::max(*result, 0));
        states.push_back({*id, stage, static_cast<uint8_t>(complete ? 2 : 1)});
    }
    if (read<int32_t>(game.questCount, list) != count) return {};
    return states;
}

std::optional<std::vector<uint32_t>> readCanonicalPartyIds() {
    if (!onUpdate() || !game.idsVerified || !game.item) return std::nullopt;
    const auto list = read<Object>(game.savedParty, getManagedSingleton(kPawn)).value_or(nullptr);
    const auto count = read<int32_t>(game.count, list);
    if (!count || *count < 0 || *count > 64) return std::nullopt;
    std::vector<uint32_t> ids;
    for (int32_t i = 0; i < *count; ++i) {
        void* index[]{reinterpret_cast<void*>(static_cast<uintptr_t>(i))};
        const auto id = read<uint32_t>(game.item, list, index);
        if (!id) return std::nullopt;
        ids.push_back(*id);
    }
    if (read<int32_t>(game.count, list) != count) return std::nullopt;
    return ids;
}

void clearMotionHistory() {
    motionHistory.clear();
    seekLogCount = 0;
    changeLogCount = 0;
}

bool isGamePlaying() {
    const bool playing = read<uint8_t>(game.playing, getManagedSingleton(kFlow)).value_or(0) != 0;
    if (!playing && onUpdate()) {
        clearMotionHistory();
    }
    return playing;
}
bool isInGamePhase() { return read<uint8_t>(game.inGame, getManagedSingleton(kFlow)).value_or(0) != 0; }
bool isTitleMenuPhase() { return read<uint8_t>(game.title, getManagedSingleton(kFlow)).value_or(0) != 0; }
int32_t flowPhase() { return read<int32_t>(game.flowPhase, getManagedSingleton(kFlow)).value_or(-1); }
bool isTitleEnvComplete() { return read<uint8_t>(game.titleEnvComplete, getManagedSingleton(kFlow)).value_or(0) != 0; }

namespace {
template<class T>
std::optional<T> readInstanceField(Type type, Object instance, const char* name) {
    if (!onUpdate() || !type || !instance || !api().type_definition->find_field || !api().field->get_data_raw) {
        return std::nullopt;
    }
    const auto field = api().type_definition->find_field(type, name);
    if (!field || api().field->is_static(field)) return std::nullopt;
    const void* raw = api().field->get_data_raw(field, instance, false);
    if (!raw) return std::nullopt;
    T value{};
    std::memcpy(&value, raw, sizeof(T));
    return value;
}
} // namespace

namespace {
std::atomic_bool pendingTitleStart_{false};
std::atomic<uint64_t> pendingTitleStartDeadlineMs_{0};
unsigned int titleHookId_{0};

int titleUpdatePre(int argc, void** argv, REFrameworkTypeDefinitionHandle*, unsigned long long) noexcept {
    expireTitleStart();
    if (!pendingTitleStart_.load()) return REFRAMEWORK_HOOK_CALL_ORIGINAL;
    try {
        UpdateScope scope;
        const auto uiType = findType("app.ui030201");
        Object self{};
        if (argc > 1 && argv && instanceOf(static_cast<Object>(argv[1]), uiType)) {
            self = static_cast<Object>(argv[1]);
        } else if (argc > 0 && argv && instanceOf(static_cast<Object>(argv[0]), uiType)) {
            self = static_cast<Object>(argv[0]);
        }
        if (!self) {
            if (pendingTitleStart_.exchange(false)) logLine("error=dd2_title_hook_no_self");
            return REFRAMEWORK_HOOK_CALL_ORIGINAL;
        }
        const int32_t flowNow = readInstanceField<int32_t>(uiType, self, "FlowNow").value_or(-1);
        if (flowNow != 5 /* Title */ && flowNow != 11 /* SelectMenu */) {
            return REFRAMEWORK_HOOK_CALL_ORIGINAL;
        }
        if (!pendingTitleStart_.exchange(false)) return REFRAMEWORK_HOOK_CALL_ORIGINAL;
        const int32_t latest = read<int32_t>(game.uiTitleLatest, self).value_or(-1);
        // Latest, Base, BackLatest, BackBase or SystemMenuSave only.
        if (latest != 2 && latest != 3 && latest != 4 && latest != 5 && latest != 9) {
            logLine(std::format("event=dd2_title_ui_start_refused latest={}", latest));
            return REFRAMEWORK_HOOK_CALL_ORIGINAL;
        }
        const auto startField = api().type_definition->find_field(uiType, "Start");
        void* raw = startField && !api().field->is_static(startField) &&
            api().field->get_type(startField) == findType("app.MainFlowManager.StartType")
            ? api().field->get_data_raw(startField, self, false) : nullptr;
        if (!raw) {
            logLine("error=dd2_title_start_field_unavailable");
            return REFRAMEWORK_HOOK_CALL_ORIGINAL;
        }
        std::memcpy(raw, &latest, sizeof(latest));
        constexpr int32_t kFlowIdFadeOut = 22; // app.ui030201.FlowId::FadeOut
        void* args[]{reinterpret_cast<void*>(static_cast<uintptr_t>(kFlowIdFadeOut)),
                     reinterpret_cast<void*>(static_cast<uintptr_t>(0))};
        reframework::InvokeRet ignored{};
        const bool ok = invokeMethod(game.uiTitleSetFlow, self, ignored, args);
        logLine(std::format("event=dd2_title_ui_start flowNow={} latest={} setFlowOk={}",
                            flowNow, latest, ok));
    } catch (...) {
        pendingTitleStart_.store(false);
        logLine("error=dd2_title_hook");
    }
    return REFRAMEWORK_HOOK_CALL_ORIGINAL;
}
} // namespace

void expireTitleStart() noexcept {
    if (pendingTitleStart_.load() && GetTickCount64() > pendingTitleStartDeadlineMs_.load() &&
        pendingTitleStart_.exchange(false)) logLine("event=dd2_title_ui_start_expired");
}

bool startLatestSave() {
    if (!onUpdate() || !isTitleMenuPhase() || !game.uiTitleUpdate ||
        !game.uiTitleLatest || !game.uiTitleSetFlow) return false;
    if (!titleHookId_) {
        const auto* functions = reframework::API::get()->sdk()->functions;
        if (!functions || !functions->add_hook) return false;
        titleHookId_ = functions->add_hook(game.uiTitleUpdate, titleUpdatePre, nullptr, false);
        if (!titleHookId_) return false;
    }
    pendingTitleStartDeadlineMs_.store(GetTickCount64() + 15000);
    pendingTitleStart_.store(true);
    logLine(std::format("event=dd2_start_latest_armed hookId={}", titleHookId_));
    return true;
}

void shutdownTitleHook() noexcept {
    pendingTitleStart_.store(false);
    if (titleHookId_ && game.uiTitleUpdate) {
        try {
            const auto* functions = reframework::API::get()->sdk()->functions;
            if (functions && functions->remove_hook) {
                functions->remove_hook(game.uiTitleUpdate, titleHookId_);
            }
            titleHookId_ = 0;
        } catch (...) {
            logLine("error=dd2_title_hook_remove");
        }
    }
}

bool triggerAutosave() {
    if (!isGamePlaying() || !game.autosave) return false;
    const auto manager = getManagedSingleton(kFlow);
    if (!manager) return false;
    // Prefer real non-manual autosave enum values (never 0 = AutoSaveRequestType::None).
    constexpr int32_t preferred[]{8, 3, 7, 9, 14, 2, 5, 1, 6, 10, 11, 12, 13, 15};
    int32_t reqType = 8; // PartyPawn
    if (game.checkSaveValid) {
        for (const int32_t t : preferred) {
            void* a[]{reinterpret_cast<void*>(static_cast<uintptr_t>(t))};
            const bool manual = game.isSlotManual &&
                read<uint8_t>(game.isSlotManual, manager, a).value_or(0) != 0;
            const bool valid = read<uint8_t>(game.checkSaveValid, manager, a).value_or(0) != 0;
            if (!manual && valid) {
                reqType = t;
                break;
            }
        }
    }
    logLine(std::format("event=dd2_autosave_request type={}", reqType));
    // Each SDK argument occupies one pointer-sized slot, including integer values.
    void* args[]{reinterpret_cast<void*>(static_cast<uintptr_t>(reqType)), nullptr, nullptr, nullptr};
    reframework::InvokeRet ignored{};
    return invokeMethod(game.autosave, manager, ignored, args);
}

bool triggerOnlineTest() {
    void* args[]{nullptr, nullptr, nullptr, nullptr};
    reframework::InvokeRet ignored{};
    return invokeMethod(game.online, getManagedSingleton("app.NetworkManager"), ignored, args);
}

bool nudgeMainPawn(float dx, float dz) {
    if (!onUpdate() || !std::isfinite(dx) || !std::isfinite(dz) ||
        std::abs(dx) > 12.0f || std::abs(dz) > 12.0f ||
        !transform.universal || !transform.safeWarp || !isGamePlaying()) return false;
    const auto pawns = findPawns();
    const auto object = getObject(pawns.main, "app.Character", "get_Transform()", "via.Transform");
    auto target = readPosition(object);
    const auto current = read<Quat>(transform.rotation, object);
    if (!target || !current || !validRotation(*current)) return false;
    target->x += dx;
    target->z += dz;
    if (!std::isfinite(target->x) || !std::isfinite(target->y) || !std::isfinite(target->z)) return false;
    alignas(16) auto rotation = *current;
    void* args[]{pawns.main, &*target, &rotation};
    reframework::InvokeRet ignored{};
    return invokeMethod(transform.safeWarp, pawns.manager, ignored, args);
}

bool testDismissPawn(uint32_t& charId) {
    if (!onUpdate() || !isGamePlaying()) return false;
    const auto pawns = findPawns();
    if (!pawns.count) return false;
    const auto character = pawns.support.front();
    const auto id = characterId(character);
    if (!id) return false;
    charId = *id;
    const auto dismiss = findMethod(kPawn, "dismissPawn(app.Character)", "System.Void");
    void* args[]{character};
    reframework::InvokeRet ignored{};
    return invokeMethod(dismiss, pawns.manager, ignored, args);
}

namespace {
Vec3 sampleVelocity(Object character, Vec3 position) {
    const auto key = reinterpret_cast<uintptr_t>(character);
    if (motionHistory.size() >= 128 && !motionHistory.contains(key)) {
        const auto oldest = std::ranges::min_element(motionHistory, {}, [](const auto& entry) {
            return entry.second.ms;
        });
        motionHistory.erase(oldest);
    }
    auto& prev = motionHistory[key];
    // Streaming, profiles and status may all sample the same actor during one update.
    if (prev.ms == frameMs) return prev.velocity;
    const auto elapsed = frameMs - prev.ms;
    Vec3 velocity{};
    if (prev.ms && elapsed <= 500) {
        const auto speed = [elapsed](float delta) {
            const auto v = delta * (1000.0f / static_cast<float>(elapsed));
            return std::isfinite(v) ? std::clamp(v, -50.0f, 50.0f) : 0.0f;
        };
        velocity = {speed(position.x - prev.position.x), speed(position.y - prev.position.y),
                    speed(position.z - prev.position.z)};
    }
    prev = {position, velocity, frameMs};
    return velocity;
}
} // namespace

ActorStateSample sampleTransform(Object character, uint32_t* motionBankId) {
    if (motionBankId) *motionBankId = 0;
    const auto object = getObject(character, "app.Character", "get_Transform()", "via.Transform");
    const auto p = readPosition(object);
    const auto q = read<Quat>(transform.rotation, object);
    if (!p || !q || !validRotation(*q)) return {};
    ActorStateSample sample{};
    sample.position = {static_cast<float>(p->x), static_cast<float>(p->y), static_cast<float>(p->z)};
    if (!finite(sample.position)) return {};
    sample.rotation = *q;
    const auto positive = [](Method method, Object self) {
        const auto value = readNonNeg(method, self);
        return value && *value > 0.0f ? *value : 0.0f;
    };
    const float origMax = positive(game.originalMaxHp, character);
    const float reducedMax = positive(game.reducedMaxHp, character);
    const float origRatio = readNonNeg(game.originalHpRatio, character).value_or(-1.0f);
    const auto hit = read<Object>(game.hit, character).value_or(nullptr);
    const auto manager = read<Object>(game.staminaManager, character).value_or(nullptr);
    const auto readFloatField = [](const char* typeName, Object obj, const char* fieldName) -> float {
        if (!obj || !api().type_definition->find_field || !api().field->get_data_raw) return 0.0f;
        const auto type = findType(typeName);
        if (!type) return 0.0f;
        const auto field = api().type_definition->find_field(type, fieldName);
        if (!field || api().field->is_static(field)) return 0.0f;
        const void* raw = api().field->get_data_raw(field, obj, false);
        if (!raw) return 0.0f;
        float v{};
        std::memcpy(&v, raw, sizeof(v));
        return std::isfinite(v) ? v : 0.0f;
    };
    const float hitReducedField = readFloatField("app.HitController", hit, "<ReducedMaxHp>k__BackingField");
    const float stamField = readFloatField("app.StaminaManager", manager, "<RemainingAmount>k__BackingField");
    const float stamMaxField = readFloatField("app.StaminaManager", manager, "<MaxValue>k__BackingField");
    sample.maxHp = hitReducedField > 0.0f ? hitReducedField : (reducedMax > 0.0f ? reducedMax : origMax);
    sample.hp = positive(game.hp, character);
    if (sample.hp == 0.0f) {
        sample.hp = positive(game.hitHp, hit);
        if (sample.hp == 0.0f) sample.hp = positive(game.currentHp, hit);
        if (sample.hp == 0.0f && sample.maxHp > 0.0f && origRatio >= 0.0f && origRatio <= 1.5f) {
            const float estimate = sample.maxHp * origRatio;
            if (std::isfinite(estimate)) sample.hp = estimate;
        }
    }
    static bool hpDiagLogged = false;
    if (!hpDiagLogged && isGamePlaying() && hit != nullptr) {
        hpDiagLogged = true;
        const float rawCharHp = readNonNeg(game.hp, character).value_or(-1.0f);
        const float rawHitHp = readNonNeg(game.hitHp, hit).value_or(-1.0f);
        const float rawStam = readNonNeg(game.stamina, manager).value_or(-1.0f);
        logLine(std::format(
            "event=dd2_hp_diag charHp={} origMax={} reducedMax={} ratio={} hitHp={} "
            "hitReducedField={} stamFn={} stamField={} stamMaxField={}",
            rawCharHp, origMax, reducedMax, origRatio, rawHitHp,
            hitReducedField, rawStam, stamField, stamMaxField));
    }
    if (stamField >= 0.0f && stamMaxField > 0.0f) {
        sample.stamina = stamField;
    } else if (const auto value = readNonNeg(game.stamina, manager)) {
        sample.stamina = *value;
    }
    sample.fullBody = sampleMotionLayer(character, 0);
    sample.upperBody = sampleMotionLayer(character, 1);
    sample.activeActionId = (sample.fullBody.flags & 1) ? sample.fullBody.motionId :
                            read<uint32_t>(game.step, character).value_or(0);
    if (motionBankId) *motionBankId = sample.fullBody.bankId;
    sample.vocationId = vocation(character);
    if (read<uint8_t>(findMethod("app.Character", "get_IsDrawedWeapon()", "System.Boolean"), character).value_or(0))
        sample.flags |= 2;
    sample.velocity = sampleVelocity(character, sample.position);
    const auto v = sample.velocity;
    const auto horizontalSq = v.x * v.x + v.z * v.z;
    sample.locomotionState = std::abs(v.y) > 1.5f ? 3u :
                             horizontalSq >= 16.0f ? 2u : horizontalSq >= 0.01f ? 1u : 0u;
    sample.flags |= 1;
    return sample;
}

uint64_t safeWarpCount() noexcept { return warpCount; }

bool validPose(Vec3 p, Quat rotation) {
    return finite(p) && validRotation(rotation) &&
           std::abs(p.x) <= 100000.0f && std::abs(p.y) <= 100000.0f && std::abs(p.z) <= 100000.0f;
}

TransformResult applyTransform(Object character, const ActorStateSample& state, bool allowPawnWarp) {
    const auto p = state.position;
    if (!(state.flags & 1) || !validPose(p, state.rotation)) return TransformResult::Failed;
    const auto object = getObject(character, "app.Character", "get_Transform()", "via.Transform");
    if (!object) return TransformResult::Failed;
    Vector local{p.x, p.y, p.z, 0};
    Position world{p.x, p.y, p.z, 0};
    alignas(16) auto rotation = state.rotation;
    reframework::InvokeRet ignored{};
    if (transform.universal && allowPawnWarp) {
        const auto current = readPosition(object);
        if (!current) return TransformResult::Failed;
        const double dx = world.x - current->x, dy = world.y - current->y, dz = world.z - current->z;
        const double distanceSquared = dx*dx + dy*dy + dz*dz;
        if (!std::isfinite(distanceSquared)) return TransformResult::Failed;
        if (distanceSquared > 25.0) {
            const auto now = GetTickCount64();
            const auto key = characterId(character).value_or(0);
            if (!key) return TransformResult::Failed;
            // Never evict an active cooldown, even during rapid character replacement.
            std::erase_if(lastWarpMs, [now](const auto& entry) { return now - entry.second >= 500; });
            if (lastWarpMs.size() >= 32 || !lastWarpMs.emplace(key, now).second) {
                return TransformResult::Deferred;
            }
            void* args[]{character, &world, &rotation};
            if (!invokeMethod(transform.safeWarp, getManagedSingleton(kPawn), ignored, args)) {
                return TransformResult::Failed;
            }
            ++warpCount;
            return TransformResult::Applied;
        }
    }
    void* positionArg[]{transform.universal ? static_cast<void*>(&world) : static_cast<void*>(&local)};
    void* rotationArg[]{&rotation};
    const bool applied = transform.setRotation && invokeMethod(transform.setPosition, object, ignored, positionArg) &&
                         invokeMethod(transform.setRotation, object, ignored, rotationArg);
    return applied ? TransformResult::Applied : TransformResult::Failed;
}

} // namespace ddcoop::dd2::sdk
