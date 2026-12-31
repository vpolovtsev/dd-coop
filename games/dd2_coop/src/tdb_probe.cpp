#include "tdb_probe.hpp"
#include "ddcoop/types.hpp"

#include <reframework/API.hpp>
#include <windows.h>

#include <cstring>
#include <format>
#include <mutex>
#include <string>

namespace ddcoop::dd2 {
namespace {

std::mutex logMutex;
std::ofstream logFile;

// Exact live DD2 v4.2.0.0 singletons & core types discovered from dd2_coop_types.txt.
constexpr const char* kTargetTypes[]{
    // Party / Characters / Pawns
    "app.PawnManager",
    "app.StrayPawnManager",
    "app.CharacterManager",
    "app.Character",
    "app.MainFlowManager",
    "via.Transform",
    "app.CharacterEditManager",
    "app.CharacterParameterHolder",
    "app.CharacterListHolder",
    "app.EquipmentManager",
    "app.FormationManager",
    "app.PartyTaskController",
    "app.PartyReviveAction",
    "app.PossessionManager",
    // AI / Combat / Enemies
    "app.AIManager",
    "app.AISituationManager",
    "app.EnemyManager",
    "app.MonsterManager",
    "app.BattleManager",
    "app.HateManager",
    "app.HitManager",
    // Voice / Talk / Audio / Subtitles
    "app.TalkManager",
    "app.TalkEventManager",
    "app.SoundVoiceManager",
    "app.SoundManagerApp",
    "app.SoundSpaceManager",
    "app.MessageManager",
    "app.GuiManager",
    "app.PawnTalkSettings",
    // Save / Network / Rift / Progression / World
    "app.SaveDataManager",
    "app.RimStoneManager",
    "app.OnlinePawnCacheManager",
    "app.NetworkManager",
    "app.NetworkModeController",
    "app.ItemManager",
    "app.QuestManager",
    "app.SuddenQuestManager",
    "app.TimeManager",
    "app.WeatherManager",
    // Flow / Title / Input (Phase 2B in-process world entry & autosave enum values)
    "app.MainFlowManager.StartType",
    "app.MainFlowManager.Phase",
    "app.MainFlowManager.AutoSaveRequestType",
    "app.MainFlowContinueClass",
    "app.ui010101",
    "app.UserInputManager",
    // Loading/title flow diagnostics (Phase 2B StartLoad=21 diagnosis)
    "app.MainFlowManager.SceneType",
    "app.MainFlowManager.LoadingState",
    "app.ui030201",
    "app.ui030301",
    "app.TitleEnvController",
    "app.MainContentsController",
    "app.ui030201.FlowId",
    "app.TitleEnvController.Phase",
    "app.HitController",
    "app.StaminaManager",
    "via.physics.CharacterController",
    "via.physics.RequestSetCollider",
    // Network error/state enums (Phase 2B.5 M-1 deferred onError dispatch)
    "app.network.NetworkError",
    "app.network.NetworkError.ErrorCause",
    "app.OnlineState",
    // Milestone E Stage 2A: Native rewards, items, actors & pawn AI order/navigation
    "app.ExpDispenser",
    "app.ExpDispenser.ExpGranter",
    "app.JobPointCalculator",
    "app.CharacterStatusHolder",
    "app.HumanStatusContext",
    "app.Human",
    "app.Player",
    "app.Pawn",
    "app.ItemIDEnum",
    "app.ItemCashParam",
    "app.ItemManager.MoneyType",
    "app.PawnOrderController",
    "app.PawnOrderTargetController",
    "app.PawnOrderData",
    "app.NavigationAI",
    "app.AIDecisionMaker",
    "app.HumanNavigationController",
    "app.AISituationAgent",
    "app.AIBlackBoardController",
    // Wave 0 Priority 0: Animation, Pawn Replacement, Enemies, Warp
    "via.motion.Motion",
    "via.motion.TreeLayer",
    "via.motion.TransitionState",
    "via.motion.ExpressionUpdate",
    "via.Uint3",
    "app.ActionManager",
    "app.LocomotionController",
    "app.LocomotionAction",
    "app.LocomotionAction.EnumStep",
    "app.LocomotionSpeedTypeEnum",
    "app.Character.EnumLocomotionKind",
    "app.Accessor_CharacterMotionVariables",
    "app.Accessor_HumanMotionVariables",
    "app.HumanActionSelector",
    "app.HumanMotionLayerController",
    "app.HumanLocomotionAddBlendController",
    "app.HumanCommonActionController",
    "app.HumanMotionID",
    "app.LocomotionMotionSetting",
    "app.ForwardRootMotionController",
    "app.PawnManager.LostTimerStatus",
    "app.PawnWarpKeyLocationController",
    "app.PawnManager.PawnID",
    "app.Ch200000",
    "app.EnemyController",
    "app.ContextHolder",
    "app.UniqueID",
    "app.InstanceInfo",
    "app.CharacterWarpOption",
    // Wave 0 Priority 1: Appearance, Equipment, Names, Camera
    "app.PartSwapper",
    "app.PartSwapperRoot",
    "app.PartSwapHumanContext",
    "app.CharacterEditDefine.MetaData",
    "app.CharacterEditDefine.SwapInfo",
    "app.CharacterEditManager.SwapPrepareGroup",
    "app.CharacterEditManager.PartsInstantiate",
    "app.charaedit.ch000.AppearanceData",
    "app.charaedit.ch000.CostumeData",
    "app.ReadOnlyEquipData",
    "app.EquipData",
    "app.ItemCommonParam",
    "app.WeaponID",
    "app.Character.JobEnum",
    "app.JobContext",
    "app.HumanJobChanger",
    "app.PlayerPersonalDataContext",
    "app.PawnDataContext",
    "app.MainPawnDataContext",
    "app.PawnOwnerContext",
    "app.HumanCloneNode",
    "via.SceneManager",
    "via.SceneView",
    "via.Camera",
    "via.Joint",
    // Wave 0 Priority 2: Items, Gold, XP
    "app.ItemManager.GetItemEventType",
    "app.ItemDefine.GetItemOption",
    "app.ItemDropLottery",
    "app.ItemDropLottery.ItemResult",
    "app.ItemCashData",
    "app.ItemManager.StorageMasterData",
    "app.ItemDefine.StorageData",
    "app.ItemDefine.EnhanceParam",
    "app.ItemDefine.EquipmentAbilityParam",
    "app.TreasureBoxGimmickContext",
    "app.GatherContext",
    "app.CharaDropItemDriver",
    "app.ExpDispenser.ExpRecipient",
    "app.HitController.DamageInfo",
    "via.rds.Mandrake",
    // Wave 0 Priority 3: Dialogue, Voice, Time, Weather, Quests
    "app.TalkEventManager.RequestData",
    "app.TalkEventManager.PlayRequest",
    "app.TalkEventDefine.ID",
    "app.TalkEventDefine.EventType",
    "app.TalkEventPlayerInfo",
    "app.TalkEventDynamicResource",
    "app.TalkEventDialogueUserData.ChoiceSegment",
    "app.WwiseVoiceController",
    "app.WwiseContainerApp",
    "app.WwiseVoiceRequestData",
    "app.WwiseVoiceRequestDataTable",
    "soundlib.SoundManager.RequestInfo",
    "via.gui.GenderType",
    "app.WeatherManager.WeatherEnum",
    "app.WeatherArea",
    "app.TimeManager.TimeZoneType",
    "app.QuestDefine.ID",
    "app.QuestContext",
    "app.QuestProgressData",
    "app.QuestProcessor",
    "app.QuestController",
};

constexpr uint32_t kNumTargetTypes = static_cast<uint32_t>(sizeof(kTargetTypes) / sizeof(kTargetTypes[0]));

std::string safeFullName(const reframework::API::TypeDefinition* def) {
    if (!def) return "?";
    auto s = def->get_full_name();
    if (!s.empty() && s.back() == '\0') s.pop_back();
    if (s.empty()) return "?";
    return s;
}

void dumpSingleType(std::ofstream& out,
                    const reframework::API::TypeDefinition* def,
                    const char* requestedName,
                    bool isManagedSingleton,
                    uint32_t& totalMethods,
                    uint32_t& totalFields) {
    out << "=== TYPE " << requestedName
        << " found=" << (def ? "true" : "false")
        << " managed=" << (isManagedSingleton ? "true" : "false");
    if (!def) {
        out << " ===\n";
        return;
    }

    const auto numMethods = def->get_num_methods();
    const auto numFields = def->get_num_fields();
    out << " full=" << safeFullName(def)
        << " methods=" << numMethods
        << " fields=" << numFields
        << " size=" << def->get_size()
        << " ===\n";

    if (const auto* parent = def->get_parent_type()) {
        out << "  PARENT " << safeFullName(parent) << '\n';
    }

    // Read-only field metadata (never reads live field pointers or calls getters).
    const auto* tdApi = reframework::API::get()->sdk()->type_definition;
    const bool isEnum = tdApi && tdApi->is_enum(*def);
    const uint32_t enumSize = isEnum ? tdApi->get_valuetype_size(*def) : 0u;
    const auto fields = def->get_fields();
    for (const auto* f : fields) {
        if (!f) continue;
        const char* fn = f->get_name();
        const auto ftype = safeFullName(f->get_type());
        const bool isStatic = f->is_static();
        out << "  FIELD " << (isStatic ? "static " : "")
            << ftype << ' ' << (fn ? fn : "?")
            << " offset_base=0x" << std::hex << f->get_offset_from_base()
            << " offset_ptr=0x" << f->get_offset_from_fieldptr()
            << std::dec;
        if (isEnum && isStatic && f->is_literal() &&
            (enumSize == 1 || enumSize == 2 || enumSize == 4 || enumSize == 8)) {
            const void* raw = f->get_init_data();
            if (!raw) raw = f->get_data_raw(nullptr, false);
            if (raw) {
                int64_t val{};
                if (enumSize == 1) { int8_t v{}; std::memcpy(&v, raw, 1); val = v; }
                else if (enumSize == 2) { int16_t v{}; std::memcpy(&v, raw, 2); val = v; }
                else if (enumSize == 4) { int32_t v{}; std::memcpy(&v, raw, 4); val = v; }
                else { std::memcpy(&val, raw, 8); }
                out << " val=" << val;
            }
        }
        out << '\n';
        ++totalFields;
    }

    // Read-only method signatures (never invokes methods).
    const auto methods = def->get_methods();
    for (const auto* m : methods) {
        if (!m) continue;
        const char* mn = m->get_name();
        const auto ret = safeFullName(m->get_return_type());
        const bool isStatic = m->is_static();
        const int vidx = m->get_virtual_index();
        out << "  METHOD " << (isStatic ? "static " : "")
            << ret << ' ' << (mn ? mn : "?") << '(';
        const auto params = m->get_params();
        for (size_t i = 0; i < params.size(); ++i) {
            if (i > 0) out << ", ";
            const auto* pt = reinterpret_cast<const reframework::API::TypeDefinition*>(params[i].t);
            out << safeFullName(pt);
            if (params[i].name && params[i].name[0] != '\0') {
                out << ' ' << params[i].name;
            }
        }
        out << ')';
        if (vidx >= 0) out << " vidx=" << vidx;
        out << '\n';
        ++totalMethods;
    }
}

} // namespace

bool openLog(const std::filesystem::path& path) {
    std::lock_guard lock(logMutex);
    logFile.open(path, std::ios::app);
    return logFile.good();
}

void logLine(std::string_view message) noexcept {
    try {
        std::lock_guard lock(logMutex);
        logFile << "uptime_ms=" << GetTickCount64() << ' ' << message << '\n';
        logFile.flush();
    } catch (...) {
        // Logging must never propagate exceptions across the plugin ABI.
    }
}

void TdbProbe::tick(const std::filesystem::path& root, bool refresh) {
    if (refresh && sigsFinished_) {
        sigsFinished_ = false;
        sigCursor_ = sigMethods_ = sigFields_ = 0;
    }
    const auto now = GetTickCount64();
    const bool sample = refresh || now >= nextProbeMs_;
    if (indexFinished_ && sigsFinished_ && !sample) return;

    const auto& api = reframework::API::get();
    auto* tdb = api->tdb();
    const auto count = tdb ? tdb->get_num_types() : 0u;
    if (sample) {
        nextProbeMs_ = now + 60000;
        logLine(std::format("event=tdb types={}", count));
        if (count) {
            for (const auto* name : kTargetTypes) {
                const auto* def = tdb->find_type(name);
                logLine(std::format("event=manager name={} type={} managed={} methods={} fields={}",
                    name, def != nullptr, api->get_managed_singleton(name) != nullptr,
                    def ? def->get_num_methods() : 0u, def ? def->get_num_fields() : 0u));
            }
        }
    }
    if (!count) return;

    // 1. Native C++ read-only method & field signature dump (4 types per frame for zero stutter).
    if (!sigsFinished_) {
        if (!sigFile_.is_open()) {
            const auto data = root / "reframework" / "data";
            std::error_code ec;
            std::filesystem::create_directories(data, ec);
            if (!ec) {
                sigFile_.open(data / "dd2_coop_native_signatures.txt", std::ios::binary | std::ios::trunc);
            }
            if (!sigFile_.is_open()) {
                logLine("error=native_sigs_open_failed");
                sigsFinished_ = true;
            } else {
                sigFile_ << "# DD2 Co-op Phase 2A Native Read-Only TDB Signatures\n";
                sigFile_ << "# sha256=" << kDd2ExpectedExeSha256Hex << '\n';
                sigFile_ << "# tdb_types=" << count << '\n';
            }
        }
        if (!sigsFinished_) {
            for (unsigned i = 0; i < 4 && sigCursor_ < kNumTargetTypes; ++i) {
                const char* name = kTargetTypes[sigCursor_++];
                const auto* def = tdb->find_type(name);
                const bool managed = api->get_managed_singleton(name) != nullptr;
                dumpSingleType(sigFile_, def, name, managed, sigMethods_, sigFields_);
            }
            if (sigCursor_ >= kNumTargetTypes) {
                uint32_t dynamicTypes = 0;
                const uint32_t scanLimit = count < 500000u ? count : 500000u;
                for (uint32_t idx = 0; idx < scanLimit && dynamicTypes < 16u; ++idx) {
                    const auto* def = tdb->get_type(idx);
                    if (!def) continue;
                    const auto full = safeFullName(def);
                    bool matched = false;
                    constexpr std::string_view needle = "motionfsm";
                    if (full.size() >= needle.size()) {
                        for (size_t pos = 0; pos + needle.size() <= full.size(); ++pos) {
                            bool eq = true;
                            for (size_t k = 0; k < needle.size(); ++k) {
                                char c = full[pos + k];
                                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                                if (c != needle[k]) { eq = false; break; }
                            }
                            if (eq) { matched = true; break; }
                        }
                    }
                    if (!matched) continue;
                    dumpSingleType(sigFile_, def, full.c_str(), false, sigMethods_, sigFields_);
                    ++dynamicTypes;
                }
                const uint32_t totalTypes = kNumTargetTypes + dynamicTypes;
                sigFile_ << "#complete types=" << totalTypes
                         << " methods=" << sigMethods_
                         << " fields=" << sigFields_ << '\n';
                sigFile_.flush();
                const bool ok = !sigFile_.fail();
                sigFile_.close();
                sigsFinished_ = true;
                logLine(std::format("event=native_sigs types={} dynamicMotionFsm={} methods={} fields={} written={}",
                                    totalTypes, dynamicTypes, sigMethods_, sigFields_, ok));
            }
        }
    }

    // 2. Skip rebuilding dd2_coop_types.txt if it is already complete on disk for this SHA-256.
    if (!indexFinished_) {
        if (!index_.is_open()) {
            const auto data = root / "reframework" / "data";
            const auto indexPath = data / "dd2_coop_types.txt";
            std::error_code ec;
            if (std::filesystem::exists(indexPath, ec)) {
                std::ifstream cached(indexPath, std::ios::binary);
                std::string line;
                std::getline(cached, line);
                if (line.ends_with('\r')) line.pop_back();
                if (!cached || line != kDd2ExpectedExeSha256Hex) {
                    logLine("event=index_regenerate reason=missing_or_mismatched_sha256");
                } else {
                    std::string last;
                    while (std::getline(cached, line)) {
                        if (line.ends_with('\r')) line.pop_back();
                        if (!line.empty()) last.swap(line);
                    }
                    if (cached.eof() && !cached.bad() && (last == "#complete" || last == "#capped")) {
                        indexFinished_ = true;
                        logLine("event=index_reused path=dd2_coop_types.txt");
                        return;
                    }
                    logLine("event=index_regenerate reason=incomplete_or_unreadable");
                }
            }
            std::filesystem::create_directories(data, ec);
            if (!ec) index_.open(indexPath, std::ios::binary | std::ios::trunc);
            if (!index_.is_open()) {
                logLine("error=index_open_failed");
                indexFinished_ = true;
                return;
            }
            index_ << kDd2ExpectedExeSha256Hex << '\n';
        }

        constexpr uint32_t maxTypes = 500000;
        constexpr uint32_t maxNames = 65536;
        for (unsigned i = 0; i < 128 && cursor_ < count && cursor_ < maxTypes && names_ < maxNames; ++i) {
            const auto* def = tdb->get_type(cursor_++);
            if (!def) continue;
            const auto* ns = def->get_namespace();
            if (!ns || !std::string_view(ns).starts_with("app")) continue;
            auto name = def->get_full_name();
            if (!name.empty() && name.back() == '\0') name.pop_back();
            if (!name.starts_with("app.") || name.find_first_of("\r\n") != std::string::npos) continue;
            index_ << name << '\n';
            ++names_;
        }
        if (cursor_ >= count || cursor_ >= maxTypes || names_ >= maxNames) {
            const bool capped = cursor_ < count;
            index_ << (capped ? "#capped\n" : "#complete\n");
            index_.close();
            indexFinished_ = true;
            logLine(std::format("event=index scanned={} names={} capped={} written={}",
                                cursor_, names_, capped, !index_.fail()));
        }
    }
}

} // namespace ddcoop::dd2
