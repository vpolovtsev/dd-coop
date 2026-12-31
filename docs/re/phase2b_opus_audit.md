Session ID: 55d2e089-dca8-48a2-8209-0054741f1a90
VERDICT: CONDITIONAL GO

**Conditions**
- **DD2:** Phase 2C may proceed on backed-up saves once H-1 and H-3 are fixed.
- **DD1:** no in-world or in-process title entry until C-1 is fixed.
- **Phase 3:** NO-GO for now.

## Executive Summary

The fundamentals are better than in Phase 2A. DD2's transform ABI is sound, backup paths fail closed, DD1 no longer force-exits, and DD2 checks actor identity before restoring it.

The main problem is save correctness:
- **DD1:** a session started at the title screen can write blank rental records into a save loaded later.
- **DD2:** a fault, or a marker left by a crash, can silently block every vanilla save.
- **Both:** `backupVerifiedReal` never checks the backup files themselves.

The live evidence is narrower than the phase claims. DD1 was only run at the title screen. DD2 has one autosave that was never reloaded.

**Audit limits:** I had only file read and search tools. I did not run `git diff 530783c`, builds, unit tests, `sig_test` or either game. I reviewed the current working tree, so I can't say which lines are new since `530783c`. I did not read `session.cpp`, `reliability.cpp`, `voice.cpp` or the UDP transport.

## Phase 2A Open-Item Status

| Item | Status | Reason |
|---|---|---|
| **H2** party capture, restore, veto | **Not closed** | C-1, H-1 and H-2 are open. DD1 has no save veto. DD2 has one live autosave without a fault, but no reload or diff. |
| **H3** DD1 crunch and quit race | **Partially closed** | The WM_CLOSE-only exit is right. Gaps remain before the worker starts and after crunch (M-4). No live save was observed. |
| **M8** UniversalPosition and safeWarp | **Substantially closed** | Layout, alignment and NaN/Inf handling are sound. Repeated warps, coordinate bounds and proof of a live warp remain (M-8). |
| **M9** `requestOnlinePlay` block | **Open** | Blocking works. A non-null `onError` is never invoked and was never tested (M-1). |

## Critical

### C-1: DD1 can write title-screen rentals into a real save
**Where:** `dd1_runtime.cpp:244-286`, `dd1_adapter.cpp:262-289`, `dd1_adapter.cpp:291-311`

**Scenario**
1. The user hosts at the title screen with a verified backup. Neither `start()` nor `captureParty()` checks for a loaded world, so `canonical_` holds blank Cmc2/Cmc3 records. The live evidence shows this state: `worldActive:false`, `canonicalRentalsCount:0`, session Active.
2. The user loads a save with the session still running.
3. On the next save, `beginPartyWrite()` copies the blank records over the loaded rentals.
4. `readPartyView()` runs after the swap, so it compares canonical data with itself and passes.

The rented pawns are lost from the save. Loading a different save mid-session causes the same kind of damage. This assumes `sGameSys` keeps its address across a load, which I inferred and did not see live. If the address changes, the swap is refused and the save proceeds unsanitized (M-3).

**Minimal fix:** refuse a non-synthetic start unless `actorAt(0)` is valid, and invalidate `canonical_` on any load. Before swapping, compare live record identity with canonical. DD2's `awaitingWorld_` re-arm is a usable model.

## High

### H-1: A DD2 fault silently blocks all vanilla saves
**Where:** `dd2_save_gate.cpp:17-25`, `session_runner.cpp:78-81,128-143`, `save_guard.cpp:354-392`

**Scenario**
- **After a fault:** `exitCoopSession` fails, so `riftUploadsBlocked_` stays true while `runtime_` becomes null. Every save request is then skipped until restart, with only a log line.
- **After a crash:** the leftover dirty marker makes the next host attempt fail into the same state. The user keeps playing solo and loses progress.

`recoverFromFaultAfterVerify` exists, but neither runtime calls it.

**Minimal fix:** veto requests only while a runtime is active, `saveSanitized_` is set or a refresh is running, not on the Rift block alone. Add a recovery command and a visible warning.

### H-2: Normal rental changes break saving
**Where:** `dd2_runtime.cpp:272-283`, `dd1_adapter.cpp:283,304`

**Scenario**
- **DD2:** hiring, dismissing or reordering a rental fails an order-sensitive comparison with the session-start list. Every later save is vetoed. A flow waiting on the skipped request may also hang, though I have not proven that.
- **DD1:** Cmc2/Cmc3 are serialized from session-start bytes, so roster and pawn-state changes are rolled back. That raw image includes embedded pointers. If a pawn was replaced, the serializer could follow freed memory.

