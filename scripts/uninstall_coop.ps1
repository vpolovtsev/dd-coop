param(
    [ValidateSet("dd1", "dd2", "both")]
    [string]$Game = "both",
    [string]$Dd1SaveDir = "",
    [string]$Dd2SaveDir = "",
    [string]$BackupRoot = "",
    [string]$ManifestDir = "",
    [switch]$RestoreVanillaSaves,
    [switch]$Force,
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
        throw "REFUSING UNINSTALL: $ProcessName.exe is currently running (PID $($proc.Id)). Close it first."
    }
}

$needDd1 = ($Game -eq "dd1" -or $Game -eq "both")
$needDd2 = ($Game -eq "dd2" -or $Game -eq "both")

if ($needDd1) { Assert-GameNotRunning -ProcessName "DDDA" }
if ($needDd2) { Assert-GameNotRunning -ProcessName "DD2" }

$uninstallScript = Join-Path $PSScriptRoot "uninstall.ps1"
$uninstallParams = @{
    Game = $Game
    ManifestDir = $ManifestDir
}
if ($Force) { $uninstallParams.Force = $true }
if ($WhatIf) { $uninstallParams.WhatIf = $true }

& $uninstallScript @uninstallParams

if ($RestoreVanillaSaves) {
    $saveGuardCli = Join-Path $RepoRoot "build\x64\save_guard_cli.exe"
    if (-not (Test-Path $saveGuardCli)) {
        $saveGuardCli = Join-Path $RepoRoot "build\x86\save_guard_cli.exe"
    }
    if (-not (Test-Path $saveGuardCli)) {
        throw "save_guard_cli.exe not found; cannot restore vanilla saves."
    }

    function Resolve-SaveDirForRestore {
        param([string]$ExplicitDir, [string]$ManifestPath, [string]$AppId)
        if (-not [string]::IsNullOrWhiteSpace($ExplicitDir)) {
            return $ExplicitDir
        }
        if (Test-Path $ManifestPath) {
            try {
                $m = Get-Content -Raw $ManifestPath | ConvertFrom-Json
                if ($m -and (-not [string]::IsNullOrWhiteSpace($m.sourceDir))) {
                    $candidate = $m.sourceDir.Replace('/', '\')
                    if (Test-Path $candidate) { return $candidate }
                }
            } catch {
                # Fall back to Steam discovery
            }
        }
        foreach ($steamRoot in @("C:\Program Files (x86)\Steam", "C:\Program Files\Steam")) {
            $userdata = Join-Path $steamRoot "userdata"
            if (-not (Test-Path $userdata)) { continue }
            $matches = @(Get-ChildItem -Path $userdata -Directory -ErrorAction SilentlyContinue | ForEach-Object {
                $p = Join-Path $_.FullName $AppId
                if (Test-Path $p) { $p }
            })
            if ($matches.Count -eq 1) { return $matches[0] }
        }
        throw "Could not determine save directory for AppId $AppId. Pass -Dd1SaveDir / -Dd2SaveDir explicitly."
    }

    function Restore-VanillaSaveSet {
        param([string]$GameTag, [string]$SubDir, [string]$AppId, [string]$ExplicitSaveDir)
        $bakDir = Join-Path $BackupRoot $SubDir
        $manifest = Join-Path $bakDir "manifest.json"
        if (-not (Test-Path $manifest)) {
            throw "REFUSING RESTORE: Initial vanilla backup manifest missing at $manifest"
        }
        $targetSaveDir = Resolve-SaveDirForRestore -ExplicitDir $ExplicitSaveDir -ManifestPath $manifest -AppId $AppId

        Write-Host "Verifying vanilla backup for $GameTag at $bakDir (--strict)..." -ForegroundColor Cyan
        & $saveGuardCli verify --game $GameTag --strict --source $bakDir --manifest $manifest
        if ($LASTEXITCODE -ne 0) {
            throw "REFUSING RESTORE: Vanilla backup verification failed for $GameTag!"
        }

        if ($WhatIf) {
            Write-Host "[WhatIf] Would snapshot live $GameTag saves, restore $manifest -> $targetSaveDir, and re-verify --strict" -ForegroundColor Yellow
            return
        }

        # M8: Snapshot current live saves before overwriting with initial vanilla backup.
        $stamp = (Get-Date).ToUniversalTime().ToString("yyyyMMddTHHmmssZ")
        $preRestoreDir = Join-Path (Split-Path -Parent $BackupRoot) "pre_restore_${GameTag}_$stamp"
        Write-Host "Snapshotting current live $GameTag saves to $preRestoreDir before restore..." -ForegroundColor Cyan
        & $saveGuardCli backup --game $GameTag --source $targetSaveDir --dest $preRestoreDir
        if ($LASTEXITCODE -ne 0) {
            throw "REFUSING RESTORE: Failed to snapshot current live $GameTag saves before restore!"
        }
        & $saveGuardCli verify --game $GameTag --strict --source $targetSaveDir --manifest (Join-Path $preRestoreDir "manifest.json")
        if ($LASTEXITCODE -ne 0) {
            throw "REFUSING RESTORE: Pre-restore snapshot verification failed for $GameTag!"
        }

        Write-Host "Restoring vanilla $GameTag saves to $targetSaveDir..." -ForegroundColor Yellow
        & $saveGuardCli restore --manifest $manifest --target $targetSaveDir
        if ($LASTEXITCODE -ne 0) {
            throw "save_guard_cli restore failed for $GameTag"
        }
        & $saveGuardCli verify --game $GameTag --strict --source $targetSaveDir --manifest $manifest
        if ($LASTEXITCODE -ne 0) {
            throw "Post-restore verification failed for $GameTag at $targetSaveDir!"
        }
        Write-Host "Vanilla $GameTag saves restored and verified." -ForegroundColor Green
    }

    if ($needDd1) {
        Restore-VanillaSaveSet -GameTag "dd1" -SubDir "dd1_367500" -AppId "367500" -ExplicitSaveDir $Dd1SaveDir
    }
    if ($needDd2) {
        Restore-VanillaSaveSet -GameTag "dd2" -SubDir "dd2_2054970" -AppId "2054970" -ExplicitSaveDir $Dd2SaveDir
    }
}
