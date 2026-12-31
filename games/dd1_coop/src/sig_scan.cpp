#include "sig_scan.hpp"
#include "signatures.generated.hpp"

#include <charconv>
#include <cstring>
#include <vector>

namespace dd1 {
std::optional<size_t> uniqueOffset(Bytes text, std::string_view pattern) {
    struct FixedByte { size_t offset; std::uint8_t value; };
    std::vector<FixedByte> fixed;
    size_t length = 0;
    constexpr std::string_view ws = " \t\r\n";
    for (;;) {
        const auto first = pattern.find_first_not_of(ws);
        if (first == pattern.npos) break;
        pattern.remove_prefix(first);
        const auto token = pattern.substr(0, pattern.find_first_of(ws));
        if (length >= text.size() || token.size() != 2) return {};
        if (token != "??") {
            std::uint8_t byte{};
            const char* end = token.data() + 2;
            const auto result = std::from_chars(token.data(), end, byte, 16);
            if (result.ec != std::errc{} || result.ptr != end) return {};
            fixed.push_back({length, byte});
        }
        ++length;
        pattern.remove_prefix(2);
    }
    if (fixed.empty()) return {};
    const auto anchor = fixed.front();
    const size_t last = text.size() - length;
    std::optional<size_t> found;
    for (size_t pos = 0; pos <= last; ++pos) {
        const auto hit = static_cast<const std::uint8_t*>(
            std::memchr(text.data() + pos + anchor.offset, anchor.value, last - pos + 1));
        if (!hit) break;
        pos = static_cast<size_t>(hit - text.data()) - anchor.offset;
        bool match = true;
        for (const auto& b : fixed) {
            if (text[pos + b.offset] != b.value) {
                match = false;
                break;
            }
        }
        if (match) {
            if (found) return {}; // Reject a second hit, even if it overlaps.
            found = pos;
        }
    }
    return found;
}

std::optional<std::uintptr_t> resolve(Bytes text, std::uintptr_t base, const Signature& sig) {
    static_assert(sizeof(std::uintptr_t) == 4);
    const auto hit = uniqueOffset(text, sig.pattern);
    if (!hit || sig.siteRva < textRva || *hit != sig.siteRva - textRva) return {};
    const auto tail = text.subspan(*hit);
    std::uintptr_t value{};
    if (sig.operand > tail.size() || tail.size() - sig.operand < sizeof(value)) return {};
    std::memcpy(&value, tail.data() + sig.operand, sizeof(value));
    if (value < base || value - base != sig.targetRva) return {};
    return value;
}
} // namespace dd1
