#pragma once

#include "ddcoop/protocol.hpp"
#include "ddcoop/types.hpp"

#include <cstdint>
#include <deque>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ddcoop {

inline bool seqGreaterThan(uint32_t s1, uint32_t s2) noexcept {
    return static_cast<int32_t>(s1 - s2) > 0;
}

struct AckState {
    uint32_t localSeq{1};
    uint32_t remoteSeq{0};
    uint32_t remoteAckBits{0};
    bool hasRemote{false};

    uint32_t nextSeq() noexcept { return localSeq++; }
    void recordReceived(uint32_t seq) noexcept;
    bool isAcked(uint32_t seq, uint32_t ack, uint32_t ackBits) const noexcept;
};

struct SentAttempt {
    uint32_t wireSeq{0};
    uint64_t sentAtMs{0};
};

struct ReliableOutboundEntry {
    uint32_t seq{0};
    uint64_t sentAtMs{0};
    uint64_t lastSentAtMs{0};
    uint32_t resendCount{0};
    std::vector<std::byte> payload;
    Channel channel{Channel::Events};
    std::vector<SentAttempt> attempts;
};

struct DeliveredEvent {
    uint32_t seq{0};
    std::vector<std::byte> payload;
};

struct CompletedBulkMessage {
    uint32_t transferId{0};
    uint16_t innerMessageType{0};
    std::vector<std::byte> data;
};

class PeerReliabilityChannel {
public:
    static constexpr size_t kMaxChunkPayload = 960;
    static constexpr size_t kReliableSendWindow = 24;
    static constexpr uint64_t kDefaultRtoMs = 150;
    static constexpr uint64_t kMaxRtoMs = 1500;
    static constexpr size_t kMaxConcurrentBulkTransfers = 4;
    static constexpr size_t kMaxPendingBulkBytes = 2 * 1024 * 1024;
    static constexpr uint64_t kBulkAssemblyTimeoutMs = 15000;
    static constexpr size_t kMaxCompletedBulkIds = 128;
    static constexpr uint32_t kMaxEventReorderLookahead = 256;

    explicit PeerReliabilityChannel(SessionId sessionId = 0, Epoch epoch = 0, uint32_t maxResends = 18) noexcept;

    void setSessionContext(SessionId sessionId, Epoch epoch) noexcept;
    // Allow session-zero handshakes even without a fresh remote nonce.
    void setAllowPreSessionHandshake(bool allow) noexcept { allowPreSessionHandshake_ = allow; }
    // Replacing a nonzero local nonce restarts the ordered streams and discards pending sends.
    void setConnectionNonce(uint32_t nonce) noexcept;
    uint32_t connectionNonce() const noexcept { return localConnectionNonce_; }
    uint32_t remoteConnectionNonce() const noexcept { return remoteConnectionNonce_; }
    void onRemoteNonceObserved(uint32_t nonce) noexcept;
    void setMaxResends(uint32_t maxResends) noexcept { maxResends_ = maxResends; }
    bool isPeerDead() const noexcept { return peerDead_; }
    void reset() noexcept;

    // Build an unreliable State datagram (<= kMaxDatagramBytes).
    std::vector<std::byte> packState(std::span<const std::byte> payload);

    // When no other traffic carries the ACK, flush after eight reliable packets or 25 ms.
    bool needsAckFlush(uint64_t nowMs) const noexcept;
    std::vector<std::byte> packAckOnly();

    // Returns an empty vector if queued behind other sends or rejected as oversized.
    std::vector<std::byte> enqueueEvent(std::span<const std::byte> payload, uint64_t nowMs);

    // Return only the chunks ready to send now. The remainder share the event FIFO.
    std::vector<std::vector<std::byte>> enqueueBulk(
        uint16_t innerMessageType,
        std::span<const std::byte> fullPayload,
        uint64_t nowMs);

    // Fill available window slots in FIFO order. collectResends also pumps this queue.
    std::vector<std::vector<std::byte>> pumpOutbound(uint64_t nowMs);
    std::vector<std::vector<std::byte>> collectResends(uint64_t nowMs);

