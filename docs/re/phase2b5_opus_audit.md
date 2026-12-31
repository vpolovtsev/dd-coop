VERDICT: CONDITIONAL GO

- **Commit:** GO. Phase 2B + 2B.5 is safe to commit to Git.
- **Phase 2C, DD2:** GO on backed-up saves.
- **Phase 2C, DD1:** GO for title entry, world load and saves with no guest connected. Fix the H-2 residuals below before saving with a guest connected, or testing rental changes, in DD1.
- **Phase 3:** still NO-GO until the Phase 2C exit criteria pass.

## 1. Executive Summary

C-1, H-1 and H-3 are fixed, and I found no new Critical or High defects. **H-2 is only partly fixed and stays High.** Rental changes made with no guest connected now work, but the guest-connected case still fails in DD1 and can fail in DD2.

The M-1 fix has real live evidence. `dd2_coop.log` in the DD2 install folder shows a genuine game delegate queued and dispatched during world load:
- **Lines 2624-2625:** `has_on_error=true queued=true`, then `dispatched ok=true cause=3`.
- **Line 2627:** the party loaded about 6 seconds later.
- **Lines 2156 and 2332:** two earlier runs blocked the same call without dispatching, and neither shows a party load before quitting.

**Audit limits**
- I used read and search tools only. I ran no builds, tests, games or `git diff`.
- I can't confirm that the live binaries were built from this source tree.
- I didn't review `ddcoop_bot/src/main.cpp`, or the core networking beyond the runner sections that touch saves.

## 2. Status of Phase 2B Findings

### Critical and High

| ID | Status | Evidence |
|---|---|---|
| **C-1** | **CLOSED** | `captureParty` needs a player actor (`dd1_adapter.cpp:283-315`). `beginPartyWrite` refuses without a valid matching party (`:320`). A null or changed player invalidates the snapshot (`dd1_runtime.cpp:270-278`, `:396-398`). Fixtures cover it (`sig_test.cpp:509-543`). In-world proof is deferred to 2C. |
| **H-1** | **CLOSED** | The veto no longer depends on the Rift block (`dd2_save_gate.cpp:39-47`). `recover_fault` requires a current backup, no runner and no active save (`dd2_runtime.cpp:113-131`). A fault during a running session still vetoes every save until `stop_coop`, and the warning appears only in the log and status JSON. |
| **H-2** | **PARTIALLY CLOSED (High)** | See the residuals below. |
| **H-3** | **CLOSED** | Both trees are hashed (`backup_verifier.cpp:199-208`). DD1 clears the flag on save and stop (`dd1_runtime.cpp:248-249`, `:393-394`). DD2 clears it on stop and save begin, and also invalidates it by save count (`dd2_runtime.cpp:70-73`, `:186`, `:264`). |

**H-2 residuals**

1. **DD1: a rental change with a guest connected faults the session.**
   - Any guest pose write sets `slotMutatedByCoop_` (`dd1_adapter.cpp:240`).
   - If the player then hires or dismisses that rental, `beginPartyWrite` correctly skips the swap. `readPartyView` still reports a transient actor (`:372-376`), so the runner faults.
   - The native save bytes are kept, but co-op is locked out (see N-1).
2. **DD1: the save still gets session-start bytes when the rental is unchanged.**
   - `canonical_` is refreshed only when the ID changes (`:329-332`), so rental changes such as HP and XP are rolled back in the save.
   - The copied range also includes the online-pawn record at `+0x1550`, which the code says holds string pointers (`:122-125`). If the game reallocates those strings, the serializer could follow a stale pointer. I have not proven that this happens.
   - My earlier fix asked to keep live pointer fields, and that was not done.
3. **DD2: a legitimate rental can be treated as contamination.**
   - `containsTransientActor` flags any bound or pending pawn ID missing from the baseline (`dd2_adapter.cpp:289-298`), and that flag also blocks the re-baseline (`dd2_runtime.cpp:226`).
   - The game keeps `_PartyPawnList` and `_SavedPartyPawnList` separately. If a new rental is bound before it reaches the saved list, every save is vetoed until the binding is released.
   - Rehiring a pawn whose old character vanished before it was restored can cause the same veto. The order of these events is untested.

