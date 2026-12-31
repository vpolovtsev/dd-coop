"""Offline DDDA PE32 evidence. Run from the repo root with Python 3.8+.

Uses only the read-only routines in analyze_ddda. Never invoke its generator.
No process access, game execution, save discovery or binary writes.
"""
import importlib.util
import json
import re
import struct
import sys
from collections import Counter, defaultdict
from pathlib import Path

sys.dont_write_bytecode = True
import analyze_ddda as base

OUT = Path(__file__).resolve().parents[2] / "docs/re/dd1"
V = base.VERIFIED
C = "CANDIDATE \u2014 VERIFY IN LIVE SPIKE 1B"
A = base.addr
REG = "eax ecx edx ebx esp ebp esi edi".split()
REQUESTED = """mVoice mVoicePitch mVoiceType mTalkPreset mTalkChkInterval
mTalkReqTimer mPwnMsgArcMgr mOnlineMode mOnlinePawnInfo mClearSaveData
mJumpStageNo mAreaNo mHp mMaxHp mStamina""".split()
EXTRA = """UnitList mpPlayer mSaveBin mSaveDataAll mPl mPlCmcEditAndParam
mTargetPos mAtckTargetPos mNetUniqueId mEmployCnt mLentCnt mEdit mParam
mPlayerDataManual mPlayerDataBase mMsgNo mSpeakerHistory mPlayerData
mUseSceneTalk mLastUploadPawnLevel mPawnOpenType mRomPawnUniqueID
mPawnType mPawnID mIsCmcLost mPawnEdit mPlEdit mBorrowPawnNum mLentPawnNum
mPawnHistory mPawnHistoryNum mNewCreateSaveData mSaveDataCmcArray""".split()


def va(a):
    return int(a["va"], 16)


def imm(x):
    return struct.pack("<I", x)


def hx(x):
    return f"0x{x:X}"


def refs(p, value):
    return [p.lo + i for i in base.locations(p.code, imm(value))]


def read_inputs():
    seed = json.loads((OUT / "ddda_analysis.json").read_text(encoding="utf-8"))
    p = base.Image(base.EXE.read_bytes())  # enforces digest, PE32, x86 and preferred base
    base.require(seed["sha256"] == p.digest and int(seed["image_base"], 16) == base.BASE
                 and seed["sections"] == p.sections and seed["imports"] == p.imports
                 and seed["io"] == base.io_evidence(p), "Phase 1A evidence mismatch")
    stubs = base.registrations(p)
    desc = {}
    for start, (r, _, length) in stubs.items():
        d = p.word(r + 5)
        size = p.word(start + 7) if length == 11 else p.image[start + 7]
        desc[d] = dict(name=p.string(p.word(r)), registration=A(start), size=size,
                       parent=A(p.word(r - 5)), descriptor_vtable=A(p.word(r + 25)))
    classes = {row["name"]: row for row in seed["classes"]}
    base.require(set(classes) == set(base.NAMES) and len(classes) == 22 and
                 sum(bool(c["singleton"]) for c in classes.values()) == 7, "Seed set changed")
    # Only accept a table if slot 4 is a literal DTI getter and slots 0..3 are code.
    getters = {p.lo + m.start(): p.word(p.lo + m.start() + 1)
               for m in re.finditer(rb"\xb8....\xc3", p.code, re.S)
               if p.word(p.lo + m.start() + 1) in desc}
    tables = {a - 16: getters[p.word(a)] for a in range(*p.bounds(".rdata"), 4)
              if p.word(a) in getters and all(p.lo <= p.word(a - j) < p.hi
                                             for j in (4, 8, 12, 16))}
    for name, c in classes.items():
        t, d = va(c["instance_vtable"]), va(c["mtdti"])
        info = desc[d]
        base.require(tables[t] == d and info["name"] == name and info["size"] == c["size_argument"]
                     and info["registration"] == c["registration"]
                     and info["descriptor_vtable"] == c["descriptor_vtable"]
                     and p.word(va(c["vptr_store"]) + 2) == t, name)
        if c["singleton"]:
            slot = c["singleton"]
            base.require(p.word(va(slot["store"]) + 2) == va(slot["slot"]), name + " slot")
    return p, seed, classes, desc, tables


def vtable(p, t, tables, desc):
    d = tables[t]
    stop = va(desc[d]["descriptor_vtable"])
    entries = []
    a = t
    while a != stop and (a == t or a not in tables) and p.lo <= p.word(a) < p.hi:
        entries.append(dict(index=len(entries), offset=hx(a - t), entry=A(a),
                            target=A(p.word(a)), confidence=V))
        a += 4
    reason = ("descriptor table" if a == stop else "another getter-backed table"
              if a in tables else "non-code pointer")
    return dict(address=A(t), count=len(entries), stop=A(a), boundary=reason,
                extent_confidence=C, slots=entries)


def type_evidence(p, classes, desc, tables):
    names = set(classes) | {"uCnsJointExBigEnemy", "uPlayerBase", "cAIActionInterface",
                            "sGameSys", "cPlayerInfo", "cCmcInfo", "sNetworkExt",
                            "cNetStoragePawn::cSaveData", "uEnemy", "cRomPawnManager", "MtFile", "MtFileEx",
                            "sSave::playerData", "sSave::saveDataAllDA", "cSAVE_DATA_CMC"}
    result = {}
    targets = defaultdict(list)
    for name in sorted(names):
        if name in classes:
            t = va(classes[name]["instance_vtable"])
        else:
            t, = [v for v, d in tables.items() if desc[d]["name"] == name]
        d = tables[t]
        info = desc[d]
        tab = vtable(p, t, tables, desc)
        parent = va(info["parent"])
        row = dict(**info, confidence=V, mtdti=A(d), getter=A(p.word(t + 16)),
                   parent_name=desc.get(parent, {}).get("name") if parent != d else None,
                   self_parent_argument=parent == d, vtable=tab)
        # Byte occurrences are not necessarily aligned instructions.
        for label, target in (("descriptor", d), ("vtable", t)):
            row[label + "_xrefs"] = [dict(operand=A(a), context_start=A(a - 6),
                                           context=p.image[a-6:a+8].hex(), confidence=C)
                                     for a in refs(p, target)]
        if name in classes:
            c = classes[name]
            for key in ("factory_slot_1", "initialization"):
                if key == "initialization" and c["initialization_kind"] == "inline":
                    continue
                a = va(c[key])
                row[key] = dict(target=A(a), callers=[], confidence=V)
                targets[a].append(row[key]["callers"])
        result[name] = row
    for m in re.finditer(rb"[\xe8\xe9]", p.code):
        a = p.lo + m.start()
        for group in targets.get(p.branch(a), ()):
            group.append(dict(site=A(a), op="call" if p.image[a] == 232 else "jmp", confidence=C))
    return result


def compare(types, left, right):
    x, y = [types[n]["vtable"]["slots"] for n in (left, right)]
    rows = []
    for i in range(max(len(x), len(y))):
        l, r = [s[i]["target"] if i < len(s) else None for s in (x, y)]
        rows.append(dict(index=i, offset=hx(4*i), left=l, right=r, confidence=V,
                         relation="shared" if l == r else "different" if l and r else "unpaired"))
    return dict(left=left, right=right, counts=dict(Counter(r["relation"] for r in rows)),
                slots=rows)


