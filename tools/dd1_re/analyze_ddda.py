"""Offline x86 DDDA type and slot evidence. Python 3.7+, standard library only."""
import hashlib
import json
import re
import struct
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
EXE = Path(r"M:\SteamLibrary\steamapps\common\DDDA\DDDA.exe")
EXPECTED = "19facc2642f79a09d14ce55eace5f228161f2f8bab60ec67eb3c6196cc6277b8"
BASE = 0x400000
NAMES = """
sPlayerManager sPawnManager sEnemyManager sUnit sUnitManager sSound sSave
uPlayer uCmc cAIActionInterfaceCmc cPwnMsgArcManager cPwnMsgLoadManager
cPlActCmcTalk rCmcMsgConfig cPawnInfo cOnlinePawnInfo cNetStoragePawn cNetPawnList
sUnitExt sSoundExt sStorage sStorageExt
""".split()
VERIFIED = "VERIFIED STATIC"
LIVE = "NEEDS LIVE SPIKE"


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def u32(data, off):
    return struct.unpack_from("<I", data, off)[0]


def addr(va):
    return {"va": "0x%08X" % va, "rva": "0x%08X" % (va - BASE)}


def locations(data, needle):
    start = 0
    while True:
        pos = data.find(needle, start)
        if pos < 0:
            return
        yield pos
        start = pos + 1


class Image:
    def __init__(self, raw):
        self.digest = hashlib.sha256(raw).hexdigest()
        require(self.digest == EXPECTED, "Unrecognized SHA-256 " + self.digest)
        pe = u32(raw, 60)
        sig, cpu, count, opt_size = struct.unpack_from("<4sHH12xH", raw, pe)
        opt = pe + 24
        require(sig == b"PE\0\0" and cpu == 332 and raw[opt:opt+2] == b"\x0b\x01"
                and u32(raw, opt+28) == BASE, "Expected fixed-base x86 PE32")
        self.size = u32(raw, opt+56)
        mapped = bytearray(BASE + self.size)
        self.sections = {}
        for index in range(count):
            header = opt + opt_size + index*40
            name, size, rva, length, offset = struct.unpack_from("<8sIIII", raw, header)
            name = name.rstrip(b"\0").decode("ascii")
            start = BASE + rva
            self.sections[name] = dict(start=addr(start), virtual_size=size,
                                       file_offset=offset, raw_size=length)
            n = min(length, size)
            mapped[start:start+n] = raw[offset:offset+n]
        self.image = bytes(mapped)
        self.lo, self.hi = self.bounds(".text")
        self.code = self.image[self.lo:self.hi]
        self.imports = []
        for index in (1, 13):
            rva, length = struct.unpack_from("<II", raw, opt+96+8*index)
            self.read_imports(BASE+rva, length, index == 13)

    def bounds(self, section):
        info = self.sections[section]
        start = int(info["start"]["va"], 16)
        return start, start + info["virtual_size"]

    def inside(self, va, section):
        low, high = self.bounds(section)
        return low <= va < high

    def word(self, va):
        return u32(self.image, va)

    def string(self, va):
        return self.image[va:self.image.index(0, va)].decode("ascii")

    def branch(self, va):
        require(self.image[va] in (0xe8, 0xe9), "Expected CALL/JMP rel32")
        return va + 5 + struct.unpack_from("<i", self.image, va+1)[0]

    def read_imports(self, base, size, delay):
        for p in range(base, base+size, 32 if delay else 20):
            if delay:
                attrs, name, _, table, names = struct.unpack_from("<5I", self.image, p)
                delta = BASE if attrs & 1 else 0
            else:
                names, _, _, name, table = struct.unpack_from("<5I", self.image, p)
                delta = BASE
            if not name:
                break
            dll = self.string(delta+name)
            for off in range(0, self.size, 4):
                thunk = self.word(delta+(names or table)+off)
                if not thunk:
                    break
                symbol = ("#%d" % (thunk & 65535) if thunk >> 31
                          else self.string(delta+thunk+2))
                if dll.lower() != "steam_api.dll" and symbol not in (
                        "DirectInput8Create", "CreateFileW", "CreateFileA", "WriteFile"):
                    continue
                iat = delta+table+off
                sites = [addr(self.lo+i-2) for i in locations(self.code, struct.pack("<I", iat))
                         if self.code[i-2:i] in (b"\xff\x15", b"\xff\x25")]
                self.imports.append(dict(dll=dll, symbol=symbol, delay=delay, iat=addr(iat),
                                         indirect_call_or_jump_sites=sites, confidence=VERIFIED))


