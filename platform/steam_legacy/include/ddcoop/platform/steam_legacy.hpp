#pragma once

#include "ddcoop/platform/steam_common.hpp"

namespace ddcoop::platform {

class SteamLegacyLobby final : public steam_detail::Lobby {
public:
    SteamLegacyLobby();
    explicit SteamLegacyLobby(steam_detail::Module module);
};

class SteamLegacyTransport final : public steam_detail::Transport {
public:
    explicit SteamLegacyTransport(SteamLegacyLobby& lobby) : Transport(lobby) {}
};

} // namespace ddcoop::platform
