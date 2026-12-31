#include "dd2_adapter.hpp"
#include "ddcoop/save_guard.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <memory>

namespace ddcoop::dd2 {
namespace {

// Hash the on-disk file, without copying a second executable into the heap.
bool hashExecutable(const std::filesystem::path& path, Sha256Digest& result) {
    using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
    const auto raw = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return false;
    const Handle file(raw, CloseHandle);
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.get(), &size) || size.QuadPart <= 0) return false;
    const Handle mapping(CreateFileMappingW(file.get(), nullptr, PAGE_READONLY, 0, 0, nullptr),
                         CloseHandle);
    if (!mapping) return false;
    const std::unique_ptr<void, decltype(&UnmapViewOfFile)> view(
        MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, 0), UnmapViewOfFile);
    if (!view) return false;
    result = ddcoop::sha256({static_cast<const std::byte*>(view.get()),
                             static_cast<size_t>(size.QuadPart)});
    return true;
}

std::string diagnostic(const auto& value) {
    return value ? std::format("{}", *value) : std::string("unknown");
}

bool validEnemy(NetId id) {
    // DD2's validated EnemyManager array is limited to 1024 entries, indexed from one on wire.
    return id.kind == ActorKind::Enemy && !id.ownerPlayerId && id.index != 0 && id.index <= 1024;
}

bool finite(Vec3 v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

Vec3 climbPosition(Vec3 enemy, Vec3 offset) {
    return {enemy.x + offset.x, enemy.y + offset.y, enemy.z + offset.z};
}

struct Switch {
    sdk::Object component{};
    sdk::Method getter{};
    sdk::Method setter{};

    bool liveState() const {
        return sdk::read<uint8_t>(getter, component).value_or(0) != 0;
    }

    bool toggle(bool park, uintptr_t& disabled) const {
        if (!component || !getter || !setter) return false;
        const auto identity = reinterpret_cast<uintptr_t>(component);
        if (disabled && disabled != identity) {
            disabled = 0; // The original component was replaced.
        }
        if (!park && !disabled) return true;
        const auto current = sdk::read<uint8_t>(getter, component);
        if (!current) return false;
        const bool enabled = *current != 0;
        const bool desired = !park;
        if (enabled != desired) {
            void* args[]{reinterpret_cast<void*>(static_cast<uintptr_t>(desired))};
            reframework::InvokeRet ignored{};
            if (!sdk::invokeMethod(setter, component, ignored, args)) return false;
            disabled = park ? identity : 0;
        } else if (!park) {
            disabled = 0;
        }
        return true;
    }
};

Switch enabledSwitch(sdk::Object character, const char* getter, const char* type) {
    const auto component = sdk::getObject(character, "app.Character", getter, type);
    if (!component) return {};
    return {component, sdk::findInheritedMethod(type, "get_Enabled()", "System.Boolean"),
            sdk::findInheritedMethod(type, "set_Enabled(System.Boolean)", "System.Void")};
}

Switch fsmSwitch(sdk::Object character, bool motion) {
    const auto type = motion ? "via.motion.MotionFsm2" : "via.behaviortree.BehaviorTree";
    const auto obj = motion ? sdk::component(character, type) :
        sdk::getObject(sdk::getObject(character, "app.Character", "get_ActionManager()", "app.ActionManager"),
                       "app.ActionManager", "get_FsmProp()", type);
    return {obj, sdk::findInheritedMethod(type, "get_Enabled()", "System.Boolean"),
            sdk::findInheritedMethod(type, "set_Enabled(System.Boolean)", "System.Void")};
}

float distance(Vec3 a, Vec3 b) {
    return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z);
}

std::optional<size_t> groundGait(const ActorStateSample& state) {
    // Wire state 3 is airborne. Split the running state at the controller's dash speed.
    if (state.locomotionState > 2) return {};
    if (state.locomotionState == 2 && std::hypot(state.velocity.x, state.velocity.z) >= 6.0f) return 3;
    return state.locomotionState;
}

Switch visibleSwitch(sdk::Object character) {
    const auto toggler = sdk::getObject(character, "app.Character", "get_MeshVisibleToggler()",
                                        "app.CharacterMeshVisibleToggler");
    if (toggler) {
        const auto get = sdk::findMethod("app.CharacterMeshVisibleToggler", "get_Visible()", "System.Boolean");
        const auto set = sdk::findMethod("app.CharacterMeshVisibleToggler", "set_Visible(System.Boolean)", "System.Void");
        if (get && set) return {toggler, get, set};
    }
    // Suppress drawing only. Never deactivate the GameObject or its audio/talk components.
    return {sdk::getObject(character, "via.Component", "get_GameObject()", "via.GameObject"),
            sdk::findMethod("via.GameObject", "get_DrawSelf()", "System.Boolean"),
            sdk::findMethod("via.GameObject", "set_DrawSelf(System.Boolean)", "System.Void")};
}

} // namespace

Dd2CoopAdapter::Dd2CoopAdapter(const std::filesystem::path& executable, Dd2SaveGate& gate)
    : root_(executable.parent_path()), saveGate_(gate) {
    if (!hashExecutable(executable, build_.exeSha256)) {
        logLine("error=host_executable_unreadable");
        return;
    }
    const auto hex = toHex(build_.exeSha256);
    verified_ = hex == kDd2ExpectedExeSha256Hex;
    logLine("event=build sha256=" + hex + (verified_ ? " verified=true" : " error=unknown_build"));
}

void Dd2CoopAdapter::probe(bool refresh) {
    if (verified_) probe_.tick(root_, refresh);
}

bool Dd2CoopAdapter::atSafePoint() const {
    return verified_ && sdk::onUpdate() && !saveGate_.isSaveWriteInProgress();
}

const char* Dd2CoopAdapter::motionFsmState() const noexcept {
    for (const auto& slot : puppets_) {
        if (slot.handle && slot.motionFsmFailed) return "failed";
    }
    for (const auto& binding : support_) {
        if (binding.motionFsmDisabled) return "disabled";
    }
    return "absent";
}

bool Dd2CoopAdapter::visualSwapActive() const noexcept {
    return std::ranges::any_of(support_, [](const auto& binding) { return binding.original.has_value(); });
}

ActorHandle Dd2CoopAdapter::spawnPuppet(const CharacterProfileMsg& profile, LocalEngineSlot seat) {
    if (!atSafePoint() || !nextHandle_ || seat < LocalEngineSlot::E2_SupportPawn1 ||
        seat > LocalEngineSlot::X_ExtraPuppet) return kInvalidActorHandle;
    auto& slot = puppets_[static_cast<size_t>(seat) - static_cast<size_t>(LocalEngineSlot::E2_SupportPawn1)];
    if (slot.handle) return kInvalidActorHandle;
    slot = {nextHandle_++, profile, std::nullopt};
    return slot.handle;
}

CharacterProfileMsg Dd2CoopAdapter::captureLocalProfile(ActorKind kind) {
    if (!atSafePoint() || !sdk::isGamePlaying()) return {};
    if (kind == ActorKind::Arisen) return sdk::captureProfile(sdk::manualPlayer(), kind);
    if (kind == ActorKind::MainPawn) return sdk::captureProfile(sdk::findPawns().main, kind);
    return {};
}

bool Dd2CoopAdapter::applyRemoteProfile(ActorHandle handle, const CharacterProfileMsg& profile) {
    if (!handle) return false;
    const auto slot = std::ranges::find(puppets_, handle, &Puppet::handle);
    if (slot == puppets_.end()) return false;
    slot->profile = profile;
    logLine(std::format("event=dd2_profile_applied handle={} playerId={} kind={} level={} vocation={} equips={}",
                        handle, profile.playerId, static_cast<unsigned>(profile.kind), profile.level,
                        profile.vocationId, profile.equipIds.size()));
    return true;
}

