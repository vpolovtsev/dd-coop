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

struct BackupSnapshotResult {
    bool ok{false};
    std::filesystem::path manifestPath;
    size_t filesBackedUp{0};
    std::string error;
};

// Resolves the rolling auto-backup root directory from an existing manifest path.
// If the manifest lives under <root>/initial_vanilla/<game>/manifest.json, returns <root>.
// Otherwise returns <manifest>.parent_path().parent_path().
std::filesystem::path resolveAutoBackupRoot(const std::filesystem::path& existingManifestPath);

// Snapshots liveDir into a new unique auto_<gameTag>_<YYYYMMDDTHHMMSSZ> directory
// inside backupRootDir, writes schema-1 manifest.json, and verifies both trees with
// verifyBackupPair. Fails closed on reparse points, nested/equivalent directories,
// empty live dirs, or verification failure (deleting the partial snapshot dir).
// After success, prunes older auto_<gameTag>_* sibling dirs beyond maxAutoBackups.
BackupSnapshotResult createVerifiedLiveBackup(const std::filesystem::path& backupRootDir,
                                              const std::filesystem::path& liveDir,
                                              std::string_view expectedGameTag,
                                              size_t maxAutoBackups = 5);

} // namespace ddcoop::platform
