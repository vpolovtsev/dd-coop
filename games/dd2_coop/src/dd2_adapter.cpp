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
    return id.kind == ActorKind::Enemy && id.valid();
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
    if (!pawn.hasDisabledSwitches() && !pawn.wasParked) {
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
        if (pawn.requestSet) enabledSwitch(character, "get_RequestSet()", "via.physics.RequestSetCollider")
            .toggle(false, pawn.requestSet);
        if (pawn.hit) enabledSwitch(character, "get_Hit()", "app.HitController")
            .toggle(false, pawn.hit);
        const auto collision = enabledSwitch(character, "get_CharaController()", "via.physics.CharacterController");
        const bool ownedCollision = pawn.collision && pawn.collision == reinterpret_cast<uintptr_t>(collision.component);
        if (pawn.collision) collision.toggle(false, pawn.collision);
        if (ownedCollision && !pawn.collision) {
            // A parked safeWarp can move the Transform while the capsule is disabled.
            const auto warp = sdk::findMethod("via.physics.CharacterController", "warp()", "System.Void");
            reframework::InvokeRet ignored{};
            sdk::invokeMethod(warp, collision.component, ignored);
        }
        if (pawn.render) visibleSwitch(character).toggle(false, pawn.render);
        if (pawn.navigation) enabledSwitch(character, "get_NavigationAI()", "app.NavigationAI")
            .toggle(false, pawn.navigation);
        const auto ai = enabledSwitch(character, "get_AIDecisionMaker()", "app.AIDecisionMaker");
        if (pawn.ai) ai.toggle(false, pawn.ai);
        if (pawn.hasDisabledSwitches()) {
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

bool Dd2CoopAdapter::suppress(Suppression& pawn, sdk::Object character, bool mainPawn) {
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
    if (mainPawn) {
        const bool collision = enabledSwitch(character, "get_CharaController()", "via.physics.CharacterController")
            .toggle(true, pawn.collision) && pawn.collision;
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
                if (!sdk::validPose(pose.position, pose.rotation)) return;
            }
        }
        puppets_[i].lastState = pose;
        // X has only a network handle. Never assign it a rental ID or borrow the Main Pawn.
        if (i >= support_.size()) return;
        auto& binding = support_[i];
        if (!(pose.flags & 1) || !sdk::isGamePlaying()) {
            restore(binding);
            return;
        }
        const auto character = sdk::findPawns().support[i];
        if (binding.character != reinterpret_cast<uintptr_t>(character)) puppets_[i].lastAppliedMotion = 0;
        auto& other = support_[1 - i];
        if (character && other.character == reinterpret_cast<uintptr_t>(character) && !restore(other)) return;
        if (!suppress(binding, character, false)) return;
        const auto result = sdk::applyTransform(character, pose);
        if (result == sdk::TransformResult::Applied) ++liveTransformWrites_;
        else if (result == sdk::TransformResult::Failed) {
            restore(binding);
            return;
        }
        if (state.activeActionId && state.activeActionId != puppets_[i].lastAppliedMotion &&
            sdk::applyMotion(character, state.activeActionId)) {
            ++liveMotionWrites_;
            puppets_[i].lastAppliedMotion = state.activeActionId;
        }
        return;
    }
}

ActorStateSample Dd2CoopAdapter::sampleLocal(NetId id) {
    if (!atSafePoint() || !sdk::isGamePlaying()) return {};
    if (id.kind == ActorKind::Arisen) return sdk::sampleTransform(sdk::manualPlayer());
    if (id.kind == ActorKind::MainPawn) return sdk::sampleTransform(sdk::findPawns().main);
    return {};
}

void Dd2CoopAdapter::resetCombat() {
    liveEnemies_.clear();
    mirroredEnemies_.clear();
    lastHostSyncedEnemyHp_.clear();
    syncedLethal_.clear();
    nativeKillObserved_.clear();
    pendingDeaths_.clear();
    questStages_.clear();
    sdk::clearMotionHistory();
    for (auto& puppet : puppets_) {
        puppet.climb.reset();
        puppet.lastAppliedMotion = 0;
    }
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

void Dd2CoopAdapter::observeEnemyKill(uint16_t index) {
    if (!syncedLethal_.contains(index)) nativeKillObserved_.insert(index);
}

bool Dd2CoopAdapter::nativeKillCredited(NetId id) const {
    return id.ownerPlayerId == 0 && id.index != 0 && nativeKillObserved_.contains(id.index);
}

void Dd2CoopAdapter::applyHostHp(NetId id, sdk::Object enemy, float hp) {
    if (hp < 0.0f) return;
    const auto current = sdk::enemyHp(enemy);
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
        liveEnemies_.erase(oldest->first);
        clearEnemyCredit(oldest->first.index);
        lastHostSyncedEnemyHp_.erase(oldest->first.index);
        mirroredEnemies_.erase(oldest);
    }
    mirroredEnemies_.insert_or_assign(id, snap);
}

