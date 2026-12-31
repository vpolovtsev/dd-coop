param(
    [string]$Version = "0.1.0-alpha",
    [string]$OutDir = "dist",
    [switch]$SkipRehearsal
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$PinnedRfZipSha256 = "1749cc2d172c4a8eb596b15c9f8d45f591eb6a1ae0c4c5feb4a521b2a40aa312"
$Utf8NoBom = [System.Text.UTF8Encoding]::new($false)

$OutDirPath = if ([System.IO.Path]::IsPathRooted($OutDir)) {
    $OutDir
} else {
    Join-Path $RepoRoot $OutDir
}
New-Item -ItemType Directory -Force -Path $OutDirPath | Out-Null

$dd1Dll = Join-Path $RepoRoot "build\x86\games\dd1_coop\dinput8.dll"
if (-not (Test-Path -LiteralPath $dd1Dll)) {
    $dd1Dll = Join-Path $RepoRoot "build\x86\dinput8.dll"
}
$dd2Dll = Join-Path $RepoRoot "build\x64\dd2_coop.dll"
$dd2UiLua = Join-Path $RepoRoot "games\dd2_coop\lua\dd2_coop_ui.lua"
$dd2DiscLua = Join-Path $RepoRoot "games\dd2_coop\lua\dd2_coop_discovery.lua"
$rfZip = Join-Path $RepoRoot "third_party\reframework\dist\REFramework.zip"
$saveGuardCli = Join-Path $RepoRoot "build\x64\save_guard_cli.exe"
if (-not (Test-Path -LiteralPath $saveGuardCli)) {
    $saveGuardCli = Join-Path $RepoRoot "build\x86\save_guard_cli.exe"
}
$noticesFile = Join-Path $RepoRoot "THIRD_PARTY_NOTICES.txt"
$relDir = Join-Path $RepoRoot "scripts\release"

$requiredFiles = @(
    $dd1Dll,
    $dd2Dll,
    $dd2UiLua,
    $dd2DiscLua,
    $rfZip,
    $saveGuardCli,
    $noticesFile,
    (Join-Path $relDir "Install-DDCoop.bat"),
    (Join-Path $relDir "Refresh-Backup.bat"),
    (Join-Path $relDir "Uninstall-DDCoop.bat"),
    (Join-Path $relDir "release_install.ps1"),
    (Join-Path $relDir "release_refresh.ps1"),
    (Join-Path $relDir "release_uninstall.ps1")
)
foreach ($req in $requiredFiles) {
    if (-not (Test-Path -LiteralPath $req)) {
        throw "Missing required release input: $req"
    }
}

$actualRfHash = (Get-FileHash -LiteralPath $rfZip -Algorithm SHA256).Hash.ToLower()
if ($actualRfHash -ne $PinnedRfZipSha256) {
    throw "REFramework.zip SHA-256 mismatch! Expected $PinnedRfZipSha256, got $actualRfHash"
}

$packageName = "dd-coop-v$Version-win"
$stageDir = Join-Path $OutDirPath $packageName
$zipName = "$packageName.zip"
$zipPath = Join-Path $OutDirPath $zipName
$shaPath = "$zipPath.sha256"

if (Test-Path -LiteralPath (Join-Path $stageDir "backups")) {
    throw "REFUSING TO PACKAGE: Existing backups folder detected at '$stageDir\backups'. Move your backups somewhere safe before repackaging."
}
if (Test-Path -LiteralPath $stageDir) {
    Remove-Item -LiteralPath $stageDir -Recurse -Force
}
if (Test-Path -LiteralPath $zipPath) {
    Remove-Item -LiteralPath $zipPath -Force
}
if (Test-Path -LiteralPath $shaPath) {
    Remove-Item -LiteralPath $shaPath -Force
}

$stageDirs = @(
    $stageDir,
    (Join-Path $stageDir "bin\dd1"),
    (Join-Path $stageDir "bin\dd2"),
    (Join-Path $stageDir "bin\tools"),
    (Join-Path $stageDir "scripts")
)
foreach ($d in $stageDirs) {
    New-Item -ItemType Directory -Force -Path $d | Out-Null
}

Copy-Item -LiteralPath (Join-Path $relDir "Install-DDCoop.bat") -Destination (Join-Path $stageDir "Install-DDCoop.bat") -Force
Copy-Item -LiteralPath (Join-Path $relDir "Refresh-Backup.bat") -Destination (Join-Path $stageDir "Refresh-Backup.bat") -Force
Copy-Item -LiteralPath (Join-Path $relDir "Uninstall-DDCoop.bat") -Destination (Join-Path $stageDir "Uninstall-DDCoop.bat") -Force
Copy-Item -LiteralPath $noticesFile -Destination (Join-Path $stageDir "THIRD_PARTY_NOTICES.txt") -Force

Copy-Item -LiteralPath $dd1Dll -Destination (Join-Path $stageDir "bin\dd1\dinput8.dll") -Force
Copy-Item -LiteralPath $dd2Dll -Destination (Join-Path $stageDir "bin\dd2\dd2_coop.dll") -Force
Copy-Item -LiteralPath $dd2UiLua -Destination (Join-Path $stageDir "bin\dd2\dd2_coop_ui.lua") -Force
Copy-Item -LiteralPath $dd2DiscLua -Destination (Join-Path $stageDir "bin\dd2\dd2_coop_discovery.lua") -Force
Copy-Item -LiteralPath $rfZip -Destination (Join-Path $stageDir "bin\dd2\REFramework.zip") -Force
Copy-Item -LiteralPath $saveGuardCli -Destination (Join-Path $stageDir "bin\tools\save_guard_cli.exe") -Force

Copy-Item -LiteralPath (Join-Path $relDir "release_install.ps1") -Destination (Join-Path $stageDir "scripts\release_install.ps1") -Force
Copy-Item -LiteralPath (Join-Path $relDir "release_refresh.ps1") -Destination (Join-Path $stageDir "scripts\release_refresh.ps1") -Force
Copy-Item -LiteralPath (Join-Path $relDir "release_uninstall.ps1") -Destination (Join-Path $stageDir "scripts\release_uninstall.ps1") -Force

$readmeText = @"
DD Co-op v$Version (Windows)
==============================

True 2-4 player Steam P2P co-op for:
  - Dragon's Dogma: Dark Arisen (DD1 / DDDA.exe)
  - Dragon's Dogma 2 (DD2 / DD2.exe)

No build tools or coding setup required. Keep this unzipped folder together so
your save backups and uninstall manifest stay intact.

1. INSTALL
----------
  1. Close DDDA.exe and DD2.exe completely.
  2. Double-click Install-DDCoop.bat.
  3. Choose DD1, DD2, or Both, and enter your Player Name and Main Pawn Name.
  4. The installer automatically finds your Steam game folder and Steam userdata
     save folder, creates and verifies an initial vanilla save backup under
     backups\initial_vanilla\, and installs the mod transactionally.

2. PLAYING IN CO-OP (STEAM P2P)
-------------------------------
  Dragon's Dogma: Dark Arisen (DD1):
    - Launch via Steam.
    - F9: Toggle co-op overlay
    - F6: Host friends-only Steam lobby
    - F7: Open Steam Overlay invite dialog
    - F8: Quick pawn callout voice line

  Dragon's Dogma 2 (DD2):
    - Launch via Steam.
    - Press Insert to open the REFramework menu -> "DD2 Co-op (Steam P2P)",
      or press F9 for the floating co-op panel.

  Joining Friends:
    - Accept a Steam invite in-game (1-click Join Invited Lobby button) or
      launch with Steam's +connect_lobby <lobbyId> argument.

3. AFTER SAVING IN-GAME (IMPORTANT!)
------------------------------------
  Before starting your next co-op session after playing/saving solo or co-op,
  close the game and double-click:
    Refresh-Backup.bat

  This updates your verified save backup so the save-safety gate allows co-op.

4. UNINSTALLING / RESTORING VANILLA SAVES
-----------------------------------------
  - Double-click Uninstall-DDCoop.bat to remove all mod files and restore any
    original dinput8.dll files.
  - To also restore your initial vanilla save backup, run in PowerShell:
      .\scripts\release_uninstall.ps1 -Game both -RestoreVanillaSaves

5. FAULT RECOVERY
-----------------
  If a crash leaves a dirty session marker (save protection lock):
    1. Close the game.
    2. Run Refresh-Backup.bat (or restore vanilla saves if needed).
    3. Re-verify backup and trigger recover_fault in the co-op UI.

See THIRD_PARTY_NOTICES.txt for MinHook (BSD-2-Clause) and REFramework (MIT).
"@
[System.IO.File]::WriteAllText((Join-Path $stageDir "README.txt"), ($readmeText.Replace("`r`n", "`n").Replace("`n", "`r`n")), $Utf8NoBom)

Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::CreateFromDirectory($stageDir, $zipPath, [System.IO.Compression.CompressionLevel]::Optimal, $true)

$zipSha256 = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash.ToLower()
[System.IO.File]::WriteAllText($shaPath, "$zipSha256  $zipName`n", $Utf8NoBom)

Write-Host "Created release archive : $zipPath" -ForegroundColor Green
Write-Host "Created SHA-256 file    : $shaPath ($zipSha256)" -ForegroundColor Green

if (-not $SkipRehearsal) {
    Write-Host ""
    Write-Host "=== Running End-to-End Release Archive Rehearsal ===" -ForegroundColor Cyan

    function Assert-True {
        param([bool]$Cond, [string]$Message)
        if (-not $Cond) { throw "REHEARSAL ASSERTION FAILED: $Message" }
    }

    function Get-FolderFileBytes {
        param([string]$RootDir)
        $map = @{}
        $files = Get-ChildItem -LiteralPath $RootDir -Recurse -File | Sort-Object FullName
        foreach ($f in $files) {
            $rel = $f.FullName.Substring($RootDir.Length).TrimStart('\', '/')
            $map[$rel] = [System.IO.File]::ReadAllBytes($f.FullName)
        }
        return $map
    }

    function Assert-BytesEqual {
        param([byte[]]$A, [byte[]]$B, [string]$Label)
        Assert-True ($A.Length -eq $B.Length) "$Label length mismatch ($($A.Length) != $($B.Length))"
        for ($i = 0; $i -lt $A.Length; $i++) {
            if ($A[$i] -ne $B[$i]) {
                throw "REHEARSAL ASSERTION FAILED: $Label byte mismatch at offset $i"
            }
        }
    }

    function Assert-FolderExactMatch {
        param([string]$RootDir, [hashtable]$ExpectedMap, [string]$Label)
        $actualMap = Get-FolderFileBytes -RootDir $RootDir
        Assert-True ($actualMap.Count -eq $ExpectedMap.Count) "$Label file count mismatch ($($actualMap.Count) != $($ExpectedMap.Count))"
        foreach ($k in $ExpectedMap.Keys) {
            Assert-True ($actualMap.ContainsKey($k)) "$Label missing expected file: $k"
            Assert-BytesEqual -A $actualMap[$k] -B $ExpectedMap[$k] -Label "$Label/$k"
        }
    }

    $tempRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("ddcoop_rel_rehearsal_" + [guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Force -Path $tempRoot | Out-Null

    try {
        $extractDir = Join-Path $tempRoot "unzipped"
        [System.IO.Compression.ZipFile]::ExtractToDirectory($zipPath, $extractDir)

        $relRoot = Join-Path $extractDir $packageName
        Assert-True (Test-Path -LiteralPath $relRoot) "Extracted release root missing: $relRoot"
        Assert-True (-not (Test-Path -LiteralPath (Join-Path $relRoot "backups"))) "Release archive MUST NOT contain backups/"
        $forbidden = @(Get-ChildItem -LiteralPath $relRoot -Recurse -File -ErrorAction SilentlyContinue | Where-Object {
            $_.Extension -eq ".log" -or $_.Extension -eq ".enabled" -or $_.Name -eq "game_pilot.py"
        })
        Assert-True ($forbidden.Count -eq 0) "Release archive contains forbidden dev/log files!"

        $dd1DummyDir = Join-Path $tempRoot "dd1_game"
        $dd2DummyDir = Join-Path $tempRoot "dd2_game"
        $dd1DummySave = Join-Path $tempRoot "dd1_save"
        $dd2DummySave = Join-Path $tempRoot "dd2_save"
        foreach ($d in @($dd1DummyDir, $dd2DummyDir, $dd1DummySave, $dd2DummySave)) {
            New-Item -ItemType Directory -Force -Path $d | Out-Null
        }

        [System.IO.File]::WriteAllBytes((Join-Path $dd1DummyDir "DDDA.exe"), [byte[]]@(0x4D, 0x5A, 0x01, 0x02))
        [System.IO.File]::WriteAllBytes((Join-Path $dd1DummyDir "dinput8.dll"), [byte[]]@(0x4D, 0x5A, 0xAA, 0xBB, 0xCC, 0xDD))
        [System.IO.File]::WriteAllBytes((Join-Path $dd2DummyDir "DD2.exe"), [byte[]]@(0x4D, 0x5A, 0x03, 0x04))
        [System.IO.File]::WriteAllBytes((Join-Path $dd2DummyDir "dinput8.dll"), [byte[]]@(0x4D, 0x5A, 0x11, 0x22, 0x33, 0x44))
        [System.IO.File]::WriteAllBytes((Join-Path $dd1DummySave "DDDA.sav"), [byte[]]@(1, 2, 3, 4, 5, 6, 7, 8))
        [System.IO.File]::WriteAllBytes((Join-Path $dd2DummySave "data000.bin"), [byte[]]@(9, 8, 7, 6, 5, 4, 3, 2))

        $dd1Baseline = Get-FolderFileBytes -RootDir $dd1DummyDir
        $dd2Baseline = Get-FolderFileBytes -RootDir $dd2DummyDir

        $relInstall = Join-Path $relRoot "scripts\release_install.ps1"
        $relRefresh = Join-Path $relRoot "scripts\release_refresh.ps1"
        $relUninstall = Join-Path $relRoot "scripts\release_uninstall.ps1"

        # 1. Install both DD1 and DD2 non-interactively
        & $relInstall -Game both -Dd1Dir $dd1DummyDir -Dd2Dir $dd2DummyDir -Dd1SaveDir $dd1DummySave -Dd2SaveDir $dd2DummySave -PlayerName "FriendHost" -PawnName "FriendPawn" -NonInteractive
        $dd1Manifest = Join-Path $relRoot "backups\deploy_manifests\dd1_deployed.json"
        $dd2Manifest = Join-Path $relRoot "backups\deploy_manifests\dd2_deployed.json"
        Assert-True (Test-Path -LiteralPath $dd1Manifest) "dd1_deployed.json missing after release_install"
        Assert-True (Test-Path -LiteralPath $dd2Manifest) "dd2_deployed.json missing after release_install"
        Assert-True (Test-Path -LiteralPath (Join-Path $dd1DummyDir "dd1_coop_config.json")) "dd1_coop_config.json missing"
        Assert-True (Test-Path -LiteralPath (Join-Path $dd2DummyDir "reframework\plugins\dd2_coop.dll")) "dd2_coop.dll missing"
        Assert-True (Test-Path -LiteralPath (Join-Path $dd2DummyDir "reframework\autorun\dd2_coop_ui.lua")) "dd2_coop_ui.lua missing"
        Assert-True (Test-Path -LiteralPath (Join-Path $dd2DummyDir "reframework\autorun\dd2_coop_discovery.lua")) "dd2_coop_discovery.lua missing"
        Assert-True (Test-Path -LiteralPath (Join-Path $dd2DummyDir "reframework\data\dd2_coop_config.json")) "dd2_coop_config.json missing"

        $dd1Cfg = Get-Content -LiteralPath (Join-Path $dd1DummyDir "dd1_coop_config.json") -Raw -Encoding UTF8 | ConvertFrom-Json
        $dd2Cfg = Get-Content -LiteralPath (Join-Path $dd2DummyDir "reframework\data\dd2_coop_config.json") -Raw -Encoding UTF8 | ConvertFrom-Json
        Assert-True ($dd1Cfg.playerName -eq "FriendHost" -and $dd1Cfg.pawnName -eq "FriendPawn") "Unexpected DD1 config player/pawn name"
        Assert-True ($dd2Cfg.playerName -eq "FriendHost" -and $dd2Cfg.pawnName -eq "FriendPawn") "Unexpected DD2 config player/pawn name"

        # 2. Mutate dummy saves & refresh backups
        [System.IO.File]::WriteAllBytes((Join-Path $dd1DummySave "DDDA.sav"), [byte[]]@(10, 20, 30, 40, 50, 60, 70, 80))
        [System.IO.File]::WriteAllBytes((Join-Path $dd2DummySave "data000.bin"), [byte[]]@(90, 80, 70, 60, 50, 40, 30, 20))
        & $relRefresh -Game both

        $dd1CfgAfter = Get-Content -LiteralPath (Join-Path $dd1DummyDir "dd1_coop_config.json") -Raw -Encoding UTF8 | ConvertFrom-Json
        $dd2CfgAfter = Get-Content -LiteralPath (Join-Path $dd2DummyDir "reframework\data\dd2_coop_config.json") -Raw -Encoding UTF8 | ConvertFrom-Json
        Assert-True ($dd1CfgAfter.backupManifestPath -match "refreshed_dd1_") "DD1 backupManifestPath did not update on refresh"
        Assert-True ($dd2CfgAfter.backupManifestPath -match "refreshed_dd2_") "DD2 backupManifestPath did not update on refresh"

        # 3. Uninstall both DD1 and DD2 and verify byte-identical restoration + manifest cleanup
        & $relUninstall -Game both
        Assert-True (-not (Test-Path -LiteralPath $dd1Manifest)) "dd1_deployed.json still exists after release_uninstall"
        Assert-True (-not (Test-Path -LiteralPath $dd2Manifest)) "dd2_deployed.json still exists after release_uninstall"
        $leftoverBaks = Get-ChildItem -LiteralPath (Join-Path $relRoot "backups\deploy_manifests") -Filter "*.bak" -ErrorAction SilentlyContinue
        Assert-True ($null -eq $leftoverBaks -or $leftoverBaks.Count -eq 0) "Leftover .bak files after release_uninstall"

        Assert-FolderExactMatch -RootDir $dd1DummyDir -ExpectedMap $dd1Baseline -Label "DD1 after release_uninstall"
        Assert-FolderExactMatch -RootDir $dd2DummyDir -ExpectedMap $dd2Baseline -Label "DD2 after release_uninstall"

        Write-Host "Release archive rehearsal PASSED (DD1 & DD2 install -> mutate -> refresh -> uninstall verified byte-identically)!" -ForegroundColor Green
    }
    finally {
        if (Test-Path -LiteralPath $tempRoot) {
            Remove-Item -LiteralPath $tempRoot -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}
