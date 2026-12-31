#include "dd2_runtime.hpp"
#include "ddcoop/platform/backup_verifier.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <format>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

namespace ddcoop::dd2 {
namespace {

using Transport = platform::UdpLoopbackTransport;
using SteamBackend = platform::SteamMessagesTransport::Backend;

const char* backendName(SteamBackend backend) {
    switch (backend) {
    case SteamBackend::Messages: return "Messages";
    case SteamBackend::LegacyP2P: return "LegacyP2P";
    default: return "Unavailable";
    }
}

platform::CoopUserConfig loadConfig(const std::filesystem::path& path) {
    auto loaded = platform::loadCoopUserConfig(path);
    if (!loaded) {
        platform::CoopUserConfig defaults;
        defaults.audioVoiceEnabled = false;
        return defaults;
    }
    auto& config = *loaded;
    // The shared loader defaults omitted audio to true. DD2 requires explicit opt-in.
    if (config.audioVoiceEnabled) {
        config.audioVoiceEnabled = false;
        std::ifstream file(path, std::ios::binary);
        std::string json(16384, '\0');
        file.read(json.data(), static_cast<std::streamsize>(json.size()));
        json.resize(static_cast<size_t>(file.gcount()));
        constexpr std::string_view key = "\"audioVoiceEnabled\"";
        for (auto i = json.find(key); i != std::string::npos; i = json.find(key, i + key.size())) {
            const auto colon = json.find_first_not_of(" \t\r\n", i + key.size());
            if (colon == std::string::npos || json[colon] != ':') continue;
            const auto value = json.find_first_not_of(" \t\r\n", colon + 1);
            if (value != std::string::npos && json.compare(value, 4, "true") == 0) {
                config.audioVoiceEnabled = true;
                break;
            }
        }
    }
    return config;
}

uint64_t generateToken() noexcept {
    uint64_t value{};
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&value), sizeof(value),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        return 0;
    }
    return value;
}

BOOL CALLBACK postCloseOwnWindow(HWND hwnd, LPARAM pid) noexcept {
    DWORD owner{};
    GetWindowThreadProcessId(hwnd, &owner);
    if (owner == static_cast<DWORD>(pid) && IsWindowVisible(hwnd) && !GetWindow(hwnd, GW_OWNER)) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }
    return TRUE;
}

bool regularFile(const std::filesystem::path& path) {
    const auto attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

void writeString(std::ostream& out, std::string_view value) {
    out << '"';
    for (const unsigned char c : value) {
        if (c < 32) out << std::format("\\u{:04x}", c);
        else {
            if (c == '\\' || c == '"') out << '\\';
            out << static_cast<char>(c);
        }
    }
    out << '"';
}

constexpr const char* roles[]{"Empty", "HostArisen", "HostMainPawn", "GuestArisen", "GuestMainPawn"};
constexpr const char* phases[]{"Idle", "SnapshotCanonical", "SanitizedForWrite", "WriteInProgress",
                               "RebindingCoop", "Faulted"};
constexpr const char* modes[]{"VanillaSinglePlayer", "CoopIndividualSanitized", "ReadOnlySafe"};

} // namespace

Dd2CoopRuntime::Dd2CoopRuntime(Dd2CoopAdapter& adapter, Dd2SaveGate& gate, const std::filesystem::path& root)
    : adapter_(adapter), saveGate_(gate), data_(root / "reframework" / "data") {
    config_.audioVoiceEnabled = false;
}

void Dd2CoopRuntime::recordError(const char* error) {
    logLine(std::format("error={} detail=\"{}\"", enabled_ ? "dd2_harness" : "dd2_coop", error));
    if (errors_.size() == 64) errors_.erase(errors_.begin());
    errors_.emplace_back(error);
}

bool Dd2CoopRuntime::backupCurrent() const noexcept {
    // Solo serializers have no runtime callback. Their hook count still invalidates verification.
    return backupVerifiedReal_ && verifiedSaveCount_ == saveGate_.observed();
}

void Dd2CoopRuntime::verifyBackup(std::istream& input) {
    backupVerifiedReal_ = false;
    verifiedSaveCount_ = saveGate_.observed();
    platform::BackupVerifyResult result;
    try {
        std::string manifest, directory, extra;
        // NUL cannot occur in a command. Using it as the escape keeps Windows backslashes literal.
        if (saving() || sdk::isSaveDataManagerBusy()) {
            result.error = "Save manager busy";
        } else if (input >> std::quoted(manifest, '"', '\0') >> std::quoted(directory, '"', '\0') &&
                   !(input >> extra) && !manifest.empty() && !directory.empty()) {
            const auto path = [](const std::string& utf8) {
                return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
            };
            result = ddcoop::platform::verifyBackupPair(path(manifest), path(directory), "dd2");
            if (result.ok && (saving() || sdk::isSaveDataManagerBusy() || verifiedSaveCount_ != saveGate_.observed())) {
                result.ok = false;
                result.error = "Save started during verification";
            }
        } else {
            result.error = "Expected manifest and live save directory";
        }
    } catch (...) {
        result.ok = false;
        result.error = "DD2 backup read failed";
    }
    backupError_ = result.error;
    backupVerifiedReal_ = result.ok;
    logLine(std::format("event=dd2_backup_verified ok={} files={} backupFiles={} backupError=\"{}\"",
                        backupCurrent(), result.liveFilesChecked, result.backupFilesChecked, backupError_));
}

