#include "ddcoop/platform/steam_messages.hpp"
#include "messages_abi.hpp"

#include <Windows.h>

namespace ddcoop::platform::steam_detail {
namespace {
Identity identify(PeerId peer) {
    constexpr int steamIdType = 16;
    return {steamIdType, 8, peer, {}};
}

class MessagesApi final : public Messages {
public:
    explicit MessagesApi(Inbox& inbox) : request(inbox), failure(inbox) {}

    bool bind(Module module) {
        void* (__cdecl* getMessages)(){};
        void* (__cdecl* getUtils)(){};
        void* (__cdecl* getSockets)(){};
        void (__cdecl* initRelay)(void*){};
        if (!module.bind(getMessages, "SteamAPI_SteamNetworkingMessages_SteamAPI_v002") ||
            !module.bind(getSockets, "SteamAPI_SteamNetworkingSockets_SteamAPI_v012") ||
            !module.bind(getUtils, "SteamAPI_SteamNetworkingUtils_SteamAPI_v004") ||
            !module.bind(initRelay, "SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess") ||
            !module.bind(relayStatus, "SteamAPI_ISteamNetworkingUtils_GetRelayNetworkStatus") ||
            !module.bind(authStatus, "SteamAPI_ISteamNetworkingSockets_GetAuthenticationStatus") ||
            !module.bind(sendTo, "SteamAPI_ISteamNetworkingMessages_SendMessageToUser") ||
            !module.bind(receive, "SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel") ||
            !module.bind(acceptUser, "SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser") ||
            !module.bind(closeUser, "SteamAPI_ISteamNetworkingMessages_CloseSessionWithUser") ||
            !module.bind(info, "SteamAPI_ISteamNetworkingMessages_GetSessionConnectionInfo") ||
            !module.bind(release, "SteamAPI_SteamNetworkingMessage_t_Release")) return false;
        net = getMessages();
        utils = getUtils();
        sockets = getSockets();
        if (!net || !utils || !sockets) return false;
        initRelay(utils);
        return true;
    }

    FallbackReason localFailure(int& lastRelayStatus) const override {
        // Waiting, Attempting and Retrying (-10) are transient.
        constexpr int previously = -100;
        lastRelayStatus = relayStatus(utils, nullptr);
        if (lastRelayStatus <= previously) return FallbackReason::RelayUnavailable;
        if (authStatus(sockets, nullptr) <= previously) return FallbackReason::AuthenticationUnavailable;
        return FallbackReason::None;
    }

    bool send(PeerId peer, std::span<const std::byte> data) override {
        const auto id = identify(peer);
        constexpr int unreliableNoNagle = 1;
        const int result = sendTo(net, &id, data.data(), static_cast<uint32_t>(data.size()),
                                  unreliableNoNagle, channel);
        return result == 1;
    }

    ReadResult read(Datagram& packet) override {
        MessagePrefix* raw{};
        const int count = receive(net, channel, &raw, 1);
        if (!count) return ReadResult::Empty;
        if (count < 0 || !raw) return ReadResult::Failed;
        std::unique_ptr<MessagePrefix, decltype(release)> message(raw, release);
        packet.peer = message->remote.peer();
        if (message->bytes && message->size > 0 && message->size <= static_cast<int>(kMaxDatagramBytes))
            packet.payload.assign(message->bytes, message->bytes + message->size);
        return ReadResult::Packet;
    }

    bool accept(PeerId peer) override {
        const auto id = identify(peer);
        return acceptUser(net, &id);
    }

    void close(PeerId peer) override {
        const auto id = identify(peer);
        closeUser(net, &id);
    }

    void stats(PeerId peer, LinkStats& result) const override {
        const auto id = identify(peer);
        RealTimeStatus status{};
        constexpr int connected = 3;
        result.connected = info(net, &id, nullptr, &status) == connected;
        if (result.connected) {
            if (status.ping > 0) result.rttMs = static_cast<float>(status.ping);
            if (status.quality >= 0 && status.quality <= 1) result.lossRatio = 1 - status.quality;
        }
    }

    Callback<MessagesRequest> request;
    Callback<MessagesFailure> failure;

private:
    void* net{};
    void* utils{};
    void* sockets{};
    int (__cdecl* relayStatus)(void*, void*){};
    int (__cdecl* authStatus)(void*, void*){};
    int (__cdecl* sendTo)(void*, const Identity*, const void*, uint32_t, int, int){};
    int (__cdecl* receive)(void*, int, MessagePrefix**, int){};
    bool (__cdecl* acceptUser)(void*, const Identity*){};
    bool (__cdecl* closeUser)(void*, const Identity*){};
    int (__cdecl* info)(void*, const Identity*, void*, RealTimeStatus*){};
    void (__cdecl* release)(MessagePrefix*){};
};

std::unique_ptr<Runtime> bindMessages(Module module) {
    auto runtime = std::make_unique<Runtime>();
    void* (__cdecl* client)(const char*){};
    uint32_t (__cdecl* appId)(void*){};
    if (!module.bind(client, "SteamInternal_CreateInterface") ||
        !module.bind(appId, "SteamAPI_ISteamUtils_GetAppID") ||
        !runtime->bind(module, client("SteamClient020"), {
            "SteamUser021", "SteamFriends017", "SteamNetworking006", "SteamUtils010"}))
        return runtime;

    runtime->allowFallback = appId(runtime->api.utils) == 2054970;
    auto messages = std::make_unique<MessagesApi>(runtime->queue);
    if (!messages->bind(module)) {
        if (!runtime->allowFallback) runtime->shutdown();
        return runtime;
    }
    auto* bound = messages.get();
    runtime->messages = std::move(messages);
    runtime->usingMessages = true;
    runtime->listen(bound->request);
    runtime->listen(bound->failure);
    return runtime;
}
} // namespace
} // namespace ddcoop::platform::steam_detail

namespace ddcoop::platform {

SteamMessagesLobby::SteamMessagesLobby()
    : SteamMessagesLobby({GetModuleHandleW(L"steam_api64.dll"), steam_detail::lookupLoaded}) {}

SteamMessagesLobby::SteamMessagesLobby(steam_detail::Module module)
    : Lobby(steam_detail::bindMessages(module)) {}

SteamMessagesTransport::Backend SteamMessagesTransport::backend() const noexcept {
    if (!isValid()) return Backend::Unavailable;
    return runtime_.usingMessages ? Backend::Messages : Backend::LegacyP2P;
}

SteamMessagesTransport::FallbackReason SteamMessagesTransport::fallbackReason() const noexcept {
    return isValid() ? runtime_.fallbackReason : FallbackReason::None;
}

bool SteamMessagesTransport::isRelayDegraded() const noexcept {
    return isValid() && runtime_.relayDegraded_;
}

int SteamMessagesTransport::lastRelayStatus() const noexcept {
    return isValid() ? runtime_.lastRelayStatus : 0;
}

} // namespace ddcoop::platform