sdk::Object Dd2CoopAdapter::resolveEnemy(NetId id, std::optional<uint32_t> bindArchetype) {
    // Never dereference a stored address. A fresh snapshot may establish a
    // guest binding, but damage alone must never bind a replacement enemy.
    if (id.ownerPlayerId != 0 || !id.index) return nullptr;
    const auto slots = sdk::enemies();
    const auto enemy = id.index <= slots.size() ? slots[id.index - 1] : nullptr;
    // A dead local actor can still be awaiting its reliable EnemyKilled event.
    // Keep its attribution across the damage echo, but never write to a corpse.
    if (!enemy) {
        const auto all = sdk::enemies(true);
        const auto binding = liveEnemies_.find(id);
        if (binding != liveEnemies_.end() && id.index <= all.size() &&
            binding->second.identity == reinterpret_cast<uintptr_t>(all[id.index - 1])) return nullptr;
    }
    const auto charaId = sdk::characterId(enemy);
    const auto identity = reinterpret_cast<uintptr_t>(enemy);
    if (!charaId || (bindArchetype && *charaId != *bindArchetype)) {
        liveEnemies_.erase(id);
        clearEnemyCredit(id.index);
        return nullptr;
    }
    const auto it = liveEnemies_.find(id);
    if (it != liveEnemies_.end()) {
        if (it->second.identity == identity && it->second.characterId == *charaId) return enemy;
        liveEnemies_.erase(it);
        clearEnemyCredit(id.index);
        return nullptr;
    }
    if (!bindArchetype || !*bindArchetype || liveEnemies_.size() >= 64) return nullptr;
    lastHostSyncedEnemyHp_.erase(id.index);
    clearEnemyCredit(id.index);
    liveEnemies_.emplace(id, EnemyBinding{identity, *charaId});
    return enemy;
}

void Dd2CoopAdapter::queueEnemyDeath(const EnemyKilledMsg& kill) {
    // The runner delivers rewards on EnemyKilled, but only snapshots and damage
    // carry HP to the guest adapter. Publish one last sample for native host kills.
    if (pendingDeaths_.size() < 64) pendingDeaths_.push_back(kill);
}

bool Dd2CoopAdapter::sampleHostEnemies(std::vector<EnemySnapshotMsg>& out) {
    out.clear();
    if (!atSafePoint() || !sdk::isGamePlaying()) return false;
    liveEnemies_.clear();
    mirroredEnemies_.clear();
    const auto slots = sdk::enemies();
    ++enemyTick_;
    while (!pendingDeaths_.empty() && out.size() < 32) {
        const auto kill = pendingDeaths_.front();
        pendingDeaths_.pop_front();
        const auto id = kill.enemyNetId;
        if (id.index <= slots.size() && slots[id.index - 1] &&
            sdk::enemyHp(slots[id.index - 1]).value_or(1.0f) > 0.0f) continue;
        out.push_back({id, kill.enemyArchetypeId, enemyTick_, kill.deathPosition});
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
        out.push_back({id, *charaId, enemyTick_, state.position, state.velocity, state.rotation,
                       state.locomotionState, state.activeActionId, state.hp, state.maxHp, 1});
        liveEnemies_.emplace(id, EnemyBinding{reinterpret_cast<uintptr_t>(enemy), *charaId});
        cacheEnemy(out.back());
    }
    return !out.empty();
}

bool Dd2CoopAdapter::applyEnemySnapshot(const EnemySnapshotMsg& snap) {
    if (!atSafePoint() || !sdk::isGamePlaying() || !validEnemy(snap.enemyNetId) ||
        !sdk::validPose(snap.position, snap.rotation) || !finite(snap.velocity) ||
        !std::isfinite(snap.hp) || !std::isfinite(snap.maxHp)) return false;
    const auto previous = mirroredEnemies_.find(snap.enemyNetId);
    if (previous != mirroredEnemies_.end() && previous->second.tick > snap.tick) return true;
    if (!(snap.flags & 1)) {
        // A terminal snapshot cannot establish a new binding or move a replacement actor.
        if (snap.hp != 0.0f || previous == mirroredEnemies_.end() ||
            previous->second.archetypeId != snap.archetypeId) return false;
        if (const auto enemy = resolveEnemy(snap.enemyNetId)) applyHostHp(snap.enemyNetId, enemy, 0.0f);
        cacheEnemy(snap);
        return true;
    }
    if (snap.hp <= 0.0f) return false;
    cacheEnemy(snap);
    if (const auto enemy = resolveEnemy(snap.enemyNetId, snap.archetypeId)) {
        ActorStateSample pose{};
        pose.position = snap.position;
        pose.rotation = snap.rotation;
        pose.flags = 1;
        // PawnManager's long-distance warp is for puppets only.
        sdk::applyTransform(enemy, pose, false);
        applyHostHp(snap.enemyNetId, enemy, snap.hp);
    }
    return true;
}