# A registration stub pushes three flags, size, parent and name. ECX and the
# subsequent vptr store must refer to the same static descriptor.
REG = re.compile(rb"\x6a.\x6a.\x6a.(?:\x68....|\x6a.)\x68....\x68....\xb9...."
                 rb"\xe8....\x68....\xc7\x05........\xe8....\x59\xc3", re.S)


def registrations(pe):
    stubs = {}
    for m in REG.finditer(pe.code):
        start, end = pe.lo+m.start(), pe.lo+m.end()
        ref = end-36
        if pe.word(ref+5) != pe.word(ref+21) or pe.branch(ref+9) != 0xcf5780:
            continue
        prefix = ref-start-6
        # Preserve push constants and opcodes. All imm32 addresses and rel32
        # displacements are wildcards, including the final cleanup call.
        pattern = list(pe.image[start:end])
        for delta in (-5, 0, 5, 10, 15, 21, 25, 30):
            i = ref-start+delta
            pattern[i:i+4] = [None]*4
        stubs[start] = (ref, pattern, prefix)
    return stubs


def matches(pe, pattern):
    # Positive lookahead counts overlaps, including at unaligned offsets.
    regex = b"".join(b"." if x is None else re.escape(bytes([x])) for x in pattern)
    return [pe.lo+m.start() for m in re.finditer(b"(?="+regex+b")", pe.code, re.S)]


def signature(pe, start, pattern, operand, target):
    hits = matches(pe, pattern)
    require(hits == [start] and pe.word(operand) == target, "AOB mismatch at %X" % start)
    return dict(site=addr(start), operand_offset=operand-start, target=addr(target),
                aob=" ".join("??" if x is None else "%02X" % x for x in pattern),
                count=len(hits), confidence=VERIFIED)


def registration_signature(pe, stubs, start, descriptor):
    ref, mask, _ = stubs[start]
    # Some sizes occur hundreds of times. Grow context using only adjacent
    # decoded registration prefixes. Mask every byte of any unknown gap.
    pattern = mask[:]
    low = start
    if matches(pe, pattern) == [low]:
        return signature(pe, low, pattern, ref+5, descriptor)
    for distance in range(16, 513, 16):
        for other in (start+distance, start-distance):
            if other not in stubs:
                continue
            _, context, length = stubs[other]
            if other < low:
                pattern = context + [None]*(low-other-len(context)) + pattern
                low = other
            else:
                pattern += [None]*(other-low-len(pattern)) + context[:length]
            if matches(pe, pattern) == [low]:
                return signature(pe, low, pattern, ref+5, descriptor)
    raise ValueError("Cannot isolate registration at %X" % start)


# These are instruction windows relative to independently discovered stores.
# Only the absolute store, an embedded vtable and call operands need masking.
STORES = {
    "sPlayerManager": (0, 24, (2,)),
    "sPawnManager": (-16, 32, (12, 18, 23)),
    "sEnemyManager": (0, 33, (2, 7, 17)),
    "sUnit": (0, 27, (2,)),
    "sSound": (0, 23, (2,)),
    "sSave": (0, 29, (2, 16)),
    "sStorage": (0, 27, (2, 17)),
}


