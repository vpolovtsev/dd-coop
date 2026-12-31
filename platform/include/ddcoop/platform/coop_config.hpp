#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace ddcoop::platform {

struct CoopUserConfig {
    std::string backupManifestPath;
    std::string liveSaveDir;
    std::string playerName;
    std::string pawnName;
    bool hostSpeaksIn3P{false};
    bool audioVoiceEnabled{true};
    bool nativeMotionWrites{};
    bool nativeAppearanceWrites{};
    bool enemySyncEnabled{};
    bool combatSyncEnabled{};
};

// Loads a flat JSON user configuration file. Rejects missing, oversized (>16 KB),
// NUL-containing, or malformed files.
std::optional<CoopUserConfig> loadCoopUserConfig(const std::filesystem::path& path);

// Atomically writes a flat JSON user configuration file (temp file + MoveFileExW).
bool saveCoopUserConfig(const std::filesystem::path& path, const CoopUserConfig& cfg);

} // namespace ddcoop::platform
