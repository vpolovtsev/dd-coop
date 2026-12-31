#include "dd2_sdk_helpers.hpp"
#include "tdb_probe.hpp"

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
struct MotionSample {
    Vec3 position{}, velocity{};
    uint64_t ms{};
};
thread_local std::unordered_map<uintptr_t, MotionSample> motionHistory;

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

    const auto count = m->get_num_params(method);
    REFrameworkMethodParameter params[4]{};
    unsigned written{};
    if (count > std::size(params)) return false;
    if (count) {
        if (m->get_params(method, params, sizeof(params), &written) != REFRAMEWORK_ERROR_NONE ||
            written != count) return false;
        unsigned char modifiers[4]{};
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
std::unordered_map<uintptr_t, uint64_t> lastWarpMs;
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
    Method weaponJob{}, rightWeapon{}, leftWeapon{}, physique{}, rightAppearance{}, leftAppearance{};
    Method allEnemies{}, isDead{}, setHp{};
    Method characterExp{}, addExp{}, expNotice{}, goldNotice{}, itemNotice{};
    Method getItem{}, itemData{}, getEnable{}, dropWarning{}, editLimited{};
    Method pawnWarp{}, moveTarget{}, currentTargetMovePos{}, activeOrder{}, setActiveOrder{}, updateActiveOrder{};
    std::optional<uint32_t> comeOrder;
    Method motion{}, layer{}, motionId{}, bankId{}, setMotion{}, climb{}, climbOrStand{}, comeback{};
    Method activeQuests{}, questResult{}, clearCount{}, questCount{}, questItem{};
    std::vector<int32_t> commonItems;
    uint64_t nextItemScanMs{};
    unsigned itemScanAttempts{};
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

std::optional<float> readNonNeg(Method method, Object self) {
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
    if (std::isfinite(value) && value >= 0.0f) return value;
    return std::nullopt;
}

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
    game.setMotion = check("app.Character", "setMotion(System.UInt32)", "System.Boolean");
    game.motion = check("app.Character", "get_Motion()", "via.motion.Motion");
    game.layer = check("via.motion.Motion", "getLayer(System.Int32)", "via.motion.TreeLayer");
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
        game.rightAppearance = check("app.Character", "get_AppearanceRightWeaponID()", "app.WeaponID");
        game.leftAppearance = check("app.Character", "get_AppearanceLeftWeaponID()", "app.WeaponID");
    }
    if (enum32("app.Character.PhysiqueEnum")) {
        game.physique = check("app.Character", "get_Physiqu()", "app.Character.PhysiqueEnum");
    }
    game.allEnemies = check(kEnemyManager, "getAllEnemies()", "app.Ch200000[]");
    game.isDead = check("app.Character", "get_IsDead()", "System.Boolean");
    game.setHp = check("app.HitController", "setHpValue(System.Single,System.Boolean)", "System.Void");
    game.addExp = check("app.ExpDispenser", "addExpAndJobPoint(app.CharacterID,System.Int32,System.Int32)",
                        "System.Void", true);
    game.expNotice = check("app.GuiManager", "addExpNotice(System.Int32,System.Int32)", "System.Void");
    game.characterExp = check("app.CharacterManager", "getCharacterExp(app.Character)", "System.Int32");
    game.goldNotice = check("app.GuiManager", "addGetGoldNotice(System.Int32)", "System.Void");
    game.itemNotice = check("app.GuiManager", "addGetItemNotice(System.Int32,System.Int32)", "System.Void");
    game.getItem = check(kItems, "getItem(System.Int32,System.Int32,app.Character)", "System.Void");
    game.itemData = check(kItems, "getItemData(System.Int32)", "app.ItemCommonParam");
    game.getEnable = check(kItems, "isGetEnable(System.Int32,System.Int32,app.CharacterID)", "System.Boolean");
    if (enum32("app.ItemIDEnum")) {
        game.dropWarning = check(kItems, "isDropWarningItem(app.ItemIDEnum)", "System.Boolean");
        game.editLimited = check(kItems, "isEditLimitedEquipItem(app.ItemIDEnum)", "System.Boolean");
    }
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

CharacterProfileMsg captureProfile(Object character, ActorKind kind) {
    const auto id = characterId(character);
    if (!id) return {};
    const auto sample = sampleTransform(character);
    if (!(sample.flags & 1)) return {};
    CharacterProfileMsg profile;
    profile.kind = kind;
    const auto job = read<uint32_t>(game.weaponJob, character);
    if (job && *job <= UINT16_MAX) profile.vocationId = static_cast<uint16_t>(*job);
    // Fixed right/left slots let an unequip replace a previously populated profile.
    const auto right = read<uint32_t>(game.rightWeapon, character);
    const auto left = read<uint32_t>(game.leftWeapon, character);
    if (right && left) profile.equipIds = {*right, *left};
    struct Metadata {
        char tag[4];
        uint32_t charaId;
        float maxHp, hp;
        uint32_t physique, rightAppearance, leftAppearance;
    };
    static_assert(sizeof(Metadata) == 28 && std::is_trivially_copyable_v<Metadata>);
    const Metadata data{{'D','D','2','P'}, *id, sample.maxHp, sample.hp,
                        read<uint32_t>(game.physique, character).value_or(0),
                        read<uint32_t>(game.rightAppearance, character).value_or(0),
                        read<uint32_t>(game.leftAppearance, character).value_or(0)};
    const auto bytes = std::as_bytes(std::span{&data, 1});
    profile.appearanceBlob.assign(bytes.begin(), bytes.end());
    return profile;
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
        if (!instanceOf(enemy, element)) enemy = nullptr;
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
    if (!onUpdate() || !std::isfinite(hp) || hp < 0.0f || !instanceOf(enemy, findType(kEnemy))) return false;
    const auto maxHp = sampleTransform(enemy).maxHp;
    if (!(maxHp > 0.0f && hp <= maxHp)) return false;
    const auto hit = read<Object>(game.hit, enemy).value_or(nullptr);
    // REFramework takes the float bits in a pointer-sized argument slot.
    void* args[]{reinterpret_cast<void*>(static_cast<uintptr_t>(std::bit_cast<uint32_t>(hp))), nullptr};
    reframework::InvokeRet ignored{};
    return invokeMethod(game.setHp, hit, ignored, args);
}

