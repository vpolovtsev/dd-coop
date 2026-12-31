#include "dd1_probe.hpp"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <vector>

namespace dd1 {
Log::Log(const wchar_t* path) noexcept
    : file_(CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        nullptr, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr)) {}

Log::~Log() {
    if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
}

void Log::write(const char* format, ...) const noexcept {
    SYSTEMTIME time{};
    GetSystemTime(&time);
    char message[512]{};
    va_list args;
    va_start(args, format);
    _vsnprintf_s(message, sizeof(message), _TRUNCATE, format, args);
    va_end(args);
    char line[640]{};
    const int count = std::snprintf(line, sizeof(line),
        "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ [%lu] %s\r\n",
        time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute,
        time.wSecond, time.wMilliseconds, GetCurrentThreadId(), message);
    if (count <= 0 || static_cast<size_t>(count) >= sizeof(line)) return;
    DWORD written{};
    if (file_ == INVALID_HANDLE_VALUE ||
        !WriteFile(file_, line, static_cast<DWORD>(count), &written, nullptr) ||
        written != static_cast<DWORD>(count)) {
        OutputDebugStringA(line);
    }
}

namespace {
// Avoid touching guard pages. SEH handles a racing unmap or protection change.
// This leaf has no destructible C++ locals and never executes game code.
bool copyReadable(void* out, std::uintptr_t address, size_t size) noexcept {
    if (!address || size > UINTPTR_MAX - address) return false;
    const auto end = address + size;
    for (auto cursor = address; cursor < end;) {
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(reinterpret_cast<void*>(cursor), &info, sizeof(info)) ||
            info.State != MEM_COMMIT || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
            return false;
        }
        const auto next = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize;
        if (next <= cursor) return false;
        cursor = next;
    }
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(address), size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool readWord(std::uintptr_t address, std::uintptr_t& out) noexcept {
    return address % sizeof(out) == 0 && copyReadable(&out, address, sizeof(out));
}

using Word = std::uintptr_t;
constexpr Word playerTable = 0x011E90D0;
constexpr Word cmcTable = 0x011E8468;
constexpr Word arcTable = 0x011960F8;
// Instance table from dd1_offsets_candidates.json, not the MtDTI table.
constexpr Word gameSysTable = 0x0115DB00;
constexpr Word gameSysSlot = 0x014FA4BC;

// Never turn a null or wrapping pointer into a readable field address.
Word field(Word object, Word offset) noexcept {
    return object && offset <= UINTPTR_MAX - object ? object + offset : 0;
}

bool inImage(Word base, Word address) noexcept {
    MEMORY_BASIC_INFORMATION info{};
    return base && address >= base &&
        VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info)) &&
        info.State == MEM_COMMIT && reinterpret_cast<Word>(info.AllocationBase) == base;
}

// Preserve readable in-image RVAs for diagnostics even if a partially
// initialized table cannot yet be trusted for further field reads.
struct Table {
    Word rva{};
    bool valid{};
};

Table inspectTable(Word base, Word table) noexcept {
    Word firstMethod{};
    if (!inImage(base, table) || !readWord(table, firstMethod)) return {};
    return {table - base, firstMethod >= base && firstMethod - base >= textRva &&
                          firstMethod - base < textRva + textSize};
}

struct Object {
    Word ptr{};
    Table table{};
    bool sampled{};
};

Table readTable(Word base, Word object) noexcept {
    Word table{};
    return readWord(object, table) ? inspectTable(base, table) : Table{};
}

Object readObject(Word base, Word slot) noexcept {
    Word ptr{}, again{};
    if (!readWord(slot, ptr)) return {};
    const auto table = readTable(base, ptr);
    if (!readWord(slot, again) || again != ptr) return {};
    if (table.rva && (!readWord(ptr, again) || again != base + table.rva)) return {};
    return {ptr, table, true};
}

// The generated slot operands have already passed resolveAll's unique-site check.
consteval const Signature& manager(std::string_view name) {
    for (const auto& sig : signatures) {
        if (sig.slot && sig.name == name) return sig;
    }
    throw "Missing DD1 manager signature";
}
constexpr auto& playerManager = manager("sPlayerManager");
constexpr auto& pawnManager = manager("sPawnManager");
constexpr auto& enemyManager = manager("sEnemyManager");

Word readManager(Word base, const Signature& sig) noexcept {
    const Word slot = field(base, sig.targetRva);
    if (!inImage(base, slot)) return 0;
    const auto object = readObject(base, slot);
    return object.table.valid && object.table.rva == sig.vtableRva ? object.ptr : 0;
}

