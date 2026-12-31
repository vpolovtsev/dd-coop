param(
    [string]$BuildRoot = "build"
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot

function Resolve-BuildDir([string]$arch) {
    $p = if ([System.IO.Path]::IsPathRooted($BuildRoot)) {
        Join-Path $BuildRoot $arch
    } else {
        Join-Path (Join-Path $RepoRoot $BuildRoot) $arch
    }
    return $p
}

function Find-OptionalBinary([string]$dir, [string]$exeName) {
    $direct = Join-Path $dir $exeName
    if (Test-Path $direct) {
        return $direct
    }
    $found = Get-ChildItem -Path $dir -Filter $exeName -Recurse -File -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($null -ne $found) {
        return $found.FullName
    }
    return $null
}

function Assert-True([bool]$cond, [string]$message) {
    if (-not $cond) {
        throw "ASSERTION FAILED: $message"
    }
}

$x86Dir = Resolve-BuildDir "x86"
$x64Dir = Resolve-BuildDir "x64"

$x86Tests = Join-Path $x86Dir "ddcoop_tests.exe"
$x64Tests = Join-Path $x64Dir "ddcoop_tests.exe"
$x86SaveGuard = Join-Path $x86Dir "save_guard_cli.exe"
$x64SaveGuard = Join-Path $x64Dir "save_guard_cli.exe"
$x64Bot = Join-Path $x64Dir "ddcoop_bot.exe"

foreach ($exe in @($x86Tests, $x64Tests, $x86SaveGuard, $x64SaveGuard, $x64Bot)) {
    Assert-True (Test-Path $exe) "Missing binary: $exe"
}

$tempRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("ddcoop_test_" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force -Path $tempRoot | Out-Null

try {
    Write-Host "=== 1. Unit Tests (x86 & x64) ===" -ForegroundColor Cyan
    & $x86Tests
    Assert-True ($LASTEXITCODE -eq 0) "x86 unit tests failed with exit code $LASTEXITCODE"

    & $x64Tests
    Assert-True ($LASTEXITCODE -eq 0) "x64 unit tests failed with exit code $LASTEXITCODE"

    $optionalSuites = @(
        @{ Arch = "x86"; Dir = $x86Dir; Name = "steam_legacy_tests.exe" },
        @{ Arch = "x64"; Dir = $x64Dir; Name = "steam_messages_tests.exe" },
        @{ Arch = "x86"; Dir = $x86Dir; Name = "dd1_sig_test.exe" }
    )
    foreach ($opt in $optionalSuites) {
        $bin = Find-OptionalBinary $opt.Dir $opt.Name
        if ($null -ne $bin) {
            Write-Host "  Running optional suite [$($opt.Arch)] $($opt.Name)..." -ForegroundColor Cyan
            if ($opt.Name -eq "dd1_sig_test.exe") {
                $dddaExe = "M:\SteamLibrary\steamapps\common\DDDA\DDDA.exe"
                if (Test-Path $dddaExe) {
                    & $bin $dddaExe
                    Assert-True ($LASTEXITCODE -eq 0) "[$($opt.Arch)] $($opt.Name) (DDDA.exe) failed with exit code $LASTEXITCODE"
                }
                & $bin --proxy-smoke
                Assert-True ($LASTEXITCODE -eq 0) "[$($opt.Arch)] $($opt.Name) --proxy-smoke failed with exit code $LASTEXITCODE"
            } else {
                & $bin
                Assert-True ($LASTEXITCODE -eq 0) "[$($opt.Arch)] $($opt.Name) failed with exit code $LASTEXITCODE"
            }
        } else {
            Write-Host "  Skipping optional suite [$($opt.Arch)] $($opt.Name) (not built)" -ForegroundColor DarkGray
        }
    }

    Write-Host "=== 2. Cross-Arch Golden Packet Parity ===" -ForegroundColor Cyan
    $goldenX86 = Join-Path $tempRoot "golden_x86.bin"
    $goldenX64 = Join-Path $tempRoot "golden_x64.bin"

    & $x86Tests --emit-golden $goldenX86
    Assert-True ($LASTEXITCODE -eq 0) "x86 --emit-golden failed"
    & $x64Tests --verify-golden $goldenX86
    Assert-True ($LASTEXITCODE -eq 0) "x64 --verify-golden (from x86) failed"

    & $x64Tests --emit-golden $goldenX64
    Assert-True ($LASTEXITCODE -eq 0) "x64 --emit-golden failed"
    & $x86Tests --verify-golden $goldenX64
    Assert-True ($LASTEXITCODE -eq 0) "x86 --verify-golden (from x64) failed"

    Write-Host "=== 3. save_guard_cli Fixture Tests (x86 & x64) ===" -ForegroundColor Cyan
    foreach ($pair in @(
        @{ Name = "x86"; Exe = $x86SaveGuard },
        @{ Name = "x64"; Exe = $x64SaveGuard }
    )) {
        $archName = $pair.Name
        $sgExe = $pair.Exe
        $sgRoot = Join-Path $tempRoot ("sg_" + $archName)
        $srcDir = Join-Path $sgRoot "source"
        $bakDir = Join-Path $sgRoot "backup"
        $subDir = Join-Path $srcDir "nested"
        New-Item -ItemType Directory -Force -Path $subDir | Out-Null

        $saveA = Join-Path $srcDir "ddda.sav"
        $saveB = Join-Path $subDir "pawn.dat"
        [System.IO.File]::WriteAllBytes($saveA, [byte[]]@(1, 2, 3, 4, 5, 6, 7, 8, 9, 10))
        [System.IO.File]::WriteAllBytes($saveB, [byte[]]@(0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF))

        & $sgExe backup --game dd1 --source $srcDir --dest $bakDir
        Assert-True ($LASTEXITCODE -eq 0) "[$archName] save_guard_cli backup failed"

        $manifest = Join-Path $bakDir "manifest.json"
        Assert-True (Test-Path $manifest) "[$archName] manifest.json missing"

        $verifyOut = & $sgExe verify --source $srcDir --manifest $manifest 2>&1 | Out-String
        Assert-True ($LASTEXITCODE -eq 0) "[$archName] initial save_guard_cli verify failed: $verifyOut"
        Assert-True ($verifyOut -match "0 mismatches, ALL VERIFIED") "[$archName] verify output missing '0 mismatches, ALL VERIFIED': $verifyOut"

        # Corrupt 1 byte in source save
        $corrupted = [System.IO.File]::ReadAllBytes($saveA)
        $corrupted[3] = $corrupted[3] -bxor 0x55
        [System.IO.File]::WriteAllBytes($saveA, $corrupted)

        $prevEap = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        $corruptOut = & $sgExe verify --source $srcDir --manifest $manifest 2>&1 | Out-String
        $corruptCode = $LASTEXITCODE
        $ErrorActionPreference = $prevEap
        Assert-True ($corruptCode -ne 0) "[$archName] verify MUST fail on corrupted save file ($corruptOut)"

        # Restore and re-verify
        & $sgExe restore --manifest $manifest --target $srcDir
        Assert-True ($LASTEXITCODE -eq 0) "[$archName] save_guard_cli restore failed"

        $verifyPost = & $sgExe verify --source $srcDir --manifest $manifest 2>&1 | Out-String
        Assert-True ($LASTEXITCODE -eq 0) "[$archName] post-restore verify failed: $verifyPost"
        Assert-True ($verifyPost -match "0 mismatches, ALL VERIFIED") "[$archName] post-restore verify missing '0 mismatches, ALL VERIFIED'"
        Write-Host "  [$archName] save_guard_cli backup/verify/corrupt/restore/verify PASSED" -ForegroundColor Green
    }

    Write-Host "=== 4. 4-Process ddcoop_bot Localhost UDP Fault-Injected Soak (4P -> 3P -> Reconnect -> 4P) ===" -ForegroundColor Cyan
    $botRoot = Join-Path $tempRoot "bot_soak"
    New-Item -ItemType Directory -Force -Path $botRoot | Out-Null
    $hostReady = Join-Path $botRoot "host_ready.json"
    $hostStatus = Join-Path $botRoot "host_status.json"
    $p2Ready = Join-Path $botRoot "p2_ready.json"
    $p2ReadyB = Join-Path $botRoot "p2_ready_restarted.json"
    $p2TokenFile = Join-Path $botRoot "p2_token.txt"
    $resP1 = Join-Path $botRoot "result_p1.json"
    $resP2a = Join-Path $botRoot "result_p2_initial.json"
    $resP2b = Join-Path $botRoot "result_p2_restarted.json"
    $resP3 = Join-Path $botRoot "result_p3.json"
    $resP4 = Join-Path $botRoot "result_p4.json"

    $spawnedProcs = @()
    $p2Port = 0
    try {
        # 150ms RTT split across sockets (75ms each way), 10% loss, 20ms jitter, 10% reorder, 5% dup
        $faultArgs = @(
            "--fault-loss", "0.10",
            "--fault-latency", "75",
            "--fault-jitter", "20",
            "--fault-reorder", "0.10",
            "--fault-dup", "0.05",
            "--scenario", "soak4p",
            "--duration-ms", "30000"
        )

        $p1Args = @(
            "--role", "host", "--port", "0", "--player-id", "1",
            "--name", "HostArisen", "--pawn-name", "Serene", "--pawn-voice", "11",
            "--ready-file", $hostReady, "--status-file", $hostStatus,
            "--expect-reconnect", "--result-file", $resP1
        ) + $faultArgs
        $p1 = Start-Process -FilePath $x64Bot -ArgumentList $p1Args -PassThru -NoNewWindow
        $null = $p1.Handle
        $spawnedProcs += $p1

        $waitDeadline = [DateTime]::UtcNow.AddSeconds(10)
        while (-not (Test-Path $hostReady)) {
            if ([DateTime]::UtcNow -gt $waitDeadline) {
                throw "Timed out waiting for host ready file"
            }
            Start-Sleep -Milliseconds 25
        }
        $hostPort = (Get-Content -Raw $hostReady | ConvertFrom-Json).port
        Assert-True ($hostPort -gt 0) "Invalid host bound port: $hostPort"

        $p2Args = @(
            "--role", "guest", "--port", "0", "--host-port", "$hostPort", "--player-id", "2",
            "--name", "GuestTwo", "--pawn-name", "Rook", "--pawn-voice", "22",
            "--ready-file", $p2Ready, "--leave-after-ms", "2500", "--token-out-file", $p2TokenFile,
            "--result-file", $resP2a
        ) + $faultArgs
        $p2a = Start-Process -FilePath $x64Bot -ArgumentList $p2Args -PassThru -NoNewWindow
        $null = $p2a.Handle
        $spawnedProcs += $p2a
        Start-Sleep -Milliseconds 50

        $p3Args = @(
            "--role", "guest", "--port", "0", "--host-port", "$hostPort", "--player-id", "3",
            "--name", "GuestThree", "--pawn-name", "Vesper", "--pawn-voice", "33",
            "--result-file", $resP3
        ) + $faultArgs
        $p3 = Start-Process -FilePath $x64Bot -ArgumentList $p3Args -PassThru -NoNewWindow
        $null = $p3.Handle
        $spawnedProcs += $p3
        Start-Sleep -Milliseconds 50

        $p4Args = @(
            "--role", "guest", "--port", "0", "--host-port", "$hostPort", "--player-id", "4",
            "--name", "GuestFour", "--pawn-name", "Lyra", "--pawn-voice", "44",
            "--result-file", $resP4
        ) + $faultArgs
        $p4 = Start-Process -FilePath $x64Bot -ArgumentList $p4Args -PassThru -NoNewWindow
        $null = $p4.Handle
        $spawnedProcs += $p4

        # Wait for initial P2 process to leave and exit cleanly
        $p2Exited = $p2a.WaitForExit(20000)
        Assert-True $p2Exited "Initial P2 ddcoop_bot process (PID $($p2a.Id)) timed out"
        Assert-True ($p2a.ExitCode -eq 0) "Initial P2 ddcoop_bot process exited with code $($p2a.ExitCode)"
        Assert-True (Test-Path $p2Ready) "P2 ready file missing: $p2Ready"
        $p2Port = [int](Get-Content -Raw $p2Ready | ConvertFrom-Json).port
        Assert-True ($p2Port -gt 0) "Invalid P2 bound port: $p2Port"
        Assert-True (Test-Path $p2TokenFile) "P2 reconnect token file missing: $p2TokenFile"
        $p2Token = (Get-Content -Raw $p2TokenFile).Trim()
        Assert-True ([uint64]$p2Token -ne 0) "P2 reconnect token must be non-zero"

        # Wait until host confirms 3P reseat has committed before restarting P2 on the exact same UDP port
        $reseat3pDeadline = [DateTime]::UtcNow.AddSeconds(12)
        $seen3p = $false
        while (-not $seen3p) {
            if ([DateTime]::UtcNow -gt $reseat3pDeadline) {
                throw "Timed out waiting for host 3P reseat commit"
            }
            if (Test-Path $hostStatus) {
                try {
                    $st = Get-Content -Raw $hostStatus | ConvertFrom-Json
                    if ($st.postLeave3pCommitted -eq $true) {
                        $seen3p = $true
                        break
                    }
                } catch {
                    # Retry if file is mid-replace
                }
            }
            Start-Sleep -Milliseconds 25
        }

        # Spawn P2 as a brand-new process on the EXACT SAME UDP PORT (identical PeerId!) with a fresh connectionNonce
        $p2bArgs = @(
            "--role", "guest", "--port", "$p2Port", "--host-port", "$hostPort", "--player-id", "2",
            "--name", "GuestTwo", "--pawn-name", "Rook", "--pawn-voice", "22",
            "--ready-file", $p2ReadyB, "--reconnect-token", $p2Token, "--result-file", $resP2b
        ) + $faultArgs
        $p2b = Start-Process -FilePath $x64Bot -ArgumentList $p2bArgs -PassThru -NoNewWindow
        $null = $p2b.Handle
        $spawnedProcs += $p2b

        $procDeadline = [DateTime]::UtcNow.AddSeconds(40)
        foreach ($proc in @($p1, $p2b, $p3, $p4)) {
            $remMs = [int][Math]::Max(100, ($procDeadline - [DateTime]::UtcNow).TotalMilliseconds)
            $exited = $proc.WaitForExit($remMs)
            Assert-True $exited "ddcoop_bot process (PID $($proc.Id)) timed out"
            Assert-True ($proc.ExitCode -eq 0) "ddcoop_bot process (PID $($proc.Id)) exited with code $($proc.ExitCode)"
        }
        Assert-True (Test-Path $p2ReadyB) "Restarted P2 ready file missing: $p2ReadyB"
        $p2PortB = [int](Get-Content -Raw $p2ReadyB | ConvertFrom-Json).port
        Assert-True ($p2PortB -eq $p2Port) "Restarted P2 port mismatch ($p2PortB != $p2Port)"
    }
    finally {
        foreach ($proc in $spawnedProcs) {
            if (-not $proc.HasExited) {
                Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
            }
        }
    }

    # Verify zero leaked spawned bot processes
    foreach ($proc in $spawnedProcs) {
        Assert-True $proc.HasExited "Leaked ddcoop_bot process (PID $($proc.Id))"
    }

    # Parse and validate all 5 bot result files (P1, P2 initial, P2 restarted, P3, P4)
    $r1 = Get-Content -Raw $resP1 | ConvertFrom-Json
    $r2a = Get-Content -Raw $resP2a | ConvertFrom-Json
    $r2b = Get-Content -Raw $resP2b | ConvertFrom-Json
    $r3 = Get-Content -Raw $resP3 | ConvertFrom-Json
    $r4 = Get-Content -Raw $resP4 | ConvertFrom-Json

    foreach ($r in @($r1, $r2a, $r2b, $r3, $r4)) {
        Assert-True ($r.errors.Count -eq 0) "Bot $($r.playerId) reported errors: $($r.errors -join '; ')"
        Assert-True ($r.localConnectionNonce -ne 0) "Bot $($r.playerId) connectionNonce must be non-zero"
        Assert-True ($r.reached4p -eq $true) "Bot $($r.playerId) did not reach 4P"
    }
    Assert-True ($r1.rejectedSpoofCount -eq 0) "Host reported unexpected spoof rejections: $($r1.rejectedSpoofCount)"
    Assert-True ($r2b.localConnectionNonce -ne $r2a.localConnectionNonce) "Restarted P2 must use a fresh connectionNonce ($($r2b.localConnectionNonce) == $($r2a.localConnectionNonce))"

    # Initial 4P progression & voice validation across P1, P2a, P3, P4
    foreach ($r in @($r1, $r2a, $r3, $r4)) {
        Assert-True ($r.voiceGrantUtteranceIds.Count -ge 4) "Bot $($r.playerId) expected >= 4 voice grants, got $($r.voiceGrantUtteranceIds.Count)"
        Assert-True ($r.arisenXp -eq 500) "Bot $($r.playerId) arisenXp expected 500, got $($r.arisenXp)"
        Assert-True ($r.pawnXp -eq 500) "Bot $($r.playerId) pawnXp expected 500 (parked pawn!), got $($r.pawnXp)"
        Assert-True ($r.arisenDcp -eq 120) "Bot $($r.playerId) arisenDcp expected 120, got $($r.arisenDcp)"
        Assert-True ($r.pawnDcp -eq 120) "Bot $($r.playerId) pawnDcp expected 120, got $($r.pawnDcp)"
        Assert-True ($r.gold -eq 250) "Bot $($r.playerId) gold expected 250, got $($r.gold)"
        Assert-True ($r.lootRolls.Count -eq 1) "Bot $($r.playerId) expected 1 loot roll"
    }

    # Identical ordered initial 4 VoiceGrants across P1, P2a, P3, P4
    $expectedVoices = (($r1.voiceGrantUtteranceIds | Select-Object -First 4) -join ",")
    foreach ($r in @($r2a, $r3, $r4)) {
        $gotVoices = (($r.voiceGrantUtteranceIds | Select-Object -First 4) -join ",")
        Assert-True ($gotVoices -eq $expectedVoices) "Initial VoiceGrant order mismatch: $gotVoices vs $expectedVoices"
    }
    Assert-True ($r1.voiceGrantUtteranceIds -contains 101) "Host P1 voice grant missing!"

    # Distinct per-player InstancedLootDrop rolls
    $uniqueRolls = @($r1.lootRolls[0].rollValue, $r2a.lootRolls[0].rollValue, $r3.lootRolls[0].rollValue, $r4.lootRolls[0].rollValue) | Select-Object -Unique
    Assert-True ($uniqueRolls.Count -eq 4) "Expected 4 distinct per-player loot rolls, got $($uniqueRolls.Count)"

    # Verify leave -> 3P reseat AND restarted P2 -> 4P reconnect reseat
    Assert-True ($r2a.activeHumanCount -eq 4) "Leaving bot expected activeHumanCount==4 at leave, got $($r2a.activeHumanCount)"
    foreach ($r in @($r1, $r3, $r4)) {
        Assert-True ($r.reached3pAfterLeave -eq $true) "Bot $($r.playerId) did not record 3P reseat after P2 left"
        Assert-True ($r.epochAt3pAfterLeave -gt $r.epochAt4p) "Bot $($r.playerId) 3P epoch did not increment"
        $roles3p = ($r.slotRolesAt3p -join ",")
        Assert-True ($roles3p -eq "HostArisen,HostMainPawn,GuestArisen,GuestArisen") "Bot $($r.playerId) bad 3P slotRoles: $roles3p"

        Assert-True ($r.reached4pReconnect -eq $true) "Bot $($r.playerId) did not reach 4P after P2 restarted"
        Assert-True ($r.epochAt4pReconnect -gt $r.epochAt3pAfterLeave) "Bot $($r.playerId) reconnect 4P epoch did not increment"
        Assert-True ($r.activeHumanCount -eq 4) "Bot $($r.playerId) expected final 4P, got $($r.activeHumanCount)"
        $rolesFinal = ($r.slotRoles -join ",")
        Assert-True ($rolesFinal -eq "HostArisen,GuestArisen,GuestArisen,GuestArisen") "Bot $($r.playerId) bad reconnect 4P slotRoles: $rolesFinal"
        Assert-True ($r.voiceGrantUtteranceIds -contains 202) "Bot $($r.playerId) missing post-reconnect voice grant 202"
    }

    Assert-True ($r2b.activeHumanCount -eq 4) "Restarted P2 expected activeHumanCount==4, got $($r2b.activeHumanCount)"
    Assert-True ($r2b.epoch -eq $r1.epochAt4pReconnect) "Restarted P2 epoch mismatch ($($r2b.epoch) vs $($r1.epochAt4pReconnect))"
    $r2bRoles = ($r2b.slotRoles -join ",")
    Assert-True ($r2bRoles -eq "HostArisen,GuestArisen,GuestArisen,GuestArisen") "Restarted P2 bad 4P slotRoles: $r2bRoles"
    Assert-True ($r2b.voiceGrantUtteranceIds -contains 202) "Restarted P2 missing own post-reconnect voice grant 202"

    $totalRetrans = $r1.packetsRetransmitted + $r2a.packetsRetransmitted + $r2b.packetsRetransmitted + $r3.packetsRetransmitted + $r4.packetsRetransmitted
    Write-Host "  [4a] 4P->3P->4P Same-Port Reconnect UDP Fault-Injected Soak PASSED (P2 port=$p2Port, epochs $($r1.epochAt4p)->$($r1.epochAt3pAfterLeave)->$($r1.epochAt4pReconnect), P2 nonces $($r2a.localConnectionNonce)->$($r2b.localConnectionNonce), voices=[$($r1.voiceGrantUtteranceIds -join ',')], retransmits=$totalRetrans)" -ForegroundColor Green

    Write-Host "=== 4b. 4-Process ddcoop_bot Hard Crash-Kill (Stop-Process -Force, NO LeaveNotice) -> Same-Port Rejoin Soak ===" -ForegroundColor Cyan
    $crashRoot = Join-Path $tempRoot "bot_crash_soak"
    New-Item -ItemType Directory -Force -Path $crashRoot | Out-Null
    $cHostReady = Join-Path $crashRoot "host_ready.json"
    $cHostStatus = Join-Path $crashRoot "host_status.json"
    $cP2Ready = Join-Path $crashRoot "p2_ready.json"
    $cP2ReadyB = Join-Path $crashRoot "p2_ready_restarted.json"
    $cP2Status = Join-Path $crashRoot "p2_status.json"
    $cP2TokenFile = Join-Path $crashRoot "p2_token.txt"
    $cResP1 = Join-Path $crashRoot "result_p1.json"
    $cResP2b = Join-Path $crashRoot "result_p2_restarted.json"
    $cResP3 = Join-Path $crashRoot "result_p3.json"
    $cResP4 = Join-Path $crashRoot "result_p4.json"

    $crashProcs = @()
    $cP2Port = 0
    $cP2OldNonce = 0
    try {
        $faultArgs = @(
            "--fault-loss", "0.10",
            "--fault-latency", "75",
            "--fault-jitter", "20",
            "--fault-reorder", "0.10",
            "--fault-dup", "0.05",
            "--scenario", "soak4p",
            "--duration-ms", "30000"
        )

        $cp1Args = @(
            "--role", "host", "--port", "0", "--player-id", "1",
            "--name", "HostArisen", "--pawn-name", "Serene", "--pawn-voice", "11",
            "--ready-file", $cHostReady, "--status-file", $cHostStatus,
            "--expect-reconnect", "--result-file", $cResP1
        ) + $faultArgs
        $cp1 = Start-Process -FilePath $x64Bot -ArgumentList $cp1Args -PassThru -NoNewWindow
        $null = $cp1.Handle
        $crashProcs += $cp1

        $waitDeadline = [DateTime]::UtcNow.AddSeconds(10)
        while (-not (Test-Path $cHostReady)) {
            if ([DateTime]::UtcNow -gt $waitDeadline) {
                throw "Timed out waiting for crash-soak host ready file"
            }
            Start-Sleep -Milliseconds 25
        }
        $cHostPort = (Get-Content -Raw $cHostReady | ConvertFrom-Json).port
        Assert-True ($cHostPort -gt 0) "Invalid crash-soak host bound port: $cHostPort"

        $cp2aArgs = @(
            "--role", "guest", "--port", "0", "--host-port", "$cHostPort", "--player-id", "2",
            "--name", "GuestTwo", "--pawn-name", "Rook", "--pawn-voice", "22",
            "--ready-file", $cP2Ready, "--status-file", $cP2Status,
            "--token-out-file", $cP2TokenFile, "--crash-stay-alive"
        ) + $faultArgs
        $cp2a = Start-Process -FilePath $x64Bot -ArgumentList $cp2aArgs -PassThru -NoNewWindow
        $null = $cp2a.Handle
        $crashProcs += $cp2a
        Start-Sleep -Milliseconds 50

        $cp3Args = @(
            "--role", "guest", "--port", "0", "--host-port", "$cHostPort", "--player-id", "3",
            "--name", "GuestThree", "--pawn-name", "Vesper", "--pawn-voice", "33",
            "--result-file", $cResP3
        ) + $faultArgs
        $cp3 = Start-Process -FilePath $x64Bot -ArgumentList $cp3Args -PassThru -NoNewWindow
        $null = $cp3.Handle
        $crashProcs += $cp3
        Start-Sleep -Milliseconds 50

        $cp4Args = @(
            "--role", "guest", "--port", "0", "--host-port", "$cHostPort", "--player-id", "4",
            "--name", "GuestFour", "--pawn-name", "Lyra", "--pawn-voice", "44",
            "--result-file", $cResP4
        ) + $faultArgs
        $cp4 = Start-Process -FilePath $x64Bot -ArgumentList $cp4Args -PassThru -NoNewWindow
        $null = $cp4.Handle
        $crashProcs += $cp4

        # Wait until P2a has completed initial 4P soak (voices, kill, loot) and persisted token + port
        $soakDeadline = [DateTime]::UtcNow.AddSeconds(15)
        $p2SoakReady = $false
        while (-not $p2SoakReady) {
            if ([DateTime]::UtcNow -gt $soakDeadline) {
                throw "Timed out waiting for P2a initial 4P soak readiness before hard crash-kill"
            }
            if ((Test-Path $cP2Status) -and (Test-Path $cP2Ready) -and (Test-Path $cP2TokenFile)) {
                try {
                    $st2 = Get-Content -Raw $cP2Status | ConvertFrom-Json
                    if ($st2.soakReady -eq $true) {
                        $p2SoakReady = $true
                        break
                    }
                } catch {
                    # Retry if file is mid-replace
                }
            }
            Start-Sleep -Milliseconds 25
        }

        $p2aInfo = Get-Content -Raw $cP2Ready | ConvertFrom-Json
        $cP2Port = [int]$p2aInfo.port
        $cP2OldNonce = [uint32]$p2aInfo.connectionNonce
        Assert-True ($cP2Port -gt 0) "Invalid P2a bound port: $cP2Port"
        Assert-True ($cP2OldNonce -ne 0) "Invalid P2a connectionNonce: $cP2OldNonce"
        $cP2Token = (Get-Content -Raw $cP2TokenFile).Trim()
        Assert-True ([uint64]$cP2Token -ne 0) "P2a reconnect token must be non-zero"

        # HARD CRASH-KILL P2a with NO LeaveNotice while host keeps sending live traffic!
        Stop-Process -Id $cp2a.Id -Force
        $null = $cp2a.WaitForExit(5000)
        Assert-True $cp2a.HasExited "P2a did not terminate after Stop-Process -Force"

        # Let host continue sending live UDP traffic to P2's port before restarting P2b
        Start-Sleep -Milliseconds 500

        # Restart P2b as a fresh process on the EXACT SAME UDP PORT with its saved reconnectToken
        $cp2bArgs = @(
            "--role", "guest", "--port", "$cP2Port", "--host-port", "$cHostPort", "--player-id", "2",
            "--name", "GuestTwo", "--pawn-name", "Rook", "--pawn-voice", "22",
            "--ready-file", $cP2ReadyB, "--reconnect-token", $cP2Token, "--result-file", $cResP2b
        ) + $faultArgs
        $cp2b = Start-Process -FilePath $x64Bot -ArgumentList $cp2bArgs -PassThru -NoNewWindow
        $null = $cp2b.Handle
        $crashProcs += $cp2b

        $crashDeadline = [DateTime]::UtcNow.AddSeconds(40)
        foreach ($proc in @($cp1, $cp2b, $cp3, $cp4)) {
            $remMs = [int][Math]::Max(100, ($crashDeadline - [DateTime]::UtcNow).TotalMilliseconds)
            $exited = $proc.WaitForExit($remMs)
            Assert-True $exited "Crash-soak ddcoop_bot process (PID $($proc.Id)) timed out"
            Assert-True ($proc.ExitCode -eq 0) "Crash-soak ddcoop_bot process (PID $($proc.Id)) exited with code $($proc.ExitCode)"
        }
        Assert-True (Test-Path $cP2ReadyB) "Restarted crash-soak P2 ready file missing: $cP2ReadyB"
        $cP2PortB = [int](Get-Content -Raw $cP2ReadyB | ConvertFrom-Json).port
        Assert-True ($cP2PortB -eq $cP2Port) "Restarted crash-soak P2 port mismatch ($cP2PortB != $cP2Port)"
    }
    finally {
        foreach ($proc in $crashProcs) {
            if (-not $proc.HasExited) {
                Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
            }
        }
    }

    foreach ($proc in $crashProcs) {
        Assert-True $proc.HasExited "Leaked crash-soak ddcoop_bot process (PID $($proc.Id))"
    }

    $cr1 = Get-Content -Raw $cResP1 | ConvertFrom-Json
    $cr2b = Get-Content -Raw $cResP2b | ConvertFrom-Json
    $cr3 = Get-Content -Raw $cResP3 | ConvertFrom-Json
    $cr4 = Get-Content -Raw $cResP4 | ConvertFrom-Json

    foreach ($r in @($cr1, $cr2b, $cr3, $cr4)) {
        Assert-True ($r.errors.Count -eq 0) "Crash-soak bot $($r.playerId) reported errors: $($r.errors -join '; ')"
        Assert-True ($r.localConnectionNonce -ne 0) "Crash-soak bot $($r.playerId) connectionNonce must be non-zero"
        Assert-True ($r.reached4p -eq $true) "Crash-soak bot $($r.playerId) did not reach 4P"
    }
    Assert-True ($cr1.rejectedSpoofCount -eq 0) "Crash-soak host reported unexpected spoof rejections: $($cr1.rejectedSpoofCount)"
    Assert-True ($cr2b.localConnectionNonce -ne $cP2OldNonce) "Crash-restarted P2 must use a fresh connectionNonce ($($cr2b.localConnectionNonce) == $cP2OldNonce)"

    foreach ($r in @($cr1, $cr3, $cr4)) {
        Assert-True ($r.voiceGrantUtteranceIds.Count -ge 4) "Crash-soak bot $($r.playerId) expected >= 4 voice grants, got $($r.voiceGrantUtteranceIds.Count)"
        Assert-True ($r.arisenXp -eq 500) "Crash-soak bot $($r.playerId) arisenXp expected 500, got $($r.arisenXp)"
        Assert-True ($r.pawnXp -eq 500) "Crash-soak bot $($r.playerId) pawnXp expected 500, got $($r.pawnXp)"
        Assert-True ($r.arisenDcp -eq 120) "Crash-soak bot $($r.playerId) arisenDcp expected 120, got $($r.arisenDcp)"
        Assert-True ($r.pawnDcp -eq 120) "Crash-soak bot $($r.playerId) pawnDcp expected 120, got $($r.pawnDcp)"
        Assert-True ($r.gold -eq 250) "Crash-soak bot $($r.playerId) gold expected 250, got $($r.gold)"
        Assert-True ($r.lootRolls.Count -eq 1) "Crash-soak bot $($r.playerId) expected 1 loot roll"

        Assert-True ($r.reached4pReconnect -eq $true) "Crash-soak bot $($r.playerId) did not commit post-crash 4P reseat"
        Assert-True ($r.epochAt4pReconnect -gt $r.epochAt4p) "Crash-soak bot $($r.playerId) post-crash 4P epoch did not increment"
        Assert-True ($r.activeHumanCount -eq 4) "Crash-soak bot $($r.playerId) expected final 4P, got $($r.activeHumanCount)"
        $rolesFinal = ($r.slotRoles -join ",")
        Assert-True ($rolesFinal -eq "HostArisen,GuestArisen,GuestArisen,GuestArisen") "Crash-soak bot $($r.playerId) bad post-crash 4P slotRoles: $rolesFinal"
        Assert-True ($r.voiceGrantUtteranceIds -contains 202) "Crash-soak bot $($r.playerId) missing post-rejoin voice grant 202"
    }

    Assert-True ($cr2b.activeHumanCount -eq 4) "Crash-restarted P2 expected activeHumanCount==4, got $($cr2b.activeHumanCount)"
    Assert-True ($cr2b.epoch -eq $cr1.epochAt4pReconnect) "Crash-restarted P2 epoch mismatch ($($cr2b.epoch) vs $($cr1.epochAt4pReconnect))"
    $cr2bRoles = ($cr2b.slotRoles -join ",")
    Assert-True ($cr2bRoles -eq "HostArisen,GuestArisen,GuestArisen,GuestArisen") "Crash-restarted P2 bad 4P slotRoles: $cr2bRoles"
    Assert-True ($cr2b.voiceGrantUtteranceIds -contains 202) "Crash-restarted P2 missing own post-rejoin voice grant 202"

    $crashRetrans = $cr1.packetsRetransmitted + $cr2b.packetsRetransmitted + $cr3.packetsRetransmitted + $cr4.packetsRetransmitted
    Write-Host "  [4b] Hard Crash-Kill -> Same-Port Rejoin 4P Soak PASSED (P2 port=$cP2Port, epochs $($cr1.epochAt4p)->$($cr1.epochAt4pReconnect), P2 nonces $cP2OldNonce->$($cr2b.localConnectionNonce), voices=[$($cr1.voiceGrantUtteranceIds -join ',')], retransmits=$crashRetrans)" -ForegroundColor Green

    Write-Host "=== 4c. 4-Process ddcoop_bot combat_loot_soak (Profiles, Enemy Sync, Hits, Climbing, Rewards, Loot, Quests) ===" -ForegroundColor Cyan
    $c4Root = Join-Path $tempRoot "bot_combat_loot_soak"
    New-Item -ItemType Directory -Force -Path $c4Root | Out-Null
    $c4HostReady = Join-Path $c4Root "host_ready.json"
    $c4HostStatus = Join-Path $c4Root "host_status.json"
    $c4P2Status = Join-Path $c4Root "p2_status.json"
    $c4P3Status = Join-Path $c4Root "p3_status.json"
    $c4P4Status = Join-Path $c4Root "p4_status.json"
    $c4StopFile = Join-Path $c4Root "stop.flag"
    $c4ResP1 = Join-Path $c4Root "result_p1.json"
    $c4ResP2 = Join-Path $c4Root "result_p2.json"
    $c4ResP3 = Join-Path $c4Root "result_p3.json"
    $c4ResP4 = Join-Path $c4Root "result_p4.json"

    $c4Procs = @()
    try {
        $c4FaultArgs = @(
            "--fault-loss", "0.05",
            "--fault-latency", "40",
            "--fault-jitter", "10",
            "--fault-reorder", "0.05",
            "--fault-dup", "0.02",
            "--scenario", "combat_loot_soak",
            "--expected-players", "4",
            "--duration-ms", "30000"
        )

        $c4p1Args = @(
            "--role", "host", "--port", "0", "--player-id", "1",
            "--name", "HostArisen", "--pawn-name", "Serene", "--pawn-voice", "11",
            "--ready-file", $c4HostReady, "--status-file", $c4HostStatus,
            "--result-file", $c4ResP1
        ) + $c4FaultArgs
        $c4p1 = Start-Process -FilePath $x64Bot -ArgumentList $c4p1Args -PassThru -NoNewWindow
        $null = $c4p1.Handle
        $c4Procs += $c4p1

        $waitDeadline = [DateTime]::UtcNow.AddSeconds(10)
        while (-not (Test-Path $c4HostReady)) {
            if ([DateTime]::UtcNow -gt $waitDeadline) {
                throw "Timed out waiting for combat_loot_soak host ready file"
            }
            Start-Sleep -Milliseconds 25
        }
        $c4HostPort = (Get-Content -Raw $c4HostReady | ConvertFrom-Json).port
        Assert-True ($c4HostPort -gt 0) "Invalid combat_loot_soak host bound port: $c4HostPort"

        $c4Guests = @(
            @{ Id = "2"; Name = "GuestTwo"; Pawn = "Rook"; Voice = "22"; Status = $c4P2Status; Result = $c4ResP2 },
            @{ Id = "3"; Name = "GuestThree"; Pawn = "Vesper"; Voice = "33"; Status = $c4P3Status; Result = $c4ResP3 },
            @{ Id = "4"; Name = "GuestFour"; Pawn = "Lyra"; Voice = "44"; Status = $c4P4Status; Result = $c4ResP4 }
        )
        foreach ($g in $c4Guests) {
            $gArgs = @(
                "--role", "guest", "--port", "0", "--host-port", "$c4HostPort", "--player-id", $g.Id,
                "--name", $g.Name, "--pawn-name", $g.Pawn, "--pawn-voice", $g.Voice,
                "--status-file", $g.Status, "--stop-file", $c4StopFile,
                "--result-file", $g.Result
            ) + $c4FaultArgs
            $gp = Start-Process -FilePath $x64Bot -ArgumentList $gArgs -PassThru -NoNewWindow
            $null = $gp.Handle
            $c4Procs += $gp
            Start-Sleep -Milliseconds 50
        }

        $hostExited = $c4p1.WaitForExit(35000)
        Assert-True $hostExited "combat_loot_soak host (PID $($c4p1.Id)) timed out"
        Assert-True ($c4p1.ExitCode -eq 0) "combat_loot_soak host exited with code $($c4p1.ExitCode)"

        # Give guests a brief window to process LeaveNotice, then signal stop-file if needed.
        $guestWaitDeadline = [DateTime]::UtcNow.AddSeconds(2)
        while ([DateTime]::UtcNow -lt $guestWaitDeadline) {
            if (($c4Procs | Where-Object { -not $_.HasExited }).Count -eq 0) {
                break
            }
            Start-Sleep -Milliseconds 50
        }
        if (($c4Procs | Where-Object { -not $_.HasExited }).Count -gt 0) {
            [System.IO.File]::WriteAllText($c4StopFile, "stop`n")
        }

        $c4Deadline = [DateTime]::UtcNow.AddSeconds(15)
        foreach ($proc in $c4Procs) {
            $remMs = [int][Math]::Max(100, ($c4Deadline - [DateTime]::UtcNow).TotalMilliseconds)
            $exited = $proc.WaitForExit($remMs)
            Assert-True $exited "combat_loot_soak ddcoop_bot process (PID $($proc.Id)) timed out"
            Assert-True ($proc.ExitCode -eq 0) "combat_loot_soak ddcoop_bot process (PID $($proc.Id)) exited with code $($proc.ExitCode)"
        }
    }
    finally {
        foreach ($proc in $c4Procs) {
            if (-not $proc.HasExited) {
                Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
            }
        }
    }

    foreach ($proc in $c4Procs) {
        Assert-True $proc.HasExited "Leaked combat_loot_soak ddcoop_bot process (PID $($proc.Id))"
    }

    $cl1 = Get-Content -Raw $c4ResP1 | ConvertFrom-Json
    $cl2 = Get-Content -Raw $c4ResP2 | ConvertFrom-Json
    $cl3 = Get-Content -Raw $c4ResP3 | ConvertFrom-Json
    $cl4 = Get-Content -Raw $c4ResP4 | ConvertFrom-Json

    foreach ($r in @($cl1, $cl2, $cl3, $cl4)) {
        Assert-True ($r.scenario -eq "combat_loot_soak") "Bot $($r.playerId) bad scenario: $($r.scenario)"
        Assert-True ($r.errors.Count -eq 0) "combat_loot_soak bot $($r.playerId) reported errors: $($r.errors -join '; ')"
        Assert-True ($r.reached4p -eq $true) "combat_loot_soak bot $($r.playerId) did not reach 4P"
        Assert-True ($r.activeHumanCount -eq 4) "combat_loot_soak bot $($r.playerId) expected 4P, got $($r.activeHumanCount)"
        Assert-True ($r.localMainPawnMode -eq "ParkedGhostSpeaker") "combat_loot_soak bot $($r.playerId) expected ParkedGhostSpeaker"
        Assert-True (($r.slotRoles -join ",") -eq "HostArisen,GuestArisen,GuestArisen,GuestArisen") "combat_loot_soak bot $($r.playerId) bad slotRoles"
        Assert-True ($r.profilesApplied -gt 0) "combat_loot_soak bot $($r.playerId) expected profilesApplied > 0"
        Assert-True ($r.hitsApplied -ge 3) "combat_loot_soak bot $($r.playerId) expected hitsApplied >= 3, got $($r.hitsApplied)"
        Assert-True ($r.climbStatesApplied -ge 6) "combat_loot_soak bot $($r.playerId) expected climbStatesApplied >= 6, got $($r.climbStatesApplied)"
        Assert-True ($r.rewardsApplied -eq 1) "combat_loot_soak bot $($r.playerId) expected rewardsApplied == 1, got $($r.rewardsApplied)"
        Assert-True ($r.arisenXp -eq 500 -and $r.pawnXp -eq 500) "combat_loot_soak bot $($r.playerId) bad XP ($($r.arisenXp)/$($r.pawnXp))"
        Assert-True ($r.arisenDcp -eq 120 -and $r.pawnDcp -eq 120) "combat_loot_soak bot $($r.playerId) bad DCP ($($r.arisenDcp)/$($r.pawnDcp))"
        Assert-True ($r.gold -eq 250) "combat_loot_soak bot $($r.playerId) bad gold $($r.gold)"
        Assert-True ($r.lootDropsApplied -eq 1 -and $r.lootRolls.Count -eq 1) "combat_loot_soak bot $($r.playerId) expected 1 loot drop"
        Assert-True ($r.questsSynced -eq 1) "combat_loot_soak bot $($r.playerId) expected questsSynced == 1, got $($r.questsSynced)"
    }
    Assert-True ($cl1.rejectedSpoofCount -eq 0) "combat_loot_soak host reported spoof rejections: $($cl1.rejectedSpoofCount)"
    Assert-True ($cl1.enemySnapshotsSent -gt 0) "combat_loot_soak host expected enemySnapshotsSent > 0"
    foreach ($r in @($cl2, $cl3, $cl4)) {
        Assert-True ($r.enemySnapshotsReceived -gt 0) "combat_loot_soak guest $($r.playerId) expected enemySnapshotsReceived > 0"
    }
    $uniqueCombatLootSeeds = @($cl1.lootSeeds[0], $cl2.lootSeeds[0], $cl3.lootSeeds[0], $cl4.lootSeeds[0]) | Select-Object -Unique
    Assert-True ($uniqueCombatLootSeeds.Count -eq 4) "combat_loot_soak expected 4 distinct deterministic lootSeeds, got $($uniqueCombatLootSeeds.Count)"
    Write-Host "  [4c] 4P combat_loot_soak PASSED (hits=$($cl1.hitsApplied), climbs=$($cl1.climbStatesApplied), quests=$($cl1.questsSynced), 4 unique loot seeds)" -ForegroundColor Green

    Write-Host "=== 5. Dummy-Folder Rehearsal of scripts/deploy.ps1 & scripts/uninstall.ps1 ===" -ForegroundColor Cyan
    $deployScript = Join-Path $RepoRoot "scripts\deploy.ps1"
    $uninstallScript = Join-Path $RepoRoot "scripts\uninstall.ps1"
    Assert-True (Test-Path $deployScript) "Missing deploy script: $deployScript"
    Assert-True (Test-Path $uninstallScript) "Missing uninstall script: $uninstallScript"

    $rehearsalRoot = Join-Path $tempRoot "deploy_rehearsal"
    $dd1DummyDir = Join-Path $rehearsalRoot "dd1_game"
    $dd2DummyDir = Join-Path $rehearsalRoot "dd2_game"
    $dd1DummySave = Join-Path $rehearsalRoot "dd1_save"
    $dd2DummySave = Join-Path $rehearsalRoot "dd2_save"
    $rehearsalBackupRoot = Join-Path $rehearsalRoot "backups\initial_vanilla"
    $rehearsalManifestDir = Join-Path $rehearsalRoot "backups\deploy_manifests"

    foreach ($d in @($dd1DummyDir, $dd2DummyDir, $dd1DummySave, $dd2DummySave)) {
        New-Item -ItemType Directory -Force -Path $d | Out-Null
    }

    $origDd1Exe = [byte[]]@(0x4D, 0x5A, 0x01, 0x02, 0x03, 0x04)
    $origDd1Dinput = [byte[]]@(0x4D, 0x5A, 0xDE, 0xAD, 0xBE, 0xEF, 0x11, 0x22, 0x33, 0x44)
    $origDd2Exe = [byte[]]@(0x4D, 0x5A, 0x05, 0x06, 0x07, 0x08)
    $origDd2Dinput = [byte[]]@(0x4D, 0x5A, 0xCA, 0xFE, 0xBA, 0xBE, 0x55, 0x66, 0x77, 0x88)

    [System.IO.File]::WriteAllBytes((Join-Path $dd1DummyDir "DDDA.exe"), $origDd1Exe)
    [System.IO.File]::WriteAllBytes((Join-Path $dd1DummyDir "dinput8.dll"), $origDd1Dinput)
    [System.IO.File]::WriteAllBytes((Join-Path $dd2DummyDir "DD2.exe"), $origDd2Exe)
    [System.IO.File]::WriteAllBytes((Join-Path $dd2DummyDir "dinput8.dll"), $origDd2Dinput)

    [System.IO.File]::WriteAllBytes((Join-Path $dd1DummySave "DDDA.sav"), [byte[]]@(1, 2, 3, 4, 5, 6, 7, 8))
    [System.IO.File]::WriteAllBytes((Join-Path $dd2DummySave "data000.bin"), [byte[]]@(9, 8, 7, 6, 5, 4, 3, 2))

    & $x86SaveGuard backup --game dd1 --source $dd1DummySave --dest (Join-Path $rehearsalBackupRoot "dd1_367500")
    Assert-True ($LASTEXITCODE -eq 0) "Dummy DD1 backup failed"
    & $x64SaveGuard backup --game dd2 --source $dd2DummySave --dest (Join-Path $rehearsalBackupRoot "dd2_2054970")
    Assert-True ($LASTEXITCODE -eq 0) "Dummy DD2 backup failed"

    function Get-FolderFileBytes([string]$rootDir) {
        $map = @{}
        $files = Get-ChildItem -Path $rootDir -Recurse -File | Sort-Object FullName
        foreach ($f in $files) {
            $rel = $f.FullName.Substring($rootDir.Length).TrimStart('\', '/')
            $map[$rel] = [System.IO.File]::ReadAllBytes($f.FullName)
        }
        return $map
    }

    function Assert-BytesEqual([byte[]]$a, [byte[]]$b, [string]$label) {
        Assert-True ($a.Length -eq $b.Length) "$label byte length mismatch ($($a.Length) != $($b.Length))"
        for ($idx = 0; $idx -lt $a.Length; $idx++) {
            if ($a[$idx] -ne $b[$idx]) {
                throw "ASSERTION FAILED: $label byte mismatch at offset $idx"
            }
        }
    }

    function Assert-FolderExactMatch([string]$rootDir, [hashtable]$expectedMap, [string]$label) {
        $actualMap = Get-FolderFileBytes $rootDir
        Assert-True ($actualMap.Count -eq $expectedMap.Count) "$label file count mismatch ($($actualMap.Count) != $($expectedMap.Count))"
        foreach ($k in $expectedMap.Keys) {
            Assert-True ($actualMap.ContainsKey($k)) "$label missing expected file: $k"
            Assert-BytesEqual $actualMap[$k] $expectedMap[$k] "$label/$k"
        }
    }

    $dd1Baseline = Get-FolderFileBytes $dd1DummyDir
    $dd2Baseline = Get-FolderFileBytes $dd2DummyDir

    # 5a. Missing live save dir refusal (DD1 & DD2)
    $missingDd1Save = Join-Path $rehearsalRoot "missing_dd1_save"
    $missingDd2Save = Join-Path $rehearsalRoot "missing_dd2_save"
    $dd1Refused = $false
    try {
        & $deployScript -Game dd1 -Dd1Dir $dd1DummyDir -Dd1SaveDir $missingDd1Save -BackupRoot $rehearsalBackupRoot -ManifestDir $rehearsalManifestDir
    } catch {
        $dd1Refused = $true
        Assert-True ($_.Exception.Message -match "save directory not found") "Unexpected DD1 missing save dir error: $($_.Exception.Message)"
    }
    Assert-True $dd1Refused "deploy.ps1 MUST refuse missing live DD1 save directory"

    $dd2Refused = $false
    try {
        & $deployScript -Game dd2 -Dd2Dir $dd2DummyDir -Dd2SaveDir $missingDd2Save -BackupRoot $rehearsalBackupRoot -ManifestDir $rehearsalManifestDir
    } catch {
        $dd2Refused = $true
        Assert-True ($_.Exception.Message -match "save directory not found") "Unexpected DD2 missing save dir error: $($_.Exception.Message)"
    }
    Assert-True $dd2Refused "deploy.ps1 MUST refuse missing live DD2 save directory"
    Assert-FolderExactMatch $dd1DummyDir $dd1Baseline "DD1 after missing-save refusal"
    Assert-FolderExactMatch $dd2DummyDir $dd2Baseline "DD2 after missing-save refusal"

    # 5b. Forced mid-copy failure rollback: block reframework\plugins with a file after dinput8.dll is overwritten
    $dd2RfDir = Join-Path $dd2DummyDir "reframework"
    New-Item -ItemType Directory -Force -Path $dd2RfDir | Out-Null
    [System.IO.File]::WriteAllBytes((Join-Path $dd2RfDir "plugins"), [byte[]]@(0x01, 0x02))
    $midFailCaught = $false
    try {
        & $deployScript -Game dd2 -Dd2Dir $dd2DummyDir -Dd2SaveDir $dd2DummySave -BackupRoot $rehearsalBackupRoot -ManifestDir $rehearsalManifestDir
    } catch {
        $midFailCaught = $true
    }
    Assert-True $midFailCaught "deploy.ps1 MUST fail when reframework\plugins cannot be created as a directory"
    Assert-BytesEqual ([System.IO.File]::ReadAllBytes((Join-Path $dd2DummyDir "dinput8.dll"))) $origDd2Dinput "DD2 dinput8.dll after mid-copy rollback"
    Assert-True (-not (Test-Path (Join-Path $rehearsalManifestDir "dd2_deployed.json"))) "dd2_deployed.json must be removed after clean rollback"
    $leftoverBaks = Get-ChildItem -Path $rehearsalManifestDir -Filter "*.bak" -ErrorAction SilentlyContinue
    Assert-True ($null -eq $leftoverBaks -or $leftoverBaks.Count -eq 0) "Rollback left behind backup file(s) in $rehearsalManifestDir"
    Remove-Item -Recurse -Force $dd2RfDir
    Assert-FolderExactMatch $dd2DummyDir $dd2Baseline "DD2 after mid-copy rollback cleanup"

    # 5c. Deploy -> refuse redeploy -> uninstall restoring both DD1 and DD2 byte-identically
    & $deployScript -Game both -Dd1Dir $dd1DummyDir -Dd2Dir $dd2DummyDir -Dd1SaveDir $dd1DummySave -Dd2SaveDir $dd2DummySave -BackupRoot $rehearsalBackupRoot -ManifestDir $rehearsalManifestDir
    Assert-True (Test-Path (Join-Path $rehearsalManifestDir "dd1_deployed.json")) "dd1_deployed.json missing after deploy"
    Assert-True (Test-Path (Join-Path $rehearsalManifestDir "dd2_deployed.json")) "dd2_deployed.json missing after deploy"
    $dd1ConfigDeployed = Join-Path $dd1DummyDir "dd1_coop_config.json"
    $dd2UiLuaDeployed = Join-Path $dd2DummyDir "reframework\autorun\dd2_coop_ui.lua"
    $dd2ConfigDeployed = Join-Path $dd2DummyDir "reframework\data\dd2_coop_config.json"
    Assert-True (Test-Path $dd1ConfigDeployed) "dd1_coop_config.json missing after deploy"
    Assert-True (Test-Path (Join-Path $dd2DummyDir "reframework\plugins\dd2_coop.dll")) "dd2_coop.dll missing after deploy"
    Assert-True (Test-Path (Join-Path $dd2DummyDir "reframework\autorun\dd2_coop_discovery.lua")) "dd2_coop_discovery.lua missing after deploy"
    Assert-True (Test-Path $dd2UiLuaDeployed) "dd2_coop_ui.lua missing after deploy"
    Assert-True (Test-Path $dd2ConfigDeployed) "dd2_coop_config.json missing after deploy"
    $dd1CfgObj = Get-Content -Raw $dd1ConfigDeployed | ConvertFrom-Json
    $dd2CfgObj = Get-Content -Raw $dd2ConfigDeployed | ConvertFrom-Json
    Assert-True ((-not [string]::IsNullOrWhiteSpace($dd1CfgObj.backupManifestPath)) -and ($dd1CfgObj.liveSaveDir -eq $dd1DummySave) -and ($dd1CfgObj.hostSpeaksIn3P -eq $false) -and ($dd1CfgObj.audioVoiceEnabled -eq $true)) "Invalid deployed dd1_coop_config.json fields"
    Assert-True ((-not [string]::IsNullOrWhiteSpace($dd2CfgObj.backupManifestPath)) -and ($dd2CfgObj.liveSaveDir -eq $dd2DummySave) -and ($dd2CfgObj.hostSpeaksIn3P -eq $false) -and ($dd2CfgObj.audioVoiceEnabled -eq $true)) "Invalid deployed dd2_coop_config.json fields"

    $redeployRefused = $false
    try {
        & $deployScript -Game both -Dd1Dir $dd1DummyDir -Dd2Dir $dd2DummyDir -Dd1SaveDir $dd1DummySave -Dd2SaveDir $dd2DummySave -BackupRoot $rehearsalBackupRoot -ManifestDir $rehearsalManifestDir
    } catch {
        $redeployRefused = $true
        Assert-True ($_.Exception.Message -match "Active manifest already exists") "Unexpected redeploy error: $($_.Exception.Message)"
    }
    Assert-True $redeployRefused "deploy.ps1 MUST refuse redeploy while active manifest exists"

    & $uninstallScript -Game both -ManifestDir $rehearsalManifestDir
    Assert-True (-not (Test-Path (Join-Path $rehearsalManifestDir "dd1_deployed.json"))) "dd1_deployed.json still exists after uninstall"
    Assert-True (-not (Test-Path (Join-Path $rehearsalManifestDir "dd2_deployed.json"))) "dd2_deployed.json still exists after uninstall"
    Assert-True (-not (Test-Path $dd1ConfigDeployed)) "dd1_coop_config.json still exists after uninstall"
    Assert-True (-not (Test-Path $dd2UiLuaDeployed)) "dd2_coop_ui.lua still exists after uninstall"
    Assert-True (-not (Test-Path $dd2ConfigDeployed)) "dd2_coop_config.json still exists after uninstall"
    $leftoverAfterUninstall = Get-ChildItem -Path $rehearsalManifestDir -Filter "*.bak" -ErrorAction SilentlyContinue
    Assert-True ($null -eq $leftoverAfterUninstall -or $leftoverAfterUninstall.Count -eq 0) "Uninstall left behind backup file(s)"
    Assert-FolderExactMatch $dd1DummyDir $dd1Baseline "DD1 after uninstall"
    Assert-FolderExactMatch $dd2DummyDir $dd2Baseline "DD2 after uninstall"

    # 5d. Backup-Hash-Before-Delete Guard: corrupted .bak must abort uninstall BEFORE deleting deployed target
    & $deployScript -Game dd1 -Dd1Dir $dd1DummyDir -Dd1SaveDir $dd1DummySave -BackupRoot $rehearsalBackupRoot -ManifestDir $rehearsalManifestDir
    $dd1Manifest5dPath = Join-Path $rehearsalManifestDir "dd1_deployed.json"
    Assert-True (Test-Path $dd1Manifest5dPath) "5d: dd1_deployed.json missing after deploy"
    $m5d = Get-Content -Raw $dd1Manifest5dPath | ConvertFrom-Json
    Assert-True ($m5d.files.Count -ge 1) "5d: expected >= 1 deployed file in dd1_deployed.json"
    Assert-True ($m5d.files[0].hadOriginal -eq $true) "5d: expected files[0].hadOriginal == true"
    $bak5d = $m5d.files[0].origBackup
    Assert-True (-not [string]::IsNullOrWhiteSpace($bak5d) -and (Test-Path -LiteralPath $bak5d)) "5d: origBackup missing: $bak5d"

    $bakBytes5d = [System.IO.File]::ReadAllBytes($bak5d)
    Assert-True ($bakBytes5d.Length -gt 0) "5d: origBackup is empty"
    $bakBytes5d[0] = $bakBytes5d[0] -bxor 0xFF
    [System.IO.File]::WriteAllBytes($bak5d, $bakBytes5d)

    $hashGuardThrew = $false
    $hashGuardErr = ""
    try {
        & $uninstallScript -Game dd1 -ManifestDir $rehearsalManifestDir
        if ($LASTEXITCODE -ne 0) {
            $hashGuardThrew = $true
            $hashGuardErr = "exit code $LASTEXITCODE"
        }
    } catch {
        $hashGuardThrew = $true
        $hashGuardErr = $_.Exception.Message
    }
    Assert-True $hashGuardThrew "5d: uninstall.ps1 MUST fail when original backup .bak hash is corrupted"
    Assert-True ($hashGuardErr -match "hash mismatch") "5d: expected hash mismatch error, got: $hashGuardErr"
    $deployedTarget5d = Join-Path $dd1DummyDir "dinput8.dll"
    Assert-True (Test-Path -LiteralPath $deployedTarget5d) "5d: deployed target $deployedTarget5d must NOT be deleted when .bak hash mismatches"

    # Clean up 5d dummy deploy artifacts safely
    Remove-Item -LiteralPath $bak5d -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $dd1Manifest5dPath -Force -ErrorAction SilentlyContinue
    [System.IO.File]::WriteAllBytes($deployedTarget5d, $origDd1Dinput)
    Assert-FolderExactMatch $dd1DummyDir $dd1Baseline "DD1 after 5d cleanup"
    Write-Host "  Deploy/Rollback/Refusal/Uninstall/Backup-Hash-Guard rehearsal PASSED (DD1 & DD2 restored byte-identically)" -ForegroundColor Green
    Write-Host "=== ALL TESTS PASSED ===" -ForegroundColor Green
}
finally {
    if (Test-Path $tempRoot) {
        Remove-Item -Recurse -Force $tempRoot -ErrorAction SilentlyContinue
    }
}
