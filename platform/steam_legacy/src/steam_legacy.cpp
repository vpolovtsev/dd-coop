#include "ddcoop/platform/steam_legacy.hpp"
#include "runtime.hpp"

#include <Windows.h>

namespace ddcoop::platform {
namespace {
static_assert(sizeof(void*) == 4);

std::unique_ptr<steam_detail::Runtime> bindLegacy(steam_detail::Module module) {
    auto runtime = std::make_unique<steam_detail::Runtime>();
    // DD1 v02.77 exposes its already-initialized SteamClient017 via SteamClient.
    void* (__cdecl* client)(){};
    if (module.bind(client, "SteamClient")) {
        runtime->bind(module, client(), {
            "SteamUser018", "SteamFriends015", "SteamNetworking005", "SteamUtils007"});
    }
    return runtime;
}
} // namespace

SteamLegacyLobby::SteamLegacyLobby()
    : SteamLegacyLobby({GetModuleHandleW(L"steam_api.dll"), steam_detail::lookupLoaded}) {}

SteamLegacyLobby::SteamLegacyLobby(steam_detail::Module module) : Lobby(bindLegacy(module)) {}

} // namespace ddcoop::platform
