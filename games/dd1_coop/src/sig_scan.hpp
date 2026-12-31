#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace dd1 {
struct Signature {
    const char* name;
    bool slot;
    unsigned siteRva;
    unsigned operand;
    unsigned targetRva;
    unsigned vtableRva;
    unsigned derivedVtableRva;
    std::string_view pattern;
};

using Bytes = std::span<const std::uint8_t>;
std::optional<size_t> uniqueOffset(Bytes text, std::string_view pattern);
std::optional<std::uintptr_t> resolve(Bytes text, std::uintptr_t base, const Signature& sig);
} // namespace dd1