void Dd2CoopAdapter::retryRestoration(bool stopping) {
    if (!pendingEnemyRestore_.empty() && atSafePoint()) {
        if (sdk::isTitleMenuPhase()) pendingEnemyRestore_.clear();
        else std::erase_if(pendingEnemyRestore_, [this](auto& binding) { return restoreEnemy(binding); });
        if (stopping && !pendingEnemyRestore_.empty())
            logLine(std::format("event=dd2_enemy_restore_deferred count={}", pendingEnemyRestore_.size()));
    }
    if (pendingRestore_.empty()) return;
    if (!sdk::isGamePlaying()) {
        if (sdk::isTitleMenuPhase()) pendingRestore_.clear();
        return;
    }
    for (auto& pawn : pendingRestore_) restore(pawn, stopping);
    std::erase_if(pendingRestore_, [](const auto& pawn) { return !pawn.character; });
}

void Dd2CoopAdapter::restoreOrDefer(Suppression& pawn) {
    if (restore(pawn)) return;
    // Move ownership of the disabled switches out of a vacated seat.
    pendingRestore_.push_back(pawn);
    pawn = {};
}

bool Dd2CoopAdapter::restore(Suppression& pawn, bool report) {
    if (!pawn.character) return true;
    // A switch already off before suppression belongs to the game.
    if (!pawn.hasDisabledSwitches() && !pawn.wasParked && !pawn.original) {
        pawn = {};
        return true;
    }
    const auto pawns = sdk::findPawns(pawn.character);
    auto character = pawns.previous;
    if (!character && pawn.id) {
        // A party member can leave PawnCharacterList without being dismissed.
        const auto current = sdk::partyPawnCharacter(*pawn.id);
        if (reinterpret_cast<uintptr_t>(current) == pawn.character) {
            character = current;
        } else if (pawns.listComplete) {
            const auto ids = sdk::readCanonicalPartyIds();
            if (current || (ids && std::ranges::find(*ids, *pawn.id) == ids->end())) {
                logLine(std::format("event=dd2_pawn_restore_retired charId={} reason={}", *pawn.id,
                                    current ? "replaced" : "dismissed"));
                pawn = {};
                return true;
            }
        }
    }
    if (!character) {
        if (report) logLine(std::format("event=dd2_pawn_restore_deferred charId={} reason={}",
            pawn.id.value_or(0), pawns.listComplete ? "unloaded" : "list_unavailable"));
        return false;
    }
    const auto id = sdk::characterId(character);
    if (pawn.id && !id) {
        if (report) logLine(std::format("error=dd2_pawn_restore_id_unavailable charId={}", *pawn.id));
        return false;
    }
    if (pawn.id == id) {
        if (pawn.original && sdk::restoreVisuals(character, *pawn.original)) pawn.original.reset();
        sdk::restoreMotionOverrides(character, pawn.motion);
        if (pawn.motionApplied) {
            sdk::resetMotionSpeed(character, 0);
            sdk::resetMotionSpeed(character, 1);
            pawn.motionApplied = false;
        }
        if (pawn.motionFsm) fsmSwitch(character, true).toggle(false, pawn.motionFsm);
        if (pawn.actionFsm) fsmSwitch(character, false).toggle(false, pawn.actionFsm);
        if (pawn.requestSet) enabledSwitch(character, "get_RequestSet()", "via.physics.RequestSetCollider")
            .toggle(false, pawn.requestSet);
        if (pawn.hit) enabledSwitch(character, "get_Hit()", "app.HitController")
            .toggle(false, pawn.hit);
        const auto collision = enabledSwitch(character, "get_CharaController()", "via.physics.CharacterController");
        const auto ownedCollision = pawn.collision;
        if (ownedCollision && collision.toggle(false, pawn.collision) &&
            ownedCollision == reinterpret_cast<uintptr_t>(collision.component)) {
            // Both parked and driven pawns can move while their capsule is off.
            // Retain the identity for retry until re-enable AND warp succeed.
            const auto warp = sdk::findMethod("via.physics.CharacterController", "warp()", "System.Void");
            reframework::InvokeRet ignored{};
            if (!collision.liveState() || !sdk::invokeMethod(warp, collision.component, ignored))
                pawn.collision = ownedCollision;
        }
        if (pawn.render) visibleSwitch(character).toggle(false, pawn.render);
        if (pawn.navigation) enabledSwitch(character, "get_NavigationAI()", "app.NavigationAI")
            .toggle(false, pawn.navigation);
        const auto ai = enabledSwitch(character, "get_AIDecisionMaker()", "app.AIDecisionMaker");
        if (pawn.ai) ai.toggle(false, pawn.ai);
        if (pawn.hasDisabledSwitches() || pawn.original) {
            if (report) logLine(std::format("error=dd2_pawn_restore_switches_pending charId={} ai={} navigation={} "
                "visibility={} collision={} hit={} requestSet={}", id.value_or(0), pawn.ai != 0, pawn.navigation != 0,
                pawn.render != 0, pawn.collision != 0, pawn.hit != 0, pawn.requestSet != 0));
            return false;
        }
        // A parked Main Pawn can also be returning from the deferred queue.
        if (pawn.wasParked && sdk::isGamePlaying() &&
            (&pawn == &main_ || (!parkedMainPawn_ && pawns.main == character))) {
            const auto think = sdk::findMethod("app.Character", "thinkTableInterrupted()", "System.Void");
            reframework::InvokeRet ignored{};
            const bool thinkWake = sdk::invokeMethod(think, character, ignored);
            const bool comebackWake = sdk::comebackMainPawn();
            const auto wake = sdk::wakeMainPawnFollow(character);
            if (!parkedMainPawn_) postWakeDiagDueMs_ = GetTickCount64() + 4000;
            logLine(std::format("event=dd2_main_pawn parked=false visibility={} ai={} navigation={} collision={} hit={} requestSet={} "
                "thinkWake={} comebackWake={} resetOk={} followOk={} navStartOk={} pawnWarpOk={} moveTargetOk={} "
                "orderComeOk={} naviConnect={} playerNaviDist={} "
                "failedToWp={} activeOrder={} distToPlayer={}",
                visibleSwitch(character).liveState(),
                ai.liveState(),
                enabledSwitch(character, "get_NavigationAI()", "app.NavigationAI").liveState(),
                collision.liveState(),
                enabledSwitch(character, "get_Hit()", "app.HitController").liveState(),
                enabledSwitch(character, "get_RequestSet()", "via.physics.RequestSetCollider").liveState(),
                thinkWake, comebackWake, wake.resetOk, wake.followOk, wake.navStartOk,
                wake.pawnWarpOk, wake.moveTargetOk, wake.orderComeOk, diagnostic(wake.naviConnect),
                diagnostic(wake.playerNaviDist), diagnostic(wake.failedToWp), diagnostic(wake.activeOrder),
                diagnostic(wake.distToPlayer)));
        }
    }
    pawn = {};
    return true;
}

