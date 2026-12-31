#pragma once

#include "ddcoop/serialization.hpp"
#include "ddcoop/types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace ddcoop {

enum class Channel : uint8_t {
    State = 0,  // Unreliable, bounded reordering
    Events = 1, // Reliable, ordered
    Bulk = 2,   // Reliable, fragmented, CRC-checked
};

inline constexpr uint8_t kFlagAckOnly = 1u;

struct PacketHeader {
    uint32_t magic{kProtocolMagic};
    uint16_t protocolVersion{kProtocolVersion};
    SessionId sessionId{0};
    Epoch epoch{0};
    Channel channel{Channel::State};
    uint8_t flags{0};
    uint32_t seq{0};
    uint32_t ack{0};
    uint32_t ackBits{0};
    uint16_t payloadSize{0};
    uint32_t connectionNonce{0};
    uint32_t peerConnectionNonce{0};

    static constexpr size_t kEncodedSize = 42;
};

enum class MessageType : uint16_t {
    Invalid = 0,

    // Session & Handshake
    Hello = 1,
    Welcome = 2,
    Reject = 3,
    CharacterProfile = 4,
    PawnVoiceProfile = 5,
    StageReady = 6,
    ReseatPrepare = 7,
    ReseatAck = 8,
    ReseatCommit = 9,
    ReseatRollback = 10,
    Ping = 11,
    Pong = 12,
    LeaveNotice = 13,
    StageTransitionBarrier = 14,
    ReconnectRequest = 15,

    // Replication
    ActorSnapshot = 100,
    ActionEvent = 101,
    ClimbState = 102,
    EnemySnapshot = 103,
    HitIntent = 104,
    DamageApplied = 105,
    WorldStateSync = 106,
    DialogueEvent = 107,

    // Individual Progression & Instanced Loot
    EnemyKilled = 200,
    InstancedLootDrop = 201,
    QuestSyncEvent = 202,
    ItemPickupDup = 203,
    RewardDup = 204,

    // Pawn Voice Preservation
    VoiceIntent = 300,
    VoiceGrant = 301,

    // Bulk Framing (internal to reliability layer)
    BulkChunk = 400,
};

enum class PartySlotRole : uint8_t {
    Empty = 0,
    HostArisen = 1,
    HostMainPawn = 2,
    GuestArisen = 3,
    GuestMainPawn = 4,
};

struct PartySlotAssignment {
    uint8_t sessionSlot{0}; // 0..3
    PartySlotRole role{PartySlotRole::Empty};
    NetId netId{};
    PlayerId ownerPlayerId{kInvalidPlayerId};
};

struct HelloMsg {
    GameBuildId build{};
    std::string playerName;
    std::string versionTag;
    uint64_t reconnectToken{0};
};

struct WelcomeMsg {
    SessionId sessionId{0};
    PlayerId assignedPlayerId{kInvalidPlayerId};
    uint64_t reconnectToken{0};
    uint64_t sessionSeed{0};
    Epoch epoch{0};
    SimTick serverTick{0};
};

struct RejectMsg {
    uint16_t reasonCode{0};
    std::string reason;
};

struct CharacterProfileMsg {
    PlayerId playerId{kInvalidPlayerId};
    ActorKind kind{ActorKind::Arisen};
    std::string displayName;
    uint16_t level{1};
    uint16_t vocationId{0};
    std::vector<uint32_t> equipIds;
    std::vector<uint32_t> skillIds;
    std::vector<std::byte> appearanceBlob; // Game-specific opaque payload
    uint32_t revision{0};
};

struct PawnVoiceProfileMsg {
    PlayerId ownerPlayerId{kInvalidPlayerId};
    std::string pawnName;
    uint32_t voiceTypeId{0};
    int16_t pitchQ8{0};
    uint8_t inclinationPrimary{0};
    uint8_t inclinationSecondary{0};
    uint32_t knowledgeVersion{1};
    std::vector<std::byte> knowledgeBits;
};

struct StageReadyMsg {
    Epoch epoch{0};
    PlayerId playerId{kInvalidPlayerId};
    uint32_t areaId{0};
};

struct ReseatPrepareMsg {
    Epoch newEpoch{0};
    uint8_t activeHumanCount{1};
    std::array<PartySlotAssignment, kMaxPartySize> slots{};
};

