#include "ddcoop/protocol.hpp"
#include "ddcoop/ingress.hpp"

#include <stdexcept>

namespace ddcoop {

namespace {

constexpr size_t kMaxVecElements = 512;
constexpr size_t kMaxBlobBytes = 256 * 1024;
constexpr size_t kMaxBulkChunkBytes = 1200;

void writeBoundedString(BinaryWriter& w, std::string_view text, size_t limit) {
    if (!w.writeString(truncateUtf8(text, limit), limit)) {
        throw std::length_error("Protocol string exceeds wire limit");
    }
}

void writeType(BinaryWriter& w, MessageType t) {
    w.writeU16(static_cast<uint16_t>(t));
}

bool expectType(BinaryReader& r, MessageType expected) noexcept {
    uint16_t raw = 0;
    if (!r.readU16(raw)) return false;
    if (raw != static_cast<uint16_t>(expected)) {
        r.fail(CodecError::InvalidEnum);
        return false;
    }
    return true;
}

void writeMotionSample(BinaryWriter& w, const MotionSample& m) {
    w.writeU32(m.bankId);
    w.writeU32(m.motionId);
    w.writeF32(m.frame);
    w.writeF32(m.speed);
    w.writeU8(m.flags);
}

bool readMotionSample(BinaryReader& r, MotionSample& m) noexcept {
    return r.readU32(m.bankId) &&
           r.readU32(m.motionId) &&
           r.readF32(m.frame) &&
           r.readF32(m.speed) &&
           r.readU8(m.flags);
}

void writeBuildId(BinaryWriter& w, const GameBuildId& b) {
    w.writeU8(static_cast<uint8_t>(b.game));
    w.writeBytes(std::span<const uint8_t>(b.exeSha256).size() == 32
        ? std::as_bytes(std::span<const uint8_t>(b.exeSha256))
        : std::span<const std::byte>{});
    w.writeU32(b.modVersion);
}

bool readBuildId(BinaryReader& r, GameBuildId& b) noexcept {
    uint8_t g = 0;
    if (!r.readU8(g)) return false;
    if (g > static_cast<uint8_t>(GameId::DD2)) {
        r.fail(CodecError::InvalidEnum);
        return false;
    }
    b.game = static_cast<GameId>(g);
    if (!r.readBytes(std::as_writable_bytes(std::span<uint8_t>(b.exeSha256)))) return false;
    return r.readU32(b.modVersion);
}

} // namespace

void encodeHeader(const PacketHeader& h, BinaryWriter& w) {
    w.writeU32(h.magic);
    w.writeU16(h.protocolVersion);
    w.writeU64(h.sessionId);
    w.writeU32(h.epoch);
    w.writeU8(static_cast<uint8_t>(h.channel));
    w.writeU8(h.flags);
    w.writeU32(h.seq);
    w.writeU32(h.ack);
    w.writeU32(h.ackBits);
    w.writeU16(h.payloadSize);
    w.writeU32(h.connectionNonce);
    w.writeU32(h.peerConnectionNonce);
}

bool decodeHeader(BinaryReader& r, PacketHeader& out) noexcept {
    if (!r.readU32(out.magic)) return false;
    if (out.magic != kProtocolMagic) {
        r.fail(CodecError::InvalidMagic);
        return false;
    }
    if (!r.readU16(out.protocolVersion)) return false;
    if (out.protocolVersion != kProtocolVersion) {
        r.fail(CodecError::UnsupportedVersion);
        return false;
    }
    uint8_t ch = 0;
    if (!r.readU64(out.sessionId) ||
        !r.readU32(out.epoch) ||
        !r.readU8(ch) ||
        !r.readU8(out.flags) ||
        !r.readU32(out.seq) ||
        !r.readU32(out.ack) ||
        !r.readU32(out.ackBits) ||
        !r.readU16(out.payloadSize) ||
        !r.readU32(out.connectionNonce) ||
        !r.readU32(out.peerConnectionNonce)) {
        return false;
    }
    if (ch > static_cast<uint8_t>(Channel::Bulk)) {
        r.fail(CodecError::InvalidEnum);
        return false;
    }
    out.channel = static_cast<Channel>(ch);
    if (out.payloadSize > r.remaining()) {
        r.fail(CodecError::LengthMismatch);
        return false;
    }
    return true;
}

bool readMessageType(BinaryReader& r, MessageType& out) noexcept {
    BinaryReader peek = r;
    uint16_t raw = 0;
    if (!peek.readU16(raw)) return false;
    out = static_cast<MessageType>(raw);
    return true;
}

void encodeMessage(BinaryWriter& w, const HelloMsg& m) {
    writeType(w, MessageType::Hello);
    writeBuildId(w, m.build);
    writeBoundedString(w, m.playerName, 64);
    writeBoundedString(w, m.versionTag, 64);
    w.writeU64(m.reconnectToken);
}

bool decodeMessage(BinaryReader& r, HelloMsg& m) {
    return expectType(r, MessageType::Hello) &&
           readBuildId(r, m.build) &&
           r.readString(m.playerName, 64) &&
           r.readString(m.versionTag, 64) &&
           r.readU64(m.reconnectToken);
}

void encodeMessage(BinaryWriter& w, const WelcomeMsg& m) {
    writeType(w, MessageType::Welcome);
    w.writeU64(m.sessionId);
    w.writeU32(m.assignedPlayerId);
    w.writeU64(m.reconnectToken);
    w.writeU64(m.sessionSeed);
    w.writeU32(m.epoch);
    w.writeU32(m.serverTick);
}

bool decodeMessage(BinaryReader& r, WelcomeMsg& m) {
    return expectType(r, MessageType::Welcome) &&
           r.readU64(m.sessionId) &&
           r.readU32(m.assignedPlayerId) &&
           r.readU64(m.reconnectToken) &&
           r.readU64(m.sessionSeed) &&
           r.readU32(m.epoch) &&
           r.readU32(m.serverTick);
}

void encodeMessage(BinaryWriter& w, const RejectMsg& m) {
    writeType(w, MessageType::Reject);
    w.writeU16(m.reasonCode);
    writeBoundedString(w, m.reason, 256);
}

bool decodeMessage(BinaryReader& r, RejectMsg& m) {
    return expectType(r, MessageType::Reject) &&
           r.readU16(m.reasonCode) &&
           r.readString(m.reason, 256);
}

void encodeMessage(BinaryWriter& w, const CharacterProfileMsg& m) {
    writeType(w, MessageType::CharacterProfile);
    w.writeU32(m.playerId);
    w.writeU8(static_cast<uint8_t>(m.kind));
    writeBoundedString(w, m.displayName, 64);
    w.writeU16(m.level);
    w.writeU16(m.vocationId);
    w.writeU16(static_cast<uint16_t>(m.equipIds.size()));
    for (uint32_t id : m.equipIds) w.writeU32(id);
    w.writeU16(static_cast<uint16_t>(m.skillIds.size()));
    for (uint32_t id : m.skillIds) w.writeU32(id);
    w.writeU32(static_cast<uint32_t>(m.appearanceBlob.size()));
    w.writeBytes(m.appearanceBlob);
    w.writeU32(m.revision);
}

bool decodeMessage(BinaryReader& r, CharacterProfileMsg& m) {
    uint8_t kind = 0;
    uint16_t equipCount = 0;
    uint16_t skillCount = 0;
    uint32_t blobSize = 0;
    if (!expectType(r, MessageType::CharacterProfile) ||
        !r.readU32(m.playerId) ||
        !r.readU8(kind) ||
        !r.readString(m.displayName, 64) ||
        !r.readU16(m.level) ||
        !r.readU16(m.vocationId) ||
        !r.readU16(equipCount)) {
        return false;
    }
    if (kind > static_cast<uint8_t>(ActorKind::Npc) || equipCount > kMaxVecElements) {
        r.fail(CodecError::InvalidEnum);
        return false;
    }
    m.kind = static_cast<ActorKind>(kind);
    m.equipIds.resize(equipCount);
    for (uint16_t i = 0; i < equipCount; ++i) {
        if (!r.readU32(m.equipIds[i])) return false;
    }
    if (!r.readU16(skillCount) || skillCount > kMaxVecElements) {
        r.fail(CodecError::InvalidEnum);
        return false;
    }
    m.skillIds.resize(skillCount);
    for (uint16_t i = 0; i < skillCount; ++i) {
        if (!r.readU32(m.skillIds[i])) return false;
    }
    if (!r.readU32(blobSize) || blobSize > kMaxBlobBytes) {
        r.fail(CodecError::LengthMismatch);
        return false;
    }
    return r.readBytes(blobSize, m.appearanceBlob) && r.readU32(m.revision);
}

void encodeMessage(BinaryWriter& w, const PawnVoiceProfileMsg& m) {
    writeType(w, MessageType::PawnVoiceProfile);
    w.writeU32(m.ownerPlayerId);
    writeBoundedString(w, m.pawnName, 64);
    w.writeU32(m.voiceTypeId);
    w.writeI16(m.pitchQ8);
    w.writeU8(m.inclinationPrimary);
    w.writeU8(m.inclinationSecondary);
    w.writeU32(m.knowledgeVersion);
    w.writeU32(static_cast<uint32_t>(m.knowledgeBits.size()));
    w.writeBytes(m.knowledgeBits);
}

bool decodeMessage(BinaryReader& r, PawnVoiceProfileMsg& m) {
    uint32_t kbSize = 0;
    if (!expectType(r, MessageType::PawnVoiceProfile) ||
        !r.readU32(m.ownerPlayerId) ||
        !r.readString(m.pawnName, 64) ||
        !r.readU32(m.voiceTypeId) ||
        !r.readI16(m.pitchQ8) ||
        !r.readU8(m.inclinationPrimary) ||
        !r.readU8(m.inclinationSecondary) ||
        !r.readU32(m.knowledgeVersion) ||
        !r.readU32(kbSize)) {
        return false;
    }
    if (kbSize > kMaxBlobBytes) {
        r.fail(CodecError::LengthMismatch);
        return false;
    }
    return r.readBytes(kbSize, m.knowledgeBits);
}

void encodeMessage(BinaryWriter& w, const StageReadyMsg& m) {
    writeType(w, MessageType::StageReady);
    w.writeU32(m.epoch);
    w.writeU32(m.playerId);
    w.writeU32(m.areaId);
}

bool decodeMessage(BinaryReader& r, StageReadyMsg& m) {
    return expectType(r, MessageType::StageReady) &&
           r.readU32(m.epoch) &&
           r.readU32(m.playerId) &&
           r.readU32(m.areaId);
}

void encodeMessage(BinaryWriter& w, const ReseatPrepareMsg& m) {
    writeType(w, MessageType::ReseatPrepare);
    w.writeU32(m.newEpoch);
    w.writeU8(m.activeHumanCount);
    for (const auto& s : m.slots) {
        w.writeU8(s.sessionSlot);
        w.writeU8(static_cast<uint8_t>(s.role));
        w.writeNetId(s.netId);
        w.writeU32(s.ownerPlayerId);
    }
}

bool decodeMessage(BinaryReader& r, ReseatPrepareMsg& m) {
    if (!expectType(r, MessageType::ReseatPrepare) ||
        !r.readU32(m.newEpoch) ||
        !r.readU8(m.activeHumanCount)) {
        return false;
    }
    if (m.activeHumanCount > kMaxPartySize) {
        r.fail(CodecError::InvalidEnum);
        return false;
    }
    for (auto& s : m.slots) {
        uint8_t role = 0;
        if (!r.readU8(s.sessionSlot) || !r.readU8(role) || !r.readNetId(s.netId) || !r.readU32(s.ownerPlayerId)) {
            return false;
        }
        if (s.sessionSlot >= kMaxPartySize || role > static_cast<uint8_t>(PartySlotRole::GuestMainPawn)) {
            r.fail(CodecError::InvalidEnum);
            return false;
        }
        s.role = static_cast<PartySlotRole>(role);
    }
    return true;
}

void encodeMessage(BinaryWriter& w, const ReseatAckMsg& m) {
    writeType(w, MessageType::ReseatAck);
    w.writeU32(m.newEpoch);
    w.writeU32(m.playerId);
    w.writeBool(m.ok);
    writeBoundedString(w, m.error, 256);
}

bool decodeMessage(BinaryReader& r, ReseatAckMsg& m) {
    return expectType(r, MessageType::ReseatAck) &&
           r.readU32(m.newEpoch) &&
           r.readU32(m.playerId) &&
           r.readBool(m.ok) &&
           r.readString(m.error, 256);
}

void encodeMessage(BinaryWriter& w, const ReseatCommitMsg& m) {
    writeType(w, MessageType::ReseatCommit);
    w.writeU32(m.newEpoch);
}

bool decodeMessage(BinaryReader& r, ReseatCommitMsg& m) {
    return expectType(r, MessageType::ReseatCommit) && r.readU32(m.newEpoch);
}

void encodeMessage(BinaryWriter& w, const ReseatRollbackMsg& m) {
    writeType(w, MessageType::ReseatRollback);
    w.writeU32(m.revertEpoch);
    writeBoundedString(w, m.reason, 256);
}

bool decodeMessage(BinaryReader& r, ReseatRollbackMsg& m) {
    return expectType(r, MessageType::ReseatRollback) &&
           r.readU32(m.revertEpoch) &&
           r.readString(m.reason, 256);
}

void encodeMessage(BinaryWriter& w, const PingMsg& m) {
    writeType(w, MessageType::Ping);
    w.writeU32(m.nonce);
    w.writeU64(m.clientTimeMs);
}

bool decodeMessage(BinaryReader& r, PingMsg& m) {
    return expectType(r, MessageType::Ping) && r.readU32(m.nonce) && r.readU64(m.clientTimeMs);
}

void encodeMessage(BinaryWriter& w, const PongMsg& m) {
    writeType(w, MessageType::Pong);
    w.writeU32(m.nonce);
    w.writeU64(m.clientTimeMs);
    w.writeU32(m.serverTick);
}

bool decodeMessage(BinaryReader& r, PongMsg& m) {
    return expectType(r, MessageType::Pong) &&
           r.readU32(m.nonce) &&
           r.readU64(m.clientTimeMs) &&
           r.readU32(m.serverTick);
}

void encodeMessage(BinaryWriter& w, const LeaveNoticeMsg& m) {
    writeType(w, MessageType::LeaveNotice);
    w.writeU32(m.playerId);
    w.writeU8(m.reason);
}

bool decodeMessage(BinaryReader& r, LeaveNoticeMsg& m) {
    return expectType(r, MessageType::LeaveNotice) && r.readU32(m.playerId) && r.readU8(m.reason);
}

void encodeMessage(BinaryWriter& w, const StageTransitionBarrierMsg& m) {
    writeType(w, MessageType::StageTransitionBarrier);
    w.writeU32(m.epoch);
    w.writeU32(m.targetAreaId);
    w.writeU32(m.spawnAnchorId);
    w.writeBool(m.isRelease);
}

bool decodeMessage(BinaryReader& r, StageTransitionBarrierMsg& m) {
    return expectType(r, MessageType::StageTransitionBarrier) &&
           r.readU32(m.epoch) &&
           r.readU32(m.targetAreaId) &&
           r.readU32(m.spawnAnchorId) &&
           r.readBool(m.isRelease);
}

void encodeMessage(BinaryWriter& w, const ReconnectRequestMsg& m) {
    writeType(w, MessageType::ReconnectRequest);
    w.writeU64(m.sessionId);
    w.writeU32(m.playerId);
    w.writeU64(m.reconnectToken);
}

bool decodeMessage(BinaryReader& r, ReconnectRequestMsg& m) {
    return expectType(r, MessageType::ReconnectRequest) &&
           r.readU64(m.sessionId) &&
           r.readU32(m.playerId) &&
           r.readU64(m.reconnectToken);
}

void encodeMessage(BinaryWriter& w, const ActorSnapshotMsg& m) {
    writeType(w, MessageType::ActorSnapshot);
    w.writeNetId(m.netId);
    w.writeU32(m.tick);
    w.writeVec3(m.position);
    w.writeVec3(m.velocity);
    w.writeQuat(m.rotation);
    w.writeU32(m.locomotionState);
    w.writeU32(m.activeActionId);
    w.writeU32(m.actionStartTick);
    w.writeF32(m.hp);
    w.writeF32(m.maxHp);
    w.writeF32(m.stamina);
    w.writeF32(m.maxStamina);
    w.writeU8(m.flags);
    writeMotionSample(w, m.fullBody);
    writeMotionSample(w, m.upperBody);
    w.writeU16(m.vocationId);
    w.writeU16(m.motionSeq);
    w.writeU32(m.areaId);
}

bool decodeMessage(BinaryReader& r, ActorSnapshotMsg& m) {
    return expectType(r, MessageType::ActorSnapshot) &&
           r.readNetId(m.netId) &&
           r.readU32(m.tick) &&
           r.readVec3(m.position) &&
           r.readVec3(m.velocity) &&
           r.readQuat(m.rotation) &&
           r.readU32(m.locomotionState) &&
           r.readU32(m.activeActionId) &&
           r.readU32(m.actionStartTick) &&
           r.readF32(m.hp) &&
           r.readF32(m.maxHp) &&
           r.readF32(m.stamina) &&
           r.readF32(m.maxStamina) &&
           r.readU8(m.flags) &&
           readMotionSample(r, m.fullBody) &&
           readMotionSample(r, m.upperBody) &&
           r.readU16(m.vocationId) &&
           r.readU16(m.motionSeq) &&
           r.readU32(m.areaId);
}

void encodeMessage(BinaryWriter& w, const ActionEventMsg& m) {
    writeType(w, MessageType::ActionEvent);
    w.writeNetId(m.netId);
    w.writeU32(m.actionId);
    w.writeU32(m.subActionId);
    w.writeU32(m.startTick);
    w.writeVec3(m.aimDir);
}

bool decodeMessage(BinaryReader& r, ActionEventMsg& m) {
    return expectType(r, MessageType::ActionEvent) &&
           r.readNetId(m.netId) &&
           r.readU32(m.actionId) &&
           r.readU32(m.subActionId) &&
           r.readU32(m.startTick) &&
           r.readVec3(m.aimDir);
}

void encodeMessage(BinaryWriter& w, const ClimbStateMsg& m) {
    writeType(w, MessageType::ClimbState);
    w.writeNetId(m.climberNetId);
    w.writeNetId(m.targetEnemyNetId);
    w.writeU32(m.boneId);
    w.writeVec3(m.localOffset);
    w.writeBool(m.attached);
}

bool decodeMessage(BinaryReader& r, ClimbStateMsg& m) {
    return expectType(r, MessageType::ClimbState) &&
           r.readNetId(m.climberNetId) &&
           r.readNetId(m.targetEnemyNetId) &&
           r.readU32(m.boneId) &&
           r.readVec3(m.localOffset) &&
           r.readBool(m.attached);
}

void encodeMessage(BinaryWriter& w, const EnemySnapshotMsg& m) {
    writeType(w, MessageType::EnemySnapshot);
    w.writeNetId(m.enemyNetId);
    w.writeU32(m.archetypeId);
    w.writeU32(m.tick);
    w.writeVec3(m.position);
    w.writeVec3(m.velocity);
    w.writeQuat(m.rotation);
    w.writeU32(m.aiState);
    w.writeU32(m.activeActionId);
    w.writeF32(m.hp);
    w.writeF32(m.maxHp);
    w.writeU8(m.flags);
    writeMotionSample(w, m.fullBody);
}

bool decodeMessage(BinaryReader& r, EnemySnapshotMsg& m) {
    return expectType(r, MessageType::EnemySnapshot) &&
           r.readNetId(m.enemyNetId) &&
           r.readU32(m.archetypeId) &&
           r.readU32(m.tick) &&
           r.readVec3(m.position) &&
           r.readVec3(m.velocity) &&
           r.readQuat(m.rotation) &&
           r.readU32(m.aiState) &&
           r.readU32(m.activeActionId) &&
           r.readF32(m.hp) &&
           r.readF32(m.maxHp) &&
           r.readU8(m.flags) &&
           readMotionSample(r, m.fullBody);
}

void encodeMessage(BinaryWriter& w, const HitIntentMsg& m) {
    writeType(w, MessageType::HitIntent);
    w.writeU64(m.attackEventId);
    w.writeNetId(m.attackerNetId);
    w.writeNetId(m.targetNetId);
    w.writeU32(m.skillOrAttackId);
    w.writeU32(m.hitZoneId);
    w.writeF32(m.rawDamageEstimate);
    w.writeVec3(m.hitPoint);
}

bool decodeMessage(BinaryReader& r, HitIntentMsg& m) {
    return expectType(r, MessageType::HitIntent) &&
           r.readU64(m.attackEventId) &&
           r.readNetId(m.attackerNetId) &&
           r.readNetId(m.targetNetId) &&
           r.readU32(m.skillOrAttackId) &&
           r.readU32(m.hitZoneId) &&
           r.readF32(m.rawDamageEstimate) &&
           r.readVec3(m.hitPoint);
}

void encodeMessage(BinaryWriter& w, const DamageAppliedMsg& m) {
    writeType(w, MessageType::DamageApplied);
    w.writeU64(m.attackEventId);
    w.writeNetId(m.attackerNetId);
    w.writeNetId(m.targetNetId);
    w.writeF32(m.appliedDamage);
    w.writeF32(m.newHp);
    w.writeU8(m.reactionFlags);
}

bool decodeMessage(BinaryReader& r, DamageAppliedMsg& m) {
    return expectType(r, MessageType::DamageApplied) &&
           r.readU64(m.attackEventId) &&
           r.readNetId(m.attackerNetId) &&
           r.readNetId(m.targetNetId) &&
           r.readF32(m.appliedDamage) &&
           r.readF32(m.newHp) &&
           r.readU8(m.reactionFlags);
}

void encodeMessage(BinaryWriter& w, const EnemyKilledMsg& m) {
    writeType(w, MessageType::EnemyKilled);
    w.writeU64(m.eventId);
    w.writeNetId(m.enemyNetId);
    w.writeU32(m.enemyArchetypeId);
    w.writeU32(m.xpReward);
    w.writeU32(m.dcpReward);
    w.writeU32(m.goldDropBase);
    w.writeVec3(m.deathPosition);
}

bool decodeMessage(BinaryReader& r, EnemyKilledMsg& m) {
    return expectType(r, MessageType::EnemyKilled) &&
           r.readU64(m.eventId) &&
           r.readNetId(m.enemyNetId) &&
           r.readU32(m.enemyArchetypeId) &&
           r.readU32(m.xpReward) &&
           r.readU32(m.dcpReward) &&
           r.readU32(m.goldDropBase) &&
           r.readVec3(m.deathPosition);
}

void encodeMessage(BinaryWriter& w, const InstancedLootDropMsg& m) {
    writeType(w, MessageType::InstancedLootDrop);
    w.writeU64(m.eventId);
    w.writeU32(m.lootTableId);
    w.writeU32(m.sourceArchetypeId);
    w.writeVec3(m.position);
    w.writeU32(m.bonusSeed);
}

bool decodeMessage(BinaryReader& r, InstancedLootDropMsg& m) {
    return expectType(r, MessageType::InstancedLootDrop) &&
           r.readU64(m.eventId) &&
           r.readU32(m.lootTableId) &&
           r.readU32(m.sourceArchetypeId) &&
           r.readVec3(m.position) &&
           r.readU32(m.bonusSeed);
}

void encodeMessage(BinaryWriter& w, const QuestSyncEventMsg& m) {
    writeType(w, MessageType::QuestSyncEvent);
    w.writeU64(m.eventId);
    w.writeU32(m.questId);
    w.writeU32(m.fromStage);
    w.writeU32(m.toStage);
    w.writeU8(m.eventKind);
}

bool decodeMessage(BinaryReader& r, QuestSyncEventMsg& m) {
    if (!expectType(r, MessageType::QuestSyncEvent) ||
        !r.readU64(m.eventId) ||
        !r.readU32(m.questId) ||
        !r.readU32(m.fromStage) ||
        !r.readU32(m.toStage) ||
        !r.readU8(m.eventKind)) {
        return false;
    }
    if (m.eventKind > 3u) {
        r.fail(CodecError::InvalidEnum);
        return false;
    }
    return true;
}

void encodeMessage(BinaryWriter& w, const WorldStateSyncMsg& m) {
    writeType(w, MessageType::WorldStateSync);
    w.writeU32(m.revision);
    w.writeI32(m.day);
    w.writeI32(m.hour);
    w.writeI32(m.minute);
    w.writeU32(m.weather);
    w.writeVec3(m.hostPos);
    w.writeQuat(m.hostRot);
    w.writeU32(m.areaId);
    w.writeU8(m.flags);
}

bool decodeMessage(BinaryReader& r, WorldStateSyncMsg& m) {
    return expectType(r, MessageType::WorldStateSync) &&
           r.readU32(m.revision) &&
           r.readI32(m.day) &&
           r.readI32(m.hour) &&
           r.readI32(m.minute) &&
           r.readU32(m.weather) &&
           r.readVec3(m.hostPos) &&
           r.readQuat(m.hostRot) &&
           r.readU32(m.areaId) &&
           r.readU8(m.flags);
}

void encodeMessage(BinaryWriter& w, const DialogueEventMsg& m) {
    writeType(w, MessageType::DialogueEvent);
    w.writeU64(m.eventId);
    w.writeU32(m.conversationId);
    w.writeU8(m.kind);
    w.writeU32(m.talkEventId);
    w.writeU32(m.speakerCharaId);
    w.writeBytes(std::as_bytes(std::span<const uint8_t>(m.messageGuid)));
    w.writeU32(m.voiceTriggerId);
    writeBoundedString(w, m.speakerName, 64);
    writeBoundedString(w, m.text, 512);
    w.writeU32(m.durationMs);
}

bool decodeMessage(BinaryReader& r, DialogueEventMsg& m) {
    if (!expectType(r, MessageType::DialogueEvent) ||
        !r.readU64(m.eventId) ||
        !r.readU32(m.conversationId) ||
        !r.readU8(m.kind) ||
        !r.readU32(m.talkEventId) ||
        !r.readU32(m.speakerCharaId) ||
        !r.readBytes(std::as_writable_bytes(std::span<uint8_t>(m.messageGuid))) ||
        !r.readU32(m.voiceTriggerId) ||
        !r.readString(m.speakerName, 64) ||
        !r.readString(m.text, 512) ||
        !r.readU32(m.durationMs)) {
        return false;
    }
    if (m.kind > 1u) {
        r.fail(CodecError::InvalidEnum);
        return false;
    }
    return true;
}

void encodeMessage(BinaryWriter& w, const ItemPickupDupMsg& m) {
    writeType(w, MessageType::ItemPickupDup);
    w.writeU64(m.eventId);
    w.writeU32(m.originPlayerId);
    w.writeI32(m.itemId);
    w.writeI32(m.count);
    w.writeU8(m.sourceType);
}

bool decodeMessage(BinaryReader& r, ItemPickupDupMsg& m) {
    if (!expectType(r, MessageType::ItemPickupDup) ||
        !r.readU64(m.eventId) ||
        !r.readU32(m.originPlayerId) ||
        !r.readI32(m.itemId) ||
        !r.readI32(m.count) ||
        !r.readU8(m.sourceType)) {
        return false;
    }
    if (m.count < 1 || m.count > 99 || m.sourceType > 4u) {
        r.fail(CodecError::InvalidEnum);
        return false;
    }
    return true;
}

void encodeMessage(BinaryWriter& w, const RewardDupMsg& m) {
    writeType(w, MessageType::RewardDup);
    w.writeU64(m.eventId);
    w.writeU32(m.originPlayerId);
    w.writeU8(m.kind);
    w.writeU32(m.amount);
    w.writeU32(m.secondaryAmount);
}

bool decodeMessage(BinaryReader& r, RewardDupMsg& m) {
    if (!expectType(r, MessageType::RewardDup) ||
        !r.readU64(m.eventId) ||
        !r.readU32(m.originPlayerId) ||
        !r.readU8(m.kind) ||
        !r.readU32(m.amount) ||
        !r.readU32(m.secondaryAmount)) {
        return false;
    }
    if (m.kind > 1u) {
        r.fail(CodecError::InvalidEnum);
        return false;
    }
    return true;
}

void encodeMessage(BinaryWriter& w, const VoiceIntentMsg& m) {
    writeType(w, MessageType::VoiceIntent);
    w.writeU32(m.ownerPlayerId);
    w.writeU32(m.utteranceId);
    w.writeU64(m.lineKey);
    w.writeU8(static_cast<uint8_t>(m.trigger));
    w.writeU8(static_cast<uint8_t>(m.priority));
    w.writeNetId(m.subjectNetId);
    w.writeU32(m.expiresAtTick);
    w.writeBool(m.fromLiveAiPawn);
}

bool decodeMessage(BinaryReader& r, VoiceIntentMsg& m) {
    uint8_t trig = 0;
    uint8_t prio = 0;
    if (!expectType(r, MessageType::VoiceIntent) ||
        !r.readU32(m.ownerPlayerId) ||
        !r.readU32(m.utteranceId) ||
        !r.readU64(m.lineKey) ||
        !r.readU8(trig) ||
        !r.readU8(prio) ||
        !r.readNetId(m.subjectNetId) ||
        !r.readU32(m.expiresAtTick) ||
        !r.readBool(m.fromLiveAiPawn)) {
        return false;
    }
    if (trig > static_cast<uint8_t>(VoiceTriggerClass::CriticalWarning) ||
        prio > static_cast<uint8_t>(VoicePriority::Critical)) {
        r.fail(CodecError::InvalidEnum);
        return false;
    }
    m.trigger = static_cast<VoiceTriggerClass>(trig);
    m.priority = static_cast<VoicePriority>(prio);
    return true;
}

void encodeMessage(BinaryWriter& w, const VoiceGrantMsg& m) {
    writeType(w, MessageType::VoiceGrant);
    encodeMessage(w, m.intent);
    w.writeU32(m.startTick);
    w.writeU32(m.bypassToken);
    w.writeU32(m.voiceTypeId);
    w.writeI16(m.pitchQ8);
    writeBoundedString(w, m.speakerLabel, 128);
}

bool decodeMessage(BinaryReader& r, VoiceGrantMsg& m) {
    return expectType(r, MessageType::VoiceGrant) &&
           decodeMessage(r, m.intent) &&
           r.readU32(m.startTick) &&
           r.readU32(m.bypassToken) &&
           r.readU32(m.voiceTypeId) &&
           r.readI16(m.pitchQ8) &&
           r.readString(m.speakerLabel, 128);
}

void encodeMessage(BinaryWriter& w, const BulkChunkMsg& m) {
    writeType(w, MessageType::BulkChunk);
    w.writeU32(m.transferId);
    w.writeU16(m.innerMessageType);
    w.writeU16(m.chunkIndex);
    w.writeU16(m.chunkCount);
    w.writeU32(m.totalBytes);
    w.writeU32(m.totalCrc32);
    w.writeU16(static_cast<uint16_t>(m.data.size()));
    w.writeBytes(m.data);
}

bool decodeMessage(BinaryReader& r, BulkChunkMsg& m) {
    uint16_t len = 0;
    if (!expectType(r, MessageType::BulkChunk) ||
        !r.readU32(m.transferId) ||
        !r.readU16(m.innerMessageType) ||
        !r.readU16(m.chunkIndex) ||
        !r.readU16(m.chunkCount) ||
        !r.readU32(m.totalBytes) ||
        !r.readU32(m.totalCrc32) ||
        !r.readU16(len)) {
        return false;
    }
    if (m.chunkCount == 0 || m.chunkIndex >= m.chunkCount || len > kMaxBulkChunkBytes) {
        r.fail(CodecError::LengthMismatch);
        return false;
    }
    return r.readBytes(len, m.data);
}

void IngressValidator::bindPeer(PeerId peer, PlayerId player) {
    if (peer == kInvalidPeerId || player == kInvalidPlayerId) return;
    players_.erase(peerForPlayer(player));
    players_[peer] = player;
}

void IngressValidator::unbindPeer(PeerId peer) {
    players_.erase(peer);
}

PlayerId IngressValidator::playerForPeer(PeerId peer) const noexcept {
    const auto it = players_.find(peer);
    return it == players_.end() ? kInvalidPlayerId : it->second;
}

PeerId IngressValidator::peerForPlayer(PlayerId player) const noexcept {
    for (const auto& [peer, id] : players_) {
        if (id == player) return peer;
    }
    return kInvalidPeerId;
}

void IngressValidator::clear() noexcept {
    players_.clear();
}

bool IngressValidator::validateSender(PeerId sender, bool senderIsHost, MessageType type,
                                      PlayerId claimedPlayerId) const noexcept {
    if (sender == kInvalidPeerId) return false;
    const bool ownsClaim = claimedPlayerId != kInvalidPlayerId && playerForPeer(sender) == claimedPlayerId;
    switch (type) {
    case MessageType::Hello:
    case MessageType::Ping:
    case MessageType::ReconnectRequest: // Token validation precedes binding a new transport peer.
        return !senderIsHost;
    case MessageType::ReseatAck:
    case MessageType::StageReady:
    case MessageType::VoiceIntent:
    case MessageType::HitIntent:
        return !senderIsHost && ownsClaim;
    case MessageType::LeaveNotice:
        return ownsClaim;
    case MessageType::CharacterProfile:
    case MessageType::PawnVoiceProfile:
    case MessageType::ItemPickupDup:
    case MessageType::RewardDup:
        return senderIsHost ? claimedPlayerId != kInvalidPlayerId : ownsClaim;
    case MessageType::Welcome:
    case MessageType::Pong:
    case MessageType::Reject:
    case MessageType::ReseatPrepare:
    case MessageType::ReseatCommit:
    case MessageType::ReseatRollback:
    case MessageType::StageTransitionBarrier:
    case MessageType::EnemySnapshot:
    case MessageType::DamageApplied:
    case MessageType::EnemyKilled:
    case MessageType::InstancedLootDrop:
    case MessageType::QuestSyncEvent:
    case MessageType::WorldStateSync:
    case MessageType::DialogueEvent:
    case MessageType::VoiceGrant:
        return senderIsHost;
    case MessageType::ActorSnapshot:
    case MessageType::ActionEvent:
    case MessageType::ClimbState:
        return senderIsHost || ownsClaim;
    default: // Unknown types and internal bulk framing cannot reach application dispatch.
        return false;
    }
}

bool isValidReconnectToken(uint64_t token) noexcept {
    return token != 0;
}

uint64_t generateReconnectToken(uint64_t entropy) noexcept {
    uint64_t x = entropy + 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x == 0 ? 1 : x;
}

} // namespace ddcoop
