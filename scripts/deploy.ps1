param(
    [ValidateSet("dd1", "dd2", "both")]
    [string]$Game = "both",
    [string]$Dd1Dir = "M:\SteamLibrary\steamapps\common\DDDA",
    [string]$Dd2Dir = "L:\SteamLibrary\steamapps\common\Dragons Dogma 2",
    [string]$Dd1SaveDir = "",
    [string]$Dd2SaveDir = "",
    [string]$BackupRoot = "",
    [string]$ManifestDir = "",
    [string]$PlayerName = "Arisen",
    [string]$PawnName = "MainPawn",
    [switch]$WhatIf
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$PinnedRfZipSha256 = "1749cc2d172c4a8eb596b15c9f8d45f591eb6a1ae0c4c5feb4a521b2a40aa312"

if ([string]::IsNullOrWhiteSpace($BackupRoot)) {
    $BackupRoot = Join-Path $RepoRoot "backups\initial_vanilla"
}
if ([string]::IsNullOrWhiteSpace($ManifestDir)) {
    $ManifestDir = Join-Path $RepoRoot "backups\deploy_manifests"
}

$saveGuardCli = Join-Path $RepoRoot "build\x64\save_guard_cli.exe"
if (-not (Test-Path $saveGuardCli)) {
    $saveGuardCli = Join-Path $RepoRoot "build\x86\save_guard_cli.exe"
}
if (-not (Test-Path $saveGuardCli)) {
    throw "save_guard_cli.exe not found. Run scripts\build.ps1 first."
}

function Assert-GameNotRunning {
    param([string]$ProcessName)
    $proc = Get-Process -Name $ProcessName -ErrorAction SilentlyContinue
    if ($null -ne $proc) {
        throw "REFUSING DEPLOY: $ProcessName.exe is currently running (PID $($proc.Id)). Close it first."
    }
}

function Resolve-SteamSaveDir {
    param([string]$AppId, [string]$GameLabel)
    $steamRoots = New-Object System.Collections.Generic.List[string]
    $seenRoots = New-Object System.Collections.Generic.HashSet[string]([System.StringComparer]::OrdinalIgnoreCase)
    try {
        $regVal = (Get-ItemProperty -Path "HKCU:\Software\Valve\Steam" -Name "SteamPath" -ErrorAction SilentlyContinue).SteamPath
        if (-not [string]::IsNullOrWhiteSpace($regVal)) {
            $norm = $regVal.Replace('/', '\').TrimEnd('\')
            if ((Test-Path $norm) -and $seenRoots.Add($norm)) {
                $steamRoots.Add($norm)
            }
        }
    } catch {
        # Ignore inaccessible registry key
    }
    foreach ($fallback in @("C:\Program Files (x86)\Steam", "C:\Program Files\Steam")) {
        if ((Test-Path $fallback) -and $seenRoots.Add($fallback)) {
            $steamRoots.Add($fallback)
        }
    }

    $found = New-Object System.Collections.Generic.List[string]
    $seenFound = New-Object System.Collections.Generic.HashSet[string]([System.StringComparer]::OrdinalIgnoreCase)
    foreach ($steamRoot in $steamRoots) {
        $userdata = Join-Path $steamRoot "userdata"
        if (-not (Test-Path $userdata)) { continue }
        $acctDirs = Get-ChildItem -Path $userdata -Directory -ErrorAction SilentlyContinue
        foreach ($acct in $acctDirs) {
            if ($acct.Name -eq "0") { continue }
            $appDir = Join-Path $acct.FullName $AppId
            if (Test-Path $appDir) {
                $hasFiles = Get-ChildItem -Path $appDir -Recurse -File -ErrorAction SilentlyContinue | Select-Object -First 1
                if ($null -ne $hasFiles -and $seenFound.Add($appDir)) {
                    $found.Add($appDir)
                }
            }
        }
    }
    if ($found.Count -eq 1) {
        return $found[0]
    }
    if ($found.Count -gt 1) {
        throw "REFUSING DEPLOY: Multiple Steam userdata save directories found for $GameLabel ($AppId): $($found -join ', '). Pass -Dd1SaveDir / -Dd2SaveDir explicitly."
    }
    throw "REFUSING DEPLOY: Could not auto-discover Steam userdata save directory for $GameLabel ($AppId). Pass -Dd1SaveDir / -Dd2SaveDir explicitly."
}

function Assert-VerifiedBackupMatchesLive {
    param([string]$GameTag, [string]$SaveSourceDir, [string]$BackupDir)
    $manifest = Join-Path $BackupDir "manifest.json"
    if (-not (Test-Path $manifest)) {
        throw "REFUSING DEPLOY: No verified backup manifest found at $manifest. Run save_guard_cli backup first!"
    }
    Write-Host "Verifying $GameTag backup at $BackupDir (--game $GameTag --strict)..."
    & $saveGuardCli verify --game $GameTag --strict --source $BackupDir --manifest $manifest | Out-Host
    if ($LASTEXITCODE -ne 0) {
        throw "REFUSING DEPLOY: Backup integrity check failed for $GameTag!"
    }
    if (-not (Test-Path $SaveSourceDir)) {
        throw "REFUSING DEPLOY: Live $GameTag save directory not found at $SaveSourceDir!"
    }
    $activeManifest = $manifest
    Write-Host "Checking live $GameTag saves at $SaveSourceDir against backup..."
    & $saveGuardCli verify --game $GameTag --strict --source $SaveSourceDir --manifest $manifest | Out-Host
    if ($LASTEXITCODE -ne 0) {
        $stamp = (Get-Date).ToUniversalTime().ToString("yyyyMMddTHHmmssZ")
        $freshDir = Join-Path (Split-Path -Parent $BackupRoot) "pre_deploy_${GameTag}_$stamp"
        $freshManifest = Join-Path $freshDir "manifest.json"
        if ($WhatIf) {
            Write-Host "[WhatIf] Live $GameTag saves differ from $BackupDir; would create fresh verified backup at $freshDir" -ForegroundColor Yellow
            $activeManifest = $freshManifest
        } else {
            Write-Host "Live $GameTag saves differ from $BackupDir; creating fresh verified backup at $freshDir..." -ForegroundColor Yellow
            & $saveGuardCli backup --game $GameTag --source $SaveSourceDir --dest $freshDir | Out-Host
            if ($LASTEXITCODE -ne 0) {
                throw "REFUSING DEPLOY: Failed to create fresh pre-deploy backup for $GameTag!"
            }
            & $saveGuardCli verify --game $GameTag --strict --source $SaveSourceDir --manifest $freshManifest | Out-Host
            if ($LASTEXITCODE -ne 0) {
                throw "REFUSING DEPLOY: Fresh pre-deploy backup did not verify against live $GameTag saves!"
            }
            $activeManifest = $freshManifest
        }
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

function Write-Utf8NoBomJson {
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
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($Path, $json, $utf8NoBom)
}

function Write-ManifestJson {
    param([string]$Path, [hashtable]$Obj)
    $tmp = "$Path.tmp"
    $json = $Obj | ConvertTo-Json -Depth 6
    [System.IO.File]::WriteAllText($tmp, $json, (New-Object System.Text.UTF8Encoding($false)))
    Move-Item -Path $tmp -Destination $Path -Force
}

function Invoke-TransactionalDeploy {
    param(
        [string]$GameTag,
        [string]$ManifestPath,
        [array]$Operations # Each: @{ target = <path>; origBackup = <path>; copyAction = <scriptblock> }
    )
    if (Test-Path $ManifestPath) {
        throw "REFUSING DEPLOY: Active manifest already exists at $ManifestPath. Run scripts\uninstall.ps1 -Game $GameTag first!"
    }
    New-Item -ItemType Directory -Force -Path $ManifestDir | Out-Null
    $records = @()
    $stamp = (Get-Date).ToUniversalTime().ToString("yyyyMMddTHHmmssZ")

    # Stage backups metadata BEFORE mutating any target file.
    $manifest = @{
        game = $GameTag
        state = "pending"
        deployedAt = (Get-Date).ToString("o")
        files = @()
    }
    Write-ManifestJson -Path $ManifestPath -Obj $manifest

    try {
        foreach ($op in $Operations) {
            $dst = $op.target
            $rec = @{
                path = $dst
                sha256 = ""
                origBackup = $null
                origSha256 = $null
                hadOriginal = $false
            }
            if (Test-Path $dst) {
                $origHash = (Get-FileHash -Path $dst -Algorithm SHA256).Hash.ToLower()
                $backupFile = Join-Path $ManifestDir "${GameTag}_orig_${stamp}_$([System.IO.Path]::GetFileName($dst)).bak"
                Copy-Item -Path $dst -Destination $backupFile -Force
                $verifyOrig = (Get-FileHash -Path $backupFile -Algorithm SHA256).Hash.ToLower()
                if ($verifyOrig -ne $origHash) {
                    throw "Backup hash mismatch for existing file $dst"
                }
                $rec.origBackup = $backupFile
                $rec.origSha256 = $origHash
                $rec.hadOriginal = $true
            }
            $records += $rec
            $manifest.files = $records
            Write-ManifestJson -Path $ManifestPath -Obj $manifest

            $parent = Split-Path -Parent $dst
            if (-not (Test-Path $parent)) {
                New-Item -ItemType Directory -Force -Path $parent | Out-Null
            }
            & $op.copyAction $dst
            $deployedHash = (Get-FileHash -Path $dst -Algorithm SHA256).Hash.ToLower()
            $rec.sha256 = $deployedHash
            $manifest.files = $records
            Write-ManifestJson -Path $ManifestPath -Obj $manifest
        }

        $manifest.state = "complete"
        Write-ManifestJson -Path $ManifestPath -Obj $manifest
        Write-Host "Deployed $GameTag transactionally (manifest: $ManifestPath)" -ForegroundColor Green
    } catch {
        Write-Host "DEPLOY FAILED for $GameTag - rolling back changes: $_" -ForegroundColor Red
        $rollbackErrors = 0
        for ($i = $records.Count - 1; $i -ge 0; $i--) {
            $rec = $records[$i]
            try {
                if ($rec.hadOriginal -and $rec.origBackup -and (Test-Path $rec.origBackup)) {
                    Copy-Item -Path $rec.origBackup -Destination $rec.path -Force
                    $restoredHash = (Get-FileHash -Path $rec.path -Algorithm SHA256).Hash.ToLower()
                    if ($rec.origSha256 -and $restoredHash -ne $rec.origSha256.ToLower()) {
                        throw "Restored hash mismatch for $($rec.path)"
                    }
                    Remove-Item -Path $rec.origBackup -Force -ErrorAction SilentlyContinue
                } elseif (-not $rec.hadOriginal -and (Test-Path $rec.path)) {
                    Remove-Item -Path $rec.path -Force
                }
            } catch {
                $rollbackErrors++
                Write-Host "Rollback FAILED for $($rec.path): $_" -ForegroundColor Red
            }
        }
        if ($rollbackErrors -eq 0) {
            Remove-Item -Path $ManifestPath -Force -ErrorAction SilentlyContinue
        } else {
            $manifest.state = "rollback_failed"
            Write-ManifestJson -Path $ManifestPath -Obj $manifest
            Write-Host "KEEPING manifest $ManifestPath because $rollbackErrors rollback step(s) failed!" -ForegroundColor Red
        }
        throw
    }
}

if ($Game -eq "dd1" -or $Game -eq "both") {
    Assert-GameNotRunning -ProcessName "DDDA"
    if ([string]::IsNullOrWhiteSpace($Dd1SaveDir)) {
        $Dd1SaveDir = Resolve-SteamSaveDir -AppId "367500" -GameLabel "DD1"
    }
    $dd1VerifiedManifest = Assert-VerifiedBackupMatchesLive -GameTag "dd1" -SaveSourceDir $Dd1SaveDir -BackupDir (Join-Path $BackupRoot "dd1_367500")
    $srcDll = Join-Path $RepoRoot "build\x86\games\dd1_coop\dinput8.dll"
    if (-not (Test-Path $srcDll)) { $srcDll = Join-Path $RepoRoot "build\x86\dinput8.dll" }
    if (-not (Test-Path $srcDll)) { throw "Missing $srcDll" }
    $dstDll = Join-Path $Dd1Dir "dinput8.dll"
    $dstConfig = Join-Path $Dd1Dir "dd1_coop_config.json"
    $manifestPath = Join-Path $ManifestDir "dd1_deployed.json"
    if ($WhatIf) {
        if (Test-Path $manifestPath) { Write-Host "[WhatIf] Would refuse: existing manifest at $manifestPath" -ForegroundColor Yellow }
        Write-Host "[WhatIf] Would copy $srcDll -> $dstDll"
        Write-Host "[WhatIf] Would write UTF-8 (no BOM) config $dstConfig (manifest: $dd1VerifiedManifest)"
        Write-Host "[WhatIf] Would write transactional manifest $manifestPath"
    } else {
        $ops = @(
            @{ target = $dstDll; copyAction = { param($d) Copy-Item -Path $srcDll -Destination $d -Force } },
            @{ target = $dstConfig; copyAction = { param($d) Write-Utf8NoBomJson -Path $d -BackupManifestPath $dd1VerifiedManifest -LiveSaveDir $Dd1SaveDir -UserPlayerName $PlayerName -UserPawnName $PawnName } }
        )
        Invoke-TransactionalDeploy -GameTag "dd1" -ManifestPath $manifestPath -Operations $ops
    }
}

if ($Game -eq "dd2" -or $Game -eq "both") {
    Assert-GameNotRunning -ProcessName "DD2"
    if ([string]::IsNullOrWhiteSpace($Dd2SaveDir)) {
        $Dd2SaveDir = Resolve-SteamSaveDir -AppId "2054970" -GameLabel "DD2"
    }
    $dd2VerifiedManifest = Assert-VerifiedBackupMatchesLive -GameTag "dd2" -SaveSourceDir $Dd2SaveDir -BackupDir (Join-Path $BackupRoot "dd2_2054970")
    $srcPlugin = Join-Path $RepoRoot "build\x64\dd2_coop.dll"
    $srcLua = Join-Path $RepoRoot "games\dd2_coop\lua\dd2_coop_discovery.lua"
    $srcUiLua = Join-Path $RepoRoot "games\dd2_coop\lua\dd2_coop_ui.lua"
    $rfZip = Join-Path $RepoRoot "third_party\reframework\dist\REFramework.zip"
    if (-not (Test-Path $srcPlugin)) { throw "Missing $srcPlugin" }
    if (-not (Test-Path $srcLua)) { throw "Missing $srcLua" }
    if (-not (Test-Path $srcUiLua)) { throw "Missing $srcUiLua" }
    if (-not (Test-Path $rfZip)) { throw "Missing $rfZip" }

    $actualRfHash = (Get-FileHash -Path $rfZip -Algorithm SHA256).Hash.ToLower()
    if ($actualRfHash -ne $PinnedRfZipSha256) {
        throw "REFUSING DEPLOY: REFramework.zip SHA-256 mismatch! Expected $PinnedRfZipSha256, got $actualRfHash"
    }

    $dstDinput = Join-Path $Dd2Dir "dinput8.dll"
    $dstPlugin = Join-Path $Dd2Dir "reframework\plugins\dd2_coop.dll"
    $dstLua = Join-Path $Dd2Dir "reframework\autorun\dd2_coop_discovery.lua"
    $dstUiLua = Join-Path $Dd2Dir "reframework\autorun\dd2_coop_ui.lua"
    $dstConfig = Join-Path $Dd2Dir "reframework\data\dd2_coop_config.json"
    $manifestPath = Join-Path $ManifestDir "dd2_deployed.json"

    if ($WhatIf) {
        if (Test-Path $manifestPath) { Write-Host "[WhatIf] Would refuse: existing manifest at $manifestPath" -ForegroundColor Yellow }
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
            @{ target = $dstPlugin; copyAction = { param($d) Copy-Item -Path $srcPlugin -Destination $d -Force } },
            @{ target = $dstLua; copyAction = { param($d) Copy-Item -Path $srcLua -Destination $d -Force } },
            @{ target = $dstUiLua; copyAction = { param($d) Copy-Item -Path $srcUiLua -Destination $d -Force } },
            @{ target = $dstConfig; copyAction = { param($d) Write-Utf8NoBomJson -Path $d -BackupManifestPath $dd2VerifiedManifest -LiveSaveDir $Dd2SaveDir -UserPlayerName $PlayerName -UserPawnName $PawnName } }
        )
        Invoke-TransactionalDeploy -GameTag "dd2" -ManifestPath $manifestPath -Operations $ops
    }
}
