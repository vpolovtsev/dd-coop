#include "ddcoop/platform/backup_verifier.hpp"
#include "ddcoop/save_guard.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <limits>
#include <span>
#include <unordered_map>
#include <vector>

namespace ddcoop::platform {
namespace {

namespace fs = std::filesystem;

std::string lowerAscii(std::string value) {
    for (auto& ch : value) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return value;
}

bool isRegularNoReparse(const fs::path& path) noexcept {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES &&
           !(attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

bool isDirectoryNoReparse(const fs::path& path) noexcept {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES &&
           (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
           !(attrs & FILE_ATTRIBUTE_REPARSE_POINT);
}

bool readBinaryFile(const fs::path& path, std::string& bytes) {
    if (!isRegularNoReparse(path)) return false;
    std::error_code ec;
    const auto sz = fs::file_size(path, ec);
    if (ec || sz > static_cast<uintmax_t>((std::numeric_limits<std::streamsize>::max)())) {
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    bytes.resize(static_cast<size_t>(sz));
    if (sz == 0) {
        return in.peek() == std::char_traits<char>::eof() && !in.bad();
    }
    return in.read(bytes.data(), static_cast<std::streamsize>(sz)) &&
           in.peek() == std::char_traits<char>::eof() && !in.bad();
}

std::string verifyOneTree(
    const fs::path& root,
    const fs::path& manifestPath,
    const std::unordered_map<std::string, const SaveFileEntry*>& baseExpected,
    bool allowManifestSelf,
    size_t& checkedOut) {
    checkedOut = 0;
    if (!isDirectoryNoReparse(root)) {
        return allowManifestSelf ? "invalid backup directory" : "invalid live save directory";
    }
    auto expected = baseExpected;
    std::string bytes;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        const auto& entryPath = it->path();
        const DWORD attrs = GetFileAttributesW(entryPath.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
            return std::string("reparse point or unreadable entry in ") +
                   (allowManifestSelf ? "backup directory" : "live save directory");
        }
        if (attrs & FILE_ATTRIBUTE_DIRECTORY) continue;

        const auto key = lowerAscii(entryPath.lexically_relative(root).generic_string());
        if (key == "remotecache.vdf") continue;

        const auto expIt = expected.find(key);
        if (expIt == expected.end()) {
            if (allowManifestSelf && key == "manifest.json") {
                std::error_code eqEc;
                if (fs::equivalent(manifestPath, entryPath, eqEc) && !eqEc) {
                    continue;
                }
            }
            return std::string("extra file in ") +
                   (allowManifestSelf ? "backup: " : "live: ") + key;
        }
        if (!readBinaryFile(entryPath, bytes)) {
            return std::string("read failed in ") +
                   (allowManifestSelf ? "backup: " : "live: ") + key;
        }
        if (bytes.size() != expIt->second->sizeBytes) {
            return std::string("size mismatch in ") +
                   (allowManifestSelf ? "backup: " : "live: ") + key;
        }
        Sha256Digest digest{};
        if (!fromHex(expIt->second->sha256Hex, digest) ||
            sha256(std::as_bytes(std::span(bytes))) != digest) {
            return std::string("SHA-256 mismatch in ") +
                   (allowManifestSelf ? "backup: " : "live: ") + key;
        }
        expected.erase(expIt);
        ++checkedOut;
    }
    if (ec) {
        return std::string("directory traversal failed in ") +
               (allowManifestSelf ? "backup directory" : "live save directory");
    }
    if (!expected.empty()) {
        return std::string("missing file in ") +
               (allowManifestSelf ? "backup: " : "live: ") + expected.begin()->first;
    }
    return {};
}

bool hasReparseAncestor(const fs::path& path) noexcept {
    fs::path cur = path;
    while (!cur.empty()) {
        const DWORD attrs = GetFileAttributesW(cur.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
            return true;
        }
        const fs::path parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return false;
}

bool pathsNestedOrEqual(const fs::path& a, const fs::path& b) {
    std::error_code ecA, ecB;
    const fs::path normA = fs::weakly_canonical(a, ecA);
    const fs::path normB = fs::weakly_canonical(b, ecB);
    if (ecA || ecB) return true;
    const auto isAncestorOrEqual = [](const fs::path& ancestor, const fs::path& descendant) {
        fs::path cur = descendant;
        for (;;) {
            if (lowerAscii(cur.lexically_normal().generic_string()) ==
                lowerAscii(ancestor.lexically_normal().generic_string())) {
                return true;
            }
            const fs::path parent = cur.parent_path();
            if (parent == cur) break;
            cur = parent;
        }
        return false;
    };
    if (isAncestorOrEqual(normA, normB) || isAncestorOrEqual(normB, normA)) {
        return true;
    }
    std::error_code eqEc;
    if (fs::exists(a, eqEc) && !eqEc && fs::exists(b, eqEc) && !eqEc) {
        const bool same = fs::equivalent(a, b, eqEc);
        if (eqEc || same) return true;
    }
    return false;
}

std::string currentUtcStamp(std::string& isoOut) {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
    gmtime_s(&utc, &t);
    char stamp[32]{};
    char iso[32]{};
    std::strftime(stamp, sizeof(stamp), "%Y%m%dT%H%M%SZ", &utc);
    std::strftime(iso, sizeof(iso), "%Y-%m-%dT%H:%M:%SZ", &utc);
    isoOut = iso;
    return stamp;
}

bool writeBinaryFileNoReparse(const fs::path& path, const std::string& bytes) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES &&
        (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        return false;
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    if (!bytes.empty()) {
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    out.flush();
    return static_cast<bool>(out);
}

bool isSafeRelative(const fs::path& rel) {
    if (rel.empty() || rel.has_root_path() || rel.is_absolute()) return false;
    for (const auto& part : rel) {
        if (part == "..") return false;
    }
    const auto str = rel.generic_string();
    return !str.empty() && str != "." && str.find('\0') == std::string::npos;
}

bool startsWithAsciiInsensitive(std::string_view value, std::string_view prefix) noexcept {
    if (value.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        char a = value[i];
        char b = prefix[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

} // namespace

BackupVerifyResult verifyBackupPair(const fs::path& manifestPath,
                                    const fs::path& liveDir,
                                    std::string_view expectedGameTag) {
    BackupVerifyResult result{};
    try {
        if (manifestPath.empty() || liveDir.empty()) {
            result.error = "empty manifest or live save directory path";
            return result;
        }
        const fs::path backupDir = manifestPath.parent_path();
        if (backupDir.empty()) {
            result.error = "manifest has no parent backup directory";
            return result;
        }
        if (!isDirectoryNoReparse(backupDir)) {
            result.error = "invalid backup directory";
            return result;
        }
        if (!isDirectoryNoReparse(liveDir)) {
            result.error = "invalid live save directory";
            return result;
        }
        std::error_code eqEc;
        const bool sameDir = fs::equivalent(backupDir, liveDir, eqEc);
        if (eqEc) {
            result.error = "failed to compare backup and live save directories";
            return result;
        }
        if (sameDir) {
            result.error = "backup directory and live save directory must be distinct";
            return result;
        }

        std::string bytes;
        if (!readBinaryFile(manifestPath, bytes)) {
            result.error = "manifest read failed";
            return result;
        }
        SaveManifest manifest;
        std::string parseError;
        if (!parseManifestJson(bytes, manifest, parseError)) {
            result.error = "manifest parse failed: " + parseError;
            return result;
        }
        if (manifest.schemaVersion != 1 || manifest.gameTag != expectedGameTag ||
            manifest.files.empty()) {
            result.error = "expected non-empty schema-1 manifest for " + std::string(expectedGameTag);
            return result;
        }

        std::unordered_map<std::string, const SaveFileEntry*> expected;
        for (const auto& entry : manifest.files) {
            if (entry.relativePath.empty() || entry.relativePath.find('\0') != std::string::npos) {
                result.error = "invalid manifest entry path";
                return result;
            }
            const fs::path rel(entry.relativePath);
            if (rel.has_root_path() || rel.is_absolute() ||
                std::ranges::find(rel, "..") != rel.end()) {
                result.error = "path traversal in manifest: " + entry.relativePath;
                return result;
            }
            const auto key = lowerAscii(rel.generic_string());
            if (key.empty() || key == ".") {
                result.error = "invalid manifest entry path";
                return result;
            }
            if (key == "remotecache.vdf") continue;
            Sha256Digest dummy{};
            if (!fromHex(entry.sha256Hex, dummy)) {
                result.error = "invalid SHA-256 hex in manifest: " + key;
                return result;
            }
            if (!expected.emplace(key, &entry).second) {
                result.error = "duplicate manifest entry: " + key;
                return result;
            }
        }
        if (expected.empty()) {
            result.error = "manifest contains no save files";
            return result;
        }

        const auto backupErr = verifyOneTree(backupDir, manifestPath, expected, true, result.backupFilesChecked);
        if (!backupErr.empty()) {
            result.error = backupErr;
            return result;
        }
        const auto liveErr = verifyOneTree(liveDir, manifestPath, expected, false, result.liveFilesChecked);
        if (!liveErr.empty()) {
            result.error = liveErr;
            return result;
        }
        result.ok = true;
    } catch (const std::exception& ex) {
        result.ok = false;
        result.error = std::string("backup verification exception: ") + ex.what();
    } catch (...) {
        result.ok = false;
        result.error = "backup verification unknown exception";
    }
    return result;
}

fs::path resolveAutoBackupRoot(const fs::path& existingManifestPath) {
    if (existingManifestPath.empty()) return {};
    const fs::path backupDir = existingManifestPath.parent_path();
    if (backupDir.empty()) return {};
    const fs::path container = backupDir.parent_path();
    if (container.empty()) return {};
    if (lowerAscii(container.filename().generic_string()) == "initial_vanilla") {
        const fs::path root = container.parent_path();
        return root.empty() ? fs::path{} : root;
    }
    return container;
}

BackupSnapshotResult createVerifiedLiveBackup(const fs::path& backupRootDir,
                                              const fs::path& liveDir,
                                              std::string_view expectedGameTag,
                                              size_t maxAutoBackups) {
    BackupSnapshotResult result{};
    fs::path destDir;
    bool createdDest = false;
    const auto fail = [&](std::string msg) {
        if (createdDest && !destDir.empty()) {
            std::error_code rmEc;
            fs::remove_all(destDir, rmEc);
        }
        result.ok = false;
        result.manifestPath.clear();
        result.filesBackedUp = 0;
        result.error = std::move(msg);
        return result;
    };

    try {
        if (expectedGameTag != "dd1" && expectedGameTag != "dd2") {
            return fail("invalid game tag for auto-backup");
        }
        if (backupRootDir.empty() || liveDir.empty()) {
            return fail("empty backup root or live save directory");
        }
        if (!isDirectoryNoReparse(liveDir)) {
            return fail("invalid live save directory");
        }
        if (hasReparseAncestor(backupRootDir)) {
            return fail("reparse point in backup root path");
        }
        if (pathsNestedOrEqual(backupRootDir, liveDir)) {
            return fail("backup root and live save directory must be distinct and non-nested");
        }
        std::error_code ec;
        fs::create_directories(backupRootDir, ec);
        if (ec || !isDirectoryNoReparse(backupRootDir)) {
            return fail("failed to prepare auto-backup directory");
        }
        if (pathsNestedOrEqual(backupRootDir, liveDir)) {
            return fail("backup root and live save directory must be distinct and non-nested");
        }

        std::string isoCreated;
        const std::string baseName = std::string("auto_") + std::string(expectedGameTag) + "_" +
                                     currentUtcStamp(isoCreated);
        for (int attempt = 0; attempt < 100; ++attempt) {
            const std::string dirName = attempt == 0 ? baseName : (baseName + "_" + std::to_string(attempt));
            const fs::path candidate = backupRootDir / dirName;
            if (CreateDirectoryW(candidate.c_str(), nullptr) != FALSE) {
                destDir = candidate;
                createdDest = true;
                break;
            }
            const DWORD err = GetLastError();
            if (err != ERROR_ALREADY_EXISTS) {
                return fail("failed to create auto-backup snapshot directory");
            }
        }
        if (!createdDest) {
            return fail("could not allocate unique auto-backup directory");
        }

        SaveManifest manifest{};
        manifest.schemaVersion = 1;
        manifest.gameTag = std::string(expectedGameTag);
        {
            const auto u8 = liveDir.generic_u8string();
            manifest.sourceDir.assign(reinterpret_cast<const char*>(u8.data()), u8.size());
        }
        manifest.createdAtIso = isoCreated;

        std::string bytes;
        for (fs::recursive_directory_iterator it(liveDir, ec), end; !ec && it != end; it.increment(ec)) {
            const auto& entryPath = it->path();
            const DWORD attrs = GetFileAttributesW(entryPath.c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
                return fail("reparse point or unreadable entry in live save directory");
            }
            if (attrs & FILE_ATTRIBUTE_DIRECTORY) continue;

            const fs::path rel = entryPath.lexically_relative(liveDir);
            if (!isSafeRelative(rel)) {
                return fail("unsafe relative path in live save directory");
            }
            const auto relU8 = rel.generic_u8string();
            std::string relGeneric(reinterpret_cast<const char*>(relU8.data()), relU8.size());
            if (lowerAscii(relGeneric) == "remotecache.vdf") continue;

            if (!readBinaryFile(entryPath, bytes)) {
                return fail("read failed in live: " + lowerAscii(relGeneric));
            }
            const fs::path dstFile = destDir / rel;
            if (const auto parent = dstFile.parent_path(); !parent.empty()) {
                std::error_code mkEc;
                fs::create_directories(parent, mkEc);
                if (mkEc || !isDirectoryNoReparse(parent)) {
                    return fail("failed to create subdirectory in auto-backup");
                }
            }
            if (!writeBinaryFileNoReparse(dstFile, bytes)) {
                return fail("failed to write auto-backup file: " + lowerAscii(relGeneric));
            }

            SaveFileEntry entry{};
            entry.relativePath = std::move(relGeneric);
            entry.sizeBytes = static_cast<uint64_t>(bytes.size());
            entry.sha256Hex = toHex(sha256(std::as_bytes(std::span(bytes))));
            manifest.files.push_back(std::move(entry));
        }
        if (ec) {
            return fail("directory traversal failed in live save directory");
        }
        if (manifest.files.empty()) {
            return fail("no save files found in live save directory");
        }

        std::sort(manifest.files.begin(), manifest.files.end(),
                  [](const SaveFileEntry& a, const SaveFileEntry& b) {
                      return a.relativePath < b.relativePath;
                  });

        const fs::path manifestPath = destDir / "manifest.json";
        if (!writeBinaryFileNoReparse(manifestPath, serializeManifestJson(manifest))) {
            return fail("failed to write auto-backup manifest.json");
        }

        const auto verified = verifyBackupPair(manifestPath, liveDir, expectedGameTag);
        if (!verified.ok) {
            return fail("auto-backup verification failed: " + verified.error);
        }

        result.ok = true;
        result.manifestPath = manifestPath;
        result.filesBackedUp = manifest.files.size();

        // Prune older auto_<gameTag>_* siblings only; never touch initial_vanilla, pre_deploy_*, etc.
        if (maxAutoBackups > 0) {
            const std::string prefix = std::string("auto_") + std::string(expectedGameTag) + "_";
            struct AutoEntry {
                fs::path path;
                std::string nameLower;
                fs::file_time_type mtime{};
            };
            std::vector<AutoEntry> candidates;
            std::error_code dirEc;
            for (fs::directory_iterator it(backupRootDir, dirEc), end; !dirEc && it != end; it.increment(dirEc)) {
                const auto& p = it->path();
                if (!isDirectoryNoReparse(p)) continue;
                const auto nameU8 = p.filename().u8string();
                const std::string name(reinterpret_cast<const char*>(nameU8.data()), nameU8.size());
                if (!startsWithAsciiInsensitive(name, prefix)) continue;
                std::error_code eqEc;
                if (fs::equivalent(p, destDir, eqEc) && !eqEc) continue;
                std::error_code tEc;
                const auto mtime = fs::last_write_time(p, tEc);
                candidates.push_back({p, lowerAscii(name), tEc ? fs::file_time_type{} : mtime});
            }
            // Keep maxAutoBackups total including the newly created destDir.
            const size_t keepOthers = maxAutoBackups - 1;
            if (candidates.size() > keepOthers) {
                std::sort(candidates.begin(), candidates.end(),
                          [](const AutoEntry& a, const AutoEntry& b) {
                              if (a.mtime != b.mtime) return a.mtime > b.mtime;
                              return a.nameLower > b.nameLower;
                          });
                for (size_t i = keepOthers; i < candidates.size(); ++i) {
                    std::error_code rmEc;
                    fs::remove_all(candidates[i].path, rmEc);
                }
            }
        }
    } catch (const std::exception& ex) {
        return fail(std::string("auto-backup exception: ") + ex.what());
    } catch (...) {
        return fail("auto-backup unknown exception");
    }
    return result;
}

} // namespace ddcoop::platform
