[CmdletBinding()]
param(
    [string]$BuildDir = "build_win",
    [string]$BuildType = "RelWithDebInfo",
    [string]$VcpkgRoot = $env:VCPKG_ROOT,
    [switch]$SkipTests
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$RepoRoot = Split-Path -Parent $PSScriptRoot
Push-Location $RepoRoot

function Get-VisualStudio2022Path {
    $VsWhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $VsWhere)) {
        return $null
    }
    $VsPath = & $VsWhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ([string]::IsNullOrWhiteSpace($VsPath)) {
        return $null
    }
    return $VsPath.Trim()
}

try {
    Write-Host "==> Checking Tenet T4 (zero Win32/Winsock headers in engine/core)..."
    $CoreFiles = Get-ChildItem -Path (Join-Path $RepoRoot "engine/core") -Recurse -File
    $Violations = $CoreFiles | Select-String -Pattern "windows\.h|winsock2\.h|winrt"
    if ($Violations) {
        $Violations | ForEach-Object { Write-Error "$($_.Path):$($_.LineNumber): $($_.Line)" }
        throw "Tenet T4 violation detected in engine/core."
    }

    $VsPath = $null
    if ([string]::IsNullOrWhiteSpace($VcpkgRoot)) {
        if (-not [string]::IsNullOrWhiteSpace($env:VCPKG_INSTALLATION_ROOT)) {
            $VcpkgRoot = $env:VCPKG_INSTALLATION_ROOT
        } elseif (Test-Path "C:\vcpkg\scripts\buildsystems\vcpkg.cmake") {
            $VcpkgRoot = "C:\vcpkg"
        } else {
            $VsPath = Get-VisualStudio2022Path
            if ($VsPath) {
                $VsBundledVcpkg = Join-Path $VsPath "VC\vcpkg"
                if (Test-Path (Join-Path $VsBundledVcpkg "scripts\buildsystems\vcpkg.cmake")) {
                    Write-Host "==> Using Visual Studio bundled vcpkg: $VsBundledVcpkg"
                    $VcpkgRoot = $VsBundledVcpkg
                }
            }
        }
    }

    $ToolchainFile = if ($VcpkgRoot) { Join-Path $VcpkgRoot "scripts\buildsystems\vcpkg.cmake" } else { "" }
    if (-not $ToolchainFile -or -not (Test-Path $ToolchainFile)) {
        throw "vcpkg toolchain not found. Set VCPKG_ROOT or pass -VcpkgRoot <path>."
    }

    if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
        if (-not $VsPath) {
            $VsPath = Get-VisualStudio2022Path
        }
        if (-not $VsPath) {
            throw "cl.exe not in PATH and Visual Studio 2022 C++ x64 toolset not found."
        }
        $VsDevCmd = Join-Path $VsPath "Common7\Tools\VsDevCmd.bat"
        Write-Host "==> Importing MSVC x64 environment from $VsDevCmd..."
        $EnvLines = cmd.exe /c "`"$VsDevCmd`" -arch=amd64 -host_arch=amd64 -no_logo && set"
        foreach ($Line in $EnvLines) {
            if ($Line -match "^([^=]+)=(.*)$") {
                [System.Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], "Process")
            }
        }
    }

    if (-not (Get-Command ninja -ErrorAction SilentlyContinue)) {
        if (-not $VsPath) {
            $VsPath = Get-VisualStudio2022Path
        }
        if ($VsPath) {
            $VsNinjaDir = Join-Path $VsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"
            if (Test-Path (Join-Path $VsNinjaDir "ninja.exe")) {
                Write-Host "==> Adding VS bundled Ninja to PATH: $VsNinjaDir"
                $env:Path = "$VsNinjaDir;$env:Path"
            }
        }
    }

    if (-not (Get-Command ninja -ErrorAction SilentlyContinue)) {
        throw "ninja not found in PATH."
    }

    Write-Host "==> Configuring CMake ($BuildDir, $BuildType)..."
    & cmake -B $BuildDir -S $RepoRoot -G Ninja `
        "-DCMAKE_TOOLCHAIN_FILE=$ToolchainFile" `
        "-DCMAKE_BUILD_TYPE=$BuildType"
    if ($LASTEXITCODE -ne 0) {
        throw "CMake configure failed with exit code $LASTEXITCODE"
    }

    Write-Host "==> Building..."
    & cmake --build $BuildDir
    if ($LASTEXITCODE -ne 0) {
        throw "CMake build failed with exit code $LASTEXITCODE"
    }

    if (-not $SkipTests) {
        Write-Host "==> Running ctest..."
        & ctest --test-dir $BuildDir --output-on-failure
        if ($LASTEXITCODE -ne 0) {
            throw "ctest failed with exit code $LASTEXITCODE"
        }
    }

    Write-Host "==> Build and verification succeeded."
}
finally {
    Pop-Location
}