def singleton(pe, name, ctor, store):
    offset, length, masks = STORES[name]
    # Restrict the search to the verified constructor body, and require a
    # store from the same object register that installed the primary vptr.
    modrm = pe.image[store+1]
    require(modrm in (6, 7), name)
    prefix = bytes([0x89, (modrm << 3) | 5])
    limit = pe.image.index(b"\xc3\xcc", store, ctor+2048)
    candidates = [i for i in locations(pe.image[store:limit], prefix)
                  if pe.inside(pe.word(store+i+2), ".data")]
    require(len(candidates) == 1, name+" ambiguous instance store")
    site = store+candidates[0]
    slot = pe.word(site+2)
    start = site+offset
    mask = list(pe.image[start:start+length])
    for i in masks:
        mask[i:i+4] = [None]*4
    loads = [pe.lo+i-2 for i in locations(pe.code, struct.pack("<I", slot))
             if pe.code[i-2] == 0x8b and (pe.code[i-1] & 0xc7) == 5]
    require(loads, name+" missing global loads")
    return dict(slot=addr(slot), store=addr(site), source="ESI" if modrm == 6 else "EDI",
                mov_load_count=len(loads), example_load=addr(loads[0]), live_identity=LIVE,
                signature=signature(pe, start, mask, site+2, slot))


def initializer(pe, factory, descriptor):
    """Decode the allocation check and direct initializer transfer on this build."""
    b = pe.image
    push = b.index(b"\x68"+struct.pack("<I", descriptor), factory, factory+7)
    require(pe.word(push+12) == descriptor+28, "Unexpected allocation metadata")
    after_call = b.index(b"\xff\xd2", push, push+40)+2
    body = b.index(b"\x74", after_call, after_call+10)+2
    for prefix in ("", "57 8b f8", "56 8b f0", "6a 40 6a 20 8b c8", "8b c8", "50"):
        seq = bytes.fromhex(prefix)
        at = body+len(seq)
        if b.startswith(seq, body) and b[at] in (0xe8, 0xe9):
            return pe.branch(at), "direct", at
    return body, "inline", None


def analyze_class(pe, stubs, index, name):
    start = index[name]
    ref, _, prefix = stubs[start]
    descriptor, table = pe.word(ref+5), pe.word(ref+25)
    factory = pe.word(table+4)
    require(pe.inside(descriptor, ".data") and pe.inside(table, ".rdata")
            and pe.inside(factory, ".text"), name+" invalid descriptor")
    if pe.image[factory:factory+3] == b"\x33\xc0\xc3":
        require(name == "sUnitManager", name)
        child = stubs[index["sScrOmManager"]][0]
        require(pe.word(child-5) == descriptor, "Base descriptor mismatch")
        child_ctor, _, _ = initializer(pe, pe.word(pe.word(child+25)+4), pe.word(child+5))
        transfer = child_ctor+3
        ctor, kind = pe.branch(transfer), "base via sScrOmManager (factory returns null)"
    else:
        ctor, kind, transfer = initializer(pe, factory, descriptor)
    # Match a primary vptr assignment whose fifth entry returns exactly this DTI.
    getter_code = b"\xb8"+struct.pack("<I", descriptor)+b"\xc3"
    for m in re.finditer(rb"\xc7[\x00\x06\x07]", pe.image[ctor:ctor+128]):
        site = ctor+m.start()
        vtable = pe.word(site+2)
        if pe.inside(vtable, ".rdata"):
            getter = pe.word(vtable+16)
            if pe.inside(getter, ".text") and pe.image.startswith(getter_code, getter):
                break
    else:
        raise ValueError("No matching vtable for "+name)
    size = pe.word(start+7) if prefix == 11 else pe.image[start+7]
    result = dict(name=name, confidence=VERIFIED, registration=addr(start),
                  class_name=addr(pe.word(ref)), size_argument=size, mtdti=addr(descriptor),
                  descriptor_vtable=addr(table), factory_slot_1=addr(factory),
                  initialization=addr(ctor), initialization_kind=kind,
                  transfer=addr(transfer) if transfer else None, vptr_store=addr(site),
                  instance_vtable=addr(vtable), getter_slot_4=addr(getter),
                  signature=registration_signature(pe, stubs, start, descriptor),
                  singleton=singleton(pe, name, ctor, site) if name in STORES else None)
    if name.endswith("Ext"):
        base_ref = stubs[index[name[:-3]]][0]
        require(pe.word(base_ref+5) == pe.word(ref-5), "Ext parent mismatch")
        base_factory = pe.word(pe.word(base_ref+25)+4)
        base_ctor, _, _ = initializer(pe, base_factory, pe.word(ref-5))
        call = pe.image.index(b"\xe8", ctor, site)
        require(pe.branch(call) == base_ctor, "Ext base mismatch")
        result["base_call"] = addr(call)
    return result


