#include "dd1_hooks.hpp"
#include "dd1_runtime.hpp"
#include "dinput_inject.hpp"

#include <MinHook.h>
#include <atomic>
#include <bit>
#include <cmath>
#include <intrin.h>
#include <vector>

namespace dd1::dd1_hooks {
namespace {
using Word = std::uintptr_t;
using Counter = std::atomic<std::uint64_t>;
Counter saveObserveCount_{}, riftObserveCount_{}, blockedRiftUploads_{}, aiSuppressedTicks_{}, steamCallbackTicks_{};
Counter motionDetourHits_{}, motionOverwrites_{}, motionWrites_{};
std::atomic<std::uint64_t> poseJitterCmBits_{};
std::atomic<bool> hasPoseJitter_{};
std::atomic<bool> hooksArmed_{}, steamHookArmed_{}, riftUploadsBlocked_{};
std::atomic<ddcoop::SaveMode> saveMode_{ddcoop::SaveMode::VanillaSinglePlayer};
std::atomic<Word> suppressedMain_{};
SRWLOCK poseLock = SRWLOCK_INIT;
std::array<PuppetPoseOverride, 2> overrides{};
struct ActivePuppetContext {
    unsigned index{};
    PuppetPoseOverride pose{};
    Word motionPtr{};
    bool bound{};
};
thread_local ActivePuppetContext activePuppet{};
struct ActivePuppetGuard {
    ActivePuppetContext prev;
    explicit ActivePuppetGuard(const ActivePuppetContext& next) noexcept : prev(activePuppet) {
        activePuppet = next;
    }
    ~ActivePuppetGuard() { activePuppet = prev; }
};

void updatePoseJitterCm(double driftCm) noexcept {
    if (!std::isfinite(driftCm) || driftCm < 0.0) return;
    constexpr double kAlpha = 0.2;
    if (!hasPoseJitter_.exchange(true, std::memory_order_acq_rel)) {
        poseJitterCmBits_.store(std::bit_cast<std::uint64_t>(driftCm), std::memory_order_release);
        return;
    }
    auto expected = poseJitterCmBits_.load(std::memory_order_acquire);
    for (;;) {
        const double prev = std::bit_cast<double>(expected);
        const double next = prev * (1.0 - kAlpha) + driftCm * kAlpha;
        const auto desired = std::bit_cast<std::uint64_t>(next);
        if (poseJitterCmBits_.compare_exchange_weak(expected, desired,
                                                    std::memory_order_acq_rel,
                                                    std::memory_order_acquire)) {
            break;
        }
    }
}
std::atomic<DWORD> gameThreadId_{};
std::atomic<bool> ticking_{};
std::atomic<unsigned> saveWriteInProgress_{};
SRWLOCK saveLock = SRWLOCK_INIT;
bool saveNotified{}; // protected by saveLock
std::atomic<unsigned> inFlight{};
enum class Routing { Active, Restored, PassThrough };
std::atomic<Routing> routing{Routing::Active};
Dd1CoopRuntime* runtime{};
const Log* logger{};

struct Target {
    void* entry{};
    void* trampoline{};

