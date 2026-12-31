#pragma once

namespace dd1 {
// Process lifetime. Only the monitor worker touches MinHook. Keep the destructor
// trivial because static destruction runs under the loader lock.
class HookManager final {
public:
    HookManager() = default;
    HookManager(const HookManager&) = delete;
    HookManager& operator=(const HookManager&) = delete;
    bool initialize() noexcept;
    bool install(void* target, void* detour, void** original) noexcept;
    bool shutdownHooks() noexcept;
private:
    bool owned_{};
};
} // namespace dd1
