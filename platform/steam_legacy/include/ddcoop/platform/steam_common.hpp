#pragma once

#include "ddcoop/transport.hpp"

#include <chrono>
#include <memory>
#include <string_view>

namespace ddcoop::platform::steam_detail {

struct Module;
struct Runtime;
enum class FallbackReason { None, InterfaceUnavailable, RelayUnavailable, AuthenticationUnavailable };

// The thread that binds Steam owns both objects. Calls from other threads
// return empty results or do nothing. Only Steam callbacks may enqueue work
// concurrently. Stop callback dispatch before shutdown or destruction and
// shut down on the owner thread before the game tears down Steam.
class Lobby : public ILobby {
public:
    ~Lobby() override;
    Lobby(const Lobby&) = delete;
    Lobby& operator=(const Lobby&) = delete;

    bool isValid() const noexcept;
    // Counts runtimes retained to keep Steam callback pointers valid.
    static uint64_t wrongThreadLeakCount() noexcept;
    // Either object can shut down the pair. Repeated calls are harmless.
    void shutdown();
    // Configure before starting a request. The default timeout is 15000 ms.
    using Clock = std::chrono::steady_clock;
    void setPendingTimeoutMs(uint32_t timeoutMs);
    void setClockForTesting(Clock::time_point (*now)());
    // Zero means absent or malformed. Pass the whole command line or its tail.
    static uint64_t parseConnectLobby(std::wstring_view commandLine) noexcept;
    static uint64_t parseConnectLobby(std::string_view commandLine) noexcept;

    bool createLobby(uint32_t maxMembers, const std::string& versionTag) override;
    bool joinLobby(uint64_t lobbyId) override;
    void leaveLobby() override;
    bool openInviteOverlay() override;
    bool setMetadata(const std::string& key, const std::string& value) override;
    std::string getMetadata(const std::string& key) const override;
    bool isInLobby() const override;
    bool isHost() const override;
    uint64_t lobbyId() const override;
    PeerId hostPeerId() const override;
    std::vector<PeerId> members() const override;
    size_t pollEvents(std::vector<LobbyEvent>& out) override;

protected:
    explicit Lobby(std::unique_ptr<Runtime> runtime);

private:
    friend class Transport;
    std::unique_ptr<Runtime> runtime_;
};

// The paired lobby must outlive this transport. poll() and pollEvents() both
// drain queued callbacks. Only pollEvents() consumes the resulting lobby events.
class Transport : public ITransport {
public:
    Transport(const Transport&) = delete;
    Transport& operator=(const Transport&) = delete;
    bool isValid() const noexcept;
    void shutdown();
    bool send(PeerId peer, std::span<const std::byte> datagram) override;
    size_t poll(std::span<Datagram> out) override;
    void accept(PeerId peer) override;
    void close(PeerId peer) override;
    LinkStats stats(PeerId peer) const override;
    // Counts session failure callbacks for this peer in the current lobby.
    uint64_t sessionFailureCount(PeerId peer) const;
    PeerId localPeerId() const override;

protected:
    explicit Transport(Lobby& lobby);
    Runtime& runtime_;
};

} // namespace ddcoop::platform::steam_detail
