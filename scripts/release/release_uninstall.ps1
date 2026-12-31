param(
    [ValidateSet("dd1", "dd2", "both")]
    [string]$Game = "both",
    [string]$ManifestDir = "",
    [string]$BackupRoot = "",
    [string]$Dd1SaveDir = "",
    [string]$Dd2SaveDir = "",
    [switch]$RestoreVanillaSaves,
    [switch]$Force,
    [switch]$WhatIf
)

$ErrorActionPreference = "Stop"
$ReleaseRoot = Split-Path -Parent $PSScriptRoot
$Utf8NoBom = [System.Text.UTF8Encoding]::new($false)

if ([string]::IsNullOrWhiteSpace($BackupRoot)) {
    $BackupRoot = Join-Path $ReleaseRoot "backups\initial_vanilla"
}
if ([string]::IsNullOrWhiteSpace($ManifestDir)) {
    $ManifestDir = Join-Path $ReleaseRoot "backups\deploy_manifests"
}

function Assert-GameNotRunning {
    param([string]$ProcessName)
    $proc = Get-Process -Name $ProcessName -ErrorAction SilentlyContinue
    if ($null -ne $proc) {
        throw "REFUSING UNINSTALL: $ProcessName.exe is currently running (PID $($proc.Id)). Close it first."
    }
}

function Remove-FromManifest {
    param([string]$ManifestPath, [string]$GameTag)
    if (-not (Test-Path -LiteralPath $ManifestPath)) {
        Write-Host "No deploy manifest at $ManifestPath (nothing to remove for $GameTag)."
        return $true
    }
    $m = Get-Content -LiteralPath $ManifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
    $filesList = @($m.files)
    $skipped = 0
    $retainedFiles = New-Object System.Collections.Generic.List[object]

    for ($i = $filesList.Count - 1; $i -ge 0; $i--) {
        $f = $filesList[$i]
        $leaf = if ($f.path) { (Split-Path -Leaf $f.path).ToLower() } else { "" }
        $isUserConfig = ($leaf -eq "dd1_coop_config.json" -or $leaf -eq "dd2_coop_config.json")

        if ($f.hadOriginal) {
            $alreadyOriginal = $false
            if ((Test-Path -LiteralPath $f.path) -and $f.origSha256) {
                $curHash = (Get-FileHash -LiteralPath $f.path -Algorithm SHA256).Hash.ToLower()
                if ($curHash -eq $f.origSha256.ToLower()) {
                    $alreadyOriginal = $true
                }
            }
            if ($alreadyOriginal) {
                if (-not $WhatIf -and $f.origBackup -and (Test-Path -LiteralPath $f.origBackup -PathType Leaf)) {
                    Remove-Item -LiteralPath $f.origBackup -Force -ErrorAction SilentlyContinue
                }
                Write-Host "Already restored original $($f.path)" -ForegroundColor Green
                continue
            }
            if (-not $f.origBackup -or -not (Test-Path -LiteralPath $f.origBackup -PathType Leaf)) {
                Write-Host "SKIPPING $($f.path): original backup is missing." -ForegroundColor Yellow
                $skipped++
                $retainedFiles.Add($f)
                continue
            }
            if ($f.origSha256) {
                $bakHash = (Get-FileHash -LiteralPath $f.origBackup -Algorithm SHA256).Hash.ToLower()
                if ($bakHash -ne $f.origSha256.ToLower()) {
                    throw "Original backup hash mismatch for $($f.origBackup); aborting restore before deleting $($f.path)!"
                }
            }
        }

        if (Test-Path -LiteralPath $f.path) {
            if ([string]::IsNullOrEmpty($f.sha256) -and -not $Force) {
                Write-Host "SKIPPING $($f.path): manifest entry has no deployed SHA-256 (pass -Force to override)." -ForegroundColor Yellow
                $skipped++
                $retainedFiles.Add($f)
                continue
            } elseif (-not [string]::IsNullOrEmpty($f.sha256)) {
                $actual = (Get-FileHash -LiteralPath $f.path -Algorithm SHA256).Hash.ToLower()
                if ($actual -ne $f.sha256.ToLower() -and -not $Force) {
                    if ($isUserConfig) {
                        Write-Host "KEEPING user-edited config $($f.path) (detaching from manifest)." -ForegroundColor Yellow
                        continue
                    }
                    Write-Host "SKIPPING $($f.path): SHA-256 mismatch (modified externally; pass -Force to override)." -ForegroundColor Yellow
                    $skipped++
                    $retainedFiles.Add($f)
                    continue
                }
            }
            if ($WhatIf) {
                Write-Host "[WhatIf] Would remove $($f.path)"
            } else {
                Remove-Item -LiteralPath $f.path -Force
                Write-Host "Removed $($f.path)" -ForegroundColor Yellow
            }
        }

        if ($f.hadOriginal) {
            if ($WhatIf) {
                Write-Host "[WhatIf] Would restore original $($f.origBackup) -> $($f.path) and delete backup copy"
            } else {
                Copy-Item -LiteralPath $f.origBackup -Destination $f.path -Force
                Remove-Item -LiteralPath $f.origBackup -Force
                Write-Host "Restored original $($f.path)" -ForegroundColor Green
            }
        }
    }

    if (-not $WhatIf) {
        if ($skipped -eq 0) {
            Remove-Item -LiteralPath $ManifestPath -Force
            Write-Host "Uninstall complete for $GameTag (manifest removed)." -ForegroundColor Green
            return $true
        } else {
            # Reverse back to forward order for retained entries
            $orderedRetained = New-Object System.Collections.Generic.List[object]
            for ($j = $retainedFiles.Count - 1; $j -ge 0; $j--) {
                $orderedRetained.Add($retainedFiles[$j])
            }
            $m.files = $orderedRetained.ToArray()
            $mJson = ($m | ConvertTo-Json -Depth 6) + "`n"
            [System.IO.File]::WriteAllText($ManifestPath, $mJson, $Utf8NoBom)
            Write-Host "Partial uninstall for $GameTag ($skipped modified file(s) retained; manifest updated)." -ForegroundColor Yellow
            return $false
        }
    }
    return $true
}

