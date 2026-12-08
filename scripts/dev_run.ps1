[CmdletBinding()]
param(
    [string]$BuildDir = "build_win",
    [string]$BuildType = "RelWithDebInfo",
    [string]$VcpkgRoot = $env:VCPKG_ROOT,
    [switch]$SkipEngineBuild,
    [switch]$SkipEngineTests
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$RepoRoot = Split-Path -Parent $PSScriptRoot
Push-Location $RepoRoot

try {
    if (-not $SkipEngineBuild) {
        $buildArgs = @{
            BuildDir  = $BuildDir
            BuildType = $BuildType
        }
        if (-not [string]::IsNullOrWhiteSpace($VcpkgRoot)) {
            $buildArgs["VcpkgRoot"] = $VcpkgRoot
        }
        if ($SkipEngineTests) {
            $buildArgs["SkipTests"] = $true
        }
        & (Join-Path $PSScriptRoot "build_engine.ps1") @buildArgs
    }

    $CandidatePaths = @(
        (Join-Path $RepoRoot "$BuildDir\engine\apps\paneshift_engine\paneshift_engine.exe"),
        (Join-Path $RepoRoot "$BuildDir\$BuildType\engine\apps\paneshift_engine\paneshift_engine.exe")
    )

    $EngineExe = $CandidatePaths | Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $EngineExe) {
        throw "paneshift_engine.exe not found under '$BuildDir'. Run scripts\build_engine.ps1 first."
    }

    if (-not (Get-Command flutter -ErrorAction SilentlyContinue)) {
        throw "flutter CLI not found in PATH."
    }

    $AppDir = Join-Path $RepoRoot "app"
    if (-not (Test-Path (Join-Path $AppDir "pubspec.yaml"))) {
        throw "Flutter app not found at $AppDir."
    }

    $env:PANESHIFT_ENGINE_EXE = (Resolve-Path $EngineExe).Path
    Write-Host "==> Using engine binary: $env:PANESHIFT_ENGINE_EXE"

    Push-Location $AppDir
    try {
        Write-Host "==> Running flutter pub get..."
        & flutter pub get
        if ($LASTEXITCODE -ne 0) {
            throw "flutter pub get failed with exit code $LASTEXITCODE"
        }

        Write-Host "==> Launching Flutter Windows console (hot reload 'r' keeps native engine alive)..."
        & flutter run -d windows
        if ($LASTEXITCODE -ne 0) {
            throw "flutter run exited with code $LASTEXITCODE"
        }
    }
    finally {
        Pop-Location
    }
}
finally {
    Pop-Location
}
