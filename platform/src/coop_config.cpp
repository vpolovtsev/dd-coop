#include "ddcoop/platform/coop_config.hpp"

#include <windows.h>

#include <cctype>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unordered_map>

namespace ddcoop::platform {
namespace {

constexpr size_t kMaxConfigBytes = 16384;

void skipWs(const std::string& s, size_t& i) noexcept {
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
}

bool parseJsonString(const std::string& s, size_t& i, std::string& out) {
    skipWs(s, i);
    if (i >= s.size() || s[i] != '"') return false;
    ++i;
    out.clear();
    while (i < s.size()) {
        const char c = s[i++];
        if (c == '"') return true;
        if (static_cast<unsigned char>(c) < 0x20) return false;
        if (c == '\\') {
            if (i >= s.size()) return false;
            const char esc = s[i++];
            switch (esc) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                if (i + 4 > s.size()) return false;
                uint32_t cp = 0;
                for (int k = 0; k < 4; ++k) {
                    const char h = s[i++];
                    cp <<= 4;
                    if (h >= '0' && h <= '9') cp |= static_cast<uint32_t>(h - '0');
                    else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(h - 'A' + 10);
                    else return false;
                }
                if (cp < 0x80) {
                    out.push_back(static_cast<char>(cp));
                } else if (cp < 0x800) {
                    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                } else if (cp >= 0xD800 && cp <= 0xDFFF) {
                    return false;
                } else {
                    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                }
                break;
            }
            default: return false;
            }
        } else {
            out.push_back(c);
        }
    }
    return false;
}

bool parseJsonBool(const std::string& s, size_t& i, bool& out) {
    skipWs(s, i);
    if (s.compare(i, 4, "true") == 0) {
        out = true;
        i += 4;
        return true;
    }
    if (s.compare(i, 5, "false") == 0) {
        out = false;
        i += 5;
        return true;
    }
    return false;
}

void writeJsonString(std::ostream& out, std::string_view value) {
    out << '"';
    for (unsigned char c : value) {
        switch (c) {
        case '"': out << "\\\""; break;
        case '\\': out << "\\\\"; break;
        case '\b': out << "\\b"; break;
        case '\f': out << "\\f"; break;
        case '\n': out << "\\n"; break;
        case '\r': out << "\\r"; break;
        case '\t': out << "\\t"; break;
        default:
            if (c < 0x20) {
                constexpr char hex[] = "0123456789abcdef";
                out << "\\u00" << hex[c >> 4] << hex[c & 15];
            } else {
                out << static_cast<char>(c);
            }
            break;
        }
    }
    out << '"';
}