bool Dd2CoopAdapter::suppress(Suppression& pawn, sdk::Object character, bool mainPawn, Puppet* slot) {
    const auto identity = reinterpret_cast<uintptr_t>(character);
    if (pawn.character && pawn.character != identity) restoreOrDefer(pawn);
    if (!character) return false;
    const auto old = std::ranges::find(pendingRestore_, identity, &Suppression::character);
    if (old != pendingRestore_.end()) {
        if (!restore(*old)) return false;
        pendingRestore_.erase(old);
    }
    const auto id = sdk::characterId(character);
    if (!id) return false;
    if (pawn.id && pawn.id != id) pawn = {};
    pawn.id = id;
    pawn.character = identity;
    const bool ai = enabledSwitch(character, "get_AIDecisionMaker()", "app.AIDecisionMaker")
        .toggle(true, pawn.ai);
    const bool navigation = enabledSwitch(character, "get_NavigationAI()", "app.NavigationAI")
        .toggle(true, pawn.navigation);
    const bool render = mainPawn && visibleSwitch(character).toggle(true, pawn.render);
    if (!ai || (mainPawn ? !render : !navigation)) {
        restore(pawn);
        return false;
    }
    const auto controller = enabledSwitch(character, "get_CharaController()", "via.physics.CharacterController");
    const bool controllerOff = sdk::findMethod("via.physics.CharacterController", "warp()", "System.Void") &&
                               controller.toggle(true, pawn.collision);
    if (!mainPawn) {
        const auto action = fsmSwitch(character, false);
        const auto motion = fsmSwitch(character, true);
        const bool disableMotion = !pawn.locomotionFallback && motion.component;
        const bool failed = disableMotion && !motion.toggle(true, pawn.motionFsm);
        if (slot) slot->motionFsmFailed = failed;
        if (failed || !controllerOff || (action.component && !action.toggle(true, pawn.actionFsm))) {
            restore(pawn);
            return false;
        }
        pawn.motionFsmDisabled = disableMotion;
        sdk::suppressRootMotion(character, pawn.motion);
    }
    if (mainPawn) {
        const bool collision = controllerOff && pawn.collision;
        const bool hit = enabledSwitch(character, "get_Hit()", "app.HitController")
            .toggle(true, pawn.hit) && pawn.hit;
        const bool requestSet = enabledSwitch(character, "get_RequestSet()", "via.physics.RequestSetCollider")
            .toggle(true, pawn.requestSet) && pawn.requestSet;
        const bool parked = pawn.render && pawn.ai && (collision || hit || requestSet);
        if (parked) pawn.wasParked = true;
        if (!parkingLogged_ || parked != mainPawnParkedLive_) {
            logLine(std::format("event=dd2_main_pawn parked={} visibility={} ai={} navigation={} collision={} hit={} requestSet={}",
                                parked, render, ai, navigation, collision, hit, requestSet));
            parkingLogged_ = true;
        }
        if (!parked) {
            restore(pawn);
            return false;
        }
    }
    return true;
}

void Dd2CoopAdapter::despawnPuppet(ActorHandle handle) {
    if (!handle) return;
    for (size_t i = 0; i < puppets_.size(); ++i) {
        if (puppets_[i].handle != handle) continue;
        puppets_[i] = {};
        if (i < support_.size()) restoreOrDefer(support_[i]);
    }
}

void Dd2CoopAdapter::applyState(ActorHandle handle, const ActorStateSample& state) {
    if (!atSafePoint() || !handle || !saveGate_.riftUploadsBlocked()) return;
    for (size_t i = 0; i < puppets_.size(); ++i) {
        if (puppets_[i].handle != handle) continue;
        auto pose = state;
        // Normal interpolation runs after climb events in the same runner tick.
        if (const auto& climb = puppets_[i].climb) {
            const auto enemy = mirroredEnemies_.find(climb->targetEnemyNetId);
            if (enemy != mirroredEnemies_.end()) {
                pose.position = climbPosition(enemy->second.position, climb->localOffset);
            }
        }
        auto& slot = puppets_[i];
        slot.motionFsmFailed = false;
        if (!sdk::validPose(pose.position, pose.rotation) || !finite(pose.velocity) ||
            !std::isfinite(pose.hp) || !std::isfinite(pose.maxHp)) {
            if (i < support_.size()) restoreOrDefer(support_[i]);
            return;
        }
        slot.lastState = pose;
        const auto player = sdk::characterPosition(sdk::manualPlayer());
        slot.distanceM = player ? distance(pose.position, *player) : 0;
        slot.offLeash = slot.distanceM > 45.0f;
        // X has only a network handle. Never assign it a rental ID or borrow the Main Pawn.
        if (i >= support_.size()) return;
        auto& binding = support_[i];
        if (!(pose.flags & 1) || !player || !sdk::isGamePlaying()) {
            restoreOrDefer(binding);
            return;
        }
        auto& pin = slot.pinnedCharaId;
        const auto now = GetTickCount64();
        if (pin && now >= slot.nextResetMs) {
            const auto ids = sdk::readCanonicalPartyIds();
            if (ids && std::ranges::find(*ids, pin) == ids->end() && !sdk::partyPawnCharacter(pin)) {
                restoreOrDefer(binding);
                pin = 0;
            }
        }
        if (!pin) {
            const auto pawns = sdk::findPawns();
            for (auto candidate : pawns.support) {
                const auto id = sdk::characterId(candidate).value_or(0);
                if (!id || id == puppets_[1 - i].pinnedCharaId || candidate == pawns.main) continue;
                if (sdk::partyPawnCharacter(id) == candidate) {
                    pin = id;
                    slot.nextResetMs = 0;
                    break;
                }
            }
        }
        const auto character = sdk::partyPawnCharacter(pin);
        if (!character || pin == puppets_[1 - i].pinnedCharaId || slot.offLeash) {
            restoreOrDefer(binding);
            if (now >= slot.nextResetMs) slot.nextResetMs = now + 1000;
            return;
        }
        if (now >= slot.nextResetMs) {
            sdk::resetPawnLostTimer(pin);
            slot.nextResetMs = now + 1000;
        }
        if (!suppress(binding, character, false, &slot)) return;
        if (swapsDisabled_ && binding.original) {
            if (sdk::restoreVisuals(character, *binding.original)) binding.original.reset();
        } else if (!swapsDisabled_ && slot.profile.revision && binding.visualRevision != slot.profile.revision &&
                   now >= binding.nextSwapMs && !slot.profile.appearanceBlob.empty()) {
            binding.nextSwapMs = now + 2000;
            if (sdk::swapVisuals(character, slot.profile, binding.original, swapsDisabled_)) {
                binding.visualRevision = slot.profile.revision;
            }
        }
        const auto result = sdk::applyTransform(character, pose);
        if (result == sdk::TransformResult::Applied) ++liveTransformWrites_;
        else if (result == sdk::TransformResult::Failed) {
            restore(binding);
            return;
        }
        if (const auto actual = sdk::characterPosition(character)) {
            const float cm = distance(*actual, pose.position) * 100.0f;
            if (std::isfinite(cm)) {
                poseJitterCm_ += 0.1f * (cm - poseJitterCm_);
                if (cm > 5.0f && now >= binding.nextDriftLogMs) {
                    logLine(std::format("event=dd2_pose_drift charaId={} driftCm={:.2f}", pin, cm));
                    binding.nextDriftLogMs = now + 1000;
                }
            }
        }

        applyPuppetMotion(binding, slot, character, pose, now);
        return;
    }
}

void Dd2CoopAdapter::applyPuppetMotion(Suppression& binding, Puppet& slot, sdk::Object character,
                                      const ActorStateSample& pose, uint64_t now) {
    // While the graph owns locomotion, probe without overwriting its pose.
    const auto gait = groundGait(pose);
    const bool locomotion = gait && (pose.fullBody.flags & 2) && !(pose.flags & 2);
    const auto play = [&](const MotionSample& sample, sdk::Playback mode) {
        return sdk::applyMotionLayer(character, 0, sample, motionStats_,
            binding.locomotionFallback ? sdk::Playback::Probe : mode);
    };
    bool playable = play(pose.fullBody, locomotion ? sdk::Playback::Locomotion : sdk::Playback::Action);
    // A known cross-vocation mismatch can use the learned gait immediately.
    // Hold the current clip through brief gaps in the remote samples.
    constexpr uint64_t holdMs = 250;
    const bool missing = !(pose.fullBody.flags & 1);
    if (!missing) binding.missingSinceMs = 0;
    else if (!binding.missingSinceMs) binding.missingSinceMs = now;
    if (!playable && gait && (!missing || now - binding.missingSinceMs >= holdMs)) {
        const auto& learned = learnedGaits_[*gait];
        if (missing || learned.bankId != pose.fullBody.bankId || learned.motionId != pose.fullBody.motionId)
            playable = play(learned, sdk::Playback::Learned);
    }
    if (playable && !binding.locomotionFallback) {
        binding.motionApplied = true;
        ++liveMotionWrites_;
    }

    // Require sustained loss AND sustained recovery before changing FSM ownership.
    const bool wantFallback = !playable;
    if (wantFallback == binding.locomotionFallback) {
        binding.fallbackSinceMs = 0;
    } else if (!binding.fallbackSinceMs) {
        binding.fallbackSinceMs = now;
    } else if (now - binding.fallbackSinceMs >= holdMs) {
        const auto motion = fsmSwitch(character, true);
        if ((motion.component || binding.motionFsm) && !motion.toggle(!wantFallback, binding.motionFsm)) {
            slot.motionFsmFailed = true;
        } else {
            if (wantFallback && binding.motionApplied) sdk::resetMotionSpeed(character, 0);
            binding.motionFsmDisabled = !wantFallback && motion.component;
            binding.locomotionFallback = wantFallback;
            binding.fallbackSinceMs = 0;
            ++fallbackFlips_;
        }
    }
    if (binding.locomotionFallback) sdk::applyLocomotion(character, pose);
    if (sdk::applyMotionLayer(character, 1, pose.upperBody, motionStats_, sdk::Playback::Action, &binding.motion)) {
        binding.motionApplied = true;
        ++liveMotionWrites_;
    }
}

