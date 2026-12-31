#pragma once

#include "dd1_probe.hpp"
#include "ddcoop/game_adapter.hpp"
#include "hook_manager.hpp"

#ifdef DD1_SIG_TEST
#include <functional>
#endif

namespace dd1 {
class Dd1CoopRuntime;
inline constexpr unsigned modelMotionRva = 0x00BFB690;
inline constexpr unsigned motionOffset = 0x380;
inline constexpr unsigned setMotionNoRva = 0x00C570B0;

// resolve() validates a unique site and its embedded operand. Only siteRva
// selects an entry point. The first five sites plus cMotion_setMotionNo are detoured directly.
inline constexpr Signature phase2Signatures[]{
    {"sSave_serialize", false, 0x964C0, 4, 0x14FA4D4, 0, 0,
     "53 55 8B 2D D4 A4 8F 01 57 8D BD 7C 01 00 00 BB 05 00 00 00 6A 01 68 50"},
    {"rift_upload_task", false, 0x69AB0, 4, 0x15A79AC, 0, 0,
     "53 56 57 68 AC 79 9A 01 8B F9 E8 61 C3 88 00 8B 0D C8 79 9A 01 8B 10 8B"},
    {"rift_payload_prep", false, 0x89E700, 7, 0x14D0CC4, 0, 0,
     "55 8B EC 83 E4 F8 A1 C4 0C 8D 01 8B 0D BC A4 8F 01 81 EC 64 04 00 00 53"},
    {"uCmc_update", false, 0x753650, 15, 0xDC1D, 0, 0,
     "55 8B EC 83 E4 F8 83 EC 0C 55 56 57 8B E9 E8 1D DC 00 00 8B 8D A4 26 00 00"},
    {"sKeyboard_update", false, keyboardUpdateRva, 9, keyboardCurrOffset, 0, 0,
     "83 EC 18 53 55 56 57 8D B9 20 01 00 00"},
    {"sInput_notifyKey_caller", false, notifyKeyCallRva, 1, 0xFF695CEB, 0, 0,
     "E8 EB 5C 69 FF"},
    {"SteamAPI_RunCallbacks_caller", false, 0x1DDEB, 7, 0xF9D464, 0, 0,
     "F3 0F 11 45 74 FF 15 64 D4 39 01 8B CD E8 93 1C 9A 00 8B 8D DC C1 01 00"},
    {"crunch_worker", false, 0xFAA0, 33, 0x14D8C3F, 0, 0,
     "83 EC 08 8D 04 24 50 8B 41 7C 8D 54 24 08 52 8B 51 78 50 8B 41 74 52 8B 51 70 "
     "50 8B 41 6C 52 C6 05 ?? ?? ?? ?? 01"},
    {"crunch_done", false, 0xFAE9, 15, 0x14D8C3F, 0, 0,
     "89 0D 38 8C 8D 01 C6 05 3C 8C 8D 01 01 C6 05 3F 8C 8D 01 00"},
    {"crunch_handoff", false, 0xFBD0, 45, 0x14D8C3F, 0, 0,
     "8B 0D B4 8B 8D 01 53 33 DB 3B CB 74 0D 8B 01 8B 10 53 FF D2 89 1D B4 8B 8D 01 "
     "56 68 40 8C 8D 01 88 1D 3C 8C 8D 01 68 80 00 00 00 88 1D 3F 8C 8D 01"},
    {"crunch_vtable", false, 0xFC33, 2, 0x1159918, 0, 0,
     "C7 06 18 99 55 01 C7 46 6C 15 00 00 00 89 46 70 C7 46 74 00 00 08 00"},
    {"uCoord_mPos", false, 0x9ECDE8, 12, 0x1158374, 0, 0,
     "8D 53 40 8B CF 89 47 04 C7 44 24 10 74 83 55 01 C7 44 24 14 14 00 00 06 "
     "89 5C 24 18 89 54 24 1C 89 74 24 20 89 74 24 24 89 74 24 28 89 74 24 2C "
     "89 74 24 30 89 74 24 34 E8 CB A5 F0 FF"},
    {"uCoord_mQuat", false, 0x9ECF88, 12, 0x102BC38, 0, 0,
     "8D 53 50 8B CF 89 47 04 C7 44 24 10 38 BC 42 01 C7 44 24 14 16 00 00 06 "
     "89 5C 24 18 89 54 24 1C 89 74 24 20 89 74 24 24 89 74 24 28 89 74 24 2C "
     "89 74 24 30 89 74 24 34 E8 2B A4 F0 FF"},
    {"uUnit_Draw", false, 0x9B7805, 36, 0x36D50, 0, 0,
     "C7 44 24 10 FC A3 42 01 C7 44 24 14 03 00 80 00 89 5C 24 18 C7 44 24 1C "
     "40 75 DB 00 89 74 24 20 C7 44 24 24 50 6D 43 00"},
    {"uModel_mMotion", false, modelMotionRva, 14, motionOffset, 0, 0,
     "89 41 20 8B 57 04 89 50 24 89 47 04 8D 83 80 03 00 00 8B CF C7 44 24 20 B0 A9 43 01"},
    {"cMotion_setMotionNo", false, setMotionNoRva, 18, 0x1161738, 0, 0,
     "66 8B 44 24 04 66 83 49 06 02 F3 0F 10 41 40 0F 2E 05 38 17 56 01 0F B7 51 06 "
     "66 89 41 04 9F F3 0F 11 41 44 F6 C4 44 7B 0A 81 CA 00 01 00 00 66 89 51 06 C2 04 00"},
};

namespace dd1_hooks {
struct Telemetry {
    bool hooksArmed, steamHookArmed, saveWriteInProgress, riftUploadsBlocked;
    ddcoop::SaveMode saveMode;
    DWORD gameThreadId;
    std::uint64_t saveObserveCount, riftObserveCount, blockedRiftUploads, aiSuppressedTicks, steamCallbackTicks;
    std::uint64_t motionDetourHits, motionOverwrites, motionWrites;
    double poseJitterCm;
};

bool verifySite(Bytes text, std::uintptr_t base, const Signature& sig);
bool installPhase2Hooks(HookManager&, std::uintptr_t base, const Log&, Dd1CoopRuntime&);
bool tryInstallSteamCallbackHook(HookManager&, const Log&) noexcept;
// The monitor waits for pending game-thread restoration before disabling hooks.
bool disableAndDrain() noexcept;
bool hooksArmed() noexcept;
bool steamHookArmed() noexcept;
bool gameThreadActive() noexcept;
bool isCrunchWorkerBusy() noexcept;
bool isSaveWriteInProgress() noexcept;
Telemetry telemetry() noexcept;
void setRiftBlocked(bool blocked) noexcept;
void setSaveMode(ddcoop::SaveMode mode) noexcept;
inline void setSaveSanitized(bool sanitized) noexcept {
    setSaveMode(sanitized ? ddcoop::SaveMode::CoopIndividualSanitized : ddcoop::SaveMode::VanillaSinglePlayer);
}
void setSuppressedMain(std::uintptr_t main) noexcept;
struct PuppetPoseOverride {
    std::uintptr_t actor{};
    ddcoop::Vec3 pos{};
    ddcoop::Quat rot{};
    bool active{};
    std::uint16_t motionNo{};
    bool applyMotion{};
};
void setPuppetPose(unsigned index, const PuppetPoseOverride& pose) noexcept;
void clearPuppetPoses() noexcept;
#ifdef DD1_SIG_TEST
inline std::function<void()> fixtureTick;
bool installFixtures(HookManager&, const Log&, Dd1CoopRuntime&, const std::array<void*, 7>& entries);
#endif
} // namespace dd1_hooks
} // namespace dd1