bool Dd2CoopRuntime::verifyOrAutoBackupDefault(bool allowAutoBackup) {
    backupVerifiedReal_ = false;
    verifiedSaveCount_ = saveGate_.observed();
    platform::BackupVerifyResult result;
    bool autoCreated = false;
    try {
        if (saving() || sdk::isSaveDataManagerBusy()) {
            result.error = "Save manager busy";
        } else if (config_.backupManifestPath.empty() || config_.liveSaveDir.empty()) {
            result.error = "Configure backupManifestPath and liveSaveDir first";
        } else {
            const auto path = [](const std::string& utf8) {
                return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
            };
            const auto manifestPath = path(config_.backupManifestPath);
            const auto liveDir = path(config_.liveSaveDir);
            result = ddcoop::platform::verifyBackupPair(manifestPath, liveDir, "dd2");
            if (!result.ok && allowAutoBackup) {
                const auto markerU8 = (data_ / "dd2_coop_dirty_session.marker").u8string();
                const std::string dirtyMarkerPath(reinterpret_cast<const char*>(markerU8.data()), markerU8.size());
                const bool dirtyOnDisk = PreSaveSanitizer::detectDirtyMarkerOnDisk(dirtyMarkerPath);
                const bool faulted = dirtyOnDisk || lastStatus_.saveSanitizerPhase == SaveSanitizerPhase::Faulted;
                const bool safeToSnapshot = !faulted && !runner_ && !steamTransport_ && !stopPending_ &&
                                            !quitPending_ && lastStatus_.saveSanitizerPhase == SaveSanitizerPhase::Idle &&
                                            !saveGate_.riftUploadsBlocked() && !saving() && !sdk::isSaveDataManagerBusy();
                if (faulted) {
                    result.error = "Dirty session or save fault active - restore or verify clean backup first";
                } else if (!safeToSnapshot) {
                    if (result.error.empty()) result.error = "Save or session active - retry once idle";
                } else {
                    const auto backupRoot = ddcoop::platform::resolveAutoBackupRoot(manifestPath);
                    if (backupRoot.empty()) {
                        result.error = "Could not resolve auto-backup folder from backupManifestPath";
                    } else {
                        const auto snap = ddcoop::platform::createVerifiedLiveBackup(backupRoot, liveDir, "dd2");
                        if (!snap.ok) {
                            result.error = snap.error;
                        } else if (saving() || sdk::isSaveDataManagerBusy() ||
                                   verifiedSaveCount_ != saveGate_.observed() ||
                                   PreSaveSanitizer::detectDirtyMarkerOnDisk(dirtyMarkerPath)) {
                            result.error = "Save started during backup";
                        } else {
                            const auto newU8 = snap.manifestPath.u8string();
                            config_.backupManifestPath.assign(reinterpret_cast<const char*>(newU8.data()), newU8.size());
                            const bool configSaved = platform::saveCoopUserConfig(data_ / "dd2_coop_config.json", config_);
                            logLine(std::format("event=dd2_auto_backup_created ok=true configSaved={} files={} manifest=\"{}\"",
                                                configSaved, snap.filesBackedUp, config_.backupManifestPath));
                            result.ok = true;
                            result.error.clear();
                            result.liveFilesChecked = snap.filesBackedUp;
                            result.backupFilesChecked = snap.filesBackedUp;
                            autoCreated = true;
                        }
                    }
                }
            }
            if (result.ok && (saving() || sdk::isSaveDataManagerBusy() || verifiedSaveCount_ != saveGate_.observed())) {
                result.ok = false;
                autoCreated = false;
                result.error = "Save started during verification";
            }
        }
    } catch (...) {
        result.ok = false;
        autoCreated = false;
        result.error = "DD2 backup read failed";
    }
    backupError_ = result.error;
    backupVerifiedReal_ = result.ok;
    logLine(std::format("event=dd2_backup_verified ok={} auto={} files={} backupFiles={} backupError=\"{}\"",
                        backupCurrent(), autoCreated, result.liveFilesChecked, result.backupFilesChecked, backupError_));
    return backupCurrent();
}

void Dd2CoopRuntime::warnFault() noexcept {
    if (!faultWarned_.exchange(true)) {
        logLine("WARN=dd2_save_sanitizer_faulted recovery=\"stop_coop, verify_backup, recover_fault\"");
    }
}

void Dd2CoopRuntime::recoverFault() {
    if (lastStatus_.saveSanitizerPhase == SaveSanitizerPhase::Faulted ||
        (runner_ && runner_->saveSanitizerPhase() == SaveSanitizerPhase::Faulted)) warnFault();
    bool ok = false;
    try {
        if (backupCurrent() && !runner_ && !stopPending_ && !quitPending_ && !saving() &&
            !sdk::isSaveDataManagerBusy()) {
            ok = saveGate_.recoverFault(data_ / "dd2_coop_dirty_session.marker", verifiedSaveCount_);
        }
    } catch (...) {
        logLine("error=dd2_recovery_failed");
    }
    if (ok) {
        lastStatus_.saveSanitizerPhase = SaveSanitizerPhase::Idle;
        lastStatus_.riftUploadsBlocked = false;
        faultWarned_ = false;
    }
    logLine(std::format("event=dd2_recover_fault ok={}", ok));
}

bool Dd2CoopRuntime::canStart(bool synthetic) {
    if (!saveGate_.hooksArmed() || !adapter_.atSafePoint() || runner_ || saveGate_.riftUploadsBlocked() ||
        lastStatus_.saveSanitizerPhase != SaveSanitizerPhase::Idle) {
        recordError("Session active or save gates unavailable");
        return false;
    }
    if (!synthetic && !backupCurrent()) {
        recordError("Verify the DD2 backup before host or join");
        return false;
    }
    return true;
}

void Dd2CoopRuntime::startRunner(bool host, uint16_t port, PlayerId playerId, bool synthetic) {
    // Recheck verification after asynchronous lobby admission, before arming the save guard.
    const bool steam = steamTransport_ != nullptr;
    if ((steam && synthetic) || !canStart(synthetic)) return;
    const bool world = sdk::isGamePlaying() || sdk::isInGamePhase();
    if (synthetic && world) return recordError("Synthetic sessions require an unloaded world");
    const auto rentals = sdk::readCanonicalPartyIds();
    if (!rentals && world) return recordError("Cannot read canonical DD2 party");
    SessionRunnerConfig config;
    config.isHost = host;
    config.build = adapter_.build();
    config.requestedPlayerId = playerId;
    config.playerName = config_.playerName.empty() ? std::format("Player{}", playerId) : config_.playerName;
    if (steam && steamTransport_ && steamTransport_->localPeerId() != 0 && config.playerName == "Arisen") {
        config.playerName = std::format("Arisen#{:04X}", static_cast<uint16_t>(steamTransport_->localPeerId() & 0xFFFFu));
    }
    config.pawnName = config_.pawnName.empty() ? std::format("Pawn{}", playerId) : config_.pawnName;
    config.hostSpeaksIn3P = config_.hostSpeaksIn3P;
    {
        // Derive a stable distinct voice/pitch per player identity when live pawn voice isn't read yet.
        const std::string voiceKey = config.playerName + "\x1f" + config.pawnName + "\x1f" +
                                     std::to_string(steam && steamTransport_ ? steamTransport_->localPeerId() : static_cast<uint64_t>(port));
        uint32_t h = 2166136261u;
        for (unsigned char c : voiceKey) {
            h = (h ^ c) * 16777619u;
        }
        config.pawnVoiceTypeId = 1u + (h % 24u);
        config.pawnPitchQ8 = static_cast<int16_t>(static_cast<int>((h >> 8) % 256u) - 128);
    }
    config.tokenGenerator = generateToken;
    config.connectionNonce = static_cast<uint32_t>(generateToken());
    if (!config.connectionNonce) return recordError("CSPRNG nonce generation failed");
    {
        const auto u8 = (data_ / "dd2_coop_dirty_session.marker").u8string();
        config.dirtyMarkerPath.assign(reinterpret_cast<const char*>(u8.data()), u8.size());
    }
    if (steam) {
        if (!host) {
            config.hostPeerId = steamLobby_->hostPeerId();
            if (const auto it = savedSteamTokens_.find(config.hostPeerId); it != savedSteamTokens_.end()) {
                config.reconnectToken = it->second;
            }
        }
        runner_ = std::make_unique<CoopSessionRunner>(*steamTransport_, adapter_, std::move(config));
    } else {
        if (!host) {
            config.hostPeerId = Transport::makeLoopbackPeerId(port);
            if (const auto it = savedTokens_.find(port); it != savedTokens_.end()) {
                config.reconnectToken = it->second;
            }
        }
        auto transport = std::make_unique<Transport>(host ? port : uint16_t{});
        if (!transport->isValid() || !transport->boundPort()) return recordError("UDP loopback bind failed");
        transport_ = std::move(transport);
        runner_ = std::make_unique<CoopSessionRunner>(*transport_, adapter_, std::move(config));
    }
    activeHostPort_ = (host || steam) ? 0 : port;
    activeSteamHostPeer_ = (!host && steam && steamLobby_) ? steamLobby_->hostPeerId() : 0;
    baseline_ = {};
    if (rentals) baseline_.canonicalRentedPawnIds = *rentals;
    synthetic_ = synthetic;
    awaitingWorld_ = !world && baseline_.canonicalRentedPawnIds.empty();
    if (!saveGate_.beginPartyRefresh()) {
        stop();
        return recordError("Save began during session startup");
    }
    saveView(true);
    runnerRentals_ = baseline_.canonicalRentedPawnIds;
    logLine(std::format("event={} testHarnessMode={} syntheticBackupVerified={} backupVerifiedReal={} "
                        "host={} port={} canonicalRentalsCount={}", startedByHarness_ ? "harness_start" : "dd2_start",
                        enabled_, synthetic_, backupCurrent(), host, transport_ ? transport_->boundPort() : 0,
                        baseline_.canonicalRentedPawnIds.size()));
    if (!runner_->start(GetTickCount64(), backupCurrent() || synthetic_, baseline_) ||
        !saveGate_.setRuntime(this)) {
        recordError("Session start failed");
        stop();
    }
}

