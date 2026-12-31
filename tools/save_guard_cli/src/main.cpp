#include "ddcoop/save_guard.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

namespace {

void printUsage() {
    std::cerr << "Usage:\n"
              << "  save_guard_cli backup --game dd1|dd2 --source <dir> --dest <dir>\n"
              << "  save_guard_cli verify --source <dir> --manifest <file> [--game dd1|dd2] [--strict] [--ignore-steam-cloud-meta]\n"
              << "  save_guard_cli restore --manifest <file> --target <dir> [--ignore-steam-cloud-meta]\n";
}

bool readFileBytes(const fs::path& p, std::vector<std::byte>& out, std::string& err) {
    std::ifstream in(p, std::ios::binary | std::ios::ate);
    if (!in) {
        err = "Failed to open file for reading: " + p.string();
        return false;
    }
    const std::streampos endPos = in.tellg();
    if (endPos < 0) {
        err = "Failed to determine file size: " + p.string();
        return false;
    }
    const size_t size = static_cast<size_t>(endPos);
    out.resize(size);
    in.seekg(0, std::ios::beg);
    if (size > 0 && !in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size))) {
        err = "Failed to read file bytes: " + p.string();
        return false;
    }
    return true;
}

bool writeFileBytes(const fs::path& p, std::span<const std::byte> data, std::string& err) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) {
        err = "Failed to open file for writing: " + p.string();
        return false;
    }
    if (!data.empty()) {
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    }
    out.flush();
    if (!out) {
        err = "Failed to write file bytes: " + p.string();
        return false;
    }
    return true;
}

std::string currentUtcIso8601() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &t);
#else
    gmtime_r(&t, &utc);
#endif
    char buf[32]{};
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return std::string(buf);
}

bool isSafeRelativePath(const std::string& rel) {
    if (rel.empty()) return false;
    fs::path p(rel);
    if (p.is_absolute() || p.has_root_name() || p.has_root_directory()) return false;
    for (const auto& part : p) {
        if (part == "..") return false;
    }
    return true;
}

std::string toLowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return s;
}

bool isTopLevelSteamCloudMeta(const std::string& relativePath) {
    return toLowerAscii(fs::path(relativePath).generic_string()) == "remotecache.vdf";
}

bool filterManifestEntries(
    const ddcoop::SaveManifest& input,
    bool ignoreSteamCloudMeta,
    ddcoop::SaveManifest& out,
    std::ostream& errOut) {
    out = input;
    if (!ignoreSteamCloudMeta) {
        return !out.files.empty();
    }
    out.files.clear();
    out.files.reserve(input.files.size());
    for (const auto& entry : input.files) {
        if (!isTopLevelSteamCloudMeta(entry.relativePath)) {
            out.files.push_back(entry);
        }
    }
    if (out.files.empty()) {
        errOut << "Manifest contains no verifiable save files after ignoring Steam Cloud metadata.\n";
        return false;
    }
    return true;
}

bool verifyDirectoryAgainstManifest(
    const fs::path& rootDir,
    const ddcoop::SaveManifest& manifest,
    size_t& mismatchCount,
    std::ostream& errOut) {
    mismatchCount = 0;
    std::error_code ec;
    if (!fs::exists(rootDir, ec) || !fs::is_directory(rootDir, ec)) {
        errOut << "Directory does not exist: " << rootDir.string() << "\n";
        mismatchCount = manifest.files.empty() ? 1 : manifest.files.size();
        return false;
    }

    if (manifest.files.empty()) {
        errOut << "Manifest contains no files.\n";
        mismatchCount = 1;
        return false;
    }

    for (const auto& entry : manifest.files) {
        if (!isSafeRelativePath(entry.relativePath)) {
            errOut << "Unsafe relative path in manifest: " << entry.relativePath << "\n";
            ++mismatchCount;
            continue;
        }
        const fs::path fullPath = rootDir / fs::path(entry.relativePath);
        if (!fs::exists(fullPath, ec) || !fs::is_regular_file(fullPath, ec)) {
            errOut << "MISSING: " << entry.relativePath << "\n";
            ++mismatchCount;
            continue;
        }
        const uint64_t actualSize = static_cast<uint64_t>(fs::file_size(fullPath, ec));
        if (ec || actualSize != entry.sizeBytes) {
            errOut << "SIZE MISMATCH: " << entry.relativePath
                   << " (expected " << entry.sizeBytes << ", got " << actualSize << ")\n";
            ++mismatchCount;
            continue;
        }
        std::vector<std::byte> bytes;
        std::string readErr;
        if (!readFileBytes(fullPath, bytes, readErr)) {
            errOut << "READ ERROR: " << entry.relativePath << " (" << readErr << ")\n";
            ++mismatchCount;
            continue;
        }
        const std::string actualHex = ddcoop::toHex(ddcoop::sha256(bytes));
        if (actualHex != toLowerAscii(entry.sha256Hex)) {
            errOut << "SHA256 MISMATCH: " << entry.relativePath
                   << " (expected " << entry.sha256Hex << ", got " << actualHex << ")\n";
            ++mismatchCount;
        }
    }
    return mismatchCount == 0;
}