function Get-ManifestGameRoot {
    param([string]$ManifestPath)
    if (-not (Test-Path -LiteralPath $ManifestPath)) { return $null }
    try {
        $m = Get-Content -LiteralPath $ManifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
        $filesList = @($m.files)
        if ($filesList.Count -eq 0) { return $null }
        foreach ($f in $filesList) {
            if ($f.path -and (Split-Path -Leaf $f.path).ToLower() -eq "dinput8.dll") {
                return Split-Path -Parent $f.path
            }
        }
        return Split-Path -Parent $filesList[0].path
    } catch {
        return $null
    }
}

$needDd1 = ($Game -eq "dd1" -or $Game -eq "both")
$needDd2 = ($Game -eq "dd2" -or $Game -eq "both")

if ($needDd1) {
    Assert-GameNotRunning -ProcessName "DDDA"
    $dd1Manifest = Join-Path $ManifestDir "dd1_deployed.json"
    $dd1Root = Get-ManifestGameRoot -ManifestPath $dd1Manifest
    $dd1Clean = Remove-FromManifest -ManifestPath $dd1Manifest -GameTag "dd1"
    if (-not $WhatIf -and $dd1Root -and $dd1Clean) {
        # Never delete dirty session markers on partial uninstall; only delete runtime transient files on clean uninstall.
        Remove-Item (Join-Path $dd1Root "dd_coop_test_harness.enabled"), (Join-Path $dd1Root "dd1_coop_cmd.txt"), (Join-Path $dd1Root "dd1_coop_ui_cmd.txt"), (Join-Path $dd1Root "dd1_coop_status.json"), (Join-Path $dd1Root "dd1_coop_status.json.tmp") -Force -ErrorAction SilentlyContinue
    }
}

if ($needDd2) {
    Assert-GameNotRunning -ProcessName "DD2"
    $dd2Manifest = Join-Path $ManifestDir "dd2_deployed.json"
    $dd2Root = Get-ManifestGameRoot -ManifestPath $dd2Manifest
    $dd2Clean = Remove-FromManifest -ManifestPath $dd2Manifest -GameTag "dd2"
    if (-not $WhatIf -and $dd2Root -and $dd2Clean) {
        $dd2Data = Join-Path $dd2Root "reframework\data"
        Remove-Item (Join-Path $dd2Data "dd_coop_test_harness.enabled"), (Join-Path $dd2Data "dd2_coop_cmd.txt"), (Join-Path $dd2Data "dd2_coop_ui_cmd.txt"), (Join-Path $dd2Data "dd2_coop_status.json"), (Join-Path $dd2Data "dd2_coop_status.json.tmp") -Force -ErrorAction SilentlyContinue
    }
}

