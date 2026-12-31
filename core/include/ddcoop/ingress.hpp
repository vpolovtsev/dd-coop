#pragma once

#include "ddcoop/protocol.hpp"

#include <unordered_map>

namespace ddcoop {

// Bind only after authenticating a transport peer. Rebinding replaces either old association.
class IngressValidator {
public:
    void bindPeer(PeerId peer, PlayerId player);
    void unbindPeer(PeerId peer);
    PlayerId playerForPeer(PeerId peer) const noexcept;
    PeerId peerForPlayer(PlayerId player) const noexcept;
    void clear() noexcept;

    // senderIsHost comes from the trusted transport/session context, never the payload.
    bool validateSender(PeerId sender, bool senderIsHost, MessageType type,
                        PlayerId claimedPlayerId = kInvalidPlayerId) const noexcept;

private:
    std::unordered_map<PeerId, PlayerId> players_;
};

bool isValidReconnectToken(uint64_t token) noexcept;
uint64_t generateReconnectToken(uint64_t entropy) noexcept;

} // namespace ddcoop