struct Voice {
    std::uint32_t type;
    std::int32_t pitch;
};
static_assert(sizeof(Voice) == 8);

void dumpVoice(const Log& log, const char* name, Word info) noexcept {
    Voice voice{};
    if (copyReadable(&voice, field(info, 0x294), sizeof(voice))) {
        log.write("%s infoPtr=%08X mVoiceType=%u mVoicePitch=%d",
                  name, info, voice.type, voice.pitch);
    } else {
        log.write("%s infoPtr=%08X voice=unreadable", name, info);
    }
}

void dumpRoster(const Log& log, Word base, Word managerPtr) noexcept {
    constexpr const char* names[]{"uPlayer", "uCmc[0]", "uCmc[1]", "uCmc[2]"};
    Word player{};
    for (Word i = 0; i < std::size(names); ++i) {
        const Word offset = 0x99C + i * sizeof(Word);
        const auto actor = readObject(base, field(managerPtr, offset));
        const Word expected = i == 0 ? playerTable : cmcTable;
        log.write("sPlayerManager +%03X %s ptr=%08X vtableRVA=%08X expected=%08X slotReadable=%s",
                  offset, names[i], actor.ptr, actor.table.rva, expected, actor.sampled ? "yes" : "no");
        if (!actor.table.valid || actor.table.rva != expected) continue;
        if (!i) {
            player = actor.ptr;
        } else {
            Word id{}, owner{};
            if (readWord(field(actor.ptr, 0x5854), id) && readWord(field(actor.ptr, 0x585C), owner)) {
                log.write("%s mCmcId=%u mpPlayer=%08X matchesPlayer=%s", names[i], id, owner,
                          player && owner == player ? "yes" : "no");
            } else {
                log.write("%s ownership=unreadable", names[i]);
            }
        }
        const auto info = readObject(base, field(actor.ptr, 0x3DEC));
        if (info.table.valid) dumpVoice(log, names[i], info.ptr);
        else log.write("%s infoPtr=%08X voice=unavailable", names[i], info.ptr);
    }
}

void dumpPawns(const Log& log, Word base, Word managerPtr) noexcept {
    Word value{};
    std::uint8_t flag{};
    if (readWord(field(managerPtr, 0x24), value)) log.write("sPawnManager +24=%u", value);
    if (readWord(field(managerPtr, 0x30), value)) log.write("sPawnManager +30=%08X", value);
    if (copyReadable(&flag, field(managerPtr, 0x1564), sizeof(flag)))
        log.write("sPawnManager +1564=%u", static_cast<unsigned>(flag));
    if (readWord(field(managerPtr, 0x156C), value)) log.write("sPawnManager +156C=%u", value);
    const auto rom = readObject(base, field(managerPtr, 0x1574));
    if (rom.sampled) log.write("sPawnManager +1574=%08X vtableRVA=%08X", rom.ptr, rom.table.rva);
}

void dumpGameSys(const Log& log, Word base) noexcept {
    const Word slot = field(base, gameSysSlot);
    const auto sys = inImage(base, slot) ? readObject(base, slot) : Object{};
    log.write("sGameSys slot=%08X ptr=%08X vtableRVA=%08X", slot, sys.ptr, sys.table.rva);
    if (!sys.table.valid || sys.table.rva != gameSysTable) return;
    const Word arc = field(sys.ptr, 0xAC60C);
    Word rva = readTable(base, arc).rva;
    if (rva != arcTable) {
        const auto indirect = readObject(base, arc);
        if (!rva || indirect.table.rva == arcTable) rva = indirect.table.rva;
    }
    log.write("sGameSys +AC60C cPwnMsgArcManager vtableRVA=%08X expected=%08X", rva, arcTable);

    constexpr const char* records[]{"sGameSys[0]", "sGameSys[1]", "sGameSys[2]"};
    for (Word i = 0; i < std::size(records); ++i) {
        const Word record = field(sys.ptr, 0xA7EC0 + i * 0x1660);
        dumpVoice(log, records[i], record);
        const auto load = readObject(base, field(record, 0x1658));
        if (load.sampled)
            log.write("%s cPwnMsgLoadManager ptr=%08X vtableRVA=%08X", records[i], load.ptr, load.table.rva);
    }
}

void dumpEnemies(const Log& log, Word base, Word managerPtr) noexcept {
    Word count{}, backing{};
    if (!readWord(field(managerPtr, 0x24), count) || !readWord(field(managerPtr, 0x30), backing)) {
        log.write("sEnemyManager list=unreadable");
        return;
    }
    log.write("sEnemyManager count=%u backing=%08X", count, backing);
    for (Word i = 0; i < count && i < 4; ++i) {
        const auto entry = readObject(base, field(backing, i * sizeof(Word)));
        if (!entry.sampled) break;
        log.write("sEnemyManager[%u] ptr=%08X vtableRVA=%08X", i, entry.ptr, entry.table.rva);
    }
}
} // namespace