struct ReseatAckMsg {
    Epoch newEpoch{0};
    PlayerId playerId{kInvalidPlayerId};
    bool ok{true};
    std::string error;
};

struct ReseatCommitMsg {
    Epoch newEpoch{0};
};

struct ReseatRollbackMsg {
    Epoch revertEpoch{0};
    std::string reason;
};

struct PingMsg {
    uint32_t nonce{0};
    uint64_t clientTimeMs{0};
};

struct PongMsg {
    uint32_t nonce{0};
    uint64_t clientTimeMs{0};
    SimTick serverTick{0};
};

struct LeaveNoticeMsg {
    PlayerId playerId{kInvalidPlayerId};
    uint8_t reason{0}; // 0=voluntary, 1=timeout, 2=host_closing
};

struct StageTransitionBarrierMsg {
    Epoch epoch{0};
    uint32_t targetAreaId{0};
    uint32_t spawnAnchorId{0};
    bool isRelease{false};
};

struct ReconnectRequestMsg {
    SessionId sessionId{0};
    PlayerId playerId{kInvalidPlayerId};
    uint64_t reconnectToken{0};
};

struct MotionSample {
    uint32_t bankId{0};
    uint32_t motionId{0};
    float frame{0.0f};
    float speed{1.0f};
    uint8_t flags{0}; // bit0=valid, bit1=loop, bit2=upperBody
};

struct ActorSnapshotMsg {
    NetId netId{};
    SimTick tick{0};
    Vec3 position{};
    Vec3 velocity{};
    Quat rotation{};
    uint32_t locomotionState{0};
    uint32_t activeActionId{0};
    uint32_t actionStartTick{0};
    float hp{0.0f};
    float maxHp{0.0f};
    float stamina{0.0f};
    float maxStamina{0.0f};
    uint8_t flags{0}; // bit0=grounded, bit1=weaponDrawn, bit2=downed, bit3=climbing
    MotionSample fullBody{};
    MotionSample upperBody{};
    uint16_t vocationId{0};
    uint16_t motionSeq{0};
    uint32_t areaId{0};
};

struct ActionEventMsg {
    NetId netId{};
    uint32_t actionId{0};
    uint32_t subActionId{0};
    SimTick startTick{0};
    Vec3 aimDir{};
};

struct ClimbStateMsg {
    NetId climberNetId{};
    NetId targetEnemyNetId{};
    uint32_t boneId{0};
    Vec3 localOffset{};
    bool attached{false};
};

struct EnemySnapshotMsg {
    NetId enemyNetId{};
    uint32_t archetypeId{0};
    SimTick tick{0};
    Vec3 position{};
    Vec3 velocity{};
    Quat rotation{};
    uint32_t aiState{0};
    uint32_t activeActionId{0};
    float hp{0.0f};
    float maxHp{0.0f};
    uint8_t flags{0}; // bit0=alive, bit1=staggered, bit2=knockdown, bit3=enraged
    MotionSample fullBody{};
};

struct WorldStateSyncMsg {
    uint32_t revision{0};
    int32_t day{0};
    int32_t hour{0};
    int32_t minute{0};
    uint32_t weather{0};
    Vec3 hostPos{};
    Quat hostRot{};
    uint32_t areaId{0};
    uint8_t flags{0}; // bit0=hasTime, bit1=hasWeather, bit2=hasHostPose
};

struct DialogueEventMsg {
    EventId eventId{0};
    uint32_t conversationId{0};
    uint8_t kind{0}; // 0=start/line, 1=end
    uint32_t talkEventId{0};
    uint32_t speakerCharaId{0};
    std::array<uint8_t, 16> messageGuid{};
    uint32_t voiceTriggerId{0};
    std::string speakerName; // <= 64 bytes
    std::string text;        // <= 512 bytes
    uint32_t durationMs{5000};
};

struct ItemPickupDupMsg {
    EventId eventId{0};
    PlayerId originPlayerId{kInvalidPlayerId};
    int32_t itemId{0};
    int32_t count{1};      // validated 1..99
    uint8_t sourceType{0}; // 1=Gather, 2=TreasureBox, 3=DeadEnemy, 4=Cash
};