**Minimal fix:** block roster changes during co-op, or re-baseline when no transient actor is present. In DD1, swap only if the record identity is unchanged, and keep live pointer fields.

### H-3: `backupVerifiedReal` does not verify a backup
**Where:** `game_pilot.py:494,1876`, `dd1_runtime.cpp:82-126`, `dd2_runtime.cpp:74-105`

**Scenario:** the harness passes the manifest plus the **live** save directory, and only that directory is hashed. If the backup files are missing or corrupt, the gate still reports true and there is nothing to restore from. The flag also stays true after later saves. DD2 cannot verify a backup folder at all, because it rejects `manifest.json` as an extra file.

**Minimal fix:** hash both the files beside the manifest and the live directory. Allow the manifest file in DD2. Clear the flag on the first save and at session end.

## Medium

| ID | Location | Failure scenario | Minimal fix |
|---|---|---|---|
| **M-1** | `dd2_save_gate.cpp:38-51`, `dd2_sdk_helpers.cpp:421-425` | A Riftstone caller waits for success or error, and neither is invoked. The live `has_on_error=false` came from the harness's own null arguments, so it says nothing about gameplay. I saw no native leak. Skipped cache requests carry a similar risk. | Invoke `onError` later on the game thread, or prove at a Riftstone that the UI recovers. |
| **M-2** | `dd2_save_gate.cpp:156-167` | A player already online stays online; this is only logged. The cache block was never exercised live. | Require offline state before arming, or refuse to start. |
| **M-3** | `dd1_runtime.cpp:390-412`, `dd1_adapter.cpp:337-348` | If the swap or view fails, the native save still runs. If restore fails, `swapped_` stays true, and a later save-end can write back stale live bytes. | Add a request-level veto. Discard old `live_` data after a failed restore and latch the fault. |
| **M-4** | `dd1_hooks.cpp:270-279` | The runtime can report idle between serializer return and worker start, or after crunch but before storage dispatch. WM_CLOSE may then arrive with a disk write pending. | Track the pending worker and storage completion, or require several idle ticks. |
| **M-5** | `dd2_runtime.cpp:34-48,331-335` | `ExitProcess(0)` runs after 2.5 s using a busy flag up to 1 s old, so a save starting in that gap can be cut off. The live log shows this fallback has fired. | Use WM_CLOSE only, as DD1 does. |
| **M-6** | `dd2_adapter.cpp:117-126,222-229` | **Flagged `collision=false`: real defect.** The collision switch did not work, yet `mainPawnParkedLive` still reports success. The invisible pawn can block players and probably be hit or killed. | Resolve the correct controller and hit setters. Include them in the parked status. |
| **M-7** | `dd2_sdk_helpers.cpp:436` | **Flagged `localHp:-2`: real defect.** `get_Hp()` is not returning usable health, and the value goes out in snapshots. Max HP and stamina are never set. | Read through `app.HitController`, reject negatives, and assert `localHp > 0`. |
| **M-8** | `dd2_sdk_helpers.cpp:457-460` | While a puppet is over 5 m away, safeWarp is called every frame. Any finite peer coordinate is accepted. No counter shows this path ran live. | Add a cooldown, coordinate bounds and a separate warp counter. |
| **M-9** | `dd1_adapter.cpp:242-256`, `dd1_hooks.cpp:252-264` | If `actorAt(1)` is missing for one tick, the original Draw state is lost and unparking leaves the pawn invisible. Shutdown from the monitor thread also skips the restore. | Keep the original state per actor. Restore on the game thread before unhooking. |
| **M-10** | `dd2_save_gate.cpp:26-33` | The serializer hook only observes, so state that changes after the request check is still saved. `requestSave(Int32,...)` is unhooked. `get_SavedPartyPawnList` is not proven to be what is serialized. | Hook the remaining entry point and inspect the returned PawnManager save object. |
| **M-11** | `dd2_sdk_helpers.cpp:339-356` | `start_latest` trusts `getLatestStartType()`, so NewGame would be accepted. The `flowNow>=5` test also admits unrelated menu states, and the request never expires. | Allow only Title/SelectMenu and Latest/Base start types. Add a timeout. |
| **M-12** | `game_pilot.py:951-977,2132-2147`, `save_guard_cli/src/main.cpp:348-397` | An old `remotecache.vdf` is restored while Steam may still be syncing. Steam could then replace the restored save after "ALL VERIFIED". | Test with cloud disabled, don't restore that file, and verify again after sync. |
| **M-13** | `game_pilot.py:887-895,1179-1187` | The taskkill fallback relies on log text. A hung or unread quit command during a save can still end in a kill. | Require fresh status showing no save. Otherwise fail and leave the game running. |
| **M-14** | `game_pilot.py:1967-1978` | The live check passes if the Main Pawn is absent or there are no support pawns. The online check uses `>=1`, not an increase. Final errors, spoofs and retransmits are not asserted. | Require the actors, check the increase, and fail on unexpected errors. |
| **M-15** | `tests/test_session_runner.cpp:790-995` | Suite 29 covers the sanitizer, manifest parsing and mock positions. A regression in DD2 `verifyFiles`, the save gate, transforms or pawn restoration would still pass. | Move `verifyFiles` and the gate decision into testable code. Add title-to-load, rental-change and fault-then-stop cases. |