bool Dd2CoopRuntime::bindSteam() {
    if (steamLobby_) return steamLobby_->isValid();
    // Keep an idle listener for Steam invitations. No transport or session until host/join.
    auto lobby = std::make_unique<platform::SteamMessagesLobby>();
    if (!lobby->isValid()) {
        lobby->shutdown();
        nextSteamBindMs_ = GetTickCount64() + 10000;
        return false;
    }
    steamLobby_ = std::move(lobby);
    return true;
}

void Dd2CoopRuntime::requestSteam(uint64_t lobbyId, bool harness) {
    if (steamTransport_) return recordError("Steam lobby already active or pending");
    if (!canStart(false)) return;
    if (!bindSteam()) return failSteam("Steam is unavailable");
    startedByHarness_ = harness;
    steamTransport_ = std::make_unique<platform::SteamMessagesTransport>(*steamLobby_);
    steamState_ = lobbyId ? SteamState::Joining : SteamState::Creating;
    if (!steamTransport_->isValid() ||
        !(lobbyId ? steamLobby_->joinLobby(lobbyId) : steamLobby_->createLobby(4, "1"))) {
        failSteam("Steam lobby request failed");
    }
}

void Dd2CoopRuntime::failSteam(const char* error) {
    recordError(error);
    steamState_ = SteamState::Failed;
    stop();
}

void Dd2CoopRuntime::pollSteam() {
    std::vector<LobbyEvent> events;
    steamLobby_->pollEvents(events);
    for (const auto& ev : events) {
        nextStatusMs_ = 0;
        switch (ev.type) {
        case LobbyEventType::InviteReceived:
            pendingInviteLobbyId_ = ev.lobbyId;
            break;
        case LobbyEventType::Created:
        case LobbyEventType::Joined: {
            const bool host = ev.type == LobbyEventType::Created;
            if (!steamTransport_ || !steamLobby_->isInLobby() ||
                steamState_ != (host ? SteamState::Creating : SteamState::Joining)) {
                return failSteam("Unexpected Steam lobby admission");
            }
            if (host && !steamLobby_->setMetadata("dd_coop_ver", "1")) {
                return failSteam("Cannot publish Steam lobby version");
            }
            logLine(std::format("event=dd2_steam_{} lobbyId={} backend={}", host ? "created" : "joined",
                                ev.lobbyId, backendName(steamTransport_->backend())));
            steamState_ = SteamState::InLobby;
            startRunner(host, 0, host ? 1 : 2, false);
            if (!runner_ || stopPending_) {
                steamState_ = SteamState::Failed;
                if (steamTransport_ && !stopPending_) stop();
                return;
            }
            if (pendingInviteLobbyId_ == ev.lobbyId) pendingInviteLobbyId_ = 0;
            if (launchConnectLobbyId_ == ev.lobbyId) launchConnectLobbyId_ = 0;
            break;
        }
        case LobbyEventType::JoinFailed:
            return failSteam(ev.error.empty() ? "Steam lobby admission failed" : ev.error.c_str());
        case LobbyEventType::MemberJoined:
            if (steamTransport_) steamTransport_->accept(ev.peer);
            break;
        case LobbyEventType::MemberLeft:
            logLine(std::format("event=dd2_steam_member_left peer={}", ev.peer));
            if (steamTransport_ && ev.peer == steamLobby_->hostPeerId()) {
                return failSteam("Steam lobby host left");
            }
            break;
        case LobbyEventType::Left:
            if (steamTransport_) return stop();
            break;
        case LobbyEventType::MetadataChanged:
            break;
        }
    }
}

void Dd2CoopRuntime::shutdownSteam() {
    if (steamLobby_) steamLobby_->leaveLobby();
    if (steamTransport_) {
        steamTransport_->shutdown();
        steamTransport_.reset();
    }
    if (steamLobby_) {
        steamLobby_->shutdown();
        steamLobby_.reset();
        nextSteamBindMs_ = GetTickCount64() + 1000;
    }
}

void Dd2CoopRuntime::stop(bool terminating) {
    resetCombat();
    if (!terminating && (saving() || sdk::isSaveDataManagerBusy())) {
        stopPending_ = true;
        return;
    }
    if (terminating) adapter_.shutdownAudio();
    backupVerifiedReal_ = false;
    if (!saveGate_.setRuntime(nullptr, terminating)) {
        stopPending_ = true;
        return;
    }
    if (runner_) {
        if (activeHostPort_ && runner_->reconnectToken()) {
            savedTokens_[activeHostPort_] = runner_->reconnectToken();
        }
        if (activeSteamHostPeer_ && runner_->reconnectToken()) {
            savedSteamTokens_[activeSteamHostPeer_] = runner_->reconnectToken();
        }
        runner_->stop(GetTickCount64());
        lastStatus_ = runner_->status();
        if (lastStatus_.saveSanitizerPhase == SaveSanitizerPhase::Faulted) warnFault();
        runner_.reset();
    }
    shutdownSteam();
    if (steamState_ != SteamState::Failed) steamState_ = SteamState::Idle;
    adapter_.restorePawns();
    if (!terminating) updateAudio();
    voice_ = {};
    nextStatusMs_ = 0;
    baseline_ = {};
    runnerRentals_.clear();
    latestParty_.reset();
    awaitingWorld_ = synthetic_ = startedByHarness_ = false;
    activeHostPort_ = 0;
    activeSteamHostPeer_ = 0;
    transport_.reset();
    stopPending_ = false;
}

