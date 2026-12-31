#include "dd1_runtime.hpp"
#include "dd1_hooks.hpp"
#include "dinput_inject.hpp"
#include "ddcoop/platform/backup_verifier.hpp"

#include <bcrypt.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace dd1 {
namespace {
using namespace ddcoop;
using Transport = platform::UdpLoopbackTransport;

std::uint64_t token() noexcept {
    std::uint64_t value{};
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&value), sizeof(value),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) return 0;
    return value;
}

BOOL CALLBACK postCloseOwnWindow(HWND hwnd, LPARAM pid) noexcept {
    DWORD owner{};
    GetWindowThreadProcessId(hwnd, &owner);
    if (owner == static_cast<DWORD>(pid) && IsWindowVisible(hwnd) && !GetWindow(hwnd, GW_OWNER))
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    return TRUE;
}

void quote(std::ostream& out, std::string_view text) {
    out << '"';
    for (const unsigned char c : text) {
        if (c == '"' || c == '\\') out << '\\';
        if (c < 32) {
            constexpr char hex[] = "0123456789abcdef";
            out << "\\u00" << hex[c >> 4] << hex[c & 15];
        } else out << static_cast<char>(c);
    }
    out << '"';
}

constexpr const char* states[]{"Solo", "Arming", "Lobby", "Handshake", "ProfileExchange",
                               "Staging", "Active", "Reseating", "Draining", "Restoring"};
constexpr const char* roles[]{"Empty", "HostArisen", "HostMainPawn", "GuestArisen", "GuestMainPawn"};
constexpr const char* phases[]{"Idle", "SnapshotCanonical", "SanitizedForWrite", "WriteInProgress",
                               "RebindingCoop", "Faulted"};
constexpr const char* bindings[]{"WaitingForPose", "Bound", "MissingSupportPawn", "DifferentArea"};

const auto counterFrequency = [] {
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    return frequency.QuadPart;
}();

const auto counterOrigin = [] {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return now.QuadPart;
}();

double highResClockMs(LONGLONG qpcNow) noexcept {
    if (counterFrequency <= 0) return static_cast<double>(GetTickCount64());
    const auto delta = qpcNow >= counterOrigin ? (qpcNow - counterOrigin) : 0LL;
    return static_cast<double>(delta) * 1000.0 / static_cast<double>(counterFrequency);
}

