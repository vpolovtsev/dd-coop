#pragma once

#include <cstdint>
#include <guiddef.h>

namespace dd1 {
class Log;

namespace dinput_inject {
void setHarnessEnabled(bool enabled) noexcept;
void setLogger(const Log* log) noexcept;
bool injectKey(std::uint8_t dik, std::uint32_t durationMs) noexcept;
bool hasActiveInjection() noexcept;
bool sAppActive() noexcept;
bool keyboardSeen() noexcept;
void applyToMtKeyboard(void* sKeyboard) noexcept;
bool sKeyboardSeen() noexcept;
void* wrapDirectInput8A(void* realObj, REFIID iid) noexcept;
} // namespace dinput_inject
} // namespace dd1