ActorStateSample Dd2CoopAdapter::sampleLocal(NetId id) {
    if (!atSafePoint() || !sdk::isGamePlaying()) return {};
    if (id.kind == ActorKind::Arisen) {
        const auto player = sdk::manualPlayer();
        const auto sample = sdk::sampleTransform(player);
        // sampleTransform samples layer 0 once. Keep only grounded, unarmed loops,
        // never the local frame (the rental must advance its own phase).
        const auto gait = groundGait(sample);
        if (gait && (sample.flags & 3) == 1 && (sample.fullBody.flags & 3) == 3 &&
            sample.fullBody.speed > 0 && !sdk::isClimbingCharacter(player)) {
            learnedGaits_[*gait] = {sample.fullBody.bankId, sample.fullBody.motionId, 0.0f, 1.0f, 3};
        }
        return sample;
    }
    if (id.kind == ActorKind::MainPawn) return sdk::sampleTransform(sdk::findPawns().main);
    return {};
}

void Dd2CoopAdapter::resetCombat() {
    while (!liveEnemies_.empty()) unbindEnemy(liveEnemies_.begin()->first);
    enemyInterp_.clear();
    guestDeaths_.clear();
    mirroredEnemies_.clear();
    lastHostSyncedEnemyHp_.clear();
    syncedLethal_.clear();
    nativeKillObserved_.clear();
    pendingDeaths_.clear();
    questStages_.clear();
    sdk::clearMotionHistory();
    learnedGaits_.fill({});
    for (auto& puppet : puppets_) puppet.climb.reset();
}

std::optional<float> Dd2CoopAdapter::guestHitBaseline(uint16_t index, sdk::Object enemy, uint32_t charaId,
                                                       float prevHp) const {
    // Never report damage for a local-only enemy or a replacement at the same slot.
    const auto binding = liveEnemies_.find({0, ActorKind::Enemy, index});
    if (binding == liveEnemies_.end() || binding->second.identity != reinterpret_cast<uintptr_t>(enemy) ||
        binding->second.characterId != charaId) return std::nullopt;
    const auto hp = lastHostSyncedEnemyHp_.find(index);
    const auto syncedHpOrPrev = hp == lastHostSyncedEnemyHp_.end() ? prevHp : hp->second;
    return std::min(prevHp, syncedHpOrPrev);
}

void Dd2CoopAdapter::clearEnemyCredit(uint16_t index) {
    syncedLethal_.erase(index);
    nativeKillObserved_.erase(index);
}

void Dd2CoopAdapter::observeEnemyKill(uint16_t index, bool nativeAward) {
    if (nativeAward || !syncedLethal_.contains(index)) nativeKillObserved_.insert(index);
}

bool Dd2CoopAdapter::nativeKillCredited(NetId id) const {
    return id.ownerPlayerId == 0 && id.index != 0 && nativeKillObserved_.contains(id.index);
}

void Dd2CoopAdapter::applyHostHp(NetId id, sdk::Object enemy, float hp) {
    if (hp < 0.0f) return;
    const auto current = sdk::enemyHp(enemy);
    if (current == 0.0f && hp > 0.0f) return;
    if (current && *current == hp) {
        lastHostSyncedEnemyHp_[id.index] = hp;
    } else if (sdk::setEnemyHp(enemy, hp)) {
        if (hp <= 0.0f) syncedLethal_.insert(id.index);
        // A native clamp or rounding down must not become a guest attack either.
        lastHostSyncedEnemyHp_[id.index] = std::min(hp, sdk::enemyHp(enemy).value_or(hp));
    }
}

void Dd2CoopAdapter::cacheEnemy(const EnemySnapshotMsg& snap) {
    const auto id = snap.enemyNetId;
    if (mirroredEnemies_.size() >= 64 && !mirroredEnemies_.contains(id)) {
        const auto oldest = std::ranges::min_element(mirroredEnemies_, {}, [](const auto& entry) {
            return entry.second.tick;
        });
        unbindEnemy(oldest->first);
        clearEnemyCredit(oldest->first.index);
        lastHostSyncedEnemyHp_.erase(oldest->first.index);
        mirroredEnemies_.erase(oldest);
    }
    mirroredEnemies_.insert_or_assign(id, snap);
}

std::optional<NetId> Dd2CoopAdapter::boundEnemy(sdk::Object enemy, uint32_t charaId) const {
    for (const auto& [id, binding] : liveEnemies_) {
        if (binding.identity == reinterpret_cast<uintptr_t>(enemy) && binding.characterId == charaId) return id;
    }
    return std::nullopt;
}

sdk::Object Dd2CoopAdapter::liveCharacter(uintptr_t identity, uint32_t characterId) {
    // enemies(true) reacquires and type-checks app.Character, including dead actors.
    for (auto enemy : sdk::enemies(true)) {
        if (enemy && reinterpret_cast<uintptr_t>(enemy) == identity &&
            sdk::characterId(enemy) == characterId) return enemy;
    }
    return nullptr;
}

bool Dd2CoopAdapter::restoreEnemy(EnemyBinding& binding) {
    if (!binding.ai && !binding.navigation && !binding.motionApplied) return true;
    if (!atSafePoint()) return false;
    auto enemy = liveCharacter(binding.identity, binding.characterId);
    if (!enemy) {
        // The enemy can leave EnemyManager before the character itself unloads.
        constexpr auto holder = "app.CharacterListHolder";
        void* args[]{reinterpret_cast<void*>(static_cast<uintptr_t>(binding.characterId))};
        enemy = sdk::getObject(sdk::getManagedSingleton(holder), holder, "getCharacter(app.CharacterID)",
                               "app.Character", args);
        if (reinterpret_cast<uintptr_t>(enemy) != binding.identity ||
            sdk::characterId(enemy) != binding.characterId) return false;
    }
    if (binding.motionApplied) {
        sdk::resetMotionSpeed(enemy, 0);
        binding.motionApplied = false;
    }
    if (binding.navigation) enabledSwitch(enemy, "get_NavigationAI()", "app.NavigationAI")
        .toggle(false, binding.navigation);
    if (binding.ai) enabledSwitch(enemy, "get_AIDecisionMaker()", "app.AIDecisionMaker")
        .toggle(false, binding.ai);
    return !binding.navigation && !binding.ai;
}

void Dd2CoopAdapter::unbindEnemy(NetId id) {
    enemyInterp_.remove(id);
    const auto it = liveEnemies_.find(id);
    if (it == liveEnemies_.end()) return;
    if (!restoreEnemy(it->second)) {
        pendingEnemyRestore_.push_back(std::move(it->second));
    }
    liveEnemies_.erase(it);
    lastHostSyncedEnemyHp_.erase(id.index);
}

