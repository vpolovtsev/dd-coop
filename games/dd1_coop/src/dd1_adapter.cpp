#include "dd1_adapter.hpp"
#include "dd1_hooks.hpp"
#include "ddcoop/save_guard.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace dd1 {
Dd1CoopAdapter::Dd1CoopAdapter(const wchar_t* executable, const Log& log, SteamBinding steam)
    : log_(log), probe_(log), steam_(steam) {
    std::ifstream input(std::filesystem::path(executable), std::ios::binary | std::ios::ate);
    const std::streamoff length = input.tellg();
    if (length <= 0 || length > 256 * 1024 * 1024) {
        log.write("WARN invalid host file or size. Forwarding only");
        return;
    }
    std::vector<std::byte> bytes(static_cast<size_t>(length));
    if (!input.seekg(0).read(reinterpret_cast<char*>(bytes.data()),
                             static_cast<std::streamsize>(length))) {
        log.write("WARN incomplete host read. Forwarding only");
        return;
    }
    build_.exeSha256 = ddcoop::sha256(bytes);
    const auto hex = ddcoop::toHex(build_.exeSha256);
    verified_ = hex == ddcoop::kDd1ExpectedExeSha256Hex;
    log.write("%s SHA-256 %s", verified_ ? "Verified DDDA" :
              "WARN host mismatch. Forwarding only, zero gameplay hooks.", hex.c_str());
}