**Minimal fix**
- **DD1:** pose writes touch the actor, not the rental record, so drop the swap when the record has only native changes. Treat an ID change as a re-baseline, not as contamination.
- **DD2:** never classify a natively owned rental as transient.

### Medium

| ID | Status | Evidence |
|---|---|---|
| **M-1** | **DEFERRED TO PHASE 2C** (code fix sound) | Delegate type is validated, pinned by `add_ref`, and released on overflow, exception and uninstall (`dd2_save_gate.cpp:64-87`, `:104-127`, `:228-238`). Managed code runs outside `callbackMutex_` and only inside `onUpdate()`. `Offline = 3` matches the dump. The load-phase recovery is sound on the live evidence. Riftstone UI is untested, and skipped cache requests still get no callback. |
| **M-2** | **CLOSED** | `dd2_save_gate.cpp:265-282`. The live log shows `dd2_requested_offline_play ok=true`. See N-2. |
| **M-3** | **CLOSED** | `dd1_adapter.cpp:384-406`, `dd1_runtime.cpp:429-433`. DD1 still has no request-level veto, so a failed swap saves live native bytes. |
| **M-4** | **CLOSED** | `dd1_runtime.cpp:336-350`, reset by any save at `:395`. Ten ticks is a heuristic, since storage completion is not tracked. |
| **M-5** | **CLOSED** | No `ExitProcess` remains in the source. WM_CLOSE follows ten idle frames and a recheck (`dd2_runtime.cpp:305-326`). |
| **M-6** | **CLOSED** | `dd2_adapter.cpp:115-134`, `:224-240`. Live log line 2631 shows every switch true. AI resumption is still unproven: the pawn's position is identical from the 3-player join through `stop_coop`. |
| **M-7** | **CLOSED** | The x64 `float(vm, this)` call is type-checked, has no parameters and is finite-checked (`dd2_sdk_helpers.cpp:490-570`). Live values agree across sources. `maxStamina` is read but never sent. |
| **M-8** | **CLOSED** | Bounds at `dd2_sdk_helpers.cpp:581`, cooldown at `:597-603`, counter at `:608`. |
| **M-9** | **CLOSED** | `dd1_adapter.cpp:247-264`, `dd1_runtime.cpp:284-288`, `:443-453`. |
| **M-10** | **PARTIALLY CLOSED** | The tenth hook is installed (`dd2_save_gate.hpp:75`). The save hook still only observes, and the PawnManager save object is not inspected. |
| **M-11** | **CLOSED** | `dd2_sdk_helpers.cpp:363-432`. Flow and start-type values match the dump. |
| **M-12** | **PARTIALLY CLOSED** | `remotecache.vdf` is no longer restored. There is still no check after Steam finishes syncing, so Steam could replace the restored save after "ALL VERIFIED". |
| **M-13** | **PARTIALLY CLOSED** | Fresh status is now required (`game_pilot.py:819-840`). DD2's `saveWriteInProgress` covers only the serializer, not `get_IsBusy()` (`dd2_runtime.cpp:504`), so a taskkill could still interrupt a disk write. |
| **M-14** | **CLOSED for DD2; DD1 DEFERRED TO PHASE 2C** | DD2 checks are strict (`game_pilot.py:1978-1990`, `:2025-2027`). The DD1 branch still passes with no pawns present (`:1995-2006`). |
| **M-15** | **PARTIALLY CLOSED** | The verifier is well tested. Suite 30's rental case restarts the runner instead of running DD2's re-baseline (`test_session_runner.cpp:1359-1372`). The DD2 gate, delegate queue and pawn restoration have no automated tests. |

### Low