def io_evidence(pe):
    """Follow the DirectInput thunk and distinguish console opens from save leads."""
    iats = {entry["symbol"]: int(entry["iat"]["va"], 16) for entry in pe.imports}

    def refs(instruction, target):
        return [pe.lo+x for x in locations(pe.code, instruction+struct.pack("<I", target))]

    thunk, = refs(b"\xff\x25", iats["DirectInput8Create"])
    calls = [addr(pe.lo+m.start()) for m in re.finditer(b"\xe8", pe.code)
             if pe.branch(pe.lo+m.start()) == thunk]
    wide, = refs(b"\xff\x15", iats["CreateFileW"])
    require(pe.image[wide-5] == 0x68, "Expected pushed path")
    path = pe.word(wide-4)
    require(pe.image.startswith("CONOUT$\0".encode("utf-16-le"), path), "Console open changed")
    save, = locations(pe.image, b"DDDA.sav\0")
    pushes = refs(b"\x68", save)
    storage = iats["SteamRemoteStorage"]
    load, = refs(b"\x8b\x3d", storage)
    require(load < pushes[0] < pushes[2] < load+128, "Remote storage name references")
    for push, slot in zip(pushes, (0x28, 0x30, 4)):
        require(pe.image[push-3:push] == bytes([0x8b, 0x42, slot]) and
                pe.image[push+5:push+7] == b"\xff\xd0", "Storage vcall changed")
    writer, = [site for site in refs(b"\x8b\x2d", storage)
               if pe.image.startswith(b"\x56\xff\xd5", site+6)]
    dispatch = pe.image.index(b"\x8b\x02\xff\xd0", writer, writer+64)+2
    return dict(input_thunk=addr(thunk), input_calls=calls, console_literal=addr(path),
                save_literal=addr(save), save_pushes=list(map(addr, pushes)),
                storage_load=addr(load), candidate_writer_load=addr(writer),
                candidate_dispatch=addr(dispatch), save_semantics=LIVE)


def analyze():
    pe = Image(EXE.read_bytes())
    stubs = registrations(pe)
    index = {}
    for start, (ref, _, _) in stubs.items():
        name = pe.string(pe.word(ref))
        if name in NAMES or name == "sScrOmManager":
            require(name not in index, "Duplicate registration for "+name)
            index[name] = start
    classes = [analyze_class(pe, stubs, index, n) for n in NAMES]
    return dict(executable=str(EXE), sha256=pe.digest, architecture="x86",
                image_base=hex(BASE), image_size=pe.size, sections=pe.sections,
                registrar=addr(0xcf5780), imports=pe.imports, io=io_evidence(pe), classes=classes,
                signature_count=len(classes)+len(STORES))


def signatures(data):
    for c in data["classes"]:
        yield c, "MtDTI", c["signature"]
        if c["singleton"]:
            yield c, "slot", c["singleton"]["signature"]


