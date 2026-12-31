# DD Co-op (Dragon's Dogma: Dark Arisen & Dragon's Dogma 2)

True 2–4 player Steam P2P co-op for **Dragon's Dogma: Dark Arisen** (`DDDA.exe`, x86) and **Dragon's Dogma 2** (`DD2.exe`, x64), built around a shared C++20 core (`dd_coop_core`) with Steam Networking Messages Relay + Legacy P2P fallback, strict vanilla save protection, individual progression, instanced loot, and full Pawn Voice Preservation.

## Download & Quick Install (For Players — No Build Tools Needed)

1. Download the latest `dd-coop-v*-win.zip` from **[Releases](https://github.com/vpolovtsev/dd-coop/releases)** and extract the folder anywhere (keep the extracted folder intact so your backups and uninstall manifest stay together).
2. Close `DDDA.exe` and `DD2.exe` completely.
3. Double-click **`Install-DDCoop.bat`**, pick **DD1**, **DD2**, or **Both**, and enter your Player Name and Main Pawn Name.
   - The installer auto-discovers your Steam game folders and `userdata` save folders (letting you choose if multiple Steam accounts exist), creates and strictly verifies an initial vanilla save backup, and deploys transactionally.
4. Launch the game via Steam and use **`F9`** (or **`Insert`** in DD2 for the REFramework menu) to host or join a friend's lobby.
5. **Automatic save backups (no manual refresh needed)**: When you click **Host** / **Join** (or **Backup & Verify** / **`F5`**), DD1 and DD2 automatically create and SHA-256-verify a rolling backup snapshot of your current live saves (up to 5 `auto_<game>_*` snapshots) while never modifying your `initial_vanilla` backup. `Refresh-Backup.bat` is still included as an optional offline tool.
6. To remove the mod at any time and restore any original `dinput8.dll` files, double-click **`Uninstall-DDCoop.bat`** (or run `.\scripts\release_uninstall.ps1 -Game both -RestoreVanillaSaves` to also restore your initial vanilla save backup).

## Architecture & Transport

- **DD1 (`games/dd1_coop`)**: x86 `dinput8.dll` proxy + MinHook + lightweight Win32 GDI overlay + `SteamLegacyTransport` (`SteamNetworking005` / `SteamMatchMaking009`).
- **DD2 (`games/dd2_coop`)**: x64 REFramework plugin (`reframework/plugins/dd2_coop.dll`) + Lua UI (`reframework/autorun/dd2_coop_ui.lua`) + `SteamMessagesTransport` (`SteamNetworkingMessages002` Relay with automatic `LegacyP2P` fallback).
- **Wire Protocol**: Versioned 42-byte `PacketHeader` over 3 channels (`State` unreliable snapshots, `Events` reliable ordered, `Bulk` fragmented CRC32-checked profiles) with connection-nonce scoping and epoch-fenced reseating.

## Party Slot Layout (2P / 3P / 4P)

| Party Size | S0 | S1 | S2 | S3 | Local Engine Seat Mapping |
|---|---|---|---|---|---|
| **1P (Solo)** | Host Arisen | Host Main Pawn (AI) | — | — | `E0`, `E1` |
| **2P** | Host Arisen | Host Main Pawn (AI) | P2 Arisen | P2 Main Pawn (AI) | `E0`, `E1`, `E2`, `E3` |
| **3P** | Host Arisen | Host Main Pawn (AI) | P2 Arisen | P3 Arisen | P2/P3 Main Pawns parked as ghost speakers |
| **4P** | Host Arisen | P4 Arisen | P2 Arisen | P3 Arisen | All 4 Main Pawns parked; 4th actor uses `X_ExtraPuppet` |

## Pawn Voice Preservation

- **1P / 2P**: Live AI Main Pawns speak natively.
- **3P**: P2 and P3 speak using their own personal Main Pawns' voice profiles (ghost speakers); Host's live AI Main Pawn speaks natively unless **`hostSpeaksIn3P`** is toggled on live.
- **4P**: **All 4 players (including Host P1)** speak using their own personal Main Pawns' voice profiles via `VoiceArbiter` (speaker cooldown, trigger/subject deduplication, critical-warning priority interrupt).
- **3D Spatial Audio & Subtitles**: `computeSpatialAudio` calculates distance attenuation, stereo pan, and directional cues (`[Self]`, `[Ahead Xm]`, `[Left Xm]`, `[Right Xm]`, `[Behind Xm]`); `VoiceSubtitleFeed` formats lore-faithful lines attributed as **`PlayerName (PawnName)`**.

## Save Safety, Individual Progression & Instanced Loot

- **100% Vanilla-Compatible Saves**: Only your own Arisen, Main Pawn, inventory, gold, and canonical rented pawns are ever written. Remote player puppets (including `X_ExtraPuppet`) are transient and excluded by `PreSaveSanitizer` (`containsTransientCoopActor` check).
- **Verified Backup Gate**: `deploy.ps1` and `install_coop.ps1` refuse to deploy unless `save_guard_cli` verifies an initial vanilla backup (`backups/initial_vanilla/<game>`) and checks live saves (creating a verified pre-deploy snapshot if live saves advanced).
- **Rift & Dragonsplague Isolation**: Capcom Rift uploads are blocked during co-op sessions; Dragonsplague/pawn-corruption state never propagates across co-op guests.
- **Individual Progression, Combat, Climbing, Quest Sync & Instanced Loot**:
  - The shared runner and offline tests cover per-player reward accounting, deterministic loot rolls, hit deduplication, climbing, quest progression and motion sync. DD1 kill detection requires an observed HP drop from positive to zero or below. In DD1 4P, the fourth actor (`X_ExtraPuppet`) has pose, climb and voice tracking outside saves.

### Milestone E Stage 2B

- **Kill credit in DD1 and DD2** is determined on each machine. A locally observed lethal HP transition sets `localEngineCredited` unless the mod wrote the lethal HP. On that machine, the mod skips Arisen XP, DCP, gold and active Main Pawn XP/DCP. It still awards a parked Main Pawn XP/DCP. Other machines request XP/DCP for both local characters, including the host when a guest dealt the lethal hit.
- **Parked Main Pawn credit (H3)** still needs a live before-and-after XP capture during wild combat in each game. If DD1 or DD2 already credits a parked host Main Pawn, the extra grant could double-pay that pawn.
- **DD2 progression** uses the verified static `app.ExpDispenser::addExpAndJobPoint` overload. During a save, the mod can queue up to 64 character credits and show the XP notice immediately. The reward log distinguishes queued credits from successful native calls. DD2 gold is a UI notice only (`addGetGoldNotice`) pending a safe currency API. The mod leaves the gold balance and protected storage untouched.
- **DD2 loot** scans live `app.ItemIDEnum` literals `It000001` through `It000064` after world load. Candidates need valid `app.ItemCommonParam` data and must pass both drop-warning and equipment restriction checks. Each grant rechecks item data and `isGetEnable` for the local Arisen. If verification fails, no item is granted.
- **DD2 motion sync** produced successful `app.Character::setMotion` calls (`liveMotionWrites > 0`) in the [live run](docs/re/dd2/milestone_e_live_verify.json). The same run measured zero movement after unparking. Restoration calls the game's `comebackMainPawn()`, refreshes navigation and movement targets, and can request the verified `Come` order for a distant idle pawn. The game controls any repositioning. A follow-up log samples navigation and distance about four seconds later. Actual follow movement, native XP/DCP changes and filtered loot grants still need live verification. Multi-account Steam P2P playtesting also remains pending.

## Quick Install & Uninstall

Close the game first (`DDDA.exe` or `DD2.exe`), then run from an elevated or normal PowerShell prompt in the repo root:

```powershell
# Auto-discover Steam installs + userdata saves, build if needed, backup & verify vanilla saves, and deploy:
.\scripts\install_coop.ps1 -Game both

# Preview without modifying files:
.\scripts\install_coop.ps1 -Game both -WhatIf

# Deploy only DD1 or DD2 with custom paths/names:
.\scripts\install_coop.ps1 -Game dd2 -PlayerName "Arisen" -PawnName "Serene"
```

To cleanly uninstall (removes deployed binaries, Lua scripts, configs, and runtime transient files, restoring any backed-up original `dinput8.dll`):

```powershell
.\scripts\uninstall_coop.ps1 -Game both

# Uninstall AND restore your initial verified vanilla saves:
.\scripts\uninstall_coop.ps1 -Game both -RestoreVanillaSaves
```

## Playing Over Steam P2P

### Dragon's Dogma: Dark Arisen (DD1)
- **`F9`**: Toggle the Win32 GDI in-game co-op overlay (status, lobby controls, `hostSpeaksIn3P`, audio voice toggle, subtitle feed).
- **`F6`**: Host a Steam friends-only co-op lobby (requires verified backup).
- **`F7`**: Open Steam Overlay invite dialog.
- **`F8`**: Trigger a quick pawn callout voice line.

### Dragon's Dogma 2 (DD2)
- Open the **REFramework menu (`Insert`)** → **`DD2 Co-op (Steam P2P)`**, or press **`F9`** for the floating co-op panel (lobby create/invite/leave, live `hostSpeaksIn3P` toggle, audio voice toggle, backup status, and spatial subtitle feed).

### Joining via Steam
- Accept a Steam Overlay invite in-game (displays a 1-click **Join Invited Lobby** button) or launch with Steam's `+connect_lobby <lobbyId>` argument; both runtimes parse `+connect_lobby` for 1-click joining.

### Automatic Rolling Save Backups
Whenever you Host/Join or press **`F5`** / click **`Backup & Verify Saves`** while no co-op session or dirty-session fault is active, DD1 and DD2 automatically snapshot your current live saves into `auto_<game>_<timestamp>` (keeping the 5 most recent snapshots), SHA-256-verify both the snapshot and live files, and update `dd*_coop_config.json`. Your original `initial_vanilla` backup is never modified.

If you ever want to create a verified backup offline with the game closed, you can still run:

```powershell
.\scripts\refresh_backup.ps1 -Game dd1   # or dd2 / both
```

## Building & Running Offline Verification

Requires Visual Studio 2022 BuildTools (MSVC C++20), Ninja, and PowerShell 5.1+:

```powershell
# Build both x86 (DD1) and x64 (DD2) Release targets:
.\scripts\build.ps1 -Arch All

# Run the full offline test suite (unit tests, Steam mocks, cross-arch golden parity,
# save_guard_cli checks, 3x 4-process UDP fault-injected bot soaks, and deploy/uninstall rehearsals):
.\scripts\run_tests.ps1
```

## Troubleshooting & Fault Recovery

- **Save Sanitizer Fault (`SaveSanitizerPhase::Faulted`)**: If a crash or unexpected write leaves a dirty session marker (`dd1_coop_dirty_session.marker` or `reframework/data/dd2_coop_dirty_session.marker`), co-op entry is blocked and Rift uploads remain locked to protect your save.
  1. Ensure the game is closed or stop co-op from the UI.
  2. Verify your backup against your live save folder (or restore vanilla saves via `.\scripts\uninstall_coop.ps1 -Game <dd1|dd2> -RestoreVanillaSaves`).
  3. Re-verify backup in the UI and trigger **`recover_fault`** before re-entering co-op.
- **Deploy Refused ("Active manifest already exists")**: Run `.\scripts\uninstall_coop.ps1 -Game <dd1|dd2|both>` before re-deploying.
- **Game Running Refusal**: Both `install_coop.ps1`/`deploy.ps1` and `uninstall_coop.ps1`/`uninstall.ps1` refuse to run while `DDDA.exe` or `DD2.exe` is active.
