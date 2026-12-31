#include "dd1_adapter.hpp"
#include "dd1_hooks.hpp"
#include "dd1_runtime.hpp"
#include "dinput_inject.hpp"
#include "ddcoop/save_guard.hpp"
#include "monitor.hpp"
#include "mock_steam.hpp"

#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <thread>
#include <vector>
#include <windows.h>
#include <unknwn.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>

namespace dd1 {
std::unique_ptr<ddcoop::platform::SteamLegacyLobby> Dd1CoopRuntime::makeSteamLobby() {
    CHECK(dd1_hooks::gameThreadActive());
    return std::make_unique<ddcoop::platform::SteamLegacyLobby>(mock::steam.module());
}

struct AdapterFixture {
    static_assert(Dd1CoopAdapter::Rentals::value_type{}.size() == 0x1550);

    static void ageMovement(Dd1CoopAdapter& adapter) {
        adapter.movement_[0].timeMs = GetTickCount64() - 100;
    }

    // Simulate a full-prefix edit independently of the allowlisted DD1P slice.
    static void markRecordEdited(Dd1CoopAdapter& adapter, unsigned slot) {
        adapter.slotMutatedByCoop_[slot] = true;
    }

    static bool edited(const Dd1CoopAdapter& adapter, unsigned slot) {
        return adapter.slotMutatedByCoop_[slot];
    }

    static const ddcoop::CharacterProfileMsg& firstProfile(const Dd1CoopAdapter& adapter) {
        return adapter.puppets_[0].profile;
    }

    static bool climbing(const Dd1CoopAdapter& adapter, ddcoop::NetId target) {
        return adapter.puppets_[0].climbing && adapter.puppets_[0].climbTarget == target;
    }

    static bool extraClimbing(const Dd1CoopAdapter& adapter) {
        const auto& x = adapter.puppets_[2];
        return x.climbing && x.climbOffset.y == -2.f && x.state.hp == 70.f &&
               x.state.velocity.x == 8.f && x.state.rotation.y == 1.f && x.state.activeActionId == 45 &&
               x.profile.appearanceBlob.size() == 48;
    }

    static bool hasHp(const Dd1CoopAdapter& adapter, ddcoop::NetId target, float hp) {
        const auto it = adapter.mirroredEnemies_.find(target);
        return it != adapter.mirroredEnemies_.end() && it->second.hp == hp;
    }

    static std::uintptr_t boundEnemyActor(const Dd1CoopAdapter& adapter, ddcoop::NetId target) {
        const auto it = adapter.boundEnemies_.find(target);
        return it == adapter.boundEnemies_.end() ? 0u : it->second.actor;
    }

    static size_t enemyInterpCount(const Dd1CoopAdapter& adapter) {
        return adapter.enemyInterp_.size();
    }

    static size_t boundEnemyCount(const Dd1CoopAdapter& adapter) {
        return adapter.boundEnemies_.size();
    }

    static size_t reverseEnemyCount(const Dd1CoopAdapter& adapter) {
        return adapter.actorToEnemyNetId_.size();
    }

    static void resetEnemyCombat(Dd1CoopAdapter& adapter) {
        adapter.resetCombat();
    }

    static bool hostObservedEnemy(const Dd1CoopAdapter& adapter) {
        return adapter.prevHostEnemies_[0].actor != 0;
    }

    static bool combatReset(const Dd1CoopAdapter& adapter) {
        return !adapter.lastPlayerPos_;
    }

    static bool hasLoot(const Dd1CoopAdapter& adapter, ddcoop::EventId id) {
        return adapter.lootJournal_.size() == 1 && adapter.lootJournal_.front().eventId == id;
    }

    static bool discardedWrite(const Dd1CoopAdapter& adapter) {
        return !adapter.swapped_ && !adapter.canonicalValid_ && !adapter.capturedSys_ &&
               !adapter.capturedPlayerActor_ && adapter.live_ == Dd1CoopAdapter::Rentals{};
    }
};
} // namespace dd1