def header(data):
    section = data["sections"][".text"]
    lines = [
        "// Generated by tools/dd1_re/analyze_ddda.py. Do not hand edit.",
        "#pragma once", '#include "sig_scan.hpp"', "", "namespace dd1 {",
        "inline constexpr unsigned textRva = %s;" % section["start"]["rva"],
        "inline constexpr unsigned textSize = %d;" % section["virtual_size"],
        "inline constexpr unsigned textFileOffset = %d;" % section["file_offset"],
        "inline constexpr Signature signatures[] = {",
    ]
    by_name = {c["name"]: c for c in data["classes"]}
    for c, kind, sig in signatures(data):
        is_slot = kind == "slot"
        key = "instance_vtable" if is_slot else "descriptor_vtable"
        child = by_name.get(c["name"]+"Ext") if is_slot else None
        lines.append('    {"%s", %s, %s, %d, %s, %s, %s,' % (
            c["name"], str(is_slot).lower(), sig["site"]["rva"], sig["operand_offset"],
            sig["target"]["rva"], c[key]["rva"], child[key]["rva"] if child else "0"))
        tokens = sig["aob"].split()
        for i in range(0, len(tokens), 24):
            last = i+24 >= len(tokens)
            lines.append('     "'+" ".join(tokens[i:i+24])+('"},' if last else ' "'))
    return "\n".join(lines+["};", "} // namespace dd1", ""])


def pair(location):
    if not location:
        return "—"
    return "`%s/%s`" % (location["va"][2:], location["rva"][2:])