### What the live evidence does not prove
- **DD1 in-world behaviour:** `liveTransformWrites`, `saveObserveCount` and `blockedRiftUploads` are all 0, and `mainPawnPresent` is false. Swap, parking and pose have fixture coverage only.
- **DD2 save content:** the autosave was not reloaded or compared before restore.
- **Voice audio:** `playVoice` only logs and returns true in both adapters, so only arbitration is proven.
- **Full 4-player presence:** the extra "X" puppet gets a handle but no game actor, although status reports `spawnedPuppets:3`.
- **DD2 Main Pawn recovery:** its position is identical from the 3-player join through `stop_coop`, so AI resumption is unproven.
- **Puppet movement:** transform writes are counted but never read back.

## Low

| ID | Location | Failure scenario | Minimal fix |
|---|---|---|---|
| **L-1** | `dd2_adapter.cpp:172-202` | Restores for pawns that never return are retried forever. | Expire them on scene change. |
| **L-2** | `dd1_adapter.cpp:222-240` | Hidden-state flags are ignored and non-unit rotations accepted. | Honour the flag and normalize. |
| **L-3** | `dd2_save_gate.cpp:60-73` | A skipped post-hook leaves the save counter raised, blocking quit and stop. | Add a stale-counter diagnostic and recovery. |
| **L-4** | `dd2_save_gate.cpp:98,128,149` | `hooksArmed_` is a plain bool that may be read across threads. | Make it atomic. |
| **L-5** | `dd2_runtime.cpp:249-264` | The world-load re-arm restarts the runner and drops guests who joined earlier. | Refuse joins until the world is ready, or keep the peers. |
| **L-6** | `dd2_runtime.cpp:302-309` | The dirty marker clears when the serializer returns, before the disk write finishes. | Clear it after the save manager goes idle. |
| **L-7** | `tdb_probe.cpp:132-135`, `plugin_main.cpp:78-97` | Some API pointers are used without a null check, so an older REFramework could crash. | Add them to the startup check. |

## Checked and Sound
- **Transform layout:** `Position` is 32 bytes and 16-byte aligned, the runtime type size is checked, and a null safeWarp fails safely.
- **Backup paths:** traversal, duplicates, reparse points and empty-after-filter manifests fail closed. Only the top-level `remotecache.vdf` is skipped; nested files are still checked.
- **Locking:** I found no lock-order inversion in the save paths. DD2 releases its callback lock before removing hooks.
- **DD2 restoration:** it reacquires objects and compares pointer, character ID and component before writing.
- **DD1 swap range:** Cmc1 and bytes from `+0x1654` onward are untouched.
- **Signature dump:** the enum values I checked match the code, and its count of 53 types matches the source.

## Final Recommendation

**Before Phase 2C**
1. Fix C-1 before any DD1 in-world work.
2. Fix H-1 and H-3 before more DD2 live saves.
3. Fix M-5, M-11 and M-12 before unattended DD2 runs.

**Phase 2C exit criteria**
1. H-2 is fixed and tested by hiring and dismissing a rental mid-session.
2. In both games, a co-op save is reloaded in vanilla with party, progression and Main Pawn intact.
3. DD1 evidence comes from a loaded world, with real saves, parking and pose writes.
4. M-1 is tested at a real Riftstone.
5. HP and collision are correct, and the Main Pawn visibly resumes its AI after `stop_coop`.

**Phase 3:** hold until all five criteria pass. Combat and damage replication should not build on the current HP reading or an invisible pawn that may still be hittable.
