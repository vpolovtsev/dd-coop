param(
    [ValidateSet("dd1", "dd2", "both")]
    [string]$Game = "both",
    [string]$Dd1Dir = "",
    [string]$Dd2Dir = "",
    [string]$Dd1SaveDir = "",
    [string]$Dd2SaveDir = "",
    [string]$BackupRoot = "",
    [string]$ManifestDir = "",
    [string]$PlayerName = "Arisen",
    [string]$PawnName = "MainPawn",
    [switch]$SkipBuild,
    [switch]$WhatIf
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot

if ([string]::IsNullOrWhiteSpace($BackupRoot)) {
    $BackupRoot = Join-Path $RepoRoot "backups\initial_vanilla"
}
if ([string]::IsNullOrWhiteSpace($ManifestDir)) {
    $ManifestDir = Join-Path $RepoRoot "backups\deploy_manifests"
}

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
                if ((Test-Path $norm) -and (-not $candidates.Contains($norm))) {
                    $candidates.Add($norm)
                }
            }
        } catch {
            # Ignore inaccessible registry keys
        }
    }
    foreach ($fallback in @("C:\Program Files (x86)\Steam", "C:\Program Files\Steam")) {
        if ((Test-Path $fallback) -and (-not $candidates.Contains($fallback))) {
            $candidates.Add($fallback)
        }
    }
    return $candidates
}