def report(data):
    rows = [
        "# Dark Arisen x86 binary evidence", "",
        "Offline analysis of `%s`. SHA-256 `%s`." % (data["executable"], data["sha256"]),
        "Run `python tools/dd1_re/analyze_ddda.py` from the repository root with Python 3.7+."
        " The analyzer reads only the executable and regenerates this report, `ddda_analysis.json`"
        " and `games/dd1_coop/src/signatures.generated.hpp`. A hash mismatch or ambiguous"
        " signature stops generation.", "",
        "All address pairs are hexadecimal **VA/RVA** at preferred base `00400000`."
        " Sizes and file offsets below are hexadecimal. No live observations were made.", "",
        "| Section | Start | Virtual size | Raw offset | Raw size |",
        "|---|---|---:|---:|---:|",
    ]
    for name, sec in data["sections"].items():
        rows.append("| %s | %s | %X | %X | %X |" % (
            name, pair(sec["start"]), sec["virtual_size"], sec["file_offset"], sec["raw_size"]))
    rows += [
        "", "## Type registration · VERIFIED STATIC", "",
        "The x86 stubs push flags, allocation size, parent and literal name, load ECX with"
        " a writable global and call %s. The shared routine stores the name at +4,"
        " links the parent at +0x10 and packs size and flags at +0x18. Each stub installs"
        " a descriptor vptr at the same ECX address with `C7 05`." % pair(data["registrar"]),
        "", "| Type | Name | Registration | Size (hex) | MtDTI | Descriptor vtable | Factory (+4) |",
        "|---|---|---|---:|---|---|---|",
    ]
    for c in data["classes"]:
        rows.append("| %s | %s | %s | %X | %s | %s | %s |" % (
            c["name"], pair(c["class_name"]), pair(c["registration"]), c["size_argument"],
            pair(c["mtdti"]), pair(c["descriptor_vtable"]), pair(c["factory_slot_1"])))
    rows += [
        "", "## Instance identity · VERIFIED STATIC", "",
        "For allocating factories the descriptor push and +0x1C load precede a virtual"
        " allocator call. Follow the success arm to a direct call/jump or inline initializer."
        " The primary vptr store is selected by a second check. Entry +0x10 of the"
        " instance table points to `mov eax, descriptor / ret`, excluding embedded objects"
        " and temporary base vtables. Inline addresses mark blocks inside the factory."
        " These labels do not establish callable ABIs.", "",
        "| Class | Path | Transfer | Initializer | vptr store | Instance vtable | Type getter |",
        "|---|---|---|---|---|---|---|",
    ]
    for c in data["classes"]:
        rows.append("| %s | %s | %s | %s | %s | %s | %s |" % (
            c["name"], c["initialization_kind"], pair(c["transfer"]), pair(c["initialization"]),
            pair(c["vptr_store"]), pair(c["instance_vtable"]), pair(c["getter_slot_4"])))
    rows += [
        "", "## Manager slots · VERIFIED STATIC", "",
        "Each absolute store uses the register that installed the matching primary vptr."
        " Counts include byte references of the form `8B /r [disp32]` in .text."
        " Dereferenced objects, lifetime and party membership **NEEDS LIVE SPIKE**.", "",
        "| Class | Global pointer slot | Store | Source | MOV loads | Example load |",
        "|---|---|---|---|---:|---|",
    ]
    for c in data["classes"]:
        s = c["singleton"]
        if s:
            rows.append("| %s | %s | %s | %s | %d | %s |" % (
                c["name"], pair(s["slot"]), pair(s["store"]), s["source"],
                s["mov_load_count"], pair(s["example_load"])))
    rows += [
        "", "`sUnitManager` returns zero (`33 C0 C3`) in its factory slot."
        " The indicated transfer is from the initializer of its registered child `sScrOmManager`."
        " No dedicated base singleton was established. Keep it unresolved.", "",
    ]
    for c in data["classes"]:
        if "base_call" in c:
            rows.append("`%s` calls the base constructor at call site %s before installing its"
                        " derived vptr. The probe accepts either table for this slot.\n"
                        % (c["name"], pair(c["base_call"])))
    rows += [
        "## Imports · VERIFIED STATIC", "",
        "Standard and delay tables were walked. Sites are absolute `FF 15` calls or"
        " `FF 25` jumps via each IAT slot. Register-mediated uses can escape this list."
        " File imports alone do not identify a save or an upload. No Steam P2P interface"
        " getter was found among these imports.", "",
        "| DLL | Symbol | Delay | IAT | Indirect sites |", "|---|---|---|---|---|",
    ]
    for entry in data["imports"]:
        rows.append("| %s | %s | %s | %s | %s |" % (
            entry["dll"], entry["symbol"], entry["delay"], pair(entry["iat"]),
            ", ".join(map(pair, entry["indirect_call_or_jump_sites"])) or "—"))
    io = data["io"]
    rows += [
        "", "### Input and storage call sites", "",
        "**VERIFIED STATIC** DirectInput8Create has an IAT jump thunk at %s."
        " Three direct calls target it at %s." % (
            pair(io["input_thunk"]), ", ".join(map(pair, io["input_calls"]))), "",
        "The direct CreateFileW call pushes `CONOUT$` at %s. The `DDDA.sav` literal at %s"
        " has five push sites at %s." % (
            pair(io["console_literal"]), pair(io["save_literal"]),
            ", ".join(map(pair, io["save_pushes"]))), "",
        "At %s code loads the SteamRemoteStorage import into EDI. The first three filename"
        " pushes feed virtual calls through +0x28, +0x30 and +4. A second path loads"
        " the same import into EBP at %s, selects a string from object +0x4C8, pushes"
        " EDI, EBX and that string, then calls slot zero at %s." % (
            pair(io["storage_load"]), pair(io["candidate_writer_load"]),
            pair(io["candidate_dispatch"])), "",
        "**NEEDS LIVE SPIKE** Correlate that slot-zero candidate with actual serialized"
        " bytes, filename and completion before treating it as a write. Trace the caller"
        " back to sSave. The generic WriteFile sites and cloud dispatch do not establish"
        " the serialization boundary or a Rift upload.", "",
        "## Masked signatures · VERIFIED STATIC", "",
        "All %d signatures matched exactly once over the full .text virtual extent,"
        " including overlapping starts. `??` masks each address or rel32 byte."
        " Repeated registration shapes use nearby decoded registration context with"
        " intervening unknown bytes masked. Add the decimal offset to the hit and"
        " read a little-endian VA. Require both site and operand to agree with this build."
        " A unique registration signature identifies metadata, not a safe detour." % data["signature_count"],
    ]
    for c, kind, sig in signatures(data):
        rows += ["", "### %s %s" % (c["name"], kind), "",
                 "Site %s · operand +%d · target %s · count **%d**" % (
                     pair(sig["site"]), sig["operand_offset"], pair(sig["target"]), sig["count"]),
                 "", "```text", sig["aob"], "```"]
    return "\n".join(rows) + "\n\n" + PLAN


