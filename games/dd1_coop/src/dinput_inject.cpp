#include "dinput_inject.hpp"
#include "dd1_probe.hpp"

#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <mutex>
#include <new>

namespace dd1::dinput_inject {
namespace {
static_assert(sizeof(void*) == 4 && sizeof(DIDEVICEOBJECTDATA) == 20);

std::mutex inputMutex;
const Log* logger{};
std::atomic<bool> enabled{}, sKeyboardSeen_{};
std::array<ULONGLONG, 238> releaseMs{};
std::array<bool, 256> mtHeld{};
ULONGLONG lastInjectMs{};
bool injectionLogged{};

// The game may create its keyboard before the monitor opens the log.
struct Observation {
    const char* message;
    bool seen{}, logged{};

    void flush() noexcept {
        if (logger && seen && !logged) {
            logger->write("%s", message);
            logged = true;
        }
    }
    void observe() noexcept {
        seen = true;
        flush();
    }
};
Observation created{"event=dd1_dinput_keyboard_created"};
Observation stateRead{"event=dd1_dinput_read mode=state"};
Observation dataRead{"event=dd1_dinput_read mode=data"};
Observation mtActive{"event=dd1_skeyboard_active"};
Observation focusForced{"event=dd1_sapp_focus_forced prev=0"};

// Keep all 256 possible rising edges in 32 stack bytes, even for large chords.
using RisingKeys = std::array<std::uint8_t, 32>;

// The caller holds inputMutex. Keep SEH separate from the lock guard and
// commit the new held state only after all game memory accesses succeed.
unsigned mergeMtKeys(std::uint8_t* kb, ULONGLONG now, RisingKeys& risingKeys) noexcept {
    __try {
        std::array<bool, 256> mtDesired{};
        unsigned risingCount = 0;
        for (unsigned dik = 1; dik < releaseMs.size(); ++dik) {
            if (now >= releaseMs[dik]) continue;
            const auto mapped = kb[0x20 + dik];
            const unsigned mtKey = mapped ? mapped : dik;
            mtDesired[mtKey] = true;
            if (!injectionLogged && logger) {
                logger->write("event=dd1_skeyboard_inject dik=%u mtKey=%u fallback=%d",
                              dik, mtKey, mapped == 0);
                injectionLogged = true;
            }
        }
        for (unsigned key = 0; key < mtDesired.size(); ++key) {
            const unsigned index = key / 8;
            const auto mask = static_cast<std::uint8_t>(1u << (key % 8));
            if (mtDesired[key]) {
                kb[keyboardCurrOffset + index] |= mask;
                if (!mtHeld[key]) {
                    kb[0x160 + index] |= mask; // trg
                    kb[0x1A0 + index] |= mask; // chg
                    risingKeys[index] |= mask;
                    ++risingCount;
                }
            } else if (mtHeld[key]) {
                kb[0x140 + index] |= mask; // prev
                kb[0x180 + index] |= mask; // rel
                kb[0x1A0 + index] |= mask; // chg
            }
        }
        mtHeld = mtDesired;
        return risingCount;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

#ifndef DD1_SIG_TEST
static_assert(imageBase + sAppSlotRva == 0x018D0F50);

bool forceSAppFocus() noexcept {
    __try {
        const auto sApp = *reinterpret_cast<const std::uintptr_t*>(imageBase + sAppSlotRva);
        if (!sApp || *reinterpret_cast<const std::uint8_t*>(sApp + sAppActiveOffset) != 0) return false;
        *reinterpret_cast<std::uint8_t*>(sApp + sAppActiveOffset) = 1;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void notifyKey(std::uint32_t mtKey) noexcept {
    __try {
        const auto input = *reinterpret_cast<const std::uintptr_t*>(imageBase + sInputSlotRva);
        if (!input) return;
        using NotifyKey = void (__thiscall*)(void*, std::uint32_t);
        reinterpret_cast<NotifyKey>(imageBase + notifyKeyRva)(reinterpret_cast<void*>(input), mtKey);
        *reinterpret_cast<std::uint32_t*>(input + 4) = 2;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
}
#endif

// Keep transitions ordered by deadline so a long hold cannot delay another
// key's press. Allocation and COM calls stay outside the input lock.
struct Transition {
    ULONGLONG due;
    DWORD dik, data;
};
std::array<Transition, 512> pending{};
size_t count{};
DWORD sequence{};

void insert(Transition event) noexcept {
    size_t i = count++;
    while (i && pending[i - 1].due > event.due) {
        pending[i] = pending[i - 1];
        --i;
    }
    pending[i] = event;
}

void eraseAt(size_t index) noexcept {
    --count;
    for (size_t i = index; i < count; ++i) pending[i] = pending[i + 1];
}

// A state-only consumer never drains the buffer. Retire an unread pair
// together, keeping every release whose press was already delivered.
bool retirePair(ULONGLONG now) noexcept {
    for (size_t i = 0; i < count; ++i) {
        if (!pending[i].data) continue;
        for (size_t j = i + 1; j < count && pending[j].due <= now; ++j) {
            if (pending[j].dik != pending[i].dik) continue;
            eraseAt(j);
            eraseAt(i);
            return true;
        }
    }
    return false;
}

class Keyboard final : public IDirectInputDevice8A {
public:
    explicit Keyboard(IDirectInputDevice8A* real) noexcept : real_(real) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (iid != IID_IUnknown && iid != IID_IDirectInputDevice8A) return real_->QueryInterface(iid, out);
        if (!out) return E_POINTER;
        *out = static_cast<IDirectInputDevice8A*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return real_->AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG refs = real_->Release();
        if (!refs) delete this;
        return refs;
    }
    HRESULT STDMETHODCALLTYPE GetCapabilities(LPDIDEVCAPS caps) override {
        return real_->GetCapabilities(caps);
    }
    HRESULT STDMETHODCALLTYPE EnumObjects(LPDIENUMDEVICEOBJECTSCALLBACKA cb, LPVOID ctx, DWORD flags) override {
        return real_->EnumObjects(cb, ctx, flags);
    }
    HRESULT STDMETHODCALLTYPE GetProperty(REFGUID id, LPDIPROPHEADER prop) override {
        return real_->GetProperty(id, prop);
    }
    HRESULT STDMETHODCALLTYPE SetProperty(REFGUID id, LPCDIPROPHEADER prop) override {
        return real_->SetProperty(id, prop);
    }
    HRESULT STDMETHODCALLTYPE Acquire() override { return real_->Acquire(); }
    HRESULT STDMETHODCALLTYPE Unacquire() override { return real_->Unacquire(); }
    HRESULT STDMETHODCALLTYPE GetDeviceState(DWORD bytes, LPVOID data) override {
        const HRESULT hr = real_->GetDeviceState(bytes, data);
        std::lock_guard lock(inputMutex);
        stateRead.observe();
        if (SUCCEEDED(hr) && bytes == 256 && data && enabled) {
            const auto now = GetTickCount64();
            for (size_t dik = 1; dik < releaseMs.size(); ++dik) {
                if (now < releaseMs[dik]) static_cast<std::uint8_t*>(data)[dik] |= 0x80;
            }
        }
        return hr;
    }
    HRESULT STDMETHODCALLTYPE GetDeviceData(DWORD bytes, LPDIDEVICEOBJECTDATA data,
                                            LPDWORD inOut, DWORD flags) override {
        const DWORD capacity = inOut ? *inOut : 0;
        const HRESULT hr = real_->GetDeviceData(bytes, data, inOut, flags);
        std::lock_guard lock(inputMutex);
        dataRead.observe();
        if (SUCCEEDED(hr) && bytes == sizeof(DIDEVICEOBJECTDATA) && inOut && data && enabled) {
            const auto now = GetTickCount64();
            DWORD delivered = 0;
            while (*inOut < capacity && delivered < count && pending[delivered].due <= now) {
                const auto& event = pending[delivered];
                data[*inOut] = {event.dik, event.data, static_cast<DWORD>(event.due),
                                sequence + delivered, 0};
                ++*inOut;
                ++delivered;
            }
            if (delivered && !(flags & DIGDD_PEEK)) {
                sequence += delivered;
                count -= delivered;
                for (size_t i = 0; i < count; ++i) pending[i] = pending[i + delivered];
            }
        }
        return hr;
    }
    HRESULT STDMETHODCALLTYPE SetDataFormat(LPCDIDATAFORMAT format) override {
        return real_->SetDataFormat(format);
    }
    HRESULT STDMETHODCALLTYPE SetEventNotification(HANDLE event) override {
        return real_->SetEventNotification(event);
    }
    HRESULT STDMETHODCALLTYPE SetCooperativeLevel(HWND window, DWORD flags) override {
        return real_->SetCooperativeLevel(window, flags);
    }
    HRESULT STDMETHODCALLTYPE GetObjectInfo(LPDIDEVICEOBJECTINSTANCEA info, DWORD id, DWORD how) override {
        return real_->GetObjectInfo(info, id, how);
    }
    HRESULT STDMETHODCALLTYPE GetDeviceInfo(LPDIDEVICEINSTANCEA info) override {
        return real_->GetDeviceInfo(info);
    }
    HRESULT STDMETHODCALLTYPE RunControlPanel(HWND window, DWORD flags) override {
        return real_->RunControlPanel(window, flags);
    }
    HRESULT STDMETHODCALLTYPE Initialize(HINSTANCE instance, DWORD version, REFGUID id) override {
        return real_->Initialize(instance, version, id);
    }
    HRESULT STDMETHODCALLTYPE CreateEffect(REFGUID id, LPCDIEFFECT effect, LPDIRECTINPUTEFFECT* out,
                                           LPUNKNOWN outer) override {
        return real_->CreateEffect(id, effect, out, outer);
    }
    HRESULT STDMETHODCALLTYPE EnumEffects(LPDIENUMEFFECTSCALLBACKA cb, LPVOID ctx, DWORD flags) override {
        return real_->EnumEffects(cb, ctx, flags);
    }
    HRESULT STDMETHODCALLTYPE GetEffectInfo(LPDIEFFECTINFOA info, REFGUID id) override {
        return real_->GetEffectInfo(info, id);
    }
    HRESULT STDMETHODCALLTYPE GetForceFeedbackState(LPDWORD state) override {
        return real_->GetForceFeedbackState(state);
    }
    HRESULT STDMETHODCALLTYPE SendForceFeedbackCommand(DWORD flags) override {
        return real_->SendForceFeedbackCommand(flags);
    }
    HRESULT STDMETHODCALLTYPE EnumCreatedEffectObjects(LPDIENUMCREATEDEFFECTOBJECTSCALLBACK cb,
                                                       LPVOID ctx, DWORD flags) override {
        return real_->EnumCreatedEffectObjects(cb, ctx, flags);
    }
    HRESULT STDMETHODCALLTYPE Escape(LPDIEFFESCAPE escape) override { return real_->Escape(escape); }
    HRESULT STDMETHODCALLTYPE Poll() override { return real_->Poll(); }
    HRESULT STDMETHODCALLTYPE SendDeviceData(DWORD bytes, LPCDIDEVICEOBJECTDATA data,
                                             LPDWORD inOut, DWORD flags) override {
        return real_->SendDeviceData(bytes, data, inOut, flags);
    }
    HRESULT STDMETHODCALLTYPE EnumEffectsInFile(LPCSTR path, LPDIENUMEFFECTSINFILECALLBACK cb,
                                                LPVOID ctx, DWORD flags) override {
        return real_->EnumEffectsInFile(path, cb, ctx, flags);
    }
    HRESULT STDMETHODCALLTYPE WriteEffectToFile(LPCSTR path, DWORD n, LPDIFILEEFFECT effects,
                                                DWORD flags) override {
        return real_->WriteEffectToFile(path, n, effects, flags);
    }
    HRESULT STDMETHODCALLTYPE BuildActionMap(LPDIACTIONFORMATA format, LPCSTR user, DWORD flags) override {
        return real_->BuildActionMap(format, user, flags);
    }
    HRESULT STDMETHODCALLTYPE SetActionMap(LPDIACTIONFORMATA format, LPCSTR user, DWORD flags) override {
        return real_->SetActionMap(format, user, flags);
    }
    HRESULT STDMETHODCALLTYPE GetImageInfo(LPDIDEVICEIMAGEINFOHEADERA info) override {
        return real_->GetImageInfo(info);
    }

private:
    IDirectInputDevice8A* real_;
};

class Input final : public IDirectInput8A {
public:
    explicit Input(IDirectInput8A* real) noexcept : real_(real) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (iid != IID_IUnknown && iid != IID_IDirectInput8A) return real_->QueryInterface(iid, out);
        if (!out) return E_POINTER;
        *out = static_cast<IDirectInput8A*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return real_->AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG refs = real_->Release();
        if (!refs) delete this;
        return refs;
    }
    HRESULT STDMETHODCALLTYPE CreateDevice(REFGUID id, LPDIRECTINPUTDEVICE8A* out, LPUNKNOWN outer) override {
        const HRESULT hr = real_->CreateDevice(id, out, outer);
        if (SUCCEEDED(hr) && id == GUID_SysKeyboard && out && *out) {
            if (auto* keyboard = new (std::nothrow) Keyboard(*out)) *out = keyboard;
            std::lock_guard lock(inputMutex);
            created.observe();
        }
        return hr;
    }
    HRESULT STDMETHODCALLTYPE EnumDevices(DWORD type, LPDIENUMDEVICESCALLBACKA cb, LPVOID ctx,
                                          DWORD flags) override {
        return real_->EnumDevices(type, cb, ctx, flags);
    }
    HRESULT STDMETHODCALLTYPE GetDeviceStatus(REFGUID id) override { return real_->GetDeviceStatus(id); }
    HRESULT STDMETHODCALLTYPE RunControlPanel(HWND window, DWORD flags) override {
        return real_->RunControlPanel(window, flags);
    }
    HRESULT STDMETHODCALLTYPE Initialize(HINSTANCE instance, DWORD version) override {
        return real_->Initialize(instance, version);
    }
    HRESULT STDMETHODCALLTYPE FindDevice(REFGUID type, LPCSTR name, LPGUID id) override {
        return real_->FindDevice(type, name, id);
    }
    HRESULT STDMETHODCALLTYPE EnumDevicesBySemantics(LPCSTR user, LPDIACTIONFORMATA format,
                                                     LPDIENUMDEVICESBYSEMANTICSCBA cb, LPVOID ctx,
                                                     DWORD flags) override {
        return real_->EnumDevicesBySemantics(user, format, cb, ctx, flags);
    }
    HRESULT STDMETHODCALLTYPE ConfigureDevices(LPDICONFIGUREDEVICESCALLBACK cb,
                                               LPDICONFIGUREDEVICESPARAMSA params,
                                               DWORD flags, LPVOID ctx) override {
        return real_->ConfigureDevices(cb, params, flags, ctx);
    }

private:
    IDirectInput8A* real_;
};
} // namespace

void setHarnessEnabled(bool active) noexcept {
    std::lock_guard lock(inputMutex);
    if (enabled && !active) {
        releaseMs.fill(0);
        mtHeld.fill(false);
        lastInjectMs = 0;
        count = 0;
    }
    enabled = active;
}

void setLogger(const Log* log) noexcept {
    std::lock_guard lock(inputMutex);
    logger = log;
    created.flush();
    stateRead.flush();
    dataRead.flush();
    mtActive.flush();
    focusForced.flush();
}

bool sKeyboardSeen() noexcept { return sKeyboardSeen_; }

bool hasActiveInjection() noexcept {
    std::lock_guard lock(inputMutex);
    if (!enabled) return false;
    const auto now = GetTickCount64();
    if (lastInjectMs != 0 && now - lastInjectMs < 2000) return true;
    for (const auto deadline : releaseMs) if (now < deadline) return true;
    for (const bool held : mtHeld) if (held) return true;
    return false;
}

bool sAppActive() noexcept {
#ifdef DD1_SIG_TEST
    return false;
#else
    __try {
        const auto sApp = *reinterpret_cast<const std::uintptr_t*>(imageBase + sAppSlotRva);
        return sApp != 0 && *reinterpret_cast<const std::uint8_t*>(sApp + sAppActiveOffset) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
#endif
}

void applyToMtKeyboard(void* sKeyboard) noexcept {
    if (!sKeyboard) return;
    if (!sKeyboardSeen_) {
        std::lock_guard lock(inputMutex);
        mtActive.observe();
        sKeyboardSeen_ = true;
    }
    if (!enabled) return;

#ifndef DD1_SIG_TEST
    // sPad tests focus even on frames without a new key press.
    if (hasActiveInjection() && forceSAppFocus()) {
        std::lock_guard lock(inputMutex);
        focusForced.observe();
    }
#endif

    const auto now = GetTickCount64();
    RisingKeys risingKeys{};
    {
        std::lock_guard lock(inputMutex);
        if (!enabled || !mergeMtKeys(static_cast<std::uint8_t*>(sKeyboard), now, risingKeys)) return;
    }
#ifndef DD1_SIG_TEST
    // Game callbacks can reenter input handling. Never hold inputMutex here.
    for (unsigned i = 0; i < risingKeys.size(); ++i) {
        unsigned bits = risingKeys[i];
        while (bits) {
            notifyKey(i * 8 + std::countr_zero(bits));
            bits &= bits - 1;
        }
    }
#endif
}

bool injectKey(std::uint8_t dik, std::uint32_t durationMs) noexcept {
    std::lock_guard lock(inputMutex);
    if (!enabled || !dik || dik >= releaseMs.size()) return false;
    const auto now = GetTickCount64();
    const auto end = now + std::clamp(durationMs, 50u, 500u);
    if (now < releaseMs[dik]) {
        // Overlapping holds share one down edge and the later release.
        if (end <= releaseMs[dik]) {
            lastInjectMs = now;
            return true;
        }
        size_t i = 0;
        while (i < count && (pending[i].dik != dik || pending[i].due != releaseMs[dik])) ++i;
        if (i == count) return false;
        eraseAt(i);
    } else {
        if (count + 2 > pending.size() && !retirePair(now)) return false;
        insert({now, dik, 0x80});
    }
    releaseMs[dik] = end;
    insert({end, dik, 0});
    lastInjectMs = now;
    return true;
}

bool keyboardSeen() noexcept {
    std::lock_guard lock(inputMutex);
    return created.seen;
}

void* wrapDirectInput8A(void* realObj, REFIID iid) noexcept {
    if (!realObj || iid != IID_IDirectInput8A) return realObj;
    // COM objects can outlive the probe worker, even on an unverified host.
    HMODULE pinned{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&inputMutex), &pinned)) return realObj;
    auto* input = new (std::nothrow) Input(static_cast<IDirectInput8A*>(realObj));
    return input ? static_cast<IDirectInput8A*>(input) : realObj;
}
} // namespace dd1::dinput_inject