struct RewardDupMsg {
    EventId eventId{0};
    PlayerId originPlayerId{kInvalidPlayerId};
    uint8_t kind{0}; // 0=Gold, 1=NonKillXp
    uint32_t amount{0};
    uint32_t secondaryAmount{0}; // DCP when kind==1
};

struct HitIntentMsg {
    EventId attackEventId{0};
    NetId attackerNetId{};
    NetId targetNetId{};
    uint32_t skillOrAttackId{0};
    uint32_t hitZoneId{0};
    float rawDamageEstimate{0.0f};
    Vec3 hitPoint{};
};

struct DamageAppliedMsg {
    EventId attackEventId{0};
    NetId attackerNetId{};
    NetId targetNetId{};
    float appliedDamage{0.0f};
    float newHp{0.0f};
    uint8_t reactionFlags{0};
};

struct EnemyKilledMsg {
    EventId eventId{0};
    NetId enemyNetId{};
    uint32_t enemyArchetypeId{0};
    uint32_t xpReward{0};
    uint32_t dcpReward{0};
    uint32_t goldDropBase{0};
    Vec3 deathPosition{};
};

struct InstancedLootDropMsg {
    EventId eventId{0};
    uint32_t lootTableId{0};
    uint32_t sourceArchetypeId{0};
    Vec3 position{};
    uint32_t bonusSeed{0};
};

struct QuestSyncEventMsg {
    EventId eventId{0};
    uint32_t questId{0};
    uint32_t fromStage{0};
    uint32_t toStage{0};
    uint8_t eventKind{0}; // 0=accept, 1=advance, 2=complete, 3=fail
};

enum class VoiceTriggerClass : uint8_t {
    EnemySighted = 0,
    WeaknessHit = 1,
    AllyDown = 2,
    AllyRevived = 3,
    AreaEntered = 4,
    LootFound = 5,
    CombatCallout = 6,
    IdleBanter = 7,
    CriticalWarning = 8,
};

enum class VoicePriority : uint8_t {
    Ambient = 0,
    Discovery = 1,
    Combat = 2,
    Critical = 3,
};

struct VoiceIntentMsg {
    PlayerId ownerPlayerId{kInvalidPlayerId};
    UtteranceId utteranceId{0};
    LineKey lineKey{0};
    VoiceTriggerClass trigger{VoiceTriggerClass::IdleBanter};
    VoicePriority priority{VoicePriority::Ambient};
    NetId subjectNetId{};
    SimTick expiresAtTick{0};
    bool fromLiveAiPawn{false};
};

struct VoiceGrantMsg {
    VoiceIntentMsg intent{};
    SimTick startTick{0};
    uint32_t bypassToken{0};
    uint32_t voiceTypeId{0};
    int16_t pitchQ8{0};
    std::string speakerLabel; // "PlayerName (PawnName)"
};

struct BulkChunkMsg {
    uint32_t transferId{0};
    uint16_t innerMessageType{0};
    uint16_t chunkIndex{0};
    uint16_t chunkCount{0};
    uint32_t totalBytes{0};
    uint32_t totalCrc32{0};
    std::vector<std::byte> data;
};

// Header encode / decode
void encodeHeader(const PacketHeader& h, BinaryWriter& w);
bool decodeHeader(BinaryReader& r, PacketHeader& out) noexcept;

