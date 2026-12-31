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

### What's New in `v0.3.0-alpha` (`modVersion = 2`)

> **Important:** All players in a session must update to `v0.3.0-alpha` (`modVersion = 2`; older `v0.2.x` builds are rejected cleanly at handshake).

- **Dragon's Dogma 2 (Primary Co-op Target)**:
  - **Real Identity & 60 FPS Nameplates**: Shows each friend's real Arisen/Pawn name, level, vocation, transient `"DD2M"` appearance/weapons (`PartSwapper::restore` with fingerprint checks, restored on despawn/off-leash/stop), HP bar, and `[DOWN]` indicator.
  - **Smooth Animations & Stable Seating**: Full-body and upper-body animation sync via `Motion::getLayer` + `TreeLayer::changeMotion` (with `MotionFsm2` suppression/restore and `LocomotionController` fallback), stable rental pinning, and a 45 m leash.
  - **Host-Authoritative Combat & Progression**: `Ch200000::get_Chara()` enemy unwrapping, live host delta-damage (`applyHostEnemyHitDelta`), reliable enemy death propagation (`applyEnemyKilled`), guest enemy interpolation & AI suppression/restore, and real item/chest/gold (`IsCash`)/XP/DCP duplication via `ItemManager::getItem` and static `app.ExpDispenser::addExpAndJobPoint` hooks (10/10 save/Rift hooks + 8/8 gameplay hooks installed live, with a 15 s shared-chest double-open guard and nesting/echo guards).
  - **Host Dialogue Control & Guest Listen-In**: Guests cannot hijack quest NPCs (shops/inns remain accessible) while receiving host dialogue subtitles and native Wwise voice playback (with spatial fallback).
  - **World Look & Teleport to Host**: Visual-only `setTimeLook` / `changeWeatherLook` sync (released cleanly on stop) and a `Teleport to Host` command (`warp_to_host`).
- **Dragon's Dogma: Dark Arisen (Experimental Sync / Stability Overhaul)**:
  - **Stutter & Crash Fixes**: Eliminated per-tick `VirtualQuery` storm, unconditional 40 ms overlay repaints, `MOVEFILE_WRITE_THROUGH` flushes, and per-packet Steam lobby scans. Live dual-role tests run at `~89–118 µs` avg tick (`0` ticks over 5 ms).
  - **Rendering, Pairing & Crash Forensics**: Post-`uCmc::slot8` pose override keeps native rendering alive, `uEnemy` primary vtable RVA + nearest-distance pairing replaces raw slot indexing, stage/area guards prevent cross-area teleports, HUD displays remote HP/`[DOWN]` + Riftstone 2-pawn reminder (hire 2 support pawns so both remote players appear in 3P/4P!), and `dd1_coop_crash.dmp` auto-captures any fatal exception.
  - **Opt-In DD1 Flags (`dd1_coop_config.json`)**: `nativeMotionWrites`, `nativeAppearanceWrites`, `enemySyncEnabled`, and `combatSyncEnabled` default to `false` for maximum stability and can be enabled individually for testing.
- **Known Live-Playtest Items Remaining for Multi-Account Steam Testing**:
  - Verify wild-combat reward balance (host XP/DCP hook duplication, guest killing-blow XP, parked Main Pawn credit H3, cash item value vs count, and native Wwise pawn voice playback) across two real Steam accounts.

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
