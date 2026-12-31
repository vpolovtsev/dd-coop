import re
from pathlib import Path

sig_path = Path(r"F:\Vibe Coding Projects\antigravity\dd-coop\docs\re\dd2\live_dumps\dd2_coop_native_signatures.txt")
out_path = Path(r"F:\Vibe Coding Projects\antigravity\dd-coop\docs\re\dd2\live_api_map.md")

text = sig_path.read_text(encoding="utf-8", errors="replace")
types = {}
cur = None
for line in text.splitlines():
    m = re.match(r"^=== TYPE (\S+) found=(\S+) managed=(\S+)(?: full=(\S+) methods=(\d+) fields=(\d+) size=(\d+))? ===", line)
    if m:
        cur = {
            "name": m.group(1), "found": m.group(2) == "true", "managed": m.group(3) == "true",
            "methods": [], "fields": [], "parent": "", "size": int(m.group(7) or 0)
        }
        types[cur["name"]] = cur
    elif cur is not None:
        if line.startswith("  PARENT "):
            cur["parent"] = line[9:].strip()
        elif line.startswith("  METHOD "):
            cur["methods"].append(line[9:].strip())
        elif line.startswith("  FIELD "):
            cur["fields"].append(line[8:].strip())

focus = [
    ("app.PawnManager", ["MainPawn", "Pawn", "Hire", "Spawn", "Generate", "Create", "Delete", "Dismiss", "Party", "Rift", "Rent", "List", "Count", "Plague", "Disease", "Voice", "Warp"]),
    ("app.CharacterManager", ["Player", "Pawn", "Chara", "Spawn", "Generate", "Create", "Destroy", "Delete", "Party", "Enemy", "Manual", "Get"]),
    ("app.Character", ["Position", "Hp", "Stamina", "Action", "Motion", "Climb", "Grab", "Hold", "Visible", "Disp", "Collid", "AI", "Think", "Die", "Dead", "Reviv", "Damage", "Hit", "Voice", "Talk", "Job", "Vocation", "Pawn", "Player", "Active"]),
    ("app.EnemyManager", ["Enemy", "List", "Spawn", "Generate", "Create", "Delete", "Kill", "Die", "Count", "Boss"]),
    ("app.TalkManager", ["Talk", "Voice", "Pawn", "Speak", "Play", "Request", "Start", "Stop", "Monologue", "Message", "Sub", "Pitch", "Queue"]),
    ("app.SoundVoiceManager", ["Voice", "Play", "Stop", "Trigger", "Speak", "Pitch", "Pawn", "Chara", "Bank", "Lang", "Event", "Request"]),
    ("app.SoundManagerApp", ["Voice", "Play", "Stop", "Trigger", "Wwise", "Pitch", "Bank", "GameObject", "Pos"]),
    ("app.SaveDataManager", ["Save", "Load", "Auto", "Slot", "Pawn", "Upload", "Network", "Sync", "Write", "Exec", "Request"]),
    ("app.OnlinePawnCacheManager", ["Upload", "Download", "Cache", "Pawn", "Network", "Rift", "Sync", "Send", "Request"]),
    ("app.NetworkManager", ["Upload", "Download", "Pawn", "Rift", "Online", "Offline", "Connect", "Disconnect", "Send", "Sync", "Server", "Auth", "Mode"]),
    ("app.ItemManager", ["Add", "Get", "Drop", "Loot", "Item", "Gold", "Money", "Give", "Reward", "Stock"]),
    ("app.QuestManager", ["Quest", "Accept", "Complete", "Advance", "Progress", "Clear", "Fail", "Phase", "Step", "State", "Start", "Finish"]),
    ("app.PartyTaskController", ["."]),
    ("app.PartyReviveAction", ["."]),
    ("app.FormationManager", ["Party", "Pawn", "Member", "Slot", "Add", "Remove", "Get", "List"]),
    ("app.MessageManager", ["Show", "Sub", "Msg", "Talk", "Pawn", "Voice", "Display", "Request", "Text"]),
]

md = [
    "# Dragon's Dogma 2 (v4.2.0.0) Live-Verified TDB API Map",
    "",
    f"Source: `docs/re/dd2/live_dumps/dd2_coop_native_signatures.txt` ({len(types)} types captured read-only from live `DD2.exe`, SHA-256 `60666c7fab078b3bb3f83c1d5784e599e0b2088a23d0199a7bb9a428c4bff84a`).",
    "",
    "## Summary Table",
    "",
    "| Type | Found | Managed Singleton | Fields | Methods | Size |",
    "|---|---:|---:|---:|---:|---:|",
]
for name, t in types.items():
    md.append(f"| `{name}` | {'yes' if t['found'] else 'no'} | {'yes' if t['managed'] else 'no'} | {len(t['fields'])} | {len(t['methods'])} | 0x{t['size']:X} |")

for name, kws in focus:
    t = types.get(name)
    if not t or not t["found"]:
        continue
    md.append("")
    md.append(f"## `{name}` (managed={t['managed']}, parent=`{t['parent']}`)")
    pat = re.compile("|".join(kws), re.IGNORECASE)
    f_hits = [f for f in t["fields"] if pat.search(f)][:24]
    m_hits = [m for m in t["methods"] if pat.search(m)][:36]
    if f_hits:
        md.append("### Key Fields")
        for f in f_hits:
            md.append(f"- `{f}`")
    if m_hits:
        md.append("### Key Methods")
        for m in m_hits:
            md.append(f"- `{m}`")

out_path.write_text("\n".join(md) + "\n", encoding="utf-8")
print(f"Wrote {out_path} ({len(md)} lines, {len(types)} types)")