function Get-SteamLibraryRoots {
    $libs = New-Object System.Collections.Generic.List[string]
    foreach ($defaultLib in @("M:\SteamLibrary", "L:\SteamLibrary")) {
        if ((Test-Path $defaultLib) -and (-not $libs.Contains($defaultLib))) {
            $libs.Add($defaultLib)
        }
    }
    foreach ($steamRoot in (Get-SteamRootPaths)) {
        if (-not $libs.Contains($steamRoot)) {
            $libs.Add($steamRoot)
        }
        $vdf = Join-Path $steamRoot "steamapps\libraryfolders.vdf"
        if (Test-Path $vdf) {
            try {
                $lines = Get-Content -Path $vdf -ErrorAction SilentlyContinue
                foreach ($line in $lines) {
                    if ($line -match '"path"\s+"([^"]+)"') {
                        $libPath = $Matches[1].Replace('\\', '\').TrimEnd('\')
                        if ((Test-Path $libPath) -and (-not $libs.Contains($libPath))) {
                            $libs.Add($libPath)
                        }
                    }
                }
            } catch {
                # Ignore malformed VDF
            }
        }
    }
    return $libs
}

function Find-GameInstallDir {
    param([string]$SubFolder, [string]$ExeName, [string[]]$PreferredPaths)
    $checked = New-Object System.Collections.Generic.List[string]
    foreach ($p in $PreferredPaths) {
        if (-not [string]::IsNullOrWhiteSpace($p)) {
            $checked.Add($p)
        }
    }
    foreach ($lib in (Get-SteamLibraryRoots)) {
        $candidate = Join-Path $lib "steamapps\common\$SubFolder"
        if (-not $checked.Contains($candidate)) {
            $checked.Add($candidate)
        }
    }
    foreach ($dir in $checked) {
        if ((Test-Path $dir) -and (Test-Path (Join-Path $dir $ExeName))) {
            return $dir
        }
    }
    throw "Could not auto-discover $SubFolder ($ExeName). Pass the install path explicitly."
}

function Find-SteamSaveDir {
    param([string]$AppId, [string]$GameLabel)
    $found = New-Object System.Collections.Generic.List[string]
    foreach ($steamRoot in (Get-SteamRootPaths)) {
        $userdata = Join-Path $steamRoot "userdata"
        if (-not (Test-Path $userdata)) { continue }
        $accountDirs = Get-ChildItem -Path $userdata -Directory -ErrorAction SilentlyContinue
        foreach ($acct in $accountDirs) {
            if ($acct.Name -eq "0") { continue }
            $appDir = Join-Path $acct.FullName $AppId
            if (Test-Path $appDir) {
                $files = Get-ChildItem -Path $appDir -Recurse -File -ErrorAction SilentlyContinue | Select-Object -First 1
                if ($null -ne $files -and (-not $found.Contains($appDir))) {
                    $found.Add($appDir)
                }
            }
        }
    }
    if ($found.Count -eq 1) {
        return $found[0]
    }
    if ($found.Count -gt 1) {
        throw "Multiple Steam userdata save directories found for $GameLabel ($AppId): $($found -join ', '). Pass -Dd1SaveDir / -Dd2SaveDir explicitly."
    }
    throw "Could not auto-discover Steam userdata save directory for $GameLabel ($AppId). Pass -Dd1SaveDir / -Dd2SaveDir explicitly."
}

function Resolve-SaveGuardCli {
    $p64 = Join-Path $RepoRoot "build\x64\save_guard_cli.exe"
    if (Test-Path $p64) { return $p64 }
    $p86 = Join-Path $RepoRoot "build\x86\save_guard_cli.exe"
    if (Test-Path $p86) { return $p86 }
    return $null
}

function Resolve-Dd1Dll {
    $a = Join-Path $RepoRoot "build\x86\games\dd1_coop\dinput8.dll"
    if (Test-Path $a) { return $a }
    $b = Join-Path $RepoRoot "build\x86\dinput8.dll"
    if (Test-Path $b) { return $b }
    return $null
}

$needDd1 = ($Game -eq "dd1" -or $Game -eq "both")
$needDd2 = ($Game -eq "dd2" -or $Game -eq "both")

if ($needDd1) {
    Assert-GameNotRunning -ProcessName "DDDA"
    if ([string]::IsNullOrWhiteSpace($Dd1Dir)) {
        $Dd1Dir = Find-GameInstallDir -SubFolder "DDDA" -ExeName "DDDA.exe" -PreferredPaths @(
            "M:\SteamLibrary\steamapps\common\DDDA",
            "L:\SteamLibrary\steamapps\common\DDDA",
            "C:\Program Files (x86)\Steam\steamapps\common\DDDA"
        )
    } elseif (-not (Test-Path (Join-Path $Dd1Dir "DDDA.exe"))) {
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
        $Dd2Dir = Find-GameInstallDir -SubFolder "Dragons Dogma 2" -ExeName "DD2.exe" -PreferredPaths @(
            "L:\SteamLibrary\steamapps\common\Dragons Dogma 2",
            "M:\SteamLibrary\steamapps\common\Dragons Dogma 2",
            "C:\Program Files (x86)\Steam\steamapps\common\Dragons Dogma 2"
        )
    } elseif (-not (Test-Path (Join-Path $Dd2Dir "DD2.exe"))) {
        throw "DD2.exe not found in -Dd2Dir '$Dd2Dir'"
    }
    if ([string]::IsNullOrWhiteSpace($Dd2SaveDir)) {
        $Dd2SaveDir = Find-SteamSaveDir -AppId "2054970" -GameLabel "DD2"
    }
    Write-Host "Resolved DD2 install : $Dd2Dir" -ForegroundColor Cyan
    Write-Host "Resolved DD2 saves   : $Dd2SaveDir" -ForegroundColor Cyan
}

$missingBuild = ($null -eq (Resolve-SaveGuardCli))
if ($needDd1 -and ($null -eq (Resolve-Dd1Dll))) { $missingBuild = $true }
if ($needDd2 -and (-not (Test-Path (Join-Path $RepoRoot "build\x64\dd2_coop.dll")))) { $missingBuild = $true }

if ($missingBuild) {
    if ($SkipBuild) {
        throw "Required build binaries are missing and -SkipBuild was specified."
    }
    $buildScript = Join-Path $PSScriptRoot "build.ps1"
    if ($WhatIf) {
        Write-Host "[WhatIf] Would build missing binaries via $buildScript -Arch All" -ForegroundColor Yellow
    } else {
        Write-Host "Building missing binaries via $buildScript -Arch All..." -ForegroundColor Cyan
        & $buildScript -Arch All
        if ($LASTEXITCODE -ne 0) {
            throw "Build failed with exit code $LASTEXITCODE"
        }
    }
}

$saveGuardCli = Resolve-SaveGuardCli
if (-not $WhatIf -and $null -eq $saveGuardCli) {
    throw "save_guard_cli.exe not found even after build."
}

function Ensure-InitialVanillaBackup {
    param([string]$GameTag, [string]$SaveDir, [string]$SubDir)
    $destDir = Join-Path $BackupRoot $SubDir
    $manifest = Join-Path $destDir "manifest.json"
    if (-not (Test-Path $manifest)) {
        if ($WhatIf) {
            Write-Host "[WhatIf] Would create initial vanilla $GameTag backup: $SaveDir -> $destDir" -ForegroundColor Yellow
            return
        }
        Write-Host "Creating initial vanilla $GameTag backup at $destDir..." -ForegroundColor Cyan
        & $saveGuardCli backup --game $GameTag --source $SaveDir --dest $destDir
        if ($LASTEXITCODE -ne 0) {
            throw "save_guard_cli backup failed for $GameTag"
        }
    }
    if ($WhatIf) {
        Write-Host "[WhatIf] Would verify $GameTag backup at $destDir (--strict)" -ForegroundColor Yellow
    } else {
        & $saveGuardCli verify --game $GameTag --strict --source $destDir --manifest $manifest
        if ($LASTEXITCODE -ne 0) {
            throw "save_guard_cli verify --strict failed for $GameTag backup at $destDir"
        }
    }
}

if ($needDd1) {
    Ensure-InitialVanillaBackup -GameTag "dd1" -SaveDir $Dd1SaveDir -SubDir "dd1_367500"
}
if ($needDd2) {
    Ensure-InitialVanillaBackup -GameTag "dd2" -SaveDir $Dd2SaveDir -SubDir "dd2_2054970"
}

$deployScript = Join-Path $PSScriptRoot "deploy.ps1"
$deployParams = @{
    Game = $Game
    BackupRoot = $BackupRoot
    ManifestDir = $ManifestDir
    PlayerName = $PlayerName
    PawnName = $PawnName
}
if ($needDd1) {
    $deployParams.Dd1Dir = $Dd1Dir
    $deployParams.Dd1SaveDir = $Dd1SaveDir
}
if ($needDd2) {
    $deployParams.Dd2Dir = $Dd2Dir
    $deployParams.Dd2SaveDir = $Dd2SaveDir
}
if ($WhatIf) {
    $deployParams.WhatIf = $true
}

if ($WhatIf -and ($null -eq $saveGuardCli)) {
    Write-Host "[WhatIf] Skipping deploy.ps1 invocation because save_guard_cli.exe is not built yet." -ForegroundColor Yellow
    return
}

& $deployScript @deployParams

Write-Host ""
Write-Host "=== DD Co-op Install Summary ===" -ForegroundColor Green
if ($needDd1) {
    Write-Host "DD1 (Dark Arisen):" -ForegroundColor Cyan
    Write-Host "  - Launch DDDA via Steam."
    Write-Host "  - Press F9 to toggle the Win32 GDI co-op overlay (F6 host lobby, F7 invite friends, F8 pawn callout)."
}
if ($needDd2) {
    Write-Host "DD2 (Dragon's Dogma 2):" -ForegroundColor Cyan
    Write-Host "  - Launch DD2 via Steam."
    Write-Host "  - Open REFramework menu (Insert) -> 'DD2 Co-op (Steam P2P)' or press F9 for the floating panel."
}
Write-Host "Steam Invites:" -ForegroundColor Cyan
Write-Host "  - Host creates a lobby and invites friends via Steam Overlay; guests get a 1-click Join button (or +connect_lobby)."
Write-Host "  - After saving in-game, refresh your backup before next co-op session: .\scripts\refresh_backup.ps1 -Game $Game"
Write-Host "  - To uninstall cleanly later, run: .\scripts\uninstall_coop.ps1 -Game $Game"