sdk::Object Dd2CoopAdapter::resolveEnemy(NetId id, std::optional<uint32_t> bindArchetype) {
    if (!validEnemy(id)) return nullptr;
    const auto snapshot = mirroredEnemies_.find(id);
    if (snapshot == mirroredEnemies_.end()) return nullptr;
    const auto center = snapshot->second.position;
    // Resolve the old identity from the live array. Damage and deaths cannot establish bindings.
    if (auto it = liveEnemies_.find(id); it != liveEnemies_.end()) {
        const auto enemy = liveCharacter(it->second.identity, it->second.characterId);
        if (enemy && !sdk::isEnemyDead(enemy)) {
            if (isHost_) {
                const auto slots = sdk::enemies(true);
                return id.index <= slots.size() && slots[id.index - 1] == enemy ? enemy : nullptr;
            }
            if (!bindArchetype) return enemy;
            const auto pos = sdk::characterPosition(enemy);
            if (it->second.characterId == *bindArchetype && pos && distance(*pos, center) <= 25.0f) return enemy;
        }
        unbindEnemy(id);
    }
    if (isHost_ || !bindArchetype || !*bindArchetype || liveEnemies_.size() >= 64 ||
        liveEnemies_.size() + pendingEnemyRestore_.size() >= 128) return nullptr;
    sdk::Object best{};
    float nearest = 25.0f;
    for (auto candidate : sdk::enemies()) {
        if (!candidate || sdk::characterId(candidate) != *bindArchetype || boundEnemy(candidate, *bindArchetype)) continue;
        const auto identity = reinterpret_cast<uintptr_t>(candidate);
        if (std::ranges::find(pendingEnemyRestore_, identity, &EnemyBinding::identity) != pendingEnemyRestore_.end() ||
            std::ranges::any_of(guestDeaths_, [identity](const auto& entry) {
                return entry.second.pendingIdentity == identity;
            }) ||
            sdk::isEnemyDead(candidate) || sdk::enemyHp(candidate).value_or(0) <= 0.0f) continue;
        const auto pos = sdk::characterPosition(candidate);
        if (!pos) continue;
        const auto meters = distance(*pos, center);
        if (meters <= nearest) {
            nearest = meters;
            best = candidate;
        }
    }
    if (best) {
        clearEnemyCredit(id.index);
        liveEnemies_.emplace(id, EnemyBinding{reinterpret_cast<uintptr_t>(best), *bindArchetype});
    }
    return best;
}

void Dd2CoopAdapter::queueEnemyDeath(const EnemyKilledMsg& kill) {
    // Keep a terminal state sample for clients that miss the final living snapshot.
    if (pendingDeaths_.size() < 64) pendingDeaths_.push_back(kill);
}

bool Dd2CoopAdapter::sampleHostEnemies(std::vector<EnemySnapshotMsg>& out) {
    out.clear();
    if (!isHost_ || !atSafePoint() || !sdk::isGamePlaying()) return false;
    liveEnemies_.clear();
    mirroredEnemies_.clear();
    const auto slots = sdk::enemies();
    // Leave tick zero so the runner stamps its simulation clock, not a 10 Hz batch counter.
    while (!pendingDeaths_.empty() && out.size() < 32) {
        const auto kill = pendingDeaths_.front();
        pendingDeaths_.pop_front();
        const auto id = kill.enemyNetId;
        if (id.index <= slots.size() && slots[id.index - 1] &&
            sdk::enemyHp(slots[id.index - 1]).value_or(1.0f) > 0.0f) continue;
        out.push_back({id, kill.enemyArchetypeId, 0, kill.deathPosition});
    }
    for (size_t i = 0; i < slots.size() && out.size() < 32; ++i) {
        const auto enemy = slots[i];
        if (!enemy) continue;
        const auto charaId = sdk::characterId(enemy);
        if (!charaId) continue;
        const auto state = sdk::sampleTransform(enemy);
        if (!(state.flags & 1) || !sdk::validPose(state.position, state.rotation) ||
            !std::isfinite(state.hp) || !std::isfinite(state.maxHp) || state.hp <= 0.0f) continue;
        const NetId id{0, ActorKind::Enemy, static_cast<uint16_t>(i + 1)};
        out.push_back({id, *charaId, 0, state.position, state.velocity, state.rotation,
                       state.locomotionState, state.activeActionId, state.hp, state.maxHp, 1, state.fullBody});
        liveEnemies_.emplace(id, EnemyBinding{reinterpret_cast<uintptr_t>(enemy), *charaId});
        cacheEnemy(out.back());
    }
    return !out.empty();
}

bool Dd2CoopAdapter::applyEnemySnapshot(const EnemySnapshotMsg& snap) {
    if (isHost_ || !atSafePoint() || !sdk::isGamePlaying() || !validEnemy(snap.enemyNetId) ||
        !sdk::validPose(snap.position, snap.rotation) || !finite(snap.velocity) ||
        !std::isfinite(snap.hp) || !std::isfinite(snap.maxHp)) return false;
    const auto previous = mirroredEnemies_.find(snap.enemyNetId);
    if (previous != mirroredEnemies_.end() && previous->second.tick >= snap.tick) return true;
    if (!(snap.flags & 1)) {
        // A terminal snapshot cannot establish a new binding or move a replacement actor.
        if (snap.hp != 0.0f || previous == mirroredEnemies_.end() ||
            previous->second.archetypeId != snap.archetypeId) return false;
        cacheEnemy(snap);
        return applyEnemyKilled(snap.enemyNetId);
    }
    if (snap.hp <= 0.0f || !snap.archetypeId) return false;
    // Events and state travel on separate channels. A late living sample must not bind
    // another nearby enemy while the terminal snapshot or reliable kill is still in flight.
    if (guestDeaths_.contains(snap.enemyNetId)) return true;
    if (previous != mirroredEnemies_.end() && previous->second.archetypeId != snap.archetypeId)
        unbindEnemy(snap.enemyNetId);
    cacheEnemy(snap);
    if (const auto enemy = resolveEnemy(snap.enemyNetId, snap.archetypeId)) {
        liveEnemies_.at(snap.enemyNetId).lastSnapshotMs = GetTickCount64();
        applyHostHp(snap.enemyNetId, enemy, snap.hp);
    }
    enemyInterp_.push(snap, snap.tick);
    return true;
}

void Dd2CoopAdapter::updateGuestEnemies(double renderTick) {
    if (isHost_ || !atSafePoint() || !sdk::isGamePlaying()) return;
    for (auto it = liveEnemies_.begin(); it != liveEnemies_.end();) {
        auto& [id, binding] = *it++;
        const auto enemy = liveCharacter(binding.identity, binding.characterId);
        InterpolatedPose sample{};
        const auto pos = enemy ? sdk::characterPosition(enemy) : std::nullopt;
        if (!pos || sdk::isEnemyDead(enemy) || sdk::enemyHp(enemy).value_or(0) <= 0 ||
            !enemyInterp_.sampleFractional(id, renderTick, sample) || !(sample.flags & 1) ||
            !sdk::validPose(sample.position, sample.rotation) || !finite(sample.velocity) ||
            distance(*pos, sample.position) > 25.0f) {
            unbindEnemy(id);
            continue;
        }
        // Only switches we actually turned off are owned. Roll back a partial suppression.
        if (!enabledSwitch(enemy, "get_AIDecisionMaker()", "app.AIDecisionMaker").toggle(true, binding.ai) ||
            !enabledSwitch(enemy, "get_NavigationAI()", "app.NavigationAI").toggle(true, binding.navigation)) {
            unbindEnemy(id);
            continue;
        }
        ActorStateSample pose{};
        pose.position = sample.position;
        pose.rotation = sample.rotation;
        pose.flags = 1;
        if (sdk::applyTransform(enemy, pose, false) != sdk::TransformResult::Applied) {
            unbindEnemy(id);
            continue;
        }
        const auto playback = sample.fullBody.flags & 2 ? sdk::Playback::Locomotion : sdk::Playback::Action;
        if (sdk::applyMotionLayer(enemy, 0, sample.fullBody, motionStats_, playback)) binding.motionApplied = true;
    }
}