    template<class Fn>
    Fn original() const noexcept {
        return std::bit_cast<Fn>(routing == Routing::Restored ? entry : trampoline);
    }
};
Target save, upload, payload, update, keyboardUpdate, setMotionNo, steam;
struct Invocation {
    Invocation() noexcept { ++inFlight; }
    ~Invocation() { --inFlight; }
};

// Nested/overlapping serializers share the one sanitizer transaction. Count
// the entire native call even in Solo. Do not hold the lock across game code.
void* __cdecl beginSave() noexcept {
    ++inFlight;
    ++saveObserveCount_;
    AcquireSRWLockExclusive(&saveLock);
    if (++saveWriteInProgress_ == 1) {
        // Solo saves also retire an earlier backup verification.
        saveNotified = routing == Routing::Active;
        if (saveNotified) runtime->onSaveBegin();
    }
    ReleaseSRWLockExclusive(&saveLock);
    return save.original<void*>();
}

void __cdecl endSave() noexcept {
    AcquireSRWLockExclusive(&saveLock);
    if (saveWriteInProgress_ == 1 && saveNotified) runtime->onSaveEnd();
    --saveWriteInProgress_;
    ReleaseSRWLockExclusive(&saveLock);
    --inFlight;
}

// All six callers pass the destination in ESI, no stack arguments, C3.
// Reserve 12 bytes so the nested call preserves the incoming stack alignment.
// [ebp+36] is the first scratch dword above pushfd/pushad. Save x87/SSE
// state as well as the GPRs and flags around each C++ helper.
__declspec(naked) void saveDetour() {
    __asm {
        lea esp, [esp-12]
        pushfd
        pushad
        mov ebp, esp
        and esp, -16
        sub esp, 512
        fxsave [esp]
        cld
        call beginSave
        mov [ebp+36], eax
        fxrstor [esp]
        mov esp, ebp
        popad
        popfd
        call dword ptr [esp]
        pushfd
        pushad
        mov ebp, esp
        and esp, -16
        sub esp, 512
        fxsave [esp]
        cld
        call endSave
        fxrstor [esp]
        mov esp, ebp
        popad
        popfd
        lea esp, [esp+12]
        ret
    }
}

bool blockRift(const char* site) noexcept {
    ++riftObserveCount_;
    if (routing != Routing::Active || !riftUploadsBlocked_) return false;
    ++blockedRiftUploads_;
    logger->write("event=rift_upload_blocked site=%s", site);
    return true;
}

using Method = void (__thiscall*)(void*);
using SetMotionNoFn = void (__thiscall*)(void*, std::uint16_t);
void __fastcall uploadDetour(void* self, void*) noexcept {
    Invocation call;
    if (!blockRift("task")) upload.original<Method>()(self);
}

// 00469B26 pushes ESI. The callee reads [ebp+8] and ends at 00C9EC25 with C2 04 00.
void __stdcall payloadDetour(void* data) noexcept {
    Invocation call;
    if (!blockRift("payload")) payload.original<void (__stdcall*)(void*)>()(data);
}

// cMotion::setMotionNo at VA 0x010570B0 (RVA 0x00C570B0): __thiscall, ECX=cMotion*,
// 16-bit motionNo at [esp+4], callee cleans 4 bytes (C2 04 00 / ret 4).
// __fastcall(void* self, void* edx, uint16_t) matches ECX + [esp+4] + ret 4.
void __fastcall setMotionNoDetour(void* self, void*, std::uint16_t motionNo) noexcept {
    Invocation call;
    const auto& ctx = activePuppet;
    if (ctx.bound && ctx.pose.applyMotion && ctx.pose.motionNo != 0 &&
        self && reinterpret_cast<Word>(self) == ctx.motionPtr &&
        routing == Routing::Active &&
        saveMode_ == ddcoop::SaveMode::CoopIndividualSanitized &&
        !isSaveWriteInProgress()) {
        if (validateSupportMotion(ctx.index, ctx.pose.actor, ctx.pose.motionNo)) {
            ++motionDetourHits_;
            ++motionWrites_;
            setMotionNo.original<SetMotionNoFn>()(self, ctx.pose.motionNo);
            return;
        }
    }
    setMotionNo.original<SetMotionNoFn>()(self, motionNo);
}

void __fastcall updateDetour(void* self, void*) noexcept {
    Invocation call;
    const auto actor = reinterpret_cast<Word>(self);
    const auto active = [] {
        return routing == Routing::Active && saveMode_ == ddcoop::SaveMode::CoopIndividualSanitized;
    };
    if (self && active() && suppressedMain_ == actor) {
        ++aiSuppressedTicks_;
        return;
    }

    // Copy matching override under shared lock and release immediately; never hold a lock across update.original().
    ActivePuppetContext ctx{};
    if (self && active() && !isSaveWriteInProgress()) {
        AcquireSRWLockShared(&poseLock);
        for (unsigned i = 0; i < overrides.size(); ++i) {
            const auto& pose = overrides[i];
            if (pose.active && pose.actor == actor) {
                ctx.index = i;
                ctx.pose = pose;
                ctx.motionPtr = actor + motionOffset;
                ctx.bound = true;
                break;
            }
        }
        ReleaseSRWLockShared(&poseLock);
    }

    ActivePuppetGuard guard(ctx);

    // Pre-update pose & motion enforcement so native skeleton update uses remote position, rotation and motion.
    bool preMotionValid = false;
    std::uint16_t beforeMotionNo{};
    if (ctx.bound && active() && !isSaveWriteInProgress()) {
        writeSupportPose(ctx.index, actor, ctx.pose.pos, ctx.pose.rot);
        if (ctx.pose.applyMotion && ctx.pose.motionNo != 0) {
            std::uint16_t curMotion{};
            if (readSupportMotionNo(ctx.index, actor, curMotion)) {
                if (curMotion != ctx.pose.motionNo) {
                    if (validateSupportMotion(ctx.index, actor, ctx.pose.motionNo) &&
                        setMotionNo.entry && setMotionNo.trampoline) {
                        setMotionNo.original<SetMotionNoFn>()(
                            reinterpret_cast<void*>(ctx.motionPtr), ctx.pose.motionNo);
                        ++motionWrites_;
                        if (readSupportMotionNo(ctx.index, actor, curMotion) && curMotion == ctx.pose.motionNo) {
                            beforeMotionNo = curMotion;
                            preMotionValid = true;
                        }
                    }
                } else {
                    beforeMotionNo = curMotion;
                    preMotionValid = true;
                }
            }
        }
    }

    // The native update owns model, skeleton, lighting and lifetime propagation.
    // Never hold a lock across it. A concurrent unbind must win before we write.
    update.original<Method>()(self);
    if (!self || !active() || isSaveWriteInProgress()) return;

    PuppetPoseOverride postPose{};
    unsigned postIndex{};
    bool postBound = false;
    AcquireSRWLockShared(&poseLock);
    for (unsigned i = 0; i < overrides.size(); ++i) {
        const auto& pose = overrides[i];
        if (pose.active && pose.actor == actor && active()) {
            postIndex = i;
            postPose = pose;
            postBound = true;
            break;
        }
    }
    ReleaseSRWLockShared(&poseLock);

    if (!postBound || !active() || isSaveWriteInProgress()) return;

    ddcoop::Vec3 actualPos{};
    if (readSupportPos(postIndex, actor, actualPos)) {
        const double dx = static_cast<double>(actualPos.x) - static_cast<double>(postPose.pos.x);
        const double dy = static_cast<double>(actualPos.y) - static_cast<double>(postPose.pos.y);
        const double dz = static_cast<double>(actualPos.z) - static_cast<double>(postPose.pos.z);
        const double driftCm = std::sqrt(dx * dx + dy * dy + dz * dz) * 100.0;
        if (std::isfinite(driftCm)) updatePoseJitterCm(driftCm);
    }

    writeSupportPose(postIndex, actor, postPose.pos, postPose.rot);

    if (postPose.applyMotion && postPose.motionNo != 0 && preMotionValid) {
        std::uint16_t afterMotion{};
        if (readSupportMotionNo(postIndex, actor, afterMotion) &&
            afterMotion != beforeMotionNo && afterMotion != postPose.motionNo) {
            ++motionOverwrites_;
        }
    }
}

void __fastcall keyboardUpdateDetour(void* self, void*) noexcept {
    Invocation call;
    keyboardUpdate.original<Method>()(self);
    if (routing == Routing::Active && self) dinput_inject::applyToMtKeyboard(self);
}

void __cdecl steamDetour() noexcept {
    Invocation call;
    const auto caller = reinterpret_cast<Word>(_ReturnAddress());
    steam.original<void (__cdecl*)()>()();
    // Other modules may pump Steam too. Only DDDA's verified frame call
    // may establish thread ownership or drive the session.
    if (routing != Routing::Active || !steamHookArmed_) return;
#ifdef DD1_SIG_TEST
    (void)caller; // Synthetic x86 caller in the standalone test executable.
#else
    if (caller != 0x0041DDF6) {
        static std::atomic_flag loggedOtherCaller{};
        if (!loggedOtherCaller.test_and_set()) {
            logger->write("event=steam_other_caller addr=%08X", static_cast<unsigned>(caller));
        }
        return;
    }
#endif
    DWORD unset{};
    const DWORD id = GetCurrentThreadId();
    if (gameThreadId_.compare_exchange_strong(unset, id))
        logger->write("event=dd1_first_steam_tick gameThreadId=%lu", id);
    else if (unset != id) return;
    if (ticking_.exchange(true)) return;
    ++steamCallbackTicks_;
    runtime->onGameThreadTick();
#ifdef DD1_SIG_TEST
    if (fixtureTick) fixtureTick();
#endif
    ticking_ = false;
}

bool installEntries(HookManager& hooks, const Log& log, Dd1CoopRuntime& owner,
                    const std::array<void*, 6>& entries) noexcept {
    runtime = &owner;
    logger = &log;
    const auto install = [&](Target& target, size_t index, auto detour) {
        target.entry = entries[index];
        return hooks.install(target.entry, std::bit_cast<void*>(detour), &target.trampoline);
    };
    if (!install(save, 0, &saveDetour) || !install(upload, 1, &uploadDetour) ||
        !install(payload, 2, &payloadDetour) || !install(update, 3, &updateDetour) ||
        !install(keyboardUpdate, 4, &keyboardUpdateDetour) ||
        !install(setMotionNo, 5, &setMotionNoDetour)) {
        log.write("WARN phase2 hook install failed, rolling back");
        disableAndDrain();
        return false;
    }
    hooksArmed_ = true;
    log.write("event=phase2_hooks_armed");
    return true;
}
} // namespace

#ifdef DD1_SIG_TEST
bool installFixtures(HookManager& hooks, const Log& log, Dd1CoopRuntime& owner,
                     const std::array<void*, 7>& entries) {
    if (!hooks.initialize() || !installEntries(hooks, log, owner,
            {entries[0], entries[1], entries[2], entries[3], entries[4], entries[5]})) return false;
    steam.entry = entries[6];
    steamHookArmed_ = hooks.install(steam.entry, std::bit_cast<void*>(&steamDetour), &steam.trampoline);
    return steamHookArmed_;
}
#endif

bool verifySite(Bytes text, Word base, const Signature& sig) {
    // Both LEAs embed member offsets independent of the image base.
    if (sig.siteRva == keyboardUpdateRva || sig.siteRva == modelMotionRva)
        return resolve(text, 0, sig).has_value();
    // For E8 rel32 verify both the raw displacement and the destination RVA.
    if (sig.siteRva == 0x753650 || sig.siteRva == notifyKeyCallRva) {
        const auto delta = resolve(text, 0, sig);
        const auto target = sig.siteRva == notifyKeyCallRva ? notifyKeyRva : 0x761280u;
        return delta && sig.siteRva + sig.operand + 4 + *delta == target;
    }
    return resolve(text, base, sig).has_value();
}

bool installPhase2Hooks(HookManager& hooks, Word base, const Log& log, Dd1CoopRuntime& owner) {
    std::vector<std::uint8_t> snapshot(textSize);
    SIZE_T copied{};
    if (base != 0x400000 || !ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(base + textRva),
                                              snapshot.data(), snapshot.size(), &copied) || copied != textSize) {
        log.write("WARN phase2_sig_mismatch unreadable .text or unexpected base");
        return false;
    }
    for (const auto& sig : phase2Signatures) {
        if (!verifySite(snapshot, base, sig)) {
            log.write("WARN phase2_sig_mismatch site=%s", sig.name);
            return false;
        }
    }
    if (!verifySite(snapshot, base, sPadFocusCheck)) {
        log.write("WARN phase2_sig_mismatch site=%s", sPadFocusCheck.name);
        return false;
    }

