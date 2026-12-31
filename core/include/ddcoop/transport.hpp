#pragma once

#include "ddcoop/types.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace ddcoop {

struct Datagram {
    PeerId peer{kInvalidPeerId};
    std::vector<std::byte> payload;
    uint64_t receivedAtMs{0};
};

struct LinkStats {
    uint64_t bytesSent{0};
    uint64_t bytesReceived{0};
    uint64_t packetsSent{0};
    uint64_t packetsReceived{0};
    uint64_t packetsDropped{0};
    float rttMs{0.0f};
    float lossRatio{0.0f};
    bool connected{false};
};

class ITransport {
public:
    virtual ~ITransport() = default;

    // Sends a single unreliable datagram (<= kMaxDatagramBytes).
    virtual bool send(PeerId peer, std::span<const std::byte> datagram) = 0;

    // Polls incoming datagrams up to out.size(), returning the count read.
    virtual size_t poll(std::span<Datagram> out) = 0;

    // Accepts a peer connection (e.g., lobby member whitelist / P2P session accept).
    virtual void accept(PeerId peer) = 0;

    // Closes the connection to a peer.
    virtual void close(PeerId peer) = 0;

    // Returns current link telemetry for a peer.
    virtual LinkStats stats(PeerId peer) const = 0;

    // Returns the local transport peer identifier.
    virtual PeerId localPeerId() const = 0;
};

enum class LobbyEventType : uint8_t {
    Created = 1,
    Joined = 2,
    JoinFailed = 3,
    MemberJoined = 4,
    MemberLeft = 5,
    MetadataChanged = 6,
    InviteReceived = 7,
    Left = 8,
};

struct LobbyEvent {
    LobbyEventType type{LobbyEventType::Left};
    uint64_t lobbyId{0};
    PeerId peer{kInvalidPeerId};
    std::string key;
    std::string value;
    std::string error;
};

class ILobby {
public:
    virtual ~ILobby() = default;

    virtual bool createLobby(uint32_t maxMembers, const std::string& versionTag) = 0;
    virtual bool joinLobby(uint64_t lobbyId) = 0;
    virtual void leaveLobby() = 0;
    virtual bool openInviteOverlay() = 0;
    virtual bool setMetadata(const std::string& key, const std::string& value) = 0;
    virtual std::string getMetadata(const std::string& key) const = 0;
    virtual bool isInLobby() const = 0;
    virtual bool isHost() const = 0;
    virtual uint64_t lobbyId() const = 0;
    virtual PeerId hostPeerId() const = 0;
    virtual std::vector<PeerId> members() const = 0;
    virtual size_t pollEvents(std::vector<LobbyEvent>& out) = 0;
};

} // namespace ddcoop
