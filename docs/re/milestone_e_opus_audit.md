# DD Co-op Milestone E Adversarial Audit (Opus 5.6)

**Session ID:** `bffb110e-2f39-4992-85ac-a914e63c4e38`
**Initial Verdict:** `Commit: NO-GO` (remediated below)

## Findings Summary
- **C1 (Critical — Steam ID leakage in live JSON reports)**: `docs/re/dd1/milestone_e_live_verify.json` and `docs/re/dd2/milestone_e_probe.json` contained raw `userdata\<STEAM_ID>\...` from `run_restore_saves` stdout. Fix: add `_redact_steam_ids()` in `tools/live_harness/game_pilot.py` for `run_check_saves`, `run_restore_saves`, exception-to-`errors`, and recursive JSON summary output before writing to disk; remove temporary probe files.
- **H1 & H2 (High — kill reward attribution by host vs guest instead of native credit)**: `fromHostLocalKill` assumed hosts are always natively paid and guests never are. Fix: replace with `localEngineCredited` backed by `IGameAdapter::nativeKillCredited(NetId)` tracking `syncedLethal_` vs `nativeKillObserved_` per enemy slot (cleared on rebind/reset).
- **H3 (High — parked Main Pawn XP verification)**: Documented honestly in `README.md` pending a live wild-combat before/after XP capture on a parked host kill.
- **M1 (Medium — DD2 reward lost when `isSaveDataManagerBusy()`)**: Enqueue unpaid `{charaId, xp, dcp}` credits into bounded `pendingNativeRewards_` (max 64) when `isSaveDataManagerBusy()` before invoking native call, and flush inside `updateParking()`.
- **M2 (Medium — aborted rewards never retried / host skipped broadcast)**: Always broadcast host `EnemyKilled` on first valid emission and keep a bounded `pendingRetryKills_` deque (max 64) in `CoopSessionRunner` retried during `tick()`.
- **M3 (Medium — DD1 title/cutscene entry)**: Updated `game_pilot.py` to separate Phase 1 (`Return` to load save) and Phase 2 (`Esc` + `Return` cutscene skip) with diagnostic screenshots; report honestly based on live verification output.
- **L1 (Low — DD1 zero-amount reward rewrites)**: Skip `credit.amount == 0` writes in `Dd1CoopAdapter::applyLocalRewards()` and move success log/return after loop.
- **L2 (Low — runner accounting totals)**: Non-save-mutating accounting note retained.
- **L3 (Low — README wording)**: Soften `"without teleporting"` wording since `restore()` calls native `comebackMainPawn()`.
- **L4 (Low — AI resume follow-up)**: Verified live log showed all 6 switches + `thinkWake` + `comebackWake` + `resetOk` + `followOk` + `navStartOk` + `naviConnect=true` with stale `playerNaviDist=4.57` vs `distToPlayer=13.01` and `activeOrder=0`; added `onPawnWarp`/`updateMoveTarget`/`updateCurrentTargetMovePos`/`Come` order wake and 4s post-wake diagnostics.

## Round-2 Re-Audit Verdict
- **Session ID:** `29524978-b558-42f2-b1a2-ccb75bad8b78`
- **Verdict:** **`Commit: GO`** — Zero remaining Critical or High blockers.
- **Confirmed fixed:** C1 (redaction across `game_pilot.py` and `docs/`), H1/H2 (`localEngineCredited` + `nativeKillCredited` + host/guest/synced-lethal tests), M1 (DD2 bounded `pendingNativeRewards_` queue), M2 (host broadcast + bounded `pendingRetryKills_` retry queue), L1 (skip zero writes + rollback only written entries), L3 (softened wording).
- **Fixed at commit:** Updated broken `README.md` evidence link from deleted `milestone_e_probe.json` to `milestone_e_live_verify.json`.
- **Non-blocking follow-ups noted:** retain short-lived native credit across slot rebind, clear `syncedLethal_` if post-write HP > 0, allow 4s `dd2_main_pawn_post_wake` timer to survive `stop_coop`, add offline DD2 reward queue unit test, and verify wild-combat parked-pawn XP & synced zero-HP XP live.
