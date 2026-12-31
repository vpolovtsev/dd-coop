# Dark Arisen x86 co-op

## Player controls

Once the executable and hooks are verified, **F9** opens the lobby. **F6**
hosts on Steam, **F7** opens the Steam invite dialog and **F8** requests a
quick pawn callout. The separate subtitle bar passes clicks through to the
game. Both windows hide when the game is minimized or loses focus.

Configure the optional `dd1_coop_config.json` beside the game executable.
Replace both example paths with the manifest and the corresponding live
save directory before using **Verify Backup**.

```json
{
  "backupManifestPath": "D:/DD1-backup/manifest.json",
  "liveSaveDir": "D:/DD1-saves",
  "playerName": "Arisen",
  "pawnName": "Rook",
  "hostSpeaksIn3P": false,
  "audioVoiceEnabled": false
}
```

Verify before hosting or joining. Saves and session stops clear the verification
result. With the world loaded, host or join by Steam lobby ID. Steam invitations
and a launch argument of `+connect_lobby <id>` expose a join button. The game
thread owns lobby requests, transport polling, session updates and teardown.

In 3P the host can choose whether their live Main Pawn or their Arisen speaks.
In 4P every Arisen speaks with their own Main Pawn's voice profile. Audible
playback uses the shared Windows speech backend with spatial panning and
fallbacks. Subtitles work with audio off. Panel toggles last for this run.
The extra puppet X stores a remote profile and interpolated pose for voice and
status. It has no native actor or save slot.

## Commands and diagnostics

The monitor consumes one command per `dd1_coop_ui_cmd.txt` file. Supported
commands are `verify_backup "<manifest>" "<saveDir>"`, `verify_backup_default`,
`host_steam`, `join_steam <id>`, `invite_steam`, `host_udp <port>`,
`join_udp <port> <2..4>`, `set_host_speaks_3p <0|1>`, `set_audio_voice <0|1>`,
`voice_emote <0..8>`, `stop_coop`, `recover_fault` and `status`. UDP is loopback.
Inspect `dd1_coop_status.json` for the backup result, guards, lobby, seats,
subtitles and errors.

The `dd_coop_test_harness.enabled` marker enables the separate
`dd1_coop_cmd.txt` channel and disables the overlay and audible voice.
Only this channel accepts `quit`, `inject_key`, `dump`, `test_gates`,
`voice_test` and the `synthetic` suffix on `host_udp`. Steam always requires
real backup verification. Removing the marker stops harness-started sessions.

The x86 proxy forwards DirectInput8Create to the system DLL. Forwarding is independent
of the deferred worker. The worker appends UTC and thread-tagged diagnostics to
`dd1_coop.log` beside the host executable. It checks the on-disk SHA-256, copies
the loaded .text section under SEH, then checks each masked site and decoded VA.
A failed check exits the worker before MinHook initialization.

For a verified host the worker polls the seven manager slots every 750 ms.
It logs the initial state and subsequent changes to each object pointer or
resolution status. Press **F11** for one snapshot per press (checked every
50 ms), or create an empty `dd1_coop_dump.trigger` beside the game executable.
The worker checks the file every 750 ms and takes a snapshot after deleting
it. A locked file stays pending until deletion succeeds.

The first validated `uPlayer` triggers `event=auto_world_snapshot`. Only a
confirmed null player slot re-arms it. Concurrent requests in one poll share
a snapshot. Each snapshot includes manager addresses, vtable RVAs, resolution
status and readable nonzero header DWORDs at +04 through +1C. It also records
the player and three pawn slots, voice and ownership fields, pawn manager
fields, game-system message records and up to four enemy entries. These
candidate layouts are sampled independently while the game runs.

The worker retains a DLL reference for its lifetime. For an explicit unload,
call `dd1::requestMonitorStop()` internally to signal the manual-reset event.
The worker shuts down MinHook before releasing its reference. Process exit
only signals the event. DLL detach never waits for the worker.

## Offline checks

Run these commands from the repository root with the Visual Studio build tools
and Ninja installed. The generated signature header is included with the source.

```bat
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\build.ps1 -Arch x86
build\x86\dd1_sig_test.exe "M:\SteamLibrary\steamapps\common\DDDA\DDDA.exe"
build\x86\dd1_sig_test.exe --proxy-smoke
```

The default test maps the export directory without initialization and checks
the trigger, player transitions and candidate reads using synthetic memory. The path
argument additionally checks the file digest, every generated signature and the
rejection of a changed operand in a private copy. It exercises the runtime
with synthetic actors and saves, loopback guests and mock Steam callbacks.
The smoke test checks mutation
refusals, change logging and snapshot reads with synthetic manager memory,
including a header crossing into an inaccessible page. It then loads the proxy
in the test host, compares an invalid-IID result with Windows DirectInput and
checks the new mismatch log entry.
None of these checks start the game.

See [binary evidence](../../docs/re/dd1/binary_evidence.md) for the static
findings, unresolved runtime assumptions and Phase 1B experiments.