std::optional<PartySaveView> Dd2CoopRuntime::saveView(bool refreshBaseline) {
    // Engine callbacks can also run outside our application entry. Only the
    // UpdateBehavior thread may traverse managed objects. Publish values only.
    const bool live = sdk::onUpdate();
    auto ids = live ? sdk::readCanonicalPartyIds() : std::nullopt;
    std::lock_guard lock(partyMutex_);
    if (live) {
        latestParty_.reset();
        if (ids) {
            auto& party = latestParty_.emplace();
            party.serializedRentedPawnIds = std::move(*ids);
            party.containsTransientCoopActor = adapter_.containsTransientActor(
                party.serializedRentedPawnIds, baseline_.canonicalRentedPawnIds);
        }
    }
    const auto& view = latestParty_;
    if (refreshBaseline && view && !view->containsTransientCoopActor && !saving() &&
        view->serializedRentedPawnIds != baseline_.canonicalRentedPawnIds) {
        baseline_.canonicalRentedPawnIds = view->serializedRentedPawnIds;
    }
    return view;
}

void Dd2CoopRuntime::updateParty() {
    const bool world = sdk::isGamePlaying();
    if (synthetic_ && (world || sdk::isInGamePhase())) {
        logLine("event=dd2_synthetic_stop_world_load");
        stop();
        return;
    }
    const auto view = saveView(true);
    if (awaitingWorld_ && world && view && !view->containsTransientCoopActor &&
        runner_->saveSanitizerPhase() == SaveSanitizerPhase::Idle) {
        awaitingWorld_ = false;
        logLine(std::format("event=dd2_party_loaded canonicalRentalsCount={}", view->serializedRentedPawnIds.size()));
    }
}

bool Dd2CoopRuntime::onSaveRequestCheck() noexcept {
    try {
        if (!runner_) return true;
        if (runner_->saveSanitizerPhase() == SaveSanitizerPhase::Faulted) {
            warnFault();
            return false;
        }
        const auto view = saveView(true);
        return view && !view->containsTransientCoopActor;
    } catch (...) {
        logLine("error=dd2_save_request_check");
        return false;
    }
}

bool Dd2CoopRuntime::onSaveBegin() noexcept {
    backupVerifiedReal_ = false;
    try {
        if (!runner_) return false;
        std::string error;
        auto view = saveView(false);
        if (!view) {
            logLine("error=dd2_party_unavailable_at_save");
            return false;
        }
        // The runner freezes rental IDs at start. Translate only a verified
        // exact match to that snapshot, never changing the game's serialized list.
        if (!view->containsTransientCoopActor &&
            view->serializedRentedPawnIds == baseline_.canonicalRentedPawnIds) {
            view->serializedRentedPawnIds = runnerRentals_;
        }
        if (runner_->notifyLocalSaveBegin(*view, error)) return true;
        if (runner_->saveSanitizerPhase() == SaveSanitizerPhase::Faulted) warnFault();
        logLine(error);
    } catch (...) {
        logLine("error=dd2_save_begin");
    }
    return false;
}

void Dd2CoopRuntime::onSaveEnd() noexcept {
    try {
        // The post hook marks serializer return. IsBusy still guards asynchronous disk I/O.
        if (runner_ && !runner_->notifyLocalSaveEnd(true)) {
            if (runner_->saveSanitizerPhase() == SaveSanitizerPhase::Faulted) warnFault();
            logLine("error=dd2_save_end_rejected");
        }
    } catch (...) {
        logLine("error=dd2_save_end");
    }
}

bool Dd2CoopRuntime::saving() const {
    return saveGate_.isSaveWriteInProgress() ||
        (runner_ ? runner_->saveSanitizerPhase() : lastStatus_.saveSanitizerPhase) == SaveSanitizerPhase::WriteInProgress;
}

void Dd2CoopRuntime::tryQuit() {
    // A complete serializer call can also fit between two UpdateBehavior frames.
    const auto observed = saveGate_.observed();
    if (observed != quitSaveCount_) {
        quitSaveCount_ = observed;
        quitIdleFrames_ = 0;
    }
    if (saving() || sdk::isSaveDataManagerBusy()) {
        quitIdleFrames_ = 0;
        if (!quitDeferred_) logLine("event=harness_quit_deferred_save_active");
        quitDeferred_ = true;
        return;
    }
    if (++quitIdleFrames_ < 10) return;
    quitIdleFrames_ = 0;
    stop();
    // Restoring live components can itself start another save.
    if (stopPending_ || saving() || sdk::isSaveDataManagerBusy() || saveGate_.observed() != observed) return;
    quitPending_ = quitDeferred_ = false;
    logLine("event=harness_quit_requested");
    EnumWindows(postCloseOwnWindow, static_cast<LPARAM>(GetCurrentProcessId()));
}

void Dd2CoopRuntime::updateAudio() {
    const bool audible = !enabled_ && config_.audioVoiceEnabled;
    if (adapter_.audioVoiceEnabled() != audible) adapter_.setAudioVoiceEnabled(audible);
}

bool Dd2CoopRuntime::submitVoice(VoiceTriggerClass trigger) {
    if (!runner_) return false;
    const auto s = runner_->status();
    // The runner checks evaluateVoiceEligibility against the actual seated roster.
    const bool live = s.localMainPawnMode == MainPawnMode::LiveAI &&
                      !(s.isHost && s.activeHumanCount == 3 && s.hostSpeaksIn3P);
    const auto priority = trigger == VoiceTriggerClass::CriticalWarning
        ? VoicePriority::Critical : VoicePriority::Combat;
    return runner_->submitLocalVoiceIntent(trigger, priority, 1ULL + static_cast<LineKey>(trigger), {}, live);
}