namespace {
using Word = std::uintptr_t;
// One adapter drives the verified Steam tick. Serializer and update threads
// outside that scope always validate independently. Cache negative lookups too.
struct FrameCache {
    bool active{};
    std::optional<Word> players, sys, enemies;
    std::array<std::optional<Word>, 4> actors;
    std::optional<std::uint32_t> stage;
    std::array<std::optional<ddcoop::ActorStateSample>, 2> samples;
    struct Region { Word object{}, start{}, size{}; };
    std::array<Region, 16> reads{};
    unsigned next{};
};
thread_local FrameCache frame;

void invalidateFrame() noexcept {
    const bool active = frame.active;
    frame = {};
    frame.active = active;
}

template<class T, class Resolve>
T oncePerFrame(std::optional<T>& cached, Resolve resolve) noexcept {
    if (!frame.active) return resolve();
    if (!cached) cached = resolve();
    return *cached;
}

bool accessible(Word object, Word offset, size_t length, bool writing) noexcept {
    if (!object || offset > UINTPTR_MAX - object) return false;
    const Word address = object + offset;
    if (address % 4 || length > UINTPTR_MAX - address) return false;
    if (frame.active && !writing) {
        for (const auto& region : frame.reads) {
            const Word delta = address - region.start;
            if (region.object == object && delta < region.size && length <= region.size - delta) return true;
        }
    }
    MEMORY_BASIC_INFORMATION region{};
    const auto ptr = reinterpret_cast<const void*>(address);
    const bool valid = VirtualQuery(ptr, &region, sizeof(region)) && region.State == MEM_COMMIT &&
           !(region.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
           (!writing || (region.Protect & PAGE_READWRITE)) &&
           length <= region.RegionSize - (address - reinterpret_cast<Word>(region.BaseAddress));
    if (valid && frame.active && !writing)
        frame.reads[frame.next++ % frame.reads.size()] = {
            object, reinterpret_cast<Word>(region.BaseAddress), region.RegionSize};
    return valid;
}

bool copyBytes(void* destination, const void* source, size_t length) noexcept {
    __try {
        std::memcpy(destination, source, length);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template<class T>
bool readField(Word object, Word offset, T& result) noexcept {
    return accessible(object, offset, sizeof(T), false) &&
           copyBytes(&result, reinterpret_cast<const void*>(object + offset), sizeof(T));
}

Word checkedObject(Word owner, Word offset, Word tableRva) noexcept {
    Word object{}, table{}, again{};
    if (!readField(owner, offset, object) || !readField(object, 0, table) ||
        table != imageBase + tableRva || !readField(owner, offset, again) || object != again) return 0;
    return object;
}

Word playerManager() noexcept {
    return oncePerFrame(frame.players, [] { return checkedObject(imageBase, 0x014FA4EC, 0x0115F8B8); });
}

Word actorAt(unsigned slot) noexcept {
    if (slot >= 4) return 0;
    return oncePerFrame(frame.actors[slot], [slot]() -> Word {
        const Word manager = playerManager();
        const Word actor = checkedObject(manager, 0x99C + 4 * slot, slot ? 0x011E8468 : 0x011E90D0);
        return manager && playerManager() == manager ? actor : 0;
    });
}

// DDDA slot 3: uPlayer 00B55DF2 and uCmc 00B534A2 call the same base
// as uPlayerBase 00C28C30 -> 00FFB130 -> 00EA6A80 -> uCoord 00DECD50.
// 00DECDE8 registers mPos at +40. 00DEAB84..ABAB adds XYZ only.
// 00DECF88 registers mQuat at +50. 00DEABC3..ABEF reads XYZW.
struct Pose {
    ddcoop::Vec3 position;
    std::uint32_t fourthLane;
    ddcoop::Quat rotation;
};
constexpr Word poseOffset = 0x40;
static_assert(offsetof(Pose, rotation) == 0x10 && sizeof(Pose) == 0x20);

bool finite(const ddcoop::Vec3& v) noexcept {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool validRotation(const ddcoop::Quat& q) noexcept {
    const float norm = q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w;
    return std::isfinite(norm) && norm > 0.000001f;
}

bool inRdata(Word table) noexcept {
    return table >= imageBase + 0xF9D000 && table < imageBase + 0x1221000 && !(table & 3);
}

struct MotionFields { std::uint16_t number, flags; };
static_assert(sizeof(MotionFields) == 4);

bool readMotion(Word actor, MotionFields& fields) noexcept {
    Word table{}, again{};
    return readField(actor, motionOffset, table) && inRdata(table) &&
           readField(actor, motionOffset + 4, fields) &&
           readField(actor, motionOffset, again) && again == table;
}

template<class Vitals>
Word readVitals(Word actor, Vitals& vitals) noexcept {
    Word info{}, table{}, method{}, again{};
    if (!readField(actor, 0x3DEC, info) || !readField(info, 0, table) || !inRdata(table) ||
        !readField(table, 0, method) || method < imageBase + textRva ||
        method >= imageBase + textRva + textSize ||
        !readField(info, 0x29C, vitals) || !readField(info, 0, again) || again != table ||
        !readField(actor, 0x3DEC, again) || again != info ||
        !std::isfinite(vitals.hp) || !std::isfinite(vitals.maxHp)) return 0;
    return info;
}

ddcoop::Vec3 difference(ddcoop::Vec3 a, ddcoop::Vec3 b) noexcept {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

float lengthSquared(ddcoop::Vec3 v) noexcept { return v.x*v.x + v.y*v.y + v.z*v.z; }

// Split writes keep +4C untouched even if the game updates that lane concurrently.
bool writePose(Word actor, const ddcoop::Vec3& position, const ddcoop::Quat& q) noexcept {
    if (!validRotation(q) || !finite(position) || !accessible(actor, poseOffset, sizeof(Pose), true))
        return false;
    const float norm = std::sqrt(q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w);
    const ddcoop::Quat rotation{q.x / norm, q.y / norm, q.z / norm, q.w / norm};
    return copyBytes(reinterpret_cast<void*>(actor + poseOffset), &position, sizeof(position)) &&
           copyBytes(reinterpret_cast<void*>(actor + poseOffset + offsetof(Pose, rotation)),
                     &rotation, sizeof(rotation));
}

bool validEnemy(ddcoop::NetId id) noexcept {
    return id.kind == ddcoop::ActorKind::Enemy && id.valid();
}

// The test harness redirects imageBase to the same layout in its private image.
Word enemyManager() noexcept {
    return oncePerFrame(frame.enemies, [] { return checkedObject(imageBase, 0x014FA4B0, 0x0115BC60); });
}

struct EnemyList {
    using Roster = std::array<Word, 1024>;
    Word manager{}, entries{};
    std::uint32_t count{};

    bool load() noexcept {
        manager = enemyManager();
        if (!readField(manager, 0x24, count) || count > std::tuple_size_v<Roster> ||
            !readField(manager, 0x30, entries)) return false;
        return (!count || accessible(entries, 0, count * sizeof(Word), false)) && manager == enemyManager();
    }

    Word at(unsigned i) const noexcept {
        Word actor{};
        return i < count && readField(entries, i * sizeof(Word), actor) ? actor : 0;
    }

    bool copyRoster(Roster& out) const noexcept {
        return !count || copyBytes(out.data(), reinterpret_cast<const void*>(entries), count * sizeof(Word));
    }

    bool stable() const noexcept {
        EnemyList current{};
        return current.load() && current.manager == manager && current.count == count && current.entries == entries;
    }
};

Word liveEnemy(unsigned i) noexcept {
    EnemyList list{};
    return list.load() ? list.at(i) : 0;
}

// uCoord calls uUnit (00DB76E0). "Draw" at 00DB7805 binds getter
// 00DB7540 and setter 00436D50 to bit 11 of +4. Preserve every other bit.
bool setDraw(Word actor, bool draw, bool& previous) noexcept {
    if (!accessible(actor, 4, sizeof(LONG), true) || actorAt(1) != actor) return false;
    __try {
        auto* flags = reinterpret_cast<volatile LONG*>(actor + 4);
        constexpr LONG mask = 0x800;
        previous = ((draw ? InterlockedOr(flags, mask) : InterlockedAnd(flags, ~mask)) & mask) != 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

Word gameSys() noexcept {
    return oncePerFrame(frame.sys, [] { return checkedObject(imageBase, 0x014FA4BC, 0x0115DB00); });
}
std::uint32_t stageNo() noexcept {
    return oncePerFrame(frame.stage, [] {
        std::uint32_t stage{};
        return readField(gameSys(), 0x34, stage) ? stage : 0u;
    });
}
constexpr Word cmc(unsigned index) noexcept { return 0xA7EC0 + index * 0x1660; }
constexpr Word player = 0xA76D0, xpOffset = 0x2C4, dcpOffset = 0x344, goldOffset = 0x348;

// A plausible cPlayerInfo vtable alone cannot distinguish a pawn's HP from
// enemy HP. Exclude the whole party and the registered sSave allocation.
bool outsideSaveRecords(Word address, size_t length) noexcept {
    Word sys{}, save{};
    if (!readField(imageBase, 0x014FA4BC, sys) || !sys || !readField(imageBase, 0x014FA4F8, save)) return false;
    const auto overlaps = [=](std::uint64_t base, Word begin, Word end) {
        return address < base + end && address + length > base + begin;
    };
    return !overlaps(sys, player, cmc(3)) && (!save || !overlaps(save, 0, 0x21B0F0));
}

struct EnemyVitals { float hp, maxHp; };

Word enemyVitals(Word actor, EnemyVitals& vitals) noexcept {
    const Word info = readVitals(actor, vitals);
    if (!info || !outsideSaveRecords(info + 0x29C, sizeof(vitals)) || vitals.hp < 0 || vitals.maxHp <= 0 ||
        vitals.maxHp > 1.e7f || vitals.hp > vitals.maxHp * 1.1f) return 0;
    return info;
}

ddcoop::NetId enemyId(unsigned i) noexcept {
    return {0, ddcoop::ActorKind::Enemy, static_cast<std::uint16_t>(i + 1)};
}

constexpr float kMaxEnemyPairDistance = 30.0f;
constexpr float kMaxEnemyPairDistanceSq = kMaxEnemyPairDistance * kMaxEnemyPairDistance;

// Primary vtable RVA in .rdata uniquely identifies concrete uEnemy subclasses (e.g. uEm0100, uEmWolfBase)
// identically across Host and Guest independently of ASLR or sEnemyManager slot ordering.
bool enemyPoseAndArchetype(Word actor, Pose& pose, std::uint32_t& archetypeId) noexcept {
    Word table{};
    if (!readField(actor, 0, table) || table == imageBase + 0x11E90D0 || table == imageBase + 0x11E8468 ||
        !readField(actor, poseOffset, pose) || !outsideSaveRecords(actor + poseOffset, sizeof(pose)) ||
        !finite(pose.position) || !validRotation(pose.rotation)) return false;
    archetypeId = inRdata(table) ? static_cast<std::uint32_t>(table - imageBase) : 0u;
    return true;
}

bool rosterContains(std::span<const Word> members, Word actor) noexcept {
    return actor != 0 && std::find(members.begin(), members.end(), actor) != members.end();
}

struct PodPatchHeader {
    char magic[4];
    std::uint16_t offset, length;
};
static_assert(sizeof(PodPatchHeader) == 8);

std::uint32_t satAdd(std::uint32_t value, std::uint32_t amount) noexcept {
    return amount > UINT32_MAX - value ? UINT32_MAX : value + amount;
}

struct PawnMetadata {
    std::uint32_t type{}, voice{};
    std::int32_t pitch{};
    std::uint32_t id{};
};

bool readPawn(Word sys, unsigned index, PawnMetadata& pawn) noexcept {
    const Word record = cmc(index);
    BYTE present{};
    // cOnlinePawnInfo is an embedded object, not a numeric ID. 0077AD67
    // registers mNetUniqueId at +4. 00D00D40 checks its type at +3C,
    // 00D00D60 bounds its inline payload at +40 to 60 bytes. Never follow
    // the vptr or the string pointers. ROM ID +94 defaults to -1 (0077B2F2).
    struct NetIdBytes { BYTE type, reserved[3], payload[60]; } net{};
    std::uint32_t rom{};
    if (!readField(sys, record + 4, present) || // mBeFlag, 0043D32A
        !readField(sys, record + 0x7F4, pawn.type) ||
        !readField(sys, record + 0x294, pawn.voice) ||
        !readField(sys, record + 0x298, pawn.pitch) ||
        !readField(sys, record + 0x1550 + 0x40, net) ||
        !readField(sys, record + 0x1550 + 0x94, rom)) return false;
    if (net.type && net.type < 12) {
        // The guard accepts 32-bit IDs. Fold the bounded network identity
        // into a stable local key, independent of pointers and mutable stats.
        pawn.id = net.type;
        for (BYTE b : net.payload) pawn.id = (pawn.id ^ b) * 16777619u;
    } else if (rom != UINT32_MAX) {
        pawn.id = rom;
    }
    // Local pawns without an online/ROM ID need a slot-specific comparison
    // key. Type alone is not unique when both support seats have the same type.
    if (!pawn.id && (present || pawn.type)) pawn.id = (pawn.type << 2) | (index + 1);
    return true;
}

// sGameSys.Player (+A76D0, 0043A394) and Cmc1 share cPlayerInfo.
// Level/Exp 0077F454/0077F49A, mJobPoint getter 0077C340, gold 0077F2D6.
bool progress(Word sys, Word record, std::uint32_t& level, std::uint64_t& xp,
              std::uint32_t& dcp) noexcept {
    std::uint32_t exp{};
    if (!readField(sys, record + 0x700, level) || !readField(sys, record + xpOffset, exp) ||
        !readField(sys, record + dcpOffset, dcp)) return false;
    xp = exp;
    return true;
}
bool validSupportActor(unsigned index, Word actor) noexcept {
    // The actor may have been retired by the native call. Recheck the live
    // slot and class before touching its transform or motion, even on the tick thread.
    const Word manager = checkedObject(imageBase, 0x014FA4EC, 0x0115F8B8);
    std::array<Word, 4> actors{};
    Word table{};
    return index < 2 && actor && readField(manager, 0x99C, actors) && actors[index + 2] == actor &&
           actors[0] != actor && actors[1] != actor && actors[3 - index] != actor &&
           readField(actor, 0, table) && table == imageBase + 0x011E8468;
}
} // namespace

void Dd1CoopAdapter::beginFrameCache() noexcept {
    frame = {};
    frame.active = !swapped_;
}

void Dd1CoopAdapter::endFrameCache() noexcept { frame = {}; }

bool writeSupportPose(unsigned index, Word actor, ddcoop::Vec3 pos, ddcoop::Quat rot) noexcept {
    return validSupportActor(index, actor) && !dd1_hooks::isSaveWriteInProgress() && writePose(actor, pos, rot);
}

bool readSupportPos(unsigned index, Word actor, ddcoop::Vec3& outPos) noexcept {
    return validSupportActor(index, actor) && readField(actor, poseOffset, outPos) && finite(outPos);
}

bool readSupportMotionNo(unsigned index, Word actor, std::uint16_t& outMotionNo) noexcept {
    MotionFields fields{};
    if (!validSupportActor(index, actor) || !readMotion(actor, fields)) return false;
    outMotionNo = fields.number;
    return true;
}

// Exact DDDA.exe uModel::findMotion (VA 0x01057640 / RVA 0x00C57640) ->
// rMotionList::getMotion (VA 0x00E9D310 / RVA 0x00A9D310).
// mpMotionList[16] lives at uModel + 0xDD4; cMotion + 0x134/+0x138 is the per-clip sequence table.
constexpr Word mpMotionListOffset = 0xDD4;

bool hasModelMotion(Word actor, std::uint16_t motionNo, Word* outList = nullptr,
                    std::uint16_t* outCount = nullptr, Word* outData = nullptr) noexcept {
    if (outList) *outList = 0;
    if (outCount) *outCount = 0;
    if (outData) *outData = 0;
    if (!motionNo || motionNo == 0xFFFFu) return false;
    const unsigned bank = (static_cast<unsigned>(motionNo) >> 8) & 0xFu;
    const unsigned clip = static_cast<unsigned>(motionNo) & 0xFFu;
    Word motionList{}, header{}, wordAt4{}, motionData{};
    if (!readField(actor, mpMotionListOffset + bank * 4, motionList) || !motionList) return false;
    if (outList) *outList = motionList;
    if (!readField(motionList, 0x60, header) || !header) return false;
    // Read 4-byte-aligned word at +4 (accessible() requires 4-byte alignment); clipCount is u16 at +6.
    if (!readField(header, 4, wordAt4)) return false;
    const auto clipCount = static_cast<std::uint16_t>(wordAt4 >> 16);
    if (outCount) *outCount = clipCount;
    if (clip >= clipCount) return false;
    if (!readField(header, 8 + clip * 4, motionData) || !motionData) return false;
    if (outData) *outData = motionData;
    return true;
}

bool validateSupportMotion(unsigned index, Word actor, std::uint16_t motionNo) noexcept {
    MotionFields fields{};
    float time{};
    return !dd1_hooks::isSaveWriteInProgress() && validSupportActor(index, actor) &&
           readMotion(actor, fields) && hasModelMotion(actor, motionNo) &&
           readField(actor, motionOffset + 0x40, time) && std::isfinite(time) &&
           accessible(actor, motionOffset + 4, sizeof(fields), true) &&
           accessible(actor, motionOffset + 0x44, sizeof(time), true);
}

bool Dd1CoopAdapter::atSafePoint() const {
    return verified_ && dd1_hooks::gameThreadActive() && !dd1_hooks::isSaveWriteInProgress();
}

ddcoop::CharacterProfileMsg Dd1CoopAdapter::captureLocalProfile(ddcoop::ActorKind kind) {
    using Kind = ddcoop::ActorKind;
    if (!atSafePoint() || swapped_ || !sameParty() || (kind != Kind::Arisen && kind != Kind::MainPawn))
        return {};
    const Word record = kind == Kind::Arisen ? player : cmc(0);
    std::uint32_t level{}, dcp{};
    std::uint64_t xp{};
    // cPlayerInfo::createProperty 0077D980. Signed IDs mJob, mMainWpnId,
    // mSubWpnId, mQuiverId (0077DB65..0077DC1B), then the contiguous
    // gear/hair/beard fields (0077DC99..0077E0D6). Skip +20 entirely.
    std::int32_t job{};
    std::array<std::uint32_t, 3> weapons{};
    Appearance appearance{};
    if (!progress(capturedSys_, record, level, xp, dcp) ||
        !readField(capturedSys_, record + 0x10, job) ||
        !readField(capturedSys_, record + 0x14, weapons) ||
        !readField(capturedSys_, record + kAppearanceOffset, appearance) ||
        !sameParty() || !atSafePoint()) return {};

    ddcoop::CharacterProfileMsg profile{};
    profile.kind = kind;
    profile.level = static_cast<std::uint16_t>(std::min(level, 0xffffu));
    if (job > 0 && job <= UINT16_MAX) profile.vocationId = static_cast<std::uint16_t>(job);
    profile.equipIds.assign(weapons.begin(), weapons.end());
    profile.equipIds.insert(profile.equipIds.end(), appearance.begin(), appearance.end() - 2);
    constexpr PodPatchHeader header{{'D','D','1','P'}, kAppearanceOffset, sizeof(Appearance)};
    static_assert(header.offset + header.length <= kSafeEditCopyBytes && sizeof(header) + header.length <= 512);
    auto& blob = profile.appearanceBlob;
    blob.resize(sizeof(header) + sizeof(appearance));
    std::memcpy(blob.data(), &header, sizeof(header));
    std::memcpy(blob.data() + sizeof(header), appearance.data(), sizeof(appearance));
    return profile;
}

bool Dd1CoopAdapter::applyRemoteProfile(ddcoop::ActorHandle handle, const ddcoop::CharacterProfileMsg& profile) {
    const auto reject = [&](const char* field, unsigned index, unsigned value) {
        if (features_.nativeAppearanceWrites)
            log_.write("event=dd1_profile_rejected handle=%u field=%s index=%u value=0x%08X",
                       static_cast<unsigned>(handle), field, index, value);
        return false;
    };
    for (unsigned i = 0; i < puppets_.size(); ++i) {
        if (!handle || puppets_[i].handle != handle) continue;
        const auto& blob = profile.appearanceBlob;
        const bool tagged = blob.size() >= 4 && !std::memcmp(blob.data(), "DD1P", 4);
        PodPatchHeader header{};
        if (tagged) {
            if (blob.size() < sizeof(header) || blob.size() > 512) return reject("blobSize", i, blob.size());
            std::memcpy(&header, blob.data(), sizeof(header));
            // A peer cannot select another field (including a vptr) even inside the save prefix.
            if (header.offset != kAppearanceOffset) return reject("offset", i, header.offset);
            if (header.length != sizeof(Appearance)) return reject("length", i, header.length);
            if (sizeof(header) + header.length != blob.size()) return reject("blobSize", i, blob.size());
        }
        puppets_[i].profile = profile;
        if (!features_.nativeAppearanceWrites || !tagged || i >= 2 || swapped_ || !atSafePoint() || !sameParty())
            return true;

        const Word record = cmc(i + 1);
        const Word offset = record + header.offset;
        PawnMetadata pawn{};
        Appearance before{}, patch{};
        std::memcpy(patch.data(), blob.data() + sizeof(header), sizeof(patch));
        // DDDA appearance/equip slots pack (slotTag << 24) | itemId (e.g. 0x04000192), or 0xFFFFFFFF empty.
        for (unsigned j = 0; j < patch.size(); ++j) {
            const std::uint32_t v = patch[j];
            const bool validSlot = (v == UINT32_MAX) || ((v & 0x00FF0000u) == 0u && (v >> 24) <= 0x1Fu);
            if (!validSlot) return reject("appearance", j, v);
        }
        if (!readPawn(capturedSys_, i + 1, pawn) || !readField(capturedSys_, offset, before) ||
            !accessible(capturedSys_, offset, sizeof(patch), true)) return reject("access", i, offset);
        if (!slotMutatedByCoop_[i]) {
            if (!readField(capturedSys_, record, canonical_[i])) return reject("canonical", i, record);
            canonicalIds_[i] = pawn.id;
        }
        if (pawn.id != canonicalIds_[i] || !sameParty() || !atSafePoint()) return reject("pawn", i, pawn.id);
        refreshNativeAppearance(i, before);
        auto* destination = reinterpret_cast<void*>(capturedSys_ + offset);
        if (!copyBytes(destination, patch.data(), sizeof(patch))) {
            copyBytes(destination, before.data(), sizeof(before));
            return reject("write", i, offset);
        }
        profileEdits_[i] = patch;
        slotMutatedByCoop_[i] = true;
        log_.write("event=dd1_profile_applied handle=%u slot=%u", static_cast<unsigned>(handle), i);
        return true;
    }
    return reject("handle", static_cast<unsigned>(puppets_.size()), static_cast<unsigned>(handle));
}

void Dd1CoopAdapter::refreshNativeAppearance(unsigned i, const Appearance& current) noexcept {
    // A native gear change supersedes only that field, not the other guest edits.
    if (!profileEdits_[i]) return;
    auto* baseline = canonical_[i].data() + kAppearanceOffset;
    for (unsigned j = 0; j < current.size(); ++j) {
        if (current[j] != (*profileEdits_[i])[j])
            std::memcpy(baseline + j * sizeof(current[j]), &current[j], sizeof(current[j]));
    }
}

bool Dd1CoopAdapter::restoreProfile(unsigned i, bool allowDuringSave) noexcept {
    if (!profileEdits_[i]) return true;
    if (swapped_ || (!allowDuringSave && !atSafePoint()) || !capturedSys_ || gameSys() != capturedSys_) return false;
    const Word offset = cmc(i + 1) + kAppearanceOffset;
    Appearance current{};
    PawnMetadata pawn{};
    if (!readPawn(capturedSys_, i + 1, pawn) || !readField(capturedSys_, offset, current)) return false;
    if (pawn.id == canonicalIds_[i]) {
        refreshNativeAppearance(i, current);
        if (!accessible(capturedSys_, offset, sizeof(current), true) ||
            !copyBytes(reinterpret_cast<void*>(capturedSys_ + offset),
                       canonical_[i].data() + kAppearanceOffset, sizeof(current))) return false;
    }
    profileEdits_[i].reset();
    slotMutatedByCoop_[i] = false;
    return true;
}

ddcoop::ActorStateSample Dd1CoopAdapter::sampleLocal(ddcoop::NetId id) {
    if (!atSafePoint() || !id.valid() || id.index ||
        (id.kind != ddcoop::ActorKind::Arisen && id.kind != ddcoop::ActorKind::MainPawn)) return {};
    const unsigned slot = id.kind == ddcoop::ActorKind::Arisen ? 0u : 1u;
    if (frame.active && frame.samples[slot]) return *frame.samples[slot];
    const Word actor = actorAt(slot);
    Pose pose{};
    struct Vitals { float hp, maxHp, whiteHp, stamina; } vitals{};
    if (!readField(actor, poseOffset, pose) || !finite(pose.position) || !validRotation(pose.rotation) ||
        !readVitals(actor, vitals) || !std::isfinite(vitals.stamina)) {
        movement_[slot] = {};
        return {};
    }
    MotionFields motion{};
    const bool hasMotion = readMotion(actor, motion);
    if (slot == 0) {
        static bool loggedPlayerMotion = false;
        static std::uint16_t loggedLastMot = 0xFFFFu;
        if (!loggedPlayerMotion || (hasMotion && motion.number != loggedLastMot && motion.number != 0)) {
            loggedPlayerMotion = true;
            loggedLastMot = motion.number;
            Word rawTable{}, count{}, entries{};
            float time{};
            readField(actor, motionOffset, rawTable);
            readField(actor, motionOffset + 0x134, count);
            readField(actor, motionOffset + 0x138, entries);
            readField(actor, motionOffset + 0x40, time);
            log_.write("event=dd1_motion_diag slot=0 has=%u tableRva=0x%08X mot=%u flags=0x%04X count=%u entries=0x%08X time=%.2f",
                       hasMotion ? 1u : 0u,
                       rawTable >= imageBase ? (rawTable - imageBase) : rawTable,
                       motion.number, motion.flags, count, entries, time);
        }
    }
    if (actorAt(slot) != actor) return {};
    ddcoop::ActorStateSample result{};
    result.areaId = stageNo();
    result.position = pose.position;
    result.rotation = pose.rotation;
    result.flags |= 1;
    result.hp = vitals.hp;
    result.maxHp = vitals.maxHp;
    result.stamina = vitals.stamina;
    if (hasMotion) result.activeActionId = motion.number;
    const auto now = GetTickCount64();
    auto& prev = movement_[slot];
    if (actor == prev.actor) {
        const auto delta = difference(result.position, prev.position);
        // World status, voice and the runner may sample the same frame.
        if (now == prev.timeMs && !lengthSquared(delta)) {
            result.velocity = prev.velocity;
        } else {
            const float dt = std::clamp(static_cast<float>(now - prev.timeMs) * .001f, .005f, 1.f);
            const float distance = std::sqrt(lengthSquared(delta));
            if (std::isfinite(distance) && distance > 0.f) {
                const float scale = std::min(1.f / dt, 50.f / distance);
                result.velocity = {delta.x * scale, delta.y * scale, delta.z * scale};
            }
        }
    }
    prev = {actor, now, result.position, result.velocity};
    const auto v = result.velocity;
    const float horizontal = v.x*v.x + v.z*v.z;
    result.locomotionState = std::abs(v.y) > 1.2f ? 3u : horizontal >= 16.f ? 2u : horizontal > .01f ? 1u : 0u;
    if (frame.active) frame.samples[slot] = result;
    return result;
}

std::uint64_t Dd1CoopAdapter::liveMotionWrites() const noexcept {
    return liveMotionWrites_.load(std::memory_order_relaxed) + dd1_hooks::telemetry().motionWrites;
}

Dd1CoopAdapter::WorldStatus Dd1CoopAdapter::worldStatus() {
    WorldStatus status{};
    status.local = sampleLocal({1, ddcoop::ActorKind::Arisen, 0});
    status.localStageNo = stageNo();
    for (unsigned i = 0; i < puppets_.size(); ++i) {
        auto& puppet = puppets_[i];
        if (!puppet.handle) continue;
        if (i < 2 && !actorAt(2 + i)) unbind(i, BindingState::MissingSupportPawn);
        const float hp = std::isfinite(puppet.state.hp) ? std::max(0.f, puppet.state.hp) : 0.f;
        const float maxHp = std::isfinite(puppet.state.maxHp) ? std::max(0.f, puppet.state.maxHp) : 0.f;
        const bool downed = hp <= 0.0f && maxHp > 0.0f;
        status.remotePuppets.push_back({puppet.profile.displayName, puppet.bindingState,
                                        puppet.state.areaId, puppet.distanceMeters,
                                        hp, maxHp, downed});
    }
    status.mainPawnPresent = actorAt(1) != 0;
    status.mainPawnParkedLive = mainPawnParkedLive_ && status.mainPawnPresent;
    status.supportPawnsCount = (actorAt(2) ? 1u : 0u) + (actorAt(3) ? 1u : 0u);
    status.liveTransformWrites = liveTransformWrites_;
    status.liveMotionWrites = liveMotionWrites();
    const auto& extra = puppets_[2];
    status.extraPuppetActive = extra.handle != ddcoop::kInvalidActorHandle;
    status.extraPuppetPos = extra.state.position;
    status.extraPuppetName = extra.profile.displayName;
    return status;
}

ddcoop::ActorHandle Dd1CoopAdapter::spawnPuppet(const ddcoop::CharacterProfileMsg& profile,
                                               ddcoop::LocalEngineSlot seat) {
    using Slot = ddcoop::LocalEngineSlot;
    if (!dd1_hooks::hooksArmed() || seat < Slot::E2_SupportPawn1 || seat > Slot::X_ExtraPuppet ||
        !nextHandle_) return ddcoop::kInvalidActorHandle;
    auto& puppet = puppets_[static_cast<unsigned>(seat) - static_cast<unsigned>(Slot::E2_SupportPawn1)];
    if (puppet.handle) return ddcoop::kInvalidActorHandle;
    puppet.profile = profile;
    puppet.handle = nextHandle_++;
    refreshSuppression();
    return puppet.handle;
}

void Dd1CoopAdapter::despawnPuppet(ddcoop::ActorHandle handle) {
    for (unsigned i = 0; i < puppets_.size(); ++i) {
        auto& puppet = puppets_[i];
        if (handle && puppet.handle == handle) {
            if (i < 2) {
                dd1_hooks::setPuppetPose(i, {});
                restoreProfile(i);
            }
            puppet = {};
            refreshSuppression();
            return;
        }
    }
}

Word Dd1CoopAdapter::writableSupport(unsigned i) const noexcept {
    if (i >= 2 || !atSafePoint() || swapped_) return 0;
    const unsigned slot = 2 + i;
    const Word actor = actorAt(slot);
    if (!actor || actor == actorAt(0) || actor == actorAt(1) ||
        actor == actorAt(3 - i) || !sameParty() || actorAt(slot) != actor || !atSafePoint()) return 0;
    return actor;
}

void Dd1CoopAdapter::unbind(unsigned i, BindingState reason) noexcept {
    auto& puppet = puppets_[i];
    if (i < 2) dd1_hooks::setPuppetPose(i, {});
    puppet.boundActor = puppet.motionActor = 0;
    puppet.bindingState = reason;
    puppet.distanceMeters = 0;
}

bool Dd1CoopAdapter::acceptPose(unsigned i, ddcoop::Vec3 position, std::uint32_t area) {
    auto& puppet = puppets_[i];
    const auto stage = stageNo();
    if (area && stage && area != stage) {
        unbind(i, BindingState::DifferentArea);
        return false;
    }
    const auto local = sampleLocal({1, ddcoop::ActorKind::Arisen, 0});
    const float distance = std::sqrt(lengthSquared(difference(position, local.position)));
    if (!(local.flags & 1) || !std::isfinite(distance) || (!area && distance > 250.f)) {
        unbind(i, BindingState::WaitingForPose);
        return false;
    }
    puppet.distanceMeters = distance;
    return true;
}

void Dd1CoopAdapter::applyState(ddcoop::ActorHandle handle, const ddcoop::ActorStateSample& sample) {
    if (!canonicalValid_ || swapped_ || !atSafePoint()) return;
    // The runner has already interpolated this pose for the render tick.
    for (unsigned i = 0; i < puppets_.size(); ++i) {
        if (!handle || puppets_[i].handle != handle) continue;
        auto& puppet = puppets_[i];
        auto p = sample.position;
        if (!(sample.flags & 1) || !validRotation(sample.rotation) || !finite(p))
            return unbind(i, BindingState::WaitingForPose);
        puppet.state = sample;
        if (!acceptPose(i, p, sample.areaId)) return;
        if (puppet.climbing) {
            if (!climbPosition(puppet.climbTarget, puppet.climbOffset, p))
                return unbind(i, BindingState::WaitingForPose);
            if (!acceptPose(i, p, sample.areaId)) return;
        }
        puppet.state.position = p;
        if (i >= 2) return; // X has no physical support seat.
        const Word actor = writableSupport(i);
        if (!actor) return unbind(i, actorAt(2 + i) ? BindingState::WaitingForPose : BindingState::MissingSupportPawn);
        if ((!puppet.climbing && !p.x && !p.y && !p.z) || !writePose(actor, p, sample.rotation))
            return unbind(i, BindingState::WaitingForPose);
        ++liveTransformWrites_;
        puppet.boundActor = actor;
        puppet.bindingState = BindingState::Bound;
        const auto action = sample.activeActionId;
        const bool applyMotion = features_.nativeMotionWrites && action > 0 && action < 0xFFFFu;
        dd1_hooks::setPuppetPose(i, {actor, p, sample.rotation, true,
                                     applyMotion ? static_cast<std::uint16_t>(action) : std::uint16_t{0}, applyMotion});
        if (!applyMotion || (actor == puppet.motionActor && action == puppet.lastAppliedMotion)) return;
        // uModel::findMotion (01057640) -> rMotionList::getMotion (00E9D310).
        MotionFields fields{};
        Word motionList{}, motionData{};
        std::uint16_t clipCount{};
        float time{};
        const auto motionNo = static_cast<std::uint16_t>(action);
        const bool hasMot = readMotion(actor, fields);
        const bool hasClip = hasMot && hasModelMotion(actor, motionNo, &motionList, &clipCount, &motionData);
        const bool hasTime = hasClip && readField(actor, motionOffset + 0x40, time) && std::isfinite(time);
        const bool accFields = hasTime && accessible(actor, motionOffset + 4, sizeof(fields), true);
        const bool accTime = accFields && accessible(actor, motionOffset + 0x44, sizeof(time), true);
        if (!accTime || actorAt(i + 2) != actor || !atSafePoint()) {
            static unsigned failLogs = 0;
            if (failLogs < 8) {
                ++failLogs;
                log_.write("event=dd1_motion_validate_fail action=%u bank=%u clip=%u has=%u list=0x%08X clipCount=%u data=0x%08X time=%.2f accFields=%u accTime=%u",
                           static_cast<unsigned>(motionNo),
                           (static_cast<unsigned>(motionNo) >> 8) & 0xFu,
                           static_cast<unsigned>(motionNo) & 0xFFu,
                           hasMot ? 1u : 0u, motionList, static_cast<unsigned>(clipCount),
                           motionData, time, accFields ? 1u : 0u, accTime ? 1u : 0u);
            }
            return;
        }
        // setMotionNo (010570B0) preserves existing bits including a latched 0x100.
        fields.number = static_cast<std::uint16_t>(action);
        fields.flags |= 0x0002;
        if (time != 0.f) fields.flags |= 0x0100;
        if (copyBytes(reinterpret_cast<void*>(actor + motionOffset + 4), &fields, sizeof(fields)) &&
            copyBytes(reinterpret_cast<void*>(actor + motionOffset + 0x44), &time, sizeof(time))) {
            puppet.motionActor = actor;
            puppet.lastAppliedMotion = fields.number;
            ++liveMotionWrites_;
        }
        return;
    }
}

// Observe the zero/nonzero edge without replacing a guest's enemy bindings.
bool Dd1CoopAdapter::hasActiveEnemies() const noexcept {
    EnemyList list{};
    if (!atSafePoint() || !list.load()) return false;
    for (unsigned i = 0; i < std::min(list.count, enemyLimit); ++i) {
        const Word actor = list.at(i);
        Pose pose{};
        if (readField(actor, poseOffset, pose) && finite(pose.position) &&
            validRotation(pose.rotation) && list.at(i) == actor) return true;
    }
    return false;
}

bool Dd1CoopAdapter::sampleHostEnemies(std::vector<ddcoop::EnemySnapshotMsg>& out) {
    out.clear();
    if (!features_.enemySyncEnabled || !atSafePoint()) return false;
    struct SampledHostEnemy {
        Word actor{};
        std::uint32_t archetypeId{};
    };
    std::array<SampledHostEnemy, enemyLimit> sampled{};
    EnemyList list{};
    if (!list.load()) {
        for (unsigned i = 0; i < enemyLimit; ++i) unbindEnemy(enemyId(i));
        return false;
    }
    for (unsigned i = 0; i < std::min(list.count, enemyLimit); ++i) {
        const Word actor = list.at(i);
        Pose pose{};
        std::uint32_t archetypeId{};
        if (!enemyPoseAndArchetype(actor, pose, archetypeId)) continue;
        ddcoop::EnemySnapshotMsg snap{};
        snap.enemyNetId = enemyId(i);
        snap.archetypeId = archetypeId;
        snap.position = pose.position;
        snap.rotation = pose.rotation;
        snap.flags = 1;
        EnemyVitals vitals{};
        if (enemyVitals(actor, vitals)) {
            snap.hp = vitals.hp;
            snap.maxHp = vitals.maxHp;
            if (vitals.hp <= 0.f) snap.flags = 0;
        }
        if (list.at(i) != actor) continue;
        out.push_back(snap);
        sampled[i] = {actor, archetypeId};
    }
    if (!atSafePoint() || !list.stable()) {
        sampled = {};
        out.clear();
    }
    for (unsigned i = 0; i < enemyLimit; ++i) {
        if (sampled[i].actor) bindEnemy(enemyId(i), sampled[i].actor, sampled[i].archetypeId);
        else unbindEnemy(enemyId(i));
    }
    return !out.empty();
}

void Dd1CoopAdapter::unbindEnemy(ddcoop::NetId id) noexcept {
    enemyInterp_.remove(id);
    const auto it = boundEnemies_.find(id);
    if (it == boundEnemies_.end()) return;
    if (const auto rev = actorToEnemyNetId_.find(it->second.actor);
        rev != actorToEnemyNetId_.end() && rev->second == id) {
        actorToEnemyNetId_.erase(rev);
    }
    boundEnemies_.erase(it);
}

void Dd1CoopAdapter::bindEnemy(ddcoop::NetId id, Word actor, std::uint32_t archetypeId) {
    if (!actor) {
        unbindEnemy(id);
        return;
    }
    if (const auto existing = boundEnemies_.find(id); existing != boundEnemies_.end()) {
        if (existing->second.actor == actor) {
            existing->second.archetypeId = archetypeId;
            return;
        }
        unbindEnemy(id);
    }
    if (const auto rev = actorToEnemyNetId_.find(actor); rev != actorToEnemyNetId_.end()) {
        unbindEnemy(rev->second);
    }
    boundEnemies_[id] = BoundEnemy{actor, archetypeId};
    actorToEnemyNetId_[actor] = id;
}

bool Dd1CoopAdapter::nativeKillCredited(ddcoop::NetId id) const {
    const auto it = boundEnemies_.find(id);
    return it != boundEnemies_.end() && it->second.nativeKillObserved;
}

bool Dd1CoopAdapter::applyEnemySnapshot(const ddcoop::EnemySnapshotMsg& snap) {
    if (!features_.enemySyncEnabled) return true;
    const auto id = snap.enemyNetId;
    if (!atSafePoint() || !validEnemy(id) || !finite(snap.position) || !finite(snap.velocity) ||
        !validRotation(snap.rotation) || !std::isfinite(snap.hp) || !std::isfinite(snap.maxHp)) return false;
    if (mirroredEnemies_.size() >= ddcoop::EnemyInterpolationRegistry::kDefaultMaxEnemies &&
        !mirroredEnemies_.contains(id)) {
        mirroredEnemies_.erase(mirroredEnemies_.begin());
    }
    mirroredEnemies_[id] = snap;

    const ddcoop::SimTick effectiveTick = snap.tick ? snap.tick : 1u;
    EnemyList list{};
    EnemyList::Roster roster{};
    if (!list.load() || !list.copyRoster(roster)) {
        unbindEnemy(id);
        return true;
    }
    const unsigned activeCount = std::min<unsigned>(list.count, enemyLimit);
    const auto members = std::span(roster).first(activeCount);

    if (const auto existing = boundEnemies_.find(id); existing != boundEnemies_.end()) {
        const Word mapped = existing->second.actor;
        Pose curPose{};
        std::uint32_t curArch{};
        if (!rosterContains(members, mapped) || !enemyPoseAndArchetype(mapped, curPose, curArch) ||
            curArch != snap.archetypeId || !list.stable()) {
            // Drop stale bindings without immediately hijacking a replacement on this tick.
            unbindEnemy(id);
            return true;
        }
        existing->second.archetypeId = curArch;
        enemyInterp_.push(snap, effectiveTick);
        if (!existing->second.hasAppliedFirstPose) {
            ddcoop::InterpolatedPose interp{};
            if (enemyInterp_.sample(id, effectiveTick, interp) && interp.valid && atSafePoint() && list.stable() &&
                writePose(mapped, interp.position, interp.rotation)) {
                existing->second.hasAppliedFirstPose = true;
            }
        }
        return true;
    }

    // Do not freshly pair a dead enemy snapshot to a living local enemy.
    if ((snap.flags & 1u) == 0u || (snap.maxHp > 0.f && snap.hp <= 0.f)) return true;

    Word bestActor{};
    float bestDistSq = kMaxEnemyPairDistanceSq;
    for (unsigned idx = 0; idx < activeCount; ++idx) {
        const Word candidate = roster[idx];
        if (!candidate || std::find(roster.begin(), roster.begin() + idx, candidate) != roster.begin() + idx)
            continue;
        if (actorToEnemyNetId_.contains(candidate)) continue;
        Pose candPose{};
        std::uint32_t candArch{};
        if (!enemyPoseAndArchetype(candidate, candPose, candArch) || candArch != snap.archetypeId) continue;
        EnemyVitals vitals{};
        if (enemyVitals(candidate, vitals) && vitals.hp <= 0.f) continue;
        const float distSq = lengthSquared(difference(candPose.position, snap.position));
        if (!std::isfinite(distSq) || distSq > bestDistSq) continue;
        bestDistSq = distSq;
        bestActor = candidate;
    }
    if (!bestActor || !list.stable() || !atSafePoint()) return true;

    bindEnemy(id, bestActor, snap.archetypeId);
    enemyInterp_.push(snap, effectiveTick);
    ddcoop::InterpolatedPose interp{};
    if (enemyInterp_.sample(id, effectiveTick, interp) && interp.valid && atSafePoint() && list.stable() &&
        writePose(bestActor, interp.position, interp.rotation)) {
        boundEnemies_[id].hasAppliedFirstPose = true;
    }
    return true;
}

void Dd1CoopAdapter::tickEnemyInterpolation(double renderTick) {
    if (!features_.enemySyncEnabled || !atSafePoint() || swapped_ || boundEnemies_.empty()) return;
    EnemyList list{};
    EnemyList::Roster roster{};
    if (!list.load() || !list.copyRoster(roster)) return;
    const auto members = std::span(roster).first(std::min<unsigned>(list.count, enemyLimit));
    std::vector<ddcoop::NetId> stale;
    for (auto& [id, bound] : boundEnemies_) {
        Pose curPose{};
        std::uint32_t curArch{};
        if (!rosterContains(members, bound.actor) || !enemyPoseAndArchetype(bound.actor, curPose, curArch) ||
            curArch != bound.archetypeId) {
            stale.push_back(id);
            continue;
        }
        ddcoop::InterpolatedPose interp{};
        if (!enemyInterp_.sampleFractional(id, renderTick, interp) || !interp.valid) continue;
        if (!atSafePoint() || !list.stable()) return;
        if (writePose(bound.actor, interp.position, interp.rotation)) {
            bound.hasAppliedFirstPose = true;
        }
    }
    for (const auto& id : stale) unbindEnemy(id);
}

bool Dd1CoopAdapter::applyHostEnemyHitDelta(ddcoop::NetId enemyNetId, float damage, float& outNewHp) {
    if (!features_.combatSyncEnabled || !atSafePoint() || swapped_ || !sameParty() ||
        !validEnemy(enemyNetId) || !std::isfinite(damage) || damage <= 0.f) return false;
    if (enemyNetId.ownerPlayerId || !enemyNetId.index || enemyNetId.index > enemyLimit) return false;
    const auto it = boundEnemies_.find(enemyNetId);
    if (it == boundEnemies_.end() || !it->second.actor) return false;
    const unsigned slot = enemyNetId.index - 1u;
    const Word actor = it->second.actor;
    if (liveEnemy(slot) != actor) return false;
    Pose curPose{};
    std::uint32_t curArch{};
    if (!enemyPoseAndArchetype(actor, curPose, curArch) || curArch != it->second.archetypeId) return false;
    EnemyVitals vitals{};
    const Word info = enemyVitals(actor, vitals);
    if (!info || !accessible(info, 0x29C, sizeof(float), true)) return false;
    const float newHp = std::max(0.f, vitals.hp - damage);
    if (!std::isfinite(newHp) || liveEnemy(slot) != actor || !atSafePoint() ||
        !copyBytes(reinterpret_cast<void*>(info + 0x29C), &newHp, sizeof(newHp))) return false;
    outNewHp = newHp;
    it->second.lastSyncedHp = newHp;
    if (vitals.hp > 0.f && newHp <= 0.f) it->second.syncedLethal = true;
    if (const auto mirror = mirroredEnemies_.find(enemyNetId); mirror != mirroredEnemies_.end()) {
        mirror->second.hp = newHp;
        if (newHp <= 0.f) mirror->second.flags &= 0xfeu;
    }
    log_.write("event=dd1_host_enemy_hit_delta target=%u dmg=%.1f liveBefore=%.1f newHp=%.1f",
               static_cast<unsigned>(enemyNetId.index), damage, vitals.hp, newHp);
    return true;
}

bool Dd1CoopAdapter::applyDamageApplied(const ddcoop::DamageAppliedMsg& dmg) {
    if (!features_.enemySyncEnabled) return true;
    if (!atSafePoint() || !validEnemy(dmg.targetNetId) || !std::isfinite(dmg.appliedDamage) ||
        !std::isfinite(dmg.newHp)) return false;
    const float hp = std::max(0.f, dmg.newHp);
    const auto mirror = mirroredEnemies_.find(dmg.targetNetId);
    if (mirror != mirroredEnemies_.end()) {
        mirror->second.hp = hp;
        if (!hp) mirror->second.flags &= 0xfeu;
    }
    const auto boundIt = boundEnemies_.find(dmg.targetNetId);
    if (boundIt != boundEnemies_.end() && !swapped_ && sameParty()) {
        const Word actor = boundIt->second.actor;
        EnemyList list{};
        EnemyList::Roster roster{};
        Pose curPose{};
        std::uint32_t curArch{};
        if (actor && list.load() && list.copyRoster(roster) &&
            rosterContains(std::span(roster).first(std::min<unsigned>(list.count, enemyLimit)), actor) &&
            enemyPoseAndArchetype(actor, curPose, curArch) && curArch == boundIt->second.archetypeId) {
            EnemyVitals vitals{};
            const Word info = enemyVitals(actor, vitals);
            if (info && accessible(info, 0x29C, sizeof(hp), true) && list.stable() &&
                atSafePoint() && copyBytes(reinterpret_cast<void*>(info + 0x29C), &hp, sizeof(hp))) {
                boundIt->second.lastSyncedHp = hp;
                if (hp <= 0.f) boundIt->second.syncedLethal = true;
            }
        }
    }
    log_.write("event=dd1_damage_applied target=%u dmg=%.1f newHp=%.1f",
               static_cast<unsigned>(dmg.targetNetId.index), dmg.appliedDamage, hp);
    return true;
}

bool Dd1CoopAdapter::applyEnemyKilled(ddcoop::NetId enemyNetId) {
    if (!validEnemy(enemyNetId)) return false;
    if (!features_.enemySyncEnabled) {
        unbindEnemy(enemyNetId);
        mirroredEnemies_.erase(enemyNetId);
        return true;
    }
    if (!atSafePoint() || swapped_) return false;
    bool paired = false;
    bool zeroed = false;
    if (const auto it = boundEnemies_.find(enemyNetId); it != boundEnemies_.end() && it->second.actor) {
        paired = true;
        const Word actor = it->second.actor;
        const std::uint32_t expectedArch = it->second.archetypeId;
        EnemyList list{};
        EnemyList::Roster roster{};
        Pose curPose{};
        std::uint32_t curArch{};
        if (sameParty() && list.load() && list.copyRoster(roster) &&
            rosterContains(std::span(roster).first(std::min<unsigned>(list.count, enemyLimit)), actor) &&
            enemyPoseAndArchetype(actor, curPose, curArch) && curArch == expectedArch) {
            EnemyVitals vitals{};
            const Word info = enemyVitals(actor, vitals);
            constexpr float kZeroHp = 0.0f;
            if (info && accessible(info, 0x29C, sizeof(kZeroHp), true) && list.stable() && atSafePoint() &&
                copyBytes(reinterpret_cast<void*>(info + 0x29C), &kZeroHp, sizeof(kZeroHp))) {
                zeroed = true;
            }
        }
    }
    unbindEnemy(enemyNetId);
    mirroredEnemies_.erase(enemyNetId);
    log_.write("event=dd1_enemy_killed target=%u paired=%d zeroed=%d",
               static_cast<unsigned>(enemyNetId.index), paired ? 1 : 0, zeroed ? 1 : 0);
    return true;
}

void Dd1CoopAdapter::resetCombat() noexcept {
    prevHostEnemies_ = {};
    lastPlayerPos_.reset();
    lastEnemyManager_ = 0;
    boundEnemies_.clear();
    actorToEnemyNetId_.clear();
    enemyInterp_.clear();
    mirroredEnemies_.clear();
}

Dd1CoopAdapter::CombatTickSample Dd1CoopAdapter::sampleCombat(bool host, const ddcoop::ActorStateSample& local) {
    CombatTickSample result{};
    if (!atSafePoint() || swapped_) return result;
    if (!(local.flags & 1) || !finite(local.position) || !validRotation(local.rotation) || !sameParty() ||
        (lastPlayerPos_ && lengthSquared(difference(local.position, *lastPlayerPos_)) > 80.f * 80.f)) {
        resetCombat();
        return result;
    }
    lastPlayerPos_ = local.position;
    EnemyList list{};
    // Only a successfully read roster (including a real zero count) proves
    // disappearance. Check the entire list in case an actor moved past slot 32.
    EnemyList::Roster roster{};
    if (!list.load() || (lastEnemyManager_ && lastEnemyManager_ != list.manager) || !list.copyRoster(roster)) {
        resetCombat();
        return result;
    }
    lastEnemyManager_ = list.manager;
    const auto members = std::span(roster).first(list.count);
    const auto activeMembers = std::span(roster).first(std::min<unsigned>(list.count, enemyLimit));
    decltype(prevHostEnemies_) current{};
    float nearest = 3.5f * 3.5f;
    if (host) {
        const unsigned scanCount = std::min<unsigned>(list.count, enemyLimit);
        for (unsigned i = 0; i < enemyLimit; ++i) {
            const auto id = enemyId(i);
            const Word actor = i < scanCount ? roster[i] : 0u;
            if (const auto it = boundEnemies_.find(id); it != boundEnemies_.end() && it->second.actor != actor) {
                unbindEnemy(id);
            }
            if (!actor || std::find(roster.begin(), roster.begin() + i, actor) != roster.begin() + i) continue;
            auto& next = current[i];
            // Keep the last known HP and pose if a dying actor loses its
            // transform before leaving the roster, even across slot moves.
            const auto old = std::ranges::find(prevHostEnemies_, actor, &HostEnemy::actor);
            if (old != prevHostEnemies_.end()) next = *old;
            Pose pose{};
            std::uint32_t archetypeId{};
            if (!enemyPoseAndArchetype(actor, pose, archetypeId)) continue;
            // Combat can observe a new actor between host snapshots.
            bindEnemy(id, actor, archetypeId);
            auto& bound = boundEnemies_[id];
            EnemyVitals vitals{};
            const bool hasHp = enemyVitals(actor, vitals) != 0;
            if (hasHp) {
                if (next.hadHp && next.lastHp > 0 && vitals.hp <= 0) {
                    if (!bound.syncedLethal) bound.nativeKillObserved = true;
                    result.kills.push_back({id, next.maxHp, next.lastPos});
                }
                next.lastHp = vitals.hp;
                next.maxHp = vitals.maxHp;
                next.hadHp = true;
            }
            next.actor = actor;
            next.lastPos = pose.position;
            if (!local.activeActionId || (hasHp && vitals.hp <= 0)) continue;
            const auto offset = difference(local.position, pose.position);
            const float horizontal = offset.x * offset.x + offset.z * offset.z;
            if (finite(offset) && offset.y > 1.2f && horizontal <= nearest) {
                nearest = horizontal;
                result.climbTarget = id;
                result.climbOffset = offset;
            }
        }
    } else {
        std::vector<ddcoop::NetId> stale;
        for (auto& [id, bound] : boundEnemies_) {
            Pose pose{};
            std::uint32_t curArch{};
            if (!rosterContains(activeMembers, bound.actor) || !enemyPoseAndArchetype(bound.actor, pose, curArch) ||
                curArch != bound.archetypeId) {
                stale.push_back(id);
                continue;
            }
            EnemyVitals vitals{};
            const bool hasHp = enemyVitals(bound.actor, vitals) != 0;
            if (hasHp) {
                auto& synced = bound.lastSyncedHp;
                auto& observed = bound.prevObservedGuestHp;
                if (observed && *observed > 0.f && vitals.hp <= 0.f && !bound.syncedLethal)
                    bound.nativeKillObserved = true;
                const float delta = synced.value_or(observed.value_or(vitals.hp)) - vitals.hp;
                synced.reset();
                observed = vitals.hp;
                if (delta > .5f) result.hits.push_back({id, delta, pose.position});
            }
            if (!local.activeActionId || (hasHp && vitals.hp <= 0)) continue;
            const auto offset = difference(local.position, pose.position);
            const float horizontal = offset.x * offset.x + offset.z * offset.z;
            if (finite(offset) && offset.y > 1.2f && horizontal <= nearest) {
                nearest = horizontal;
                result.climbTarget = id;
                result.climbOffset = offset;
            }
        }
        for (const auto& id : stale) unbindEnemy(id);
    }
    EnemyList::Roster check;
    if (!list.stable() || !list.copyRoster(check) || !std::equal(members.begin(), members.end(), check.begin()) ||
        !sameParty() || !atSafePoint()) {
        resetCombat();
        return {};
    }
    if (host) {
        // H3: Never treat roster disappearance/despawn as a kill (only observed HP >0 -> <=0).
        prevHostEnemies_ = current;
    }
    return result;
}

bool Dd1CoopAdapter::climbPosition(ddcoop::NetId target, ddcoop::Vec3 offset, ddcoop::Vec3& result) const {
    ddcoop::Vec3 position{};
    const auto it = mirroredEnemies_.find(target);
    if (it != mirroredEnemies_.end()) {
        position = it->second.position;
    } else {
        const auto bound = boundEnemies_.find(target);
        if (bound == boundEnemies_.end() || !bound->second.actor) return false;
        EnemyList list{};
        EnemyList::Roster roster{};
        if (!list.load() || !list.copyRoster(roster) ||
            !rosterContains(std::span(roster).first(std::min<unsigned>(list.count, enemyLimit)), bound->second.actor) ||
            !readField(bound->second.actor, poseOffset, position)) return false;
    }
    result = {position.x + offset.x, position.y + offset.y, position.z + offset.z};
    return finite(result);
}

bool Dd1CoopAdapter::applyClimbState(ddcoop::ActorHandle handle, const ddcoop::ClimbStateMsg& climb) {
    if (!features_.combatSyncEnabled) return true;
    if (!atSafePoint() || !validEnemy(climb.targetEnemyNetId) || !finite(climb.localOffset)) return false;
    if (handle == ddcoop::kInvalidActorHandle) return true; // Local climber is engine-controlled.
    for (unsigned i = 0; i < puppets_.size(); ++i) {
        auto& puppet = puppets_[i];
        if (puppet.handle != handle) continue;
        if (climb.attached) {
            ddcoop::Vec3 position{};
            if (!climbPosition(climb.targetEnemyNetId, climb.localOffset, position)) return false;
            if (!acceptPose(i, position, puppet.state.areaId)) return false;
            if (i < 2) {
                const Word actor = writableSupport(i);
                if (!actor || !accessible(actor, poseOffset, sizeof(position), true) ||
                    !copyBytes(reinterpret_cast<void*>(actor + poseOffset), &position, sizeof(position))) {
                    unbind(i, actorAt(2 + i) ? BindingState::WaitingForPose : BindingState::MissingSupportPawn);
                    return false;
                }
                if (actor == puppet.boundActor) {
                    const auto action = puppet.state.activeActionId;
                    const bool applyMotion = features_.nativeMotionWrites && action > 0 && action <= UINT16_MAX;
                    dd1_hooks::setPuppetPose(i, {actor, position, puppet.state.rotation, true,
                                                 applyMotion ? static_cast<std::uint16_t>(action) : std::uint16_t{0},
                                                 applyMotion});
                }
                ++liveTransformWrites_;
            }
            puppet.state.position = position;
        }
        puppet.climbing = climb.attached;
        puppet.climbTarget = climb.targetEnemyNetId;
        puppet.climbOffset = climb.localOffset;
        return true;
    }
    return false;
}

void Dd1CoopAdapter::refreshSuppression() noexcept {
    const bool active = atSafePoint();
    const Word main = active ? actorAt(1) : 0;
    if (main && savedMainDraw_.first != main) savedMainDraw_ = {0, true};
    bool previous{};
    mainPawnParkedLive_ = false;
    if (main && parkedMainPawn_) {
        if (setDraw(main, false, previous)) {
            if (!savedMainDraw_.first) savedMainDraw_ = {main, previous};
            mainPawnParkedLive_ = true;
        }
    } else if (main && savedMainDraw_.first == main && setDraw(main, savedMainDraw_.second, previous)) {
        savedMainDraw_ = {0, true};
    }
    dd1_hooks::setSuppressedMain(mainPawnParkedLive_ ? main : 0);
    if (!active) return;
    for (unsigned i = 0; i < 2; ++i) {
        auto& puppet = puppets_[i];
        if (!puppet.handle) continue;
        const Word actor = actorAt(2 + i);
        if (!actor) {
            if (puppet.bindingState != BindingState::MissingSupportPawn) unbind(i, BindingState::MissingSupportPawn);
        } else if (puppet.state.areaId && stageNo() && puppet.state.areaId != stageNo()) {
            if (puppet.bindingState != BindingState::DifferentArea) unbind(i, BindingState::DifferentArea);
        } else if (puppet.boundActor != actor && puppet.bindingState != BindingState::WaitingForPose) {
            unbind(i, BindingState::WaitingForPose);
        }
    }
}

Word Dd1CoopAdapter::playerActor() const noexcept { return actorAt(0); }

bool Dd1CoopAdapter::sameParty() const noexcept {
    return canonicalValid_ && actorAt(0) == capturedPlayerActor_ && gameSys() == capturedSys_;
}

std::vector<std::uint32_t> Dd1CoopAdapter::canonicalRentalIds() const {
    const Word actor = actorAt(0);
    const Word sys = gameSys();
    if (!actor || !sys) return {};
    std::vector<std::uint32_t> ids;
    ids.reserve(2);
    for (unsigned i = 1; i <= 2; ++i) {
        PawnMetadata pawn{};
        if (!readPawn(sys, i, pawn)) return {};
        if (pawn.id) ids.push_back(pawn.id);
    }
    if (actorAt(0) != actor || gameSys() != sys) return {};
    return ids;
}

void Dd1CoopAdapter::invalidateParty() noexcept {
    invalidateFrame();
    dd1_hooks::clearPuppetPoses();
    bool allRestored = true;
    for (unsigned i = 0; i < 2; ++i) {
        if (!restoreProfile(i, false)) allRestored = false;
    }
    resetCombat();
    movement_ = {};
    for (auto& puppet : puppets_) {
        puppet.motionActor = puppet.lastAppliedMotion = 0;
        puppet.bindingState = BindingState::WaitingForPose;
        puppet.boundActor = 0;
        puppet.distanceMeters = 0;
        puppet.state = {};
        puppet.climbOffset = {};
        puppet.climbing = false;
        puppet.climbTarget = {};
    }
    canonicalValid_ = false;
    if (allRestored) {
        profileEdits_ = {};
        slotMutatedByCoop_ = {};
        capturedSys_ = 0;
    }
    capturedPlayerActor_ = 0;
}

bool Dd1CoopAdapter::invalidatePartyForSave() noexcept {
    invalidateFrame();
    dd1_hooks::clearPuppetPoses();
    bool allRestored = true;
    for (unsigned i = 0; i < 2; ++i) {
        if (profileEdits_[i]) {
            if (!restoreProfile(i, true)) allRestored = false;
        } else if (slotMutatedByCoop_[i]) {
            if (swapped_ || !capturedSys_ || gameSys() != capturedSys_) {
                allRestored = false;
                continue;
            }
            const Word offset = cmc(i + 1);
            PawnMetadata pawn{};
            if (!readPawn(capturedSys_, i + 1, pawn) || pawn.id != canonicalIds_[i] ||
                !accessible(capturedSys_, offset, canonical_[i].size(), true) ||
                !copyBytes(reinterpret_cast<void*>(capturedSys_ + offset),
                           canonical_[i].data(), canonical_[i].size())) {
                allRestored = false;
                continue;
            }
            slotMutatedByCoop_[i] = false;
        }
    }
    resetCombat();
    movement_ = {};
    for (auto& puppet : puppets_) {
        puppet.motionActor = puppet.lastAppliedMotion = 0;
        puppet.bindingState = BindingState::WaitingForPose;
        puppet.boundActor = 0;
        puppet.distanceMeters = 0;
        puppet.state = {};
        puppet.climbOffset = {};
        puppet.climbing = false;
        puppet.climbTarget = {};
    }
    canonicalValid_ = false;
    if (allRestored) {
        profileEdits_ = {};
        slotMutatedByCoop_ = {};
        capturedSys_ = 0;
    }
    capturedPlayerActor_ = 0;
    return allRestored;
}

void Dd1CoopAdapter::resetParty() noexcept {
    invalidateParty();
    lootJournal_.clear();
    questStages_.clear();
}

bool Dd1CoopAdapter::captureParty(ddcoop::CanonicalPartySnapshot& snapshot, std::uint32_t& mainVoiceType,
                                  std::int16_t& mainPitchQ8) {
    if (!atSafePoint() || swapped_) return false;
    invalidateParty();
    // Never adopt un-restored coop-mutated bytes as a new canonical baseline.
    if (slotMutatedByCoop_[0] || slotMutatedByCoop_[1] || profileEdits_[0] || profileEdits_[1]) return false;
    const Word actor = actorAt(0);
    if (!actor) return false;
    const Word sys = gameSys();
    std::uint32_t gold{};
    if (!sys || !progress(sys, player, snapshot.arisenLevel, snapshot.arisenXp, snapshot.arisenDcp) ||
        !progress(sys, cmc(0), snapshot.mainPawnLevel, snapshot.mainPawnXp, snapshot.mainPawnDcp) ||
        !readField(sys, player + goldOffset, gold)) return false;
    snapshot.gold = gold;
    snapshot.snapshotId = GetTickCount64();
    snapshot.canonicalRentedPawnIds.clear();
    for (unsigned i = 0; i < 3; ++i) {
        PawnMetadata pawn{};
        if (!readPawn(sys, i, pawn)) return false;
        log_.write("event=canonical_pawn slot=Cmc%u type=%u voice=%u pitch=%d present=%d",
                   i + 1, pawn.type, pawn.voice, pawn.pitch, pawn.id != 0);
        if (!i) {
            mainVoiceType = pawn.voice;
            mainPitchQ8 = static_cast<std::int16_t>(std::clamp<std::int32_t>(pawn.pitch, INT16_MIN, INT16_MAX));
            continue;
        }
        if (!readField(sys, cmc(i), canonical_[i - 1])) return false;
        canonicalIds_[i - 1] = pawn.id;
        if (pawn.id) snapshot.canonicalRentedPawnIds.push_back(pawn.id);
    }
    if (gameSys() != sys || actorAt(0) != actor || !atSafePoint()) return false;
    capturedSys_ = sys;
    capturedPlayerActor_ = actor;
    canonicalValid_ = true;
    return true;
}

bool Dd1CoopAdapter::beginPartyWrite() noexcept {
    endFrameCache();
    // beginSave already owns the serializer count, so atSafePoint() would
    // always reject this transaction. Revalidate the original singleton here.
    if (swapped_ || !sameParty()) return false;
    const Word sys = capturedSys_;
    for (unsigned i = 0; i < 2; ++i) {
        PawnMetadata liveMeta{};
        if (!readPawn(sys, i + 1, liveMeta)) return false;
        liveIds_[i] = liveMeta.id;
        const Word offset = cmc(i + 1);
        if (!slotMutatedByCoop_[i]) {
            // Refresh HP and XP even when the hire's identity is unchanged.
            if (!readField(sys, offset, canonical_[i])) return false;
            canonicalIds_[i] = liveIds_[i];
        } else if (liveIds_[i] == canonicalIds_[i]) {
            if (!accessible(sys, offset, live_[i].size(), true) ||
                !readField(sys, offset, live_[i])) return false;
            if (profileEdits_[i]) {
                // Preserve native changes (e.g. HP and XP) outside the patch.
                constexpr auto end = kAppearanceOffset + sizeof(Appearance);
                std::copy_n(live_[i].begin(), kAppearanceOffset, canonical_[i].begin());
                std::copy(live_[i].begin() + end, live_[i].end(), canonical_[i].begin() + end);
                Appearance current{};
                std::memcpy(current.data(), live_[i].data() + kAppearanceOffset, sizeof(current));
                refreshNativeAppearance(i, current);
            }
        }
    }
    if (!sameParty()) return false;
    swapped_ = true;
    for (unsigned i = 0; i < 2; ++i) {
        if (!slotMutatedByCoop_[i] || liveIds_[i] != canonicalIds_[i]) continue;
        PawnMetadata current{};
        if (!sameParty() || !readPawn(sys, i + 1, current) || current.id != liveIds_[i]) {
            endPartyWrite();
            return false;
        }
        slotSwapped_[i] = true;
        if (!copyBytes(reinterpret_cast<void*>(sys + cmc(i + 1)), canonical_[i].data(),
                       canonical_[i].size())) {
            endPartyWrite(); // Roll back even a partial copy before returning.
            return false;
        }
    }
    return true;
}

bool Dd1CoopAdapter::readPartyView(ddcoop::PartySaveView& view) {
    if (!sameParty()) return false;
    const Word sys = capturedSys_;
    view = {};
    view.serializedRentedPawnIds.reserve(2);
    for (unsigned i = 0; i < 3; ++i) {
        PawnMetadata pawn{};
        if (!readPawn(sys, i, pawn)) return false;
        if (!i) {
            view.mainPawnId = pawn.id;
            continue;
        }
        if (pawn.id) view.serializedRentedPawnIds.push_back(pawn.id);
        const unsigned slot = i - 1;
        if (slotMutatedByCoop_[slot]) {
            Rentals::value_type record;
            if (!readField(sys, cmc(i), record)) return false;
            if (pawn.id != canonicalIds_[slot] || record != canonical_[slot])
                view.containsTransientCoopActor = true;
        } else {
            // A native hire, dismissal or reorder can also occur after begin.
            if (!readField(sys, cmc(i), canonical_[slot])) return false;
            liveIds_[slot] = pawn.id;
            canonicalIds_[slot] = liveIds_[slot];
        }
    }
    return sameParty();
}

bool Dd1CoopAdapter::endPartyWrite() noexcept {
    if (!swapped_) return true;
    bool ok = sameParty();
    for (unsigned i = 0; i < 2; ++i) {
        if (!slotSwapped_[i]) continue;
        const Word offset = cmc(i + 1);
        PawnMetadata current{};
        if (!sameParty() || !readPawn(capturedSys_, i + 1, current) || current.id != liveIds_[i] ||
            !accessible(capturedSys_, offset, live_[i].size(), true) ||
            !copyBytes(reinterpret_cast<void*>(capturedSys_ + offset), live_[i].data(), live_[i].size()))
            ok = false;
    }
    // Restoring the live bytes restores the edit too. Sanitize every subsequent save.
    if (!ok) invalidateParty();
    swapped_ = false;
    invalidateFrame();
    slotSwapped_ = {};
    for (auto& buf : live_) buf.fill(std::byte{0});
    return ok;
}

bool Dd1CoopAdapter::requireHooks(const char* operation) const {
    if (verified_ && dd1_hooks::hooksArmed()) return true;
    log_.write("WARN %s refused. Phase 2 hooks are not armed", operation);
    return false;
}

bool Dd1CoopAdapter::parkMainPawn(bool parked) {
    if (!requireHooks("parkMainPawn")) return false;
    parkedMainPawn_ = parked;
    refreshSuppression();
    return true;
}

void Dd1CoopAdapter::setAudioVoiceEnabled(bool enabled) noexcept {
#ifdef DD1_SIG_TEST
    enabled = false;
#endif
    std::lock_guard lock(audioMutex_);
    spatialVoice_.setEnabled(enabled);
}

bool Dd1CoopAdapter::audioVoiceEnabled() const noexcept {
    std::lock_guard lock(audioMutex_);
    return spatialVoice_.isEnabled();
}

const char* Dd1CoopAdapter::audioBackend() const noexcept {
    std::lock_guard lock(audioMutex_);
    return spatialVoice_.backendName();
}

std::uint64_t Dd1CoopAdapter::audibleVoiceCount() const noexcept {
    std::lock_guard lock(audioMutex_);
    return spatialVoice_.playedCount();
}

std::vector<ddcoop::VoiceSubtitleEntry> Dd1CoopAdapter::activeSubtitles(std::uint64_t nowMs) {
    std::lock_guard lock(audioMutex_);
    return subtitleFeed_.active(nowMs);
}

void Dd1CoopAdapter::shutdownAudio() noexcept {
    std::lock_guard lock(audioMutex_);
    spatialVoice_.setEnabled(false);
    spatialVoice_.shutdown();
    subtitleFeed_.clear();
}

bool Dd1CoopAdapter::playVoice(ddcoop::ActorHandle handle, const ddcoop::VoiceGrantMsg& grant) {
    using namespace ddcoop;
    const auto& intent = grant.intent;
    const auto listener = sampleLocal({1, ActorKind::Arisen, 0});
    const bool self = handle == kInvalidActorHandle;
    auto speaker = listener.position;
    if (self) {
        Vec3 pos{};
        if (atSafePoint() && readField(actorAt(intent.fromLiveAiPawn ? 1u : 0u), poseOffset, pos) && finite(pos))
            speaker = pos;
    } else {
        const auto it = std::ranges::find(puppets_, handle, &Puppet::handle);
        if (it == puppets_.end()) return false;
        speaker = it->state.position;
    }
    const auto spatial = computeSpatialAudio(listener.position, listener.rotation, speaker, self);
    if (!std::isfinite(spatial.distanceMeters)) return false;
    VoiceSubtitleEntry entry{};
    entry.ownerPlayerId = intent.ownerPlayerId;
    entry.utteranceId = intent.utteranceId;
    entry.speakerLabel = grant.speakerLabel;
    entry.lineText = formatPawnVoiceLine(intent.trigger, intent.lineKey);
    entry.directionCue = formatSpatialDirectionCue(spatial);
    entry.voiceTypeId = grant.voiceTypeId;
    entry.pitchQ8 = grant.pitchQ8;
    entry.trigger = intent.trigger;
    entry.speakerPos = speaker;
    entry.distanceMeters = spatial.distanceMeters;
    entry.azimuthDeg = spatial.azimuthDeg;
    entry.createdAtMs = GetTickCount64();
    entry.expiresAtMs = entry.createdAtMs + VoiceSubtitleFeed::kDefaultTtlMs;
    entry.fromLiveAiPawn = intent.fromLiveAiPawn;
    {
        std::lock_guard lock(audioMutex_);
        entry.audibleTriggered = spatialVoice_.isEnabled() && spatialVoice_.enqueue(
            entry.lineText, entry.voiceTypeId, entry.pitchQ8, spatial, intent.priority == VoicePriority::Critical);
        subtitleFeed_.push(std::move(entry));
    }
    log_.write("event=dd1_voice_grant ownerPlayerId=%u utteranceId=%u speakerLabel=\"%s\" voiceTypeId=%u pitchQ8=%d",
               grant.intent.ownerPlayerId, grant.intent.utteranceId, grant.speakerLabel.c_str(),
               grant.voiceTypeId, static_cast<int>(grant.pitchQ8));
    return true;
}

bool Dd1CoopAdapter::applyLocalRewards(const ddcoop::LocalRewardGrant& reward) {
    if (!features_.combatSyncEnabled || !atSafePoint() || swapped_ || !sameParty()) return false;
    const bool payPawn = !reward.localEngineCredited || reward.mainPawnWasParked;
    const auto effArisenXp = reward.localEngineCredited ? 0u : reward.arisenXp;
    const auto effArisenDcp = reward.localEngineCredited ? 0u : reward.arisenDcp;
    const auto effGold = reward.localEngineCredited ? 0u : reward.gold;
    const auto effPawnXp = payPawn ? reward.mainPawnXp : 0u;
    const auto effPawnDcp = payPawn ? reward.mainPawnDcp : 0u;
    const Word sys = capturedSys_;
    // Parking suppresses Cmc1's actor. Its personal progress stays in the same record.
    struct Credit { Word offset; std::uint32_t amount, before{}; bool written{}; };
    Credit credits[] = {
        {player + xpOffset, effArisenXp}, {player + dcpOffset, effArisenDcp},
        {player + goldOffset, effGold}, {cmc(0) + xpOffset, effPawnXp},
        {cmc(0) + dcpOffset, effPawnDcp}
    };
    for (auto& credit : credits) {
        if (credit.amount == 0) continue;
        if (!readField(sys, credit.offset, credit.before) ||
            !accessible(sys, credit.offset, sizeof(credit.before), true)) return false;
    }
    for (auto& credit : credits) {
        if (credit.amount == 0) continue;
        const auto after = satAdd(credit.before, credit.amount);
        if (after == credit.before) continue;
        if (!atSafePoint() || !sameParty() || !accessible(sys, credit.offset, sizeof(after), true) ||
            !copyBytes(reinterpret_cast<void*>(sys + credit.offset), &after, sizeof(after))) {
            for (auto it = std::rbegin(credits); it != std::rend(credits); ++it) {
                if (!it->written) continue;
                if (!accessible(sys, it->offset, sizeof(it->before), true) ||
                    !copyBytes(reinterpret_cast<void*>(sys + it->offset), &it->before, sizeof(it->before)))
                    log_.write("WARN dd1 reward rollback failed eventId=%llu", reward.eventId);
            }
            return false;
        }
        credit.written = true;
    }
    log_.write("event=dd1_reward_applied eventId=%llu arisenXp=%u arisenDcp=%u pawnXp=%u pawnDcp=%u gold=%u parked=%d localEngineCredited=%d",
               reward.eventId, effArisenXp, effArisenDcp, effPawnXp, effPawnDcp, effGold,
               static_cast<int>(reward.mainPawnWasParked), static_cast<int>(reward.localEngineCredited));
    return true;
}

bool Dd1CoopAdapter::spawnInstancedLoot(const ddcoop::InstancedLootRoll& loot) {
    if (!atSafePoint()) return false;
    if (lootJournal_.size() >= 256) lootJournal_.pop_front();
    lootJournal_.push_back(loot);
    log_.write("event=dd1_instanced_loot eventId=%llu tableId=%u roll=%u seed=%016llx",
               loot.eventId, loot.lootTableId, loot.rollValue, loot.deterministicSeed);
    return true;
}

bool Dd1CoopAdapter::applyQuestAdvance(const ddcoop::QuestSyncEventMsg& event) {
    if (!atSafePoint() || event.toStage < event.fromStage) return false;
    const auto current = localQuestStage(event.questId);
    if (current ? event.toStage < *current : questStages_.size() >= 512) return false;
    questStages_[event.questId] = event.toStage;
    log_.write("event=dd1_quest_sync questId=%u from=%u to=%u kind=%u",
               event.questId, event.fromStage, event.toStage, static_cast<unsigned>(event.eventKind));
    return true;
}

std::optional<std::uint32_t> Dd1CoopAdapter::localQuestStage(std::uint32_t questId) const {
    const auto it = questStages_.find(questId);
    if (it == questStages_.end()) return std::nullopt;
    return it->second;
}

bool Dd1CoopAdapter::setSaveMode(ddcoop::SaveMode mode) {
    if (!requireHooks("setSaveMode")) return false;
    dd1_hooks::setSaveMode(mode);
    return true;
}

bool Dd1CoopAdapter::setRiftUploadsBlocked(bool blocked) {
    if (!requireHooks("setRiftUploadsBlocked")) return false;
    dd1_hooks::setRiftBlocked(blocked);
    return true;
}
} // namespace dd1
