param(
    [ValidateSet("", "dd1", "dd2", "both")]
    [string]$Game = "",
    [string]$PlayerName = "",
    [string]$PawnName = "",
    [string]$Dd1Dir = "",
    [string]$Dd2Dir = "",
    [string]$Dd1SaveDir = "",
    [string]$Dd2SaveDir = "",
    [string]$BackupRoot = "",
    [string]$ManifestDir = "",
    [switch]$NonInteractive,
    [switch]$WhatIf
)

$ErrorActionPreference = "Stop"
$ReleaseRoot = Split-Path -Parent $PSScriptRoot
$PinnedRfZipSha256 = "1749cc2d172c4a8eb596b15c9f8d45f591eb6a1ae0c4c5feb4a521b2a40aa312"
$Utf8NoBom = [System.Text.UTF8Encoding]::new($false)

if ([string]::IsNullOrWhiteSpace($BackupRoot)) {
    $BackupRoot = Join-Path $ReleaseRoot "backups\initial_vanilla"
}
if ([string]::IsNullOrWhiteSpace($ManifestDir)) {
    $ManifestDir = Join-Path $ReleaseRoot "backups\deploy_manifests"
}

$SaveGuardCli = Join-Path $ReleaseRoot "bin\tools\save_guard_cli.exe"
if (-not (Test-Path -LiteralPath $SaveGuardCli)) {
    throw "Missing required tool: $SaveGuardCli"
}

if (-not $NonInteractive -and [string]::IsNullOrWhiteSpace($Game)) {
    Write-Host ""
    Write-Host "=== DD Co-op Installer ===" -ForegroundColor Cyan
    Write-Host "  [1] Dragon's Dogma: Dark Arisen (DD1)"
    Write-Host "  [2] Dragon's Dogma 2 (DD2)"
    Write-Host "  [3] Both DD1 and DD2"
    while ([string]::IsNullOrWhiteSpace($Game)) {
        $choice = (Read-Host "Select game to install (1/2/3)").Trim().ToLower()
        switch ($choice) {
            "1"    { $Game = "dd1" }
            "dd1"  { $Game = "dd1" }
            "2"    { $Game = "dd2" }
            "dd2"  { $Game = "dd2" }
            "3"    { $Game = "both" }
            "both" { $Game = "both" }
            default { Write-Host "Please enter 1, 2, or 3." -ForegroundColor Yellow }
        }
    }
    if ([string]::IsNullOrWhiteSpace($PlayerName)) {
        $inputPlayer = (Read-Host "Enter your Player Name [Arisen]").Trim()
        $PlayerName = if ([string]::IsNullOrWhiteSpace($inputPlayer)) { "Arisen" } else { $inputPlayer }
    }
    if ([string]::IsNullOrWhiteSpace($PawnName)) {
        $inputPawn = (Read-Host "Enter your Main Pawn Name [MainPawn]").Trim()
        $PawnName = if ([string]::IsNullOrWhiteSpace($inputPawn)) { "MainPawn" } else { $inputPawn }
    }
}

if ([string]::IsNullOrWhiteSpace($Game)) { $Game = "both" }
if ([string]::IsNullOrWhiteSpace($PlayerName)) { $PlayerName = "Arisen" }
if ([string]::IsNullOrWhiteSpace($PawnName)) { $PawnName = "MainPawn" }

function Assert-GameNotRunning {
    param([string]$ProcessName)
    $proc = Get-Process -Name $ProcessName -ErrorAction SilentlyContinue
    if ($null -ne $proc) {
        throw "REFUSING INSTALL: $ProcessName.exe is currently running (PID $($proc.Id)). Close it first."
    }
}

