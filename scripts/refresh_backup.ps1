param(
    [ValidateSet("dd1", "dd2", "both")]
    [string]$Game = "both",
    [string]$Dd1SaveDir = "",
    [string]$Dd2SaveDir = "",
    [string]$Dd1Dir = "",
    [string]$Dd2Dir = "",
    [string]$BackupRoot = "",
    [string]$ManifestDir = ""
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($BackupRoot)) {
    $BackupRoot = Join-Path $RepoRoot "backups"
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
        throw "REFUSING BACKUP REFRESH: $ProcessName.exe is currently running (PID $($proc.Id)). Close it first."
    }
}

function Find-ConfigFromManifest {
    param([string]$DeployManifestPath, [string]$ConfigLeaf)
    if (-not (Test-Path -LiteralPath $DeployManifestPath)) { return $null }
    try {
        $dm = Get-Content -LiteralPath $DeployManifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
        foreach ($f in $dm.files) {
            if ($f.path -and (Split-Path -Leaf $f.path).ToLower() -eq $ConfigLeaf.ToLower()) {
                return $f.path
            }
        }
    } catch {
        return $null
    }
    return $null
}

function Refresh-OneGame {
    param(
        [string]$GameTag,
        [string]$ProcName,
        [string]$ExplicitSaveDir,
        [string]$ExplicitGameDir,
        [string]$ConfigRelPath,
        [string]$ConfigLeaf,
        [string]$DeployManifestPath
    )
    Assert-GameNotRunning -ProcessName $ProcName
    $configPath = if (-not [string]::IsNullOrWhiteSpace($ExplicitGameDir)) {
        Join-Path $ExplicitGameDir $ConfigRelPath
    } else {
        Find-ConfigFromManifest -DeployManifestPath $DeployManifestPath -ConfigLeaf $ConfigLeaf
    }
    $saveDir = $ExplicitSaveDir
    if ([string]::IsNullOrWhiteSpace($saveDir) -and $configPath -and (Test-Path -LiteralPath $configPath)) {
        try {
            $existingCfg = Get-Content -LiteralPath $configPath -Raw -Encoding UTF8 | ConvertFrom-Json
            if ($existingCfg -and (-not [string]::IsNullOrWhiteSpace($existingCfg.liveSaveDir))) {
                $saveDir = $existingCfg.liveSaveDir
            }
        } catch {
            # Ignore unreadable existing config
        }
    }
    if ([string]::IsNullOrWhiteSpace($saveDir)) {
        throw "Could not determine live $GameTag save directory. Pass -Dd1SaveDir / -Dd2SaveDir explicitly."
    }
    if (-not (Test-Path $saveDir)) {
        throw "Live $GameTag save directory not found: $saveDir"
    }
    $stamp = (Get-Date).ToUniversalTime().ToString("yyyyMMddTHHmmssZ")
    $destDir = Join-Path $BackupRoot "refreshed_${GameTag}_$stamp"
    Write-Host "Creating fresh $GameTag backup at $destDir..." -ForegroundColor Cyan
    & $saveGuardCli backup --game $GameTag --source $saveDir --dest $destDir
    if ($LASTEXITCODE -ne 0) {
        throw "Backup failed for $GameTag!"
    }
    $newManifest = Join-Path $destDir "manifest.json"
    & $saveGuardCli verify --game $GameTag --strict --source $saveDir --manifest $newManifest
    if ($LASTEXITCODE -ne 0) {
        throw "Strict verification failed for refreshed $GameTag backup!"
    }
    if ($configPath -and (Test-Path -LiteralPath $configPath)) {
        $cfg = Get-Content -LiteralPath $configPath -Raw -Encoding UTF8 | ConvertFrom-Json
        $cfg.backupManifestPath = $newManifest
        $cfg.liveSaveDir = $saveDir
        $json = $cfg | ConvertTo-Json -Depth 4
        [System.IO.File]::WriteAllText($configPath, $json, (New-Object System.Text.UTF8Encoding($false)))
        if (Test-Path -LiteralPath $DeployManifestPath) {
            $newHash = (Get-FileHash -LiteralPath $configPath -Algorithm SHA256).Hash.ToLower()
            $dm = Get-Content -LiteralPath $DeployManifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
            foreach ($f in $dm.files) {
                if ($f.path -and ($f.path.ToLower() -eq $configPath.ToLower())) {
                    $f.sha256 = $newHash
                }
            }
            $dmJson = $dm | ConvertTo-Json -Depth 6
            [System.IO.File]::WriteAllText($DeployManifestPath, $dmJson, (New-Object System.Text.UTF8Encoding($false)))
        }
        Write-Host "Updated $configPath and deploy manifest hash for $GameTag." -ForegroundColor Green
    } else {
        Write-Host "Created verified backup $newManifest (config not deployed)." -ForegroundColor Yellow
    }
}

if ($Game -eq "dd1" -or $Game -eq "both") {
    Refresh-OneGame -GameTag "dd1" -ProcName "DDDA" -ExplicitSaveDir $Dd1SaveDir -ExplicitGameDir $Dd1Dir `
        -ConfigRelPath "dd1_coop_config.json" -ConfigLeaf "dd1_coop_config.json" `
        -DeployManifestPath (Join-Path $ManifestDir "dd1_deployed.json")
}
if ($Game -eq "dd2" -or $Game -eq "both") {
    Refresh-OneGame -GameTag "dd2" -ProcName "DD2" -ExplicitSaveDir $Dd2SaveDir -ExplicitGameDir $Dd2Dir `
        -ConfigRelPath "reframework\data\dd2_coop_config.json" -ConfigLeaf "dd2_coop_config.json" `
        -DeployManifestPath (Join-Path $ManifestDir "dd2_deployed.json")
}