    // Process an incoming datagram. Returns decoded header validity.
    struct ReceiveResult {
        bool valid{false};
        bool duplicate{false};
        bool staleState{false};
        PacketHeader header{};
        std::vector<std::byte> statePayload;
        std::vector<DeliveredEvent> orderedEvents;
        std::vector<CompletedBulkMessage> completedBulk;
    };

    ReceiveResult onReceive(std::span<const std::byte> datagram, uint64_t nowMs);

    float rttMs() const noexcept { return smoothedRttMs_; }
    size_t inFlightReliableCount() const noexcept { return outboundReliable_.size(); }
    size_t bufferedReorderCount() const noexcept { return inboundEventReorder_.size(); }
    uint64_t packetsSent() const noexcept { return packetsSent_; }
    uint64_t packetsReceived() const noexcept { return packetsReceived_; }
    uint64_t packetsRetransmitted() const noexcept { return packetsRetransmitted_; }
    uint64_t packetsDropped() const noexcept { return packetsDropped_; }

private:
    void resetConnectionState() noexcept;
    std::vector<std::byte> wrapDatagram(Channel ch, uint32_t seq, std::span<const std::byte> payload,
                                        uint8_t flags = 0);
    void recordReliableReceived(uint32_t seq, uint64_t nowMs) noexcept;
    std::vector<std::byte> enqueueReliable(ReliableOutboundEntry entry, uint64_t nowMs);
    std::vector<std::byte> startReliable(ReliableOutboundEntry entry, uint64_t nowMs);
    void forgetAttempts(const ReliableOutboundEntry& entry);
    void processAck(uint32_t ack, uint32_t ackBits, uint64_t nowMs);
    void expireBulkAssemblies(uint64_t nowMs);
    enum class ChunkResult { Accepted, Rejected, ChecksumMismatch };
    ChunkResult ingestBulkChunk(const BulkChunkMsg& chunk, uint64_t nowMs, ReceiveResult& result);

    struct BulkAssembly {
        uint16_t innerMessageType{0};
        uint16_t chunkCount{0};
        uint64_t lastProgressMs{0};
        uint32_t totalCrc32{0};
        uint16_t receivedCount{0};
        std::vector<bool> receivedMask;
        std::vector<std::byte> data;
    };

    SessionId sessionId_{0};
    Epoch epoch_{0};
    bool allowPreSessionHandshake_{false};
    uint32_t localConnectionNonce_{0};
    uint32_t remoteConnectionNonce_{0};
    static constexpr size_t kMaxRetiredRemoteNonces = 32;
    std::deque<uint32_t> retiredRemoteNonceOrder_;
    std::unordered_set<uint32_t> retiredRemoteNonces_;
    uint32_t maxResends_;
    bool peerDead_{false};
    AckState ackState_{};
    uint32_t unackedReliableReceived_{0};
    uint64_t oldestUnackedReceivedMs_{0};

    uint32_t lastStateSeqReceived_{0};
    bool hasStateSeq_{false};

    uint32_t nextEventOrderSeq_{1};
    uint32_t expectedEventOrderSeq_{1};
    std::unordered_map<uint32_t, std::vector<std::byte>> inboundEventReorder_;

    // The first wire sequence is the stable entry ID across all retransmissions.
    std::unordered_map<uint32_t, ReliableOutboundEntry> outboundReliable_;
    std::unordered_map<uint32_t, uint32_t> entryIdByWireSeq_;
    std::deque<ReliableOutboundEntry> pendingReliableOutbound_;
    uint32_t nextBulkTransferId_{1};
    std::unordered_map<uint32_t, BulkAssembly> bulkAssemblies_;
    std::deque<uint32_t> completedBulkOrder_;
    std::unordered_set<uint32_t> completedBulkIds_;

    float smoothedRttMs_{50.0f};
    uint64_t packetsSent_{0};
    uint64_t packetsReceived_{0};
    uint64_t packetsRetransmitted_{0};
    uint64_t packetsDropped_{0};
};

} // namespace ddcoop
