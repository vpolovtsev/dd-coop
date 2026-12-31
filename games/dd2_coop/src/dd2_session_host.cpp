#include "dd2_session_host.hpp"
#include "tdb_probe.hpp"

#include <array>
#include <format>

namespace ddcoop::dd2 {

bool Dd2SessionHost::start() {
    if (!udp_.isValid() || !udp_.boundPort()) return false;

    // The roster and canonical snapshot are synthetic. Never assert that a
    // user's save backup was verified or authorize a gameplay transition.
    startMs_ = udp_.steadyNowMs();
    RosterMember self{};
    self.playerId = 1;
    self.isHost = true;
    self.peerId = udp_.localPeerId();
    self.profileReady = true;
    session_.beginArming();
    if (!session_.onBackupVerified(true)) return false;
    if (!session_.enterLobby(self.peerId, self.playerId, true)) return false;
    if (!session_.addMember(self)) return false;
    session_.beginHandshake();
    session_.onHandshakeComplete();
    session_.onProfilesExchanged();
    if (!session_.markStageReady(self.playerId) || !session_.allMembersStageReady()) return false;
    if (!session_.activate()) return false;
    udp_.accept(self.peerId);
    progression_.reset(session_.sessionId());
    if (!sanitizer_.enterCoopSession({})) return false;
    logLine(std::format("event=loopback state={} port={} synthetic=true", toString(session_.state()),
                        udp_.boundPort()));
    return true;
}

void Dd2SessionHost::tick() {
    if (session_.state() != SessionState::Active) return;
    const auto now = udp_.steadyNowMs();
    session_.tick(now);
    voice_.tick(static_cast<SimTick>((now - startMs_) * 30 / 1000));

    std::array<Datagram, 4> packets;
    const auto count = udp_.poll(packets);
    for (size_t i = 0; i < count && waiting_; ++i) {
        if (packets[i].peer != udp_.localPeerId()) continue;
        BinaryReader reader(packets[i].payload);
        PingMsg ping{};
        if (!decodeMessage(reader, ping) || reader.remaining() ||
            ping.nonce != pending_.nonce || ping.clientTimeMs != pending_.clientTimeMs) continue;
        waiting_ = false;
        session_.recordPacketReceived(session_.localPlayerId(), now);
        ++received_;

        // One fixed test event exercises deduplication on every subsequent echo.
        EnemyKilledMsg test{};
        test.eventId = 1;
        test.xpReward = 1;
        if (const auto grant = progression_.processEnemyKilled(test, false)) {
            sanitizer_.recordProgressionForCanonicalSave(grant->arisenXp, grant->arisenDcp,
                grant->mainPawnXp, grant->mainPawnDcp, grant->gold);
        }
        if (received_ == 1 || received_ % 60 == 0) {
            logLine(std::format("event=echo received={} rtt_ms={} synthetic_pawn_xp={} voice_busy={}",
                received_, now - ping.clientTimeMs, sanitizer_.canonicalSnapshot().mainPawnXp,
                voice_.isChannelBusy()));
        }
    }
    if (pending_.nonce == 0 || now - pending_.clientTimeMs >= 1000) {
        if (waiting_) logLine("error=loopback_timeout");
        pending_ = {pending_.nonce + 1, now};
        BinaryWriter writer;
        encodeMessage(writer, pending_);
        waiting_ = udp_.send(udp_.localPeerId(), writer.view());
        if (!waiting_) logLine("error=loopback_send");
    }
}

void Dd2SessionHost::stop() {
    session_.beginDraining();
    udp_.close(udp_.localPeerId());
    session_.beginRestoring();
    (void)sanitizer_.exitCoopSession();
    voice_.reset();
    session_.completeRestoreToSolo();
    logLine("event=loopback state=Solo");
}

} // namespace ddcoop::dd2
