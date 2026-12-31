#include "ddcoop/save_guard.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#endif

namespace ddcoop {

namespace {

constexpr std::string_view kDirtyMarker = "ddcoop-dirty-v1";

std::filesystem::path markerPathFromUtf8(const std::string& utf8) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

bool matchesDirtyMarker(const std::string& path) {
    std::error_code ec;
    const auto p = markerPathFromUtf8(path);
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(p, ec))) return false;
    std::ifstream file(p, std::ios::binary);
    std::array<char, kDirtyMarker.size() + 1> bytes{};
    file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return file.eof() && file.gcount() == static_cast<std::streamsize>(kDirtyMarker.size()) &&
           std::string_view(bytes.data(), kDirtyMarker.size()) == kDirtyMarker;
}

constexpr std::array<uint32_t, 64> kSha256K = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

constexpr uint32_t rotr(uint32_t x, uint32_t n) noexcept {
    return (x >> n) | (x << (32u - n));
}

void processBlock(const uint8_t block[64], std::array<uint32_t, 8>& h) noexcept {
    uint32_t w[64]{};
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
               (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
               (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
               static_cast<uint32_t>(block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];

    for (int i = 0; i < 64; ++i) {
        const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t temp1 = hh + S1 + ch + kSha256K[i] + w[i];
        const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t temp2 = S0 + maj;

        hh = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

std::string jsonEscape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default: out.push_back(c); break;
        }
    }
    return out;
}

// Tiny strict JSON helpers scoped specifically to SaveManifest parsing.
void skipWs(std::string_view s, size_t& i) noexcept {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
}

bool parseJsonString(std::string_view s, size_t& i, std::string& out) {
    skipWs(s, i);
    if (i >= s.size() || s[i] != '"') return false;
    ++i;
    out.clear();
    while (i < s.size()) {
        const char c = s[i++];
        if (c == '"') return true;
        if (c == '\\') {
            if (i >= s.size()) return false;
            const char esc = s[i++];
            switch (esc) {
            case '\\': out.push_back('\\'); break;
            case '"': out.push_back('"'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            default: out.push_back(esc); break;
            }
        } else {
            out.push_back(c);
        }
    }
    return false;
}

bool parseJsonUint64(std::string_view s, size_t& i, uint64_t& out) noexcept {
    skipWs(s, i);
    if (i >= s.size() || !std::isdigit(static_cast<unsigned char>(s[i]))) return false;
    uint64_t v = 0;
    while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
        v = v * 10 + static_cast<uint64_t>(s[i++] - '0');
    }
    out = v;
    return true;
}

bool expectChar(std::string_view s, size_t& i, char c) noexcept {
    skipWs(s, i);
    if (i >= s.size() || s[i] != c) return false;
    ++i;
    return true;
}

} // namespace

Sha256Digest sha256(std::span<const std::byte> data) noexcept {
    std::array<uint32_t, 8> h = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };

    const uint8_t* ptr = reinterpret_cast<const uint8_t*>(data.data());
    size_t remaining = data.size();
    while (remaining >= 64) {
        processBlock(ptr, h);
        ptr += 64;
        remaining -= 64;
    }

    uint8_t tail[128]{};
    if (remaining > 0) {
        std::memcpy(tail, ptr, remaining);
    }
    tail[remaining] = 0x80u;
    const size_t padBlocks = (remaining + 9 <= 64) ? 1 : 2;
    const uint64_t bitLen = static_cast<uint64_t>(data.size()) * 8ULL;
    const size_t lenOffset = padBlocks * 64 - 8;
    for (int i = 0; i < 8; ++i) {
        tail[lenOffset + i] = static_cast<uint8_t>((bitLen >> ((7 - i) * 8)) & 0xFFu);
    }
    processBlock(tail, h);
    if (padBlocks == 2) {
        processBlock(tail + 64, h);
    }

    Sha256Digest digest{};
    for (int i = 0; i < 8; ++i) {
        digest[i * 4] = static_cast<uint8_t>((h[i] >> 24) & 0xFFu);
        digest[i * 4 + 1] = static_cast<uint8_t>((h[i] >> 16) & 0xFFu);
        digest[i * 4 + 2] = static_cast<uint8_t>((h[i] >> 8) & 0xFFu);
        digest[i * 4 + 3] = static_cast<uint8_t>(h[i] & 0xFFu);
    }
    return digest;
}