int32_t characterExp(Object character) {
    if (!onUpdate() || !instanceOf(character, findType("app.Character"))) return 0;
    void* args[]{character};
    return read<int32_t>(game.characterExp, getManagedSingleton("app.CharacterManager"), args).value_or(0);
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

void refreshCommonItems() {
    // The TDB is ready at the title screen, before the item dictionary is populated.
    if (!onUpdate() || !game.commonItems.empty() || game.itemScanAttempts >= 5 ||
        frameMs < game.nextItemScanMs || !game.itemData || !game.dropWarning || !game.editLimited ||
        !isGamePlaying() || isSaveDataManagerBusy()) return;
    const auto manager = getManagedSingleton(kItems);
    const auto type = findType("app.ItemIDEnum");
    const auto param = findType("app.ItemCommonParam");
    const auto* fields = api().field;
    game.nextItemScanMs = frameMs + (2000ull << game.itemScanAttempts);
    ++game.itemScanAttempts;
    if (type && param && instanceOf(manager, findType(kItems))) {
        for (int32_t candidate = 1; candidate <= 64; ++candidate) {
            const auto name = std::format("It{:06}", candidate);
            const auto field = api().type_definition->find_field(type, name.c_str());
            if (!field || !fields->is_static(field) || !fields->is_literal(field) ||
                fields->get_type(field) != type) continue;
            const void* raw = fields->get_init_data(field);
            if (!raw) raw = fields->get_data_raw(field, nullptr, false);
            if (!raw) continue;
            int32_t id{};
            std::memcpy(&id, raw, sizeof(id));
            if (id != candidate) continue;
            void* args[]{reinterpret_cast<void*>(static_cast<uintptr_t>(id))};
            const auto data = read<Object>(game.itemData, manager, args).value_or(nullptr);
            if (!instanceOf(data, param) || read<uint8_t>(game.dropWarning, manager, args).value_or(1) ||
                read<uint8_t>(game.editLimited, manager, args).value_or(1)) continue;
            game.commonItems.push_back(id);
        }
    }
    logLine(std::format("event=dd2_common_item_literals count={} attempt={}",
                        game.commonItems.size(), game.itemScanAttempts));
}

std::optional<int32_t> commonLootItem(uint32_t roll) {
    refreshCommonItems();
    if (!onUpdate() || game.commonItems.empty()) return std::nullopt;
    return game.commonItems[roll % game.commonItems.size()];
}

bool canGrantItem(int32_t itemId, int32_t count, uint32_t charaId) {
    if (!onUpdate() || !game.idsVerified || !charaId || itemId <= 0 || count <= 0) return false;
    const auto manager = getManagedSingleton(kItems);
    void* args[]{reinterpret_cast<void*>(static_cast<uintptr_t>(itemId)),
                 reinterpret_cast<void*>(static_cast<uintptr_t>(count)),
                 reinterpret_cast<void*>(static_cast<uintptr_t>(charaId))};
    const auto data = read<Object>(game.itemData, manager, std::span{args}.first(1)).value_or(nullptr);
    if (!instanceOf(data, findType("app.ItemCommonParam"))) return false;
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
    return invokeMethod(game.getItem, getManagedSingleton(kItems), ignored, args);
}

bool applyMotion(Object character, uint32_t motionId) {
    if (!motionId) return false;
    void* args[]{reinterpret_cast<void*>(static_cast<uintptr_t>(motionId))};
    return read<uint8_t>(game.setMotion, character, args).value_or(0) != 0;
}

bool sampleMotion(Object character, uint32_t& motionId, uint32_t& bankId) {
    motionId = bankId = 0;
    if (!game.layer || !game.motionId || !game.bankId) return false;
    const auto motion = read<Object>(game.motion, character).value_or(nullptr);
    void* args[]{nullptr}; // layer zero
    const auto layer = read<Object>(game.layer, motion, args).value_or(nullptr);
    const auto id = read<uint32_t>(game.motionId, layer);
    const auto bank = read<uint32_t>(game.bankId, layer);
    if (!id || !*id || !bank) return false;
    motionId = *id;
    bankId = *bank;
    return true;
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

void clearMotionHistory() { motionHistory.clear(); }

bool isGamePlaying() {
    const bool playing = read<uint8_t>(game.playing, getManagedSingleton(kFlow)).value_or(0) != 0;
    if (!playing && onUpdate()) {
        clearMotionHistory();
        if (game.itemScanAttempts && !isInGamePhase()) {
            game.commonItems.clear();
            game.itemScanAttempts = 0;
            game.nextItemScanMs = 0;
        }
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
    uint32_t bank{};
    if (!sampleMotion(character, sample.activeActionId, bank)) {
        sample.activeActionId = read<uint32_t>(game.step, character).value_or(0);
    }
    if (motionBankId) *motionBankId = bank;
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
            const auto key = reinterpret_cast<uintptr_t>(character);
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
