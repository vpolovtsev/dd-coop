#include "dd1_adapter.hpp"
#include "dd1_crash.hpp"
#include "dd1_hooks.hpp"
#include "dd1_overlay.hpp"
#include "dd1_runtime.hpp"
#include "dinput_inject.hpp"
#include "monitor.hpp"

#include <unknwn.h>
#include <bit>
#include <filesystem>
#include <string>

namespace {
HMODULE self{};
HANDLE stopEvent{};
constinit dd1::HookManager hooks;
using CreateInput = HRESULT (WINAPI*)(HINSTANCE, DWORD, REFIID, void**, IUnknown*);

struct InputLogger {
    explicit InputLogger(const dd1::Log& log) noexcept { dd1::dinput_inject::setLogger(&log); }
    ~InputLogger() { dd1::dinput_inject::setLogger(nullptr); }
};

CreateInput loadSystemInput() noexcept {
    wchar_t library[MAX_PATH]{};
    const UINT length = GetSystemDirectoryW(library, MAX_PATH);
    if (!length || length >= MAX_PATH || wcscat_s(library, L"\\dinput8.dll")) return nullptr;
    const auto system = LoadLibraryW(library);
    if (!system || system == self) return nullptr;
    // Retain the system DLL for the lifetime of all returned COM objects.
    return std::bit_cast<CreateInput>(GetProcAddress(system, "DirectInput8Create"));
}

DWORD monitor(dd1::Dd1CoopAdapter& adapter, dd1::Dd1CoopRuntime& runtime,
              const dd1::Log& log, const wchar_t* trigger) noexcept {
    constexpr DWORD keyIntervalMs = 50;
    constexpr DWORD sampleIntervalMs = 750;
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    bool phase2Attempted = false;
    dd1::Dd1Overlay overlay;
    ULONGLONG nextSample{};
    bool wasDown = false;
    DWORD wait = WaitForSingleObject(stopEvent, 0);
    while (wait == WAIT_TIMEOUT) {
        const bool down = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
        const bool pressed = down && !wasDown;
        wasDown = down;
        const auto now = GetTickCount64();
        const bool cmdDump = runtime.pollHarness();
        overlay.update(runtime, dd1::dd1_hooks::hooksArmed() && !runtime.testHarnessMode());
        if (now >= nextSample) {
            const bool requested = dd1::consumeDumpTrigger(trigger);
            if (requested) log.write("event=file_snapshot");
            adapter.sampleManagers(pressed || requested || cmdDump);
            if (!phase2Attempted && adapter.managersReady()) {
                phase2Attempted = true;
                log.write("event=dd1_managers_ready");
                if (!dd1::dd1_hooks::installPhase2Hooks(hooks, base, log, runtime))
                    log.write("Read-only monitor. Zero gameplay hooks installed");
            }
            if (dd1::dd1_hooks::hooksArmed() && !dd1::dd1_hooks::steamHookArmed())
                dd1::dd1_hooks::tryInstallSteamCallbackHook(hooks, log);
            nextSample = now + sampleIntervalMs;
        } else if (pressed || cmdDump) {
            adapter.sampleManagers(true);
        }
        wait = WaitForSingleObject(stopEvent, keyIntervalMs);
    }
    if (wait == WAIT_OBJECT_0) return 0;
    log.write("WARN monitor wait failed (%lu). Stopping", GetLastError());
    return 1;
}

DWORD runProbe() noexcept {
    try {
        if (WaitForSingleObject(stopEvent, 0) != WAIT_TIMEOUT) return 0;
        std::wstring path(32768, L'\0');
        const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (!length || length >= path.size()) return 1;
        path.resize(length);
        const auto logPath = std::filesystem::path(path).replace_filename(L"dd1_coop.log");
        const auto trigger = std::filesystem::path(path).replace_filename(L"dd1_coop_dump.trigger");
        dd1::Log log(logPath.c_str());
        const InputLogger inputLogger(log);
        dd1::Dd1CoopAdapter adapter(path.c_str(), log);
        if (!adapter.isBuildVerified()) return 1;
        dd1::installCrashDiagnostics(logPath.parent_path());
        if (WaitForSingleObject(stopEvent, 0) != WAIT_TIMEOUT) return 0;
        if (!adapter.startProbe()) return 1;

        if (WaitForSingleObject(stopEvent, 0) != WAIT_TIMEOUT) return 0;
        dd1::Dd1CoopRuntime runtime(adapter, log, logPath.parent_path());
        log.write("Deferring Phase 2A hooks until sPlayerManager and sSave resolve");
        const auto result = monitor(adapter, runtime, log, trigger.c_str());
        if (!dd1::dd1_hooks::disableAndDrain() || !hooks.shutdownHooks()) {
            log.write("WARN hook shutdown failed. Retaining pass-through trampolines");
            return 1;
        }
        return result;
    } catch (...) {
        OutputDebugStringA("dd1_coop: initialization failed. Forwarding only\n");
    }
    return 1;
}

DWORD WINAPI initialize(void* retained) noexcept {
    const DWORD result = runProbe();
    // Any installed detours have a separate process-lifetime pin.
    FreeLibraryAndExitThread(static_cast<HMODULE>(retained), result);
}
} // namespace

void dd1::requestMonitorStop() noexcept {
    if (stopEvent) SetEvent(stopEvent);
}

extern "C" HRESULT WINAPI ProxyDirectInput8Create(HINSTANCE instance, DWORD version,
                                                  REFIID iid, void** out, IUnknown* outer) {
    static const auto create = loadSystemInput();
    if (!create) return E_FAIL;
    const HRESULT hr = create(instance, version, iid, out, outer);
    if (SUCCEEDED(hr) && out) *out = dd1::dinput_inject::wrapDirectInput8A(*out, iid);
    return hr;
}

BOOL WINAPI DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        self = module;
        stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        // Take the reference before scheduling the worker so an immediate
        // FreeLibrary cannot unmap its entry point before the thread starts.
        HMODULE retained{};
        if (stopEvent && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                             reinterpret_cast<LPCWSTR>(&self), &retained)) {
            if (HANDLE worker = CreateThread(nullptr, 0, initialize, retained, 0, nullptr)) {
                CloseHandle(worker);
            } else {
                // FreeLibrary is unsafe here. Leave the forwarding DLL resident.
                OutputDebugStringA("dd1_coop: cannot start monitor. Forwarding only\n");
            }
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        dd1::requestMonitorStop();
        // On process exit the OS reclaims handles. Dynamic unload can only
        // happen after the worker has released its reference.
        if (!reserved && stopEvent) CloseHandle(stopEvent);
    }
    return TRUE;
}
