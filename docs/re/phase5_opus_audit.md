# DD Co-op Final Adversarial Audit (Opus 5.6) — Phases 2C–5

**Session ID:** `51911304-37d4-4390-a9ec-e6437a3ea5ec`
**Verdict at audit time:** `Commit: NO-GO` (remediated below prior to commit)

## Critical
- **C1**: DD1 `invalidateParty()` called `restoreProfile()` (which requires `atSafePoint()`) and unconditionally cleared `profileEdits_` and `slotMutatedByCoop_`. On `onSaveBegin()` or a busy crunch worker tick when the player actor is missing/replaced, guest appearance bytes could remain in `Cmc2/3` without latching a fault.

## High
- **H1**: DD2 set `pawnVoiceTypeId = playerId` (always `2` for Steam guests) and never set distinct pitch, so 3P/4P guests could share identical voice/pitch.
- **H2**: No supported backup-refresh workflow existed after any save mutated live files past the pre-deploy manifest.
- **H3**: User-editing `dd*_coop_config.json` caused `uninstall.ps1` to skip the file, restore/delete `.bak` originals, and lock the deploy manifest permanently.
- **H4**: Phase 3 combat/loot/quest/climb triggers are implemented and tested in `core/`, `ddcoop_tests`, and `combat_loot_soak`, but not yet triggered from live in-game DD1/DD2 damage/death/loot/quest hooks; `README.md` must describe this accurately.

## Medium
- **M1**: `readString` in `core/src/serialization.cpp` accepted invalid UTF-8; DD2 Lua panel should also always expose **Stop Co-op** even when status JSON is missing/stale.
- **M2**: DD1 `verify_backup` passed UTF-8 strings directly as ANSI paths instead of converting via `u8string`.
- **M3**: `.string()` on dirty-marker `filesystem::path` can throw on non-ANSI install paths in both DD1 and DD2.
- **M4**: DD1 `applyRemoteProfile` copied remote `Appearance` fields without sanity range bounds.
- **M5**: Steam reconnect token persistence across crash/rejoin (documented as follow-up).
- **M6**: DD1 controls (`F6` host, `F7` invite, `F8` callout, `F9` GDI overlay) were misdocumented in `README.md` and `install_coop.ps1`.
- **M7**: `install_coop.ps1 -WhatIf` failed on clean machines lacking backup or CLI build.
- **M8**: `uninstall_coop.ps1 -RestoreVanillaSaves` should snapshot current live saves before restoring vanilla.
- **M9**: `uninstall.ps1` deleted dirty-session markers even on partial uninstall.

## Verified Clean (Opus 5.6)
- Steam thread ownership & teardown order (`runner_` → `leaveLobby()` → `transport_->shutdown()` → `lobby_->shutdown()`).
- Privilege split between normal UI command channels and `testHarnessMode`.
- Mandatory real backup verification before Steam co-op (`host_steam`, `join_steam`).
- `X_ExtraPuppet` save-exclusion invariant (never writes `+0x9AC`, `Cmc1..3`, or `_SavedPartyPawnList`).
- 2P/3P/4P voice eligibility (including Host P1 in 4P and live `hostSpeaksIn3P`).
- `SpatialVoicePlayer` COM/thread safety (lazy init, balanced COM, locked `activeWaveOut_`, escaped SAPI XML).
- Single-game deploy rollback, UTF-8 no-BOM config, running-game refusal, backup-hash-before-delete.

## Remediation Applied & Follow-Up Verdict
- **Round 1 (`2719e40b-5a8b-4969-93fa-44580da71260`)**: Confirmed C1, H1–H4, M1, M2, M4, M6–M9 resolved; caught M5 stale-token lockout, M3 `save_guard.cpp` UTF-8 marker decode, and `refresh_backup.ps1` encoding/auto-discovery.
- **Round 2 (`847f25a7-fdd9-464e-bf9f-97b501fef574`)**: **`Commit: GO`** — zero remaining Critical or High blockers. All fixes (C1 + regression test, H1–H4, M1–M9) verified clean.

### Non-Blocking Follow-Ups Noted by Opus 5.6
- Brief window where a held seat has expired before prune can return `"Expired reconnect token"` (subsequent retry seats fresh).
- Surrogate-pair `\uD83D\uDE00` JSON escapes in hand-edited configs are rejected (our writer emits raw UTF-8).
- Steam reconnect tokens remain in-memory only (do not survive full process crash).
- Live in-game DD1/DD2/Steam multiplayer verification (pending `DD2.exe` PID `35444` closing) and live combat/loot/quest hook wiring.