    // Keep detour code mapped even for a thread suspended between the
    // patched jump and its in-flight increment during shutdown.
    HMODULE pinned{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&save), &pinned) || !hooks.initialize()) {
        log.write("WARN phase2 initialization failed");
        return false;
    }
    std::array<void*, 6> entries{};
    for (size_t i = 0; i < 5; ++i)
        entries[i] = reinterpret_cast<void*>(base + phase2Signatures[i].siteRva);
    entries[5] = reinterpret_cast<void*>(base + setMotionNoRva);
    if (!installEntries(hooks, log, owner, entries)) return false;
    tryInstallSteamCallbackHook(hooks, log);
    return true;
}

bool tryInstallSteamCallbackHook(HookManager& hooks, const Log& log) noexcept {
    if (!hooksArmed_ || steamHookArmed_ || steam.entry) return steamHookArmed_;
    const auto module = GetModuleHandleW(L"steam_api.dll");
    if (!module) return false;
    steam.entry = std::bit_cast<void*>(GetProcAddress(module, "SteamAPI_RunCallbacks"));
    if (!steam.entry || !hooks.install(steam.entry, std::bit_cast<void*>(&steamDetour), &steam.trampoline)) {
        log.write("WARN SteamAPI_RunCallbacks hook unavailable");
        return false;
    }
    steamHookArmed_ = true;
    log.write("event=steam_callback_hook_armed");
    return true;
}

