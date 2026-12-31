#include "ddcoop/platform/backup_verifier.hpp"
#include "ddcoop/save_guard.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <limits>
#include <span>
#include <unordered_map>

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

} // namespace ddcoop::platform