# MT property records. Name and tag are adjacent stack stores. The next two
# dwords hold the receiver and field address. PUSH shifts ESP by four, including
# when the compiler schedules the field store before the name.
NAME_TAG = re.compile(rb"\xc7\x44\x24(.)....\xc7\x44\x24(.)....", re.S)
APPEND = (0x4027A0, 0xCF73F0)
TYPES = {1: "object", 2: "object pointer", 3: "bool", 4: "u8", 6: "u32",
         10: "s32", 12: "f32", 20: "vector"}


def field(p, a, function, size):
    b = p.image
    copy = re.search(rb"\x8b([\xd9\xf1\xf9])", b[function:function+26])
    if not copy:
        return
    receiver = (copy[1][0] >> 3) & 7
    start, end = a - 20, a + 40
    stack = b[a+3]
    # Only match local LEA reg,[this+disp8/32] or a terminal ADD this,imm32
    # with the old receiver already saved. Reject indexed/negative/out-of-size.
    for ip in range(start, end):
        op, modrm = b[ip:ip+2]
        mode, dst, src = modrm >> 6, (modrm >> 3) & 7, modrm & 7
        if src != receiver:
            continue
        if op == 0x8D and mode in (1, 2):
            n = 1 if mode == 1 else 4
        elif op in (0x81, 0x83) and mode == 3 and dst == 0:
            n, dst = (4 if op == 0x81 else 1), src
        else:
            continue
        offset = int.from_bytes(b[ip+2:ip+2+n], "little", signed=True)
        if not 0 < offset < size:
            continue
        def stores(reg, delta):
            op = bytes([0x89, 0x44 + 8*reg, 0x24])
            for j in range(start, end):
                if not b.startswith(op, j):
                    continue
                # Only PUSH of the stack record pointer can change ESP here.
                between = b[min(j, a):max(j, a)]
                push = re.search(rb"[\x50-\x52]\x8b[\xcb\xcf\xce]", between)
                adjust = (4 if j > a else -4) if push else 0
                if b[j+3] == stack + delta + adjust:
                    yield j
        obj = next((s for s in stores(receiver, 8) if op == 0x8D or s < ip), None)
        member = next((s for s in stores(dst, 12) if ip+n+2 <= s), None)
        if obj is None or member is None:
            continue
        tag = p.word(a+12)
        result = dict(offset=hx(offset), raw_tag=hx(tag), type_hint=TYPES.get(tag & 255),
                      type_confidence=C, address_op=A(ip), address_bytes=b[ip:ip+2+n].hex(),
                      receiver_store=A(obj), field_store=A(member), receiver=REG[receiver],
                      confidence=V)
        if tag & 0x200000:
            for j in range(a+16, a+43):
                if b.startswith(b"\xc7\x44\x24", j) and b[j+3] in (stack+16, stack+20):
                    result["count_immediate"] = p.word(j + 4)
        return result


def reflection(p, desc, tables):
    b = p.image
    functions = defaultdict(list)
    for t, d in tables.items():
        functions[p.word(t + 12)].append((t, d))
    names = set(REQUESTED + EXTRA)
    hits = defaultdict(list)
    for sec in (".rdata", ".data"):
        lo, hi = p.bounds(sec)
        for m in re.compile(rb"(?<![A-Za-z0-9_])(?:m[A-Zp]\w{1,62}|UnitList)\x00").finditer(b, lo, hi):
            name = m[0][:-1].decode("ascii")
            if name in names or re.match(r"m(?:Voice|Talk|PwnMsg|Cmc|Hp|HP|Stamina)", name):
                hits[name].append(m.start())
    out = {}
    for name in sorted(names | set(hits)):
        out[name] = []
        for literal in hits[name]:
            row = dict(string=A(literal), xrefs=[], confidence=V)
            out[name].append(row)
            for ptr in refs(p, literal):
                a = ptr-4
                x = dict(operand=A(ptr), confidence=C)
                row["xrefs"].append(x)
                match = NAME_TAG.match(b, a)
                if not match or b[a+11] != b[a+3]+4:
                    continue
                x.update(name_store=A(a), raw_tag=hx(p.word(a+12)), confidence=V)
                call = next((j for j in range(a+16, a+86)
                             if b[j] == 232 and p.branch(j) in APPEND), None)
                if call is None:
                    continue
                x.update(append_call=A(call), append_target=A(p.branch(call)))
                # A nearby entry alone is insufficient. Require the aligned
                # frame prologue, matching epilogue, and a unique getter owner.
                f = b.rfind(b"\x55\x8b\xec\x83\xe4\xf8", max(p.lo, a-65536), a)
                end = b.find(b"\x8b\xe5\x5d\xc2\x04\x00", f, f+65536)
                if not f < a < call < end or len(functions.get(f, ())) != 1:
                    continue
                t, d = functions[f][0]
                owner = desc[d]
                x.update(owner=owner["name"], createProperty=A(f), vtable=A(t),
                         mtdti=A(d), size=owner["size"], getter=A(p.word(t+16)))
                member = field(p, a, f, owner["size"])
                if member:
                    x["field"] = member
    return out



# Straight-line subset used after absolute singleton loads. Stop at the first
# unknown opcode, transfer or register kill. Do not resynchronize in immediates.
def follow(p, start, root, limit):
    b, i = p.image, start
    aliases, vptrs, methods, pushed = {root}, set(), {}, False
    accesses = []
    for _ in range(12):
        op, m = b[i:i+2]
        if op == 0xE8:
            target = p.branch(i)
            if (1 in aliases or pushed) and p.lo <= target < p.hi:
                return accesses, dict(site=A(i), target=A(target), kind="rel32",
                                      via="stack" if pushed else "ecx")
            break
        if op == 0xFF and 0xD0 <= m <= 0xD7 and (m & 7) in methods:
            return accesses, dict(site=A(i), kind="virtual", offset=hx(methods[m & 7]))
        if 0x50 <= op <= 0x57:
            pushed |= op-0x50 in aliases
            i += 1
            continue
        if op in (0x68, 0x6A, 0x90):
            i += {0x68: 5, 0x6A: 2, 0x90: 1}[op]
            continue
        if op in (0xA1, 0xA3) or 0xB8 <= op <= 0xBF:
            if op != 0xA3:
                dst = 0 if op == 0xA1 else op-0xB8
                aliases.discard(dst)
                vptrs.discard(dst)
                methods.pop(dst, None)
            i += 5
            continue
        if op not in (0x8B, 0x89, 0x8A, 0x88, 0x8D, 0x38, 0x39, 0x3B, 0x85,
                      0x80, 0x81, 0x83, 0xC6, 0xC7, 0x33):
            break
        mode, reg, rm = m >> 6, (m >> 3) & 7, m & 7
        if op in (0x80, 0x81, 0x83) and reg != 7:
            break
        j, index, scale = i+2, None, 1
        if mode != 3 and rm == 4:
            sib = b[j]
            j += 1
            rm, idx, scale = sib & 7, (sib >> 3) & 7, 1 << (sib >> 6)
            if idx != 4:
                index = idx
        size = 1 if mode == 1 else 4 if mode == 2 or (mode == 0 and rm == 5) else 0
        disp = int.from_bytes(b[j:j+size], "little", signed=True)
        j += size + {0x80: 1, 0x81: 4, 0x83: 1, 0xC6: 1, 0xC7: 4}.get(op, 0)
        if mode == 0 and rm == 5:
            rm = None
        if mode != 3 and rm in aliases and 0 <= disp < limit:
            action = ("read" if op in (0x8A, 0x8B) else "address" if op == 0x8D
                      else "write" if op in (0x88, 0x89, 0xC6, 0xC7) else "test/read")
            row = dict(site=A(i), offset=hx(disp), action=action, code=b[i:j].hex())
            if index is not None:
                row.update(index=REG[index], scale=scale)
            accesses.append(row)
        if op in (0x8B, 0x8D, 0x33, 0x8A) or (op in (0x89, 0x88, 0xC6, 0xC7) and mode == 3):
            dst, src = (rm, reg) if op in (0x89, 0x88, 0xC6, 0xC7) else (reg, rm)
            if op in (0x8A, 0x88, 0xC6):
                dst &= 3
            copy = mode == 3 and op in (0x89, 0x8B)
            load = mode != 3 and op == 0x8B and index is None
            alias = copy and src in aliases
            vptr = load and src in aliases and disp == 0
            slot = load and src in vptrs and 0 <= disp < 0x800 and disp % 4 == 0
            aliases.discard(dst)
            vptrs.discard(dst)
            methods.pop(dst, None)
            if alias:
                aliases.add(dst)
            if vptr:
                vptrs.add(dst)
            if slot:
                methods[dst] = disp
        i = j
    return accesses, None


