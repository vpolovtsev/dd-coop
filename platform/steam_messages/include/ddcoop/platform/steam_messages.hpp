#pragma once

#include "ddcoop/platform/steam_common.hpp"

namespace ddcoop::platform {

class SteamMessagesLobby final : public steam_detail::Lobby {
public:
    SteamMessagesLobby();
    explicit SteamMessagesLobby(steam_detail::Module module);
};

class SteamMessagesTransport final : public steam_detail::Transport {
public:
    explicit SteamMessagesTransport(SteamMessagesLobby& lobby) : Transport(lobby) {}

    enum class Backend { Unavailable, Messages, LegacyP2P };
    using FallbackReason = steam_detail::FallbackReason;
    Backend backend() const noexcept;
    FallbackReason fallbackReason() const noexcept;
    bool isRelayDegraded() const noexcept;
    int lastRelayStatus() const noexcept;
};

} // namespace ddcoop::platform
