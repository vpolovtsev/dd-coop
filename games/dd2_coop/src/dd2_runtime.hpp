#pragma once

#include "dd2_adapter.hpp"
#include "dd2_gameplay_hooks.hpp"
#include "ddcoop/platform/coop_config.hpp"
#include "ddcoop/platform/steam_messages.hpp"
#include "ddcoop/platform/udp_loopback.hpp"
#include "ddcoop/session_runner.hpp"

#include <atomic>
#include <memory>
#include <unordered_map>

namespace ddcoop::dd2 {

class Dd2CoopRuntime {
public:
    Dd2CoopRuntime(Dd2CoopAdapter& adapter, Dd2SaveGate& gate, const std::filesystem::path& root);
    void onFrame(bool refresh);
    void stop(bool terminating = false);
    bool onSaveRequestCheck() noexcept;
    bool onSaveBegin() noexcept;
    void onSaveEnd() noexcept;

private:
    enum class SteamState { Idle, Creating, Joining, InLobby, Failed };
    bool canStart(bool synthetic);
    void startRunner(bool host, uint16_t port, PlayerId playerId, bool synthetic);
    bool bindSteam();
    void requestSteam(uint64_t lobbyId, bool harness);
    void pollSteam();
    void failSteam(const char* error);
    void shutdownSteam();
    void updateAudio();
    bool submitVoice(VoiceTriggerClass trigger);
    void updateVoice(uint64_t now);
    void resetCombat();
    void updateCombat(uint64_t now);
    void updateGameplay(uint64_t now);
    Dd2GameplayHooks gameplay_;
    std::deque<Dd2GameplayHooks::Experience> killAwards_;
    std::array<uint32_t, 2> revisions_{};
    uint64_t nextWorldMs_{};
    uint32_t worldRevision_{};
    void updateEnemies(bool host, const ActorStateSample& player, bool findClimbTarget);
    void updateQuests(uint64_t now, bool host);
    void updateParty();
    std::optional<PartySaveView> saveView(bool refreshBaseline);
    void verifyBackup(std::istream& input);
    bool verifyOrAutoBackupDefault(bool allowAutoBackup);
    bool backupCurrent() const noexcept;
    void warnFault() noexcept;
    void recoverFault();
    void pollCommand(bool& refresh, bool harness);
    void writeStatus(bool testGates = false);
    void recordError(const char* error);
    bool saving() const;
    void tryQuit();

    Dd2CoopAdapter& adapter_;
    Dd2SaveGate& saveGate_;
    const std::filesystem::path data_;
    platform::CoopUserConfig config_;
    // Reverse destruction also keeps the lobby alive through transport and runner destruction.
    std::unique_ptr<platform::SteamMessagesLobby> steamLobby_;
    std::unique_ptr<platform::SteamMessagesTransport> steamTransport_;
    SteamState steamState_{SteamState::Idle};
    uint64_t launchConnectLobbyId_{}, pendingInviteLobbyId_{}, nextSteamBindMs_{};
    std::unique_ptr<platform::UdpLoopbackTransport> transport_;
    std::unique_ptr<CoopSessionRunner> runner_;
    uint64_t runnerStartMs_{};
    uint32_t simTickRateHz_{};
    SessionRunnerStatus lastStatus_;
    std::vector<std::string> errors_;
    std::unordered_map<uint16_t, uint64_t> savedTokens_;
    uint16_t activeHostPort_{};
    std::unordered_map<PeerId, uint64_t> savedSteamTokens_;
    PeerId activeSteamHostPeer_{};
    CanonicalPartySnapshot baseline_;
    std::vector<uint32_t> runnerRentals_;
    mutable std::mutex partyMutex_;
    std::optional<PartySaveView> latestParty_;
    bool awaitingWorld_{};
    std::atomic_bool backupVerifiedReal_{};
    uint64_t verifiedSaveCount_{};
    std::string backupError_;
    std::atomic_bool faultWarned_{};
    bool synthetic_{};
    bool startedByHarness_{};
    struct {
        bool lowHp{}, engaged{};
        uint64_t nextWarningMs{}, nextCombatMs{};
    } voice_;
    struct CombatEnemy {
        uintptr_t identity{};
        uint32_t charaId{};
        float lastHp{};
        Vec3 lastPos{};
        bool deadReported{};
    };
    std::unordered_map<uint16_t, CombatEnemy> hostCombatEnemies_, guestCombatEnemies_;
    std::unordered_map<uint32_t, uint32_t> lastQuestStages_;
    uintptr_t combatPlayer_{};
    EventId nextCombatEventId_{1};
    uint32_t lastLocalMotionId_{};
    uint64_t nextActionMs_{}, nextClimbMs_{}, nextQuestPollMs_{};
    NetId lastClimbTarget_{};
    uint64_t nextStatusMs_{};
    uint64_t updateTicks_{};
    bool initialized_{};
    bool enabled_{};
    bool stopPending_{};
    bool quitPending_{};
    unsigned quitIdleFrames_{0};
    uint64_t quitSaveCount_{};
    bool quitDeferred_{};
    bool windowRectApplied_{};
};

} // namespace ddcoop::dd2