def ranked(rows):
    return [dict(key=k, count=n, example=A(rows[k][0]), confidence=C)
            for k, n in sorted(((k, len(set(sites))) for k, sites in rows.items()),
                               key=lambda kv: (-kv[1], kv[0]))]


def managers(p, classes):
    results = {}
    for name, c in classes.items():
        anchor = c["singleton"]
        if not anchor:
            continue
        ext = classes.get(name+"Ext", c)
        loads, other = [], []
        offsets, calls = defaultdict(list), defaultdict(list)
        for a in refs(p, va(anchor["slot"])):
            if p.image[a-2] == 0x8B and p.image[a-1] & 0xC7 == 5:
                reg, start = (p.image[a-1] >> 3) & 7, a-2
            elif p.image[a-1] == 0xA1:
                reg, start = 0, a-1
            else:
                other.append(A(a))
                continue
            data, call = follow(p, a+4, reg, ext["size_argument"])
            for access in data:
                offsets[access["offset"]].append(va(access["site"]))
            row = dict(load=A(start), reg=REG[reg], code=p.image[start:a+4].hex(), confidence=C)
            if data:
                row["accesses"] = data
            if call:
                key = call["target"]["va"] if "target" in call else "vptr+" + call["offset"]
                calls[key].append(va(call["site"]))
                row["call"] = call
            loads.append(row)
        count = sum(r["code"].startswith("8b") for r in loads)
        base.require(count == anchor["mov_load_count"], name+" MOV count changed")
        results[name] = dict(slot=anchor["slot"], store=anchor["store"], confidence=V,
                             extent=ext["name"], mov_8b=count, mov_a1=len(loads)-count,
                             hot_offsets=ranked(offsets), hot_calls=ranked(calls), loads=loads,
                             other_operands=other, other_confidence=C)
    return results



def import_paths(p, seed):
    b = p.image
    result = {}
    for imp in p.imports:
        name = imp["symbol"]
        if name not in ("CreateFileW", "CreateFileA", "WriteFile", "SteamRemoteStorage",
                        "SteamAPI_Init", "SteamAPI_RunCallbacks", "SteamAPI_Shutdown"):
            continue
        iat = va(imp["iat"])
        rows = []
        for address in imp["indirect_call_or_jump_sites"]:
            a = va(address)
            base.require(b.startswith(b"\xff\x15" + imm(iat), a), name)
            item = dict(call=address, context_start=A(a-16), bytes=b[a-16:a+22].hex(), confidence=V)
            if name == "SteamRemoteStorage":
                # The returned EAX is copied into ECX. Match the vptr load,
                # function load and first CALL through that same function reg.
                match = re.search(rb"\x8b\x00\x8b\x40(.)|\x8b\x10\x8b\x52(.)", b[a+6:a+38], re.S)
                base.require(match is not None, "RemoteStorage method load")
                end = a+6+match.end()
                call = b.index(b"\xff\xd0" if match[1] else b"\xff\xd2", end, end+32)
                base.require(b"\x8b\xc8" in b[a+6:call], "RemoteStorage receiver")
                item.update(vcall=A(call), offset=hx((match[1] or match[2])[0]),
                            load=A(end-3), dispatch_bytes=b[a:call+2].hex())
            if name.startswith(("Write", "Create")):
                if name == "CreateFileW":
                    item["literal"] = "CONOUT$"  # checked in base.io_evidence
                    item["wrapper"] = dict(site=A(0x1309AA3), caller=A(0x1308645), confidence=V)
                elif a in (0xD0D941, 0xD0DC1A):
                    t = 0x1408B50 if a == 0xD0D941 else 0x1408BA8
                    item["wrapper"] = dict(site=A(p.word(t+40)), vtable=A(t), index=10,
                                           owner="MtFile" if a == 0xD0D941 else "MtFileEx", confidence=V)
                else:
                    frame = b.rfind(b"\x55\x8b\xec", a-8192, a)
                    if frame >= 0:
                        item["nearest_frame"] = dict(site=A(frame), confidence=C)
            rows.append(item)
        result[name] = dict(iat=imp["iat"], sites=rows, confidence=V)
    remote = result["SteamRemoteStorage"]
    base.require([va(r["call"]) for r in remote["sites"]] ==
                 [0x4B7D49, 0xDA2C23, 0xDA3196, 0xDA328F, 0xDA3BAE], "Storage getter set")
    remote["register_loads"] = [dict(site=A(i-2), register=REG[b[i-1] >> 3], confidence=C)
                                for i in refs(p, va(remote["iat"]))
                                if b[i-2] == 0x8B and b[i-1] & 0xC7 == 5]
    remote["register_dispatches"] = []
    for start, end, reg in ((0x4B72BA, 0x4B7334, 7), (0x4B7392, 0x4B73EC, 5),
                            (0xDA3952, 0xDA39A1, 5)):
        base.require(b.startswith(bytes([0x8B, 5+reg*8])+imm(va(remote["iat"])), start),
                     "Storage getter load")
        for j in range(start+6, end):
            if not b.startswith(bytes([0xFF, 0xD0+reg]), j):
                continue
            site = next(a for a in range(j+2, end) if b[a:a+2] in (b"\xff\xd0", b"\xff\xd2"))
            load = b.rfind(b"\x8b\x42", j+2, site)
            slot = b[load+2] if load >= 0 else 0
            base.require(load >= 0 or b[site-2:site] == b"\x8b\x02" or
                         b"\x8b\x10\x8b\x12" in b[j:site], "No slot load")
            remote["register_dispatches"].append(dict(getter=A(j), vcall=A(site),
                offset=hx(slot), save_literal=imm(va(seed["io"]["save_literal"])) in b[j:site],
                bytes=b[j:site+2].hex(), confidence=V))
    return result


