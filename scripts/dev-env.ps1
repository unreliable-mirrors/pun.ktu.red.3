# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

<#
.SYNOPSIS
  Loads the MSVC x64 developer environment (cl, link, Windows SDK, CMake,
  Ninja) into the current PowerShell session.

.DESCRIPTION
  Dot-source it from the repo root, then use the CMake presets:

    . .\scripts\dev-env.ps1
    cmake --preset debug
    cmake --build --preset debug
    cmake --build --preset release
    ctest --preset release -L fast
    ctest --preset debug -L rt-guard

  Finds Visual Studio (or the Build Tools) with vswhere, runs vcvars64.bat
  and copies the resulting environment into this session. Safe to run twice.
#>

# Everything runs inside a script block, so dot-sourcing this script changes
# only environment variables: no $dir, $tool, $vsPath ... leak into the caller.
& {

if ($env:VSCMD_ARG_TGT_ARCH -eq 'x64' -and (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    Write-Host "MSVC x64 environment already loaded."
    return
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path $vswhere)) {
    throw "vswhere.exe not found at $vswhere. Install Visual Studio 2022+ or the Build Tools with the C++ workload."
}

$vsPath = & $vswhere -latest -products * `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
    -property installationPath
if (-not $vsPath) {
    throw "No Visual Studio installation with the MSVC x64 tools found."
}

$vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path $vcvars)) {
    throw "vcvars64.bat not found at $vcvars."
}

# Run vcvars64 in cmd and import the environment it produces. vcvars itself
# calls vswhere, so put the installer folder on PATH first.
$installerDir = Split-Path $vswhere
if (-not (($env:PATH -split ';') -contains $installerDir)) {
    $env:PATH = "$installerDir;$env:PATH"
}
$lines = & cmd.exe /s /c "`"$vcvars`" >nul && set"
if ($LASTEXITCODE -ne 0) {
    throw "vcvars64.bat failed (exit $LASTEXITCODE)."
}
foreach ($line in $lines) {
    $eq = $line.IndexOf('=')
    if ($eq -gt 0) {
        [Environment]::SetEnvironmentVariable($line.Substring(0, $eq), $line.Substring($eq + 1), 'Process')
    }
}

# vcvars normally puts the bundled CMake and Ninja on PATH; make sure.
$cmakeDir = Join-Path $vsPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
$ninjaDir = Join-Path $vsPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja'
foreach ($dir in @($cmakeDir, $ninjaDir)) {
    if ((Test-Path $dir) -and -not (($env:PATH -split ';') -contains $dir)) {
        $env:PATH = "$dir;$env:PATH"
    }
}

foreach ($tool in @('cl.exe', 'cmake.exe', 'ninja.exe')) {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
        throw "$tool is not on PATH after loading the developer environment."
    }
}

Write-Host "MSVC x64 environment loaded from $vsPath"

}