if ($RestoreVanillaSaves) {
    $saveGuardCli = Join-Path $ReleaseRoot "bin\tools\save_guard_cli.exe"
    if (-not (Test-Path -LiteralPath $saveGuardCli)) {
        throw "Missing required tool: $saveGuardCli; cannot restore vanilla saves."
    }

    function Resolve-SaveDirForRestore {
        param([string]$ExplicitDir, [string]$ManifestPath, [string]$AppId)
        if (-not [string]::IsNullOrWhiteSpace($ExplicitDir)) {
            return $ExplicitDir
        }
        if (Test-Path -LiteralPath $ManifestPath) {
            try {
                $m = Get-Content -LiteralPath $ManifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
                if ($m -and (-not [string]::IsNullOrWhiteSpace($m.sourceDir))) {
                    $candidate = $m.sourceDir.Replace('/', '\')
                    if (Test-Path -LiteralPath $candidate) { return $candidate }
                }
            } catch {
                # Fallback to Steam discovery
            }
        }
        $steamRoots = New-Object System.Collections.Generic.List[string]
        try {
            $regVal = (Get-ItemProperty -Path "HKCU:\Software\Valve\Steam" -Name "SteamPath" -ErrorAction SilentlyContinue).SteamPath
            if (-not [string]::IsNullOrWhiteSpace($regVal)) {
                $norm = $regVal.Replace('/', '\').TrimEnd('\')
                if ((Test-Path -LiteralPath $norm) -and (-not $steamRoots.Contains($norm))) {
                    $steamRoots.Add($norm)
                }
            }
        } catch {
            # Ignore registry error
        }
        foreach ($fallback in @("C:\Program Files (x86)\Steam", "C:\Program Files\Steam")) {
            if ((Test-Path -LiteralPath $fallback) -and (-not $steamRoots.Contains($fallback))) {
                $steamRoots.Add($fallback)
            }
        }
        $matches = New-Object System.Collections.Generic.List[string]
        $seenMatches = New-Object System.Collections.Generic.HashSet[string]([System.StringComparer]::OrdinalIgnoreCase)
        foreach ($steamRoot in $steamRoots) {
            $userdata = Join-Path $steamRoot "userdata"
            if (-not (Test-Path -LiteralPath $userdata)) { continue }
            foreach ($acct in (Get-ChildItem -Path $userdata -Directory -ErrorAction SilentlyContinue)) {
                if ($acct.Name -eq "0") { continue }
                $p = Join-Path $acct.FullName $AppId
                if ((Test-Path -LiteralPath $p) -and $seenMatches.Add($p)) {
                    $matches.Add($p)
                }
            }
        }
        if ($matches.Count -eq 1) { return $matches[0] }
        throw "Could not determine save directory for AppId $AppId. Pass -Dd1SaveDir / -Dd2SaveDir explicitly."
    }

    function Restore-VanillaSaveSet {
        param([string]$GameTag, [string]$SubDir, [string]$AppId, [string]$ExplicitSaveDir)
        $bakDir = Join-Path $BackupRoot $SubDir
        $manifest = Join-Path $bakDir "manifest.json"
        if (-not (Test-Path -LiteralPath $manifest)) {
            if ($Game -eq "both") {
                Write-Host "Skipping $GameTag restore: no backup manifest at $manifest." -ForegroundColor Yellow
                return
            }
            throw "REFUSING RESTORE: Initial vanilla backup manifest missing at $manifest"
        }
        $targetSaveDir = Resolve-SaveDirForRestore -ExplicitDir $ExplicitSaveDir -ManifestPath $manifest -AppId $AppId

        Write-Host "Verifying vanilla backup for $GameTag at $bakDir (--strict)..." -ForegroundColor Cyan
        & $saveGuardCli verify --game $GameTag --strict --source $bakDir --manifest $manifest | Out-Host
        if ($LASTEXITCODE -ne 0) {
            throw "REFUSING RESTORE: Vanilla backup verification failed for $GameTag!"
        }

        if ($WhatIf) {
            Write-Host "[WhatIf] Would snapshot live $GameTag saves, restore $manifest -> $targetSaveDir, and re-verify --strict" -ForegroundColor Yellow
            return
        }

        $stamp = (Get-Date).ToUniversalTime().ToString("yyyyMMddTHHmmssZ")
        $preRestoreDir = Join-Path (Split-Path -Parent $BackupRoot) "pre_restore_${GameTag}_$stamp"
        Write-Host "Snapshotting current live $GameTag saves to $preRestoreDir before restore..." -ForegroundColor Cyan
        & $saveGuardCli backup --game $GameTag --source $targetSaveDir --dest $preRestoreDir | Out-Host
        if ($LASTEXITCODE -ne 0) {
            throw "REFUSING RESTORE: Failed to snapshot current live $GameTag saves before restore!"
        }
        & $saveGuardCli verify --game $GameTag --strict --source $targetSaveDir --manifest (Join-Path $preRestoreDir "manifest.json") | Out-Host
        if ($LASTEXITCODE -ne 0) {
            throw "REFUSING RESTORE: Pre-restore snapshot verification failed for $GameTag!"
        }

        Write-Host "Restoring vanilla $GameTag saves to $targetSaveDir..." -ForegroundColor Yellow
        & $saveGuardCli restore --manifest $manifest --target $targetSaveDir | Out-Host
        if ($LASTEXITCODE -ne 0) {
            throw "save_guard_cli restore failed for $GameTag"
        }
        & $saveGuardCli verify --game $GameTag --strict --source $targetSaveDir --manifest $manifest | Out-Host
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
