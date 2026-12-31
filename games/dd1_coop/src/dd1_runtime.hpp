#pragma once

#include "dd1_adapter.hpp"
#include "ddcoop/platform/coop_config.hpp"
#include "ddcoop/platform/steam_legacy.hpp"
#include "ddcoop/platform/udp_loopback.hpp"
#include "ddcoop/session_runner.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace dd1 {
struct OverlaySnapshot {
    bool testHarnessMode{}, backupVerifiedReal{}, guardActive{}, faulted{};
    bool hostSpeaksIn3P{}, audioVoiceEnabled{}, extraPuppetActive{};
    std::uint64_t steamLobbyId{}, launchConnectLobbyId{}, pendingInviteLobbyId{};
    unsigned steamMembersCount{}, activeHumanCount{};
    std::array<const char*, ddcoop::kMaxPartySize> slotRoles{"Empty", "Empty", "Empty", "Empty"};
    std::string state{"Solo"}, transportMode{"none"}, steamState{"idle"}, mainPawnMode{"Live AI"}, extraPuppetName, message;
    std::vector<ddcoop::VoiceSubtitleEntry> subtitles;
};

class Dd1CoopRuntime final {
public:
    Dd1CoopRuntime(Dd1CoopAdapter&, const Log&, const std::filesystem::path& directory);

    // Monitor side. Returns true for the existing read-only dump command.
    bool pollHarness() noexcept;
    bool testHarnessMode() const noexcept { return enabled_.load(); }
    bool enqueueUserCommand(const std::string& line);
    OverlaySnapshot overlaySnapshot() const;
    void onGameThreadTick() noexcept;
    void onSaveBegin() noexcept;
    void onSaveEnd() noexcept;
    void shutdown() noexcept;

private:
    enum class Command { Host, Join, HostSteam, JoinSteam, Invite, HostVoice, Audio, Voice, Stop, RecoverFault, Quit };
    struct SessionCommand {
        Command kind{};
        std::uint16_t port{};
        std::uint32_t value{};
        bool synthetic{}, harness{};
        std::uint64_t lobbyId{};
    };

    bool harnessEnabled() const noexcept;
    bool verifyOrAutoBackupDefault(bool allowAutoBackup);
    bool parseCommand(const std::string& line, bool harness);
    static std::unique_ptr<ddcoop::platform::SteamLegacyLobby> makeSteamLobby();
    void pollSteam(std::uint64_t now);
    void failSteam(std::uint64_t now, const char* reason);
    void startRunner(const SessionCommand&, std::uint64_t now);
    bool speak(ddcoop::VoiceTriggerClass trigger, const ddcoop::SessionRunnerStatus&);
    bool autoVoice(const ddcoop::SessionRunnerStatus&, const ddcoop::ActorStateSample&, std::uint64_t now);
    void tickCombat(bool host, const ddcoop::ActorStateSample&, std::uint64_t now);
    void resetCombat() noexcept;
    void start(const SessionCommand&, std::uint64_t now);
    void stop(std::uint64_t now);
    void recoverFault() noexcept;
    bool invalidateChangedPlayer();
    void writeStatus(bool testGates = false);
    bool saving() const noexcept;
    void recordError(const char* message);

    Dd1CoopAdapter& adapter_;
    const Log& log_;
    const std::filesystem::path enabledPath_, commandPath_, uiPath_, statusPath_, tempPath_, configPath_;
    ddcoop::platform::CoopUserConfig config_;
    std::mutex commandMutex_;
    std::deque<std::string> uiCommands_;
    std::atomic<std::uint64_t> lastPublishMs_{};
    std::deque<SessionCommand> commands_;
    std::atomic<bool> enabled_{};
    bool quitPending_{};
    unsigned quitIdleTicks_{};
    bool deferredLogged_{};
    std::deque<SessionCommand> batch_;

    // Serialize save notifications with session lifetime. No lock is held
    // while calling the native serializer.
    std::mutex sessionMutex_;
    std::condition_variable shutdownReady_;
    bool shutdownRequested_{}, awaitingWorld_{};
    std::vector<std::uint32_t> runnerRentalIds_;
    std::unique_ptr<ddcoop::platform::UdpLoopbackTransport> transport_;
    // Constructed and drained on the verified callback thread, including the idle invite listener.
    std::unique_ptr<ddcoop::platform::SteamLegacyLobby> steamLobby_;
    std::unique_ptr<ddcoop::platform::SteamLegacyTransport> steamTransport_;
    std::optional<SessionCommand> pendingStart_;
    std::uint64_t nextBindMs_{}, nextWarningMs_{}, nextCombatMs_{};
    std::uint64_t nextActionMs_{}, nextClimbMs_{};
    std::uint32_t lastLocalMotionId_{};
    bool pendingAction_{}, climbingActive_{};
    ddcoop::NetId lastClimbTarget_{};
    ddcoop::EventId nextCombatEventId_{1};
    bool startedByHarness_{}, lowHp_{}, inCombat_{};
    std::unique_ptr<ddcoop::CoopSessionRunner> runner_;
    std::unordered_map<std::uint16_t, std::uint64_t> savedTokens_;
    std::uint16_t activeHostPort_{};
    std::unordered_map<ddcoop::PeerId, std::uint64_t> savedSteamTokens_;
    ddcoop::PeerId activeSteamHostPeer_{};
    std::atomic<ddcoop::SaveSanitizerPhase> phase_{};
    std::uint64_t nextStatusMs_{};
    std::atomic<bool> backupVerifiedReal_{};
    std::atomic<std::uint64_t> backupGeneration_{};

    // Monitor status reads this copy and atomic counters only.
    mutable std::mutex statusMutex_;
    std::mutex publishMutex_;
    std::string transportMode_{"none"}, steamState_{"idle"};
    std::uint64_t steamLobbyId_{}, launchConnectLobbyId_{}, pendingInviteLobbyId_{};
    unsigned steamMembersCount_{};
    bool guardActive_{};
    std::string message_;
    ddcoop::SessionRunnerStatus cached_;
    Dd1CoopAdapter::WorldStatus world_{};
    std::vector<std::uint32_t> canonicalRentalIds_;
    std::string backupError_;
    std::vector<std::string> errors_;
};
} // namespace dd1
