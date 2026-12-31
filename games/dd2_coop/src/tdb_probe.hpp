#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string_view>

namespace ddcoop::dd2 {

bool openLog(const std::filesystem::path& path);
void logLine(std::string_view message) noexcept;

// Only advance on UpdateBehavior. Never retain managed objects across callbacks.
class TdbProbe {
public:
    void tick(const std::filesystem::path& root, bool refresh);

private:
    std::ofstream index_;
    std::ofstream sigFile_;
    uint32_t cursor_{};
    uint32_t names_{};
    uint32_t sigCursor_{};
    uint32_t sigMethods_{};
    uint32_t sigFields_{};
    uint64_t nextProbeMs_{};
    bool indexFinished_{};
    bool sigsFinished_{};
};

} // namespace ddcoop::dd2