// Message encode / decode helpers (prefixed by uint16_t MessageType)
void encodeMessage(BinaryWriter& w, const HelloMsg& m);
bool decodeMessage(BinaryReader& r, HelloMsg& m);
void encodeMessage(BinaryWriter& w, const WelcomeMsg& m);
bool decodeMessage(BinaryReader& r, WelcomeMsg& m);
void encodeMessage(BinaryWriter& w, const RejectMsg& m);
bool decodeMessage(BinaryReader& r, RejectMsg& m);
void encodeMessage(BinaryWriter& w, const CharacterProfileMsg& m);
bool decodeMessage(BinaryReader& r, CharacterProfileMsg& m);
void encodeMessage(BinaryWriter& w, const PawnVoiceProfileMsg& m);
bool decodeMessage(BinaryReader& r, PawnVoiceProfileMsg& m);
void encodeMessage(BinaryWriter& w, const StageReadyMsg& m);
bool decodeMessage(BinaryReader& r, StageReadyMsg& m);
void encodeMessage(BinaryWriter& w, const ReseatPrepareMsg& m);
bool decodeMessage(BinaryReader& r, ReseatPrepareMsg& m);
void encodeMessage(BinaryWriter& w, const ReseatAckMsg& m);
bool decodeMessage(BinaryReader& r, ReseatAckMsg& m);
void encodeMessage(BinaryWriter& w, const ReseatCommitMsg& m);
bool decodeMessage(BinaryReader& r, ReseatCommitMsg& m);
void encodeMessage(BinaryWriter& w, const ReseatRollbackMsg& m);
bool decodeMessage(BinaryReader& r, ReseatRollbackMsg& m);
void encodeMessage(BinaryWriter& w, const PingMsg& m);
bool decodeMessage(BinaryReader& r, PingMsg& m);
void encodeMessage(BinaryWriter& w, const PongMsg& m);
bool decodeMessage(BinaryReader& r, PongMsg& m);
void encodeMessage(BinaryWriter& w, const LeaveNoticeMsg& m);
bool decodeMessage(BinaryReader& r, LeaveNoticeMsg& m);
void encodeMessage(BinaryWriter& w, const StageTransitionBarrierMsg& m);
bool decodeMessage(BinaryReader& r, StageTransitionBarrierMsg& m);
void encodeMessage(BinaryWriter& w, const ReconnectRequestMsg& m);
bool decodeMessage(BinaryReader& r, ReconnectRequestMsg& m);

void encodeMessage(BinaryWriter& w, const ActorSnapshotMsg& m);
bool decodeMessage(BinaryReader& r, ActorSnapshotMsg& m);
void encodeMessage(BinaryWriter& w, const ActionEventMsg& m);
bool decodeMessage(BinaryReader& r, ActionEventMsg& m);
void encodeMessage(BinaryWriter& w, const ClimbStateMsg& m);
bool decodeMessage(BinaryReader& r, ClimbStateMsg& m);
void encodeMessage(BinaryWriter& w, const EnemySnapshotMsg& m);
bool decodeMessage(BinaryReader& r, EnemySnapshotMsg& m);
void encodeMessage(BinaryWriter& w, const HitIntentMsg& m);
bool decodeMessage(BinaryReader& r, HitIntentMsg& m);
void encodeMessage(BinaryWriter& w, const DamageAppliedMsg& m);
bool decodeMessage(BinaryReader& r, DamageAppliedMsg& m);

void encodeMessage(BinaryWriter& w, const EnemyKilledMsg& m);
bool decodeMessage(BinaryReader& r, EnemyKilledMsg& m);
void encodeMessage(BinaryWriter& w, const InstancedLootDropMsg& m);
bool decodeMessage(BinaryReader& r, InstancedLootDropMsg& m);
void encodeMessage(BinaryWriter& w, const QuestSyncEventMsg& m);
bool decodeMessage(BinaryReader& r, QuestSyncEventMsg& m);
void encodeMessage(BinaryWriter& w, const WorldStateSyncMsg& m);
bool decodeMessage(BinaryReader& r, WorldStateSyncMsg& m);
void encodeMessage(BinaryWriter& w, const DialogueEventMsg& m);
bool decodeMessage(BinaryReader& r, DialogueEventMsg& m);
void encodeMessage(BinaryWriter& w, const ItemPickupDupMsg& m);
bool decodeMessage(BinaryReader& r, ItemPickupDupMsg& m);
void encodeMessage(BinaryWriter& w, const RewardDupMsg& m);
bool decodeMessage(BinaryReader& r, RewardDupMsg& m);

void encodeMessage(BinaryWriter& w, const VoiceIntentMsg& m);
bool decodeMessage(BinaryReader& r, VoiceIntentMsg& m);
void encodeMessage(BinaryWriter& w, const VoiceGrantMsg& m);
bool decodeMessage(BinaryReader& r, VoiceGrantMsg& m);

void encodeMessage(BinaryWriter& w, const BulkChunkMsg& m);
bool decodeMessage(BinaryReader& r, BulkChunkMsg& m);

// Helper to peek message type without consuming
bool readMessageType(BinaryReader& r, MessageType& out) noexcept;

} // namespace ddcoop