bool countExtraFiles(
    const fs::path& rootDir,
    const ddcoop::SaveManifest& manifest,
    size_t& extraCount,
    std::ostream& errOut,
    bool ignoreSteamCloudMeta) {
    extraCount = 0;
    std::vector<std::string> expectedLower;
    expectedLower.reserve(manifest.files.size());
    for (const auto& e : manifest.files) {
        expectedLower.push_back(toLowerAscii(fs::path(e.relativePath).generic_string()));
    }
    std::sort(expectedLower.begin(), expectedLower.end());

    std::error_code ec;
    for (fs::recursive_directory_iterator it(rootDir, ec), end; it != end && !ec; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const fs::path rel = fs::relative(it->path(), rootDir, ec);
        if (ec) continue;
        const std::string relStr = toLowerAscii(rel.generic_string());
        if (relStr == "manifest.json") continue;
        if (ignoreSteamCloudMeta && relStr == "remotecache.vdf") continue;
        if (!std::binary_search(expectedLower.begin(), expectedLower.end(), relStr)) {
            errOut << "EXTRA FILE: " << rel.generic_string() << "\n";
            ++extraCount;
        }
    }
    return extraCount == 0;
}

bool loadManifestFile(const fs::path& manifestPath, ddcoop::SaveManifest& out, std::string& err) {
    std::vector<std::byte> bytes;
    if (!readFileBytes(manifestPath, bytes, err)) {
        return false;
    }
    const std::string_view json(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    std::string parseErr;
    if (!ddcoop::parseManifestJson(json, out, parseErr)) {
        err = "Failed to parse manifest JSON (" + manifestPath.string() + "): " + parseErr;
        return false;
    }
    return true;
}

int cmdBackup(const std::string& game, const fs::path& sourceDir, const fs::path& destDir) {
    if (game != "dd1" && game != "dd2") {
        std::cerr << "Invalid --game value '" << game << "' (expected dd1 or dd2)\n";
        return 2;
    }
    std::error_code ec;
    if (!fs::exists(sourceDir, ec) || !fs::is_directory(sourceDir, ec)) {
        std::cerr << "Source directory does not exist: " << sourceDir.string() << "\n";
        return 2;
    }

    if (fs::exists(destDir / "manifest.json", ec)) {
        std::cerr << "Refusing to overwrite existing backup manifest at: " << (destDir / "manifest.json").string() << "\n";
        return 3;
    }

    fs::create_directories(destDir, ec);
    if (ec) {
        std::cerr << "Failed to create destination directory: " << destDir.string() << " (" << ec.message() << ")\n";
        return 1;
    }

    std::vector<fs::path> sourceFiles;
    for (fs::recursive_directory_iterator it(sourceDir, ec), end; it != end && !ec; it.increment(ec)) {
        if (it->is_regular_file(ec)) {
            sourceFiles.push_back(it->path());
        }
    }
    if (ec) {
        std::cerr << "Error enumerating source directory: " << ec.message() << "\n";
        return 1;
    }

    std::sort(sourceFiles.begin(), sourceFiles.end());

    ddcoop::SaveManifest manifest{};
    manifest.gameTag = game;
    manifest.sourceDir = sourceDir.generic_string();
    manifest.createdAtIso = currentUtcIso8601();
    manifest.schemaVersion = 1;

    for (const auto& srcFile : sourceFiles) {
        const fs::path relPath = fs::relative(srcFile, sourceDir, ec);
        if (ec) {
            std::cerr << "Failed to compute relative path for: " << srcFile.string() << "\n";
            return 1;
        }
        const std::string relGeneric = relPath.generic_string();

        std::vector<std::byte> bytes;
        std::string ioErr;
        if (!readFileBytes(srcFile, bytes, ioErr)) {
            std::cerr << ioErr << "\n";
            return 1;
        }

        const std::string digestHex = ddcoop::toHex(ddcoop::sha256(bytes));
        const fs::path dstFile = destDir / relPath;
        if (dstFile.has_parent_path()) {
            fs::create_directories(dstFile.parent_path(), ec);
            if (ec) {
                std::cerr << "Failed to create directory: " << dstFile.parent_path().string() << "\n";
                return 1;
            }
        }

        if (!writeFileBytes(dstFile, bytes, ioErr)) {
            std::cerr << ioErr << "\n";
            return 1;
        }

        ddcoop::SaveFileEntry entry{};
        entry.relativePath = relGeneric;
        entry.sizeBytes = static_cast<uint64_t>(bytes.size());
        entry.sha256Hex = digestHex;
        manifest.files.push_back(std::move(entry));
    }

    const fs::path manifestPath = destDir / "manifest.json";
    const std::string manifestJson = ddcoop::serializeManifestJson(manifest);
    const std::span<const std::byte> jsonBytes(
        reinterpret_cast<const std::byte*>(manifestJson.data()),
        manifestJson.size());
    std::string writeErr;
    if (!writeFileBytes(manifestPath, jsonBytes, writeErr)) {
        std::cerr << writeErr << "\n";
        return 1;
    }

    // Re-read every copied file in destDir and verify SHA-256 matches the source before exiting 0.
    size_t mismatches = 0;
    if (!verifyDirectoryAgainstManifest(destDir, manifest, mismatches, std::cerr)) {
        std::cerr << "Post-backup verification failed with " << mismatches << " mismatch(es)\n";
        return 1;
    }

    std::cout << "Backup complete (" << game << "): " << manifest.files.size()
              << " file(s) copied and verified to " << destDir.string() << "\n";
    return 0;
}

int cmdVerify(
    const fs::path& sourceDir,
    const fs::path& manifestPath,
    const std::string& expectedGame,
    bool strictExtra,
    bool ignoreSteamCloudMeta) {
    ddcoop::SaveManifest rawManifest{};
    std::string err;
    if (!loadManifestFile(manifestPath, rawManifest, err)) {
        std::cerr << err << "\n";
        return 1;
    }
    if (!expectedGame.empty() && rawManifest.gameTag != expectedGame) {
        std::cerr << "Game tag mismatch: expected '" << expectedGame << "', got '" << rawManifest.gameTag << "'\n";
        return 1;
    }

    ddcoop::SaveManifest manifest{};
    if (!filterManifestEntries(rawManifest, ignoreSteamCloudMeta, manifest, std::cerr)) {
        return 1;
    }

    size_t mismatches = 0;
    const bool ok = verifyDirectoryAgainstManifest(sourceDir, manifest, mismatches, std::cerr);
    size_t extras = 0;
    if (strictExtra) {
        (void)countExtraFiles(sourceDir, manifest, extras, std::cerr, ignoreSteamCloudMeta);
    }
    const size_t totalIssues = mismatches + extras;
    std::cout << "Verified " << manifest.files.size() << " file(s): " << totalIssues
              << " mismatches" << (totalIssues == 0 && ok ? ", ALL VERIFIED" : "") << "\n";
    return (totalIssues == 0 && ok) ? 0 : 1;
}

int cmdRestore(const fs::path& manifestPath, const fs::path& targetDir, bool ignoreSteamCloudMeta) {
    ddcoop::SaveManifest rawManifest{};
    std::string err;
    if (!loadManifestFile(manifestPath, rawManifest, err)) {
        std::cerr << err << "\n";
        return 1;
    }

    ddcoop::SaveManifest manifest{};
    if (!filterManifestEntries(rawManifest, ignoreSteamCloudMeta, manifest, std::cerr)) {
        return 1;
    }

    fs::path backupDir = manifestPath.parent_path();
    if (backupDir.empty()) {
        backupDir = ".";
    }

    // 1. Verify all backup files next to the manifest first.
    size_t backupMismatches = 0;
    if (!verifyDirectoryAgainstManifest(backupDir, manifest, backupMismatches, std::cerr)) {
        std::cerr << "Backup integrity check failed (" << backupMismatches
                  << " mismatch(es)); restore aborted without modifying target.\n";
        return 1;
    }

    std::error_code ec;
    fs::create_directories(targetDir, ec);
    if (ec) {
        std::cerr << "Failed to create target directory: " << targetDir.string() << "\n";
        return 1;
    }

    // 2. Stage atomic copy + verify per file into targetDir (never leaves a half-written file).
    for (const auto& entry : manifest.files) {
        if (!isSafeRelativePath(entry.relativePath)) {
            std::cerr << "Unsafe relative path in manifest: " << entry.relativePath << "\n";
            return 1;
        }
        const fs::path srcBackupFile = backupDir / fs::path(entry.relativePath);
        const fs::path dstTargetFile = targetDir / fs::path(entry.relativePath);
        if (dstTargetFile.has_parent_path()) {
            fs::create_directories(dstTargetFile.parent_path(), ec);
            if (ec) {
                std::cerr << "Failed to create parent directory: " << dstTargetFile.parent_path().string() << "\n";
                return 1;
            }
        }

        std::vector<std::byte> srcBytes;
        if (!readFileBytes(srcBackupFile, srcBytes, err)) {
            std::cerr << err << "\n";
            return 1;
        }

        fs::path tmpPath = dstTargetFile;
        tmpPath += ".ddcoop_restore_tmp";
        if (!writeFileBytes(tmpPath, srcBytes, err)) {
            std::cerr << err << "\n";
            (void)fs::remove(tmpPath, ec);
            return 1;
        }

        // Verify staged temp file before atomic rename.
        std::vector<std::byte> verifyBytes;
        if (!readFileBytes(tmpPath, verifyBytes, err)) {
            std::cerr << err << "\n";
            (void)fs::remove(tmpPath, ec);
            return 1;
        }
        const std::string stagedHex = ddcoop::toHex(ddcoop::sha256(verifyBytes));
        if (verifyBytes.size() != entry.sizeBytes || stagedHex != toLowerAscii(entry.sha256Hex)) {
            std::cerr << "Staged file verification failed for: " << entry.relativePath << "\n";
            (void)fs::remove(tmpPath, ec);
            return 1;
        }

        fs::rename(tmpPath, dstTargetFile, ec);
        if (ec) {
            std::cerr << "Atomic rename failed for " << dstTargetFile.string() << ": " << ec.message() << "\n";
            (void)fs::remove(tmpPath, ec);
            return 1;
        }
    }

    std::cout << "Restore complete: " << manifest.files.size()
              << " file(s) verified and atomically restored to " << targetDir.string() << "\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        printUsage();
        return 2;
    }

    const std::string cmd = argv[1];
    std::string game;
    fs::path sourceDir;
    fs::path destDir;
    fs::path manifestPath;
    fs::path targetDir;
    bool strictExtra = false;
    bool ignoreSteamCloudMeta = false;

    auto needArg = [&](int& i, std::string_view flag, std::string& val) -> bool {
        if (i + 1 >= argc) {
            std::cerr << "Missing value for " << flag << "\n";
            return false;
        }
        val = argv[++i];
        return true;
    };

    for (int i = 2; i < argc; ++i) {
        const std::string_view arg = argv[i];
        std::string val;
        if (arg == "--game") {
            if (!needArg(i, arg, game)) return 2;
        } else if (arg == "--source") {
            if (!needArg(i, arg, val)) return 2;
            sourceDir = fs::path(val);
        } else if (arg == "--dest") {
            if (!needArg(i, arg, val)) return 2;
            destDir = fs::path(val);
        } else if (arg == "--manifest") {
            if (!needArg(i, arg, val)) return 2;
            manifestPath = fs::path(val);
        } else if (arg == "--target") {
            if (!needArg(i, arg, val)) return 2;
            targetDir = fs::path(val);
        } else if (arg == "--strict") {
            strictExtra = true;
        } else if (arg == "--ignore-steam-cloud-meta") {
            ignoreSteamCloudMeta = true;
        } else {
            std::cerr << "Unknown option: " << arg << "\n";
            printUsage();
            return 2;
        }
    }

    if (cmd == "backup") {
        if (game.empty() || sourceDir.empty() || destDir.empty() || ignoreSteamCloudMeta) {
            printUsage();
            return 2;
        }
        return cmdBackup(game, sourceDir, destDir);
    }
    if (cmd == "verify") {
        if (sourceDir.empty() || manifestPath.empty()) {
            printUsage();
            return 2;
        }
        return cmdVerify(sourceDir, manifestPath, game, strictExtra, ignoreSteamCloudMeta);
    }
    if (cmd == "restore") {
        if (manifestPath.empty() || targetDir.empty()) {
            printUsage();
            return 2;
        }
        return cmdRestore(manifestPath, targetDir, ignoreSteamCloudMeta);
    }

    std::cerr << "Unknown command: " << cmd << "\n";
    printUsage();
    return 2;
}