void Dd2CoopRuntime::updateVoice(uint64_t now) {
    if (synthetic_ || !sdk::isGamePlaying() || runner_->status().state != SessionState::Active) return;
    const auto player = sdk::sampleTransform(sdk::manualPlayer());
    if (!(player.flags & 1)) return;
    const bool low = player.hp > 0 && player.maxHp > 0 && player.hp / player.maxHp < 0.30f;
    const bool engaged = std::ranges::any_of(sdk::enemies(), [](auto enemy) { return enemy != nullptr; });
    if (low && !voice_.lowHp && now >= voice_.nextWarningMs) {
        submitVoice(VoiceTriggerClass::CriticalWarning);
        voice_.nextWarningMs = now + 15000;
    }
    if (engaged && !voice_.engaged && now >= voice_.nextCombatMs) {
        submitVoice(VoiceTriggerClass::CombatCallout);
        voice_.nextCombatMs = now + 15000;
    }
    voice_.lowHp = low;
    voice_.engaged = engaged;
}

void Dd2CoopRuntime::resetCombat() {
    adapter_.resetCombat();
    hostCombatEnemies_.clear();
    guestCombatEnemies_.clear();
    lastQuestStages_.clear();
    combatPlayer_ = 0;
    lastLocalMotionId_ = 0;
    nextActionMs_ = nextClimbMs_ = nextQuestPollMs_ = 0;
    lastClimbTarget_ = {};
    // Keep event IDs monotonic across world changes and reconnects.
}

void Dd2CoopRuntime::updateQuests(uint64_t now, bool host) {
    if (now < nextQuestPollMs_) return;
    nextQuestPollMs_ = now + 1000;
    for (const auto& q : sdk::sampleActiveQuests()) {
        adapter_.observeQuest(q, host);
        if (!host) continue;
        const auto [it, first] = lastQuestStages_.try_emplace(q.questId, q.stage);
        if (first || q.stage <= it->second) continue;
        if (runner_->emitQuestSync(QuestSyncEventMsg{nextCombatEventId_++, q.questId, it->second, q.stage, q.kind})) {
            it->second = q.stage;
        }
    }
}

void Dd2CoopRuntime::updateEnemies(bool host, const ActorStateSample& player, bool findClimbTarget) {
    auto& tracked = host ? hostCombatEnemies_ : guestCombatEnemies_;
    const auto slots = sdk::enemies(true);
    std::erase_if(tracked, [slots](const auto& entry) {
        return entry.first > slots.size() || !slots[entry.first - 1];
    });
    NetId nearest{};
    Vec3 offset{};
    float nearestSq = 12.0f * 12.0f;
    for (size_t i = 0; i < slots.size(); ++i) {
        const auto enemy = slots[i];
        if (!enemy) continue;
        const NetId enemyId{0, ActorKind::Enemy, static_cast<uint16_t>(i + 1)};
        const auto charaId = sdk::characterId(enemy);
        if (!charaId || !*charaId) continue;
        const auto identity = reinterpret_cast<uintptr_t>(enemy);
        auto& prior = tracked[enemyId.index];
        if (prior.identity != identity || prior.charaId != *charaId) {
            adapter_.clearEnemyCredit(enemyId.index);
            prior = {identity, *charaId};
        }
        if (prior.deadReported) continue;
        const bool dead = sdk::isEnemyDead(enemy);
        if (dead && !prior.lastHp) continue;
        const auto hp = sdk::enemyHp(enemy);
        if (!hp && !dead) continue;
        const float curHp = hp.value_or(0.0f);
        const bool killed = dead || curHp <= 0.0f;
        if (prior.lastHp > 0.0f && killed) adapter_.observeEnemyKill(enemyId.index);
        if (host && killed) {
            if (prior.lastHp <= 0.0f) continue;
            prior.deadReported = true;
            const auto exp = sdk::characterExp(enemy);
            const auto xp = static_cast<uint32_t>(exp > 0 ? std::clamp(exp, 25, 25000) : 150);
            const auto dcp = std::max(10u, xp / 4u);
            const auto gold = std::max(25u, xp / 2u);
            const EnemyKilledMsg kill{nextCombatEventId_++, enemyId, *charaId, xp, dcp, gold, prior.lastPos};
            if (runner_->emitEnemyKilled(kill)) adapter_.queueEnemyDeath(kill);
            runner_->emitInstancedLoot(InstancedLootDropMsg{nextCombatEventId_++, *charaId, *charaId,
                                                           prior.lastPos, static_cast<uint32_t>(enemyId.index)});
            continue;
        }
        // Guests only need a fresh position for a hit point or a climb search.
        if (!host && !findClimbTarget && prior.lastHp > 0.0f && prior.lastHp <= curHp) {
            prior.lastHp = curHp;
            continue;
        }
        const auto pos = sdk::characterPosition(enemy);
        if (pos && sdk::validPose(*pos, {})) prior.lastPos = *pos;
        else if (!prior.lastHp) continue;
        if (!host && hp && prior.lastHp > curHp) {
            const auto baseline = adapter_.guestHitBaseline(enemyId.index, enemy, *charaId, prior.lastHp);
            const float delta = baseline.value_or(curHp) - curHp;
            if (delta > 0.5f) {
                runner_->submitLocalHitIntent(enemyId, player.activeActionId, 0, delta, prior.lastPos);
            }
        }
        prior.lastHp = curHp;
        if (!findClimbTarget || killed || !pos) continue;
        const Vec3 local{player.position.x - pos->x, player.position.y - pos->y, player.position.z - pos->z};
        const auto distanceSq = local.x * local.x + local.y * local.y + local.z * local.z;
        if (distanceSq <= nearestSq) {
            nearestSq = distanceSq;
            nearest = enemyId;
            offset = local;
        }
    }
    if (nearest.valid() && runner_->submitLocalClimbState(nearest, 0, offset, true)) {
        lastClimbTarget_ = nearest;
    }
}

void Dd2CoopRuntime::updateCombat(uint64_t now) {
    if (synthetic_ || !adapter_.atSafePoint()) return;
    const auto status = runner_->status();
    if (status.state != SessionState::Active) return;
    if (!sdk::isGamePlaying()) {
        if (combatPlayer_) resetCombat();
        return;
    }
    const auto character = sdk::manualPlayer();
    if (!character) {
        if (combatPlayer_) resetCombat();
        return;
    }
    const auto identity = reinterpret_cast<uintptr_t>(character);
    if (combatPlayer_ && combatPlayer_ != identity) resetCombat();
    combatPlayer_ = identity;
    updateQuests(now, status.isHost);

    uint32_t bankId{};
    const auto player = sdk::sampleTransform(character, &bankId);
    const auto motionId = player.activeActionId;
    if (!motionId) lastLocalMotionId_ = 0;
    else if (motionId != lastLocalMotionId_ && now >= nextActionMs_) {
        const auto q = player.rotation;
        const Vec3 forwardDir{2.0f * (q.x * q.z + q.w * q.y), 2.0f * (q.y * q.z - q.w * q.x),
                              1.0f - 2.0f * (q.x * q.x + q.y * q.y)};
        if (runner_->submitLocalActionEvent(motionId, bankId, forwardDir)) {
            lastLocalMotionId_ = motionId;
            nextActionMs_ = now + 67;
        }
    }
    const bool attached = sdk::isClimbingCharacter(character);
    if (!attached) {
        if (lastClimbTarget_.valid()) runner_->submitLocalClimbState(lastClimbTarget_, 0, {}, false);
        lastClimbTarget_ = {};
        nextClimbMs_ = 0;
    }
    const bool findTarget = attached && (player.flags & 1) && now >= nextClimbMs_;
    if (findTarget) nextClimbMs_ = now + 100;
    updateEnemies(status.isHost, player, findTarget);
}