bool disableAndDrain() noexcept {
    if (!runtime) return routing != Routing::PassThrough;
    // Keep Steam ticks alive until the game thread has unparked the Main
    // Pawn. The monitor cannot safely touch an actor or its Draw bit.
#ifdef DD1_SIG_TEST
    // The standalone fixture drains synchronously on the simulated game thread.
    ticking_ = gameThreadId_ == GetCurrentThreadId();
#endif
    runtime->shutdown();
#ifdef DD1_SIG_TEST
    ticking_ = false;
#endif
    // Disable before releasing any trampoline. A late arrival after this
    // fence calls the restored entry directly and ignores the runtime.
    const bool restored = MH_DisableHook(MH_ALL_HOOKS) == MH_OK;
    // If a patch could not be removed retain MinHook and its trampolines.
    routing = restored ? Routing::Restored : Routing::PassThrough;
    while (inFlight.load()) Sleep(1);
    steamHookArmed_ = hooksArmed_ = false;
    runtime = nullptr;
    logger = nullptr;
    return restored;
}

bool hooksArmed() noexcept { return hooksArmed_; }
bool steamHookArmed() noexcept { return steamHookArmed_; }
bool gameThreadActive() noexcept { return ticking_ && GetCurrentThreadId() == gameThreadId_; }
// 0040FBD0 resets both flags before dispatch. Slot 5 sets busy at 0040FABF,
// then publishes status, done and finally busy=0 at 0040FAE9..0040FAFC.
bool isCrunchWorkerBusy() noexcept {
    __try {
        return imageBase && *reinterpret_cast<const volatile BYTE*>(imageBase + 0x14D8C3F) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true; // An unreadable worker cannot establish a safe point.
    }
}
bool isSaveWriteInProgress() noexcept { return saveWriteInProgress_ > 0 || isCrunchWorkerBusy(); }
void setRiftBlocked(bool blocked) noexcept { riftUploadsBlocked_ = blocked; }
void setSaveMode(ddcoop::SaveMode mode) noexcept {
    saveMode_ = mode;
    if (mode != ddcoop::SaveMode::CoopIndividualSanitized) clearPuppetPoses();
}
void setSuppressedMain(Word main) noexcept { suppressedMain_ = main; }
void setPuppetPose(unsigned index, const PuppetPoseOverride& pose) noexcept {
    if (index >= overrides.size()) return;
    AcquireSRWLockExclusive(&poseLock);
    overrides[index] = pose;
    ReleaseSRWLockExclusive(&poseLock);
}
void clearPuppetPoses() noexcept {
    AcquireSRWLockExclusive(&poseLock);
    overrides = {};
    ReleaseSRWLockExclusive(&poseLock);
    hasPoseJitter_.store(false, std::memory_order_release);
    poseJitterCmBits_.store(0, std::memory_order_release);
}
Telemetry telemetry() noexcept {
    return {hooksArmed_, steamHookArmed_, isSaveWriteInProgress(), riftUploadsBlocked_, saveMode_, gameThreadId_,
            saveObserveCount_, riftObserveCount_, blockedRiftUploads_, aiSuppressedTicks_, steamCallbackTicks_,
            motionDetourHits_, motionOverwrites_, motionWrites_,
            std::bit_cast<double>(poseJitterCmBits_.load(std::memory_order_acquire))};
}
} // namespace dd1::dd1_hooks
