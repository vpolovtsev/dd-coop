#include "ddcoop/platform/udp_loopback.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <chrono>
#include <cstring>

namespace ddcoop::platform {

uint64_t UdpLoopbackTransport::steadyNowMs() noexcept {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

UdpLoopbackTransport::UdpLoopbackTransport(uint16_t bindPort, FaultProfile faults)
    : faults_(faults), rng_(faults.seed) {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        return;
    }
    wsaStarted_ = true;

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        return;
    }

    u_long nonBlocking = 1;
    if (ioctlsocket(s, FIONBIO, &nonBlocking) != 0) {
        closesocket(s);
        return;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(bindPort);
    if (bind(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        closesocket(s);
        return;
    }

    int len = sizeof(addr);
    if (getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
        boundPort_ = ntohs(addr.sin_port);
    }

    socket_ = static_cast<uintptr_t>(s);
    valid_ = true;
}

UdpLoopbackTransport::~UdpLoopbackTransport() {
    if (valid_) {
        closesocket(static_cast<SOCKET>(socket_));
        valid_ = false;
    }
    if (wsaStarted_) {
        WSACleanup();
        wsaStarted_ = false;
    }
}

void UdpLoopbackTransport::setFaultProfile(const FaultProfile& faults) {
    faults_ = faults;
    rng_.seed(faults.seed);
}

bool UdpLoopbackTransport::rawSend(PeerId peer, std::span<const std::byte> bytes) {
    if (!valid_ || bytes.size() > kMaxDatagramBytes) return false;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(portFromPeerId(peer));

    const int sent = sendto(
        static_cast<SOCKET>(socket_),
        reinterpret_cast<const char*>(bytes.data()),
        static_cast<int>(bytes.size()),
        0,
        reinterpret_cast<const sockaddr*>(&addr),
        sizeof(addr));
    if (sent == static_cast<int>(bytes.size())) {
        auto& st = peerStats_[peer];
        st.bytesSent += static_cast<uint64_t>(sent);
        st.packetsSent += 1;
        return true;
    }
    return false;
}

bool UdpLoopbackTransport::send(PeerId peer, std::span<const std::byte> datagram) {
    if (!valid_ || datagram.size() > kMaxDatagramBytes) return false;

    std::uniform_real_distribution<float> dist(0.0f, 1.0f);
    if (faults_.dropRate > 0.0f && dist(rng_) < faults_.dropRate) {
        peerStats_[peer].packetsDropped += 1;
        return true; // Intentionally dropped by fault injector
    }

    const bool hasDelay = (faults_.baseLatencyMs > 0 || faults_.jitterMs > 0 || faults_.reorderRate > 0.0f);
    const bool duplicate = (faults_.dupRate > 0.0f && dist(rng_) < faults_.dupRate);

    auto enqueueWithDelay = [&]() {
        uint32_t delay = faults_.baseLatencyMs;
        if (faults_.jitterMs > 0) {
            std::uniform_int_distribution<uint32_t> jdist(0, faults_.jitterMs);
            delay += jdist(rng_);
        }
        if (faults_.reorderRate > 0.0f && dist(rng_) < faults_.reorderRate) {
            delay += 40 + (faults_.jitterMs > 0 ? faults_.jitterMs : 20);
        }
        delayedQueue_.push_back(PendingPacket{
            peer,
            steadyNowMs() + static_cast<uint64_t>(delay),
            std::vector<std::byte>(datagram.begin(), datagram.end()),
        });
    };

    if (!hasDelay) {
        const bool ok = rawSend(peer, datagram);
        if (duplicate) {
            (void)rawSend(peer, datagram);
        }
        return ok;
    }

    enqueueWithDelay();
    if (duplicate) {
        enqueueWithDelay();
    }
    flush(steadyNowMs());
    return true;
}

void UdpLoopbackTransport::flush(uint64_t nowMs) {
    for (auto it = delayedQueue_.begin(); it != delayedQueue_.end();) {
        if (nowMs >= it->deliverAtMs) {
            (void)rawSend(it->peer, it->bytes);
            it = delayedQueue_.erase(it);
        } else {
            ++it;
        }
    }
}

size_t UdpLoopbackTransport::poll(std::span<Datagram> out) {
    if (!valid_) return 0;
    flush(steadyNowMs());

    size_t count = 0;
    std::byte buf[kMaxDatagramBytes + 64]{};
    while (count < out.size()) {
        sockaddr_in from{};
        int fromLen = sizeof(from);
        const int n = recvfrom(
            static_cast<SOCKET>(socket_),
            reinterpret_cast<char*>(buf),
            static_cast<int>(sizeof(buf)),
            0,
            reinterpret_cast<sockaddr*>(&from),
            &fromLen);
        if (n <= 0) break;

        const uint16_t fromPort = ntohs(from.sin_port);
        const PeerId peer = makeLoopbackPeerId(fromPort);
        auto& st = peerStats_[peer];
        st.bytesReceived += static_cast<uint64_t>(n);
        st.packetsReceived += 1;
        st.connected = true;

        out[count].peer = peer;
        out[count].payload.assign(buf, buf + n);
        out[count].receivedAtMs = steadyNowMs();
        ++count;
    }
    return count;
}

void UdpLoopbackTransport::accept(PeerId peer) {
    acceptedPeers_[peer] = true;
    peerStats_[peer].connected = true;
}

void UdpLoopbackTransport::close(PeerId peer) {
    acceptedPeers_.erase(peer);
    peerStats_[peer].connected = false;
}

LinkStats UdpLoopbackTransport::stats(PeerId peer) const {
    auto it = peerStats_.find(peer);
    return it == peerStats_.end() ? LinkStats{} : it->second;
}

bool UdpTestLobby::createLobby(uint32_t maxMembers, const std::string& versionTag) {
    inLobby_ = true;
    isHost_ = true;
    maxMembers_ = maxMembers;
    lobbyId_ = 0x10000000ULL | static_cast<uint64_t>(UdpLoopbackTransport::portFromPeerId(localPeer_));
    hostPeer_ = localPeer_;
    members_ = {localPeer_};
    metadata_["version"] = versionTag;
    pendingEvents_.push_back(LobbyEvent{LobbyEventType::Created, lobbyId_, localPeer_, {}, {}, {}});
    return true;
}

bool UdpTestLobby::joinLobby(uint64_t lobbyId) {
    inLobby_ = true;
    isHost_ = false;
    lobbyId_ = lobbyId;
    const uint16_t hostPort = static_cast<uint16_t>(lobbyId & 0xFFFFu);
    hostPeer_ = UdpLoopbackTransport::makeLoopbackPeerId(hostPort);
    members_ = {hostPeer_, localPeer_};
    pendingEvents_.push_back(LobbyEvent{LobbyEventType::Joined, lobbyId_, localPeer_, {}, {}, {}});
    return true;
}

void UdpTestLobby::leaveLobby() {
    if (!inLobby_) return;
    const uint64_t oldId = lobbyId_;
    inLobby_ = false;
    isHost_ = false;
    lobbyId_ = 0;
    hostPeer_ = kInvalidPeerId;
    members_.clear();
    pendingEvents_.push_back(LobbyEvent{LobbyEventType::Left, oldId, localPeer_, {}, {}, {}});
}

bool UdpTestLobby::setMetadata(const std::string& key, const std::string& value) {
    if (!inLobby_) return false;
    metadata_[key] = value;
    pendingEvents_.push_back(LobbyEvent{LobbyEventType::MetadataChanged, lobbyId_, localPeer_, key, value, {}});
    return true;
}

std::string UdpTestLobby::getMetadata(const std::string& key) const {
    auto it = metadata_.find(key);
    return it == metadata_.end() ? std::string{} : it->second;
}

size_t UdpTestLobby::pollEvents(std::vector<LobbyEvent>& out) {
    const size_t n = pendingEvents_.size();
    out.insert(out.end(), pendingEvents_.begin(), pendingEvents_.end());
    pendingEvents_.clear();
    return n;
}

void UdpTestLobby::simulateMemberJoined(PeerId peer) {
    if (std::find(members_.begin(), members_.end(), peer) == members_.end()) {
        members_.push_back(peer);
    }
    pendingEvents_.push_back(LobbyEvent{LobbyEventType::MemberJoined, lobbyId_, peer, {}, {}, {}});
}

void UdpTestLobby::simulateMemberLeft(PeerId peer) {
    members_.erase(std::remove(members_.begin(), members_.end(), peer), members_.end());
    pendingEvents_.push_back(LobbyEvent{LobbyEventType::MemberLeft, lobbyId_, peer, {}, {}, {}});
}

} // namespace ddcoop::platform
