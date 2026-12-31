#pragma once

#include "signatures.generated.hpp"

#include <array>
#include <iterator>
#include <windows.h>

namespace dd1 {
#ifdef DD1_SIG_TEST
inline std::uintptr_t imageBase{}; // The standalone harness supplies a private image.
#else
inline constexpr std::uintptr_t imageBase = 0x400000;
#endif

inline constexpr unsigned keyboardUpdateRva = 0x009F40E0;
inline constexpr unsigned keyboardCurrOffset = 0x120;
inline constexpr unsigned notifyKeyCallRva = 0x009F4160;
inline constexpr unsigned notifyKeyRva = 0x00089E50;
inline constexpr unsigned sInputSlotRva = 0x014D1034;
inline constexpr unsigned sAppSlotRva = 0x014D0F50;
inline constexpr unsigned sAppActiveOffset = 0x2566;
// The pinned executable has A1 one byte before the absolute sApp operand.
inline constexpr Signature sPadFocusCheck{
    "sPad_sApp_active", false, 0x00009F39, 1, sAppSlotRva, 0, 0,
    "A1 50 0F 8D 01 55 89 97 20 23 00 00 89 8F 1C 23 00 00 80 B8 66 25 00 00 01"};
static_assert(sPadFocusCheck.siteRva + sPadFocusCheck.operand == 0x00009F3A);

class Log final {
public:
    explicit Log(const wchar_t* path) noexcept;
    ~Log();
    Log(const Log&) = delete;
    Log& operator=(const Log&) = delete;
    void write(const char* format, ...) const noexcept;
private:
    HANDLE file_;
};

// Worker-local history. Only an object change or a resolution transition is
// interesting between explicit snapshots.
class ManagerSlot final {
public:
    void sample(const Log& log, const Signature& sig, std::uintptr_t base,
                std::uintptr_t address, bool snapshot) noexcept;
    bool resolved() const noexcept { return previousResolved_; }
private:
    std::uintptr_t previousObject_{};
    bool previousResolved_{};
    bool sampled_{};
};

// A failed read or a partially constructed player never re-arms the snapshot.
class CandidateLayout final {
public:
    bool pollWorld(std::uintptr_t base) noexcept;
    static void dump(const Log& log, std::uintptr_t base) noexcept;
private:
    bool worldActive_{};
};

class Probe final {
public:
    explicit Probe(const Log& log) : log_(log) {}
    bool resolveAll();
    void sample(bool snapshot) noexcept;
    bool managersReady() const noexcept;
private:
    const Log& log_;
    std::uintptr_t base_{};
    std::array<std::uintptr_t, std::size(signatures)> targets_{};
    std::array<ManagerSlot, std::size(signatures)> slots_{};
    CandidateLayout candidates_;
    bool resolved_{};
};
} // namespace dd1