bool Dd2CoopAdapter::applyDamageApplied(const DamageAppliedMsg& dmg) {
    const auto id = dmg.targetNetId;
    if (!atSafePoint() || !sdk::isGamePlaying() || !validEnemy(id) ||
        !std::isfinite(dmg.appliedDamage) || !std::isfinite(dmg.newHp)) return false;
    const auto hp = std::max(0.0f, dmg.newHp);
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
        sdk::refreshCommonItems();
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
        if (!puppets_[i].handle) restore(support_[i]);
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
    subtitleFeed_.clear();
    setAudioVoiceEnabled(false);
    parkedMainPawn_ = false;
    puppets_.fill({});
    resetCombat();
    enemyTick_ = 0;
    appliedRewards_ = {};
    appliedLoot_.clear();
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
    const auto listener = sdk::sampleTransform(sdk::manualPlayer());
    const auto& intent = grant.intent;
    auto speakerPos = listener.position;
    if (handle != kInvalidActorHandle) {
        const auto slot = std::ranges::find(puppets_, handle, &Puppet::handle);
        if (slot == puppets_.end()) return false;
        speakerPos = slot->lastState.position;
    } else if (intent.fromLiveAiPawn) {
        speakerPos = sdk::sampleTransform(sdk::findPawns().main).position;
    }
    const auto spatial = computeSpatialAudio(listener.position, listener.rotation, speakerPos,
                                              handle == kInvalidActorHandle);
    auto label = grant.speakerLabel;
    std::replace_if(label.begin(), label.end(), [](char c) { return c == '\r' || c == '\n'; }, ' ');
    const auto now = GetTickCount64();
    VoiceSubtitleEntry entry{};
    entry.ownerPlayerId = intent.ownerPlayerId;
    entry.utteranceId = intent.utteranceId;
    entry.speakerLabel = label;
    entry.trigger = intent.trigger;
    entry.lineText = formatPawnVoiceLine(intent.trigger, intent.lineKey);
    entry.directionCue = formatSpatialDirectionCue(spatial);
    entry.voiceTypeId = grant.voiceTypeId;
    entry.pitchQ8 = grant.pitchQ8;
    entry.speakerPos = speakerPos;
    entry.distanceMeters = spatial.distanceMeters;
    entry.azimuthDeg = spatial.azimuthDeg;
    entry.createdAtMs = now;
    entry.expiresAtMs = now + VoiceSubtitleFeed::kDefaultTtlMs;
    entry.fromLiveAiPawn = intent.fromLiveAiPawn;
    entry.audibleTriggered = audioVoiceEnabled() && spatialVoice_.enqueue(
        entry.lineText, grant.voiceTypeId, grant.pitchQ8, spatial, intent.priority == VoicePriority::Critical);
    subtitleFeed_.push(std::move(entry));
    logLine(std::format("event=dd2_voice_grant ownerPlayerId={} utteranceId={} speakerLabel=\"{}\" voiceTypeId={} pitchQ8={}",
        grant.intent.ownerPlayerId, grant.intent.utteranceId, label, grant.voiceTypeId, grant.pitchQ8));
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
    const auto gold = reward.localEngineCredited ? 0u : std::min(reward.gold, caps.maxGoldPerKill);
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
    const bool goldNoticeOk = gold && sdk::addGetGoldNotice(static_cast<int32_t>(gold));
    if (goldNoticeOk) appliedRewards_.goldNotified += gold;
    logLine(std::format("event=dd2_reward_applied eventId={} arisenXp={} arisenDcp={} pawnXp={} pawnDcp={} gold={} parked={} "
                        "arisenNativeOk={} pawnNativeOk={} localEngineCredited={} goldNoticeOk={} arisenQueued={} pawnQueued={}",
                        reward.eventId, arisenNativeOk ? arisenXp : 0, arisenNativeOk ? arisenDcp : 0,
                        pawnNativeOk ? pawnXp : 0, pawnNativeOk ? pawnDcp : 0, goldNoticeOk ? gold : 0,
                        reward.mainPawnWasParked, arisenNativeOk, pawnNativeOk, reward.localEngineCredited, goldNoticeOk,
                        arisen == Result::Busy, pawn == Result::Busy));
    // Consume once: retrying a partial native grant can double-pay, and the host
    // must still broadcast the kill when its parked pawn is unavailable.
    return true;
}

bool Dd2CoopAdapter::spawnInstancedLoot(const InstancedLootRoll& loot) {
    if (!atSafePoint() || !sdk::isGamePlaying()) return false;
    // Table IDs cannot be passed to the native item grant API.
    if (appliedLoot_.size() >= 256) appliedLoot_.pop_front();
    appliedLoot_.push_back(loot);
    const auto itemId = sdk::commonLootItem(loot.rollValue);
    // grantVerifiedItem checks item data and isGetEnable on the current manual player.
    const bool granted = itemId && sdk::grantVerifiedItem(*itemId, 1);
    if (granted) sdk::addGetItemNotice(*itemId, 1);
    logLine(std::format("event=dd2_instanced_loot eventId={} tableId={} roll={} seed={} {}",
                        loot.eventId, loot.lootTableId, loot.rollValue, loot.deterministicSeed,
                        granted ? std::format("granted=true itemId={}", *itemId)
                                : "granted=false reason=unverified_item_id"));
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
