#include "dd2_save_gate.hpp"
#include "dd2_runtime.hpp"
#include "tdb_probe.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <format>
#include <memory>
#include <type_traits>

namespace ddcoop::dd2 {
namespace {

constexpr size_t kMaxPendingOnlineErrors = 32;
constexpr int32_t kErrorCauseOffline = 3; // app.network.NetworkError.ErrorCause::Offline

void releaseOnlineError(sdk::Object handle) noexcept {
    try {
        const auto* objects = reframework::API::get()->sdk()->managed_object;
        if (objects && objects->release) objects->release(handle);
    } catch (...) {
        logLine("error=dd2_online_error_release");
    }
}

using OnlineErrorRef = std::unique_ptr<std::remove_pointer_t<sdk::Object>, decltype(&releaseOnlineError)>;

} // namespace

template<Dd2SaveGate::Action action>
int Dd2SaveGate::pre(int argc, void** argv, REFrameworkTypeDefinitionHandle*, unsigned long long) noexcept {
    bool blocked = false;
    try {
        std::unique_lock lock(callbackMutex_);
        auto* gate = active_;
        if (!gate) return REFRAMEWORK_HOOK_CALL_ORIGINAL;
        if constexpr (action == Action::Request) {
            // A fault can keep Rift offline in Solo. Vanilla saves must still pass.
            blocked = gate->saveSanitized_ || gate->refreshingParty_ || gate->runtime_ != nullptr;
            if (!blocked || (gate->runtime_ && gate->runtime_->onSaveRequestCheck())) {
                return REFRAMEWORK_HOOK_CALL_ORIGINAL;
            }
            ++gate->vetoedSaves_;
            logLine("event=dd2_save_request_vetoed");
            return REFRAMEWORK_HOOK_SKIP_ORIGINAL;
        } else if constexpr (action == Action::Save) {
            // Even a Solo write must defer a harness quit. Never alter its arguments or result.
            ++gate->saveObserveCount_;
            if (++gate->saveWriteInProgress_ == 1) {
                gate->saveWriteStartMs_ = GetTickCount64();
                gate->staleSaveWarned_ = false;
                if (gate->runtime_ && gate->saveSanitized_ && gate->riftUploadsBlocked_) {
                    gate->saveBegan_ = gate->runtime_->onSaveBegin();
                }
            }
            return REFRAMEWORK_HOOK_CALL_ORIGINAL;
        }
        blocked = gate->riftUploadsBlocked_ || gate->refreshingParty_;
        if (!blocked) {
            return REFRAMEWORK_HOOK_CALL_ORIGINAL;
        }
        if constexpr (action == Action::Online) {
            ++gate->blockedOnlinePlayCount_;
            lock.unlock();
            const auto onSuccess = (argv && argc > 2) ? argv[2] : nullptr;
            const auto onError = static_cast<sdk::Object>((argv && argc > 3) ? argv[3] : nullptr);
            bool queued = false;
            bool full = false;
            if (sdk::resolveOnlineErrorInvoke(onError)) {
                reframework::API::get()->sdk()->managed_object->add_ref(onError);
                OnlineErrorRef pin(onError, releaseOnlineError);
                // Teardown may have started while we validated the delegate.
                std::lock_guard queueLock(callbackMutex_);
                if (active_ == gate) {
                    full = gate->pendingOnlineErrors_.size() >= kMaxPendingOnlineErrors;
                    if (!full) {
                        gate->pendingOnlineErrors_.push_back(onError);
                        pin.release();
                        queued = true;
                    }
                }
            }
            if (full) logLine("error=dd2_online_error_queue_full");
            logLine(std::format("event=dd2_rift_online_blocked has_on_success={} has_on_error={} queued={}",
                                onSuccess != nullptr, onError != nullptr, queued));
        } else if constexpr (action == Action::Cache) {
            ++gate->blockedPawnCacheCount_;
            logLine("event=dd2_pawn_cache_upload_blocked");
        } else if constexpr (action == Action::Plague) {
            ++gate->blockedDragonsplagueCount_;
            logLine("event=dd2_dragonsplague_blocked");
        }
        return REFRAMEWORK_HOOK_SKIP_ORIGINAL;
    } catch (...) {
        logLine("error=dd2_pre_hook");
        return blocked && action != Action::Save ? REFRAMEWORK_HOOK_SKIP_ORIGINAL : REFRAMEWORK_HOOK_CALL_ORIGINAL;
    }
}

Dd2SaveGate::Dd2SaveGate() = default;

void Dd2SaveGate::dispatchPendingCallbacks() {
    if (!sdk::onUpdate()) return;
    std::vector<REFrameworkManagedObjectHandle> pending;
    {
        std::lock_guard lock(callbackMutex_);
        if (pendingOnlineErrors_.empty()) return;
        pending.swap(pendingOnlineErrors_);
    }
    // A delegate can re-enter the hook. Leave new requests for the next frame.
    for (auto handle : pending) {
        OnlineErrorRef pin(handle, releaseOnlineError);
        bool ok = false;
        try {
            const auto invoke = sdk::resolveOnlineErrorInvoke(handle);
            void* args[]{reinterpret_cast<void*>(static_cast<uintptr_t>(static_cast<uint32_t>(kErrorCauseOffline)))};
            reframework::InvokeRet ignored{};
            ok = sdk::invokeMethod(invoke, handle, ignored, args);
        } catch (...) {
            ok = false;
        }
        logLine(ok ? "event=dd2_rift_online_error_dispatched ok=true cause=3"
                   : "event=dd2_rift_online_error_dispatched ok=false cause=3");
    }
}

void Dd2SaveGate::checkSaveCounter() {
    if (!isSaveWriteInProgress()) return;
    {
        std::lock_guard lock(callbackMutex_);
        if (staleSaveWarned_ || GetTickCount64() - saveWriteStartMs_ <= 30000) return;
    }
    // Do not hold the callback lock across a managed call.
    if (sdk::isSaveDataManagerBusy()) return;
    std::lock_guard lock(callbackMutex_);
    if (isSaveWriteInProgress() && !staleSaveWarned_ && GetTickCount64() - saveWriteStartMs_ > 30000) {
        staleSaveWarned_ = true;
        logLine("event=dd2_save_counter_stale");
    }
}

void Dd2SaveGate::postSave(void**, REFrameworkTypeDefinitionHandle, unsigned long long) noexcept {
    try {
        std::lock_guard lock(callbackMutex_);
        auto* gate = active_;
        if (!gate || !gate->saveWriteInProgress_) return;
        if (gate->saveWriteInProgress_ == 1 && gate->saveBegan_) {
            gate->saveBegan_ = false;
            if (gate->runtime_) gate->runtime_->onSaveEnd();
        }
        --gate->saveWriteInProgress_;
    } catch (...) {
        logLine("error=dd2_post_save");
    }
}

void Dd2SaveGate::install() {
    const auto* functions = reframework::API::get()->sdk()->functions;
    if (!functions || !functions->add_hook || !functions->remove_hook) {
        logLine("error=dd2_hook_api_unavailable");
        return;
    }
    {
        std::lock_guard lock(callbackMutex_);
        if (active_) return;
        active_ = this;
    }
    for (auto& hook : hooks_) {
        try {
            hook.method = sdk::findMethod(hook.owner, hook.signature, hook.result);
            if (hook.method) hook.hookId = functions->add_hook(hook.method, hook.pre, hook.post, false);
            logLine(std::format("event=dd2_hook method={}::{} matched={} installed={} id={}",
                                hook.owner, hook.signature, hook.method != nullptr, hook.hookId != 0, hook.hookId));
        } catch (...) {
            logLine("error=dd2_hook_install");
            logLine(hook.signature);
        }
    }
    // Possession is independent. Every save and Rift boundary is mandatory.
    hooksArmed_ = std::ranges::all_of(hooks_, [](const Hook& hook) {
        return hook.pre == pre<Action::Plague> || hook.hookId != 0;
    });
}

bool Dd2SaveGate::recoverFault(const std::filesystem::path& marker, uint64_t verifiedSaveCount) {
    std::lock_guard lock(callbackMutex_);
    if (!hooksArmed_ || runtime_ || refreshingParty_ || isSaveWriteInProgress() ||
        observed() != verifiedSaveCount) return false;

    // Check the original wide path before passing the marker to the shared guard.
    const auto attrs = GetFileAttributesW(marker.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        if (GetLastError() != ERROR_FILE_NOT_FOUND) return false;
    } else if (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) {
        return false;
    }
    const auto u8 = marker.u8string();
    const std::string markerUtf8(reinterpret_cast<const char*>(u8.data()), u8.size());
    if (!PreSaveSanitizer::clearDirtyMarkerAfterBackupVerify(markerUtf8)) return false;
    saveMode_ = SaveMode::VanillaSinglePlayer;
    saveSanitized_ = false;
    riftUploadsBlocked_ = false;
    return true;
}

bool Dd2SaveGate::beginPartyRefresh() {
    std::lock_guard lock(callbackMutex_);
    if (isSaveWriteInProgress() || runtime_ || refreshingParty_) return false;
    // Block requests and uploads until the runner and initial roster are ready.
    refreshingParty_ = true;
    return true;
}

bool Dd2SaveGate::setRuntime(Dd2CoopRuntime* runtime, bool terminating) {
    std::lock_guard lock(callbackMutex_);
    // Pair an in-flight save with the same runner even if it began during a busy query.
    if (!terminating && isSaveWriteInProgress()) return false;
    refreshingParty_ = false;
    runtime_ = runtime;
    saveBegan_ = false;
    return true;
}

void Dd2SaveGate::uninstall() noexcept {
    try {
        std::vector<REFrameworkManagedObjectHandle> pending;
        {
            std::lock_guard lock(callbackMutex_);
            active_ = nullptr;
            runtime_ = nullptr;
            hooksArmed_ = false;
            pending.swap(pendingOnlineErrors_);
        }
        for (auto handle : pending) releaseOnlineError(handle);
        // remove_hook can wait for pre/post callbacks. Never hold callbackMutex_ here.
        const auto* functions = reframework::API::get()->sdk()->functions;
        if (!functions || !functions->remove_hook) return;
        for (auto& hook : hooks_) {
            if (!hook.hookId) continue;
            try {
                functions->remove_hook(hook.method, hook.hookId);
                hook.hookId = 0;
            } catch (...) {
                logLine("error=dd2_hook_remove");
                logLine(hook.signature);
            }
        }
    } catch (...) {
        logLine("error=dd2_hooks_shutdown");
    }
}

bool Dd2SaveGate::setSaveMode(SaveMode mode) {
    if (!hooksArmed_) return false;
    std::lock_guard lock(callbackMutex_);
    saveMode_ = mode;
    saveSanitized_ = mode == SaveMode::CoopIndividualSanitized;
    return true;
}

bool Dd2SaveGate::setRiftUploadsBlocked(bool blocked) {
    if (!hooksArmed_) return false;
    riftUploadsBlocked_ = blocked;
    if (blocked && sdk::onUpdate()) {
        const auto method = sdk::findMethod("app.NetworkManager", "get_OnlinePlay()", "System.Boolean");
        const auto manager = sdk::getManagedSingleton("app.NetworkManager");
        if (sdk::read<uint8_t>(method, manager).value_or(0)) {
            const auto offline = sdk::findMethod("app.NetworkManager",
                "requestOfflinePlay(System.Action,System.Action`1<app.network.NetworkError.ErrorCause>)", "System.Void");
            void* args[]{nullptr, nullptr};
            reframework::InvokeRet ignored{};
            const bool ok = sdk::invokeMethod(offline, manager, ignored, args);
            logLine(std::format("event=dd2_requested_offline_play ok={}", ok));
            if (!ok) return false;
        }
    }
    return true;
}

bool Dd2SaveGate::testGates(bool coop) const noexcept {
    // A status check must not generate synthetic saves or inflate the block counters.
    return hooksArmed_ && std::ranges::all_of(hooks_, [](const Hook& h) { return h.method && h.hookId; }) &&
        riftUploadsBlocked_ == coop && saveSanitized_ == coop &&
        saveMode_ == (coop ? SaveMode::CoopIndividualSanitized : SaveMode::VanillaSinglePlayer);
}

} // namespace ddcoop::dd2