std::string toHex(const Sha256Digest& digest) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.resize(64);
    for (size_t i = 0; i < 32; ++i) {
        out[i * 2] = kHex[(digest[i] >> 4) & 0x0Fu];
        out[i * 2 + 1] = kHex[digest[i] & 0x0Fu];
    }
    return out;
}

bool fromHex(std::string_view hex, Sha256Digest& out) noexcept {
    if (hex.size() != 64) return false;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < 32; ++i) {
        const int hi = nibble(hex[i * 2]);
        const int lo = nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

std::string serializeManifestJson(const SaveManifest& manifest) {
    std::ostringstream os;
    os << "{\n";
    os << "  \"schemaVersion\": " << manifest.schemaVersion << ",\n";
    os << "  \"gameTag\": \"" << jsonEscape(manifest.gameTag) << "\",\n";
    os << "  \"sourceDir\": \"" << jsonEscape(manifest.sourceDir) << "\",\n";
    os << "  \"createdAtIso\": \"" << jsonEscape(manifest.createdAtIso) << "\",\n";
    os << "  \"files\": [\n";
    for (size_t i = 0; i < manifest.files.size(); ++i) {
        const auto& f = manifest.files[i];
        os << "    {\n";
        os << "      \"path\": \"" << jsonEscape(f.relativePath) << "\",\n";
        os << "      \"size\": " << f.sizeBytes << ",\n";
        os << "      \"sha256\": \"" << jsonEscape(f.sha256Hex) << "\"\n";
        os << "    }" << (i + 1 < manifest.files.size() ? "," : "") << "\n";
    }
    os << "  ]\n";
    os << "}\n";
    return os.str();
}

bool parseManifestJson(std::string_view json, SaveManifest& out, std::string& error) {
    out = SaveManifest{};
    size_t i = 0;
    if (!expectChar(json, i, '{')) { error = "expected '{'"; return false; }

    while (true) {
        skipWs(json, i);
        if (i < json.size() && json[i] == '}') {
            ++i;
            skipWs(json, i);
            if (i != json.size()) { error = "unexpected trailing data"; return false; }
            if (out.files.empty()) { error = "manifest contains no files"; return false; }
            if (out.gameTag != "dd1" && out.gameTag != "dd2") { error = "invalid or missing gameTag"; return false; }
            for (const auto& f : out.files) {
                Sha256Digest dummy{};
                if (f.relativePath.empty() || !fromHex(f.sha256Hex, dummy)) {
                    error = "invalid file entry or sha256 in manifest";
                    return false;
                }
            }
            return true;
        }
        std::string key;
        if (!parseJsonString(json, i, key) || !expectChar(json, i, ':')) {
            error = "expected key ':'";
            return false;
        }
        if (key == "schemaVersion") {
            uint64_t v = 0;
            if (!parseJsonUint64(json, i, v)) { error = "invalid schemaVersion"; return false; }
            out.schemaVersion = static_cast<uint32_t>(v);
        } else if (key == "gameTag") {
            if (!parseJsonString(json, i, out.gameTag)) { error = "invalid gameTag"; return false; }
        } else if (key == "sourceDir") {
            if (!parseJsonString(json, i, out.sourceDir)) { error = "invalid sourceDir"; return false; }
        } else if (key == "createdAtIso") {
            if (!parseJsonString(json, i, out.createdAtIso)) { error = "invalid createdAtIso"; return false; }
        } else if (key == "files") {
            if (!expectChar(json, i, '[')) { error = "expected '[' for files"; return false; }
            skipWs(json, i);
            if (i < json.size() && json[i] == ']') {
                ++i;
            } else {
                while (true) {
                    if (!expectChar(json, i, '{')) { error = "expected '{' in files"; return false; }
                    SaveFileEntry entry{};
                    while (true) {
                        skipWs(json, i);
                        if (i < json.size() && json[i] == '}') { ++i; break; }
                        std::string fk;
                        if (!parseJsonString(json, i, fk) || !expectChar(json, i, ':')) {
                            error = "expected file key ':'";
                            return false;
                        }
                        if (fk == "path") {
                            if (!parseJsonString(json, i, entry.relativePath)) { error = "invalid path"; return false; }
                        } else if (fk == "size") {
                            if (!parseJsonUint64(json, i, entry.sizeBytes)) { error = "invalid size"; return false; }
                        } else if (fk == "sha256") {
                            if (!parseJsonString(json, i, entry.sha256Hex)) { error = "invalid sha256"; return false; }
                        } else {
                            error = "unknown file field: " + fk;
                            return false;
                        }
                        skipWs(json, i);
                        if (i < json.size() && json[i] == ',') { ++i; }
                    }
                    out.files.push_back(std::move(entry));
                    skipWs(json, i);
                    if (i < json.size() && json[i] == ',') { ++i; continue; }
                    if (!expectChar(json, i, ']')) { error = "expected ']' closing files"; return false; }
                    break;
                }
            }
        } else {
            error = "unknown manifest key: " + key;
            return false;
        }
        skipWs(json, i);
        if (i < json.size() && json[i] == ',') { ++i; }
    }
}

SaveSanitizerPhase PreSaveSanitizer::phase() const {
    std::lock_guard lock(mutex_);
    return phase_;
}

bool PreSaveSanitizer::riftUploadsBlocked() const {
    std::lock_guard lock(mutex_);
    return riftUploadsBlocked_;
}

bool PreSaveSanitizer::dirtySessionMarker() const {
    std::lock_guard lock(mutex_);
    return dirtySessionMarker_;
}

CanonicalPartySnapshot PreSaveSanitizer::canonicalSnapshot() const {
    std::lock_guard lock(mutex_);
    return writeSnapshot_ ? *writeSnapshot_ : canonical_;
}

bool PreSaveSanitizer::setDirtyMarkerPath(std::string path) {
    std::lock_guard lock(mutex_);
    if (inCoop_) return false;
    dirtyMarkerPath_ = std::move(path);
    return true;
}

bool PreSaveSanitizer::detectDirtyMarkerOnDisk(const std::string& path) {
    if (path.empty()) return false;
    std::error_code ec;
    const bool exists = std::filesystem::exists(markerPathFromUtf8(path), ec);
    return exists || ec; // An inaccessible marker cannot establish a clean exit.
}

bool PreSaveSanitizer::clearDirtyMarkerAfterBackupVerify(const std::string& path) {
    if (path.empty() || path.find('\0') != std::string::npos) return false;
#ifdef _WIN32
    try {
        const auto marker = markerPathFromUtf8(path);
        const auto attrs = GetFileAttributesW(marker.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) return GetLastError() == ERROR_FILE_NOT_FOUND;
        if (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) return false;
        return DeleteFileW(marker.c_str()) != 0;
    } catch (const std::system_error&) {
        return false;
    }
#else
    std::error_code ec;
    const auto marker = markerPathFromUtf8(path);
    const auto status = std::filesystem::symlink_status(marker, ec);
    if (status.type() == std::filesystem::file_type::not_found) return true;
    if (ec || std::filesystem::is_directory(status) || std::filesystem::is_symlink(status)) return false;
    return std::filesystem::remove(marker, ec);
#endif
}

bool PreSaveSanitizer::enterCoopSession(const CanonicalPartySnapshot& baseline) {
    std::lock_guard lock(mutex_);
    if (inCoop_ || phase_ != SaveSanitizerPhase::Idle) return false;
    canonical_ = baseline;
    if (!dirtyMarkerPath_.empty()) {
        // Never truncate an existing file. A previous marker requires explicit verification.
        if (detectDirtyMarkerOnDisk(dirtyMarkerPath_)) {
            if (!matchesDirtyMarker(dirtyMarkerPath_)) return false;
            phase_ = SaveSanitizerPhase::Faulted;
        } else {
            std::ofstream file(markerPathFromUtf8(dirtyMarkerPath_), std::ios::binary | std::ios::app);
            file << kDirtyMarker;
            file.close();
            if (!file || !matchesDirtyMarker(dirtyMarkerPath_)) return false;
        }
    }
    inCoop_ = true;
    riftUploadsBlocked_ = true;
    dirtySessionMarker_ = true;
    return phase_ == SaveSanitizerPhase::Idle;
}

bool PreSaveSanitizer::exitCoopSession() {
    std::lock_guard lock(mutex_);
    if (phase_ != SaveSanitizerPhase::Idle || writeSnapshot_) return false;
    if (!inCoop_) return true;
    if (!dirtyMarkerPath_.empty()) {
        std::error_code ec;
        if (!matchesDirtyMarker(dirtyMarkerPath_) ||
            !std::filesystem::remove(markerPathFromUtf8(dirtyMarkerPath_), ec)) {
            phase_ = SaveSanitizerPhase::Faulted;
            return false;
        }
    }
    inCoop_ = false;
    riftUploadsBlocked_ = false;
    dirtySessionMarker_ = false;
    return true;
}

bool PreSaveSanitizer::recoverFromFaultAfterVerify() {
    std::lock_guard lock(mutex_);
    if (!inCoop_ || phase_ != SaveSanitizerPhase::Faulted || writeSnapshot_) return false;
    phase_ = SaveSanitizerPhase::Idle;
    return true;
}

bool PreSaveSanitizer::beginVanillaSaveWrite(const PartySaveView& view, std::string& error) {
    std::lock_guard lock(mutex_);
    error.clear();
    if (!inCoop_) return true;
    if (phase_ != SaveSanitizerPhase::Idle) {
        error = "Save guard is busy or faulted";
    } else if (view.containsTransientCoopActor) {
        error = "Transient co-op actor in vanilla save";
    } else if (view.riftUploadPending) {
        error = "Rift upload pending";
    } else if (view.serializedRentedPawnIds != canonical_.canonicalRentedPawnIds) {
        error = "Rented pawns differ from canonical party";
    }
    if (!error.empty()) {
        phase_ = SaveSanitizerPhase::Faulted;
        return false;
    }
    writeSnapshot_ = canonical_;
    phase_ = SaveSanitizerPhase::WriteInProgress;
    return true;
}

bool PreSaveSanitizer::endVanillaSaveWrite(bool writeSucceeded) {
    std::lock_guard lock(mutex_);
    if (!inCoop_) return true;
    writeSnapshot_.reset();
    if (phase_ != SaveSanitizerPhase::WriteInProgress || !writeSucceeded) {
        phase_ = SaveSanitizerPhase::Faulted;
        return false;
    }
    ++savesSanitizedCount_;
    phase_ = SaveSanitizerPhase::Idle;
    return true;
}

void PreSaveSanitizer::recordProgressionForCanonicalSave(
    uint64_t arisenXpDelta,
    uint32_t arisenDcpDelta,
    uint64_t mainPawnXpDelta,
    uint32_t mainPawnDcpDelta,
    uint64_t goldDelta) {
    std::lock_guard lock(mutex_);
    canonical_.arisenXp += arisenXpDelta;
    canonical_.arisenDcp += arisenDcpDelta;
    canonical_.mainPawnXp += mainPawnXpDelta;
    canonical_.mainPawnDcp += mainPawnDcpDelta;
    canonical_.gold += goldDelta;
}

} // namespace ddcoop
