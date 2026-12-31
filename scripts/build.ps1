param(
    [ValidateSet("All", "x86", "x64")]
    [string]$Arch = "All",
    [ValidateSet("Debug", "Release")]
    [string]$Config = "Release",
    [switch]$Clean
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$Vcvars = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat"

if (-not (Test-Path $Vcvars)) {
    throw "vcvarsall.bat not found at $Vcvars"
}

$arches = if ($Arch -eq "All") { @("x86", "x64") } else { @($Arch) }

foreach ($a in $arches) {
    $buildDir = Join-Path $RepoRoot "build\$a"
    if ($Clean -and (Test-Path $buildDir)) {
        Write-Host "Cleaning $buildDir..."
        Remove-Item -Recurse -Force $buildDir
    }
    New-Item -ItemType Directory -Force -Path $buildDir | Out-Null

    Write-Host "=== Building dd_coop [$a | $Config] ===" -ForegroundColor Cyan
    $cmd = "call `"$Vcvars`" $a && cmake -S `"$RepoRoot`" -B `"$buildDir`" -G Ninja -DCMAKE_BUILD_TYPE=$Config && cmake --build `"$buildDir`" --parallel"
    cmd.exe /c $cmd
    if ($LASTEXITCODE -ne 0) {
        throw "Build failed for $a ($Config) with exit code $LASTEXITCODE"
    }
    Write-Host "=== Build succeeded [$a | $Config] ===" -ForegroundColor Green
}