bool CandidateLayout::pollWorld(Word base) noexcept {
    const Word players = readManager(base, playerManager);
    if (!players) return false;
    const auto player = readObject(base, field(players, 0x99C));
    if (!player.sampled || readManager(base, playerManager) != players) return false;
    if (!player.ptr) worldActive_ = false;
    if (worldActive_ || !player.table.valid || player.table.rva != playerTable) return false;
    worldActive_ = true;
    return true;
}

void CandidateLayout::dump(const Log& log, Word base) noexcept {
    if (const Word players = readManager(base, playerManager)) dumpRoster(log, base, players);
    if (const Word pawns = readManager(base, pawnManager)) dumpPawns(log, base, pawns);
    dumpGameSys(log, base);
    if (const Word enemies = readManager(base, enemyManager)) dumpEnemies(log, base, enemies);
}

bool Probe::resolveAll() {
    resolved_ = false;
    slots_ = {};
    candidates_ = {};
    base_ = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    std::vector<std::uint8_t> snapshot(textSize);
    if (base_ != 0x400000u || !copyReadable(snapshot.data(), base_ + textRva, textSize)) {
        log_.write("WARN unexpected module base or unreadable .text");
        return false;
    }
    for (size_t i = 0; i < targets_.size(); ++i) {
        const auto& sig = signatures[i];
        const auto address = resolve(snapshot, base_, sig);
        if (!address) {
            log_.write("WARN %s %s failed unique site/operand check",
                       sig.name, sig.slot ? "slot" : "MtDTI");
            return false;
        }
        targets_[i] = *address;
    }
    resolved_ = true;
    return true;
}

void ManagerSlot::sample(const Log& log, const Signature& sig, std::uintptr_t base,
                         std::uintptr_t address, bool snapshot) noexcept {
    std::uintptr_t object{}, vptr{}, again{};
    const bool readable = readWord(address, object) && readWord(object, vptr);
    const auto table = readable ? inspectTable(base, vptr) : Table{};
    const bool valid = table.valid && (table.rva == sig.vtableRva ||
        (sig.derivedVtableRva && table.rva == sig.derivedVtableRva));

    // Never follow values from the header. Validate the vptr and recheck the
    // slot after the bounded copy so a racing replacement suppresses the dump.
    std::array<std::uint32_t, 8> header{};
    const bool copied = snapshot && valid && copyReadable(header.data(), object, sizeof(header));
    const bool resolved = valid && readWord(object, again) && again == vptr &&
        readWord(address, again) && again == object;
    if (!snapshot && sampled_ && previousObject_ == object && previousResolved_ == resolved) return;
    sampled_ = true;
    previousObject_ = object;
    previousResolved_ = resolved;

    log.write("%s slot=%08X object=%08X vptr=%08X vtableRVA=%08X resolved=%s",
              sig.name, address, object, vptr, table.rva, resolved ? "yes" : "no");
    if (!snapshot || !resolved) return;
    if (!copied || header[0] != vptr) {
        log.write("%s header unreadable or changed", sig.name);
        return;
    }
    for (size_t i = 1; i < header.size(); ++i) {
        if (header[i]) log.write("%s +%02zX=%08X", sig.name, i * sizeof(header[0]), header[i]);
    }
}

void Probe::sample(bool snapshot) noexcept {
    if (!resolved_) return;
    if (candidates_.pollWorld(base_)) {
        log_.write("event=auto_world_snapshot");
        snapshot = true;
    }
    if (snapshot) log_.write("manager snapshot begin");
    for (size_t i = 0; i < targets_.size(); ++i) {
        const auto& sig = signatures[i];
        if (sig.slot) slots_[i].sample(log_, sig, base_, targets_[i], snapshot);
    }
    if (snapshot) {
        CandidateLayout::dump(log_, base_);
        log_.write("manager snapshot end");
    }
}

bool Probe::managersReady() const noexcept {
    if (!resolved_) return false;
    bool playerReady = false;
    bool saveReady = false;
    for (size_t i = 0; i < targets_.size(); ++i) {
        const auto& sig = signatures[i];
        if (!sig.slot) continue;
        if (sig.name == std::string_view("sPlayerManager") && slots_[i].resolved()) playerReady = true;
        if (sig.name == std::string_view("sSave") && slots_[i].resolved()) saveReady = true;
    }
    return playerReady && saveReady;
}
} // namespace dd1