void Dd2CoopRuntime::pollCommand(bool& refresh, bool harness) {
    if (harness && !enabled_) return;
    const auto path = data_ / (harness ? "dd2_coop_cmd.txt" : "dd2_coop_ui_cmd.txt");
    if (!regularFile(path)) return;
    std::ifstream file(path, std::ios::binary);
    if (!file) return;
    char buffer[1025]{};
    file.read(buffer, sizeof(buffer));
    const auto size = file.gcount();
    if (file.bad() || !size) return;
    file.close();
    if (!DeleteFileW(path.c_str())) return;
    nextStatusMs_ = 0;
    if (size > 1024 || std::memchr(buffer, 0, static_cast<size_t>(size))) {
        backupVerifiedReal_ = false;
        backupError_ = "Malformed or oversized command";
        return recordError("Malformed or oversized command");
    }
    std::istringstream input(std::string(buffer, static_cast<size_t>(size)));
    std::string command, extra;
    input >> command;
    std::ranges::transform(command, command.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    int port{}, value{};
    if (command == "status" && !(input >> extra)) {
        return; // Publish after this frame's session and save transitions.
    } else if (harness && command == "dump" && !(input >> extra)) {
        refresh = true;
        logLine("event=harness_dump_requested");
    } else if (harness && command == "quit" && !(input >> extra)) {
        quitPending_ = true;
    } else if (command == "stop_coop" && !(input >> extra)) {
        if (steamState_ == SteamState::Failed) steamState_ = SteamState::Idle;
        stopPending_ = true;
    } else if (harness && command == "test_gates" && !(input >> extra)) {
        writeStatus(true);
    } else if (command == "recover_fault" && !(input >> extra)) {
        recoverFault();
    } else if (quitPending_ || stopPending_ || saving()) {
        if (command == "verify_backup" || command == "verify_backup_default") {
            backupVerifiedReal_ = false;
            backupError_ = "Save or shutdown active";
            logLine(std::format("event=dd2_backup_verified ok=false files=0 backupError=\"{}\"", backupError_));
        }
        recordError("Save or shutdown active");
    } else if (command == "verify_backup") {
        verifyBackup(input);
    } else if (command == "verify_backup_default" && !(input >> extra)) {
        verifyOrAutoBackupDefault(true);
    } else if (command == "host_steam" && !(input >> extra)) {
        if (!harness && !backupCurrent()) {
            if (!verifyOrAutoBackupDefault(true)) {
                return recordError(backupError_.empty() ? "Auto-backup failed" : backupError_.c_str());
            }
        }
        requestSteam(0, harness);
    } else if (command == "join_steam") {
        std::string id;
        if (!(input >> id) || (input >> extra)) return recordError("Expected a Steam lobby ID");
        uint64_t lobbyId{};
        const auto end = id.data() + id.size();
        const auto parsed = std::from_chars(id.data(), end, lobbyId);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !lobbyId) return recordError("Invalid Steam lobby ID");
        if (!harness && !backupCurrent()) {
            if (!verifyOrAutoBackupDefault(true)) {
                return recordError(backupError_.empty() ? "Auto-backup failed" : backupError_.c_str());
            }
        }
        requestSteam(lobbyId, harness);
    } else if (command == "invite_steam" && !(input >> extra)) {
        if (!steamLobby_ || !steamLobby_->openInviteOverlay()) recordError("Steam invite overlay unavailable");
    } else if ((command == "set_host_speaks_3p" || command == "set_audio_voice") &&
               input >> value && (value == 0 || value == 1) && !(input >> extra)) {
        if (command == "set_host_speaks_3p") {
            config_.hostSpeaksIn3P = value != 0;
            if (runner_) runner_->setHostSpeaksIn3P(config_.hostSpeaksIn3P);
        } else {
            config_.audioVoiceEnabled = value != 0;
            updateAudio();
        }
    } else if ((command == "voice_emote" || (harness && command == "voice_test")) &&
               input >> value && value >= 0 && value <= static_cast<int>(VoiceTriggerClass::CriticalWarning) &&
               !(input >> extra)) {
        if (!submitVoice(static_cast<VoiceTriggerClass>(value))) recordError("Voice intent refused");
    } else if (command == "host_udp" || command == "join_udp") {
        const bool host = command == "host_udp";
        value = 1;
        if (!(input >> port) || port < 1 || port > 65535 ||
            (!host && (!(input >> value) || value < 2 || value > 4))) return recordError("Invalid UDP command");
        std::string mode;
        if ((input >> mode) && (!harness || mode != "synthetic" || (input >> extra))) {
            return recordError("Invalid UDP mode");
        }
        if (runner_ || steamTransport_) return recordError("Session or lobby already active");
        startedByHarness_ = harness;
        steamState_ = SteamState::Idle;
        startRunner(host, static_cast<uint16_t>(port), static_cast<PlayerId>(value), mode == "synthetic");
        if (!runner_) startedByHarness_ = false;
    } else if (!harness) {
        recordError("Invalid UI command");
    } else if (command == "start_latest" && !(input >> extra)) {
        if (!sdk::startLatestSave()) return recordError("start_latest requires title menu");
    } else if (command == "trigger_autosave" && !(input >> extra)) {
        if (synthetic_ || !sdk::triggerAutosave()) return recordError("In-world autosave unavailable");
        logLine("event=dd2_trigger_autosave");
    } else if (command == "nudge_main_pawn") {
        float dx{}, dz{};
        const bool parsed = (input >> dx) && std::isspace(input.peek()) && (input >> dz) && !(input >> extra);
        const bool ok = parsed && sdk::nudgeMainPawn(dx, dz);
        logLine(std::format("event=dd2_nudge_main_pawn ok={} dx={} dz={}", ok, dx, dz));
        if (!ok) recordError("Main Pawn nudge refused");
    } else if (command == "test_dismiss_pawn" && !(input >> extra)) {
        uint32_t charId{};
        const bool ok = sdk::testDismissPawn(charId);
        logLine(std::format("event=dd2_test_dismiss_pawn ok={} charId={}", ok, charId));
        if (!ok) recordError("Support pawn dismissal refused");
    } else if (command == "trigger_online_test" && !(input >> extra)) {
        const auto before = saveGate_.blockedOnline();
        if (!saveGate_.hooksArmed() || !saveGate_.riftUploadsBlocked() || !sdk::triggerOnlineTest() ||
            saveGate_.blockedOnline() <= before) return recordError("Online block test unavailable or missed");
        logLine("event=dd2_trigger_online_test blocked=true");
    } else {
        recordError("Invalid command");
    }
}