bool isRegularFile(const std::filesystem::path& path) noexcept {
    const auto attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES &&
           !(attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

} // namespace

std::optional<CoopUserConfig> loadCoopUserConfig(const std::filesystem::path& path) {
    try {
        if (!isRegularFile(path)) return std::nullopt;
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file) return std::nullopt;
        const auto len = file.tellg();
        if (len <= 0 || static_cast<uint64_t>(len) > kMaxConfigBytes) return std::nullopt;
        std::string text(static_cast<size_t>(len), '\0');
        file.seekg(0);
        if (!file.read(text.data(), static_cast<std::streamsize>(len))) return std::nullopt;
        if (text.find('\0') != std::string::npos) return std::nullopt;

        // Strip UTF-8 BOM if present.
        if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
            static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
            text.erase(0, 3);
        }

        size_t i = 0;
        skipWs(text, i);
        if (i >= text.size() || text[i++] != '{') return std::nullopt;

        CoopUserConfig cfg{};
        skipWs(text, i);
        if (i < text.size() && text[i] == '}') {
            ++i;
            skipWs(text, i);
            return i == text.size() ? std::optional<CoopUserConfig>(cfg) : std::nullopt;
        }

        for (;;) {
            std::string key;
            if (!parseJsonString(text, i, key)) return std::nullopt;
            skipWs(text, i);
            if (i >= text.size() || text[i++] != ':') return std::nullopt;
            skipWs(text, i);

            if (key == "backupManifestPath" || key == "liveSaveDir" ||
                key == "playerName" || key == "pawnName") {
                std::string value;
                if (!parseJsonString(text, i, value)) return std::nullopt;
                if (key == "backupManifestPath") cfg.backupManifestPath = std::move(value);
                else if (key == "liveSaveDir") cfg.liveSaveDir = std::move(value);
                else if (key == "playerName") cfg.playerName = std::move(value);
                else if (key == "pawnName") cfg.pawnName = std::move(value);
            } else if (key == "hostSpeaksIn3P" || key == "audioVoiceEnabled" ||
                       key == "nativeMotionWrites" || key == "nativeAppearanceWrites" ||
                       key == "enemySyncEnabled" || key == "combatSyncEnabled") {
                bool value{};
                if (!parseJsonBool(text, i, value)) return std::nullopt;
                if (key == "hostSpeaksIn3P") cfg.hostSpeaksIn3P = value;
                else if (key == "audioVoiceEnabled") cfg.audioVoiceEnabled = value;
                else if (key == "nativeMotionWrites") cfg.nativeMotionWrites = value;
                else if (key == "nativeAppearanceWrites") cfg.nativeAppearanceWrites = value;
                else if (key == "enemySyncEnabled") cfg.enemySyncEnabled = value;
                else cfg.combatSyncEnabled = value;
            } else {
                // Unknown keys are rejected only if malformed (allow forward-compatible strings/bools).
                if (i < text.size() && text[i] == '"') {
                    std::string ignored;
                    if (!parseJsonString(text, i, ignored)) return std::nullopt;
                } else {
                    bool ignored{};
                    if (!parseJsonBool(text, i, ignored)) return std::nullopt;
                }
            }

            skipWs(text, i);
            if (i >= text.size()) return std::nullopt;
            if (text[i] == '}') {
                ++i;
                break;
            }
            if (text[i++] != ',') return std::nullopt;
        }

        skipWs(text, i);
        if (i != text.size()) return std::nullopt;
        return cfg;
    } catch (...) {
        return std::nullopt;
    }
}

bool saveCoopUserConfig(const std::filesystem::path& path, const CoopUserConfig& cfg) {
    try {
        std::ostringstream out;
        out << "{\n  \"backupManifestPath\": ";
        writeJsonString(out, cfg.backupManifestPath);
        out << ",\n  \"liveSaveDir\": ";
        writeJsonString(out, cfg.liveSaveDir);
        out << ",\n  \"playerName\": ";
        writeJsonString(out, cfg.playerName);
        out << ",\n  \"pawnName\": ";
        writeJsonString(out, cfg.pawnName);
        out << ",\n  \"hostSpeaksIn3P\": " << (cfg.hostSpeaksIn3P ? "true" : "false");
        out << ",\n  \"audioVoiceEnabled\": " << (cfg.audioVoiceEnabled ? "true" : "false");
        if (cfg.nativeMotionWrites) out << ",\n  \"nativeMotionWrites\": true";
        if (cfg.nativeAppearanceWrites) out << ",\n  \"nativeAppearanceWrites\": true";
        if (cfg.enemySyncEnabled) out << ",\n  \"enemySyncEnabled\": true";
        if (cfg.combatSyncEnabled) out << ",\n  \"combatSyncEnabled\": true";
        out << "\n}\n";

        const auto bytes = out.str();
        if (bytes.size() > kMaxConfigBytes) return false;

        if (const auto parent = path.parent_path(); !parent.empty()) {
            std::filesystem::create_directories(parent);
        }

        auto tempPath = path;
        tempPath += L".tmp";
        const HANDLE file = CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                        FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        DWORD written{};
        const bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) != FALSE &&
                        written == bytes.size();
        CloseHandle(file);
        if (!ok) {
            DeleteFileW(tempPath.c_str());
            return false;
        }
        if (!MoveFileExW(tempPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(tempPath.c_str());
            return false;
        }
        return true;
    } catch (...) {
        return false;
    }
}

} // namespace ddcoop::platform
