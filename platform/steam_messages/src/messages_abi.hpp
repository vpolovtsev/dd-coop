#pragma once

#include "runtime.hpp"

namespace ddcoop::platform::steam_detail {

static_assert(sizeof(void*) == 8);

#pragma pack(push, 1)
struct Identity {
    int type;
    int size;
    uint64_t steamId;
    std::byte remainder[120];

    PeerId peer() const { return type == 16 && size == 8 ? steamId : 0; }
};
#pragma pack(pop)

#pragma pack(push, 8)
struct MessagesRequest {
    static constexpr int id = messageRequest;
    Identity remote;
};
struct MessagesFailure {
    static constexpr int id = messageFailed;
    // SteamNetConnectionInfo_t, only m_identityRemote is needed.
    Identity remote;
    alignas(8) std::byte details[560];
};
inline Signal signal(const MessagesRequest& p) { return {p.id, 0, p.remote.peer()}; }
inline Signal signal(const MessagesFailure& p) { return {p.id, 0, p.remote.peer()}; }

// Read only the common prefix. Steam owns the rest and releases it via
// SteamAPI_SteamNetworkingMessage_t_Release.
struct MessagePrefix {
    const std::byte* bytes;
    int size;
    uint32_t connection;
    Identity remote;
};

struct alignas(8) RealTimeStatus {
    int state;
    int ping;
    float quality;
    std::byte remaining[108];
};
#pragma pack(pop)

static_assert(sizeof(Identity) == 136 && offsetof(Identity, steamId) == 8);
static_assert(sizeof(MessagesRequest) == 136 && sizeof(MessagesFailure) == 696);
static_assert(sizeof(MessagePrefix) == 152 && offsetof(MessagePrefix, remote) == 16);
static_assert(sizeof(RealTimeStatus) == 120 && offsetof(RealTimeStatus, ping) == 4);

} // namespace ddcoop::platform::steam_detail
