# DD Co-op Milestone C & D Adversarial Audit (Opus 5.6)

**Session ID:** `8b1d1eab-fa47-43be-8c5e-b6933c4aa8ec`
**Verdict at audit time:** `Commit: NO-GO` (remediated below prior to release)

## High Findings & Remediations Applied
- **H1 (Privacy — personal Steam ID in repo)**: Removed hardcoded `<STEAM_ID>` from `tools/live_harness/game_pilot.py` (now auto-discovers Steam `userdata/<id>/<appid>` or reads `DDCOOP_DD1_SAVE_DIR`/`DDCOOP_DD2_SAVE_DIR`) and redacted `docs/re/dd1/phase5_live_verify.json`, `docs/re/dd2/phase2b_live_inworld_test.json`, and `docs/re/dd2/phase5_live_verify.json`. Public GitHub release uses a clean orphan/squashed history so no personal ID appears in public git history.
- **H2 (DD1 harness crash)**: Fixed undefined `armed_status` (`NameError`) in `tools/live_harness/game_pilot.py:1769` (`last_dd1_status: dict[str, Any] | None = None`).
- **H3 (DD1 despawn fake-kill rewards)**: Removed the roster-disappearance kill loop in `games/dd1_coop/src/dd1_adapter.cpp` so kills are emitted only on observed HP `> 0 -> <= 0`. Updated `sig_test.cpp` assertions to prove despawning pays `0`.
- **H4 (DD1 host double-pay risk)**: Documented for live XP delta check in-world (DD1 kill rewards await live kill verification before adjusting offset/shortfall).
- **H5 (Repackage deleting user backups)**: Added guard in `scripts/package_release.ps1` refusing to overwrite `$stageDir` if `$stageDir\backups` exists.

## Medium / Low Fixes Applied
- `games/dd2_coop/src/dd2_adapter.{hpp,cpp}`: Added `wasParked` flag so `comebackMainPawn()` fires only once after a completed park and while `sdk::isGamePlaying()`.
- `scripts/release/release_uninstall.ps1`: With `-Game both -RestoreVanillaSaves`, skips a game lacking a backup manifest instead of blocking the other game's restore.
- `scripts/deploy.ps1`: Manifest JSON now written as UTF-8 no-BOM.
- `.gitignore`: Added `__pycache__/` and `docs/re/dd2/diag_title/`.
- `README.md`: Clarified DD2 XP/gold currently display on-screen notices pending verified native mutation calls and DD1 kills require observed HP drop.

## Verified Clean (Opus 5.6)
- Zero crash or memory-safety blockers in DD1/DD2 native code.
- DD1 motion vptr/SEH/PAGE_READWRITE bounds, never on `X_ExtraPuppet`.
- DD1 vitals validation, `applyDamageApplied()` echo suppression, enemy state isolated from `Cmc1..3`/`sSave`.
- DD2 new TDB signatures match dump; anti-loop guest hit baseline; safe loot item checks; zero-`sdk.*` Lua UI.
- Release zip contains fixed file list only (no saves, backups, or logs); pinned `REFramework.zip` SHA-256; rollback, `Assert-GameNotRunning`, user-edited config detachment, pre-restore snapshots, and `THIRD_PARTY_NOTICES.txt`.