# Additional reviewed instruction sequences on the pinned image. Check every
# asserted sequence, resolve E8 again, and keep the literal bytes for auditing.
def paths(p, types):
    b = p.image
    out = defaultdict(list)

    def check(group, a, pattern, observation):
        data = bytes.fromhex(pattern)
        base.require(b.startswith(data, a), f"Changed block {a:08X} {observation}")
        out[group].append(dict(site=A(a), bytes=data.hex(), observation=observation, confidence=V))

    def edge(group, a, target):
        base.require(b[a] == 232 and p.branch(a) == target, f"Changed call at {a:08X}")
        out[group].append(dict(site=A(a), target=A(target), bytes=b[a:a+5].hex(), confidence=V))

    check("A", 0x47EC30, "85c075078b819c090000c34883f80277088b8481a0090000c333c0c3",
          "EAX 0 selects +99C, 1..3 select +9A0+4*(EAX-1), else zero")
    check("A", 0x50163A, "8b35eca48f01", "load sPlayerManager")
    check("A", 0x501656, "b908379a0189742428", "uPlayer descriptor and manager spill")
    check("A", 0x501664, "8b308b5424148974245889b29c090000", "store result through +99C")
    check("A", 0x47EAF9, "b9b0369a01", "uCmc descriptor")
    check("A", 0x47EB03, "8b008984bea009000089b854580000", "store [ESI+EDI*4+9A0] and [EAX+5854]")
    check("A", 0x43D38F, "83fe027718a1eca48f01833c0700740d8bfe8bf0", "index and occupancy guard")
    check("A", 0x43D3D3, "8b919c09000089975c580000", "link +99C into +585C")
    check("A", 0x47EB30, "8b8cbea00900008b068b5030518bceffd2c784bea009000000000000",
          "pass indexed pointer through virtual +30 then clear")
    check("A", 0x47EB6C, "8dbea0090000bb030000008b0f8b068b5030518bceffd2c7070000000083c7044b75e8",
          "three-entry virtual +30 and clear loop")
    check("A", 0x47EC50, "8b8a9c0900005633f633c085c9", "EDX base, zero ESI and EAX")
    for a, offset in ((0x47EC7B, 0x9A0), (0x47EC9F, 0x9A4), (0x47ECC3, 0x9A8)):
        check("A", a, "8b8a"+imm(offset).hex()+"85c9741a", "skip empty pawn entry")
    check("A", 0x47ECE4, "03c14685f6750433c05ec333d2f7f65ec3", "ESI counts non-null entries for DIV")
    check("A", 0x43D4CF, "81ffac0900000f82", "exclusive cursor bound +9AC")
    for a in (0x50165F, 0x50184B, 0x47EAFE):
        edge("A", a, 0x421FE0)
    for a in (0x47EB12, 0x43D3C8, 0x501863):
        edge("A", a, 0xB5A820)
    edge("A", 0x43D3A3, 0x47EB30)
    edge("A", 0x43D3B3, 0x47EAE0)
    edge("A", 0x47E9D1, 0x47EB50)
    edge("A", 0x47EA08, 0x47EB50)

    check("B", 0x47A06C, "889964150000899974150000899968150000", "clear byte, then two dwords")
    check("B", 0x5328DC, "8b0de8a48f013899641500008db164150000", "test pawn-manager +1564")
    check("B", 0x532925, "8b0de8a48f018b81741500003bc3", "test pawn-manager +1574")
    check("B", 0x540CC5, "8b068b50108bceffd28b501c", "AI slot 5 obtains virtual +10 and reads result+1C")
    check("B", 0x540E48, "83a6f8000000fb", "AI slot 6 clears bit 2 at +F8")
    check("B", 0x47A12F, "c70018675901", "cRomPawnManager vptr")
    check("B", 0x47A140, "89b574150000", "store at pawn-manager +1574")
    check("B", 0x73D2CA, "a1e8a48f018b482485c97e5b3bcf7e578b4030", "pawn list bound and backing store")
    edge("B", 0x473587, 0x47B250)
    edge("B", 0x4735A8, 0x47C000)
    edge("B", 0x47B262, 0x787B70)
    edge("B", 0x47B2B9, 0x77B380)
    edge("B", 0x479EB9, 0x77ACE0)

    check("C", 0x437BF7, "c7450000db5501", "sGameSys vptr store")
    check("C", 0x4384CF, "892dbca48f01", "sGameSys EBP publication")
    check("C", 0x4382AD, "c7850cc60a00f8605901", "inline arc-manager vptr at +AC60C")
    check("C", 0x43C423, "c7008c605901", "load-manager vptr")
    check("C", 0x43C38E, "8dbeac860a00c744241003000000", "loop cursor +A86AC, three iterations")
    check("C", 0x43C465, "89876c0e000081c760160000", "store at iterator+E6C and advance by 1660")
    check("C", 0x457B76, "680c819a01ffd0", "config DTI passed to virtual call")
    check("C", 0x43A3D6, "8d8bc07e0a00", "sGameSys reflection loop start")
    check("C", 0x43A3F8, "8b828c518701894c2424", "indexed label and member record")
    check("C", 0x43A47D, "8144241460160000", "advance field address")
    stride = p.word(0x43A481)
    base.require(stride == types["cCmcInfo"]["size"], "Cmc stride")
    for i in range(3):
        name = p.word(0x187518C + i*4)
        offset = p.word(0x43A3D8) + stride*i
        base.require(p.string(name) == "Cmc"+str(i+1), "Cmc label")
        out["C"].append(dict(site=A(0x187518C+4*i), string=A(name), label=p.string(name),
                             offset=hx(offset), stride=hx(stride), confidence=V))
    check("C", 0x43801B, "c706585d5901", "cCmcInfo vptr in initialization loop")
    check("C", 0x78B86E, "8d81c07e0a00", "Cmc1 base")
    check("C", 0x78B8C6, "a1bca48f010520950a00", "Cmc2 base")
    check("C", 0x78B91A, "a1bca48f010580ab0a00", "Cmc3 base")
    for a in (0x54C091, 0x54C164):
        check("C", a, "68a0159a01", "cPlActCmcTalk type argument")
    check("C", 0x43D106, "8d8e0cc60a0051", "push arc-manager address")
    check("C", 0x5014BF, "8d8e0cc60a0051", "push arc-manager address")
    for a in (0x78B87B, 0x78B8D5, 0x78B929, 0x78BA5D, 0x78BAAE, 0x78BAFA):
        check("C", a, "8b8894020000", "read +294")
    check("C", 0x787BA9, "0fb65029885129", "copy byte +29")
    check("C", 0x6A29F7, "68b0369a01", "uCmc type test")
    check("C", 0x6A2A45, "8b90ec3d00008b9298020000525055518b0dd80b8d01",
          "load [actor+3DEC]->+298, push value and actor, load sSound")
    check("C", 0x4B002B, "8b4424208b4c24186a01508a83545800005351565557",
          "pass +5854 low byte in AL and fourth argument on stack")
    check("C", 0x4B0050, "81ec08010000538b9c2418010000558bac24180100003c02", "compare AL to 2")
    check("C", 0x4B08E0, "3db00400007e07b8b0040000eb0c3d50fbffff7d05b850fbffff", "clamp to +/-1200")
    for a, t in [(0x43D10D, 0x78B760), (0x5014C9, 0x78B9C0), (0x54C096, 0x403790),
                 (0x54C169, 0x403790), (0x6A29FC, 0x403790), (0x6A2A5D, 0x4AFF60),
                 (0x4B0041, 0x4B0050), (0x4B0188, 0xDD3570), (0x4B01A6, 0xDD3650),
                 (0x4B01BD, 0x4B08E0), (0x4B090C, 0xDD3A00)]:
        edge("C", a, t)


    check("D", 0x4980FA, "8d7740c70750175601", "sSave receiver and nested +40")
    check("D", 0x496C6B, "c70650195601", "saveDataAllDA vptr")
    check("D", 0x4988E9, "8b0deca48f0133db85db75088b819c090000", "player-manager loop before snapshot")
    check("D", 0x498CCA, "8db740541000e8ebd7ffff8d7750", "two snapshot destinations +105440 and +50")
    check("D", 0x4964EC, "8d460850", "pass playerData+8")
    check("D", 0x4911EB, "8d9d880600008dbd48650000a1bca48f01575653", "Cmc output, item output, game system")
    check("D", 0x491204, "4681c70820000081c3e814000083fe0372e1", "increment index, item and Cmc records three times")
    check("D", 0x447A40, "8b4c24088bd169d260160000538d9c02c07e0a00", "source +A7EC0 + index*1660")
    check("D", 0x447AC2, "81c5e41300008dbb5015000055", "destination +13E4, source +1550")
    check("D", 0x4B7DE0, "0fb6864a060000", "load state +64A")
    check("D", 0x4998B0, "8b86e4b021008d56405250", "buffer and save object +40")
    check("D", 0x4B7B42, "8b85e4b0210083c40c8d4d405150", "buffer and save object +40")
    check("D", 0x40FC19, "68f0985501", "push Savedata[Crunch]")
    base.require(p.string(p.word(0x40FC1A)) == "Savedata[Crunch]", "Save worker name")
    check("D", 0x40FC33, "c70618995501c7466c15000000894670c7467400000800c74678cc985501894e7c",
          "worker vptr, arguments at +70 and +7C, +74 = 0x80000")
    check("D", 0x155992C, "a0fa4000", "worker slot 5")
    check("D", 0x40FAE9, "890d388c8d01c6053c8c8d0101", "publish status and flag")
    check("D", 0x4B84C7, "8a153c8c8d0184d20f843b070000a1388c8d01", "poll same flag and status")
    check("D", 0x4B7BCA, "8985680500008b542414899524080000", "storage pointer and size stores")
    check("D", 0x4B848D, "8d93e6090000681c4f560152", "pass +9E6 and DDDA.sav")
    check("D", 0x4B7E1E, "8d86e6090000506894ca5501", "pass +9E6 and format string")
    check("D", 0x4B7E5F, "8d8ec8040000e8d65cf5ff8ac3c6864a06000003", "set +4C8 and advance to state 3")
    check("D", 0x1309AA3, "33c050506a03506a0368000000406800104601", "console open arguments")
    for owner, entry, site in (("MtFile", 0xD0D920, 0xD0D941), ("MtFileEx", 0xD0DBF0, 0xD0DC1A)):
        base.require(va(types[owner]["vtable"]["slots"][10]["target"]) == entry, owner)
        check("D", site-14, "8b4604515250c744241800000000ff15", owner+" WriteFile with handle at +4")
    for a in (0x4987B0, 0x498BFD, 0x4997A7, 0x4997FC):
        edge("D", a, 0x4964C0)
    for a, t in [(0x4B7955, 0x498C20), (0x4B7B14, 0x498C20), (0x4998BB, 0x40FBD0),
                 (0x4B7B50, 0x40FBD0), (0x40FAD7, 0x40F6E0), (0x1308645, 0x1309AA3)]:
        edge("D", a, t)
    check("D", 0x4B7EE8, "7b7e4b00", "jump table index 3")
    check("D", 0x4B7E7B, "8b8668050000578bbe240800005056", "ESI+568 argument, ESI+824 in EDI")
    check("D", 0x4B7399, "ffd58b74241081c6c8040000", "register getter, name at +4C8")
    check("D", 0x4B73B5, "8b105753518bc88b02ffd0", "push EDI, EBX, ECX then invoke slot zero")
    check("D", 0x4B73EA, "ffd08b0d2c6687018b113bc7", "second dispatch then compare result with EDI")
    check("D", 0x73845C, "bab09a4600", "EDX callback 469AB0")
    check("D", 0x47A0F2, "ba40b94600", "EDX callback 46B940")
    check("D", 0x4691FC, "8d0c408d848ef45800008b4c24108910", "store EDX to +58F4+12*index")
    check("D", 0x469AB3, "68ac799a01", "cNetStoragePawn DTI")
    check("D", 0x469AE4, "c706d82b6101", "cNetStoragePawn vptr")
    check("D", 0x469B11, "89b7f0040000", "store object at +4F0")
    check("D", 0x469F42, "89b7f0040000", "alternate object at +4F0")
    check("D", 0xC9E735, "688c799a01", "cNetStoragePawn::cSaveData DTI")
    check("D", 0xC9E773, "83c00850a1bca48f01", "pass payload+8 with game system")
    check("D", 0x447AE0, "538d98c07e0a00", "fixed first record +A7EC0")
    check("D", 0x46B951, "68a4779a01", "cNetPawnList DTI")
    check("D", 0x46B983, "89861c050000", "list at +51C")
    check("D", 0x46D47E, "89883ce40900", "store +9E43C matching mLastUploadPawnLevel")
    check("D", 0x46D4E2, "8d8358050000508bcb", "separate +558 argument")
    for a, t in [(0x498103, 0x496C60), (0x498957, 0x498C20), (0x498CD0, 0x4964C0),
                 (0x498CDF, 0x4964C0), (0x4964F0, 0x4911B0), (0x4911FF, 0x447A40),
                 (0x447A6C, 0x787B70), (0x447ACF, 0x77B380), (0x4B84EE, 0x4B7DE0),
                 (0x4B7E8A, 0x4B7390), (0x4B87E8, 0x4B7CA0), (0x738461, 0x4691B0),
                 (0x47A0F7, 0x4691B0), (0x469B34, 0xC9E700), (0xC9E77C, 0x447AE0),
                 (0x447AFA, 0x787B70), (0x447B4F, 0x77B4E0), (0xC9EB8E, 0xC9EDD0),
                 (0x469CB1, 0x469EE0), (0x469F64, 0xC9ECB0), (0x46B97A, 0xC97480),
                 (0x46D4EB, 0xDE2AB0), (0x46D4F2, 0x10035B0)]:
        edge("D", a, t)

    steam = {i["symbol"]: i for i in p.imports}
    for name in ("SteamAPI_Init", "SteamAPI_RunCallbacks", "SteamAPI_Shutdown"):
        for site in steam[name]["indirect_call_or_jump_sites"]:
            check("E", va(site), "ff15"+imm(va(steam[name]["iat"])).hex(), name)
    check("F", 0x487BA0, "8b0db0a48f018b412485c0746e3944241473688b41308b4c24148b3c88",
          "sEnemyManager +24 bound and +30 indexed dword vector")
    check("F", 0x487BC1, "8b178b42108bcfffd08b0d34119a01", "virtual getter and uEnemy DTI+4")
    check("F", 0x4A641B, "8b0db0a48f018b11508b4230ffd0", "manager virtual +30")
    check("F", 0x4BA63C, "8b532433c085d274748b4b30", "shared manager list search")
    check("F", 0x433E00, "8b1534119a01", "load uEnemy DTI+4")
    edge("F", 0x4C7A0B, 0x433E00)
    joint = types["uCnsJointExBigEnemy"]
    for ref in joint["vtable_xrefs"]:
        a = va(ref["operand"])-2
        base.require(b[a:a+2] in (b"\xc7\x06", b"\xc7\x07"), "joint store")
        target = imm(va(joint["mtdti"]))
        arg = b.rfind(b"\x68"+target, a-128, a)
        out["F"].append(dict(site=A(a), bytes=b[a:a+6].hex(), confidence=V,
                             observation="joint vptr store", dti_push=A(arg) if arg >= 0 else None))
    check("F", 0x4CC584, "83c8ff89466889466c", "initialize +68/+6C to -1")
    check("F", 0x112EE40, "568bf18b465485c0", "joint slot 8 checks +54")
    return out