bool Dd2CoopAdapter::applyEnemyKilled(NetId id) {
    // The runner calls this on the emitting host too. Never resolve a new target from a death.
    if (isHost_ || !validEnemy(id)) return true;
    if (!atSafePoint()) return false;
    auto& death = guestDeaths_[id];
    death.expiresMs = GetTickCount64() + 1000;
    if (const auto it = liveEnemies_.find(id); it != liveEnemies_.end()) {
        death.pendingIdentity = it->second.identity;
        death.characterId = it->second.characterId;
    }
    unbindEnemy(id);
    for (auto& puppet : puppets_) {
        if (puppet.climb && puppet.climb->targetEnemyNetId == id) puppet.climb.reset();
    }
    if (auto snap = mirroredEnemies_.find(id); snap != mirroredEnemies_.end()) {
        snap->second.flags = 0;
        snap->second.hp = 0;
    }
    finishGuestDeath(id, death);
    return true;
}

void Dd2CoopAdapter::finishGuestDeath(NetId id, GuestDeath& death) {
    if (!death.pendingIdentity) return;
    const auto enemy = liveCharacter(death.pendingIdentity, death.characterId);
    if (enemy && !sdk::isEnemyDead(enemy) && sdk::enemyHp(enemy) != 0.0f) {
        // Core retries rewards independently. Retry a failed HP write only for this same actor.
        if (std::ranges::find(pendingEnemyRestore_, death.pendingIdentity, &EnemyBinding::identity) !=
            pendingEnemyRestore_.end() || !sdk::setEnemyHp(enemy, 0.0f)) return;
        syncedLethal_.insert(id.index);
    }
    death.pendingIdentity = 0;
}

bool Dd2CoopAdapter::applyHostEnemyHitDelta(NetId id, float damage, float& outNewHp) {
    if (!isHost_ || !atSafePoint() || !sdk::isGamePlaying() || !validEnemy(id) ||
        !std::isfinite(damage) || damage <= 0.0f) return false;
    const auto enemy = resolveEnemy(id);
    if (!enemy) return false;
    const auto hp = sdk::enemyHp(enemy);
    if (!hp || !std::isfinite(*hp) || *hp <= 0.0f) return false;
    const float nextHp = std::max(0.0f, *hp - std::min(damage, 50000.0f));
    if (!sdk::setEnemyHp(enemy, nextHp)) return false;
    outNewHp = nextHp;
    lastHostSyncedEnemyHp_[id.index] = nextHp;
    if (nextHp == 0.0f) syncedLethal_.insert(id.index);
    return true;
}

bool Dd2CoopAdapter::applyDamageApplied(const DamageAppliedMsg& dmg) {
    const auto id = dmg.targetNetId;
    if (!atSafePoint() || !sdk::isGamePlaying() || !validEnemy(id) ||
        !std::isfinite(dmg.appliedDamage) || !std::isfinite(dmg.newHp)) return false;
    const auto hp = std::max(0.0f, dmg.newHp);
    if (!isHost_ && hp == 0.0f) return applyEnemyKilled(id);
    if (const auto it = mirroredEnemies_.find(id); it != mirroredEnemies_.end()) {
        it->second.hp = hp;
        if (hp == 0.0f) it->second.flags &= 0xfeu;
        if (const auto enemy = resolveEnemy(id)) applyHostHp(id, enemy, hp);
    }
    logLine(std::format("event=dd2_damage_applied target={} dmg={} newHp={}", id.index, dmg.appliedDamage, hp));
    return true;
}

bool Dd2CoopAdapter::applyClimbState(ActorHandle climberHandle, const ClimbStateMsg& climb) {
    const auto id = climb.targetEnemyNetId;
    if (!atSafePoint() || !sdk::isGamePlaying() || !validEnemy(id) || !finite(climb.localOffset)) return false;
    if (climberHandle != kInvalidActorHandle) {
        const auto slot = std::ranges::find(puppets_, climberHandle, &Puppet::handle);
        if (slot != puppets_.end()) {
            if (!climb.attached) {
                slot->climb.reset();
            } else if (const auto it = mirroredEnemies_.find(id); it != mirroredEnemies_.end()) {
                ActorStateSample pose{};
                pose.position = climbPosition(it->second.position, climb.localOffset);
                pose.rotation = it->second.rotation;
                pose.flags = 1;
                if (!sdk::validPose(pose.position, pose.rotation)) return false;
                slot->climb = climb;
                applyState(climberHandle, pose);
            } else {
                // The state channel can deliver the first pose after the attachment.
                slot->climb = climb;
            }
        }
    }
    logLine(std::format("event=dd2_climb_state attached={} target={} bone={}", climb.attached, id.index, climb.boneId));
    return true;
}

WorldStatus Dd2CoopAdapter::worldStatus() const {
    const auto player = sdk::manualPlayer();
    const auto pawns = sdk::findPawns();
    const auto& extra = puppets_[2];
    return {player != nullptr, pawns.main != nullptr, pawns.count,
            sdk::sampleTransform(player), sdk::sampleTransform(pawns.main),
            extra.handle != kInvalidActorHandle, extra.lastState.position, extra.profile.displayName};
}

bool Dd2CoopAdapter::containsTransientActor(std::span<const uint32_t> ids,
                                           std::span<const uint32_t> /*baseline*/) const {
    return std::ranges::any_of(ids, [this](uint32_t id) {
        return std::ranges::find(transientCoopIds_, id) != transientCoopIds_.end();
    });
}

bool Dd2CoopAdapter::parkMainPawn(bool parked) {
    if (!saveGate_.hooksArmed()) return false;
    parkedMainPawn_ = parked;
    if (parked) postWakeDiagDueMs_ = 0;
    parkingLogged_ = false;
    updateParking();
    return true;
}

void Dd2CoopAdapter::updateParking() {
    if (!atSafePoint()) return;
    flushPendingRewards();
    const bool playing = sdk::isGamePlaying();
    if (!playing) {
        resetCombat();
        if (sdk::isTitleMenuPhase()) postWakeDiagDueMs_ = 0;
    } else {
        flushDuplicatedGrants();
        // Also expire bindings during staging or a network stall when guest rendering pauses.
        if (!isHost_) {
            const auto now = GetTickCount64();
            for (auto& [id, death] : guestDeaths_) {
                if (now < death.expiresMs) finishGuestDeath(id, death);
                else if (death.pendingIdentity) logLine(std::format("error=dd2_enemy_hp_write index={}", id.index));
            }
            std::erase_if(guestDeaths_, [now](const auto& entry) { return now >= entry.second.expiresMs; });
            for (auto it = liveEnemies_.begin(); it != liveEnemies_.end();) {
                const auto& [id, binding] = *it++;
                if (now - binding.lastSnapshotMs > 1000) unbindEnemy(id);
            }
        }
        if (postWakeDiagDueMs_ && GetTickCount64() >= postWakeDiagDueMs_) {
            postWakeDiagDueMs_ = 0;
            const auto state = sdk::sampleMainPawnFollow(sdk::findPawns().main);
            logLine(std::format("event=dd2_main_pawn_post_wake naviConnect={} playerNaviDist={} failedToWp={} "
                                "activeOrder={} distToPlayer={}", diagnostic(state.naviConnect),
                                diagnostic(state.playerNaviDist), diagnostic(state.failedToWp),
                                diagnostic(state.activeOrder), diagnostic(state.distToPlayer)));
        }
    }
    retryRestoration();
    for (size_t i = 0; i < support_.size(); ++i) {
        if (!puppets_[i].handle || !playing) restoreOrDefer(support_[i]);
    }
    if (parkedMainPawn_ && playing) {
        mainPawnParkedLive_ = suppress(main_, sdk::findPawns().main, true) && main_.render && main_.ai &&
                              (main_.collision || main_.hit || main_.requestSet);
    } else {
        mainPawnParkedLive_ = false;
        restore(main_);
    }
}