void Dd2CoopRuntime::onFrame(bool refresh) {
    ++updateTicks_;
    sdk::expireTitleStart();
    saveGate_.checkSaveCounter();
    if (verifiedSaveCount_ != saveGate_.observed()) backupVerifiedReal_ = false;
    if (!initialized_ && sdk::tdbReady()) {
        sdk::verifyTransformMethods();
        saveGate_.install();
        config_ = loadConfig(data_ / "dd2_coop_config.json");
        launchConnectLobbyId_ = platform::SteamMessagesLobby::parseConnectLobby(GetCommandLineW());
        initialized_ = true;
    }
    if (!initialized_) return;
    if (combatPlayer_ && !sdk::isGamePlaying()) resetCombat();
    saveGate_.dispatchPendingCallbacks();
    const auto now = GetTickCount64();
    enabled_ = regularFile(data_ / "dd_coop_test_harness.enabled");
    updateAudio();
    if (!enabled_) {
        quitPending_ = quitDeferred_ = false;
        quitIdleFrames_ = 0;
        if (synthetic_ || startedByHarness_) stopPending_ = true;
    }
    if (runner_ && !saving() && !stopPending_) updateParty();
    pollCommand(refresh, false);
    if (enabled_) pollCommand(refresh, true);
    if (quitPending_) tryQuit();
    if (!saving()) {
        // The serializer can return before the save manager finishes its disk write.
        if (stopPending_ && !quitPending_) stop();
        if (!stopPending_ && !quitPending_) {
            if (!steamLobby_ && !runner_ && now >= nextSteamBindMs_) bindSteam();
            if (steamLobby_) pollSteam();
        }
        if (runner_ && !stopPending_ && !(awaitingWorld_ && sdk::isGamePlaying())) {
            // Observe guest damage before incoming snapshots overwrite it. On the host,
            // observe after dispatch so lethal guest hits are visible in this update.
            const bool host = runner_->status().isHost;
            if (!host) updateCombat(now);
            runner_->tick(GetTickCount64());
            if (activeHostPort_ && runner_->reconnectToken()) {
                savedTokens_[activeHostPort_] = runner_->reconnectToken();
            }
            if (activeSteamHostPeer_ && runner_->reconnectToken()) {
                savedSteamTokens_[activeSteamHostPeer_] = runner_->reconnectToken();
            }
            if (!runner_->isRunning()) stop();
            else if (!saving()) {
                if (host) updateCombat(now);
                updateVoice(now);
            }
        }
        adapter_.updateParking();
    }
    adapter_.probe(refresh);
    if (now >= nextStatusMs_) writeStatus();
}