bool regularFile(const std::filesystem::path& path) noexcept {
    const auto attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           !(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

// std::quoted normally consumes Windows backslashes as escapes. NUL is
// forbidden in a path, so use it as the escape character instead.
bool readPaths(std::istream& input, std::string& manifest, std::string& directory) {
    std::string extra;
    if (!(input >> std::quoted(manifest, '"', '\0')) || !std::isspace(input.peek()) ||
        !(input >> std::quoted(directory, '"', '\0')) || input >> extra) return false;
    return !manifest.empty() && !directory.empty() &&
           manifest.find('"') == manifest.npos && directory.find('"') == directory.npos;
}

bool readKey(std::istream& input, int& dik, int& duration) {
    if (!(input >> dik) || dik < 1 || dik > 237) return false;
    duration = 120;
    if (input.eof()) return true;
    if (!std::isspace(input.peek())) return false;
    input >> std::ws;
    if (input.eof()) return true;
    std::string extra;
    return (input >> duration) && duration >= 50 && duration <= 500 && !(input >> extra);
}

std::string lowerAscii(std::string value) {
    for (auto& ch : value)
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    return value;
}
} // namespace

Dd1CoopRuntime::Dd1CoopRuntime(Dd1CoopAdapter& adapter, const Log& log,
                               const std::filesystem::path& directory)
    : adapter_(adapter), log_(log), enabledPath_(directory / L"dd_coop_test_harness.enabled"),
      commandPath_(directory / L"dd1_coop_cmd.txt"), uiPath_(directory / L"dd1_coop_ui_cmd.txt"),
      statusPath_(directory / L"dd1_coop_status.json"),
      tempPath_(directory / L"dd1_coop_status.json.tmp"),
      configPath_(directory / L"dd1_coop_config.json") {
    launchConnectLobbyId_ = platform::SteamLegacyLobby::parseConnectLobby(GetCommandLineW());
    enabled_ = harnessEnabled();
    const auto path = directory / L"dd1_coop_config.json";
    config_.audioVoiceEnabled = false;
    if (auto loaded = platform::loadCoopUserConfig(path)) {
        config_ = std::move(*loaded);
        // Shared configs default to audio on. DD1 requires an explicit opt-in.
        std::ifstream file(path, std::ios::binary);
        std::string key;
        bool explicitAudio = false;
        while (file && file.tellg() < 16384) {
            if (file.peek() != '"') { file.get(); continue; }
            if (!(file >> std::quoted(key) >> std::ws)) break;
            if (key == "audioVoiceEnabled" && file.peek() == ':') {
                explicitAudio = true;
                break;
            }
        }
        config_.audioVoiceEnabled &= explicitAudio;
    }
    cached_.hostSpeaksIn3P = config_.hostSpeaksIn3P;
    adapter_.setFeatures({config_.nativeMotionWrites, config_.nativeAppearanceWrites,
                          config_.enemySyncEnabled, config_.combatSyncEnabled});
    adapter_.setAudioVoiceEnabled(!enabled_ && config_.audioVoiceEnabled);
}

bool Dd1CoopRuntime::harnessEnabled() const noexcept { return regularFile(enabledPath_); }

bool Dd1CoopRuntime::saving() const noexcept {
    return dd1_hooks::isSaveWriteInProgress() || phase_ == SaveSanitizerPhase::WriteInProgress;
}

void Dd1CoopRuntime::recordError(const char* message) {
    log_.write("WARN dd1 %s", message);
    std::lock_guard lock(statusMutex_);
    message_ = message;
    if (errors_.size() < 32) errors_.emplace_back(message);
}

bool Dd1CoopRuntime::enqueueUserCommand(const std::string& line) {
    if (line.empty() || line.size() > 32768 || line.find_first_of("\r\n\0", 0, 3) != line.npos) return false;
    // Give callers immediate feedback. The monitor independently enforces
    // provenance for every command, including files and queued requests.
    std::istringstream input(line);
    std::string name, extra;
    input >> name;
    name = lowerAscii(name);
    if (name == "quit" || name == "inject_key" || name == "dump" ||
        name == "test_gates" || name == "voice_test" || name == "synthetic") return false;
    if (name == "host_udp") {
        int port{};
        if (!(input >> port) || port < 1 || port > 65535 || input >> extra) return false;
    }
    std::lock_guard lock(commandMutex_);
    if (uiCommands_.size() >= 64) return false;
    uiCommands_.push_back(line);
    return true;
}

bool Dd1CoopRuntime::pollHarness() noexcept {
    try {
        const bool enabled = harnessEnabled();
        const bool changed = enabled_.load() != enabled;
        const bool ready = adapter_.isBuildVerified() && dd1_hooks::hooksArmed();
        dinput_inject::setHarnessEnabled(enabled && ready);
        if (changed) {
            // Serialize mode changes with grants and the in-session audio toggle.
            {
                std::lock_guard session(sessionMutex_);
                enabled_ = enabled;
                adapter_.setAudioVoiceEnabled(!enabled && config_.audioVoiceEnabled);
            }
            if (!enabled) {
                std::lock_guard lock(commandMutex_);
                std::erase_if(commands_, [](const auto& cmd) { return cmd.harness; });
                deferredLogged_ = false;
            }
        }
        if (changed || (enabled && !lastPublishMs_)) writeStatus();
        const auto consume = [&](const std::filesystem::path& path, bool harness) {
            if (!regularFile(path)) return false;
            std::ifstream file(path, std::ios::binary);
            std::string line;
            if (!std::getline(file, line) || line.empty()) return false;
            file.close();
            if (!DeleteFileW(path.c_str())) return false;
            return parseCommand(line, harness);
        };
        if (ready) {
            std::deque<std::string> pending;
            {
                std::lock_guard lock(commandMutex_);
                pending.swap(uiCommands_);
            }
            for (const auto& line : pending) parseCommand(line, false);
            consume(uiPath_, false);
            if (!enabled) {
                const auto last = lastPublishMs_.load();
                const auto elapsed = GetTickCount64() - last;
                if (!last || elapsed >= 500) writeStatus();
            }
        }
        return enabled && consume(commandPath_, true);
    } catch (...) {
        log_.write("WARN command read failed");
        return false;
    }
}

bool Dd1CoopRuntime::verifyOrAutoBackupDefault(bool allowAutoBackup) {
    backupVerifiedReal_ = false;
    const auto generation = backupGeneration_.load();
    std::string manifest, directory, error;
    bool verified = false;
    bool autoCreated = false;
    try {
        {
            std::lock_guard session(sessionMutex_);
            manifest = config_.backupManifestPath;
            directory = config_.liveSaveDir;
        }
        if (manifest.empty() || directory.empty()) {
            error = "Configure backupManifestPath and liveSaveDir first";
        } else {
            const auto utf8Path = [](const std::string& s) {
                return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
            };
            const auto manifestPath = utf8Path(manifest);
            const auto liveDir = utf8Path(directory);
            auto result = ddcoop::platform::verifyBackupPair(manifestPath, liveDir, "dd1");
            verified = result.ok;
            error = std::move(result.error);
            if (!verified && allowAutoBackup) {
                const auto markerU8 = (enabledPath_.parent_path() / L"dd1_coop_dirty_session.marker").u8string();
                const std::string dirtyMarkerPath(reinterpret_cast<const char*>(markerU8.data()), markerU8.size());
                const bool dirtyOnDisk = PreSaveSanitizer::detectDirtyMarkerOnDisk(dirtyMarkerPath);
                bool faulted = false;
                bool safeToSnapshot = false;
                {
                    std::lock_guard session(sessionMutex_);
                    faulted = dirtyOnDisk || phase_ == SaveSanitizerPhase::Faulted;
                    safeToSnapshot = !faulted && !runner_ && !pendingStart_ &&
                                     phase_ == SaveSanitizerPhase::Idle &&
                                     !dd1_hooks::telemetry().riftUploadsBlocked &&
                                     !saving() && !dd1_hooks::isCrunchWorkerBusy();
                }
                if (faulted) {
                    error = "Dirty session or save fault active - restore or verify clean backup first";
                } else if (!safeToSnapshot) {
                    if (error.empty()) error = "Save or session active - retry once idle";
                } else {
                    const auto backupRoot = ddcoop::platform::resolveAutoBackupRoot(manifestPath);
                    if (backupRoot.empty()) {
                        error = "Could not resolve auto-backup folder from backupManifestPath";
                    } else {
                        const auto snap = ddcoop::platform::createVerifiedLiveBackup(backupRoot, liveDir, "dd1");
                        if (!snap.ok) {
                            error = snap.error;
                        } else {
                            ddcoop::platform::CoopUserConfig cfgCopy;
                            std::string newManifestUtf8;
                            bool committed = false;
                            {
                                std::lock_guard session(sessionMutex_);
                                if (generation == backupGeneration_ && !saving() &&
                                    !dd1_hooks::isCrunchWorkerBusy() && !runner_ && !pendingStart_ &&
                                    phase_ == SaveSanitizerPhase::Idle &&
                                    !dd1_hooks::telemetry().riftUploadsBlocked &&
                                    !PreSaveSanitizer::detectDirtyMarkerOnDisk(dirtyMarkerPath)) {
                                    const auto u8 = snap.manifestPath.u8string();
                                    newManifestUtf8.assign(reinterpret_cast<const char*>(u8.data()), u8.size());
                                    config_.backupManifestPath = newManifestUtf8;
                                    cfgCopy = config_;
                                    committed = true;
                                }
                            }
                            if (committed) {
                                const bool configSaved = ddcoop::platform::saveCoopUserConfig(configPath_, cfgCopy);
                                log_.write("event=auto_backup_created ok=1 configSaved=%d files=%zu manifest=%s",
                                           configSaved ? 1 : 0, snap.filesBackedUp, newManifestUtf8.c_str());
                                verified = true;
                                autoCreated = true;
                                error.clear();
                            } else {
                                error = "save or session changed during backup";
                            }
                        }
                    }
                }
            }
        }
    } catch (const std::exception& ex) {
        verified = false;
        error = std::string("backup verification failed: ") + ex.what();
    }
    {
        // Hash outside the locks. A concurrent save or stop retires the result.
        std::lock_guard session(sessionMutex_);
        if (verified && (generation != backupGeneration_ || saving())) {
            verified = false;
            autoCreated = false;
            error = "save or session changed during verification";
        }
        log_.write("event=verify_backup ok=%d auto=%d error=%s", verified, autoCreated ? 1 : 0, error.c_str());
        std::lock_guard lock(statusMutex_);
        message_ = verified ? (autoCreated ? "Auto-backup verified" : "Backup verified") : error;
        backupError_ = std::move(error);
        backupVerifiedReal_ = verified;
    }
    writeStatus();
    return verified;
}

bool Dd1CoopRuntime::parseCommand(const std::string& line, bool harness) {
    std::istringstream input(line);
    std::string name, extra;
    input >> name;
    name = lowerAscii(name);
    SessionCommand cmd{};
    int port{}, value{};
    if (name == "verify_backup_default") {
        if (input >> extra) {
            recordError("unexpected command arguments");
            return false;
        }
        verifyOrAutoBackupDefault(true);
        return false;
    } else if (name == "verify_backup") {
        backupVerifiedReal_ = false;
        const auto generation = backupGeneration_.load();
        std::string manifest, directory, error;
        bool verified = false;
        try {
            if (line.find('\0') != line.npos || !readPaths(input, manifest, directory)) {
                error = "expected manifest path and save directory";
            }
            if (error.empty()) {
                const auto utf8Path = [](const std::string& s) {
                    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
                };
                auto result = ddcoop::platform::verifyBackupPair(utf8Path(manifest), utf8Path(directory), "dd1");
                verified = result.ok;
                error = std::move(result.error);
            }
        } catch (const std::exception& ex) {
            error = std::string("backup verification failed: ") + ex.what();
        }
        {
            // Hash outside the locks. A concurrent save or stop retires the result.
            std::lock_guard session(sessionMutex_);
            if (verified && (generation != backupGeneration_ || saving())) {
                verified = false;
                error = "save or session changed during verification";
            }
            log_.write("event=verify_backup ok=%d auto=0 error=%s", verified, error.c_str());
            std::lock_guard lock(statusMutex_);
            message_ = verified ? "Backup verified" : error;
            backupError_ = std::move(error);
            backupVerifiedReal_ = verified;
        }
        writeStatus();
        return false;
    } else if (harness && name == "inject_key") {
        int duration{};
        if (!readKey(input, value, duration)) {
            recordError("expected inject_key <1..237> [50..500]");
            return false;
        }
        // Input can be polled in menus before the first world tick.
        if (!dd1_hooks::hooksArmed() ||
            !dinput_inject::injectKey(static_cast<std::uint8_t>(value), static_cast<std::uint32_t>(duration)))
            recordError("keyboard injection unavailable");
        return false;
    } else if (name == "host_udp" && input >> port && port > 0 && port <= 65535) {
        cmd = {Command::Host, static_cast<std::uint16_t>(port), 1};
        const bool separated = std::isspace(input.peek()) != 0;
        if (input >> extra) {
            if (!harness || !separated || extra != "synthetic") {
                recordError("unexpected host argument");
                return false;
            }
            cmd.synthetic = true;
        }
    } else if (name == "join_udp" && input >> port >> value && port > 0 && port <= 65535 &&
               value >= 2 && value <= 4) {
        cmd = {Command::Join, static_cast<std::uint16_t>(port), static_cast<std::uint32_t>(value)};
    } else if ((name == "voice_emote" || (harness && name == "voice_test")) && input >> value && value >= 0 &&
               value <= static_cast<int>(VoiceTriggerClass::CriticalWarning)) {
        cmd = {Command::Voice, 0, static_cast<std::uint32_t>(value)};
    } else if (name == "host_steam") {
        cmd.kind = Command::HostSteam;
        cmd.value = 1;
    } else if (name == "join_steam" && input >> extra && extra.find_first_not_of("0123456789") == extra.npos &&
               (cmd.lobbyId = platform::SteamLegacyLobby::parseConnectLobby("+connect_lobby " + extra))) {
        cmd.kind = Command::JoinSteam;
        cmd.value = 2;
    } else if (name == "invite_steam") {
        cmd.kind = Command::Invite;
    } else if ((name == "set_host_speaks_3p" || name == "set_audio_voice") &&
               input >> value && (value == 0 || value == 1)) {
        cmd.kind = name == "set_host_speaks_3p" ? Command::HostVoice : Command::Audio;
        cmd.value = static_cast<unsigned>(value);
    } else if (name == "stop_coop") {
        cmd.kind = Command::Stop;
    } else if (name == "recover_fault") {
        cmd.kind = Command::RecoverFault;
    } else if (harness && name == "quit") {
        cmd.kind = Command::Quit;
    } else if (harness && name == "dump" && !(input >> extra)) {
        log_.write("event=harness_dump_requested");
        return true;
    } else if ((name == "status" || (harness && name == "test_gates")) && !(input >> extra)) {
        writeStatus(name == "test_gates");
        return false;
    } else {
        recordError("invalid command");
        return false;
    }
    if (input >> extra) {
        recordError("unexpected command arguments");
        return false;
    }
    if (!adapter_.isBuildVerified() || !dd1_hooks::hooksArmed()) {
        recordError("game-thread commands unavailable in read-only mode");
        writeStatus();
        return false;
    }
    if (!harness && (cmd.kind == Command::HostSteam || cmd.kind == Command::JoinSteam) &&
        !backupVerifiedReal_.load()) {
        if (!verifyOrAutoBackupDefault(true)) return false;
    }
    std::lock_guard lock(commandMutex_);
    if (commands_.size() >= 64) {
        recordError("command queue full");
        return false;
    }
    if (cmd.kind == Command::Quit && saving() && !deferredLogged_) {
        log_.write("event=harness_quit_deferred_save_active");
        deferredLogged_ = true;
    }
    cmd.harness = harness;
    commands_.push_back(cmd);
    return false;
}

#ifndef DD1_SIG_TEST
std::unique_ptr<platform::SteamLegacyLobby> Dd1CoopRuntime::makeSteamLobby() {
    return std::make_unique<platform::SteamLegacyLobby>();
}
#endif

void Dd1CoopRuntime::start(const SessionCommand& cmd, std::uint64_t now) {
    if (runner_ || pendingStart_ || phase_ != SaveSanitizerPhase::Idle || dd1_hooks::telemetry().riftUploadsBlocked)
        return recordError("session already active or guard faulted");
    const bool steam = cmd.kind == Command::HostSteam || cmd.kind == Command::JoinSteam;
    if (!backupVerifiedReal_ && !(cmd.harness && cmd.kind == Command::Host && cmd.synthetic))
        return recordError("backup_not_verified");

    startedByHarness_ = cmd.harness;
    pendingStart_ = cmd;
    {
        std::lock_guard lock(statusMutex_);
        transportMode_ = steam ? "steam" : "udp";
        steamState_ = !steam ? "idle" : cmd.kind == Command::HostSteam ? "creating" : "joining";
        message_.clear();
    }
    if (!steam) return startRunner(cmd, now);
    if (!steamLobby_) steamLobby_ = makeSteamLobby();
    if (!steamLobby_->isValid()) return failSteam(now, "Steam unavailable");
    steamTransport_ = std::make_unique<platform::SteamLegacyTransport>(*steamLobby_);
    if (!steamTransport_->isValid() || !(cmd.kind == Command::HostSteam
        ? steamLobby_->createLobby(kMaxPartySize, "2") : steamLobby_->joinLobby(cmd.lobbyId)))
        failSteam(now, "Steam lobby request failed");
}

void Dd1CoopRuntime::failSteam(std::uint64_t now, const char* reason) {
    recordError(reason);
    stop(now);
    std::lock_guard lock(statusMutex_);
    steamState_ = "failed";
}

void Dd1CoopRuntime::pollSteam(std::uint64_t now) {
#ifndef DD1_SIG_TEST
    // Subscribe to invites even before the player has opened the lobby panel.
    if (!steamLobby_ && !enabled_ && !runner_ && !pendingStart_ && now >= nextBindMs_) {
        nextBindMs_ = now + 5000;
        auto listener = makeSteamLobby();
        if (listener->isValid()) steamLobby_ = std::move(listener);
        else listener->shutdown();
    }
#endif
    if (!steamLobby_) return;
    std::vector<LobbyEvent> events;
    steamLobby_->pollEvents(events);
    for (const auto& ev : events) {
        switch (ev.type) {
        case LobbyEventType::InviteReceived: {
            std::lock_guard lock(statusMutex_);
            pendingInviteLobbyId_ = ev.lobbyId;
            break;
        }
        case LobbyEventType::Created:
        case LobbyEventType::Joined: {
            if (!pendingStart_ || !steamTransport_ || !steamLobby_->isInLobby())
                return failSteam(now, "Steam lobby no longer available");
            if (ev.type == LobbyEventType::Created) {
                log_.write("event=dd1_steam_created lobbyId=%llu", ev.lobbyId);
                if (!steamLobby_->setMetadata("dd_coop_ver", "2"))
                    return failSteam(now, "Steam lobby metadata failed");
            } else if (!steamLobby_->hostPeerId() || steamLobby_->isHost()) {
                return failSteam(now, "Steam host unavailable");
            }
            std::lock_guard lock(statusMutex_);
            steamState_ = "in_lobby";
            steamLobbyId_ = ev.lobbyId;
            if (pendingInviteLobbyId_ == ev.lobbyId) pendingInviteLobbyId_ = 0;
            break;
        }
        case LobbyEventType::JoinFailed:
            return failSteam(now, ev.error.empty() ? "Steam lobby failed" : ev.error.c_str());
        case LobbyEventType::MemberJoined:
            if (steamTransport_) steamTransport_->accept(ev.peer);
            break;
        case LobbyEventType::MemberLeft:
            // The legacy callback already closed the session for this peer.
            if (ev.peer == steamLobby_->hostPeerId()) return failSteam(now, "Steam host left");
            break;
        case LobbyEventType::Left:
            return stop(now);
        case LobbyEventType::MetadataChanged:
            break;
        }
    }
    if (!events.empty() && steamLobby_->isInLobby()) {
        const auto count = steamLobby_->members().size();
        std::lock_guard lock(statusMutex_);
        steamMembersCount_ = static_cast<unsigned>(count);
    }
}

void Dd1CoopRuntime::startRunner(const SessionCommand& cmd, std::uint64_t now) {
    const bool steam = cmd.kind == Command::HostSteam || cmd.kind == Command::JoinSteam;
    const bool verified = backupVerifiedReal_.load();
    const bool synthetic = !verified && cmd.harness && cmd.kind == Command::Host && cmd.synthetic;
    const auto fail = [&](const char* reason) {
        if (steam) return failSteam(now, reason);
        recordError(reason);
        stop(now);
    };
    if (!verified && !synthetic) return fail("backup_not_verified");
    if (steam && (!steamTransport_ || !steamLobby_ || !steamLobby_->isInLobby()))
        return fail("Steam lobby unavailable");
    // Preserve the harness's title-screen save tests. Player sessions wait for
    // Cmc1 so the runner advertises the real profile from its first handshake.
    awaitingWorld_ = !adapter_.playerActor();
    if (awaitingWorld_ && (!cmd.harness || steam)) {
        std::lock_guard lock(statusMutex_);
        message_ = "Waiting for the world to load";
        return;
    }
    SessionRunnerConfig config;
    config.isHost = cmd.kind == Command::Host || cmd.kind == Command::HostSteam;
    config.build = adapter_.build();
    config.requestedPlayerId = cmd.value;
    config.playerName = config_.playerName.empty() ? "Player" + std::to_string(cmd.value) : config_.playerName;
    config.pawnName = config_.pawnName.empty() ? "Pawn" + std::to_string(cmd.value) : config_.pawnName;
    config.hostSpeaksIn3P = config_.hostSpeaksIn3P;
    config.tokenGenerator = token;
    config.connectionNonce = static_cast<std::uint32_t>(token());
    if (!config.connectionNonce) return fail("could not generate connection nonce");
    {
        const auto u8 = (enabledPath_.parent_path() / L"dd1_coop_dirty_session.marker").u8string();
        config.dirtyMarkerPath.assign(reinterpret_cast<const char*>(u8.data()), u8.size());
    }
    if (!config.isHost) {
        if (steam) {
            config.hostPeerId = steamLobby_->hostPeerId();
            if (const auto it = savedSteamTokens_.find(config.hostPeerId); it != savedSteamTokens_.end())
                config.reconnectToken = it->second;
            activeSteamHostPeer_ = config.hostPeerId;
        } else {
            config.hostPeerId = Transport::makeLoopbackPeerId(cmd.port);
            if (const auto it = savedTokens_.find(cmd.port); it != savedTokens_.end())
                config.reconnectToken = it->second;
            activeHostPort_ = cmd.port;
        }
    }
    ITransport* link = steamTransport_.get();
    if (!steam) {
        transport_ = std::make_unique<Transport>(config.isHost ? cmd.port : std::uint16_t{});
        if (!transport_->isValid()) return fail("UDP loopback bind failed");
        link = transport_.get();
    }
    CanonicalPartySnapshot baseline;
    if (awaitingWorld_) adapter_.invalidateParty();
    else if (!adapter_.captureParty(baseline, config.pawnVoiceTypeId, config.pawnPitchQ8))
        return fail("canonical party unavailable");
    runnerRentalIds_ = baseline.canonicalRentedPawnIds;
    runner_ = std::make_unique<CoopSessionRunner>(*link, adapter_, std::move(config));
    log_.write("event=%s testHarnessMode=%s backupVerifiedReal=%d synthetic=%d port=%u steam=%d",
               cmd.harness ? "harness_start" : "dd1_start", enabled_ ? "true" : "false", verified, synthetic,
               transport_ ? static_cast<unsigned>(transport_->boundPort()) : 0u, steam);
    if (!runner_->start(now, verified || synthetic, baseline)) return fail("runner start failed");
    pendingStart_.reset();
    std::lock_guard lock(statusMutex_);
    message_.clear();
    canonicalRentalIds_ = std::move(baseline.canonicalRentedPawnIds);
}

void Dd1CoopRuntime::stop(std::uint64_t now) {
    if (!dd1_hooks::gameThreadActive()) return;
    dd1_hooks::clearPuppetPoses();
    dinput_inject::setHarnessEnabled(false);
    ++backupGeneration_;
    backupVerifiedReal_ = false;
    awaitingWorld_ = startedByHarness_ = lowHp_ = inCombat_ = false;
    nextCombatMs_ = nextWarningMs_ = 0;
    nextCombatTickMs_ = nextAutoVoiceMs_ = nextWorldMs_ = 0;
    resetCombat();
    pendingStart_.reset();
    runnerRentalIds_.clear();
    if (runner_) {
        if (activeHostPort_ && runner_->reconnectToken())
            savedTokens_[activeHostPort_] = runner_->reconnectToken();
        if (activeSteamHostPeer_ && runner_->reconnectToken())
            savedSteamTokens_[activeSteamHostPeer_] = runner_->reconnectToken();
        runner_->stop(now);
        phase_ = runner_->saveSanitizerPhase();
        {
            std::lock_guard lock(statusMutex_);
            cached_ = runner_->status();
        }
        runner_.reset();
    }
    if (steamLobby_) steamLobby_->leaveLobby();
    if (steamTransport_) {
        steamTransport_->shutdown();
        steamTransport_.reset();
    }
    if (steamLobby_) {
        steamLobby_->shutdown();
        steamLobby_.reset();
    }
    nextBindMs_ = now + 1000;
    activeHostPort_ = 0;
    activeSteamHostPeer_ = 0;
    transport_.reset();
    adapter_.parkMainPawn(false);
    adapter_.resetParty();
    adapter_.shutdownAudio();
    std::lock_guard lock(statusMutex_);
    world_.mainPawnParkedLive = world_.extraPuppetActive = false;
    world_.extraPuppetPos = {};
    world_.extraPuppetName.clear();
    world_.remotePuppets.clear();
    transportMode_ = "none";
    steamState_ = "idle";
    steamLobbyId_ = steamMembersCount_ = 0;
    guardActive_ = dd1_hooks::telemetry().riftUploadsBlocked;
}

bool Dd1CoopRuntime::speak(VoiceTriggerClass trigger, const SessionRunnerStatus& status) {
    const bool live = status.localMainPawnMode == MainPawnMode::LiveAI &&
        !(status.activeHumanCount >= 4 || (status.activeHumanCount == 3 && (!status.isHost || status.hostSpeaksIn3P)));
    const auto priority = trigger == VoiceTriggerClass::CriticalWarning ? VoicePriority::Critical : VoicePriority::Combat;
    return runner_->submitLocalVoiceIntent(trigger, priority, 1ULL + static_cast<unsigned>(trigger), {}, live);
}

bool Dd1CoopRuntime::autoVoice(const SessionRunnerStatus& status, const ActorStateSample& local, std::uint64_t now) {
    if (status.state != SessionState::Active || !(local.flags & 1)) return false;
    bool submitted = false;
    const bool low = local.hp > 0 && local.maxHp > 0 && local.hp / local.maxHp < 0.30f;
    const bool combat = adapter_.hasActiveEnemies();
    if (low && !lowHp_ && now >= nextWarningMs_) {
        nextWarningMs_ = now + 15000;
        submitted |= speak(VoiceTriggerClass::CriticalWarning, status);
    }
    if (combat && !inCombat_ && now >= nextCombatMs_) {
        nextCombatMs_ = now + 15000;
        submitted |= speak(VoiceTriggerClass::CombatCallout, status);
    }
    lowHp_ = low;
    inCombat_ = combat;
    return submitted;
}

void Dd1CoopRuntime::recoverFault() noexcept {
    bool ok = false;
    try {
        if (backupVerifiedReal_.load() && !runner_ && !pendingStart_ && !quitPending_ && !saving() &&
            !dd1_hooks::isCrunchWorkerBusy()) {
            const auto u8 = (enabledPath_.parent_path() / L"dd1_coop_dirty_session.marker").u8string();
            const std::string markerPath(reinterpret_cast<const char*>(u8.data()), u8.size());
            ok = PreSaveSanitizer::clearDirtyMarkerAfterBackupVerify(markerPath);
        }
    } catch (...) {
        // Path conversion or marker cleanup failed. Retain both gates.
    }
    if (ok) {
        phase_ = SaveSanitizerPhase::Idle;
        dd1_hooks::setRiftBlocked(false);
        dd1_hooks::setSaveMode(SaveMode::VanillaSinglePlayer);
    }
    log_.write("event=dd1_recover_fault ok=%s", ok ? "true" : "false");
}

void Dd1CoopRuntime::resetCombat() noexcept {
    lastLocalMotionId_ = 0;
    nextActionMs_ = nextClimbMs_ = 0;
    pendingAction_ = climbingActive_ = false;
    lastClimbTarget_ = {};
}

void Dd1CoopRuntime::tickCombat(bool host, const ActorStateSample& local, std::uint64_t now) {
    const auto motion = local.activeActionId;
    if (motion != lastLocalMotionId_) {
        lastLocalMotionId_ = motion;
        pendingAction_ = motion != 0;
    }
    if (pendingAction_ && now >= nextActionMs_) {
        // Rotate +Z by the sampled XYZW quaternion, allowing non-unit input.
        const auto q = local.rotation;
        const float s = 2.f / (q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w);
        const Vec3 forward{s * (q.x*q.z + q.w*q.y), s * (q.y*q.z - q.w*q.x),
                           1.f - s * (q.x*q.x + q.y*q.y)};
        runner_->submitLocalActionEvent(motion, 0, forward);
        pendingAction_ = false;
        nextActionMs_ = now + 67;
    }
    const auto combat = adapter_.sampleCombat(host, local);
    for (const auto& kill : combat.kills) {
        const auto xp = kill.maxHp > 0 ? std::clamp(static_cast<std::uint32_t>(kill.maxHp * .5f), 50u, 5000u) : 150u;
        const auto dcp = std::max(10u, xp / 4u);
        const auto gold = std::max(25u, xp / 2u);
        if (runner_->emitEnemyKilled({nextCombatEventId_++, kill.id, 0, xp, dcp, gold, kill.position}))
            runner_->emitInstancedLoot({nextCombatEventId_++, 1u, 0, kill.position, kill.id.index});
    }
    for (const auto& hit : combat.hits)
        runner_->submitLocalHitIntent(hit.id, lastLocalMotionId_, 0, hit.damage, hit.position);
    if (climbingActive_ && combat.climbTarget != lastClimbTarget_) {
        runner_->submitLocalClimbState(lastClimbTarget_, 0, {}, false);
        climbingActive_ = false;
        lastClimbTarget_ = {};
    }
    if (combat.climbTarget.valid() && (!climbingActive_ || now >= nextClimbMs_) &&
        runner_->submitLocalClimbState(combat.climbTarget, 0, combat.climbOffset, true)) {
        climbingActive_ = true;
        lastClimbTarget_ = combat.climbTarget;
        nextClimbMs_ = now + 100;
    }
}

bool Dd1CoopRuntime::invalidateChangedPlayer() {
    const auto captured = adapter_.capturedPlayerActor();
    if (!captured || adapter_.playerActor() == captured) return false;
    adapter_.invalidateParty();
    awaitingWorld_ = true;
    std::lock_guard lock(statusMutex_);
    canonicalRentalIds_.clear();
    return true;
}

void Dd1CoopRuntime::onGameThreadTick() noexcept {
    try {
        LARGE_INTEGER startTime{};
        QueryPerformanceCounter(&startTime);
        std::lock_guard session(sessionMutex_);
        if (!dd1_hooks::gameThreadActive() || !adapter_.isBuildVerified() || !dd1_hooks::hooksArmed()) return;
        adapter_.beginFrameCache();
        struct TickScope {
            Dd1CoopRuntime& owner;
            LARGE_INTEGER start;
            ~TickScope() {
                owner.adapter_.endFrameCache();
                LARGE_INTEGER end{};
                QueryPerformanceCounter(&end);
                const auto elapsed = static_cast<std::uint64_t>(end.QuadPart - start.QuadPart);
                const auto us = elapsed * 1000000ULL / counterFrequency;
                std::lock_guard lock(owner.statusMutex_);
                ++owner.tickCount_;
                owner.totalTickUs_ += us;
                owner.maxTickUs_ = std::max(owner.maxTickUs_, us);
                if (us > 5000) ++owner.slowTicksOver5ms_;
            }
        } tick{*this, startTime};
        const auto now = GetTickCount64();
        if (!runner_ && adapter_.drawRestorePending()) adapter_.refreshSuppression();
        if (shutdownRequested_) {
            if ((runner_ || pendingStart_ || steamLobby_ || steamTransport_) && !saving()) stop(now);
            if (!runner_ && !pendingStart_ && !steamLobby_ && !steamTransport_ && !adapter_.drawRestorePending())
                shutdownReady_.notify_one();
            return;
        }

        // Defer invalidation while saving or crunch worker is busy so edits are never discarded un-restored.
        const bool busy = saving() || !adapter_.atSafePoint();
        const bool playerChanged = !busy && runner_ && invalidateChangedPlayer();
        bool worldChanged = playerChanged;
        batch_.clear();
        {
            std::lock_guard lock(commandMutex_);
            if (busy) {
                quitIdleTicks_ = 0;
                // Recovery requires an idle request. Never replay it after a save.
                std::erase_if(commands_, [this](const auto& cmd) {
                    if (cmd.kind != Command::RecoverFault) return false;
                    log_.write("event=dd1_recover_fault ok=false");
                    return true;
                });
                if (!deferredLogged_ && (quitPending_ || std::ranges::any_of(commands_, [](const auto& cmd) {
                        return cmd.kind == Command::Quit;
                    }))) {
                    log_.write("event=harness_quit_deferred_save_active");
                    deferredLogged_ = true;
                }
                return;
            }
            deferredLogged_ = false;
            batch_.swap(commands_);
        }
        const bool harness = enabled_ && harnessEnabled();
        if (!harness) {
            quitPending_ = false;
            quitIdleTicks_ = 0;
            if (startedByHarness_) stop(now);
        }
        const auto updateAudio = [&] {
            const bool enabled = !enabled_.load() && config_.audioVoiceEnabled;
            if (adapter_.audioVoiceEnabled() != enabled) adapter_.setAudioVoiceEnabled(enabled);
        };
        updateAudio();
        for (const auto& cmd : batch_) {
            if (cmd.harness && !harness) continue;
            switch (cmd.kind) {
            case Command::Host:
            case Command::Join:
            case Command::HostSteam:
            case Command::JoinSteam:
                start(cmd, now);
                break;
            case Command::Invite:
                if (!steamLobby_ || !steamLobby_->openInviteOverlay()) recordError("Steam invite unavailable");
                break;
            case Command::HostVoice: {
                config_.hostSpeaksIn3P = cmd.value != 0;
                if (runner_) runner_->setHostSpeaksIn3P(config_.hostSpeaksIn3P);
                std::lock_guard lock(statusMutex_);
                cached_.hostSpeaksIn3P = config_.hostSpeaksIn3P;
                break;
            }
            case Command::Audio:
                config_.audioVoiceEnabled = cmd.value != 0;
                updateAudio();
                break;
            case Command::Voice:
                if (!runner_ || !speak(static_cast<VoiceTriggerClass>(cmd.value), runner_->status()))
                    recordError("voice intent refused");
                break;
            case Command::Stop:
                stop(now);
                break;
            case Command::RecoverFault:
                recoverFault();
                break;
            case Command::Quit:
                quitPending_ = true;
                break;
            }
        }
        if (quitPending_) {
            if (saving() || dd1_hooks::isCrunchWorkerBusy()) {
                quitIdleTicks_ = 0;
                return;
            }
            if (++quitIdleTicks_ >= 10) {
                quitIdleTicks_ = 0;
                stop(now);
                if (saving() || dd1_hooks::isCrunchWorkerBusy()) return;
                quitPending_ = false;
                log_.write("event=harness_quit_requested");
                // WM_CLOSE only. Never force process termination during storage dispatch.
                EnumWindows(postCloseOwnWindow, static_cast<LPARAM>(GetCurrentProcessId()));
                writeStatus();
            }
        }
        pollSteam(now);
        if (pendingStart_ && (!steamTransport_ || steamLobby_->isInLobby())) {
            const auto cmd = *pendingStart_;
            startRunner(cmd, now);
        }
        const bool guard = dd1_hooks::telemetry().riftUploadsBlocked;
        {
            std::lock_guard lock(statusMutex_);
            guardActive_ = guard;
        }
        if (runner_) {
            if (awaitingWorld_ && !playerChanged && phase_ == SaveSanitizerPhase::Idle &&
                !saving() && adapter_.playerActor()) {
                CanonicalPartySnapshot baseline;
                std::uint32_t voice{};
                std::int16_t pitch{};
                if (adapter_.captureParty(baseline, voice, pitch)) {
                    awaitingWorld_ = false;
                    worldChanged = true;
                    std::lock_guard lock(statusMutex_);
                    canonicalRentalIds_ = std::move(baseline.canonicalRentedPawnIds);
                }
            }
            runner_->setRenderClockMs(highResClockMs(startTime.QuadPart));
            runner_->tick(now);
            if (activeHostPort_ && runner_->reconnectToken()) {
                savedTokens_[activeHostPort_] = runner_->reconnectToken();
            }
            if (activeSteamHostPeer_ && runner_->reconnectToken()) {
                savedSteamTokens_[activeSteamHostPeer_] = runner_->reconnectToken();
            }
            adapter_.refreshSuppression();
            if (!runner_->isRunning()) stop(now);
            else {
                auto status = runner_->status();
                if (status.state == SessionState::Active && !awaitingWorld_ && adapter_.atSafePoint()) {
                    if (!status.isHost && adapter_.features().enemySyncEnabled) {
                        adapter_.tickEnemyInterpolation(runner_->currentFractionalTick());
                    }
                    const bool combat = adapter_.features().combatSyncEnabled && now >= nextCombatTickMs_;
                    const bool voice = now >= nextAutoVoiceMs_;
                    if (combat || voice) {
                        const auto local = adapter_.sampleLocal({1, ActorKind::Arisen, 0});
                        if (combat) {
                            nextCombatTickMs_ = now + 100;
                            tickCombat(status.isHost, local, now);
                        }
                        if (voice) {
                            nextAutoVoiceMs_ = now + 250;
                            autoVoice(status, local, now);
                        }
                        status = runner_->status();
                    }
                } else {
                    resetCombat();
                }
                std::lock_guard lock(statusMutex_);
                worldChanged |= cached_.activeHumanCount != status.activeHumanCount ||
                                cached_.spawnedPuppets != status.spawnedPuppets;
                cached_ = std::move(status);
            }
        }
        // Publish party transitions immediately, even inside the sampling interval.
        if (worldChanged || now >= nextWorldMs_) {
            nextWorldMs_ = now + 250;
            // sampleLocal reuses the frame's runner/combat sample if present.
            auto world = adapter_.worldStatus();
            std::lock_guard lock(statusMutex_);
            world_ = std::move(world);
        }
        if (!batch_.empty() || now >= nextStatusMs_) {
            nextStatusMs_ = now + 1000;
            // Publish live hires even in Solo. Skip the player replacement
            // tick, just as we do for party capture above.
            auto ids = playerChanged ? std::vector<std::uint32_t>{} : adapter_.canonicalRentalIds();
            {
                std::lock_guard lock(statusMutex_);
                canonicalRentalIds_ = std::move(ids);
            }
            if (enabled_) writeStatus();
        }
    } catch (...) {
        log_.write("WARN DD1 tick failed");
    }
}

void Dd1CoopRuntime::onSaveBegin() noexcept {
    try {
        std::lock_guard lock(sessionMutex_);
        ++backupGeneration_;
        backupVerifiedReal_ = false;
        quitIdleTicks_ = 0;
        if (!runner_ || phase_ == SaveSanitizerPhase::Faulted) return;
        if (awaitingWorld_) {
            // Retry any pending Cmc2/3 edit restore even when awaiting world load.
            if (!adapter_.invalidatePartyForSave()) {
                log_.write("WARN pending Cmc2/3 restore failed during save while awaiting world");
                runner_->notifyLocalSaveEnd(false);
                phase_ = runner_->saveSanitizerPhase();
            }
            return;
        }
        // A load may replace the player between Steam callbacks.
        if (const auto captured = adapter_.capturedPlayerActor();
            captured && adapter_.playerActor() != captured) {
            if (!adapter_.invalidatePartyForSave()) {
                log_.write("WARN could not restore Cmc2/3 appearance edits during save after player change");
                runner_->notifyLocalSaveEnd(false);
                phase_ = runner_->saveSanitizerPhase();
            }
            awaitingWorld_ = true;
            resetCombat();
            std::lock_guard status(statusMutex_);
            canonicalRentalIds_.clear();
            return;
        }
        std::string error;
        PartySaveView view;
        if (!adapter_.beginPartyWrite() || !adapter_.readPartyView(view)) {
            // No trustworthy view can be submitted. Latch the guard fault
            // and keep its dirty marker and Rift block for recovery.
            log_.write("WARN serialization source unavailable");
            runner_->notifyLocalSaveEnd(false);
        } else {
            // The runner freezes IDs at start. Only after DD1 validates both
            // current slots against the refreshed baseline can we translate
            // back to those session IDs without restarting connected peers.
            if (!view.containsTransientCoopActor) {
                std::lock_guard status(statusMutex_);
                canonicalRentalIds_ = view.serializedRentedPawnIds;
                view.serializedRentedPawnIds = runnerRentalIds_;
            }
            if (!runner_->notifyLocalSaveBegin(view, error))
                log_.write("WARN notifyLocalSaveBegin failed: %s", error.c_str());
        }
        phase_ = runner_->saveSanitizerPhase();
    } catch (...) {
        log_.write("WARN save begin failed");
    }
}

void Dd1CoopRuntime::onSaveEnd() noexcept {
    try {
        std::lock_guard lock(sessionMutex_);
        const bool restored = adapter_.endPartyWrite();
        if (!runner_) return;
        if (!restored) {
            log_.write("WARN live rental restore failed");
            runner_->notifyLocalSaveEnd(false);
            std::lock_guard status(statusMutex_);
            canonicalRentalIds_.clear();
        } else if (phase_ == SaveSanitizerPhase::WriteInProgress && !runner_->notifyLocalSaveEnd(true)) {
            log_.write("WARN notifyLocalSaveEnd failed");
        }
        phase_ = runner_->saveSanitizerPhase();
    } catch (...) {
        log_.write("WARN save end failed");
    }
}

void Dd1CoopRuntime::shutdown() noexcept {
    try {
        std::unique_lock lock(sessionMutex_);
        shutdownRequested_ = true;
        dinput_inject::setHarnessEnabled(false);
        if (dd1_hooks::gameThreadActive()) {
            stop(GetTickCount64());
        } else {
            // Keep the monitor asleep while the verified frame callback
            // finishes a save or retries a temporarily missing Main Pawn.
            shutdownReady_.wait(lock, [this] {
                return !runner_ && !pendingStart_ && !steamTransport_ && !steamLobby_ && !adapter_.drawRestorePending();
            });
        }
        adapter_.shutdownAudio();
        if (adapter_.isBuildVerified() && dd1_hooks::hooksArmed()) writeStatus();
    } catch (...) {
        log_.write("WARN harness shutdown failed");
    }
}

OverlaySnapshot Dd1CoopRuntime::overlaySnapshot() const {
    OverlaySnapshot result;
    result.subtitles = adapter_.activeSubtitles(GetTickCount64());
    result.audioVoiceEnabled = adapter_.audioVoiceEnabled();
    result.testHarnessMode = enabled_.load();
    result.backupVerifiedReal = backupVerifiedReal_.load();
    result.faulted = phase_ == SaveSanitizerPhase::Faulted;
    std::lock_guard lock(statusMutex_);
    result.guardActive = guardActive_;
    result.hostSpeaksIn3P = cached_.hostSpeaksIn3P;
    result.extraPuppetActive = world_.extraPuppetActive;
    result.extraPuppetName = world_.extraPuppetName;
    result.localStageNo = world_.localStageNo;
    result.remotePuppets = world_.remotePuppets;
    result.steamLobbyId = steamLobbyId_;
    result.launchConnectLobbyId = launchConnectLobbyId_;
    result.pendingInviteLobbyId = pendingInviteLobbyId_;
    result.steamMembersCount = steamMembersCount_;
    result.activeHumanCount = cached_.activeHumanCount;
    for (size_t i = 0; i < cached_.slotRoles.size(); ++i)
        result.slotRoles[i] = roles[static_cast<unsigned>(cached_.slotRoles[i])];
    result.state = states[static_cast<unsigned>(cached_.state)];
    result.transportMode = transportMode_;
    result.steamState = steamState_;
    result.mainPawnMode = cached_.localMainPawnMode == MainPawnMode::LiveAI ? "Live AI" : "Parked";
    result.message = message_;
    return result;
}

void Dd1CoopRuntime::writeStatus(bool testGates) {
    std::lock_guard publish(publishMutex_);
    const auto now = GetTickCount64();
    lastPublishMs_ = now;
    const auto subtitles = adapter_.activeSubtitles(now);
    std::unique_lock lock(statusMutex_);
    const auto& s = cached_;
    const auto h = dd1_hooks::telemetry();
    const auto phase = phase_.load();
    const bool coop = s.state != SessionState::Solo;
    const bool sanitized = h.saveMode == SaveMode::CoopIndividualSanitized;
    const bool gatesOk = h.hooksArmed && h.steamHookArmed && sanitized == coop &&
                         h.riftUploadsBlocked == coop && phase != SaveSanitizerPhase::Faulted;
    const char* mode = sanitized ? "CoopIndividualSanitized" :
        (h.saveMode == SaveMode::ReadOnlySafe ? "ReadOnlySafe" : "VanillaSinglePlayer");
    if (testGates) {
        log_.write("event=test_gates ok=%d hooksArmed=%d steamHookArmed=%d saveWriteInProgress=%d "
                   "blockedRiftUploads=%llu riftUploadsBlocked=%d saveMode=%s",
                   gatesOk, h.hooksArmed, h.steamHookArmed, h.saveWriteInProgress,
                   h.blockedRiftUploads, h.riftUploadsBlocked, mode);
    }
    std::ostringstream out;
    out << std::boolalpha << "{\"game\":\"dd1\",\"verified\":" << adapter_.isBuildVerified()
        << ",\"testHarnessMode\":" << enabled_.load() << ",\"hooksArmed\":" << h.hooksArmed
        << ",\"transportMode\":\"" << transportMode_ << "\",\"steamState\":\"" << steamState_ << '"'
        << ",\"steamLobbyId\":" << steamLobbyId_ << ",\"steamMembersCount\":" << steamMembersCount_
        << ",\"launchConnectLobbyId\":" << launchConnectLobbyId_
        << ",\"pendingInviteLobbyId\":" << pendingInviteLobbyId_
        << ",\"hostSpeaksIn3P\":" << s.hostSpeaksIn3P
        << ",\"audioVoiceEnabled\":" << adapter_.audioVoiceEnabled()
        << ",\"audioBackend\":\"" << adapter_.audioBackend() << '"'
        << ",\"audibleVoiceCount\":" << adapter_.audibleVoiceCount()
        << ",\"extraPuppetActive\":" << world_.extraPuppetActive
        << ",\"extraPuppetPos\":[" << world_.extraPuppetPos.x << ',' << world_.extraPuppetPos.y
        << ',' << world_.extraPuppetPos.z << "],\"extraPuppetName\":";
    quote(out, world_.extraPuppetName);
    out << ",\"maxTickUs\":" << maxTickUs_ << ",\"avgTickUs\":" << (tickCount_ ? totalTickUs_ / tickCount_ : 0)
        << ",\"slowTicksOver5ms\":" << slowTicksOver5ms_
        << ",\"localStageNo\":" << world_.localStageNo << ",\"remotePuppets\":[";
    for (size_t i = 0; i < world_.remotePuppets.size(); ++i) {
        const auto& puppet = world_.remotePuppets[i];
        if (i) out << ',';
        out << "{\"displayName\":";
        quote(out, puppet.displayName);
        out << ",\"bindingState\":\"" << bindings[static_cast<unsigned>(puppet.bindingState)]
            << "\",\"stageNo\":" << puppet.stageNo << ",\"distanceMeters\":" << puppet.distanceMeters
            << ",\"hp\":" << puppet.hp << ",\"maxHp\":" << puppet.maxHp
            << ",\"downed\":" << puppet.downed << '}';
    }
    out << ']';
    out << ",\"subtitles\":[";
    for (size_t i = 0; i < subtitles.size(); ++i) {
        const auto& entry = subtitles[i];
        if (i) out << ',';
        out << "{\"ownerPlayerId\":" << entry.ownerPlayerId << ",\"utteranceId\":" << entry.utteranceId
            << ",\"speakerLabel\":";
        quote(out, entry.speakerLabel);
        out << ",\"lineText\":";
        quote(out, entry.lineText);
        out << ",\"directionCue\":";
        quote(out, entry.directionCue);
        out << ",\"voiceTypeId\":" << entry.voiceTypeId << ",\"pitchQ8\":" << entry.pitchQ8
            << ",\"distanceMeters\":" << entry.distanceMeters << ",\"remainingMs\":" << entry.expiresAtMs - now << '}';
    }
    out << ']'
        << ",\"dinputKeyboardSeen\":" << dinput_inject::keyboardSeen()
        << ",\"sKeyboardSeen\":" << dinput_inject::sKeyboardSeen()
        << ",\"sAppActive\":" << dinput_inject::sAppActive()
        << ",\"steamHookArmed\":" << h.steamHookArmed << ",\"steamCallbackTicks\":" << h.steamCallbackTicks
        << ",\"gameThreadId\":" << h.gameThreadId
        << ",\"worldActive\":" << ((world_.local.flags & 1) != 0)
        << ",\"localPos\":[" << world_.local.position.x << ',' << world_.local.position.y << ','
        << world_.local.position.z << "],\"localHp\":" << world_.local.hp
        << ",\"mainPawnPresent\":" << world_.mainPawnPresent
        << ",\"mainPawnParkedLive\":" << world_.mainPawnParkedLive
        << ",\"supportPawnsCount\":" << world_.supportPawnsCount
        << ",\"liveTransformWrites\":" << world_.liveTransformWrites
        << ",\"liveMotionWrites\":" << adapter_.liveMotionWrites()
        << ",\"poseJitterCm\":" << (std::isfinite(h.poseJitterCm) ? h.poseJitterCm : 0.0)
        << ",\"motionDetourHits\":" << h.motionDetourHits
        << ",\"motionOverwrites\":" << h.motionOverwrites
        << ",\"localMotionId\":" << world_.local.activeActionId
        << ",\"locomotionState\":" << world_.local.locomotionState
        << ",\"localVelocity\":[" << world_.local.velocity.x << ',' << world_.local.velocity.y << ','
        << world_.local.velocity.z << ']'
        << ",\"canonicalRentalsCount\":" << canonicalRentalIds_.size()
        << ",\"canonicalRentalIds\":[";
    for (size_t i = 0; i < canonicalRentalIds_.size(); ++i)
        out << (i ? "," : "") << canonicalRentalIds_[i];
    out << "],\"crunchWorkerBusy\":" << dd1_hooks::isCrunchWorkerBusy()
        << ",\"backupVerifiedReal\":" << backupVerifiedReal_.load()
        << ",\"backupError\":";
    quote(out, backupError_);
    out << ",\"gatesOk\":" << gatesOk << ",\"state\":\"" << states[static_cast<unsigned>(s.state)]
        << "\",\"epoch\":" << s.epoch << ",\"sessionId\":" << s.sessionId
        << ",\"localPlayerId\":" << s.localPlayerId << ",\"isHost\":" << s.isHost
        << ",\"activeHumanCount\":" << static_cast<unsigned>(s.activeHumanCount) << ",\"slotRoles\":[";
    for (size_t i = 0; i < s.slotRoles.size(); ++i)
        out << (i ? ",\"" : "\"") << roles[static_cast<unsigned>(s.slotRoles[i])] << '"';
    out << "],\"localMainPawnMode\":\""
        << (s.localMainPawnMode == MainPawnMode::LiveAI ? "LiveAI" : "ParkedGhostSpeaker")
        << "\",\"usesExtraPuppetX\":" << s.usesExtraPuppetX
        << ",\"saveSanitizerPhase\":\"" << phases[static_cast<unsigned>(phase)]
        << "\",\"saveMode\":\"" << mode << "\",\"riftUploadsBlocked\":" << h.riftUploadsBlocked
        << ",\"saveWriteInProgress\":" << h.saveWriteInProgress << ",\"saveObserveCount\":" << h.saveObserveCount
        << ",\"riftObserveCount\":" << h.riftObserveCount << ",\"blockedRiftUploads\":" << h.blockedRiftUploads
        << ",\"aiSuppressedTicks\":" << h.aiSuppressedTicks << ",\"connectedPeers\":" << s.connectedPeers
        << ",\"spawnedPuppets\":" << s.spawnedPuppets << ",\"packetsSent\":" << s.packetsSent
        << ",\"packetsReceived\":" << s.packetsReceived << ",\"packetsRetransmitted\":" << s.packetsRetransmitted
        << ",\"snapshotsSent\":" << s.snapshotsSent << ",\"snapshotsReceived\":" << s.snapshotsReceived
        << ",\"profilesReceived\":" << s.profilesReceived << ",\"profilesRejected\":" << s.profilesRejected
        << ",\"actorSnapshotsSent\":" << s.actorSnapshotsSent << ",\"actorSnapshotsReceived\":" << s.actorSnapshotsReceived
        << ",\"snapshotsWithoutPuppet\":" << s.snapshotsWithoutPuppet
        << ",\"snapshotsInvalidSample\":" << s.snapshotsInvalidSample
        << ",\"voiceGrantsApplied\":" << s.voiceGrantsApplied << ",\"rewardsApplied\":" << s.rewardsApplied
        << ",\"profilesApplied\":" << s.profilesApplied << ",\"enemySnapshotsSent\":" << s.enemySnapshotsSent
        << ",\"enemySnapshotsReceived\":" << s.enemySnapshotsReceived << ",\"hitsApplied\":" << s.hitsApplied
        << ",\"climbStatesApplied\":" << s.climbStatesApplied << ",\"lootDropsApplied\":" << s.lootDropsApplied
        << ",\"questsSynced\":" << s.questsSynced
        << ",\"enemyDeathsApplied\":" << s.enemyDeathsApplied
        << ",\"itemPickupsApplied\":" << s.itemPickupsApplied
        << ",\"rewardDupsApplied\":" << s.rewardDupsApplied
        << ",\"worldStatesApplied\":" << s.worldStatesApplied
        << ",\"dialogueEventsApplied\":" << s.dialogueEventsApplied
        << ",\"rejectedSpoofs\":" << s.rejectedSpoofs << ",\"retiredLatePackets\":" << s.retiredLatePackets
        << ",\"errors\":[";
    bool comma = false;
    for (const auto* list : {&s.errors, static_cast<const std::vector<std::string>*>(&errors_)}) {
        for (const auto& error : *list) {
            if (comma) out << ',';
            quote(out, error);
            comma = true;
        }
    }
    out << "]}\n";
    lock.unlock();
    const auto bytes = out.str();
    const HANDLE file = CreateFileW(tempPath_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        log_.write("WARN status temp open failed (%lu)", GetLastError());
        return;
    }
    DWORD written{};
    const bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) != FALSE;
    DWORD error = ok ? ERROR_WRITE_FAULT : GetLastError();
    CloseHandle(file);
    if (ok && written == bytes.size()) {
        for (unsigned retry = 0; ; ++retry) {
            if (MoveFileExW(tempPath_.c_str(), statusPath_.c_str(), MOVEFILE_REPLACE_EXISTING)) return;
            error = GetLastError();
            if (retry == 5 || (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION)) break;
            Sleep(2);
        }
    }
    log_.write("WARN status publish failed (%lu)", error);
    DeleteFileW(tempPath_.c_str());
}
} // namespace dd1