void Dd2CoopAdapter::restorePawns() {
    flushPendingRewards();
    localSpeaker_ = kInvalidPlayerId;
    subtitleFeed_.clear();
    setAudioVoiceEnabled(false);
    parkedMainPawn_ = false;
    puppets_.fill({});
    resetCombat();
    appliedRewards_ = {};
    pendingNativeRewards_.clear();
    pendingItemGrants_.clear();
    pendingRewardGrants_.clear();
    dialogueLines_.clear();
    if (timeApplied_ && !sdk::releaseTimeLook()) logLine("error=dd2_time_release");
    if (weatherApplied_ && !sdk::releaseWeather()) logLine("error=dd2_weather_release");
    swapsDisabled_ = timeApplied_ = weatherApplied_ = hasHostPose_ = false;
    lastHostPos_ = {};
    lastHostRot_ = {};
    hostWorldTime_ = {};
    hostWeather_ = 0;
    mainPawnParkedLive_ = false;
    restoreOrDefer(main_);
    for (auto& pawn : support_) restoreOrDefer(pawn);
    retryRestoration(true);
    postWakeDiagDueMs_ = 0;
}

void Dd2CoopAdapter::shutdownAudio() noexcept {
    setAudioVoiceEnabled(false);
    spatialVoice_.shutdown();
    subtitleFeed_.clear();
}

bool Dd2CoopAdapter::playVoice(ActorHandle handle, const VoiceGrantMsg& grant) {
    const auto& intent = grant.intent;
    const bool observed = sdk::isPawnTalkLine(intent);
    // Our engine already played the subtitle hook's source line.
    if (observed && intent.ownerPlayerId == localSpeaker_) return true;
    const auto listener = sdk::sampleTransform(sdk::manualPlayer());
    auto speakerPos = listener.position;
    bool native{};
    const auto slot = handle == kInvalidActorHandle ? puppets_.end() :
        std::ranges::find(puppets_, handle, &Puppet::handle);
    if (slot != puppets_.end()) {
        speakerPos = slot->lastState.position;
        const auto seat = static_cast<size_t>(slot - puppets_.begin());
        if (observed && audioVoiceEnabled() && seat < support_.size() && !slot->offLeash &&
            slot->pinnedCharaId && slot->profile.playerId == intent.ownerPlayerId &&
            atSafePoint() && sdk::isGamePlaying() && !sdk::isSaveDataManagerBusy()) {
            const auto character = sdk::partyPawnCharacter(slot->pinnedCharaId);
            if (character && reinterpret_cast<uintptr_t>(character) == support_[seat].character) {
                native = sdk::playPawnVoice(character, grant);
                if (native) ++nativeVoiceCount_;
            }
        }
    } else if (handle == kInvalidActorHandle && intent.fromLiveAiPawn && !observed) {
        speakerPos = sdk::sampleTransform(sdk::findPawns().main).position;
    }
    const auto spatial = computeSpatialAudio(listener.position, listener.rotation, speakerPos,
                                              slot == puppets_.end());
    auto label = grant.speakerLabel;
    std::replace_if(label.begin(), label.end(), [](char c) { return c == '\r' || c == '\n'; }, ' ');
    const auto now = GetTickCount64();
    VoiceSubtitleEntry entry{};
    entry.ownerPlayerId = intent.ownerPlayerId;
    entry.utteranceId = intent.utteranceId;
    entry.speakerLabel = label;
    entry.trigger = intent.trigger;
    entry.lineText = native ? "[Pawn speaking]" : formatPawnVoiceLine(intent.trigger, intent.lineKey);
    entry.directionCue = formatSpatialDirectionCue(spatial);
    entry.voiceTypeId = observed ? static_cast<uint32_t>(intent.lineKey >> 32) : grant.voiceTypeId;
    entry.pitchQ8 = observed ? 0 : grant.pitchQ8;
    entry.speakerPos = speakerPos;
    entry.distanceMeters = spatial.distanceMeters;
    entry.azimuthDeg = spatial.azimuthDeg;
    entry.createdAtMs = now;
    entry.expiresAtMs = now + VoiceSubtitleFeed::kDefaultTtlMs;
    entry.fromLiveAiPawn = intent.fromLiveAiPawn;
    entry.audibleTriggered = native || (audioVoiceEnabled() && spatialVoice_.enqueue(
        entry.lineText, entry.voiceTypeId, entry.pitchQ8, spatial, intent.priority == VoicePriority::Critical));
    logLine(std::format("event=dd2_voice_grant ownerPlayerId={} utteranceId={} speakerLabel=\"{}\" voiceTypeId={} pitchQ8={} native={}",
        intent.ownerPlayerId, intent.utteranceId, label, entry.voiceTypeId, entry.pitchQ8, native));
    subtitleFeed_.push(std::move(entry));
    return true;
}

void Dd2CoopAdapter::flushPendingRewards() {
    while (!pendingNativeRewards_.empty() && atSafePoint()) {
        if (!sdk::isGamePlaying()) {
            if (sdk::isTitleMenuPhase()) pendingNativeRewards_.clear();
            return;
        }
        if (sdk::isSaveDataManagerBusy()) return;
        const auto credit = pendingNativeRewards_.front();
        const auto result = sdk::addExpAndJobPoint(credit.charaId, credit.xp, credit.dcp);
        if (result == sdk::NativeRewardResult::Busy) return;
        pendingNativeRewards_.pop_front();
        const bool paid = result == sdk::NativeRewardResult::Applied;
        if (paid) {
            (credit.isMainPawn ? appliedRewards_.mainPawnXp : appliedRewards_.arisenXp) += credit.xp;
            (credit.isMainPawn ? appliedRewards_.mainPawnDcp : appliedRewards_.arisenDcp) += credit.dcp;
        }
        logLine(std::format("event=dd2_reward_flush eventId={} charaId={} mainPawn={} xp={} dcp={} nativeOk={}",
                            credit.eventId, credit.charaId, credit.isMainPawn, credit.xp, credit.dcp, paid));
    }
}

bool Dd2CoopAdapter::applyLocalRewards(const LocalRewardGrant& reward) {
    if (!atSafePoint() || !sdk::isGamePlaying()) return false;
    const bool payPawn = !reward.localEngineCredited || reward.mainPawnWasParked;
    constexpr RewardCaps caps{};
    const auto arisenXp = reward.localEngineCredited ? 0u : std::min(reward.arisenXp, caps.maxXpPerKill);
    const auto arisenDcp = reward.localEngineCredited ? 0u : std::min(reward.arisenDcp, caps.maxDcpPerKill);
    const auto pawnXp = payPawn ? std::min(reward.mainPawnXp, caps.maxXpPerKill) : 0u;
    const auto pawnDcp = payPawn ? std::min(reward.mainPawnDcp, caps.maxDcpPerKill) : 0u;
    using Result = sdk::NativeRewardResult;
    const auto credit = [&](bool pawn, uint32_t xp, uint32_t dcp) {
        if (!xp && !dcp) return Result::Failed;
        const auto id = sdk::characterId(pawn ? sdk::findPawns().main : sdk::manualPlayer());
        if (!id || !*id) return Result::Failed;
        const PendingNativeReward entry{*id, static_cast<int32_t>(xp), static_cast<int32_t>(dcp), reward.eventId, pawn};
        const auto result = sdk::isSaveDataManagerBusy() ? Result::Busy :
            sdk::addExpAndJobPoint(*id, entry.xp, entry.dcp);
        if (result != Result::Busy) return result;
        if (pendingNativeRewards_.size() >= 64) {
            logLine(std::format("WARN dd2_reward_queue_full eventId={} charaId={} mainPawn={}", reward.eventId, *id, pawn));
            return Result::Failed;
        }
        pendingNativeRewards_.push_back(entry);
        return Result::Busy;
    };
    const auto arisen = credit(false, arisenXp, arisenDcp);
    const auto pawn = credit(true, pawnXp, pawnDcp);
    const bool arisenNativeOk = arisen == Result::Applied;
    const bool pawnNativeOk = pawn == Result::Applied;
    if (arisenNativeOk) {
        appliedRewards_.arisenXp += arisenXp;
        appliedRewards_.arisenDcp += arisenDcp;
    }
    if (pawnNativeOk) {
        appliedRewards_.mainPawnXp += pawnXp;
        appliedRewards_.mainPawnDcp += pawnDcp;
        if (reward.mainPawnWasParked) {
            appliedRewards_.parkedPawnXp += pawnXp;
            appliedRewards_.parkedPawnDcp += pawnDcp;
        }
    }
    const auto arisenNotice = arisen == Result::Failed ? 0 : static_cast<int32_t>(arisenXp);
    const auto pawnNotice = pawn == Result::Failed ? 0 : static_cast<int32_t>(pawnXp);
    if (arisenNotice || pawnNotice) sdk::addExpNotice(arisenNotice, pawnNotice);
    logLine(std::format("event=dd2_reward_applied eventId={} arisenXp={} arisenDcp={} pawnXp={} pawnDcp={} parked={} "
                        "arisenNativeOk={} pawnNativeOk={} localEngineCredited={} arisenQueued={} pawnQueued={}",
                        reward.eventId, arisenNativeOk ? arisenXp : 0, arisenNativeOk ? arisenDcp : 0,
                        pawnNativeOk ? pawnXp : 0, pawnNativeOk ? pawnDcp : 0,
                        reward.mainPawnWasParked, arisenNativeOk, pawnNativeOk, reward.localEngineCredited,
                        arisen == Result::Busy, pawn == Result::Busy));
    // Consume once: retrying a partial native grant can double-pay, and the host
    // must still broadcast the kill when its parked pawn is unavailable.
    return true;
}