namespace {
bool parserTests() {
    using dd1::uniqueOffset;
    constexpr std::uint8_t bytes[]{0xaa, 0xaa, 0xaa, 0x12, 0xfe};
    for (const auto bad : {"", " ", "??", "?A", "aa?", "a", "-1", "GG", "AAZZ",
                           "AA AA", "AA ??", "AA AA AA 12 FE 00", "12 00"}) {
        if (uniqueOffset(bytes, bad)) return false;
    }
    const dd1::Signature truncated{"test", true, dd1::textRva, 2, 0, 0, 0, "AA AA AA"};
    return !uniqueOffset({}, "AA") && uniqueOffset(bytes, "AA AA aa") == 0u &&
           uniqueOffset(bytes, " ??\t12 fE ") == 2u && uniqueOffset(bytes, "FE") == 4u &&
           !dd1::resolve(bytes, 0x400000, truncated);
}

bool exportTest(const std::filesystem::path& proxy) {
    // Inspect the mapped export directory without invoking the DLL's entry point.
    const auto dll = LoadLibraryExW(proxy.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
    if (!dll) return false;
    const auto base = reinterpret_cast<const std::uint8_t*>(dll);
    const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    const auto dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    const auto exports = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + dir.VirtualAddress);
    const bool ok = nt->FileHeader.Machine == IMAGE_FILE_MACHINE_I386 && dir.VirtualAddress &&
        exports->NumberOfFunctions == 1 && exports->NumberOfNames == 1 &&
        GetProcAddress(dll, "DirectInput8Create") != nullptr;
    FreeLibrary(dll);
    return ok;
}

// Use a private allocation as the image. Its synthetic vtables contain only
// numeric addresses. Nothing in the fixture is executable.
bool candidateTest(const std::filesystem::path& proxy) {
    using Word = std::uintptr_t;
    wchar_t path[MAX_PATH]{};
    if (!GetTempFileNameW(proxy.parent_path().c_str(), L"d1c", 0, path)) return false;
    auto* image = static_cast<Word*>(
        VirtualAlloc(nullptr, 0x01500000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!image) {
        DeleteFileW(path);
        return false;
    }
    const auto base = reinterpret_cast<Word>(image);
    const auto at = [&](Word rva) -> Word& { return image[rva / sizeof(Word)]; };
    const auto instance = [&](Word rva, Word table) {
        at(rva) = base + table;
        at(table) = base + dd1::textRva;
        return base + rva;
    };
    bool ok{};
    {
        dd1::Log log(path);
        dd1::CandidateLayout layout;
        constexpr Word unmapped = 0x1000; // Below the minimum user-mode address.
        ok = !layout.pollWorld(0) && !layout.pollWorld(base) && !dd1::consumeDumpTrigger(path);
        layout.dump(log, 0);
        at(0x014FA4EC) = instance(0x2000, 0x0115F8B8);
        auto& player = at(0x2000 + 0x99C);
        ok = ok && !layout.pollWorld(base);
        player = unmapped;
        at(0x014FA4BC) = unmapped;
        layout.dump(log, base);
        ok = ok && !layout.pollWorld(base);
        player = instance(0x4000, 0x011E8468); // Wrong actor type.
        ok = ok && !layout.pollWorld(base);
        at(0x4000) = base + 0x011E90D0; // Table exists but has no valid first method.
        ok = ok && !layout.pollWorld(base);
        player = instance(0x4000, 0x011E90D0);
        ok = ok && layout.pollWorld(base) && !layout.pollWorld(base);
        player = unmapped;
        ok = ok && !layout.pollWorld(base);
        player = base + 0x4000;
        ok = ok && !layout.pollWorld(base);
        player = 0;
        ok = ok && !layout.pollWorld(base);
        player = base + 0x4000;
        ok = ok && layout.pollWorld(base) && !layout.pollWorld(base);

        at(0x4000 + 0x3DEC) = instance(0xB000, 0x01195D74);
        at(0xB000 + 0x294) = 23;
        at(0xB000 + 0x298) = static_cast<Word>(-42);
        at(0x2000 + 0x9A8) = instance(0xC000, 0x011E8468);
        at(0xC000 + 0x5854) = 3;
        at(0xC000 + 0x585C) = player;
        at(0xC000 + 0x3DEC) = unmapped;
        at(0x014FA4E8) = instance(0x12000, 0x0115EF94);
        at(0x12000 + 0x1564) = 0xFFFF0007;
        at(0x12000 + 0x1574) = base + 0x14000;
        at(0x14000) = base + 0x01100000; // Report this RVA without trusting the table.
        at(0x014FA4BC) = instance(0x20000, 0x0115DB00);
        instance(0x20000 + 0xAC60C, 0x011960F8);
        at(0x20000 + 0xAAB80 + 0x294) = 31;
        at(0x20000 + 0xAAB80 + 0x1658) = instance(0x18000, 0x0119608C);
        at(0x014FA4B0) = instance(0x15000, 0x0115BC60);
        at(0x15000 + 0x24) = UINT32_MAX;
        at(0x15000 + 0x30) = base + 0x16000;
        at(0x16000) = unmapped;
        layout.dump(log, base);
    }
    VirtualFree(image, 0, MEM_RELEASE);
    std::ifstream input(path);
    const std::string lines{std::istreambuf_iterator<char>(input), {}};
    input.close();
    const bool consumed = dd1::consumeDumpTrigger(path);
    if (!consumed) DeleteFileW(path);
    if (!ok || !consumed || dd1::consumeDumpTrigger(path)) return false;
    for (const auto token : {"uPlayer ptr=00001000 vtableRVA=00000000", "mVoiceType=23 mVoicePitch=-42",
                             "uCmc[2] mCmcId=3", "matchesPlayer=yes", "sPawnManager +1564=7",
                             "vtableRVA=01100000", "cPwnMsgArcManager vtableRVA=011960F8",
                             "mVoiceType=31", "sGameSys[2] cPwnMsgLoadManager", "vtableRVA=0119608C",
                             "sEnemyManager[3]"}) {
        if (lines.find(token) == lines.npos) {
            std::printf("FAIL missing snapshot field %s\n", token);
            return false;
        }
    }
    if (lines.find("sEnemyManager[4]") != lines.npos) return false;
    std::puts("PASS candidate layouts, null/unmapped pointers, world transitions and file trigger");
    return true;
}

// Simulate a manager being created, invalidated and replaced. Leave the second
// page inaccessible so the last object has a readable vptr but no safe header.
bool monitorTest(const std::filesystem::path& proxy) {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const auto page = info.dwPageSize;
    auto* memory = static_cast<std::uintptr_t*>(
        VirtualAlloc(nullptr, 2 * page, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!memory) return false;
    const auto base = reinterpret_cast<std::uintptr_t>(memory);
    DWORD old{};
    wchar_t path[MAX_PATH]{};
    if (!VirtualProtect(reinterpret_cast<void*>(base + page), page, PAGE_NOACCESS, &old) ||
        !GetTempFileNameW(proxy.parent_path().c_str(), L"dd1", 0, path)) {
        VirtualFree(memory, 0, MEM_RELEASE);
        return false;
    }
    bool refused{};
    {
        dd1::Log log(path);
        dd1::Dd1CoopAdapter adapter(proxy.c_str(), log);
        refused = !adapter.atSafePoint() && !adapter.parkMainPawn(false) &&
            !adapter.setSaveMode(ddcoop::SaveMode::ReadOnlySafe) && !adapter.setRiftUploadsBlocked(true);

        const dd1::Signature sig{"test", true, 0, 0, 0, 4, 8, {}};
        dd1::ManagerSlot slot;
        const auto poll = [&] { slot.sample(log, sig, base, base, false); };
        poll();
        poll();
        memory[1] = memory[2] = base + dd1::textRva;
        memory[0] = base + 16;
        memory[4] = base + 4;
        memory[5] = 0x12345678;
        poll();
        memory[4] = 0;
        poll();
        memory[4] = base + 8;
        poll();
        slot.sample(log, sig, base, base, true);
        poll();
        memory[0] = base + page - sizeof(*memory);
        memory[page / sizeof(*memory) - 1] = base + 4;
        poll();
        slot.sample(log, sig, base, base, true);
    }
    VirtualFree(memory, 0, MEM_RELEASE);
    std::ifstream input(path);
    const std::string lines{std::istreambuf_iterator<char>(input), {}};
    input.close();
    DeleteFileW(path);
    const auto count = [&](std::string_view token) {
        size_t hits = 0;
        for (auto at = lines.find(token); at != lines.npos; at = lines.find(token, at + token.size()))
            ++hits;
        return hits;
    };
    if (!refused || count("refused") != 3 || count("resolved=no") != 2 ||
        count("resolved=yes") != 5 || count("vtableRVA=00000008") != 2 ||
        count("test +") != 1 || count("+04=12345678") != 1 || count("header unreadable") != 1)
        return false;
    std::puts("PASS read-only refusals, manager transitions, snapshot and inaccessible header");
    return true;
}

// Optional smoke test in this non-game host. Only writes to the build directory.
bool proxyTest(const std::filesystem::path& proxy, const std::filesystem::path& host) {
    const auto log = host.parent_path() / L"dd1_coop.log";
    const auto before = std::filesystem::exists(log) ? std::filesystem::file_size(log) : 0;
    const auto dll = LoadLibraryW(proxy.c_str());
    wchar_t path[MAX_PATH]{};
    const auto length = GetSystemDirectoryW(path, MAX_PATH);
    if (!dll || !length || length >= MAX_PATH || wcscat_s(path, L"\\dinput8.dll")) return false;
    const auto system = LoadLibraryW(path);
    if (!system || system == dll) return false;
    using CreateInput = HRESULT (WINAPI*)(HINSTANCE, DWORD, REFIID, void**, IUnknown*);
    const auto call = [](HMODULE module) {
        auto create = std::bit_cast<CreateInput>(GetProcAddress(module, "DirectInput8Create"));
        if (!create) return E_FAIL;
        const IID invalid{};
        void* object{};
        return create(GetModuleHandleW(nullptr), 0x0800, invalid, &object, nullptr);
    };
    const auto expected = call(system);
    if (!FAILED(expected) || expected == E_FAIL || call(dll) != expected) return false;
    for (unsigned i = 0; i < 100; ++i) {
        Sleep(50);
        std::ifstream stream(log, std::ios::binary);
        if (!stream.seekg(static_cast<std::streamoff>(before))) continue;
        std::string line;
        while (std::getline(stream, line)) {
            if (line.find("WARN host mismatch. Forwarding only, zero gameplay hooks.") !=
                std::string::npos) {
                std::printf("PASS forwarded HRESULT 0x%08lX, %s\n",
                            static_cast<unsigned long>(expected), line.c_str());
                return true;
            }
        }
    }
    return false;
}

// Exercise the SDK interfaces without acquiring a real keyboard or window.
#define UNUSED_DI_METHOD(name, ...) HRESULT STDMETHODCALLTYPE name(__VA_ARGS__) override { return E_NOTIMPL; }
struct FixtureKeyboard final : IDirectInputDevice8A {
    ULONG refs{};
    UNUSED_DI_METHOD(QueryInterface, REFIID, void**)
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }
    UNUSED_DI_METHOD(GetCapabilities, LPDIDEVCAPS)
    UNUSED_DI_METHOD(EnumObjects, LPDIENUMDEVICEOBJECTSCALLBACKA, LPVOID, DWORD)
    UNUSED_DI_METHOD(GetProperty, REFGUID, LPDIPROPHEADER)
    UNUSED_DI_METHOD(SetProperty, REFGUID, LPCDIPROPHEADER)
    UNUSED_DI_METHOD(Acquire, void)
    UNUSED_DI_METHOD(Unacquire, void)
    HRESULT STDMETHODCALLTYPE GetDeviceState(DWORD bytes, LPVOID data) override {
        if (bytes != 256 || !data) return E_INVALIDARG;
        std::memset(data, 1, bytes);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDeviceData(DWORD bytes, LPDIDEVICEOBJECTDATA data,
                                            LPDWORD n, DWORD) override {
        if (bytes != sizeof(*data) || !n || !*n || !data) return E_INVALIDARG;
        data[0] = {42, 0x80, 0, 0, 0};
        *n = 1;
        return S_OK;
    }
    UNUSED_DI_METHOD(SetDataFormat, LPCDIDATAFORMAT)
    UNUSED_DI_METHOD(SetEventNotification, HANDLE)
    UNUSED_DI_METHOD(SetCooperativeLevel, HWND, DWORD)
    UNUSED_DI_METHOD(GetObjectInfo, LPDIDEVICEOBJECTINSTANCEA, DWORD, DWORD)
    UNUSED_DI_METHOD(GetDeviceInfo, LPDIDEVICEINSTANCEA)
    UNUSED_DI_METHOD(RunControlPanel, HWND, DWORD)
    UNUSED_DI_METHOD(Initialize, HINSTANCE, DWORD, REFGUID)
    UNUSED_DI_METHOD(CreateEffect, REFGUID, LPCDIEFFECT, LPDIRECTINPUTEFFECT*, LPUNKNOWN)
    UNUSED_DI_METHOD(EnumEffects, LPDIENUMEFFECTSCALLBACKA, LPVOID, DWORD)
    UNUSED_DI_METHOD(GetEffectInfo, LPDIEFFECTINFOA, REFGUID)
    UNUSED_DI_METHOD(GetForceFeedbackState, LPDWORD)
    UNUSED_DI_METHOD(SendForceFeedbackCommand, DWORD)
    UNUSED_DI_METHOD(EnumCreatedEffectObjects, LPDIENUMCREATEDEFFECTOBJECTSCALLBACK, LPVOID, DWORD)
    UNUSED_DI_METHOD(Escape, LPDIEFFESCAPE)
    UNUSED_DI_METHOD(Poll, void)
    UNUSED_DI_METHOD(SendDeviceData, DWORD, LPCDIDEVICEOBJECTDATA, LPDWORD, DWORD)
    UNUSED_DI_METHOD(EnumEffectsInFile, LPCSTR, LPDIENUMEFFECTSINFILECALLBACK, LPVOID, DWORD)
    UNUSED_DI_METHOD(WriteEffectToFile, LPCSTR, DWORD, LPDIFILEEFFECT, DWORD)
    UNUSED_DI_METHOD(BuildActionMap, LPDIACTIONFORMATA, LPCSTR, DWORD)
    UNUSED_DI_METHOD(SetActionMap, LPDIACTIONFORMATA, LPCSTR, DWORD)
    UNUSED_DI_METHOD(GetImageInfo, LPDIDEVICEIMAGEINFOHEADERA)
};

struct FixtureInput final : IDirectInput8A {
    FixtureKeyboard device;
    ULONG refs{1};
    UNUSED_DI_METHOD(QueryInterface, REFIID, void**)
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }
    HRESULT STDMETHODCALLTYPE CreateDevice(REFGUID, LPDIRECTINPUTDEVICE8A* out, LPUNKNOWN) override {
        device.AddRef();
        *out = &device;
        return S_OK;
    }
    UNUSED_DI_METHOD(EnumDevices, DWORD, LPDIENUMDEVICESCALLBACKA, LPVOID, DWORD)
    UNUSED_DI_METHOD(GetDeviceStatus, REFGUID)
    UNUSED_DI_METHOD(RunControlPanel, HWND, DWORD)
    UNUSED_DI_METHOD(Initialize, HINSTANCE, DWORD)
    UNUSED_DI_METHOD(FindDevice, REFGUID, LPCSTR, LPGUID)
    UNUSED_DI_METHOD(EnumDevicesBySemantics, LPCSTR, LPDIACTIONFORMATA, LPDIENUMDEVICESBYSEMANTICSCBA, LPVOID, DWORD)
    UNUSED_DI_METHOD(ConfigureDevices, LPDICONFIGUREDEVICESCALLBACK, LPDICONFIGUREDEVICESPARAMSA, DWORD, LPVOID)
};
#undef UNUSED_DI_METHOD

bool keyboardTest() {
    using namespace dd1::dinput_inject;
    FixtureInput real;
    if (wrapDirectInput8A(&real, IID_IDirectInput8W) != &real) return false;
    auto* input = static_cast<IDirectInput8A*>(wrapDirectInput8A(&real, IID_IDirectInput8A));
    IDirectInputDevice8A* device{};
    if (input == &real || FAILED(input->CreateDevice(GUID_SysMouse, &device, nullptr)) ||
        device != &real.device || device->Release() || keyboardSeen()) return false;
    if (FAILED(input->CreateDevice(GUID_SysKeyboard, &device, nullptr)) ||
        device == &real.device || !keyboardSeen() || input->Release()) return false;
    void* identity{};
    if (FAILED(device->QueryInterface(IID_IUnknown, &identity)) || identity != device ||
        device->Release() != 1 || injectKey(0, 100) || injectKey(238, 100)) return false;

    // The title-screen command queued a default-length Return press.
    DIDEVICEOBJECTDATA events[3]{};
    const auto read = [&](DWORD capacity, DWORD flags, DWORD expected) {
        DWORD n = capacity;
        return SUCCEEDED(device->GetDeviceData(sizeof(events[0]), events, &n, flags)) &&
               n == expected && events[0].dwOfs == 42 && events[2].dwOfs == 0;
    };
    if (!read(1, 0, 1) || events[1].dwOfs || !read(2, DIGDD_PEEK, 2) ||
        events[1].dwOfs != DIK_RETURN || events[1].dwData != 0x80) return false;
    const auto down = events[1];
    events[1] = {};
    if (!read(2, 0, 2) || std::memcmp(&down, &events[1], sizeof(down))) return false;
    Sleep(150);
    if (!read(2, 0, 2) || events[1].dwOfs != DIK_RETURN || events[1].dwData ||
        events[1].dwTimeStamp - down.dwTimeStamp != 120 || !read(2, 0, 1)) return false;
    if (!hasActiveInjection()) return false; // Still inside the two-second window after release.
    std::uint8_t state[256]{};
    if (!injectKey(DIK_RETURN, 501) || FAILED(device->GetDeviceState(sizeof(state), state)) ||
        state[DIK_RETURN] != 0x81 || state[42] != 1) return false;
    setHarnessEnabled(false);
    if (injectKey(DIK_RETURN, 100) || FAILED(device->GetDeviceState(sizeof(state), state)) ||
        state[DIK_RETURN] != 1) return false;
    setHarnessEnabled(true);
    if (!read(2, 0, 1) || device->Release()) return false;
    std::puts("PASS DirectInput keyboard identity, state, buffered capacity, peek, release and disable");
    return true;
}

// Only the test executable installs these local functions. No game code is
// loaded or called. A real MinHook trampoline must preserve ESI, CF and EAX.
unsigned observedEsi{}, observedCarry{}, uploadCalls{}, payloadCalls{}, updateCalls{}, callbackCalls{};
dd1::Dd1CoopRuntime* fixtureRuntime{};

// Only the test executable redirects singleton reads into this private image.
constexpr unsigned sysRva = 0x40000, mainRva = sysRva + 0xA7EC0;
constexpr unsigned actorRva(unsigned i) { return 0x10000 + 0x8000 * i; }
std::uint32_t& word(unsigned rva) {
    return *reinterpret_cast<std::uint32_t*>(dd1::imageBase + rva);
}

// Shared cMotion entries in the private image, beyond the party records.
constexpr unsigned mpMotionListOffset = 0xDD4;
constexpr unsigned motionListsBase = 0x100000;

unsigned motionListRva(unsigned bank) { return motionListsBase + (bank & 0xFu) * 0x1000; }
unsigned motionListHeaderRva(unsigned bank) { return motionListRva(bank) + 0x100; }

std::uint32_t& motionEntry(unsigned id) {
    const unsigned bank = (id >> 8) & 0xFu;
    const unsigned clip = id & 0xFFu;
    return word(motionListHeaderRva(bank) + 8 + clip * 4);
}

void setBankClipCount(unsigned bank, std::uint16_t clipCount) {
    auto* countPtr = reinterpret_cast<std::uint16_t*>(dd1::imageBase + motionListHeaderRva(bank) + 6);
    if (clipCount > *countPtr) *countPtr = clipCount;
}

void forceBankClipCount(unsigned bank, std::uint16_t clipCount) {
    auto* countPtr = reinterpret_cast<std::uint16_t*>(dd1::imageBase + motionListHeaderRva(bank) + 6);
    *countPtr = clipCount;
}

void setupMotion(unsigned slot, unsigned id) {
    const auto actor = actorRva(slot);
    const auto motion = actor + dd1::motionOffset;
    word(motion) = dd1::imageBase + 0x1195D74;
    const unsigned bank = (id >> 8) & 0xFu;
    const unsigned clip = id & 0xFFu;
    word(motionListRva(bank) + 0x60) = dd1::imageBase + motionListHeaderRva(bank);
    setBankClipCount(bank, static_cast<std::uint16_t>(clip + 1));
    word(actor + mpMotionListOffset + bank * 4) = dd1::imageBase + motionListRva(bank);
    motionEntry(id) = dd1::imageBase + 0x1C0000;
}

void setupWorld() {
    const auto base = dd1::imageBase;
    word(0x14FA4BC) = base + sysRva;
    word(sysRva) = base + 0x115DB00;
    word(0x14FA4EC) = base + 0x2000;
    word(0x2000) = base + 0x115F8B8;
    word(0x1195D74) = base + dd1::textRva;
    for (unsigned i = 0; i < 4; ++i) {
        const auto actor = actorRva(i);
        const auto info = i ? mainRva + (i - 1) * 0x1660 : sysRva + 0xA76D0;
        word(0x2000 + 0x99C + i * 4) = base + actor;
        word(actor) = base + (i ? 0x11E8468 : 0x11E90D0);
        word(actor + 4) = 0x4821;
        word(actor + 0x40) = std::bit_cast<unsigned>(1.25f);
        word(actor + 0x4C) = 0x12345678;
        word(actor + 0x5C) = std::bit_cast<unsigned>(1.f);
        word(actor + 0x3DEC) = base + info;
        word(info) = base + 0x1195D74;
        word(info + 4) = 1;
        word(info + 0x294) = 10 + i;
        word(info + 0x298) = 42;
        word(info + 0x29C) = std::bit_cast<unsigned>(37.f);
        word(info + 0x2A0) = std::bit_cast<unsigned>(100.f);
        word(info + 0x2A8) = std::bit_cast<unsigned>(80.f);
        if (!i) continue;
        word(info + 0x7F4) = i;
        if (i == 2) word(info + 0x1550 + 0x94) = 123;
        if (i == 3) word(info + 0x1550 + 0x40) = 1;
        word(info + 0x1650) = 0xAA550000 + i;
    }
}

using PartyBytes = std::array<std::byte, 3 * 0x1660>;
PartyBytes expectedSave{};
bool inspectParty{}, partyMatched{}, breakRestore{};
void* party() { return reinterpret_cast<void*>(dd1::imageBase + mainRva); }

bool profileTest(dd1::Dd1CoopAdapter& adapter) {
    using dd1::AdapterFixture;
    using ddcoop::ActorKind;
    constexpr unsigned arisen = sysRva + 0xA76D0;
    word(arisen + 0x700) = 53;
    word(arisen + 0x10) = 6;
    word(arisen + 0x14) = 127;
    word(arisen + 0x24) = 301;
    word(arisen + 0x44) = 5;
    word(mainRva + 0x700) = 47;
    word(mainRva + 0x44) = 9;
    const auto profile = adapter.captureLocalProfile(ActorKind::Arisen);
    const auto pawn = adapter.captureLocalProfile(ActorKind::MainPawn);
    if (profile.level != 53 || profile.vocationId != 6 || profile.equipIds.size() != 11 ||
        profile.equipIds[0] != 127 || profile.equipIds[3] != 301 || profile.appearanceBlob.size() != 48 ||
        std::memcmp(profile.appearanceBlob.data(), "DD1P", 4) || pawn.level != 47 ||
        pawn.kind != ActorKind::MainPawn || pawn.appearanceBlob.size() != 48 ||
        !adapter.captureLocalProfile(ActorKind::Enemy).appearanceBlob.empty()) return false;

    PartyBytes vanilla{}, patched{};
    std::memcpy(vanilla.data(), party(), vanilla.size());
    patched = vanilla;
    const auto first = adapter.spawnPuppet({}, ddcoop::LocalEngineSlot::E2_SupportPawn1);
    const auto second = adapter.spawnPuppet({}, ddcoop::LocalEngineSlot::E3_SupportPawn2);
    if (!first || !second) return false;
    auto bad = profile;
    bad.appearanceBlob[4] = std::byte{0x4C};
    bad.appearanceBlob[5] = std::byte{0x15};
    if (adapter.applyRemoteProfile(first, bad)) return false;
    bad.appearanceBlob[4] = bad.appearanceBlob[5] = std::byte{0}; // In bounds, but points at the vptr.
    if (adapter.applyRemoteProfile(first, bad)) return false;
    bad.appearanceBlob[0] = std::byte{0};
    if (!adapter.applyRemoteProfile(first, bad) || AdapterFixture::edited(adapter, 0) ||
        std::memcmp(party(), vanilla.data(), vanilla.size())) return false;
    if (!adapter.applyRemoteProfile(first, profile) || !adapter.applyRemoteProfile(second, pawn) ||
        !AdapterFixture::edited(adapter, 0) || !AdapterFixture::edited(adapter, 1)) return false;
    std::memcpy(patched.data() + 0x1660 + 0x24, profile.appearanceBlob.data() + 8, 40);
    std::memcpy(patched.data() + 2 * 0x1660 + 0x24, pawn.appearanceBlob.data() + 8, 40);
    for (unsigned save = 0; save < 2; ++save) {
        if (save == 1) {
            // A native helmet and XP change must survive with the guest still present.
            for (const unsigned offset : {0x1660u + 0x30, 0x1660u + 0x2C4}) {
                const std::uint32_t value = 654;
                word(mainRva + offset) = value;
                std::memcpy(vanilla.data() + offset, &value, sizeof(value));
                std::memcpy(patched.data() + offset, &value, sizeof(value));
            }
        }
        if (std::memcmp(party(), patched.data(), patched.size()) || !adapter.beginPartyWrite() ||
            std::memcmp(party(), vanilla.data(), vanilla.size()) || !adapter.endPartyWrite() ||
            std::memcmp(party(), patched.data(), patched.size())) return false;
    }
    adapter.despawnPuppet(first);
    adapter.despawnPuppet(second);
    return !AdapterFixture::edited(adapter, 0) && !AdapterFixture::edited(adapter, 1) &&
           !std::memcmp(party(), vanilla.data(), vanilla.size());
}

bool metadataProfileTest(dd1::Dd1CoopAdapter& adapter) {
    auto profile = adapter.captureLocalProfile(ddcoop::ActorKind::Arisen);
    if (profile.appearanceBlob.size() != 48 || profile.equipIds.size() != 11) return false;
    constexpr std::uint32_t gear = 0x10023;
    profile.equipIds[3] = gear;
    std::memcpy(profile.appearanceBlob.data() + 8, &gear, sizeof(gear));
    PartyBytes before{};
    std::memcpy(before.data(), party(), before.size());
    const auto handle = adapter.spawnPuppet({}, ddcoop::LocalEngineSlot::E2_SupportPawn1);
    if (!handle) return false;
    const auto original = adapter.features();
    auto safe = original;
    safe.nativeAppearanceWrites = false;
    adapter.setFeatures(safe);
    const bool accepted = adapter.applyRemoteProfile(handle, profile);
    adapter.setFeatures(original);
    const auto& stored = dd1::AdapterFixture::firstProfile(adapter);
    const bool ok = accepted && stored.equipIds == profile.equipIds &&
                    stored.appearanceBlob == profile.appearanceBlob &&
                    !dd1::AdapterFixture::edited(adapter, 0) &&
                    !std::memcmp(party(), before.data(), before.size());
    adapter.despawnPuppet(handle);
    return ok;
}

bool motionTest(dd1::Dd1CoopAdapter& adapter) {
    using namespace ddcoop;
    constexpr NetId local{1, ActorKind::Arisen, 0};
    constexpr auto actor = actorRva(0);
    const auto table = dd1::imageBase + 0x1195D74;
    word(actor + 0x384) = 0xAC01ABCD;
    if (adapter.sampleLocal(local).activeActionId) return false;
    word(actor + 0x380) = table;
    const auto sample = [&](float x, float y) {
        dd1::AdapterFixture::ageMovement(adapter);
        word(actor + 0x40) = std::bit_cast<unsigned>(x);
        word(actor + 0x44) = std::bit_cast<unsigned>(y);
        return adapter.sampleLocal(local);
    };
    const auto idle = sample(1.25f, 0);
    adapter.sampleLocal({1, ActorKind::MainPawn, 0});
    const auto walk = sample(1.45f, 0);
    const auto run = sample(2.45f, 0);
    const auto jump = sample(2.45f, 2.f);
    const auto fast = sample(500.f, 2.f);
    if (idle.activeActionId != 0xABCD || idle.locomotionState || walk.locomotionState != 1 ||
        !(walk.velocity.x > 1.f && walk.velocity.x < 2.1f) || run.locomotionState != 2 ||
        jump.locomotionState != 3 || jump.velocity.y <= 0 || !std::isfinite(fast.velocity.x) ||
        fast.velocity.x < 49.9f || fast.velocity.x > 50.01f) return false;
    sample(1.25f, 0);
    word(actor + 0x380) = word(actor + 0x384) = 0;

    const auto before = adapter.worldStatus().liveMotionWrites;
    ActorStateSample state{};
    state.flags = 1;
    state.position = {2.f, 3.f, 4.f};
    state.activeActionId = 0xBEEF;
    unsigned index = 2;
    for (auto slot : {LocalEngineSlot::E2_SupportPawn1, LocalEngineSlot::E3_SupportPawn2,
                      LocalEngineSlot::X_ExtraPuppet}) {
        const auto handle = adapter.spawnPuppet({}, slot);
        if (!handle) return false;
        const auto offset = actorRva(index) + 0x380;
        auto& fields = word(offset + 4);
        fields = 0xA5011234;
        setupMotion(index, state.activeActionId);
        word(offset) = dd1::imageBase + 0x1221000;
        adapter.applyState(handle, state);
        if (fields != 0xA5011234) return false;
        word(offset) = table;
        adapter.applyState(handle, state);
        adapter.applyState(handle, state);
        state.activeActionId = 0x10001;
        adapter.applyState(handle, state);
        state.activeActionId = 0xBEEF;
        if (fields != (index < 4 ? 0xA503BEEFu : 0xA5011234u)) return false;
        adapter.despawnPuppet(handle);
        ++index;
    }
    return adapter.worldStatus().liveMotionWrites == before + 2;
}

bool motionBoundsTest(dd1::Dd1CoopAdapter& adapter) {
    if (!adapter.features().nativeMotionWrites) return false;
    const auto handle = adapter.spawnPuppet({}, ddcoop::LocalEngineSlot::E2_SupportPawn1);
    if (!handle) return false;
    constexpr auto motion = actorRva(2) + dd1::motionOffset;
    word(actorRva(2) + mpMotionListOffset + 2 * 4) = 0; // Ensure unmounted bank 2 stays rejected.
    setupMotion(2, 4);
    forceBankClipCount(0, 5);
    motionEntry(5) = motionEntry(4); // Non-null just past the end to isolate clipCount check.
    motionEntry(3) = 0;
    motionEntry(2) = motionEntry(4);
    auto& fields = word(motion + 4);
    auto& previousTime = word(motion + 0x44);
    fields = 0xA4011234;
    word(motion + 0x40) = std::bit_cast<unsigned>(1.5f);
    previousTime = std::bit_cast<unsigned>(9.f);
    const auto before = adapter.worldStatus().liveMotionWrites;
    ddcoop::ActorStateSample sample{};
    sample.flags = 1;
    sample.position.x = 5.f;
    const auto apply = [&](unsigned action, unsigned expected, float time, unsigned writes) {
        sample.activeActionId = action;
        adapter.applyState(handle, sample);
        return fields == expected && previousTime == std::bit_cast<unsigned>(time) &&
               adapter.worldStatus().liveMotionWrites == before + writes;
    };
    if (!apply(5, 0xA4011234, 9.f, 0) || !apply(3, 0xA4011234, 9.f, 0) ||
        !apply(0x0201u, 0xA4011234, 9.f, 0) || !apply(0xFFFFu, 0xA4011234, 9.f, 0) ||
        !apply(4, 0xA5030004, 1.5f, 1)) return false;
    word(motion + 0x40) = 0;
    motionEntry(3) = motionEntry(4);
    if (!apply(3, 0xA5030003, 0.f, 2)) return false; // Preserve a latched 0x100.
    fields = 0xA4010003;
    const bool ok = apply(2, 0xA4030002, 0.f, 3); // Zero time must not set 0x100.
    adapter.despawnPuppet(handle);
    return ok;
}

constexpr unsigned enemyInfo = 0xC000;
void setEnemyHp(unsigned actor, float hp, float maxHp) {
    word(actor + 0x3DEC) = dd1::imageBase + enemyInfo;
    word(enemyInfo) = dd1::imageBase + 0x1195D74;
    word(enemyInfo + 0x29C) = std::bit_cast<unsigned>(hp);
    word(enemyInfo + 0x2A0) = std::bit_cast<unsigned>(maxHp);
}

bool enemyTest(dd1::Dd1CoopAdapter& adapter) {
    using dd1::AdapterFixture;
    constexpr unsigned manager = 0x5000, entries = 0x6000, enemy = 0x7000, support = actorRva(2);
    word(0x14FA4B0) = dd1::imageBase + manager;
    word(manager) = dd1::imageBase + 0x115BC60;
    word(manager + 0x24) = 1025;
    word(manager + 0x30) = dd1::imageBase + entries;
    word(entries + 4) = dd1::imageBase + enemy; // Null entry zero must not renumber slot one.
    word(entries + 32 * 4) = dd1::imageBase + enemy;
    word(enemy + 0x40) = std::bit_cast<unsigned>(11.f);
    word(enemy + 0x4C) = 0xCAFE0012;
    std::vector<ddcoop::EnemySnapshotMsg> out(1);
    if (adapter.sampleHostEnemies(out) || !out.empty()) return false;
    word(manager + 0x24) = 33;
    if (adapter.sampleHostEnemies(out)) return false; // Zero quaternion.
    word(enemy + 0x5C) = std::bit_cast<unsigned>(1.f);
    setEnemyHp(enemy, 90.f, 100.f);
    const ddcoop::NetId id{0, ddcoop::ActorKind::Enemy, 2};
    if (!adapter.sampleHostEnemies(out) || out.size() != 1 || out.front().enemyNetId != id ||
        out.front().position.x != 11.f || out.front().rotation.w != 1.f || out.front().flags != 1 ||
        out.front().hp != 90.f || out.front().maxHp != 100.f) return false;
    auto snap = out.front();
    snap.position = {10.f, 20.f, 30.f};
    snap.rotation = {0.f, 1.f, 0.f, 0.f};
    snap.hp = snap.maxHp = 90.f;
    if (!adapter.applyEnemySnapshot(snap) || word(enemy + 0x40) != std::bit_cast<unsigned>(10.f) ||
        word(enemy + 0x54) != std::bit_cast<unsigned>(1.f) || word(enemy + 0x4C) != 0xCAFE0012) return false;
    ddcoop::DamageAppliedMsg dmg{};
    dmg.targetNetId = id;
    dmg.appliedDamage = 12.f;
    dmg.newHp = 78.f;
    const auto guest = [&] { return adapter.sampleCombat(false, adapter.worldStatus().local); };
    auto& hp = word(enemyInfo + 0x29C);
    if (!guest().hits.empty() || !adapter.applyDamageApplied(dmg) || !AdapterFixture::hasHp(adapter, id, 78.f) ||
        hp != std::bit_cast<unsigned>(78.f) || !guest().hits.empty()) return false;
    hp = std::bit_cast<unsigned>(67.f);
    const auto observed = guest();
    if (observed.hits.size() != 1 || observed.hits[0].id != id || observed.hits[0].damage != 11.f ||
        observed.hits[0].position.x != 10.f || !guest().hits.empty()) return false;
    dmg.newHp = -5.f;
    if (!adapter.applyDamageApplied(dmg) || hp || !guest().hits.empty() || adapter.nativeKillCredited(id)) return false;
    // Rebind the slot, then observe a native guest kill before the host echoes zero HP.
    word(entries + 4) = 0;
    guest();
    word(entries + 4) = dd1::imageBase + enemy;
    setEnemyHp(enemy, 30.f, 100.f);
    if (!adapter.applyEnemySnapshot(snap) || !guest().hits.empty()) return false;
    hp = 0;
    if (guest().hits.size() != 1 || !adapter.nativeKillCredited(id) ||
        !adapter.applyDamageApplied(dmg) || !adapter.nativeKillCredited(id)) return false;
    word(entries + 4) = 0;
    guest();
    if (adapter.nativeKillCredited(id)) return false;
    word(entries + 4) = dd1::imageBase + enemy;
    setEnemyHp(enemy, 30.f, 100.f);
    const auto host = [&] { return adapter.sampleCombat(true, adapter.worldStatus().local); };
    if (!host().kills.empty()) return false;
    hp = 0;
    if (host().kills.size() != 1 || !adapter.nativeKillCredited(id) ||
        !adapter.sampleHostEnemies(out) || !adapter.nativeKillCredited(id)) return false;
    std::puts("PASS native host and guest kill attribution, synchronized lethal HP and slot rebind");
    dmg.newHp = 20.f;
    const auto ignored = [&] {
        const auto before = hp;
        return adapter.sampleHostEnemies(out) && out.size() == 1 && !out[0].hp && !out[0].maxHp &&
               adapter.applyDamageApplied(dmg) && hp == before;
    };
    word(enemyInfo) = 0xDEADBEEF;
    if (!ignored()) return false;
    setEnemyHp(enemy, 200.f, 100.f);
    if (!ignored()) return false;
    setEnemyHp(enemy, 30.f, 100.f);
    word(0x14FA4F8) = dd1::imageBase + enemyInfo;
    if (!ignored()) return false;
    word(0x14FA4F8) = 0;
    word(enemyInfo) = dd1::imageBase + 0x1195D78; // Null method[0].
    if (!ignored()) return false;
    word(enemy + 0x3DEC) = dd1::imageBase + mainRva;
    const auto pawnHp = word(mainRva + 0x29C);
    if (!ignored() || pawnHp != word(mainRva + 0x29C)) return false;
    setEnemyHp(enemy, 30.f, 100.f);
    DWORD old{}, unused{};
    if (!VirtualProtect(&hp, sizeof(hp), PAGE_READONLY, &old)) return false;
    const bool safe = adapter.applyDamageApplied(dmg) && hp == std::bit_cast<unsigned>(30.f);
    if (!VirtualProtect(&hp, sizeof(hp), old, &unused) || !safe) return false;
    std::puts("PASS validated enemy HP, protected records, damage writeback, guest hit delta and echo suppression");
    const auto handle = adapter.spawnPuppet({}, ddcoop::LocalEngineSlot::E2_SupportPawn1);
    ddcoop::ClimbStateMsg climb{};
    climb.targetEnemyNetId = id;
    climb.localOffset = {1.f, -2.f, 3.f};
    climb.attached = true;
    if (!handle || !adapter.applyClimbState(handle, climb) || !AdapterFixture::climbing(adapter, id) ||
        AdapterFixture::edited(adapter, 0) || word(support + 0x40) != std::bit_cast<unsigned>(11.f) ||
        word(support + 0x44) != std::bit_cast<unsigned>(18.f) ||
        word(support + 0x48) != std::bit_cast<unsigned>(33.f) || word(support + 0x4C) != 0x12345678)
        return false;
    word(entries + 4) = 0;
    if (!adapter.applyDamageApplied(dmg) || hp != std::bit_cast<unsigned>(30.f)) return false;
    snap.position.x = 20.f;
    ddcoop::ActorStateSample interpolated{};
    interpolated.flags = 1;
    if (!adapter.applyEnemySnapshot(snap) || word(enemy + 0x40) != std::bit_cast<unsigned>(10.f)) return false;
    adapter.applyState(handle, interpolated);
    if (word(support + 0x40) != std::bit_cast<unsigned>(21.f)) return false;
    PartyBytes before{};
    std::memcpy(before.data(), party(), before.size());
    const auto rentals = adapter.canonicalRentalIds();
    const auto writes = adapter.worldStatus().liveTransformWrites;
    auto& canary = word(0x2000 + 0x9AC);
    canary = 0xA5501234;
    auto profile = adapter.captureLocalProfile(ddcoop::ActorKind::Arisen);
    profile.displayName = "Fourth";
    const auto x = adapter.spawnPuppet({}, ddcoop::LocalEngineSlot::X_ExtraPuppet);
    if (!x || !adapter.applyRemoteProfile(x, profile)) return false;
    interpolated.position = {50.f, 60.f, 70.f};
    interpolated.hp = 70.f;
    interpolated.velocity.x = 8.f;
    interpolated.rotation = {0.f, 1.f, 0.f, 0.f};
    interpolated.activeActionId = 45;
    adapter.applyState(x, interpolated);
    if (adapter.worldStatus().extraPuppetPos.x != 50.f || !adapter.applyClimbState(x, climb)) return false;
    snap.position.x = 25.f;
    if (!adapter.applyEnemySnapshot(snap)) return false;
    adapter.applyState(x, interpolated);
    const auto world = adapter.worldStatus();
    if (!world.extraPuppetActive || world.extraPuppetName != "Fourth" || world.extraPuppetPos.x != 26.f ||
        world.extraPuppetPos.y != 18.f || world.extraPuppetPos.z != 33.f || !AdapterFixture::extraClimbing(adapter) ||
        writes != world.liveTransformWrites || rentals != adapter.canonicalRentalIds()) return false;
    adapter.despawnPuppet(x);
    if (adapter.worldStatus().extraPuppetActive || canary != 0xA5501234 ||
        std::memcmp(before.data(), party(), before.size())) return false;
    std::puts("PASS X profile and interpolated climb pose leave +9AC, Cmc1..3 and rental IDs untouched");
    climb.attached = false;
    if (!adapter.applyClimbState(handle, climb) || AdapterFixture::climbing(adapter, id)) return false;
    adapter.despawnPuppet(handle);
    word(0x14FA4B0) = 0;
    dmg.newHp = -1.f;
    snap.hp = std::numeric_limits<float>::infinity();
    return adapter.applyDamageApplied(dmg) && !adapter.applyEnemySnapshot(snap) &&
           AdapterFixture::hasHp(adapter, id, 0.f);
}

bool wave2EnemyAndHudTest(dd1::Dd1CoopAdapter& adapter) {
    using dd1::AdapterFixture;
    const auto prevFeatures = adapter.features();
    auto flags = prevFeatures;
    flags.enemySyncEnabled = true;
    flags.combatSyncEnabled = true;
    adapter.setFeatures(flags);
    struct RestoreState {
        dd1::Dd1CoopAdapter& adapter;
        dd1::Dd1FeatureFlags flags;
        ~RestoreState() {
            AdapterFixture::resetEnemyCombat(adapter);
            word(0x14FA4B0) = 0;
            adapter.setFeatures(flags);
        }
    } restore{adapter, prevFeatures};

    AdapterFixture::resetEnemyCombat(adapter);
    constexpr unsigned manager = 0x5000, entries = 0x6000;
    constexpr unsigned actorA = 0x200000, actorB = 0x210000, actorA2 = 0x220000, actorDead = 0x230000;
    constexpr unsigned infoA = 0x240000, infoB = 0x241000, infoA2 = 0x242000, infoDead = 0x243000;
    constexpr std::uint32_t archA = 0x011DF2A8u; // uEnemy base vtable RVA in .rdata
    constexpr std::uint32_t archB = 0x011DF300u; // distinct enemy subclass vtable RVA in .rdata
    const auto initEnemy = [](unsigned actor, unsigned info, std::uint32_t vtableRva,
                              float x, float y, float z, float hp, float maxHp) {
        word(actor) = dd1::imageBase + vtableRva;
        word(actor + 0x40) = std::bit_cast<unsigned>(x);
        word(actor + 0x44) = std::bit_cast<unsigned>(y);
        word(actor + 0x48) = std::bit_cast<unsigned>(z);
        word(actor + 0x4C) = 0xCAFE1234;
        word(actor + 0x50) = 0;
        word(actor + 0x54) = 0;
        word(actor + 0x58) = 0;
        word(actor + 0x5C) = std::bit_cast<unsigned>(1.f);
        word(actor + 0x3DEC) = dd1::imageBase + info;
        word(info) = dd1::imageBase + 0x1195D74;
        word(info + 0x29C) = std::bit_cast<unsigned>(hp);
        word(info + 0x2A0) = std::bit_cast<unsigned>(maxHp);
    };

    // 1. Archetype + nearest-distance guest pairing with SWAPPED slots (slot 0 = archB, slot 1 = archA).
    word(0x14FA4B0) = dd1::imageBase + manager;
    word(manager) = dd1::imageBase + 0x115BC60;
    word(manager + 0x24) = 4;
    word(manager + 0x30) = dd1::imageBase + entries;
    initEnemy(actorB, infoB, archB, 15.f, 0.f, 0.f, 200.f, 200.f);
    initEnemy(actorA, infoA, archA, 11.f, 0.f, 0.f, 120.f, 150.f);
    initEnemy(actorA2, infoA2, archA, 25.f, 0.f, 0.f, 140.f, 150.f);
    initEnemy(actorDead, infoDead, archA, 10.1f, 0.f, 0.f, 0.f, 150.f); // Closer than actorA, but dead!
    word(entries + 0) = dd1::imageBase + actorB;    // Guest slot 0 has archB
    word(entries + 4) = dd1::imageBase + actorA;    // Guest slot 1 has archA (nearer living)
    word(entries + 8) = dd1::imageBase + actorA2;   // Guest slot 2 has archA (farther living)
    word(entries + 12) = dd1::imageBase + actorDead; // Guest slot 3 has archA (dead, must be skipped)

    constexpr ddcoop::NetId id1{0, ddcoop::ActorKind::Enemy, 1};
    constexpr ddcoop::NetId id2{0, ddcoop::ActorKind::Enemy, 2};
    constexpr ddcoop::NetId id3{0, ddcoop::ActorKind::Enemy, 3};
    constexpr ddcoop::NetId idFar{0, ddcoop::ActorKind::Enemy, 4};

    ddcoop::EnemySnapshotMsg snap1{};
    snap1.enemyNetId = id1;
    snap1.archetypeId = archA;
    snap1.tick = 10;
    snap1.position = {10.f, 0.f, 0.f};
    snap1.rotation = {0.f, 0.f, 0.f, 1.f};
    snap1.hp = 120.f;
    snap1.maxHp = 150.f;
    snap1.flags = 1;

    ddcoop::EnemySnapshotMsg snap2{};
    snap2.enemyNetId = id2;
    snap2.archetypeId = archB;
    snap2.tick = 10;
    snap2.position = {14.f, 0.f, 0.f};
    snap2.rotation = {0.f, 0.f, 0.f, 1.f};
    snap2.hp = 200.f;
    snap2.maxHp = 200.f;
    snap2.flags = 1;

    ddcoop::EnemySnapshotMsg snap3 = snap1;
    snap3.enemyNetId = id3;
    snap3.position = {26.f, 0.f, 0.f};

    ddcoop::EnemySnapshotMsg snapFar = snap1;
    snapFar.enemyNetId = idFar;
    snapFar.position = {200.f, 0.f, 0.f}; // Beyond 30m pairing radius

    if (!adapter.applyEnemySnapshot(snap1) || !adapter.applyEnemySnapshot(snap2) ||
        !adapter.applyEnemySnapshot(snap3) || !adapter.applyEnemySnapshot(snapFar)) return false;
    // id1 (slot index 1) MUST pair actorA (guest slot 1), NOT actorB (guest slot 0) and NOT actorDead.
    // id2 (slot index 2) MUST pair actorB (guest slot 0), NOT actorA (guest slot 1).
    // id3 MUST pair actorA2 (without stealing actorA). idFar MUST remain unpaired.
    if (AdapterFixture::boundEnemyActor(adapter, id1) != dd1::imageBase + actorA ||
        AdapterFixture::boundEnemyActor(adapter, id2) != dd1::imageBase + actorB ||
        AdapterFixture::boundEnemyActor(adapter, id3) != dd1::imageBase + actorA2 ||
        AdapterFixture::boundEnemyActor(adapter, idFar) != 0u ||
        AdapterFixture::enemyInterpCount(adapter) != 3u) return false;
    if (word(actorA + 0x40) != std::bit_cast<unsigned>(10.f) ||
        word(actorB + 0x40) != std::bit_cast<unsigned>(14.f) ||
        word(actorDead + 0x40) != std::bit_cast<unsigned>(10.1f)) return false;

    // 2. Enemy interpolation: second snapshot queues in EnemyInterpolationRegistry; tick interpolates smoothly.
    ddcoop::EnemySnapshotMsg snap1Next = snap1;
    snap1Next.tick = 14;
    snap1Next.position = {18.f, 0.f, 0.f};
    if (!adapter.applyEnemySnapshot(snap1Next)) return false;
    // Must not hard-snap immediately to 18.f on 2nd snapshot.
    if (word(actorA + 0x40) != std::bit_cast<unsigned>(10.f)) return false;
    // With delayTicks=6, renderTick=18.0 samples targetTick=12.0 (midpoint of tick 10 @ 10.0f and tick 14 @ 18.0f -> 14.0f).
    adapter.tickEnemyInterpolation(18.0);
    const float interpX = std::bit_cast<float>(word(actorA + 0x40));
    if (!std::isfinite(interpX) || std::fabs(interpX - 14.f) > 0.05f ||
        word(actorA + 0x4C) != 0xCAFE1234) return false;

    // 3. Reliable applyEnemyKilled(NetId): zeros paired guest enemy HP cleanly and ignores unrelated enemies.
    if (!adapter.applyEnemyKilled(id1)) return false;
    if (std::bit_cast<float>(word(infoA + 0x29C)) != 0.f ||
        std::bit_cast<float>(word(infoB + 0x29C)) != 200.f ||
        std::bit_cast<float>(word(infoA2 + 0x29C)) != 140.f ||
        AdapterFixture::boundEnemyActor(adapter, id1) != 0u ||
        AdapterFixture::boundEnemyActor(adapter, id2) != dd1::imageBase + actorB ||
        AdapterFixture::enemyInterpCount(adapter) != 2u ||
        AdapterFixture::boundEnemyCount(adapter) != 2u ||
        AdapterFixture::reverseEnemyCount(adapter) != 2u) return false;
    // Calling applyEnemyKilled again for an unknown/already-removed ID succeeds without touching other enemies.
    if (!adapter.applyEnemyKilled(id1) || std::bit_cast<float>(word(infoB + 0x29C)) != 200.f) return false;
    // Invalid NetId (non-Enemy) is rejected.
    if (adapter.applyEnemyKilled({1, ddcoop::ActorKind::Arisen, 0})) return false;

    // 4. Host applyHostEnemyHitDelta: subtracts from LIVE modified HP, not stale cached snapshot HP.
    AdapterFixture::resetEnemyCombat(adapter);
    word(manager + 0x24) = 2;
    initEnemy(actorA, infoA, archA, 5.f, 0.f, 0.f, 100.f, 100.f);
    initEnemy(actorB, infoB, archB, 9.f, 0.f, 0.f, 200.f, 200.f);
    word(entries + 0) = dd1::imageBase + actorA;
    word(entries + 4) = dd1::imageBase + actorB;
    std::vector<ddcoop::EnemySnapshotMsg> sampled;
    if (!adapter.sampleHostEnemies(sampled) || sampled.size() != 2 ||
        sampled[0].enemyNetId != id1 || sampled[0].archetypeId != archA ||
        sampled[1].enemyNetId != id2 || sampled[1].archetypeId != archB) return false;
    // Simulate host dealing 30 damage locally between ticks (live HP drops from 100 -> 70 while cached snapshot had 100).
    word(infoA + 0x29C) = std::bit_cast<unsigned>(70.f);
    float outNewHp = -1.f;
    if (!adapter.applyHostEnemyHitDelta(id1, 25.f, outNewHp) ||
        std::fabs(outNewHp - 45.f) > 0.01f ||
        std::fabs(std::bit_cast<float>(word(infoA + 0x29C)) - 45.f) > 0.01f ||
        std::fabs(std::bit_cast<float>(word(infoB + 0x29C)) - 200.f) > 0.01f) return false;
    // Lethal clamp at 0.f and invalid/disabled fallbacks return false cleanly.
    if (!adapter.applyHostEnemyHitDelta(id1, 80.f, outNewHp) || outNewHp != 0.f ||
        word(infoA + 0x29C) != 0u) return false;
    if (adapter.applyHostEnemyHitDelta(id1, -5.f, outNewHp) ||
        adapter.applyHostEnemyHitDelta(id1, std::numeric_limits<float>::quiet_NaN(), outNewHp)) return false;
    auto disabledCombat = adapter.features();
    disabledCombat.combatSyncEnabled = false;
    adapter.setFeatures(disabledCombat);
    if (adapter.applyHostEnemyHitDelta(id2, 10.f, outNewHp) ||
        std::fabs(std::bit_cast<float>(word(infoB + 0x29C)) - 200.f) > 0.01f) return false;
    adapter.setFeatures(flags);

    // 5. RemotePuppetStatus HP, maxHp, and downed flags.
    const auto h = adapter.spawnPuppet({2, ddcoop::ActorKind::Arisen, "PawnBuddy"}, ddcoop::LocalEngineSlot::E2_SupportPawn1);
    if (!h) return false;
    ddcoop::ActorStateSample st{};
    st.flags = 1;
    st.position = {3.f, 0.f, 0.f};
    st.rotation = {0.f, 0.f, 0.f, 1.f};
    st.hp = 420.f;
    st.maxHp = 1000.f;
    adapter.applyState(h, st);
    auto ws = adapter.worldStatus();
    if (ws.remotePuppets.size() != 1 || ws.remotePuppets[0].hp != 420.f ||
        ws.remotePuppets[0].maxHp != 1000.f || ws.remotePuppets[0].downed) {
        adapter.despawnPuppet(h);
        return false;
    }
    st.hp = 0.f;
    adapter.applyState(h, st);
    ws = adapter.worldStatus();
    adapter.despawnPuppet(h);
    if (ws.remotePuppets.size() != 1 || ws.remotePuppets[0].hp != 0.f ||
        ws.remotePuppets[0].maxHp != 1000.f || !ws.remotePuppets[0].downed) return false;

    return true;
}

bool progressionTest(dd1::Dd1CoopAdapter& adapter) {
    const auto prevFeatures = adapter.features();
    auto combatFeatures = prevFeatures;
    combatFeatures.combatSyncEnabled = true;
    adapter.setFeatures(combatFeatures);
    struct RestoreFeatures {
        dd1::Dd1CoopAdapter& adapter;
        dd1::Dd1FeatureFlags flags;
        ~RestoreFeatures() { adapter.setFeatures(flags); }
    } restoreFeatures{adapter, prevFeatures};
    constexpr unsigned arisen = sysRva + 0xA76D0;
    auto& xp = word(arisen + 0x2C4);
    auto& dcp = word(arisen + 0x344);
    auto& gold = word(arisen + 0x348);
    auto& pawnXp = word(mainRva + 0x2C4);
    auto& pawnDcp = word(mainRva + 0x344);
    xp = 12;
    dcp = UINT32_MAX - 3;
    gold = UINT32_MAX - 1;
    pawnXp = UINT32_MAX - 4;
    pawnDcp = 27;
    const ddcoop::LocalRewardGrant reward{71, 120, 4, 90, 8, 500, true, false};
    DWORD protection{}, ignored{};
    if (!adapter.parkMainPawn(true) || !VirtualProtect(&pawnXp, sizeof(pawnXp), PAGE_READONLY, &protection))
        return false;
    const bool refused = !adapter.applyLocalRewards(reward);
    if (!VirtualProtect(&pawnXp, sizeof(pawnXp), protection, &ignored) || !refused ||
        xp != 12 || dcp != UINT32_MAX - 3 || gold != UINT32_MAX - 1 || pawnXp != UINT32_MAX - 4 ||
        pawnDcp != 27 || !adapter.applyLocalRewards(reward) || xp != 132 || dcp != UINT32_MAX ||
        gold != UINT32_MAX || pawnXp != UINT32_MAX || pawnDcp != 35 || !adapter.parkMainPawn(false)) return false;
    // A native kill with live Cmc1 skips all five writes.
    xp = 50; dcp = 60; gold = 70; pawnXp = 80; pawnDcp = 90;
    const ddcoop::LocalRewardGrant hostLive{76, 100, 10, 100, 10, 200, false, true};
    if (!adapter.applyLocalRewards(hostLive) ||
        xp != 50 || dcp != 60 || gold != 70 || pawnXp != 80 || pawnDcp != 90) return false;
    // Read-only Arisen fields catch even a write of the original values.
    const ddcoop::LocalRewardGrant hostParked{77, 100, 10, 25, 15, 200, true, true};
    if (!VirtualProtect(&xp, 0x88, PAGE_READONLY, &protection)) return false;
    const bool pawnOnly = adapter.applyLocalRewards(hostParked);
    if (!VirtualProtect(&xp, 0x88, protection, &ignored) || !pawnOnly ||
        xp != 50 || dcp != 60 || gold != 70 || pawnXp != 105 || pawnDcp != 105) return false;
    std::puts("PASS parked pawn credits skip read-only Arisen XP, DCP and gold");
    return adapter.spawnInstancedLoot({72, 5, 123, 7}) && dd1::AdapterFixture::hasLoot(adapter, 72) &&
           !adapter.localQuestStage(55) && adapter.applyQuestAdvance({73, 55, 0, 1, 0}) &&
           adapter.applyQuestAdvance({74, 55, 1, 4, 1}) && !adapter.applyQuestAdvance({75, 55, 1, 2, 1}) &&
           adapter.localQuestStage(55) == 4u;
}

__declspec(noinline) void __cdecl fixtureCallback() { ++callbackCalls; }

void __cdecl observeSave() {
    if (inspectParty) partyMatched = !std::memcmp(party(), expectedSave.data(), expectedSave.size());
    fixtureRuntime->pollHarness();
    fixtureCallback(); // A tick inside the serializer must leave quit queued.
    if (breakRestore) word(sysRva) = 0;
}

__declspec(naked) void fixtureSave() {
    __asm {
        mov observedEsi, esi
        setc byte ptr [observedCarry]
        call observeSave
        mov eax, 12345678h
        stc
        ret
    }
}

bool callSave() {
    unsigned result{}, carry{};
    __asm {
        mov esi, 13579BDFh
        stc
        call fixtureSave
        mov result, eax
        setc byte ptr [carry]
    }
    return observedEsi == 0x13579BDF && observedCarry && result == 0x12345678 && carry;
}

__declspec(noinline) void __fastcall fixtureUpload(void* self, void*) {
    if (self == &uploadCalls) ++uploadCalls;
}
__declspec(noinline) void __stdcall fixturePayload(void* data) {
    if (data == &payloadCalls) ++payloadCalls;
}
std::array<unsigned, 4> actorUpdates{};
std::function<void(void*)> fixtureUpdateHook;
constexpr auto nativeX = std::bit_cast<unsigned>(-42.f);
__declspec(noinline) void __fastcall fixtureUpdate(void* self, void*) {
    if (fixtureUpdateHook) {
        fixtureUpdateHook(self);
        return;
    }
    if (self == &updateCalls) ++updateCalls;
    for (unsigned i = 1; i < actorUpdates.size(); ++i) {
        if (reinterpret_cast<std::uintptr_t>(self) != dd1::imageBase + actorRva(i)) continue;
        ++actorUpdates[i];
        // Simulate native movement so a pre-update override cannot pass.
        word(actorRva(i) + 0x40) = nativeX;
        word(actorRva(i) + 0x54) = 0;
    }
}

// Synthetic x86 cMotion::setMotionNo matching DDDA's 0x010570B0 (__thiscall / ret 4).
__declspec(noinline) void __fastcall fixtureSetMotionNo(void* self, void*, std::uint16_t motionNo) {
    if (!self) return;
    auto* bytes = static_cast<std::uint8_t*>(self);
    std::uint16_t flags{};
    float time{};
    std::memcpy(&flags, bytes + 6, sizeof(flags));
    std::memcpy(&time, bytes + 0x40, sizeof(time));
    flags |= 0x0002u;
    if (time != 0.0f) flags |= 0x0100u;
    std::memcpy(bytes + 4, &motionNo, sizeof(motionNo));
    std::memcpy(bytes + 6, &flags, sizeof(flags));
    std::memcpy(bytes + 0x44, &time, sizeof(time));
}

void callSetMotionNo(unsigned actorOffset, std::uint16_t motionNo) {
    using ThiscallSetMotionNo = void (__thiscall*)(void*, std::uint16_t);
    const auto fn = std::bit_cast<ThiscallSetMotionNo>(&fixtureSetMotionNo);
    fn(reinterpret_cast<void*>(dd1::imageBase + actorOffset + dd1::motionOffset), motionNo);
}

void updatePawn(unsigned slot) {
    fixtureUpdate(reinterpret_cast<void*>(dd1::imageBase + actorRva(slot)), nullptr);
}

bool motionDetourAndPoseTest(dd1::Dd1CoopAdapter& adapter) {
    namespace hooks = dd1::dd1_hooks;
    const auto prevFeatures = adapter.features();
    auto flags = prevFeatures;
    flags.nativeMotionWrites = true;
    adapter.setFeatures(flags);

    constexpr unsigned puppetSlot = 2;
    constexpr unsigned puppetActor = actorRva(puppetSlot);
    constexpr unsigned puppetMotion = puppetActor + dd1::motionOffset;
    constexpr unsigned playerActor = actorRva(0);
    constexpr unsigned playerMotion = playerActor + dd1::motionOffset;
    constexpr std::uint16_t kRemoteMotion = 42;
    constexpr std::uint16_t kAiMotion = 77;
    constexpr std::uint16_t kUnrelatedMotion = 88;
    constexpr std::uint16_t kStaleMotion = 11;
    constexpr std::uint16_t kInlineMotion = 99;

    const auto savedPlayerVptr = word(playerMotion);
    const auto savedPlayerFields = word(playerMotion + 4);
    const auto savedPuppetVptr = word(puppetMotion);
    const auto savedPuppetFields = word(puppetMotion + 4);
    const auto savedPuppetTime = word(puppetMotion + 0x40);
    const auto savedPuppetPrevTime = word(puppetMotion + 0x44);
    const auto savedEntryRemote = motionEntry(kRemoteMotion);
    const auto savedEntryAi = motionEntry(kAiMotion);
    const auto savedEntryUnrelated = motionEntry(kUnrelatedMotion);

    hooks::clearPuppetPoses();
    const auto handle = adapter.spawnPuppet({}, ddcoop::LocalEngineSlot::E2_SupportPawn1);
    struct Cleanup {
        dd1::Dd1CoopAdapter& adapter;
        dd1::Dd1FeatureFlags prevFeatures;
        ddcoop::ActorHandle handle;
        std::uint32_t savedPlayerVptr, savedPlayerFields, savedPuppetVptr, savedPuppetFields;
        std::uint32_t savedPuppetTime, savedPuppetPrevTime;
        std::uint32_t savedEntryRemote, savedEntryAi, savedEntryUnrelated;
        ~Cleanup() {
            fixtureUpdateHook = {};
            if (handle) adapter.despawnPuppet(handle);
            adapter.setFeatures(prevFeatures);
            word(playerMotion) = savedPlayerVptr;
            word(playerMotion + 4) = savedPlayerFields;
            word(puppetMotion) = savedPuppetVptr;
            word(puppetMotion + 4) = savedPuppetFields;
            word(puppetMotion + 0x40) = savedPuppetTime;
            word(puppetMotion + 0x44) = savedPuppetPrevTime;
            motionEntry(kRemoteMotion) = savedEntryRemote;
            motionEntry(kAiMotion) = savedEntryAi;
            motionEntry(kUnrelatedMotion) = savedEntryUnrelated;
        }
    } cleanup{adapter, prevFeatures, handle, savedPlayerVptr, savedPlayerFields, savedPuppetVptr,
              savedPuppetFields, savedPuppetTime, savedPuppetPrevTime,
              savedEntryRemote, savedEntryAi, savedEntryUnrelated};
    if (!handle) return false;

    setupMotion(puppetSlot, kUnrelatedMotion);
    setBankClipCount(0, kUnrelatedMotion + 1);
    motionEntry(kRemoteMotion) = dd1::imageBase + 0x1C0000;
    motionEntry(kAiMotion) = dd1::imageBase + 0x1C0000;
    motionEntry(kUnrelatedMotion) = dd1::imageBase + 0x1C0000;
    word(puppetMotion + 0x40) = std::bit_cast<unsigned>(0.5f);
    word(puppetMotion + 0x44) = 0;
    word(puppetMotion + 4) = 0x00000000u | kStaleMotion;

    word(playerMotion) = dd1::imageBase + 0x1195D74;
    word(playerMotion + 4) = 0;
    word(playerMotion + 0x40) = 0;
    word(playerMotion + 0x44) = 0;

    ddcoop::ActorStateSample sample{};
    sample.flags = 1;
    sample.position = {10.0f, 0.0f, 0.0f};
    sample.rotation = {0.0f, 1.0f, 0.0f, 0.0f};
    sample.activeActionId = kRemoteMotion;
    adapter.applyState(handle, sample);

    // 1. Verify pre-update AND post-update transform writes, pre-update setMotionNo.original,
    //    detour interception for bound puppet, unrelated pass-through, and poseJitterCm EMA.
    word(puppetActor + 0x40) = std::bit_cast<unsigned>(1.0f);
    word(puppetActor + 0x54) = 0;
    word(puppetMotion + 4) = kStaleMotion; // Force pre-update setMotionNo.original call.

    const auto beforeTel = hooks::telemetry();
    const auto beforeWrites = adapter.liveMotionWrites();
    bool sawPrePos = false;
    bool sawPreRot = false;
    bool sawPreMotion = false;
    bool sawDetourSub = false;
    bool sawUnrelatedPassthrough = false;

    fixtureUpdateHook = [&](void* self) {
        if (reinterpret_cast<std::uintptr_t>(self) != dd1::imageBase + puppetActor) return;
        sawPrePos = word(puppetActor + 0x40) == std::bit_cast<unsigned>(10.0f);
        sawPreRot = word(puppetActor + 0x54) == std::bit_cast<unsigned>(1.0f);
        sawPreMotion = (word(puppetMotion + 4) & 0xFFFFu) == kRemoteMotion;
        // Vanilla AI calls cMotion::setMotionNo(kAiMotion) on bound puppet -> must substitute kRemoteMotion.
        callSetMotionNo(puppetActor, kAiMotion);
        sawDetourSub = (word(puppetMotion + 4) & 0xFFFFu) == kRemoteMotion;
        // Unrelated actor calls cMotion::setMotionNo(kUnrelatedMotion) -> must pass through unmodified.
        callSetMotionNo(playerActor, kUnrelatedMotion);
        sawUnrelatedPassthrough = (word(playerMotion + 4) & 0xFFFFu) == kUnrelatedMotion;
        // Simulate 0.50m (50.0cm) native displacement + rotation overwrite during update.original().
        word(puppetActor + 0x40) = std::bit_cast<unsigned>(10.50f);
        word(puppetActor + 0x54) = 0;
    };
    updatePawn(puppetSlot);
    fixtureUpdateHook = {};

    const auto afterTel1 = hooks::telemetry();
    const auto afterWrites1 = adapter.liveMotionWrites();
    if (!sawPrePos || !sawPreRot || !sawPreMotion || !sawDetourSub || !sawUnrelatedPassthrough) return false;
    if (word(puppetActor + 0x40) != std::bit_cast<unsigned>(10.0f) ||
        word(puppetActor + 0x54) != std::bit_cast<unsigned>(1.0f) ||
        word(puppetActor + 0x4C) != 0x12345678) return false;
    if (afterTel1.motionDetourHits != beforeTel.motionDetourHits + 1 ||
        afterTel1.motionOverwrites != beforeTel.motionOverwrites ||
        afterWrites1 != beforeWrites + 2 || // 1 pre-update setMotionNo.original + 1 detour substitution
        std::fabs(afterTel1.poseJitterCm - 50.0) > 0.1) return false;

    // 2. Second update with 0cm drift decays EMA: 50.0 * 0.8 + 0.0 * 0.2 = 40.0cm.
    fixtureUpdateHook = [&](void*) {};
    updatePawn(puppetSlot);
    fixtureUpdateHook = {};
    const auto afterTel2 = hooks::telemetry();
    if (std::fabs(afterTel2.poseJitterCm - 40.0) > 0.1) return false;

    // 3. Invalid remoteMotion in hasMotion table must NOT substitute (passes AI motion through safely).
    motionEntry(kRemoteMotion) = 0;
    fixtureUpdateHook = [&](void*) { callSetMotionNo(puppetActor, kAiMotion); };
    updatePawn(puppetSlot);
    fixtureUpdateHook = {};
    const auto afterTel3 = hooks::telemetry();
    if ((word(puppetMotion + 4) & 0xFFFFu) != kAiMotion ||
        afterTel3.motionDetourHits != afterTel2.motionDetourHits) return false;
    motionEntry(kRemoteMotion) = dd1::imageBase + 0x1C0000;

    // 4. Inline write bypassing cMotion::setMotionNo increments motionOverwrites telemetry.
    fixtureUpdateHook = [&](void*) { word(puppetMotion + 4) = kInlineMotion; };
    updatePawn(puppetSlot);
    fixtureUpdateHook = {};
    const auto afterTel4 = hooks::telemetry();
    if (afterTel4.motionOverwrites != afterTel3.motionOverwrites + 1) return false;

    // 5. nativeMotionWrites=false disables detour substitution cleanly without crashing.
    flags.nativeMotionWrites = false;
    adapter.setFeatures(flags);
    adapter.applyState(handle, sample);
    fixtureUpdateHook = [&](void*) { callSetMotionNo(puppetActor, kAiMotion); };
    updatePawn(puppetSlot);
    fixtureUpdateHook = {};
    const auto afterTel5 = hooks::telemetry();
    return (word(puppetMotion + 4) & 0xFFFFu) == kAiMotion &&
           afterTel5.motionDetourHits == afterTel4.motionDetourHits &&
           afterTel5.motionOverwrites == afterTel4.motionOverwrites;
}

bool puppetUpdateTest(dd1::Dd1CoopAdapter& adapter) {
    const auto before = actorUpdates;
    const auto suppressed = dd1::dd1_hooks::telemetry().aiSuppressedTicks;
    if (!adapter.parkMainPawn(true)) return false;
    updatePawn(1);
    ddcoop::ActorStateSample sample{};
    sample.flags = 1;
    sample.position.x = 12.f;
    sample.rotation = {0.f, 1.f, 0.f, 0.f};
    for (unsigned i : {2u, 3u}) {
        using Slot = ddcoop::LocalEngineSlot;
        const auto slot = i == 2 ? Slot::E2_SupportPawn1 : Slot::E3_SupportPawn2;
        const auto handle = adapter.spawnPuppet({}, slot);
        if (!handle) return false;
        adapter.applyState(handle, sample);
        updatePawn(i);
        adapter.despawnPuppet(handle);
        if (actorUpdates[i] != before[i] + 1 || word(actorRva(i) + 0x40) != std::bit_cast<unsigned>(12.f) ||
            word(actorRva(i) + 0x54) != std::bit_cast<unsigned>(1.f) || word(actorRva(i) + 0x4C) != 0x12345678)
            return false;
    }
    return adapter.parkMainPawn(false) && actorUpdates[1] == before[1] &&
           dd1::dd1_hooks::telemetry().aiSuppressedTicks == suppressed + 1;
}

bool stageMismatchTest(dd1::Dd1CoopAdapter& adapter) {
    const auto handle = adapter.spawnPuppet({}, ddcoop::LocalEngineSlot::E2_SupportPawn1);
    if (!handle) return false;
    auto& stage = word(sysRva + 0x34);
    const auto saved = stage;
    stage = 37;
    ddcoop::ActorStateSample sample{};
    sample.flags = 1;
    sample.areaId = stage;
    sample.position.x = 16.f;
    adapter.applyState(handle, sample);
    const auto bound = adapter.worldStatus();
    sample.areaId = 38;
    sample.position.x = 900.f;
    adapter.applyState(handle, sample);
    const auto rejected = adapter.worldStatus();
    const auto x = word(actorRva(2) + 0x40);
    updatePawn(2);
    stage = saved;
    adapter.despawnPuppet(handle);
    return bound.local.areaId == 37 && bound.remotePuppets.size() == 1 &&
           bound.remotePuppets[0].bindingState == dd1::BindingState::Bound &&
           rejected.localStageNo == 37 && rejected.remotePuppets.size() == 1 &&
           rejected.remotePuppets[0].stageNo == 38 &&
           rejected.remotePuppets[0].bindingState == dd1::BindingState::DifferentArea &&
           rejected.liveTransformWrites == bound.liveTransformWrites &&
           x == std::bit_cast<unsigned>(16.f) && word(actorRva(2) + 0x40) == nativeX;
}

bool missingSupportTest(dd1::Dd1CoopAdapter& adapter) {
    const auto handle = adapter.spawnPuppet({}, ddcoop::LocalEngineSlot::E2_SupportPawn1);
    if (!handle) return false;
    ddcoop::ActorStateSample sample{};
    sample.flags = 1;
    sample.position.x = 6.f;
    adapter.applyState(handle, sample);
    const auto before = adapter.worldStatus();
    auto& support = word(0x2000 + 0x9A4);
    const auto saved = support;
    support = 0;
    sample.position.x = 41.f;
    adapter.applyState(handle, sample);
    const auto missing = adapter.worldStatus();
    support = saved;
    updatePawn(2); // Reusing the old address must not resurrect its override.
    adapter.despawnPuppet(handle);
    return before.remotePuppets.size() == 1 && before.remotePuppets[0].bindingState == dd1::BindingState::Bound &&
           missing.supportPawnsCount == 1 && missing.remotePuppets.size() == 1 &&
           missing.remotePuppets[0].bindingState == dd1::BindingState::MissingSupportPawn &&
           missing.liveTransformWrites == before.liveTransformWrites && word(actorRva(2) + 0x40) == nativeX;
}

// The native update replaces last frame's bits. Seed other game-owned bits
// in every byte so the fixture checks both detour order and OR semantics.
__declspec(noinline) void __fastcall fixtureKeyboardUpdate(void* self, void*) {
    std::memset(static_cast<std::uint8_t*>(self) + 0x120, 0x01, 0xA0);
}

bool mtKeyboardTest() {
    using namespace dd1::dinput_inject;
    std::array<std::uint8_t, 0x200> kb{};
    kb[0x20 + 28] = 173;
    kb[0x20 + 29] = kb[0x20 + 30] = 255;
    const auto untouched = kb;
    setHarnessEnabled(false);
    applyToMtKeyboard(nullptr);
    if (sKeyboardSeen() || hasActiveInjection() || sAppActive()) return false;
    applyToMtKeyboard(kb.data());
    if (kb != untouched || !sKeyboardSeen()) return false;

    auto expected = untouched;
    const auto reset = [&] { std::memset(expected.data() + 0x120, 0x01, 0xA0); };
    const auto expectBit = [&](unsigned offset, unsigned key) {
        expected[offset + key / 8] |= static_cast<std::uint8_t>(1u << (key % 8));
    };
    const auto tick = [&] {
        fixtureKeyboardUpdate(kb.data(), nullptr);
        return kb == expected;
    };
    setHarnessEnabled(true);
    if (hasActiveInjection() || !injectKey(28, 120) || !hasActiveInjection()) return false;
    reset();
    for (const auto offset : {0x120u, 0x160u, 0x1A0u}) expectBit(offset, 173);
    if (!tick()) return false;
    reset();
    expectBit(0x120, 173);
    if (!tick()) return false;

    // Two DIKs share key 255. Key 237 has no mapping and falls back to DIK.
    if (!injectKey(29, 50) || !injectKey(30, 500) || !injectKey(237, 500)) return false;
    for (const auto offset : {0x120u, 0x160u, 0x1A0u}) {
        expectBit(offset, 255);
        expectBit(offset, 237);
    }
    if (!tick()) return false;
    Sleep(150);
    reset();
    expectBit(0x120, 255);
    expectBit(0x120, 237);
    for (const auto offset : {0x140u, 0x180u, 0x1A0u}) expectBit(offset, 173);
    if (!tick()) return false;
    reset();
    expectBit(0x120, 255);
    expectBit(0x120, 237);
    if (!tick()) return false;
    setHarnessEnabled(false);
    if (hasActiveInjection()) return false;
    setHarnessEnabled(true);
    if (hasActiveInjection()) return false;
    reset();
    if (!tick() || !sKeyboardSeen()) return false;
    std::puts("PASS sKeyboard update order, mapped edges, shared keys, fallback and disable");
    return true;
}

// Give each loopback guest independent adapter state so its stop cannot
// release the host's process-wide gates.
struct Guest final : ddcoop::IGameAdapter {
    ddcoop::Vec3 position{7.f, 8.f, 9.f};
    ddcoop::ClimbStateMsg climb{};
    ddcoop::LocalRewardGrant reward{};
    ddcoop::InstancedLootRoll loot{};
    ddcoop::GameBuildId id{};
    ddcoop::ActorHandle next{};
    ddcoop::platform::UdpLoopbackTransport udp;
    std::unique_ptr<ddcoop::CoopSessionRunner> runner;
    ddcoop::GameBuildId build() const override { return id; }
    bool isBuildVerified() const override { return true; }
    bool atSafePoint() const override { return true; }
    ddcoop::ActorHandle spawnPuppet(const ddcoop::CharacterProfileMsg&, ddcoop::LocalEngineSlot) override {
        return ++next;
    }
    void despawnPuppet(ddcoop::ActorHandle) override {}
    void applyState(ddcoop::ActorHandle, const ddcoop::ActorStateSample&) override {}
    ddcoop::ActorStateSample sampleLocal(ddcoop::NetId) override {
        ddcoop::ActorStateSample sample{};
        sample.position = position;
        sample.activeActionId = 123;
        sample.rotation = {0.f, 1.f, 0.f, 0.f};
        sample.flags = 1;
        return sample;
    }
    bool parkMainPawn(bool) override { return true; }
    bool playVoice(ddcoop::ActorHandle, const ddcoop::VoiceGrantMsg&) override { return true; }
    bool applyClimbState(ddcoop::ActorHandle, const ddcoop::ClimbStateMsg& msg) override {
        climb = msg;
        return true;
    }
    bool applyLocalRewards(const ddcoop::LocalRewardGrant& msg) override {
        reward = msg;
        return true;
    }
    bool spawnInstancedLoot(const ddcoop::InstancedLootRoll& msg) override {
        loot = msg;
        return true;
    }
    bool applyQuestAdvance(const ddcoop::QuestSyncEventMsg&) override { return false; }
    bool setSaveMode(ddcoop::SaveMode) override { return true; }
    bool setRiftUploadsBlocked(bool) override { return true; }
};

bool combatTest(std::array<Guest, 3>& guests, dd1::Dd1CoopAdapter& adapter) {
    const auto pump = [&] {
        fixtureCallback();
        for (auto& guest : guests) guest.runner->tick(GetTickCount64());
    };
    const auto until = [&](const auto& ready) {
        const auto end = GetTickCount64() + 2000;
        do {
            pump();
            if (ready()) return true;
            Sleep(5);
        } while (GetTickCount64() < end);
        return false;
    };
    constexpr unsigned arisen = sysRva + 0xA76D0, enemy = 0x7000;
    auto& xp = word(arisen + 0x2C4);
    auto& dcp = word(arisen + 0x344);
    auto& gold = word(arisen + 0x348);
    auto& pawnXp = word(mainRva + 0x2C4);
    auto& pawnDcp = word(mainRva + 0x344);
    xp = 20;
    pawnDcp = 30;
    gold = dcp = pawnXp = UINT32_MAX - 1;
    word(0x14FA4B0) = dd1::imageBase + 0x5000;
    word(0x5000) = dd1::imageBase + 0x115BC60;
    word(0x5024) = 1;
    word(0x5030) = dd1::imageBase + 0x6000;
    word(0x6000) = dd1::imageBase + enemy;
    word(enemy + 0x40) = std::bit_cast<unsigned>(2.f);
    word(enemy + 0x5C) = std::bit_cast<unsigned>(1.f);
    setEnemyHp(enemy, 80.f, 400.f);
    word(actorRva(0) + 0x380) = dd1::imageBase + 0x1195D74;
    word(actorRva(0) + 0x384) = 42;
    word(actorRva(0) + 0x44) = std::bit_cast<unsigned>(2.f);
    constexpr ddcoop::NetId id{0, ddcoop::ActorKind::Enemy, 1};
    auto& peer = guests.front();
    if (!until([&] { return peer.climb.attached && peer.runner->status().enemySnapshotsReceived; }) ||
        peer.climb.targetEnemyNetId != id || peer.climb.localOffset.x != -.75f ||
        peer.climb.localOffset.y != 2.f || peer.climb.climberNetId.ownerPlayerId != 1) return false;
    const auto attached = peer.runner->status().climbStatesApplied;
    if (!until([&] { return peer.runner->status().climbStatesApplied > attached; })) return false;
    word(actorRva(0) + 0x44) = 0;
    if (!until([&] { return !peer.climb.attached; }) || peer.climb.targetEnemyNetId != id) return false;
    std::puts("PASS loopback climb attach, periodic offset and detach");
    // The guest's lethal hit writes synchronized HP on the host. Both host characters need credit.
    if (!peer.runner->submitLocalHitIntent(id, 42, 0, 80.f, {2.f, 0.f, 0.f}) ||
        !until([&] { return peer.reward.eventId && peer.loot.eventId; }) ||
        word(enemyInfo + 0x29C) || word(actorRva(1) + 4) != 0x4021 ||
        adapter.nativeKillCredited(id) || xp != 220 || pawnDcp != 80 || dcp != UINT32_MAX ||
        pawnXp != UINT32_MAX || gold != UINT32_MAX ||
        peer.reward.arisenXp != 200 || peer.reward.mainPawnXp != 200 || peer.reward.mainPawnDcp != 50 ||
        peer.reward.gold != 100 || peer.loot.lootTableId != 1 || peer.loot.position.x != 2.f ||
        peer.loot.eventId != peer.reward.eventId + 1 || !dd1::AdapterFixture::hasLoot(adapter, peer.loot.eventId))
        return false;
    // Wait for each throttled combat sample so rapid roster changes cannot
    // bypass the disappearance and teleport checks between two ticks.
    const auto observed = [&] { return dd1::AdapterFixture::hostObservedEnemy(adapter); };
    word(0x5024) = 0;
    if (!until([&] { return !observed(); })) return false;
    word(0x5024) = 1;
    word(enemy + 0x3DEC) = 0;
    if (!until(observed)) return false;
    word(0x5024) = 0;
    if (!until([&] { return !observed(); })) return false;
    // Only observed HP > 0 -> <= 0 counts as a kill; despawning must pay 0.
    word(0x5024) = 1;
    if (!until(observed)) return false;
    word(0x5024) = 0;
    word(actorRva(0) + 0x40) = std::bit_cast<unsigned>(82.f);
    if (!until([&] { return dd1::AdapterFixture::combatReset(adapter); })) return false;
    word(actorRva(0) + 0x40) = std::bit_cast<unsigned>(1.25f);
    word(actorRva(0) + 0x380) = word(actorRva(0) + 0x384) = 0;
    word(0x14FA4B0) = word(0x6000) = word(enemy + 0x40) = word(enemy + 0x5C) = 0;
    pump();
    return xp == 220 && pawnDcp == 80 && peer.runner->status().rewardsApplied == 1 &&
           peer.runner->status().lootDropsApplied == 1;
}

bool exerciseRuntime(dd1::Dd1CoopRuntime& runtime, const std::filesystem::path& dir,
                     dd1::Dd1CoopAdapter& adapter) {
    namespace hooks = dd1::dd1_hooks;
    const auto cmd = dir / L"dd1_coop_cmd.txt";
    const auto status = dir / L"dd1_coop_status.json";
    const auto enabled = dir / L"dd_coop_test_harness.enabled";
    const auto has = [&](std::string_view token) {
        std::ifstream file(status);
        const std::string json{std::istreambuf_iterator<char>(file), {}};
        return json.find(token) != json.npos;
    };
    const auto submit = [&](const std::string& line) {
        std::ofstream(cmd) << line << '\n';
        runtime.pollHarness();
    };
    const auto onTick = [](const auto& test) {
        bool passed{};
        hooks::fixtureTick = [&] { passed = test(); };
        fixtureCallback();
        hooks::fixtureTick = {};
        return passed;
    };
    const auto nativeCalls = [] {
        fixtureUpload(&uploadCalls, nullptr);
        fixturePayload(&payloadCalls);
        fixtureUpdate(&updateCalls, nullptr);
    };
    submit("test_gates");
    if (!std::filesystem::exists(cmd) || !has("\"testHarnessMode\":false") ||
        !has("\"audioVoiceEnabled\":false") || !has("\"transportMode\":\"none\"")) return false;
    std::ofstream(enabled).close();
    runtime.pollHarness();
    if (!has("\"steamCallbackTicks\":0") || !has("\"gatesOk\":true") ||
        !has("\"dinputKeyboardSeen\":false") || !has("\"sKeyboardSeen\":false") ||
        !has("\"sAppActive\":false")) return false;
    for (const auto* key : {"liveMotionWrites", "poseJitterCm", "motionDetourHits", "motionOverwrites",
                            "profilesApplied", "enemySnapshotsSent", "enemySnapshotsReceived",
                            "hitsApplied", "climbStatesApplied", "lootDropsApplied", "questsSynced",
                            "enemyDeathsApplied", "itemPickupsApplied", "rewardDupsApplied",
                            "worldStatesApplied", "dialogueEventsApplied"})
        if (!has(std::string("\"") + key + "\":0")) return false;
    nativeCalls();
    if (uploadCalls != 1 || payloadCalls != 1 || updateCalls != 1 || !callSave()) return false;

    std::uint16_t port{};
    {
        ddcoop::platform::UdpLoopbackTransport reserve;
        port = reserve.boundPort();
    }
    if (!port) return false;
    const auto host = "host_udp " + std::to_string(port);
    submit(host);
    fixtureCallback();
    if (!has("\"state\":\"Solo\"") || !has("backup_not_verified")) return false;
    submit(host + " synthetic");
    fixtureCallback();
    if (!has("\"state\":\"Active\"") || !has("\"backupVerifiedReal\":false")) return false;
    // Dismiss a native rental in a session whose initial guard has two IDs.
    word(mainRva + 2 * 0x1660 + 4) = 0;
    word(mainRva + 2 * 0x1660 + 0x7F4) = 0;
    word(mainRva + 2 * 0x1660 + 0x1590) = 0;
    if (!callSave()) return false;
    submit("status");
    if (!has("\"canonicalRentalsCount\":1") || !has("\"canonicalRentalIds\":[123]") ||
        !has("\"saveSanitizerPhase\":\"Idle\"") ||
        word(mainRva + 2 * 0x1660 + 4)) return false;
    submit("stop_coop");
    fixtureCallback();

    const auto backupsRoot = dir / "backups";
    const auto backup = backupsRoot / "initial";
    const auto manifest = backup / "manifest.json";
    const auto saves = dir / "saves";
    const auto save = saves / "remote" / "DDDA.sav";
    const auto copy = backup / "remote" / "DDDA.sav";
    std::filesystem::create_directories(copy.parent_path());
    std::filesystem::create_directories(save.parent_path());
    ddcoop::SaveManifest files;
    files.gameTag = "dd1";
    files.files.push_back({"remote/DDDA.sav", 3,
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"}); // SHA-256("abc")
    std::ofstream(manifest) << ddcoop::serializeManifestJson(files);
    const auto verify = "verify_backup \"" + manifest.string() + "\" \"" + saves.string() + "\"";
    std::ofstream(copy) << "abc";
    submit(verify);
    if (!has("missing file in live") || !has("\"backupVerifiedReal\":false")) return false;
    std::ofstream(save) << "abc";
    submit(verify);
    if (!has("\"backupVerifiedReal\":true")) return false;
    submit("verify_backup \"" + manifest.string() + "\" \"" + backup.string() + "\"");
    if (!has("\"backupVerifiedReal\":false") || !has("must be distinct")) return false;
    std::ofstream(copy) << "abd";
    submit(verify);
    if (!has("\"backupVerifiedReal\":false") || !has("SHA-256 mismatch in backup")) return false;
    std::ofstream(copy) << "abc";
    std::ofstream(save) << "abd";
    submit(verify);
    if (!has("\"backupVerifiedReal\":false") || !has("SHA-256 mismatch in live")) return false;
    std::ofstream(save) << "abc";
    std::ofstream(saves / "extra").close();
    submit(verify);
    if (!has("extra file")) return false;
    std::filesystem::remove(saves / "extra");
    // Exercise successful unquoted paths from a working directory with no
    // spaces in the relative path to the fixture, including the repo root.
    const auto relative = std::filesystem::relative(dir).string();
    if (!relative.empty() && relative.find_first_of(" \t") == relative.npos) {
        submit("verify_backup " + relative + "\\backups\\initial\\manifest.json " + relative + "\\saves");
        if (!has("\"backupVerifiedReal\":true")) return false;
    }
    submit(verify.substr(0, verify.size() - 1));
    if (!has("expected manifest path") || !has("\"backupVerifiedReal\":false")) return false;
    // Top-level remotecache.vdf is dynamic Steam metadata: ignore mismatches on it,
    // still fail on real save tampering, and reject manifests with only remotecache.vdf.
    ddcoop::SaveManifest withCache = files;
    withCache.files.push_back({"remotecache.vdf", 10,
        "0000000000000000000000000000000000000000000000000000000000000000"});
    std::ofstream(manifest) << ddcoop::serializeManifestJson(withCache);
    std::ofstream(backup / "remotecache.vdf") << "old-metadata";
    std::ofstream(saves / "remotecache.vdf") << "changed-steam-cloud-metadata";
    submit(verify);
    if (!has("\"backupVerifiedReal\":true") || !has("\"backupError\":\"\"")) return false;
    std::ofstream(save) << "abd";
    submit(verify);
    if (!has("\"backupVerifiedReal\":false") || !has("SHA-256 mismatch")) return false;
    std::ofstream(save) << "abc";
    withCache.files.push_back({"remote/remotecache.vdf", 3, files.files[0].sha256Hex});
    std::ofstream(manifest) << ddcoop::serializeManifestJson(withCache);
    std::ofstream(backup / "remote/remotecache.vdf") << "abc";
    std::ofstream(saves / "remote/remotecache.vdf") << "abc";
    submit(verify);
    if (!has("\"backupVerifiedReal\":true")) return false;
    std::ofstream(saves / "remote/remotecache.vdf") << "abd";
    submit(verify);
    if (!has("\"backupVerifiedReal\":false") || !has("SHA-256 mismatch in live: remote/remotecache.vdf"))
        return false;
    std::filesystem::remove(backup / "remote/remotecache.vdf");
    std::filesystem::remove(saves / "remote/remotecache.vdf");
    ddcoop::SaveManifest onlyCache;
    onlyCache.gameTag = "dd1";
    onlyCache.files.push_back({"remotecache.vdf", 10,
        "0000000000000000000000000000000000000000000000000000000000000000"});
    std::ofstream(manifest) << ddcoop::serializeManifestJson(onlyCache);
    submit(verify);
    if (!has("\"backupVerifiedReal\":false") || !has("manifest contains no save files")) return false;
    std::filesystem::remove(saves / "remotecache.vdf");
    std::filesystem::remove(backup / "remotecache.vdf");
    std::ofstream(manifest) << ddcoop::serializeManifestJson(files);
    submit(verify);
    if (!has("\"backupVerifiedReal\":true") || !has("\"backupError\":\"\"")) return false;
    std::puts("PASS distinct backup/live trees, quoted/unquoted paths, both digests and Steam cache filtering");
    auto& player = word(0x2000 + 0x99C);
    const auto originalPlayer = player;
    player = 0;
    std::memset(party(), 0, expectedSave.size());
    if (!adapter.canonicalRentalIds().empty()) return false;
    submit("inject_key 28");
    if (!keyboardTest() || !mtKeyboardTest()) return false;
    submit(host);
    fixtureCallback();
    if (!has("\"state\":\"Active\"") || !has("\"canonicalRentalsCount\":0") || !has("\"canonicalRentalIds\":[]") ||
        !has("\"dinputKeyboardSeen\":true") || !has("\"sKeyboardSeen\":true") ||
        !has("\"riftUploadsBlocked\":true") ||
        adapter.beginPartyWrite()) return false;
    if (!onTick([&] {
            ddcoop::CanonicalPartySnapshot blank;
            std::uint32_t voice{};
            std::int16_t pitch{};
            return !adapter.captureParty(blank, voice, pitch) &&
                   adapter.captureLocalProfile(ddcoop::ActorKind::Arisen).appearanceBlob.empty();
        })) return false;
    setupWorld();
    std::memcpy(expectedSave.data(), party(), expectedSave.size());
    if (adapter.beginPartyWrite() || std::memcmp(party(), expectedSave.data(), expectedSave.size())) return false;
    fixtureCallback();
    submit("status");
    if (!has("\"canonicalRentalsCount\":2") || adapter.capturedPlayerActor() != player) return false;
    word(actorRva(4)) = word(actorRva(0));
    player = dd1::imageBase + actorRva(4);
    if (adapter.beginPartyWrite()) return false;
    fixtureCallback();
    submit("status");
    if (!has("\"canonicalRentalsCount\":0") || adapter.capturedPlayerActor() || adapter.beginPartyWrite())
        return false;
    fixtureCallback();
    if (adapter.capturedPlayerActor() != player) return false;
    player = 0;
    fixtureCallback();
    if (adapter.capturedPlayerActor() || adapter.beginPartyWrite()) return false;
    player = originalPlayer;
    fixtureCallback();
    submit("status");
    std::puts("PASS title start, deferred capture, player replacement, unload and recapture");
    if (!has("\"state\":\"Active\"") || !has("\"riftUploadsBlocked\":true") ||
        !has("\"saveMode\":\"CoopIndividualSanitized\"") || !has("\"canonicalRentalsCount\":2") ||
        !has("\"worldActive\":true") || !has("\"localPos\":[1.25,0,0]") ||
        !has("\"localHp\":37") || !has("\"supportPawnsCount\":2")) return false;
    // Start the multiplayer fixture with Cmc1 present for voice profile exchange.
    submit("stop_coop");
    fixtureCallback();
    submit("verify_backup_default");
    if (!has("\"backupVerifiedReal\":true")) return false;
    submit(host);
    fixtureCallback();
    if (!has("\"transportMode\":\"udp\"") || !has("\"state\":\"Active\"")) return false;
    hooks::setSuppressedMain(reinterpret_cast<std::uintptr_t>(&updateCalls));
    nativeCalls();
    hooks::setSuppressedMain(0);
    const auto h = hooks::telemetry();
    if (uploadCalls != 1 || payloadCalls != 1 || updateCalls != 1 ||
        h.blockedRiftUploads != 2 || h.riftObserveCount != 4 || h.aiSuppressedTicks != 1) return false;
    // A native hire must survive this save and become the next swap baseline.
    constexpr unsigned rentalId = mainRva + 0x1660 + 0x1550 + 0x94;
    word(rentalId) = 456;
    word(mainRva + 0x1660 + 0x294) = 31;
    word(mainRva + 0x2C4) = 98765;
    ddcoop::PartySaveView nativeView;
    if (!adapter.readPartyView(nativeView) || nativeView.containsTransientCoopActor ||
        nativeView.serializedRentedPawnIds.size() != 2 || nativeView.serializedRentedPawnIds.front() != 456)
        return false;
    std::memcpy(expectedSave.data(), party(), expectedSave.size());
    PartyBytes live{};
    std::memcpy(live.data(), party(), live.size());
    word(sysRva) = 0;
    if (adapter.beginPartyWrite() || std::memcmp(party(), live.data(), live.size())) return false;
    word(sysRva) = dd1::imageBase + 0x115DB00;
    inspectParty = true;
    std::ofstream(cmd) << "status\n";
    if (!callSave() || !has("\"saveWriteInProgress\":true") ||
        !has("\"saveSanitizerPhase\":\"WriteInProgress\"") || !partyMatched ||
        std::memcmp(party(), live.data(), live.size())) return false;
    inspectParty = false;
    std::puts("PASS native rental replacement preserved during and after serialization");
    submit("status");
    if (!has("\"saveWriteInProgress\":false") || !has("\"saveSanitizerPhase\":\"Idle\"") ||
        !has("\"saveObserveCount\":3") || !has("\"backupVerifiedReal\":false")) return false;
    std::array<Guest, 3> guests;
    for (unsigned slot : {2u, 3u}) setupMotion(slot, 123);
    // In 4P the session seats are P1, P4, P2, P3. P3 occupies X on the host.
    guests[1].position = {-10.75f, 0.f, 0.f};
    const auto waitFor = [&](const std::string& field, bool requireWrites = false) {
        const auto deadline = GetTickCount64() + 3000;
        do {
            fixtureCallback();
            for (auto& peer : guests) {
                if (peer.runner) peer.runner->tick(GetTickCount64());
            }
            submit("status");
            if (has("\"state\":\"Active\"") && has(field) &&
                (!requireWrites || (!has("\"liveTransformWrites\":0,") &&
                 word(actorRva(2) + 0x40) == std::bit_cast<unsigned>(7.f) &&
                 word(actorRva(3) + 0x40) == std::bit_cast<unsigned>(7.f)))) return true;
            Sleep(5);
        } while (GetTickCount64() < deadline);
        return false;
    };
    for (unsigned i = 0; i < guests.size(); ++i) {
        auto& peer = guests[i];
        peer.id = adapter.build();
        ddcoop::SessionRunnerConfig config;
        config.isHost = false;
        config.hostPeerId = ddcoop::platform::UdpLoopbackTransport::makeLoopbackPeerId(port);
        config.playerName = "Guest" + std::to_string(i + 2);
        config.pawnName = "TestPawn";
        peer.runner = std::make_unique<ddcoop::CoopSessionRunner>(peer.udp, peer, config);
        if (!peer.runner->start(GetTickCount64(), true, {}) ||
            !waitFor("\"activeHumanCount\":" + std::to_string(i + 2))) return false;
    }
    if (!has("\"spawnedPuppets\":3") || !has("\"usesExtraPuppetX\":true") ||
        !has("\"localMainPawnMode\":\"ParkedGhostSpeaker\"")) return false;
    if (!waitFor("\"mainPawnParkedLive\":true") || word(actorRva(1) + 4) != 0x4021 ||
        word(mainRva + 0x294) != 11 || word(mainRva + 0x298) != 42) return false;
    auto& mainActor = word(0x2000 + 0x9A0);
    const auto parkedActor = mainActor;
    mainActor = 0;
    fixtureCallback();
    mainActor = parkedActor;
    fixtureCallback();
    if (!adapter.drawRestorePending() || word(actorRva(1) + 4) != 0x4021) return false;
    const auto suppressed = hooks::telemetry().aiSuppressedTicks;
    fixtureUpdate(reinterpret_cast<void*>(dd1::imageBase + actorRva(1)), nullptr);
    if (hooks::telemetry().aiSuppressedTicks != suppressed + 1) return false;
    if (!waitFor("\"liveTransformWrites\":", true)) return false;
    if (has("\"liveMotionWrites\":0,") || word(actorRva(2) + 0x384) != 0x0002007B ||
        word(actorRva(3) + 0x384) != 0x0002007B) return false;
    std::puts("PASS loopback motion replication to E2/E3 and liveMotionWrites telemetry");
    // Both support actors have received guest poses. The serializer must
    // see the complete native party, including same-ID changes to HP/XP.
    constexpr unsigned first = mainRva + 0x1660, second = mainRva + 2 * 0x1660;
    const auto saveNativeParty = [&] {
        std::memcpy(expectedSave.data(), party(), expectedSave.size());
        partyMatched = false;
        inspectParty = true;
        const bool saved = callSave();
        inspectParty = false;
        submit("status");
        return saved && partyMatched && !std::memcmp(party(), expectedSave.data(), expectedSave.size()) &&
               has("\"saveSanitizerPhase\":\"Idle\"") && has("\"activeHumanCount\":4");
    };
    for (unsigned record : {first, second}) {
        word(record + 0x29C) = std::bit_cast<unsigned>(12.f);
        word(record + 0x2C4) = 654321;
        word(record + 0x1550) = 0xABCD1234;
        word(record + 0x1658) = 0xDEADBEEF;
    }
    if (!saveNativeParty()) return false;
    word(rentalId) = 789;
    word(second + 4) = 0;
    word(second + 0x7F4) = 0;
    word(second + 0x1590) = 0;
    if (!adapter.readPartyView(nativeView) || nativeView.containsTransientCoopActor ||
        nativeView.serializedRentedPawnIds != std::vector<std::uint32_t>{789} ||
        !saveNativeParty() || !has("\"canonicalRentalIds\":[789]")) return false;
    word(rentalId) = 456;
    word(second + 4) = 1;
    word(second + 0x7F4) = 3;
    word(second + 0x15E4) = 654;
    if (!saveNativeParty() || !has("\"canonicalRentalIds\":[456,654]")) return false;
    if (!adapter.beginPartyWrite()) return false;
    std::swap(word(rentalId), word(second + 0x15E4));
    if (!adapter.readPartyView(nativeView) || nativeView.containsTransientCoopActor ||
        nativeView.serializedRentedPawnIds != std::vector<std::uint32_t>{654, 456} ||
        !adapter.endPartyWrite() || word(rentalId) != 654 || word(second + 0x15E4) != 456) return false;
    std::swap(word(rentalId), word(second + 0x15E4));
    if (!saveNativeParty()) return false;
    std::puts("PASS 4P guest poses preserve vanilla rental hires, dismissal, HP, XP and full record tails");

    // Simulate actual record edits separately. Change every excluded byte
    // except the identity fields so an overlong swap is visible mid-save.
    for (unsigned i = 1; i <= 2; ++i) {
        const unsigned offset = i * 0x1660;
        auto* record = static_cast<std::byte*>(party()) + offset;
        dd1::AdapterFixture::markRecordEdited(adapter, i - 1);
        word(mainRva + offset) = 0x88000000 + i;
        word(mainRva + offset + 0x154C) = 0x99000000 + i;
        std::memset(record + 0x1550, 0x80 + static_cast<int>(i), 0x110);
        word(mainRva + offset + 0x1590) = 0;
        word(mainRva + offset + 0x15E4) = i == 1 ? 456u : 654u;
        std::memcpy(expectedSave.data() + offset + 0x1550, record + 0x1550, 0x110);
    }
    std::memcpy(live.data(), party(), live.size());
    ddcoop::PartySaveView unsanitized;
    if (!adapter.readPartyView(unsanitized) || !unsanitized.containsTransientCoopActor) return false;
    inspectParty = true;
    partyMatched = false;
    if (!callSave() || !partyMatched || std::memcmp(party(), live.data(), live.size())) return false;
    inspectParty = false;
    submit("status");
    if (!has("\"saveSanitizerPhase\":\"Idle\"")) return false;
    std::puts("PASS Cmc2/3 [0,1550) swap and restore, untouched Cmc1 and +1550..165F including +1658 pointers");
    for (unsigned i : {2u, 3u}) {
        const auto actor = actorRva(i);
        if (word(actor + 0x40) != std::bit_cast<unsigned>(7.f) ||
            word(actor + 0x48) != std::bit_cast<unsigned>(9.f) ||
            word(actor + 0x4C) != 0x12345678 || word(actor + 0x54) != std::bit_cast<unsigned>(1.f))
            return false;
    }
    if (!waitFor("\"extraPuppetPos\":[-10.75,0,0]") || !has("\"extraPuppetActive\":true") ||
        !has("\"extraPuppetName\":\"Guest3\"")) return false;
    submit("voice_emote 6");
    fixtureCallback();
    const auto hostVoice = runtime.overlaySnapshot();
    if (!has("\"voiceGrantsApplied\":1") || !has("\"speakerLabel\":\"Arisen (Rook)\"") ||
        !has("\"directionCue\":\"[Self]\"") || !has("\"voiceTypeId\":11,\"pitchQ8\":42") ||
        !has("\"remainingMs\":") || hostVoice.subtitles.size() != 1 || hostVoice.subtitles[0].ownerPlayerId != 1 ||
        hostVoice.subtitles[0].fromLiveAiPawn || hostVoice.subtitles[0].speakerPos.x != 1.25f ||
        hostVoice.subtitles[0].expiresAtMs - hostVoice.subtitles[0].createdAtMs != 4500) return false;
    if (!guests[1].runner->submitLocalVoiceIntent(ddcoop::VoiceTriggerClass::CriticalWarning,
            ddcoop::VoicePriority::Critical, 42) || !waitFor("\"voiceGrantsApplied\":2")) return false;
    const auto remote = runtime.overlaySnapshot();
    if (remote.subtitles.size() != 2 || remote.subtitles.back().ownerPlayerId != 3 ||
        remote.subtitles.back().fromLiveAiPawn || remote.subtitles.back().directionCue != "[Left 12m]" ||
        !has("\"directionCue\":\"[Left 12m]\"") || !has("\"audibleVoiceCount\":0")) return false;
    if (!combatTest(guests, adapter)) return false;
    submit("status");
    if (!has("\"rewardsApplied\":1") || !has("\"lootDropsApplied\":1") || !has("\"hitsApplied\":1") ||
        !has("\"enemyDeathsApplied\":1")) return false;
    std::puts("PASS 4P lethal hit, parked Cmc1 and Arisen saturation, loot, disappearance and teleport guard");
    guests.back().runner->stop(GetTickCount64());
    if (!waitFor("\"activeHumanCount\":3") || !has("\"spawnedPuppets\":2") ||
        !has("\"usesExtraPuppetX\":false") || !has("\"localMainPawnMode\":\"LiveAI\"") ||
        word(actorRva(1) + 4) != 0x4821) return false;
    submit("set_host_speaks_3p 1");
    fixtureCallback();
    if (!has("\"hostSpeaksIn3P\":true") || !runtime.overlaySnapshot().hostSpeaksIn3P) return false;
    submit("set_host_speaks_3p 0");
    fixtureCallback();
    if (!has("\"hostSpeaksIn3P\":false") || !has("\"extraPuppetActive\":false")) return false;
    std::puts("PASS 4P Host P1 Cmc1 voice, X spatial subtitles, TTL and 3P host voice toggle");
    std::puts("PASS live slots, XYZ/XYZW, preserved +4C, Draw after missing tick, Main Pawn voice and AI suppression");
    submit(verify);
    if (!has("\"backupVerifiedReal\":true")) return false;
    if (!onTick([&] {
            auto& flags = word(actorRva(1) + 4);
            flags = 0x4021;
            if (!adapter.parkMainPawn(true)) return false;
            flags |= 0x800;
            if (!adapter.parkMainPawn(false) || flags != 0x4021) return false;
            flags |= 0x800;
            return adapter.parkMainPawn(true) && flags == 0x4021;
        })) return false;
    submit("stop_coop");
    fixtureCallback();
    nativeCalls();
    if (!has("\"state\":\"Solo\"") || !has("\"riftUploadsBlocked\":false") ||
        !has("\"canonicalRentalIds\":[456,654]") || !has("\"canonicalRentalsCount\":2") ||
        !has("\"backupVerifiedReal\":false") || adapter.capturedPlayerActor() ||
        word(actorRva(1) + 4) != 0x4821 || adapter.drawRestorePending() ||
        uploadCalls != 2 || payloadCalls != 2 || updateCalls != 2) return false;
    submit(verify);
    if (!has("\"backupVerifiedReal\":true")) return false;
    submit("join_udp " + std::to_string(port) + " 2");
    fixtureCallback();
    if (!has("\"state\":\"Handshake\"") || !has("\"isHost\":false")) return false;
    std::ofstream(cmd) << "quit\n";
    if (!callSave()) return false;
    submit("status");
    if (!has("\"state\":\"Handshake\"")) return false;
    const auto logged = [&](std::string_view event, bool once = false) {
        std::ifstream log(dir / "fixture.log");
        const std::string lines{std::istreambuf_iterator<char>(log), {}};
        const auto first = lines.find(event);
        return first != lines.npos && (!once || lines.find(event, first + event.size()) == lines.npos);
    };
    if (!logged("event=dd1_dinput_keyboard_created") || !logged("event=dd1_dinput_read mode=state") ||
        !logged("event=dd1_dinput_read mode=data") || !logged("event=dd1_skeyboard_active", true) ||
        !logged("event=dd1_skeyboard_inject ", true) ||
        !logged("event=dd1_skeyboard_inject dik=28 mtKey=173 fallback=0")) return false;
    if (!logged("event=harness_quit_deferred_save_active") || logged("event=harness_quit_requested"))
        return false;
    for (unsigned i = 0; i < 5; ++i) fixtureCallback();
    auto& busy = *reinterpret_cast<BYTE*>(dd1::imageBase + 0x14D8C3F);
    busy = 1;
    fixtureCallback();
    submit("status");
    if (!has("\"state\":\"Handshake\"") || !has("\"crunchWorkerBusy\":true") ||
        !has("\"saveWriteInProgress\":true")) return false;
    busy = 0;
    for (unsigned i = 0; i < 9; ++i) fixtureCallback();
    submit("status");
    if (!has("\"state\":\"Handshake\"") || logged("event=harness_quit_requested")) return false;
    fixtureCallback();
    if (!has("\"state\":\"Solo\"") || !has("\"errors\":[\"backup_not_verified\"]") ||
        !logged("event=harness_quit_requested")) return false;
    std::puts("PASS save and stop clear backup verification, quit waits for ten consecutive idle ticks");

    const auto ui = dir / "dd1_coop_ui_cmd.txt";
    const auto sendUi = [&](const std::string& line, bool file) {
        if (file) std::ofstream(ui) << line << '\n';
        else if (!runtime.enqueueUserCommand(line)) return false;
        runtime.pollHarness();
        fixtureCallback();
        return !std::filesystem::exists(ui);
    };
    const auto leaks = ddcoop::platform::SteamLegacyLobby::wrongThreadLeakCount();
    // Even a harness-enabled game must reject privileged commands from the UI.
    for (const auto& line : std::vector<std::string>{"quit", "inject_key 28", host + " synthetic",
                                                  "voice_test 6", "test_gates", "dump"}) {
        if (runtime.enqueueUserCommand(line) || !sendUi(line, true) ||
            dd1::dinput_inject::hasActiveInjection()) return false;
    }
    for (unsigned i = 0; i < 12; ++i) fixtureCallback();
    if (!logged("event=harness_quit_requested", true) || runtime.overlaySnapshot().state != "Solo" ||
        logged("event=harness_dump_requested")) return false;
    std::filesystem::remove(enabled);
    const auto countAutoBackups = [&] {
        size_t count = 0;
        if (!std::filesystem::exists(backupsRoot)) return count;
        for (const auto& entry : std::filesystem::directory_iterator(backupsRoot)) {
            if (entry.is_directory() && entry.path().filename().string().starts_with("auto_dd1_")) ++count;
        }
        return count;
    };
    const auto dirtyMarker = dir / "dd1_coop_dirty_session.marker";
    // UI host_steam with modified live save auto-creates a verified backup and starts lobby creation.
    mock::reset();
    std::ofstream(save, std::ios::binary | std::ios::trunc) << "new-save-after-load";
    if (!sendUi("host_steam", true)) { std::puts("FAIL auto-backup sendUi host_steam"); return false; }
    if (!sendUi("status", false)) { std::puts("FAIL auto-backup status"); return false; }
    if (!mock::steam.result || !runtime.overlaySnapshot().backupVerifiedReal ||
        countAutoBackups() != 1 || !has("\"testHarnessMode\":false") ||
        !has("\"steamState\":\"creating\"") ||
        ddcoop::platform::SteamLegacyLobby::wrongThreadLeakCount() != leaks) {
        std::printf("FAIL auto-backup checks result=%d verified=%d count=%zu leaks=%llu/%llu\n",
                    mock::steam.result ? 1 : 0, runtime.overlaySnapshot().backupVerifiedReal ? 1 : 0,
                    countAutoBackups(),
                    static_cast<unsigned long long>(ddcoop::platform::SteamLegacyLobby::wrongThreadLeakCount()),
                    static_cast<unsigned long long>(leaks));
        return false;
    }
    if (!sendUi("stop_coop", false) || runtime.overlaySnapshot().state != "Solo") {
        std::puts("FAIL auto-backup stop_coop");
        return false;
    }
    // Dirty marker on disk blocks auto-backup for both F5 and host_steam.
    std::ofstream(save, std::ios::binary | std::ios::trunc) << "dirty-modified-save";
    std::ofstream(dirtyMarker, std::ios::binary | std::ios::trunc) << "ddcoop-dirty-v1";
    const auto beforeDirty = countAutoBackups();
    if (!sendUi("verify_backup_default", false) || runtime.overlaySnapshot().backupVerifiedReal ||
        countAutoBackups() != beforeDirty || !sendUi("host_steam", true) ||
        runtime.overlaySnapshot().backupVerifiedReal || countAutoBackups() != beforeDirty ||
        runtime.overlaySnapshot().state != "Solo") {
        std::puts("FAIL dirty-marker auto-backup block");
        return false;
    }
    std::filesystem::remove(dirtyMarker);
    // Once clean, verify_backup_default auto-backs up and allows normal UDP.
    if (!sendUi("verify_backup_default", false) || !runtime.overlaySnapshot().backupVerifiedReal ||
        countAutoBackups() != beforeDirty + 1 ||
        !sendUi(host, true) || !sendUi("set_audio_voice 1", false) || !sendUi("status", false) ||
        !has("\"transportMode\":\"udp\"") || !has("\"state\":\"Active\"") ||
        !has("\"audioVoiceEnabled\":false")) {
        std::puts("FAIL post-dirty verify_backup_default + UDP");
        return false;
    }
    // Restore original fixture save so later explicit verify_backup checks match backups/initial.
    std::ofstream(save, std::ios::binary | std::ios::trunc) << "abc";
    std::ofstream(enabled).close();
    runtime.pollHarness();
    fixtureCallback();
    std::filesystem::remove(enabled);
    runtime.pollHarness();
    fixtureCallback();
    if (runtime.overlaySnapshot().state != "Active") return false;
    std::puts("PASS UI privilege isolation, Steam backup gate, config defaults and normal UDP across mode changes");

    // Trigger combat once and interrupt it with a low-health warning.
    word(0x14FA4B0) = dd1::imageBase + 0x5000;
    word(0x5000) = dd1::imageBase + 0x115BC60;
    word(0x5024) = 1;
    word(0x5030) = dd1::imageBase + 0x6000;
    word(0x6000) = dd1::imageBase + 0x7000;
    word(0x705C) = std::bit_cast<unsigned>(1.f);
    // Automatic voice checks run every 250 ms. Pump until the next grant or timeout.
    const auto waitForSubtitles = [&](size_t count) {
        const auto deadline = GetTickCount64() + 1500;
        do {
            fixtureCallback();
            auto view = runtime.overlaySnapshot();
            if (view.subtitles.size() >= count || GetTickCount64() >= deadline) return view;
            Sleep(5);
        } while (true);
    };
    volatile auto& hp = word(sysRva + 0xA76D0 + 0x29C);
    hp = std::bit_cast<unsigned>(30.f);
    const auto atThreshold = waitForSubtitles(1);
    if (atThreshold.subtitles.size() != 1 ||
        atThreshold.subtitles.front().trigger != ddcoop::VoiceTriggerClass::CombatCallout) {
        std::puts("FAIL combat edge at 30 percent HP");
        return false;
    }
    hp = std::bit_cast<unsigned>(29.f);
    const auto automatic = waitForSubtitles(2);
    hp = std::bit_cast<unsigned>(37.f);
    word(0x6000) = 0;
    fixtureCallback();
    if (automatic.subtitles.size() != 2 || !automatic.subtitles[0].fromLiveAiPawn ||
        automatic.subtitles[0].trigger != ddcoop::VoiceTriggerClass::CombatCallout ||
        automatic.subtitles[1].trigger != ddcoop::VoiceTriggerClass::CriticalWarning) return false;
    word(0x14FA4B0) = 0;
    word(0x705C) = 0;
    if (!sendUi("stop_coop", false) || !runtime.overlaySnapshot().subtitles.empty()) return false;
    std::ofstream(enabled).close();
    submit(host + " synthetic");
    fixtureCallback();
    if (runtime.overlaySnapshot().state != "Active") return false;
    std::filesystem::remove(enabled);
    runtime.pollHarness();
    fixtureCallback();
    if (runtime.overlaySnapshot().state != "Solo") return false;
    std::ofstream(enabled).close();
    std::puts("PASS automatic combat and critical voice edges, subtitle cleanup and harness-only auto-stop");

    if (!onTick([&] {
            ddcoop::CanonicalPartySnapshot baseline;
            std::uint32_t voice{};
            std::int16_t pitch{};
            auto& raw = word(mainRva + 0x298);
            const auto original = raw;
            raw = std::bit_cast<unsigned>(-40000);
            const bool lower = adapter.captureParty(baseline, voice, pitch) && voice == 11 && pitch == INT16_MIN;
            raw = 40000;
            const bool upper = adapter.captureParty(baseline, voice, pitch) && pitch == INT16_MAX;
            raw = original;
            adapter.resetParty();
            return lower && upper;
        })) return false;
    mock::reset();
    auto& steam = mock::steam;
    const auto join = "join_steam " + std::to_string(mock::room);
    submit(join);
    fixtureCallback();
    if (steam.result || !steam.callbacks.empty() || runtime.overlaySnapshot().message != "backup_not_verified")
        return false;
    submit("verify_backup_default");
    submit(join);
    fixtureCallback();
    if (!steam.result || !has("\"steamState\":\"joining\"")) return false;
    steam.deliver(mock::LobbyEnter{mock::room, 0, false, 2});
    fixtureCallback();
    if (!steam.callbacks.empty() || runtime.overlaySnapshot().steamState != "failed") return false;
    submit("verify_backup_default");
    submit("host_steam");
    fixtureCallback();
    if (!steam.result || !has("\"steamState\":\"creating\"")) return false;
    if (!callSave()) return false;
    steam.deliver(mock::LobbyCreated{1, mock::room});
    fixtureCallback();
    if (!steam.callbacks.empty() || steam.leaves != 1 || runtime.overlaySnapshot().state != "Solo" ||
        runtime.overlaySnapshot().message != "backup_not_verified") return false;
    std::puts("PASS signed Cmc1 pitch limits and pending Steam request invalidation on save");
    mock::reset();
    std::filesystem::remove(enabled);
    if (!sendUi("verify_backup_default", true) || !sendUi("host_steam", false) || !steam.result) return false;
    steam.deliver(mock::LobbyCreated{1, mock::room});
    steam.emit(mock::LobbyChatUpdate{mock::room, mock::buddy, mock::buddy, 1});
    steam.emit(mock::GameLobbyJoinRequested{mock::room + 1, mock::buddy});
    fixtureCallback();
    const auto lobby = runtime.overlaySnapshot();
    if (lobby.transportMode != "steam" || lobby.steamState != "in_lobby" || lobby.steamLobbyId != mock::room ||
        lobby.steamMembersCount != 2 || lobby.state != "Active" || lobby.pendingInviteLobbyId != mock::room + 1 ||
        steam.metadata["version"] != "2" || steam.metadata["dd_coop_ver"] != "2" ||
        !steam.connected.contains(mock::buddy)) return false;
    if (!sendUi("invite_steam", false) || steam.invites != 1) return false;
    steam.roster = {mock::me};
    steam.emit(mock::LobbyChatUpdate{mock::room, mock::buddy, mock::buddy, 2});
    fixtureCallback();
    if (runtime.overlaySnapshot().steamMembersCount != 1 || !steam.connected.empty()) return false;
    std::ofstream(enabled).close();
    submit("stop_coop");
    fixtureCallback();
    if (steam.leaves != 1 || !steam.callbacks.empty() || !has("\"transportMode\":\"none\"")) return false;

    steam.roster = {mock::buddy, mock::me};
    steam.add("SteamAPI_ISteamNetworking_SendP2PPacket",
        [](void*, ddcoop::PeerId peer, const void*, std::uint32_t size, int, int) {
            CHECK(dd1::dd1_hooks::gameThreadActive() && peer == mock::buddy && size > 0);
            ++mock::steam.sends;
            return true;
        });
    submit("verify_backup_default");
    submit(join);
    fixtureCallback();
    if (!steam.result) return false;
    steam.deliver(mock::LobbyEnter{mock::room, 0, false, 1});
    fixtureCallback();
    if (!steam.sends || runtime.overlaySnapshot().state != "Handshake") return false;
    steam.emit(mock::LobbyChatUpdate{mock::room, mock::buddy, mock::buddy, 2});
    fixtureCallback();
    if (steam.leaves != 2 || !steam.callbacks.empty() || runtime.overlaySnapshot().state != "Solo" ||
        ddcoop::platform::SteamLegacyLobby::wrongThreadLeakCount() != leaks) return false;
    std::puts("PASS mock Steam create, metadata, invites, membership, join failure, guest handshake and host exit");

    // Inject samples directly during the verified tick, bypassing interpolation.
    submit(host + " synthetic");
    if (!onTick([&] {
            const auto handle = adapter.spawnPuppet({}, ddcoop::LocalEngineSlot::E2_SupportPawn1);
            if (!handle) return false;
            ddcoop::ActorStateSample sample{};
            sample.position = {17.f, 18.f, 19.f};
            sample.rotation = {0.f, 0.f, 3.f, 4.f};
            sample.flags = 2;
            const auto before = adapter.worldStatus().liveTransformWrites;
            const auto position = word(actorRva(2) + 0x40);
            adapter.applyState(handle, sample);
            if (adapter.worldStatus().liveTransformWrites != before || word(actorRva(2) + 0x40) != position)
                return false;
            sample.flags = 1;
            sample.rotation = {0.f, 0.f, 0.f, 0.00001f};
            adapter.applyState(handle, sample);
            sample.rotation.w = std::numeric_limits<float>::infinity();
            adapter.applyState(handle, sample);
            if (adapter.worldStatus().liveTransformWrites != before || word(actorRva(2) + 0x40) != position)
                return false;
            sample.rotation = {0.f, 0.f, 3.f, 4.f};
            adapter.applyState(handle, sample);
            adapter.despawnPuppet(handle);
            return adapter.worldStatus().liveTransformWrites == before + 1 &&
                   word(actorRva(2) + 0x40) == std::bit_cast<unsigned>(17.f) &&
                   word(actorRva(2) + 0x58) == std::bit_cast<unsigned>(0.6f) &&
                   word(actorRva(2) + 0x5C) == std::bit_cast<unsigned>(0.8f);
        })) return false;
    std::puts("PASS hidden and invalid samples rejected, non-unit quaternion normalized");
    if (!onTick([&] { return puppetUpdateTest(adapter); })) return false;
    std::puts("PASS uCmc slot 8 updates visible puppets before pose override and skips parked Main Pawn");
    if (!onTick([&] { return stageMismatchTest(adapter); })) return false;
    std::puts("PASS DifferentArea blocks teleport and clears the previous pose override");
    if (!onTick([&] { return missingSupportTest(adapter); })) return false;
    std::puts("PASS missing uCmc[2] reports MissingSupportPawn and clears the previous pose override");
    if (!onTick([&] { return motionTest(adapter); })) return false;
    std::puts("PASS motion vptr, bounded per-slot velocity, locomotion, E2/E3 flags, deduplication and X isolation");
    if (!onTick([&] { return motionBoundsTest(adapter); })) return false;
    std::puts("PASS uModel::findMotion/rMotionList::getMotion bounds, unmounted bank, 0xFFFF and null entries");
    if (!onTick([&] { return motionDetourAndPoseTest(adapter); })) return false;
    submit("status");
    if (has("\"poseJitterCm\":0,") || has("\"motionDetourHits\":0,") ||
        has("\"motionOverwrites\":0,") || has("\"liveMotionWrites\":0,")) return false;
    std::puts("PASS pre/post pose writes, cMotion::setMotionNo detour substitution, pass-through, poseJitterCm and motionOverwrites telemetry");
    if (!onTick([&] { return profileTest(adapter); })) return false;
    std::puts("PASS DD1P profile bounds, both rental tails, repeated saves and despawn restore");
    if (!onTick([&] { return metadataProfileTest(adapter); })) return false;
    std::puts("PASS metadata-only DD1P retains gear IDs above 0xFFFF without editing native records");
    // C1 regression: save during player-actor replacement with an active DD1P edit must restore canonical bytes.
    {
        constexpr unsigned cmc2App = mainRva + 0x1660 + 0x24;
        const std::uint32_t origApp = word(cmc2App);
        std::memcpy(expectedSave.data(), party(), expectedSave.size());
        ddcoop::ActorHandle c1Handle = ddcoop::kInvalidActorHandle;
        if (!onTick([&] {
                auto p = adapter.captureLocalProfile(ddcoop::ActorKind::Arisen);
                if (p.appearanceBlob.size() != 48) return false;
                const std::uint32_t patchedVal = origApp == 777u ? 778u : 777u;
                std::memcpy(p.appearanceBlob.data() + 8, &patchedVal, sizeof(patchedVal));
                c1Handle = adapter.spawnPuppet({}, ddcoop::LocalEngineSlot::E2_SupportPawn1);
                return c1Handle && adapter.applyRemoteProfile(c1Handle, p) &&
                       dd1::AdapterFixture::edited(adapter, 0) && word(cmc2App) == patchedVal;
            })) return false;
        word(actorRva(4)) = word(actorRva(0));
        player = dd1::imageBase + actorRva(4);
        inspectParty = true;
        partyMatched = false;
        const bool saved = callSave();
        inspectParty = false;
        if (!saved || !partyMatched || word(cmc2App) != origApp || dd1::AdapterFixture::edited(adapter, 0))
            return false;
        player = originalPlayer;
        if (!onTick([&] {
                adapter.despawnPuppet(c1Handle);
                return true;
            })) return false;
        if (adapter.capturedPlayerActor() != originalPlayer) return false;
    }
    std::puts("PASS C1 regression: save during player replacement restores active DD1P edit");
    if (!onTick([&] { return enemyTest(adapter); })) return false;
    std::puts("PASS enemy slot validation, pose lanes, damage mirror and attached climb positioning");
    if (!onTick([&] { return wave2EnemyAndHudTest(adapter); })) return false;
    std::puts("PASS Wave 2 archetype+distance pairing, enemy interpolation, applyEnemyKilled, live host hit delta and HUD HP/downed");
    if (!onTick([&] { return progressionTest(adapter); })) return false;
    std::puts("PASS reward preflight, saturated Arisen and parked Cmc1 credits, loot and quest stages");
    // A different live identity in a controlled slot must never be overwritten.
    dd1::AdapterFixture::markRecordEdited(adapter, 0);
    word(rentalId) = 789;
    if (!adapter.beginPartyWrite() || word(rentalId) != 789 || !adapter.readPartyView(unsanitized) ||
        !unsanitized.containsTransientCoopActor || !adapter.endPartyWrite() || word(rentalId) != 789)
        return false;
    word(rentalId) = 456;
    std::memcpy(expectedSave.data(), party(), expectedSave.size());
    word(mainRva + 0x1660 + 0x294) = 777;
    inspectParty = breakRestore = true;
    partyMatched = false;
    if (!callSave() || !partyMatched) return false;
    inspectParty = breakRestore = false;
    word(sysRva) = dd1::imageBase + 0x115DB00;
    submit("status");
    if (!has("\"saveSanitizerPhase\":\"Faulted\"") || !has("\"riftUploadsBlocked\":true") ||
        !dd1::AdapterFixture::discardedWrite(adapter) || adapter.beginPartyWrite()) return false;
    word(mainRva + 0x1660 + 0x294) = 888;
    if (!callSave() || word(mainRva + 0x1660 + 0x294) != 888) return false;
    const auto marker = dir / "dd1_coop_dirty_session.marker";
    const auto faultLatched = [&] {
        return has("\"saveSanitizerPhase\":\"Faulted\"") && has("\"riftUploadsBlocked\":true") &&
               std::filesystem::exists(marker);
    };
    const auto recoverAndRestart = [&] {
        submit("recover_fault");
        if (!std::filesystem::exists(marker)) return false; // Monitor only queued recovery.
        fixtureCallback();
        if (std::filesystem::exists(marker) || !logged("event=dd1_recover_fault ok=true") ||
            !has("\"state\":\"Solo\"") || !has("\"saveSanitizerPhase\":\"Idle\"") ||
            !has("\"riftUploadsBlocked\":false") || !has("\"saveMode\":\"VanillaSinglePlayer\"")) return false;
        submit(host);
        fixtureCallback();
        return has("\"state\":\"Active\"") && has("\"saveSanitizerPhase\":\"Idle\"") &&
               has("\"riftUploadsBlocked\":true") && std::filesystem::exists(marker);
    };
    submit(verify);
    submit("recover_fault");
    fixtureCallback();
    if (!has("\"backupVerifiedReal\":true") || !faultLatched() || !logged("event=dd1_recover_fault ok=false"))
        return false;
    submit("stop_coop");
    fixtureCallback();
    if (!has("\"state\":\"Solo\"") || !faultLatched()) return false;
    submit("recover_fault");
    fixtureCallback();
    if (!has("\"backupVerifiedReal\":false") || !faultLatched()) return false;
    submit(verify);
    if (!has("\"backupVerifiedReal\":true")) return false;
    busy = 1;
    submit("recover_fault");
    fixtureCallback();
    busy = 0;
    fixtureCallback();
    submit("status");
    if (!faultLatched()) return false;
    // A verified backup alone cannot release the gates if cleanup fails.
    const HANDLE held = CreateFileW(marker.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (held == INVALID_HANDLE_VALUE) return false;
    submit("recover_fault");
    fixtureCallback();
    CloseHandle(held);
    if (!faultLatched() || !recoverAndRestart()) return false;
    std::puts("PASS fault retained until stop, real backup verification, marker cleanup and clean restart");

    submit("stop_coop");
    fixtureCallback();
    if (!has("\"state\":\"Solo\"") || std::filesystem::exists(marker)) return false;
    std::ofstream(marker, std::ios::binary) << "ddcoop-";
    submit(verify);
    if (!has("\"backupVerifiedReal\":true")) return false;
    submit(host);
    fixtureCallback();
    if (!has("\"state\":\"Solo\"") || !has("Could not arm save guard") ||
        !has("\"backupVerifiedReal\":false") || std::filesystem::file_size(marker) != 7) return false;
    submit(verify);
    if (!has("\"backupVerifiedReal\":true") || !recoverAndRestart()) return false;
    submit("stop_coop");
    fixtureCallback();
    mock::reset();
    submit("verify_backup_default");
    submit("host_steam");
    fixtureCallback();
    if (!steam.result) return false;
    steam.deliver(mock::LobbyCreated{1, mock::room});
    fixtureCallback();
    if (runtime.overlaySnapshot().state != "Active") return false;
    std::puts("PASS truncated dirty marker blocks entry until verified recovery and clean restart");
    std::filesystem::remove(save);
    std::filesystem::remove(save.parent_path());
    std::filesystem::remove(saves);
    std::filesystem::remove(copy);
    std::filesystem::remove(copy.parent_path());
    std::filesystem::remove(manifest);
    std::filesystem::remove(backup);
    std::filesystem::remove_all(backupsRoot);

    // Re-latch a fault to exercise monitor shutdown independently of recovery.
    breakRestore = true;
    if (!callSave()) return false;
    breakRestore = false;
    word(sysRva) = dd1::imageBase + 0x115DB00;
    submit("status");
    if (!faultLatched()) return false;
    if (!onTick([&] { return adapter.parkMainPawn(true) && word(actorRva(1) + 4) == 0x4021; }))
        return false;
    std::atomic<bool> drained{};
    std::thread monitor([&] {
        runtime.shutdown();
        drained = true;
    });
    while (!drained) {
        fixtureCallback();
        Sleep(1);
    }
    monitor.join();
    if (!steam.callbacks.empty() || steam.leaves != 1 ||
        ddcoop::platform::SteamLegacyLobby::wrongThreadLeakCount() != leaks) return false;
    if (word(actorRva(1) + 4) != 0x4821 || adapter.drawRestorePending()) return false;
    if (!has("\"saveSanitizerPhase\":\"Faulted\"") || !has("\"riftUploadsBlocked\":true") ||
        !std::filesystem::exists(dir / "dd1_coop_dirty_session.marker")) return false;
    std::puts("PASS identity mismatch skipped, failed restore discarded buffers, fault retained through monitor stop");
    return callbackCalls == hooks::telemetry().steamCallbackTicks;
}

bool runtimeTest(const wchar_t* executable, const std::filesystem::path& root) {
    const auto dir = root / ("dd1_fixture_" + std::to_string(GetCurrentProcessId()));
    if (!std::filesystem::create_directory(dir)) return false;
    auto* image = VirtualAlloc(nullptr, 0x1500000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!image) return false;
    dd1::imageBase = reinterpret_cast<std::uintptr_t>(image);
    setupWorld();
    bool ok{};
    {
        dd1::Log log((dir / "fixture.log").c_str());
        dd1::dinput_inject::setLogger(&log);
        dd1::Dd1CoopAdapter adapter(executable, log);
        ddcoop::platform::CoopUserConfig config;
        config.backupManifestPath = (dir / "backups" / "initial" / "manifest.json").string();
        config.liveSaveDir = (dir / "saves").string();
        config.playerName = "Arisen";
        config.pawnName = "Rook";
        config.audioVoiceEnabled = true;
        config.nativeMotionWrites = true;
        config.nativeAppearanceWrites = true;
        config.enemySyncEnabled = true;
        config.combatSyncEnabled = true;
        if (!ddcoop::platform::saveCoopUserConfig(dir / "dd1_coop_config.json", config)) return false;
        dd1::Dd1CoopRuntime runtime(adapter, log, dir);
        fixtureRuntime = &runtime;
        dd1::HookManager manager;
        ok = dd1::dd1_hooks::installFixtures(manager, log, runtime, {
            std::bit_cast<void*>(&fixtureSave), std::bit_cast<void*>(&fixtureUpload),
            std::bit_cast<void*>(&fixturePayload), std::bit_cast<void*>(&fixtureUpdate),
            std::bit_cast<void*>(&fixtureKeyboardUpdate), std::bit_cast<void*>(&fixtureSetMotionNo),
            std::bit_cast<void*>(&fixtureCallback)}) &&
            exerciseRuntime(runtime, dir, adapter);
        ok = dd1::dd1_hooks::disableAndDrain() && manager.shutdownHooks() && ok;
        dd1::dinput_inject::setLogger(nullptr);
        fixtureRuntime = nullptr;
    }
    dd1::imageBase = 0;
    VirtualFree(image, 0, MEM_RELEASE);
    if (!ok) {
        std::wprintf(L"FAIL x86 runtime fixture: %ls\n", dir.c_str());
        return false;
    }
    std::filesystem::remove_all(dir / "backups");
    for (const auto* name : {"fixture.log", "dd_coop_test_harness.enabled", "dd1_coop_status.json",
                             "dd1_coop_config.json", "dd1_coop_dirty_session.marker"})
        std::filesystem::remove(dir / name);
    std::filesystem::remove(dir);
    std::puts("PASS synthetic x86 detours, saves, gates, status, UDP 1/2/3/4/3P, host/guest voice, stop, join and deferred quit");
    return true;
}

bool binaryTest(const wchar_t* path) {
    std::ifstream input(std::filesystem::path(path), std::ios::binary | std::ios::ate);
    const std::streamoff length = input.tellg();
    if (length < dd1::textFileOffset + dd1::textSize || length > 256 * 1024 * 1024) return false;
    std::vector<std::uint8_t> bytes(static_cast<size_t>(length));
    if (!input.seekg(0).read(reinterpret_cast<char*>(bytes.data()),
                             static_cast<std::streamsize>(length)) ||
        ddcoop::toHex(ddcoop::sha256(std::as_bytes(std::span(bytes)))) !=
            ddcoop::kDd1ExpectedExeSha256Hex) return false;
    const auto text = dd1::Bytes(bytes).subspan(dd1::textFileOffset, dd1::textSize);
    const auto branchesTo = [&](unsigned va, unsigned target) {
        const auto site = text.subspan(va - 0x401000, 5);
        unsigned displacement{};
        std::memcpy(&displacement, site.data() + 1, 4);
        return (site[0] == 0xE8 || site[0] == 0xE9) && va + 5 + displacement == target;
    };
    // This pinned PE maps .rdata at RVA F9D000, file offset F9C200.
    const auto tableSlot = [&](unsigned table, unsigned slot) {
        std::uint32_t value{};
        std::memcpy(&value, bytes.data() + (table - 0x139D000) + 0xF9C200 + 4 * slot, 4);
        return value;
    };
    if (tableSlot(0x1559918, 5) != 0x40FAA0 || tableSlot(0x15E8468, 3) != 0xB53490 ||
        tableSlot(0x15E90D0, 3) != 0xB55DE0 || tableSlot(0x15EA430, 3) != 0xC28C30 ||
        tableSlot(0x142BBC0, 3) != 0xDECD50 || tableSlot(0x142A428, 3) != 0xDB76E0 ||
        !branchesTo(0xB534A2, 0xFFB130) || !branchesTo(0xB55DF2, 0xFFB130) ||
        !branchesTo(0xC28C30, 0xFFB130) || !branchesTo(0xFFB142, 0xEA6A80) ||
        !branchesTo(0xEA6A92, 0xDECD50) || !branchesTo(0xDECD62, 0xDB76E0) ||
        dd1::uniqueOffset(text, "8B 41 04 C1 E8 0B 24 01 C3") != 0xDB7540u - 0x401000 ||
        dd1::uniqueOffset(text, "80 7C 24 04 00 74 0A 81 49 04 00 08 00 00 C2 04 00 "
                                "81 61 04 FF F7 FF FF C2 04 00") != 0x436D50u - 0x401000 ||
        dd1::uniqueOffset(text, "8B 44 24 04 3B 81 34 01 00 00 73 15 8B 89 38 01 00 00 "
                                "8D 04 40 83 7C 81 04 00 74 05 B0 01 C2 04 00 32 C0 C2 04 00") !=
            0x01057110u - 0x401000) return false;
    std::puts("PASS Phase 2B worker slot 5, actor/coord/unit reflection slots, Draw accessors and cMotion::hasMotion");
    for (const auto& sig : dd1::signatures) {
        if (!dd1::resolve(text, 0x400000, sig)) {
            std::printf("FAIL %s %s\n", sig.name, sig.slot ? "slot" : "MtDTI");
            return false;
        }
    }
    const auto checkSite = [&](const dd1::Signature& sig, const char* phase) {
        if (!dd1::dd1_hooks::verifySite(text, 0x400000, sig)) {
            std::printf("FAIL Phase %s %s\n", phase, sig.name);
            return false;
        }
        auto& byte = bytes[dd1::textFileOffset + sig.siteRva - dd1::textRva];
        byte ^= 1;
        const bool rejected = !dd1::dd1_hooks::verifySite(text, 0x400000, sig);
        byte ^= 1;
        if (!rejected) return false;
        auto& operand = bytes[dd1::textFileOffset + sig.siteRva - dd1::textRva + sig.operand];
        operand ^= 1;
        const bool operandRejected = !dd1::dd1_hooks::verifySite(text, 0x400000, sig);
        operand ^= 1;
        if (!operandRejected) return false;
        std::printf("PASS Phase %s %s %08X %.*s\n", phase, sig.name, 0x400000 + sig.siteRva,
                    static_cast<int>(sig.pattern.size()), sig.pattern.data());
        return true;
    };
    for (const auto& sig : dd1::phase2Signatures) {
        const bool keyboard = sig.siteRva == dd1::keyboardUpdateRva || sig.siteRva == dd1::notifyKeyCallRva;
        const bool motion = sig.siteRva == dd1::modelMotionRva || sig.siteRva == dd1::setMotionNoRva;
        const auto* phase = keyboard || motion ? "2C" : (&sig < dd1::phase2Signatures + 7 ? "2A" : "2B");
        if (!checkSite(sig, phase)) return false;
        if (motion) {
            auto wrong = sig;
            wrong.targetRva ^= 1;
            if (dd1::dd1_hooks::verifySite(text, 0x400000, wrong)) return false;
        }
    }
    if (!checkSite(dd1::sPadFocusCheck, "2C")) return false;
    // Changing a masked byte leaves the pattern intact, but must fail resolution.
    const auto& first = dd1::signatures[0];
    bytes[dd1::textFileOffset + first.siteRva - dd1::textRva + first.operand] ^= 1;
    if (!dd1::uniqueOffset(text, first.pattern) || dd1::resolve(text, 0x400000, first)) return false;
    std::printf("PASS SHA-256 and %zu Phase 1A/1B + %zu Phase 2A/2B/2C unique sites and operands\n",
                std::size(dd1::signatures), std::size(dd1::phase2Signatures) + 1);
    return true;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    {
        const dd1::OverlaySnapshot defaults{};
        for (const char* role : defaults.slotRoles) {
            if (!role || std::string_view(role) != "Empty") return 1;
        }
        if (defaults.state != "Solo" || defaults.transportMode != "none" ||
            defaults.steamState != "idle" || defaults.mainPawnMode != "Live AI") return 1;
        std::puts("PASS OverlaySnapshot non-null default fields");
    }
    if (!parserTests()) return 1;
    const auto host = std::filesystem::absolute(argv[0]);
    const auto dll = host.parent_path() / L"games/dd1_coop/dinput8.dll";
    if (!exportTest(dll)) return 2;
    std::puts("PASS scanner boundary, overlap and parser tests, x86 DirectInput8Create export");
    if (!candidateTest(dll)) return 6;
    if (argc == 2 && std::wstring_view(argv[1]) == L"--proxy-smoke") {
        return monitorTest(dll) && proxyTest(dll, host) ? 0 : 4;
    }
    if (argc == 2 && (!binaryTest(argv[1]) || !runtimeTest(argv[1], host.parent_path()))) return 3;
    if (argc > 2) return 5;
    return 0;
}
