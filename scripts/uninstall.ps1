param(
    [ValidateSet("dd1", "dd2", "both")]
    [string]$Game = "both",
    [string]$ManifestDir = "",
    [switch]$Force,
    [switch]$WhatIf
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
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

function Remove-FromManifest {
    param([string]$ManifestPath, [string]$GameTag)
    if (-not (Test-Path $ManifestPath)) {
        Write-Host "No deploy manifest at $ManifestPath (nothing to remove)."
        return
    }
    $m = Get-Content -Path $ManifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
    $skipped = 0
    $retainedFiles = @()
    # Restore/remove in reverse deployment order.
    for ($i = $m.files.Count - 1; $i -ge 0; $i--) {
        $f = $m.files[$i]
        $leaf = if ($f.path) { (Split-Path -Leaf $f.path).ToLower() } else { "" }
        $isUserConfig = ($leaf -eq "dd1_coop_config.json" -or $leaf -eq "dd2_coop_config.json")
        if ($f.hadOriginal) {
            # H3: If target already matches original hash, treat this entry as already restored.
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
                $retainedFiles += $f
                continue
            }
            if ($f.origSha256) {
                $bakHash = (Get-FileHash -LiteralPath $f.origBackup -Algorithm SHA256).Hash
                if ($bakHash -ne $f.origSha256) {
                    throw "Original backup hash mismatch for $($f.origBackup); aborting restore!"
                }
            }
        }
        if (Test-Path -LiteralPath $f.path) {
            if ([string]::IsNullOrEmpty($f.sha256) -and -not $Force) {
                Write-Host "SKIPPING $($f.path): manifest entry has no deployed SHA-256 (pass -Force to override)." -ForegroundColor Yellow
                $skipped++
                $retainedFiles += $f
                continue
            } elseif (-not [string]::IsNullOrEmpty($f.sha256)) {
                $actual = (Get-FileHash -LiteralPath $f.path -Algorithm SHA256).Hash.ToLower()
                if ($actual -ne $f.sha256.ToLower() -and -not $Force) {
                    if ($isUserConfig) {
                        # H3: Never let user edits to config permanently lock uninstall/redeploy.
                        Write-Host "KEEPING user-edited config $($f.path) (detaching from manifest)." -ForegroundColor Yellow
                        continue
                    }
                    Write-Host "SKIPPING $($f.path): SHA-256 mismatch (another mod or user modified it; pass -Force to override)." -ForegroundColor Yellow
                    $skipped++
                    $retainedFiles += $f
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
            Remove-Item -Path $ManifestPath -Force
            Write-Host "Uninstall complete for $GameTag (manifest removed)." -ForegroundColor Green
            return $true
        } else {
            # H3: Persist only still-pending files so completed restores are never retried.
            $m.files = $retainedFiles
            $mJson = $m | ConvertTo-Json -Depth 6
            [System.IO.File]::WriteAllText($ManifestPath, $mJson, (New-Object System.Text.UTF8Encoding($false)))
            Write-Host "Partial uninstall for $GameTag ($skipped modified file(s) retained; manifest updated)." -ForegroundColor Yellow
            return $false
        }
    }
    return $true
}

function Get-ManifestGameRoot {
    param([string]$ManifestPath, [string]$GameTag)
    if (-not (Test-Path $ManifestPath)) { return $null }
    try {
        $m = Get-Content -Path $ManifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
        if (-not $m -or -not $m.files -or $m.files.Count -eq 0) { return $null }
        foreach ($f in $m.files) {
            if ($f.path -and (Split-Path -Leaf $f.path).ToLower() -eq "dinput8.dll") {
                return Split-Path -Parent $f.path
            }
        }
        return Split-Path -Parent $m.files[0].path
    } catch {
        return $null
    }
}

if ($Game -eq "dd1" -or $Game -eq "both") {
    Assert-GameNotRunning -ProcessName "DDDA"
    $dd1Manifest = Join-Path $ManifestDir "dd1_deployed.json"
    $dd1Root = Get-ManifestGameRoot -ManifestPath $dd1Manifest -GameTag "dd1"
    $dd1Clean = Remove-FromManifest -ManifestPath $dd1Manifest -GameTag "dd1"
    if (-not $WhatIf -and $dd1Root -and $dd1Clean) {
        # M9: Only delete transient files (never dirty marker on partial uninstall).
        Remove-Item (Join-Path $dd1Root "dd_coop_test_harness.enabled"), (Join-Path $dd1Root "dd1_coop_cmd.txt"), (Join-Path $dd1Root "dd1_coop_ui_cmd.txt"), (Join-Path $dd1Root "dd1_coop_status.json"), (Join-Path $dd1Root "dd1_coop_status.json.tmp") -Force -ErrorAction SilentlyContinue
    }
}
if ($Game -eq "dd2" -or $Game -eq "both") {
    Assert-GameNotRunning -ProcessName "DD2"
    $dd2Manifest = Join-Path $ManifestDir "dd2_deployed.json"
    $dd2Root = Get-ManifestGameRoot -ManifestPath $dd2Manifest -GameTag "dd2"
    $dd2Clean = Remove-FromManifest -ManifestPath $dd2Manifest -GameTag "dd2"
    if (-not $WhatIf -and $dd2Root -and $dd2Clean) {
        $dd2Data = Join-Path $dd2Root "reframework\data"
        Remove-Item (Join-Path $dd2Data "dd_coop_test_harness.enabled"), (Join-Path $dd2Data "dd2_coop_cmd.txt"), (Join-Path $dd2Data "dd2_coop_ui_cmd.txt"), (Join-Path $dd2Data "dd2_coop_status.json"), (Join-Path $dd2Data "dd2_coop_status.json.tmp") -Force -ErrorAction SilentlyContinue
    }
}