bool Dd2CoopAdapter::spawnInstancedLoot(const InstancedLootRoll& loot) {
    if (!atSafePoint() || !sdk::isGamePlaying()) return false;
    logLine(std::format("event=dd2_legacy_loot_ignored eventId={}", loot.eventId));
    return true;
}

bool Dd2CoopAdapter::applyDuplicatedItemPickup(const ItemPickupDupMsg& msg) {
    if (msg.itemId <= 0 || msg.count < 1 || msg.count > 99 || !msg.sourceType || msg.sourceType > 4 ||
        pendingItemGrants_.size() >= 256) return false;
    pendingItemGrants_.push_back(msg);
    return true;
}

bool Dd2CoopAdapter::applyDuplicatedReward(const RewardDupMsg& msg) {
    // Gold is an actual IsCash pickup. A raw currency amount has no verified item ID.
    if (msg.kind != 1 || (!msg.amount && !msg.secondaryAmount) || pendingRewardGrants_.size() >= 128) return false;
    pendingRewardGrants_.push_back(msg);
    return true;
}

void Dd2CoopAdapter::flushDuplicatedGrants() {
    if (pendingItemGrants_.empty() && pendingRewardGrants_.empty()) return;
    if (!atSafePoint() || !sdk::isGamePlaying() || sdk::isSaveDataManagerBusy() || !sdk::manualPlayer()) return;
    for (unsigned i = 0; i < 8 && !pendingItemGrants_.empty(); ++i) {
        if (!atSafePoint() || sdk::isSaveDataManagerBusy() || !sdk::isGamePlaying()) return;
        const auto msg = pendingItemGrants_.front();
        const auto info = sdk::verifiedItem(msg.itemId);
        const bool ok = info && (msg.sourceType != 4 || info->cash) && sdk::grantVerifiedItem(msg.itemId, msg.count);
        if (!ok && (!atSafePoint() || sdk::isSaveDataManagerBusy() || !sdk::isGamePlaying())) return;
        pendingItemGrants_.pop_front();
        if (ok) {
            if (info->cash) sdk::addGetGoldNotice(msg.count);
            else sdk::addGetItemNotice(msg.itemId, msg.count);
        }
        logLine(std::format("event=dd2_item_grant eventId={} item={} count={} applied={}",
                            msg.eventId, msg.itemId, msg.count, ok));
    }
    while (!pendingRewardGrants_.empty() && atSafePoint() && !sdk::isSaveDataManagerBusy()) {
        const auto msg = pendingRewardGrants_.front();
        if (!applyLocalRewards({msg.eventId, msg.amount, msg.secondaryAmount, msg.amount,
                                msg.secondaryAmount, 0, parkedMainPawn_, false})) break;
        pendingRewardGrants_.pop_front();
    }
}

bool Dd2CoopAdapter::applyWorldState(const WorldStateSyncMsg& msg) {
    if (msg.flags & 1) hostWorldTime_ = {msg.day, msg.hour, msg.minute};
    if (msg.flags & 2) hostWeather_ = msg.weather;
    hasHostPose_ = (msg.flags & 4) && sdk::validPose(msg.hostPos, msg.hostRot);
    if (hasHostPose_) {
        lastHostPos_ = msg.hostPos;
        lastHostRot_ = msg.hostRot;
    }
    if (atSafePoint()) {
        if ((msg.flags & 1) && sdk::isGamePlaying() && !sdk::isSaveDataManagerBusy()) timeApplied_ = true;
        if (sdk::applyWorldLook(msg)) weatherApplied_ = true;
    }
    return true;
}

bool Dd2CoopAdapter::applyDialogueEvent(const DialogueEventMsg& msg) {
    if (msg.kind > 1) return false;
    const auto now = GetTickCount64();
    const bool hasGuid = std::ranges::any_of(msg.messageGuid, [](auto b) { return b != 0; });
    std::erase_if(dialogueLines_, [&](const auto& entry) {
        return entry.expires <= now || (msg.conversationId && entry.line.conversationId == msg.conversationId) ||
               (hasGuid && entry.line.messageGuid == msg.messageGuid);
    });
    if (msg.kind == 1) return true;
    auto line = msg;
    if (hasGuid) {
        auto localized = sdk::localizedMessage(msg.messageGuid);
        if (!localized.empty()) line.text = std::move(localized);
    }
    if (line.speakerName.empty()) line.speakerName = std::format("NPC {}", msg.speakerCharaId);
    if (audioVoiceEnabled() && sdk::isGamePlaying() && !sdk::isSaveDataManagerBusy() &&
        !sdk::playDialogue(line) && !line.text.empty()) {
        const auto player = sdk::sampleTransform(sdk::manualPlayer());
        const auto spatial = computeSpatialAudio(player.position, player.rotation,
            hasHostPose_ ? lastHostPos_ : player.position, !hasHostPose_);
        spatialVoice_.enqueue(line.text, 0, 0, spatial, false);
    }
    if (dialogueLines_.size() >= 6) dialogueLines_.pop_front();
    dialogueLines_.push_back({std::move(line), now + std::clamp(msg.durationMs, 1000u, 30000u)});
    return true;
}

void Dd2CoopAdapter::observeQuest(const sdk::ActiveQuestState& quest, bool host) {
    // MatchingForwardSafe needs the local prerequisite before it will accept an advance.
    if (auto it = questStages_.find(quest.questId); it != questStages_.end()) {
        if (!host) it->second = std::max(it->second, quest.stage);
    } else if (questStages_.size() < 512) {
        questStages_.emplace(quest.questId, quest.stage);
    }
}

bool Dd2CoopAdapter::applyQuestAdvance(const QuestSyncEventMsg& event) {
    if (!atSafePoint() || !sdk::isGamePlaying() || event.toStage < event.fromStage) return false;
    const auto current = localQuestStage(event.questId);
    if (current ? event.toStage < *current : questStages_.size() >= 512) return false;
    questStages_.insert_or_assign(event.questId, event.toStage);
    logLine(std::format("event=dd2_quest_sync questId={} from={} to={} kind={}",
                        event.questId, event.fromStage, event.toStage, event.eventKind));
    return true;
}

std::optional<uint32_t> Dd2CoopAdapter::localQuestStage(uint32_t questId) const {
    const auto it = questStages_.find(questId);
    if (it == questStages_.end()) return std::nullopt;
    return it->second;
}

bool Dd2CoopAdapter::setSaveMode(SaveMode mode) {
    return saveGate_.setSaveMode(mode);
}

bool Dd2CoopAdapter::setRiftUploadsBlocked(bool blocked) {
    return saveGate_.setRiftUploadsBlocked(blocked);
}

} // namespace ddcoop::dd2