function Get-SteamRootPaths {
    $candidates = New-Object System.Collections.Generic.List[string]
    foreach ($reg in @(
        @{ Path = "HKCU:\Software\Valve\Steam"; Name = "SteamPath" },
        @{ Path = "HKLM:\SOFTWARE\WOW6432Node\Valve\Steam"; Name = "InstallPath" },
        @{ Path = "HKLM:\SOFTWARE\Valve\Steam"; Name = "InstallPath" }
    )) {
        try {
            $val = (Get-ItemProperty -Path $reg.Path -Name $reg.Name -ErrorAction SilentlyContinue).($reg.Name)
            if (-not [string]::IsNullOrWhiteSpace($val)) {
                $norm = $val.Replace('/', '\').TrimEnd('\')
                if ((Test-Path -LiteralPath $norm) -and (-not $candidates.Contains($norm))) {
                    $candidates.Add($norm)
                }
            }
        } catch {
            # Ignore inaccessible registry keys
        }
    }
    foreach ($fallback in @("C:\Program Files (x86)\Steam", "C:\Program Files\Steam")) {
        if ((Test-Path -LiteralPath $fallback) -and (-not $candidates.Contains($fallback))) {
            $candidates.Add($fallback)
        }
    }
    try {
        $drives = Get-PSDrive -PSProvider FileSystem -ErrorAction SilentlyContinue
        foreach ($drv in $drives) {
            if ([string]::IsNullOrWhiteSpace($drv.Root)) { continue }
            foreach ($sub in @("Steam", "Program Files (x86)\Steam", "Program Files\Steam", "Games\Steam")) {
                $cand = Join-Path $drv.Root $sub
                if ((Test-Path -LiteralPath $cand) -and (-not $candidates.Contains($cand))) {
                    $candidates.Add($cand)
                }
            }
        }
    } catch {
        # Ignore inaccessible drives
    }
    return $candidates
}

function Get-SteamLibraryRoots {
    $libs = New-Object System.Collections.Generic.List[string]
    foreach ($steamRoot in (Get-SteamRootPaths)) {
        if (-not $libs.Contains($steamRoot)) {
            $libs.Add($steamRoot)
        }
        $vdf = Join-Path $steamRoot "steamapps\libraryfolders.vdf"
        if (Test-Path -LiteralPath $vdf) {
            try {
                $lines = Get-Content -Path $vdf -Encoding UTF8 -ErrorAction SilentlyContinue
                foreach ($line in $lines) {
                    if ($line -match '"path"\s+"([^"]+)"') {
                        $libPath = $Matches[1].Replace('\\', '\').TrimEnd('\')
                        if ((Test-Path -LiteralPath $libPath) -and (-not $libs.Contains($libPath))) {
                            $libs.Add($libPath)
                        }
                    }
                }
            } catch {
                # Ignore malformed VDF
            }
        }
    }
    try {
        $drives = Get-PSDrive -PSProvider FileSystem -ErrorAction SilentlyContinue
        foreach ($drv in $drives) {
            if ([string]::IsNullOrWhiteSpace($drv.Root)) { continue }
            foreach ($sub in @("SteamLibrary", "Games\SteamLibrary")) {
                $cand = Join-Path $drv.Root $sub
                if ((Test-Path -LiteralPath $cand) -and (-not $libs.Contains($cand))) {
                    $libs.Add($cand)
                }
            }
        }
    } catch {
        # Ignore inaccessible drives
    }
    return $libs
}

function Find-GameInstallDir {
    param([string]$SubFolder, [string]$ExeName, [string]$GameLabel)
    foreach ($lib in (Get-SteamLibraryRoots)) {
        $candidate = Join-Path $lib "steamapps\common\$SubFolder"
        if ((Test-Path -LiteralPath $candidate) -and (Test-Path -LiteralPath (Join-Path $candidate $ExeName))) {
            return $candidate
        }
    }
    if (-not $NonInteractive) {
        $entered = (Read-Host "Could not auto-discover $GameLabel ($ExeName). Enter install folder path").Trim().Trim('"')
        if (-not [string]::IsNullOrWhiteSpace($entered) -and (Test-Path -LiteralPath (Join-Path $entered $ExeName))) {
            return $entered
        }
    }
    throw "Could not auto-discover $GameLabel ($ExeName). Pass the install directory explicitly."
}

function Find-SteamSaveDir {
    param([string]$AppId, [string]$GameLabel)
    $found = New-Object System.Collections.Generic.List[object]
    $seenPaths = New-Object System.Collections.Generic.HashSet[string]([System.StringComparer]::OrdinalIgnoreCase)

    foreach ($steamRoot in (Get-SteamRootPaths)) {
        $userdata = Join-Path $steamRoot "userdata"
        if (-not (Test-Path -LiteralPath $userdata)) { continue }
        $accountDirs = Get-ChildItem -Path $userdata -Directory -ErrorAction SilentlyContinue
        foreach ($acct in $accountDirs) {
            if ($acct.Name -eq "0") { continue }
            $appDir = Join-Path $acct.FullName $AppId
            if (Test-Path -LiteralPath $appDir) {
                $hasFile = Get-ChildItem -Path $appDir -Recurse -File -ErrorAction SilentlyContinue | Select-Object -First 1
                if ($null -ne $hasFile -and $seenPaths.Add($appDir)) {
                    $found.Add([pscustomobject]@{
                        AccountId = $acct.Name
                        Path      = $appDir
                    })
                }
            }
        }
    }

    if ($found.Count -eq 1) {
        return $found[0].Path
    }
    if ($found.Count -gt 1) {
        if (-not $NonInteractive) {
            Write-Host ""
            Write-Host "Multiple Steam accounts have $GameLabel saves:" -ForegroundColor Cyan
            for ($i = 0; $i -lt $found.Count; $i++) {
                Write-Host "  [$($i + 1)] Steam Account $($found[$i].AccountId): $($found[$i].Path)"
            }
            while ($true) {
                $rawIdx = (Read-Host "Choose Steam account number (1-$($found.Count))").Trim()
                $parsedIdx = 0
                if ([int]::TryParse($rawIdx, [ref]$parsedIdx) -and $parsedIdx -ge 1 -and $parsedIdx -le $found.Count) {
                    return $found[$parsedIdx - 1].Path
                }
                Write-Host "Invalid choice. Enter a number between 1 and $($found.Count)." -ForegroundColor Yellow
            }
        }
        $paths = ($found | ForEach-Object { $_.Path }) -join ", "
        throw "Multiple Steam userdata save directories found for $GameLabel ($AppId): $paths. Pass -Dd1SaveDir / -Dd2SaveDir explicitly."
    }
    if (-not $NonInteractive) {
        $entered = (Read-Host "Could not auto-discover $GameLabel save folder (AppID $AppId). Enter save folder path").Trim().Trim('"')
        if (-not [string]::IsNullOrWhiteSpace($entered) -and (Test-Path -LiteralPath $entered)) {
            return $entered
        }
    }
    throw "Could not auto-discover Steam userdata save directory for $GameLabel ($AppId). Launch the game once or pass -Dd1SaveDir / -Dd2SaveDir explicitly."
}

function Ensure-BackupAndVerifyLive {
    param([string]$GameTag, [string]$SaveSourceDir, [string]$BackupDir)
    if (-not (Test-Path -LiteralPath $SaveSourceDir)) {
        throw "REFUSING INSTALL: Live $GameTag save directory not found at $SaveSourceDir!"
    }

    $manifest = Join-Path $BackupDir "manifest.json"
    if (-not (Test-Path -LiteralPath $manifest)) {
        if ($WhatIf) {
            Write-Host "[WhatIf] Would create initial vanilla $GameTag backup: $SaveSourceDir -> $BackupDir" -ForegroundColor Yellow
            return $manifest
        }
        Write-Host "Creating initial vanilla $GameTag backup at $BackupDir..." -ForegroundColor Cyan
        & $SaveGuardCli backup --game $GameTag --source $SaveSourceDir --dest $BackupDir | Out-Host
        if ($LASTEXITCODE -ne 0) {
            throw "REFUSING INSTALL: save_guard_cli backup failed for $GameTag!"
        }
    }

    if ($WhatIf) {
        Write-Host "[WhatIf] Would verify $GameTag backup at $BackupDir (--strict)" -ForegroundColor Yellow
        return $manifest
    }

    Write-Host "Verifying $GameTag backup at $BackupDir (--strict)..."
    & $SaveGuardCli verify --game $GameTag --strict --source $BackupDir --manifest $manifest | Out-Host
    if ($LASTEXITCODE -ne 0) {
        throw "REFUSING INSTALL: Backup integrity check failed for $GameTag!"
    }

    $activeManifest = $manifest
    Write-Host "Checking live $GameTag saves at $SaveSourceDir against initial backup..."
    & $SaveGuardCli verify --game $GameTag --strict --source $SaveSourceDir --manifest $manifest | Out-Host
    if ($LASTEXITCODE -ne 0) {
        $stamp = (Get-Date).ToUniversalTime().ToString("yyyyMMddTHHmmssZ")
        $freshDir = Join-Path (Split-Path -Parent $BackupRoot) "pre_deploy_${GameTag}_$stamp"
        $freshManifest = Join-Path $freshDir "manifest.json"
        Write-Host "Live $GameTag saves differ from initial backup; creating fresh verified backup at $freshDir..." -ForegroundColor Yellow
        & $SaveGuardCli backup --game $GameTag --source $SaveSourceDir --dest $freshDir | Out-Host
        if ($LASTEXITCODE -ne 0) {
            throw "REFUSING INSTALL: Failed to create fresh pre-deploy backup for $GameTag!"
        }
        & $SaveGuardCli verify --game $GameTag --strict --source $SaveSourceDir --manifest $freshManifest | Out-Host
        if ($LASTEXITCODE -ne 0) {
            throw "REFUSING INSTALL: Fresh pre-deploy backup did not verify against live $GameTag saves!"
        }
        $activeManifest = $freshManifest
    }

    Write-Host "$GameTag backup gate PASSED (manifest: $activeManifest)." -ForegroundColor Green
    return $activeManifest
}

function ConvertTo-FlatJsonString {
    param([string]$Value)
    $sb = New-Object System.Text.StringBuilder
    $null = $sb.Append('"')
    foreach ($ch in $Value.ToCharArray()) {
        $code = [int]$ch
        switch ($ch) {
            '"'  { $null = $sb.Append('\"') }
            '\'  { $null = $sb.Append('\\') }
            "`b" { $null = $sb.Append('\b') }
            "`f" { $null = $sb.Append('\f') }
            "`n" { $null = $sb.Append('\n') }
            "`r" { $null = $sb.Append('\r') }
            "`t" { $null = $sb.Append('\t') }
            default {
                if ($code -lt 0x20) {
                    $null = $sb.AppendFormat("\u{0:x4}", $code)
                } else {
                    $null = $sb.Append($ch)
                }
            }
        }
    }
    $null = $sb.Append('"')
    return $sb.ToString()
}

function Write-CoopConfigJson {
    param(
        [string]$Path,
        [string]$BackupManifestPath,
        [string]$LiveSaveDir,
        [string]$UserPlayerName,
        [string]$UserPawnName
    )
    $lines = @(
        "{",
        "  ""backupManifestPath"": $(ConvertTo-FlatJsonString $BackupManifestPath),",
        "  ""liveSaveDir"": $(ConvertTo-FlatJsonString $LiveSaveDir),",
        "  ""playerName"": $(ConvertTo-FlatJsonString $UserPlayerName),",
        "  ""pawnName"": $(ConvertTo-FlatJsonString $UserPawnName),",
        "  ""hostSpeaksIn3P"": false,",
        "  ""audioVoiceEnabled"": true",
        "}"
    )
    $json = ($lines -join "`n") + "`n"
    [System.IO.File]::WriteAllText($Path, $json, $Utf8NoBom)
}

function Write-ManifestJson {
    param([string]$Path, [hashtable]$Obj)
    $tmp = "$Path.tmp"
    $json = ($Obj | ConvertTo-Json -Depth 6) + "`n"
    [System.IO.File]::WriteAllText($tmp, $json, $Utf8NoBom)
    Move-Item -LiteralPath $tmp -Destination $Path -Force
}

function Invoke-TransactionalDeploy {
    param(
        [string]$GameTag,
        [string]$ManifestPath,
        [array]$Operations
    )
    if (Test-Path -LiteralPath $ManifestPath) {
        throw "REFUSING INSTALL: Active deploy manifest already exists at $ManifestPath. Run Uninstall-DDCoop.bat (release_uninstall.ps1 -Game $GameTag) first!"
    }
    New-Item -ItemType Directory -Force -Path $ManifestDir | Out-Null
    $records = New-Object System.Collections.Generic.List[object]
    $stamp = (Get-Date).ToUniversalTime().ToString("yyyyMMddTHHmmssZ")

    $manifest = @{
        game       = $GameTag
        state      = "pending"
        deployedAt = (Get-Date).ToString("o")
        files      = @()
    }
    Write-ManifestJson -Path $ManifestPath -Obj $manifest

    try {
        foreach ($op in $Operations) {
            $dst = $op.target
            $rec = @{
                path        = $dst
                sha256      = ""
                origBackup  = $null
                origSha256  = $null
                hadOriginal = $false
            }
            if (Test-Path -LiteralPath $dst) {
                $origHash = (Get-FileHash -LiteralPath $dst -Algorithm SHA256).Hash.ToLower()
                $backupFile = Join-Path $ManifestDir "${GameTag}_orig_${stamp}_$([System.IO.Path]::GetFileName($dst)).bak"
                Copy-Item -LiteralPath $dst -Destination $backupFile -Force
                $verifyOrig = (Get-FileHash -LiteralPath $backupFile -Algorithm SHA256).Hash.ToLower()
                if ($verifyOrig -ne $origHash) {
                    throw "Backup hash mismatch for existing file $dst"
                }
                $rec.origBackup = $backupFile
                $rec.origSha256 = $origHash
                $rec.hadOriginal = $true
            }
            $records.Add($rec)
            $manifest.files = $records.ToArray()
            Write-ManifestJson -Path $ManifestPath -Obj $manifest

            $parent = Split-Path -Parent $dst
            if (-not (Test-Path -LiteralPath $parent)) {
                New-Item -ItemType Directory -Force -Path $parent | Out-Null
            }
            & $op.copyAction $dst
            $deployedHash = (Get-FileHash -LiteralPath $dst -Algorithm SHA256).Hash.ToLower()
            $rec.sha256 = $deployedHash
            $manifest.files = $records.ToArray()
            Write-ManifestJson -Path $ManifestPath -Obj $manifest
        }

        $manifest.state = "complete"
        Write-ManifestJson -Path $ManifestPath -Obj $manifest
        Write-Host "Deployed $GameTag transactionally (manifest: $ManifestPath)" -ForegroundColor Green
    } catch {
        Write-Host "INSTALL FAILED for $GameTag - rolling back changes: $_" -ForegroundColor Red
        $rollbackErrors = 0
        for ($i = $records.Count - 1; $i -ge 0; $i--) {
            $rec = $records[$i]
            try {
                if ($rec.hadOriginal -and $rec.origBackup -and (Test-Path -LiteralPath $rec.origBackup)) {
                    Copy-Item -LiteralPath $rec.origBackup -Destination $rec.path -Force
                    $restoredHash = (Get-FileHash -LiteralPath $rec.path -Algorithm SHA256).Hash.ToLower()
                    if ($rec.origSha256 -and $restoredHash -ne $rec.origSha256.ToLower()) {
                        throw "Restored hash mismatch for $($rec.path)"
                    }
                    Remove-Item -LiteralPath $rec.origBackup -Force -ErrorAction SilentlyContinue
                } elseif (-not $rec.hadOriginal -and (Test-Path -LiteralPath $rec.path)) {
                    Remove-Item -LiteralPath $rec.path -Force
                }
            } catch {
                $rollbackErrors++
                Write-Host "Rollback FAILED for $($rec.path): $_" -ForegroundColor Red
            }
        }
        if ($rollbackErrors -eq 0) {
            Remove-Item -LiteralPath $ManifestPath -Force -ErrorAction SilentlyContinue
        } else {
            $manifest.state = "rollback_failed"
            Write-ManifestJson -Path $ManifestPath -Obj $manifest
            Write-Host "KEEPING manifest $ManifestPath because $rollbackErrors rollback step(s) failed!" -ForegroundColor Red
        }
        throw
    }
}

$needDd1 = ($Game -eq "dd1" -or $Game -eq "both")
$needDd2 = ($Game -eq "dd2" -or $Game -eq "both")

if ($needDd1) {
    Assert-GameNotRunning -ProcessName "DDDA"
    if ([string]::IsNullOrWhiteSpace($Dd1Dir)) {
        $Dd1Dir = Find-GameInstallDir -SubFolder "DDDA" -ExeName "DDDA.exe" -GameLabel "DD1 (Dark Arisen)"
    } elseif (-not (Test-Path -LiteralPath (Join-Path $Dd1Dir "DDDA.exe"))) {
        throw "DDDA.exe not found in -Dd1Dir '$Dd1Dir'"
    }
    if ([string]::IsNullOrWhiteSpace($Dd1SaveDir)) {
        $Dd1SaveDir = Find-SteamSaveDir -AppId "367500" -GameLabel "DD1"
    }
    Write-Host "Resolved DD1 install : $Dd1Dir" -ForegroundColor Cyan
    Write-Host "Resolved DD1 saves   : $Dd1SaveDir" -ForegroundColor Cyan
}

if ($needDd2) {
    Assert-GameNotRunning -ProcessName "DD2"
    if ([string]::IsNullOrWhiteSpace($Dd2Dir)) {
        $Dd2Dir = Find-GameInstallDir -SubFolder "Dragons Dogma 2" -ExeName "DD2.exe" -GameLabel "DD2 (Dragon's Dogma 2)"
    } elseif (-not (Test-Path -LiteralPath (Join-Path $Dd2Dir "DD2.exe"))) {
        throw "DD2.exe not found in -Dd2Dir '$Dd2Dir'"
    }
    if ([string]::IsNullOrWhiteSpace($Dd2SaveDir)) {
        $Dd2SaveDir = Find-SteamSaveDir -AppId "2054970" -GameLabel "DD2"
    }
    Write-Host "Resolved DD2 install : $Dd2Dir" -ForegroundColor Cyan
    Write-Host "Resolved DD2 saves   : $Dd2SaveDir" -ForegroundColor Cyan
}

if ($needDd1) {
    $dd1VerifiedManifest = Ensure-BackupAndVerifyLive -GameTag "dd1" -SaveSourceDir $Dd1SaveDir -BackupDir (Join-Path $BackupRoot "dd1_367500")
    $srcDll = Join-Path $ReleaseRoot "bin\dd1\dinput8.dll"
    if (-not (Test-Path -LiteralPath $srcDll)) { throw "Missing $srcDll" }

    $dstDll = Join-Path $Dd1Dir "dinput8.dll"
    $dstConfig = Join-Path $Dd1Dir "dd1_coop_config.json"
    $manifestPath = Join-Path $ManifestDir "dd1_deployed.json"

    if ($WhatIf) {
        if (Test-Path -LiteralPath $manifestPath) { Write-Host "[WhatIf] Would refuse: existing manifest at $manifestPath" -ForegroundColor Yellow }
        Write-Host "[WhatIf] Would copy $srcDll -> $dstDll"
        Write-Host "[WhatIf] Would write UTF-8 (no BOM) config $dstConfig (manifest: $dd1VerifiedManifest)"
        Write-Host "[WhatIf] Would write transactional manifest $manifestPath"
    } else {
        $ops = @(
            @{ target = $dstDll; copyAction = { param($d) Copy-Item -LiteralPath $srcDll -Destination $d -Force } },
            @{ target = $dstConfig; copyAction = { param($d) Write-CoopConfigJson -Path $d -BackupManifestPath $dd1VerifiedManifest -LiveSaveDir $Dd1SaveDir -UserPlayerName $PlayerName -UserPawnName $PawnName } }
        )
        Invoke-TransactionalDeploy -GameTag "dd1" -ManifestPath $manifestPath -Operations $ops
    }
}

if ($needDd2) {
    $srcPlugin = Join-Path $ReleaseRoot "bin\dd2\dd2_coop.dll"
    $srcLua = Join-Path $ReleaseRoot "bin\dd2\dd2_coop_discovery.lua"
    $srcUiLua = Join-Path $ReleaseRoot "bin\dd2\dd2_coop_ui.lua"
    $rfZip = Join-Path $ReleaseRoot "bin\dd2\REFramework.zip"
    foreach ($req in @($srcPlugin, $srcLua, $srcUiLua, $rfZip)) {
        if (-not (Test-Path -LiteralPath $req)) { throw "Missing required file: $req" }
    }

    $actualRfHash = (Get-FileHash -LiteralPath $rfZip -Algorithm SHA256).Hash.ToLower()
    if ($actualRfHash -ne $PinnedRfZipSha256) {
        throw "REFUSING INSTALL: REFramework.zip SHA-256 mismatch! Expected $PinnedRfZipSha256, got $actualRfHash"
    }

    $dd2VerifiedManifest = Ensure-BackupAndVerifyLive -GameTag "dd2" -SaveSourceDir $Dd2SaveDir -BackupDir (Join-Path $BackupRoot "dd2_2054970")

    $dstDinput = Join-Path $Dd2Dir "dinput8.dll"
    $dstPlugin = Join-Path $Dd2Dir "reframework\plugins\dd2_coop.dll"
    $dstLua = Join-Path $Dd2Dir "reframework\autorun\dd2_coop_discovery.lua"
    $dstUiLua = Join-Path $Dd2Dir "reframework\autorun\dd2_coop_ui.lua"
    $dstConfig = Join-Path $Dd2Dir "reframework\data\dd2_coop_config.json"
    $manifestPath = Join-Path $ManifestDir "dd2_deployed.json"

    if ($WhatIf) {
        if (Test-Path -LiteralPath $manifestPath) { Write-Host "[WhatIf] Would refuse: existing manifest at $manifestPath" -ForegroundColor Yellow }
        Write-Host "[WhatIf] Verified REFramework.zip SHA-256: $actualRfHash"
        Write-Host "[WhatIf] Would extract dinput8.dll from $rfZip -> $dstDinput"
        Write-Host "[WhatIf] Would copy $srcPlugin -> $dstPlugin"
        Write-Host "[WhatIf] Would copy $srcLua -> $dstLua"
        Write-Host "[WhatIf] Would copy $srcUiLua -> $dstUiLua"
        Write-Host "[WhatIf] Would write UTF-8 (no BOM) config $dstConfig (manifest: $dd2VerifiedManifest)"
        Write-Host "[WhatIf] Would write transactional manifest $manifestPath"
    } else {
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $ops = @(
            @{ target = $dstDinput; copyAction = {
                param($d)
                $zip = [System.IO.Compression.ZipFile]::OpenRead($rfZip)
                try {
                    $entry = $zip.GetEntry("dinput8.dll")
                    if ($null -eq $entry) { throw "REFramework.zip missing dinput8.dll" }
                    [System.IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $d, $true)
                } finally {
                    $zip.Dispose()
                }
            } },
            @{ target = $dstPlugin; copyAction = { param($d) Copy-Item -LiteralPath $srcPlugin -Destination $d -Force } },
            @{ target = $dstLua; copyAction = { param($d) Copy-Item -LiteralPath $srcLua -Destination $d -Force } },
            @{ target = $dstUiLua; copyAction = { param($d) Copy-Item -LiteralPath $srcUiLua -Destination $d -Force } },
            @{ target = $dstConfig; copyAction = { param($d) Write-CoopConfigJson -Path $d -BackupManifestPath $dd2VerifiedManifest -LiveSaveDir $Dd2SaveDir -UserPlayerName $PlayerName -UserPawnName $PawnName } }
        )
        Invoke-TransactionalDeploy -GameTag "dd2" -ManifestPath $manifestPath -Operations $ops
    }
}

Write-Host ""
Write-Host "=== DD Co-op Install Summary ===" -ForegroundColor Green
if ($needDd1) {
    Write-Host "DD1 (Dark Arisen):" -ForegroundColor Cyan
    Write-Host "  - Launch DDDA via Steam."
    Write-Host "  - Press F9 to toggle the overlay (F6 host lobby, F7 invite friends, F8 pawn callout)."
}
if ($needDd2) {
    Write-Host "DD2 (Dragon's Dogma 2):" -ForegroundColor Cyan
    Write-Host "  - Launch DD2 via Steam."
    Write-Host "  - Open REFramework menu (Insert) -> 'DD2 Co-op (Steam P2P)' or press F9 for the floating panel."
}
Write-Host "Important:" -ForegroundColor Cyan
Write-Host "  - After saving in-game, run Refresh-Backup.bat before your next co-op session."
Write-Host "  - To uninstall cleanly later, run Uninstall-DDCoop.bat."