PLAN = """## Phase 1B · NEEDS LIVE SPIKE

Phase 1A only samples descriptors and manager vptrs. A stable sample does not prove
a game-thread safe point. Establish a frame boundary and distinguish load, cutscene,
save and teardown before attempting mutations. Use disposable offline profiles and
a reversible test harness for future gameplay experiments. Stop on any unknown build,
ambiguous site, stale object or unexpected persistence.

### A. Extra puppet X

Trace sPlayerManager and sUnitExt registration, update and removal while comparing
one through four occupied seats. Correlate uPlayer and uCmc getters with actor
lifetimes. In an isolated trial, create one transient actor at the confirmed frame
boundary. Require one update per frame, unchanged canonical roster, no fifth-seat
array write, and complete teardown on warp and disconnect. Reject an allocation
that aliases a canonical seat.

### B. Parked Main Pawn

Record sPawnManager ownership, cPawnInfo identity and cAIActionInterfaceCmc scheduling
across a zone change. Track the owner's pawn independently of rented actors.
Test reversible AI, collision and targeting suppression while preserving progression
and the voice handle. Require the original identity and rewards after rebind,
disconnect and reload. Abort on duplicate registration.

### C. Ghost speaker

Correlate cPwnMsgArcManager and cPwnMsgLoadManager requests with rCmcMsgConfig,
cPlActCmcTalk and the final sSoundExt dispatch. Log line key, speaker, utterance,
thread and subtitle timing. Test a single granted line from the parked pawn,
suppress duplicate grants, then cancel during unload. Require one audible line
and matching subtitle without activating AI or replaying a stale handle.

### D. PreSaveSanitizer and Rift uploads

Trace sSave through serialization, file open, WriteFile, completion and replacement
for manual and automatic saves. Separate SteamRemoteStorage from Rift traffic by
following cOnlinePawnInfo, cNetStoragePawn and cNetPawnList to their submitters.
First prove a default-deny upload gate with a local sink and no external delivery.
Before serialization snapshot the canonical party, set the dirty marker and run
beginVanillaSaveWrite. Exclude ephemeral guests and restore parked pawn data.
Call endVanillaSaveWrite only on terminal success or failure. Test interrupted
writes, recovery and vanilla reload. Require zero guest records, correct local
progress and zero uploads. Keep co-op disabled until both gates are demonstrated.

### E. Steam P2P

Observe SteamAPI_Init, RunCallbacks and Shutdown ownership. Check interface
availability through the optional legacy binding. Start with loopback loss and
reorder tests, then use two consenting private lobby peers. Accept only roster
members with matching build and protocol. Verify disconnect, stale epoch rejection
and reconnect without duplicate callback pumps or shutting down the game's API.

### F. Enemy authority

Track sEnemyManager and sUnit spawn, despawn and ID reuse through a cell reload.
Map each lifetime to a host epoch and sequence. Compare two clients under delayed
damage and duplicate death events. Require host-only damage decisions, a single
reward per eligible owner, bounded correction and rejection of stale updates
after despawn or reconnect.
"""


if __name__ == "__main__":
    evidence = analyze()
    out = ROOT / "docs/re/dd1"
    out.mkdir(parents=True, exist_ok=True)
    files = {
        out / "ddda_analysis.json": json.dumps(evidence, indent=2)+"\n",
        out / "binary_evidence.md": report(evidence),
        ROOT / "games/dd1_coop/src/signatures.generated.hpp": header(evidence),
    }
    for path, content in files.items():
        path.write_bytes(content.encode("utf-8"))
    print(evidence["sha256"], len(evidence["classes"]), "classes,",
          evidence["signature_count"], "unique .text AOBs")
