#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

namespace ddcoop::platform {

struct BackupVerifyResult {
    bool ok{false};
    size_t backupFilesChecked{0};
    size_t liveFilesChecked{0};
    std::string error;
};

// Verifies BOTH the backup directory (manifestPath.parent_path()) AND liveDir
// against manifestPath (schema 1, matching expectedGameTag).
// Skips ONLY top-level "remotecache.vdf" in both dirs, and manifest.json itself
// ONLY in the backup dir when filesystem::equivalent(manifestPath, entry).
// Fails closed on reparse points, path traversal, duplicates, empty-after-filter
// manifests, missing/extra files, equivalent backup/live dirs, or any size/SHA-256
// mismatch in EITHER tree.
BackupVerifyResult verifyBackupPair(const std::filesystem::path& manifestPath,
                                    const std::filesystem::path& liveDir,
                                    std::string_view expectedGameTag);

} // namespace ddcoop::platform
