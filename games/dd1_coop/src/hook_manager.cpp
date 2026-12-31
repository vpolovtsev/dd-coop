#include "hook_manager.hpp"
#include <MinHook.h>

namespace dd1 {
bool HookManager::initialize() noexcept {
    if (!owned_) owned_ = MH_Initialize() == MH_OK;
    return owned_;
}

bool HookManager::install(void* target, void* detour, void** original) noexcept {
    if (!owned_ || !target || !detour || !original) return false;
    if (MH_CreateHook(target, detour, original) != MH_OK) return false;
    if (MH_EnableHook(target) == MH_OK) return true;
    MH_RemoveHook(target);
    *original = nullptr;
    return false;
}

bool HookManager::shutdownHooks() noexcept {
    if (!owned_) return true;
    // MH_Uninitialize disables all owned hooks before releasing trampolines.
    // Phase 1A installs none, so there are no in-flight detours to drain.
    if (MH_Uninitialize() != MH_OK) return false;
    owned_ = false;
    return true;
}
} // namespace dd1