| ID | Status | Evidence |
|---|---|---|
| **L-1** | **CLOSED** | Pending restores expire when gameplay ends (`dd2_adapter.cpp:166-173`). |
| **L-2** | **CLOSED** | Flag honoured and rotation normalized (`dd1_adapter.cpp:223-227`). |
| **L-3** | **PARTIALLY CLOSED** | The stale counter is logged (`dd2_save_gate.cpp:129-142`) but cannot be recovered, so quit and stop stay blocked. |
| **L-4** | **CLOSED** | `hooksArmed_` is atomic (`dd2_save_gate.hpp:62`). |
| **L-5** | **CLOSED** | World load no longer restarts the runner (`dd2_runtime.cpp:233-246`). |
| **L-6** | **OPEN** | `stop_coop` checks `saving()` but not `IsBusy` (`dd2_runtime.cpp:426-427`), so the dirty marker can clear before the disk write ends. |
| **L-7** | **CLOSED** | The startup check now covers these pointers (`plugin_main.cpp:78-104`). |

## 3. New Findings in Phase 2B.5

**Critical:** none.

**High:** none.

**Medium**
- **N-1: DD1 has no fault recovery.** `recover_fault` exists only in DD2. After a DD1 fault, `start()` refuses (`dd1_runtime.cpp:201`), and the marker left on disk makes each new game launch fault again. The only way out is deleting the marker by hand, and H-2 residual 1 makes this easy to reach. **Fix:** port the DD2 recovery command.

**Low**

| ID | Location | Issue |
|---|---|---|
| **N-2** | `dd2_save_gate.cpp:271` | If `get_OnlinePlay()` can't be read, the player is assumed offline. The offline result is never confirmed, and online state is not restored after co-op. |
| **N-3** | `dd2_save_gate.cpp:77-85` | Requests past 32 are dropped, so those callers never hear back. There is no leak. |
| **N-4** | `dd2_sdk_helpers.cpp:367-368` | The title hook opens an `UpdateScope` on whatever thread calls it, then uses unsynchronized static caches. This is safe only if the UI updates on the main thread. |
| **N-5** | `dd2_sdk_helpers.cpp:497-505` | Direct getter calls skip the managed-exception check that `invokeMethod` performs. |
| **N-6** | `dd2_adapter.cpp:95-97`, `:122-134` | If the visibility component changes between parking and restoring, the saved state is dropped and the pawn may stay invisible. |
| **N-7** | `backup_verifier.cpp:144` | An error from `fs::equivalent` counts as "different directories". It should fail closed. |
| **N-8** | `save_guard.cpp:360-361` | A truncated dirty marker can't be recovered by `recover_fault`. |
| **N-9** | `docs/re/dd2/` | The log lines proving M-1, M-6 and M-7 exist only in the game folder. Archive them with the commit. |

**Checked and sound**
- **Verifier:** the reparse, traversal, duplicate, invalid-hex, nested `remotecache.vdf` and live `manifest.json` cases all fail closed.
- **Delegate queue:** teardown racing with queueing is handled by the second `active_` check.
- **DD1 swap:** bytes from `+0x1654` onward are untouched, and a partial copy is rolled back.

## 4. Commit Gate Determination

| Severity | New | Remaining from Phase 2B |
|---|---|---|
| **Critical** | **0** | **0** |
| **High** | **0** | **1** (H-2, partially closed) |

**The commit gate passes.** H-2 doesn't block the commit because the affected paths need a verified backup and an active co-op session started through the opt-in test harness. If your gate strictly requires zero open Highs, it does not pass until H-2 is fixed.

**Before these Phase 2C steps**
1. **DD1 saves with a guest, or DD1 rental tests:** fix H-2 residuals 1 and 2, and N-1.
2. **DD2 rental test:** fix H-2 residual 3, or assert `vetoedSaves == 0` after hiring, dismissing and rehiring the same pawn.
3. **Unattended DD2 runs:** add `get_IsBusy()` to the status JSON and to the taskkill check (M-13).
4. **Vanilla reload proof:** run it with Steam Cloud disabled, or verify again after sync (M-12).