# @VA markers become paired locations in Markdown and structured probe lists.
GUIDE = {
"A": ("Player and pawn lifetime", """
@47EC30 selects player +0x99C for EAX=0 and +0x9A0/+0x9A4/+0x9A8 for 1..3. Other values return zero.
@50165F and @47EAFE pass uPlayer and uCmc descriptors to @421FE0.
@50166E stores the player. @47EB05 writes the indexed pawn pointer at +0x9A0 with stride 4.
@47EB0C stores EDI at uCmc.mCmcId.
@43D3D3 copies the player pointer into uCmc.mpPlayer. @43D4CF stops before +0x9AC.
@47EC50 counts occupied entries in ESI and divides by that count at @47ECF1. EAX returns the quotient.
""", """
Trace @43D3A3 to @47EB30 (virtual +0x30 then clear), @43D3B3 to @47EAE0 (create), and bulk removal @47EB50.
Compare frame IDs and addresses with @DB58B0 on one through four seats, warp and teardown.
Count non-null seats and compare ESI at @47ECE7. No persistent count field was established.
Reject fifth-seat writes, aliasing or duplicate updates. Observe an extra actor only outside the canonical array.
"""),
"B": ("Parked Main Pawn and AI", """
@73D2CA tests sPawnManager +0x24 and loads +0x30. @5328DC tests byte +0x1564.
@47A12F installs the cRomPawnManager table before @47A140 stores the result at +0x1574.
@473587 calls @47B250, which copies edit data through @787B70 and uses +0x13E4.
@4735A8 calls @47C000. Neither proximity nor those fields establish main-pawn ownership.
""", """
Watch +0x1564/+0x156C/+0x1574 across hire, release, zone change and reload. Compare actor IDs with
Cmc1..3, cCmcInfo.mPawnType and mOnlinePawnInfo. Treat Cmc1 as the main-pawn hypothesis.
Compare actor slots 8, 16, 90 and 200 for per-frame cadence. AI slots 5 and 6 inspect the type and clear a flag respectively.
Log actual vptrs including derived AI tables. Require one consistent owner and unchanged rewards and voice after rebind.
"""),
"C": ("3P/4P voice and chatter", """
sGameSys publishes at @4384CF into @18FA4BC. Its slot 3 loop @43A3D6 uses the Cmc1..3 names at @187518C.
The three records begin at +0xA7EC0/+0xA9520/+0xAAB80, stride 0x1660. cCmcInfo derives from cPlayerInfo.
The raw tags for cPlayerInfo.mVoiceType (+0x294) and mVoicePitch (+0x298) are 6 and 10.
@4382AD installs cPwnMsgArcManager at +0xAC60C. @43D10D and @5014C9 pass that member to @78B760 and @78B9C0.
The first reads +0x294 at @78B87B, @78B8D5 and @78B929. @43C423 installs cPwnMsgLoadManager.
The loop at @43C38E and @43C465 places each pointer at Cmc record +0x1658 (0xA86AC + 0xE6C - 0xA7EC0).
@457B76 pushes rCmcMsgConfig. @54C096 and @54C169 test cPlActCmcTalk via @403790.
""", """
Test the u32 voice type, s32 pitch and u8 saved voice hypotheses independently.
Follow the uCmc check @6A29FC through @6A2A45 ([actor+0x3DEC]->+0x298), sSound load and @6A2A5D to @4AFF60.
The pawn branch @4B002B reads the ID byte, then @4B0041 calls @4B0050. Compare @4B0188 and @4B01A6 with
@4B01BD to @4B08E0 (clamp +/-1200) and @4B090C to @DD3A00.
Correlate one 3P and one 4P line with talk slots 11/13, speaker ID, message, pitch, subtitle and cancellation.
These separate paths do not prove one end-to-end utterance. Require one audible grant per key and no replay after unload.
"""),
"D": ("PreSaveSanitizer and Rift isolation", """
@4988E9 walks seats before @498957 calls @498C20. One arm calls @4964C0 at @498CD0 and @498CDF
with sSave+0x105440 and +0x50. @4964F0 passes +8 to @4911B0.
@4911FF calls @447A40 three times, advancing output +0x14E8 per record at @491204.
@447A40 indexes game-system +0xA7EC0 by 0x1660. @447AC2 pairs online source +0x1550 with destination +0x13E4.
@787BA9 copies the +0x29 voice byte. Other arms in @498C20 can bypass this loop.
@4998BB and @4B7B50 pass the +0x21B0E4 buffer and +0x40 object to @40FBD0.
@40FC19 references Savedata[Crunch]. @40FC33 sets up a worker with size 0x80000.
Its slot 5 @40FAA0 calls @40F6E0 at @40FAD7 and writes status and a flag at @40FAE9.
@4B84C7 polls the same globals before storage dispatch.
""", """
Observe before @498957, @4B7955 and @4B7B14. Include @4964C0 callers @4987B0, @498BFD, @4997A7 and @4997FC.
Use @40FBD0 as a second checkpoint before worker handoff. Compare manual +0x6E0 and base +0x105AD0 arrays
with the canonical roster, including parked progress. Trace manual, automatic, checkpoint, failure and cancellation separately.
Keep beginVanillaSaveWrite before any snapshot and endVanillaSaveWrite after terminal completion only once coverage is proven.
Keep co-op disabled until reload excludes guests and the independent upload test shows zero external delivery.
"""),
"E": ("Steam lifecycle", """
@407A20 enters SteamAPI_Init, @41DDF0 calls SteamAPI_RunCallbacks and @407AB9 / @407AE8 call SteamAPI_Shutdown.
The parsed Steam imports expose no named P2P getter.
""", """
Record owning thread, callback cadence and shutdown order. Test interface availability separately.
Use loopback loss and reconnect tests. Require one callback pump, matching roster and rejection of stale epochs.
"""),
"F": ("Enemy authority and climbing", """
@487BA0 checks sEnemyManager +0x24, indexes [+0x30] by four and calls slot 4 before comparing with uEnemy DTI+4.
@4C7A0B calls @433E00, which loads the same DTI member. @4A641B dispatches via vptr+0x30 to the shared list search @4BA630.
@4CC522 pushes uCnsJointExBigEnemy DTI. @4CC56A installs the table and @4CC584 initializes +0x68/+0x6C to -1.
@8C3AF3 is a vptr store inside slot 0. Exclude it from creation counts.
""", """
Watch list insertions and removals alongside joint slot 8 at @112EE40 (tests +0x54).
Compare mount, joint switch, release, death and reload. Track host epoch, actor pointer, joint lifetime and ID reuse.
The sentinels alone cannot identify bone IDs. Require single rewards and reject late events for recycled actors.
""")
}

