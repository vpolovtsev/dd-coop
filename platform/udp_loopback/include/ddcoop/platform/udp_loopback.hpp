#pragma once

#include "ddcoop/transport.hpp"

#include <cstdint>
#include <deque>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace ddcoop::platform {

struct FaultProfile {
    float dropRate{0.0f};      // 0..1
    float dupRate{0.0f};       // 0..1
    float reorderRate{0.0f};   // 0..1
    uint32_t baseLatencyMs{0};
    uint32_t jitterMs{0};
    uint64_t seed{0xD06A1234ULL};
};

class UdpLoopbackTransport final : public ITransport {
public:
    explicit UdpLoopbackTransport(uint16_t bindPort = 0, FaultProfile faults = {});
    ~UdpLoopbackTransport() override;

    UdpLoopbackTransport(const UdpLoopbackTransport&) = delete;
    UdpLoopbackTransport& operator=(const UdpLoopbackTransport&) = delete;

    bool isValid() const noexcept { return valid_; }
    uint16_t boundPort() const noexcept { return boundPort_; }

    // PeerId convention for loopback: encode IPv4 127.0.0.1 + port as peerId = (0x7F000001ULL << 16) | port.
    static constexpr PeerId makeLoopbackPeerId(uint16_t port) noexcept {
        return (0x7F000001ULL << 16) | static_cast<uint64_t>(port);
    }
    static constexpr uint16_t portFromPeerId(PeerId peer) noexcept {
        return static_cast<uint16_t>(peer & 0xFFFFu);
    }

    void setFaultProfile(const FaultProfile& faults);

    bool send(PeerId peer, std::span<const std::byte> datagram) override;
    size_t poll(std::span<Datagram> out) override;
    void accept(PeerId peer) override;
    void close(PeerId peer) override;
    LinkStats stats(PeerId peer) const override;
    PeerId localPeerId() const override { return makeLoopbackPeerId(boundPort_); }

    // Flush delayed outbound packets due at nowMs.
    void flush(uint64_t nowMs);
    static uint64_t steadyNowMs() noexcept;

private:
    struct PendingPacket {
        PeerId peer{kInvalidPeerId};
        uint64_t deliverAtMs{0};
        std::vector<std::byte> bytes;
    };

    bool rawSend(PeerId peer, std::span<const std::byte> bytes);

    uintptr_t socket_{~static_cast<uintptr_t>(0)};
    bool valid_{false};
    bool wsaStarted_{false};
    uint16_t boundPort_{0};
    FaultProfile faults_{};
    std::mt19937_64 rng_{};
    std::deque<PendingPacket> delayedQueue_;
    std::unordered_map<PeerId, bool> acceptedPeers_;
    std::unordered_map<PeerId, LinkStats> peerStats_;
};

class UdpTestLobby final : public ILobby {
public:
    explicit UdpTestLobby(PeerId localPeer) : localPeer_(localPeer) {}

    bool createLobby(uint32_t maxMembers, const std::string& versionTag) override;
    bool joinLobby(uint64_t lobbyId) override;
    void leaveLobby() override;
    bool openInviteOverlay() override { return false; }
    bool setMetadata(const std::string& key, const std::string& value) override;
    std::string getMetadata(const std::string& key) const override;
    bool isInLobby() const override { return inLobby_; }
    bool isHost() const override { return isHost_; }
    uint64_t lobbyId() const override { return lobbyId_; }
    PeerId hostPeerId() const override { return hostPeer_; }
    std::vector<PeerId> members() const override { return members_; }
    size_t pollEvents(std::vector<LobbyEvent>& out) override;

    // Test helper to inject peer membership events.
    void simulateMemberJoined(PeerId peer);
    void simulateMemberLeft(PeerId peer);

private:
    PeerId localPeer_{kInvalidPeerId};
    bool inLobby_{false};
    bool isHost_{false};
    uint64_t lobbyId_{0};
    uint32_t maxMembers_{4};
    PeerId hostPeer_{kInvalidPeerId};
    std::vector<PeerId> members_;
    std::unordered_map<std::string, std::string> metadata_;
    std::vector<LobbyEvent> pendingEvents_;
};

} // namespace ddcoop::platform