void Dd2CoopRuntime::writeStatus(bool testGates) {
    const auto now = GetTickCount64();
    const auto subtitles = adapter_.activeSubtitles(now);
    nextStatusMs_ = now + ((runner_ || steamTransport_ || !subtitles.empty()) ? 250 : 1000);
    const auto s = runner_ ? runner_->status() : lastStatus_;
    const bool gatesOk = saveGate_.testGates(s.state != SessionState::Solo) &&
                         s.saveSanitizerPhase != SaveSanitizerPhase::Faulted;
    if (testGates) {
        logLine(std::format("event=test_gates ok={} hooksArmed={} riftUploadsBlocked={}",
                            gatesOk, saveGate_.hooksArmed(), saveGate_.riftUploadsBlocked()));
    }
    const auto& hooks = saveGate_.hooks();
    const auto installed = std::ranges::count_if(hooks, [](const auto& hook) { return hook.hookId != 0; });
    const auto online = saveGate_.blockedOnline();
    const auto cache = saveGate_.blockedCache();
    const auto world = adapter_.worldStatus();
    const auto& local = world.local.position;
    const auto& main = world.mainPawn.position;
    const auto& extra = world.extraPuppetPos;
    const bool inGame = sdk::isGamePlaying();
    auto rentals = sdk::onUpdate() && (inGame || sdk::isInGamePhase())
        ? sdk::readCanonicalPartyIds() : std::nullopt;
    if (!rentals) {
        std::lock_guard lock(partyMutex_);
        rentals = baseline_.canonicalRentedPawnIds;
    }
    std::ostringstream out;
    out << std::setprecision(std::numeric_limits<float>::max_digits10);
    out << std::boolalpha << "{\"game\":\"dd2\",\"verified\":" << adapter_.isBuildVerified()
        << ",\"extraPuppetActive\":" << world.extraPuppetActive
        << ",\"extraPuppetPos\":[" << extra.x << ',' << extra.y << ',' << extra.z << ']'
        << ",\"extraPuppetName\":";
    writeString(out, world.extraPuppetName);
    constexpr const char* steamStates[]{"idle", "creating", "joining", "in_lobby", "failed"};
    // Lua JSON readers may represent numbers as doubles. Preserve all 64 bits for copy and join.
    out << ",\"transportMode\":\"" << (steamTransport_ ? "steam" : transport_ ? "udp" : "none")
        << "\",\"steamState\":\"" << steamStates[static_cast<size_t>(steamState_)]
        << "\",\"steamLobbyId\":\"" << (steamLobby_ ? steamLobby_->lobbyId() : 0)
        << "\",\"steamBackend\":\"" << backendName(steamTransport_ ? steamTransport_->backend() : SteamBackend::Unavailable)
        << "\",\"steamRelayDegraded\":" << (steamTransport_ && steamTransport_->isRelayDegraded())
        << ",\"steamMembersCount\":" << (steamLobby_ ? steamLobby_->members().size() : 0)
        << ",\"launchConnectLobbyId\":\"" << launchConnectLobbyId_
        << "\",\"pendingInviteLobbyId\":\"" << pendingInviteLobbyId_
        << "\",\"hostSpeaksIn3P\":" << (runner_ ? s.hostSpeaksIn3P : config_.hostSpeaksIn3P)
        << ",\"audioVoiceEnabled\":" << adapter_.audioVoiceEnabled()
        << ",\"audioBackend\":\"" << adapter_.audioBackend()
        << "\",\"audibleVoiceCount\":" << adapter_.audibleVoiceCount()
        << ",\"subtitles\":[";
    for (size_t i = 0; i < subtitles.size(); ++i) {
        const auto& entry = subtitles[i];
        if (i) out << ',';
        out << "{\"ownerPlayerId\":" << entry.ownerPlayerId << ",\"utteranceId\":" << entry.utteranceId
            << ",\"speakerLabel\":";
        writeString(out, entry.speakerLabel);
        out << ",\"lineText\":";
        writeString(out, entry.lineText);
        out << ",\"directionCue\":";
        writeString(out, entry.directionCue);
        out << ",\"voiceTypeId\":" << entry.voiceTypeId << ",\"pitchQ8\":" << entry.pitchQ8
            << ",\"distanceMeters\":" << entry.distanceMeters << ",\"remainingMs\":" << entry.expiresAtMs - now << '}';
    }
    out << ']'
        << ",\"hooksArmed\":" << saveGate_.hooksArmed() << ",\"gatesOk\":" << gatesOk
        << ",\"inGame\":" << inGame << ",\"titleMenu\":" << sdk::isTitleMenuPhase()
        << ",\"flowPhase\":" << sdk::flowPhase() << ",\"titleEnvComplete\":" << sdk::isTitleEnvComplete()
        << ",\"manualPlayerPresent\":" << world.manualPlayerPresent << ",\"mainPawnPresent\":" << world.mainPawnPresent
        << ",\"supportPawnsCount\":" << world.supportPawnsCount
        << ",\"localPos\":[" << local.x << ',' << local.y << ',' << local.z << ']'
        << ",\"localHp\":" << world.local.hp
        << ",\"localMaxHp\":" << world.local.maxHp
        << ",\"localStamina\":" << world.local.stamina
        << ",\"mainPawnPos\":[" << main.x << ',' << main.y << ',' << main.z << ']'
        << ",\"mainPawnParkedLive\":" << adapter_.mainPawnParkedLive()
        << ",\"liveTransformWrites\":" << adapter_.liveTransformWrites()
        << ",\"liveMotionWrites\":" << adapter_.liveMotionWrites()
        << ",\"safeWarpCount\":" << sdk::safeWarpCount()
        << ",\"vetoedSaves\":" << saveGate_.vetoedSaves()
        << ",\"canonicalRentalsCount\":" << rentals->size()
        << ",\"canonicalRentalIds\":[";
    for (size_t i = 0; i < rentals->size(); ++i) {
        if (i) out << ',';
        out << (*rentals)[i];
    }
    out << "],\"backupVerifiedReal\":" << backupCurrent()
        << ",\"backupError\":";
    writeString(out, backupError_);
    out << ",\"usesUniversalPosition\":" << sdk::usesUniversalPosition()
        << ",\"installedHooks\":" << installed
        << ",\"hookDetails\":[";
    for (size_t i = 0; i < hooks.size(); ++i) {
        const auto& hook = hooks[i];
        if (i) out << ',';
        out << "{\"method\":\"" << hook.owner << "::" << hook.signature << "\",\"installed\":"
            << (hook.hookId != 0) << ",\"hookId\":" << hook.hookId << '}';
    }
    out << "],\"updateTicks\":" << updateTicks_ << ",\"state\":\"" << toString(s.state)
        << "\",\"epoch\":" << s.epoch << ",\"sessionId\":" << s.sessionId
        << ",\"localPlayerId\":" << s.localPlayerId << ",\"isHost\":" << s.isHost
        << ",\"activeHumanCount\":" << static_cast<unsigned>(s.activeHumanCount) << ",\"slotRoles\":[";
    for (size_t i = 0; i < s.slotRoles.size(); ++i) {
        if (i) out << ',';
        out << '"' << roles[static_cast<size_t>(s.slotRoles[i])] << '"';
    }
    out << "],\"localMainPawnMode\":\""
        << (s.localMainPawnMode == MainPawnMode::LiveAI ? "LiveAI" : "ParkedGhostSpeaker")
        << "\",\"usesExtraPuppetX\":" << s.usesExtraPuppetX
        << ",\"saveSanitizerPhase\":\"" << phases[static_cast<size_t>(s.saveSanitizerPhase)]
        << "\",\"saveMode\":\"" << modes[static_cast<size_t>(saveGate_.saveMode())]
        << "\",\"riftUploadsBlocked\":" << saveGate_.riftUploadsBlocked()
        << ",\"saveWriteInProgress\":" << saveGate_.isSaveWriteInProgress()
        << ",\"saveManagerBusy\":" << sdk::isSaveDataManagerBusy()
        << ",\"saveObserveCount\":" << saveGate_.observed()
        << ",\"blockedRiftUploads\":" << online + cache << ",\"blockedOnlinePlay\":" << online
        << ",\"blockedPawnCache\":" << cache << ",\"blockedDragonsplague\":" << saveGate_.blockedPlague()
        << ",\"connectedPeers\":" << s.connectedPeers << ",\"spawnedPuppets\":" << s.spawnedPuppets
        << ",\"packetsSent\":" << s.packetsSent << ",\"packetsReceived\":" << s.packetsReceived
        << ",\"packetsRetransmitted\":" << s.packetsRetransmitted << ",\"snapshotsSent\":" << s.snapshotsSent
        << ",\"snapshotsReceived\":" << s.snapshotsReceived << ",\"voiceGrantsApplied\":" << s.voiceGrantsApplied
        << ",\"profilesApplied\":" << s.profilesApplied
        << ",\"enemySnapshotsSent\":" << s.enemySnapshotsSent
        << ",\"enemySnapshotsReceived\":" << s.enemySnapshotsReceived
        << ",\"hitsApplied\":" << s.hitsApplied
        << ",\"climbStatesApplied\":" << s.climbStatesApplied
        << ",\"lootDropsApplied\":" << s.lootDropsApplied
        << ",\"questsSynced\":" << s.questsSynced
        << ",\"rewardsApplied\":" << s.rewardsApplied << ",\"rejectedSpoofs\":" << s.rejectedSpoofs
        << ",\"retiredLatePackets\":" << s.retiredLatePackets
        << ",\"testHarnessMode\":" << enabled_ << ",\"errors\":[";
    bool comma = false;
    for (const auto* list : {&s.errors, &std::as_const(errors_)}) {
        for (const auto& error : *list) {
            if (comma) out << ',';
            writeString(out, error);
            comma = true;
        }
    }
    out << "]}\n";
    const auto target = data_ / "dd2_coop_status.json";
    const auto tmp = data_ / "dd2_coop_status.json.tmp";
    const auto bytes = out.str();
    const auto file = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                  FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return logLine("error=dd2_status_open");
    DWORD written{};
    const bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
                    written == bytes.size();
    CloseHandle(file);
    for (unsigned attempt = 0; ok && attempt <= 5; ++attempt) {
        if (MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return;
        const auto error = GetLastError();
        if (attempt == 5 || (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION)) break;
        Sleep(1);
    }
    logLine("error=dd2_status_publish");
    DeleteFileW(tmp.c_str());
}

} // namespace ddcoop::dd2