SAVE = """
**Storage.** The first three DDDA.sav pushes feed +0x28, +0x30 and +4. The two later pushes are at @4B8493 and @4B878D.
Trace +0x9E6 at @4B848D and @4B7E1E into +0x4C8 at @4B7E5F.
@4B84EE calls @4B7DE0. State 3 reaches @4B7E7B, taking [ESI+0x568] and [ESI+0x824] into the call @4B7E8A to @4B7390.
At @4B73BE record ECX, filename, buffer, byte count and result. The next +4 call @4B73EA compares its return with EDI.
Check for readback and compare @DA3974 independently. A slot-zero call alone proves neither save ownership nor completion.

**Rift.** @73845C selects @469AB0 via @4691B0, which stores the callback at +0x58F4+12*i.
@469B11 stores cNetStoragePawn at +0x4F0. @469B34 calls @C9E700. @C9E77C invokes @447AE0 on payload+8,
sourcing the fixed first Cmc record. @C9EB8E calls @C9EDD0. Compare the alternate @469F64 to @C9ECB0.
@47A0F2 queues @46B940 separately, with cNetPawnList at +0x51C after @46B97A.
cPawnInfo has a self-referential registration parent argument and no established submitter.

**Isolated probe.** Use a disposable offline profile and local sink with external delivery disabled.
Observe the queue before @738461, payload creation before @469B34 and the write matching mLastUploadPawnLevel at @46D47E.
Test @46D4F2 to @10035B0 as a separate submit lead. Require payload correlation and distinguish listing, retrieval and upload.
No proven terminal Rift gate or link from Steam storage to Rift. Do not rely on a single callback to block traffic.
"""


