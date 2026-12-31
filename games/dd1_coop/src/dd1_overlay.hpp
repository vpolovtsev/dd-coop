#pragma once

#include "dd1_adapter.hpp"

#include <thread>

namespace dd1 {
class Dd1CoopRuntime;

struct OverlaySnapshot {
    bool testHarnessMode{}, backupVerifiedReal{}, guardActive{}, faulted{};
    bool hostSpeaksIn3P{}, audioVoiceEnabled{}, extraPuppetActive{};
    std::uint64_t steamLobbyId{}, launchConnectLobbyId{}, pendingInviteLobbyId{};
    unsigned steamMembersCount{}, activeHumanCount{};
    std::array<const char*, ddcoop::kMaxPartySize> slotRoles{"Empty", "Empty", "Empty", "Empty"};
    std::string state{"Solo"}, transportMode{"none"}, steamState{"idle"}, mainPawnMode{"Live AI"}, extraPuppetName, message;
    std::uint32_t localStageNo{};
    std::vector<RemotePuppetStatus> remotePuppets;
    std::vector<ddcoop::VoiceSubtitleEntry> subtitles;
};

class Dd1Overlay final {
public:
    void update(Dd1CoopRuntime& runtime, bool enabled) noexcept;
private:
    std::jthread worker_;
};
} // namespace dd1