def paired(x):
    return f"{x:08X}/{x-base.BASE:08X}"


def marked(s):
    return re.sub(r"@([0-9A-F]{6,8})", lambda m: chr(96)+paired(int(m[1], 16))+chr(96), s.strip())


def probes():
    out = {}
    for key, (title, facts, probe) in GUIDE.items():
        text = facts + probe + (SAVE if key == "D" else "")
        addresses = list(dict.fromkeys(int(x, 16) for x in re.findall(r"@([0-9A-F]{6,8})", text)))
        out[key] = dict(title=title, reviewed_path=marked(facts), plan=marked(probe),
                        sites=[A(a) for a in addresses], confidence=C)
    out["D"]["storage_and_network"] = marked(SAVE)
    return out


def fields(properties):
    for name, literals in properties.items():
        for item in literals:
            for ref in item["xrefs"]:
                if "field" in ref:
                    yield name, ref


def roster(p, types, recovered):
    """Join the bounded accessor, named game records and two save destinations."""
    def offset(owner, prop):
        return int(recovered[owner, prop]["offset"], 16)

    player, pawns = p.word(0x47EC36), p.word(0x47EC44)
    count = p.image[0x47EC3E] + 1
    first = p.word(0x43A3D8)
    stride = types["cCmcInfo"]["size"]
    loader = p.word(0x43C390) + p.word(0x43C467) - first
    base.require((player, pawns, count, loader) == (0x99C, 0x9A0, 3, 0x1658), "Roster layout")
    saves = {}
    for branch in ("Manual", "Base"):
        record = (offset("sSave", "mSaveDataAll") +
                  offset("sSave::saveDataAllDA", "mPlayerData" + branch) +
                  offset("sSave::playerData", "mPlCmcEditAndParam") +
                  offset("sSave::playerEditAndParam", "mCmc"))
        saves[branch] = [hx(record+i*types["cSAVE_DATA_CMC"]["size"]) for i in range(count)]
    base.require(saves["Manual"][0] == "0x6E0" and saves["Base"][0] == "0x105AD0", "Save layout")
    return dict(confidence=V, accessor=A(0x47EC30), player_offset=hx(player),
                pawn_offsets=[hx(pawns+4*i) for i in range(count)], pawn_count_limit=count,
                game_system_slot=A(0x18FA4BC), cmc_offsets=[hx(first+i*stride) for i in range(count)],
                load_manager_in_cmc=hx(loader), save_record_offsets=saves,
                saved_voice_in_record=hx(offset("cSAVE_DATA_CMC", "mEdit") +
                                         offset("cSAVE_DATA_EDIT", "mVoice")),
                occupancy=dict(register="ESI", site=A(0x47ECE7), persisted_offset=None),
                interpretation=dict(confidence=C, main_index=0, support_indices=[1, 2],
                                    note="Correlate slot order, hire state and identity independently."))


def report(data):
    types, props, slots = data["types"], data["properties"], data["managers"]
    lines = ["# DDDA Phase 1B probe guide", "",
             "Offline x86 image at 00400000. SHA-256 " + data["sha256"] + ".",
             "Run python tools/dd1_re/deep_re_ddda.py from the repository root.",
             "Addresses are hexadecimal VA/RVA. Add only the RVA to the loaded base. Offsets are in bytes.",
             "VERIFIED STATIC covers checked instructions, raw tags and pointer values. Names for behavior,",
             "native types, table boundaries and runtime identity are hypotheses. No live calls or writes were made.",
             "Use read-only observation on a disposable offline profile. Stop on mismatched identity or unexpected persistence.",
             "", "## Singleton loads", "",
             "Counts measure distinct sites in bounded, straight-line scans. +0 is the vptr.",
             "Sound and storage include the extension sizes. See the JSON for registers, call sites and bytes.", "",
             "|Manager|Slot VA/RVA|8B / A1|Candidate offsets (sites)|",
             "|---|---|---:|---|"]
    for name, m in slots.items():
        hot = ", ".join(f"+{r['key']} ({r['count']})" for r in m["hot_offsets"][:5])
        lines.append(f"|{name}|{paired(va(m['slot']))}|{m['mov_8b']} / {m['mov_a1']}|{hot}|")
    for letter, item in data["spikes"].items():
        lines.extend(["", "## "+letter+". "+item["title"], "", "**"+V+"**", "",
                      item["reviewed_path"], "", "**"+C+"**", "", item["plan"]])
        if letter == "B":
            diff = data["comparisons"]["actors"]
            lines.extend(["", "### Virtual targets", "",
                          f"Of 209 actor slots, {diff['counts']['shared']} have identical targets and "
                          f"{diff['counts']['different']} differ. The actor types share uPlayerBase.",
                          "The AI table has 9 shared, 8 different and 6 unpaired targets against cAIActionInterface.",
                          "Indices are zero-based. The comparison stops before the next DTI-backed table or descriptor.",
                          "The JSON includes all slots. This table omits slots 0, 3 and 4 (teardown, reflection and type).",
                          "", "|Class|Table VA/RVA|Slots|", "|---|---|---:|"])
            for name in ("uCmc", "uPlayer", "uPlayerBase", "cAIActionInterfaceCmc", "cAIActionInterface"):
                tab = types[name]["vtable"]
                lines.append(f"|{name}|{paired(va(tab['address']))}|{tab['count']}|")
            lines.extend(["",
                          "|Slot|uCmc|uPlayer|", "|---:|---|---|"])
            for s in diff["slots"]:
                if s["relation"] == "different" and s["index"] not in (0, 3, 4):
                    lines.append(f"|{s['index']}|{paired(va(s['left']))}|{paired(va(s['right']))}|")
            for n, indices in (("cAIActionInterfaceCmc", (5, 6, 7, 10, 15, 17, 21, 22)),
                               ("cPlActCmcTalk", (11, 13))):
                entries = types[n]["vtable"]["slots"]
                lines += ["", n+" probe slots "+", ".join(
                    f"{i} at {paired(va(entries[i]['target']))}" for i in indices)+"."]
        if letter == "D":
            arrays = data["roster"]["save_record_offsets"]
            lines += ["", "Derived sSave offsets include +0x40, branch, +8 and +0x688.",
                      "Each record carries mEdit.mVoice at +0x2D.", "",
                      "|Branch|Cmc1|Cmc2|Cmc3|", "|---|---|---|---|"]
            for branch, values in arrays.items():
                lines.append("|"+branch+"|"+"|".join(values)+"|")
            lines += ["", item["storage_and_network"], "", "### SteamRemoteStorage dispatches", "",
                      "|Getter VA/RVA|Virtual call VA/RVA|Offset|Source|", "|---|---|---|---|"]
            r = data["imports"]["SteamRemoteStorage"]
            for s in r["sites"] + r["register_dispatches"]:
                a = s.get("call", s.get("getter"))
                via = "IAT" if "call" in s else "register"
                if s.get("save_literal"):
                    via += ", DDDA.sav"
                lines.append(f"|{paired(va(a))}|{paired(va(s['vcall']))}|{s['offset']}|{via}|")
            lines += ["", marked("The only direct CreateFileW call opens CONOUT$ via @1309AA3. "
                                 "MtFile and MtFileEx slot 10 at @D0D920 and @D0DBF0 pass a handle from +4."),
                      "Filter WriteFile by handle and path.",
                      "No direct file site proves a save. The JSON includes surrounding bytes.", ""]
            for name in ("CreateFileW", "CreateFileA", "WriteFile"):
                sites = data["imports"][name]["sites"]
                lines += ["- "+name+" at "+", ".join(paired(va(s["call"])) for s in sites)+"."]
        if letter == "F":
            t = types["uCnsJointExBigEnemy"]
            lines += ["", "Joint DTI "+paired(va(t["mtdti"]))+", size "+hx(t["size"])+
                      ", table "+paired(va(t["vtable"]["address"]))+
                      ". Ten of eleven vptr stores have a nearby push of the matching DTI."]
    lines += ["", "## Reflection evidence", "",
              "The matched slot 3 routine saves ECX, builds a name/tag/receiver/address record and calls",
              "004027A0/000027A0 or its inline equivalent using 00CF73F0/008F73F0. Slot 4 returns the owning DTI.",
              "The table lists the name-store instruction. Raw tags are verified, type hints are candidates.",
              "mMaxHp was absent from the ASCII scan. mHpMax is present. The grass and camera fields below",
              "give no evidence for an online gate or pawn dialogue. The JSON retains unresolved operands.", "",
              "|Owner|Field|Offset|Raw tag|Slot 3 VA/RVA|Name store VA/RVA|", "|---|---|---:|---:|---|---|"]
    for name, r in fields(props):
        if name not in REQUESTED and name not in (
                "mHpMax", "mHpMaxWhite", "mCmcId", "mpPlayer", "mPawnType", "mCmc",
                "mSpeakerHistory", "mTalkHistory", "mMsgNo", "mPawnID", "mSaveDataAll",
                "mLastUploadPawnLevel", "mPlCmcEditAndParam", "mPlayerDataManual", "mPlayerDataBase"):
            continue
        f = r["field"]
        lines.append(f"|{r['owner']}|{name}|{f['offset']}|{r['raw_tag']}|"
                     f"{paired(va(r['createProperty']))}|{paired(va(r['name_store']))}|")
    return "\n".join(lines)+"\n"



def analyze():
    p, seed, classes, desc, tables = read_inputs()
    types = type_evidence(p, classes, desc, tables)
    props = reflection(p, desc, tables)
    pairs = {"actors": ("uCmc", "uPlayer"), "ai": ("cAIActionInterfaceCmc", "cAIActionInterface"),
             "pawn_base": ("uCmc", "uPlayerBase"), "player_base": ("uPlayer", "uPlayerBase")}
    comparisons = {k: compare(types, *names) for k, names in pairs.items()}
    base.require(comparisons["actors"]["counts"] == {"shared": 184, "different": 25}
                 and comparisons["ai"]["counts"] == {"shared": 9, "different": 8, "unpaired": 6},
                 "Table extent")
    recovered = {(r["owner"], name): r["field"] for name, r in fields(props)}
    for key, off in [(("uCmc", "mCmcId"), 0x5854), (("uCmc", "mpPlayer"), 0x585C),
                     (("cSAVE_DATA_EDIT", "mVoice"), 0x29), (("cPlayerInfo", "mVoiceType"), 0x294),
                     (("cPlayerInfo", "mVoicePitch"), 0x298), (("sGameSys", "mPwnMsgArcMgr"), 0xAC60C),
                     (("cCmcInfo", "mOnlinePawnInfo"), 0x1550), (("cSAVE_DATA_CMC", "mOnlinePawnInfo"), 0x13E4),
                     (("sSave::playerEditAndParam", "mCmc"), 0x688),
                     (("cNetStoragePawn::cSaveData", "mCmc"), 8)]:
        base.require(recovered[key]["offset"] == hx(off), str(key))
    base.require(recovered["sSave::playerEditAndParam", "mCmc"]["count_immediate"] == 3 and
                 types["cSAVE_DATA_CMC"]["size"] == p.word(0x49120D) == 0x14E8, "Roster stride")
    base.require(not props["mMaxHp"] and set(REQUESTED)-{n for n, r in fields(props)} == {"mMaxHp"},
                 "Requested property coverage")
    return dict(executable=seed["executable"], sha256=p.digest, image_base=hx(base.BASE),
                architecture="x86", seed="ddda_analysis.json", seed_classes=len(classes),
                method=dict(decoder="targeted x86", confidence_inheritance="Nearest enclosing tag applies",
                            scan="ASCII .rdata/.data names, .text absolute operands, E8/E9 byte matches",
                            limits="No CFG recovery. Manager loads stop at 12 instructions, unknown op or transfer. "
                                   "Ranks count unique sites. Byte matches and call associations may be incidental.",
                            reflection="Slot 3 frame, slot 4 DTI, stack record, LEA/ADD displacement within registered size",
                            tags="Raw immediates only. Type hints and runtime roles need live verification."),
                spikes=probes(), verified_paths=paths(p, types), roster=roster(p, types, recovered),
                properties=props, field_count=len(recovered),
                managers=managers(p, classes), types=types, comparisons=comparisons,
                imports=import_paths(p, seed), storage_literals=seed["io"])


def main():
    capstone = importlib.util.find_spec("capstone") is not None
    print("Capstone available:", capstone, "| using the pinned x86 patterns")
    data = analyze()
    guide = report(data)
    # Keep each small address object on one line without changing its schema.
    encoded = json.dumps(data, ensure_ascii=False, indent=2)
    encoded = re.sub(r'\{\s*"va": "(0x[0-9A-F]+)",\s*"rva": "(0x[0-9A-F]+)"\s*\}',
                     r'{"va": "\1", "rva": "\2"}', encoded) + "\n"
    base.require(json.loads(encoded) == data and len(re.findall(r"^## [A-F]\.", guide, re.M)) == 6
                 and not re.search("@[0-9A-F]{6}", guide), "Output validation")
    for name, contents in (("dd1_offsets_candidates.json", encoded), ("deep_re_spikes.md", guide)):
        path = OUT / name
        path.write_bytes(contents.encode("utf-8"))
        base.require(path.read_text(encoding="utf-8") == contents, "Output mismatch")
        print(name, path.stat().st_size, "bytes")
    print(data["field_count"], "owner/name pairs,", len(data["managers"]), "singleton slots,",
          data["comparisons"]["actors"]["counts"])


if __name__ == "__main__":
    main()

