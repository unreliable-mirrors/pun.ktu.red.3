# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Builds the BASIC INSTRUMENTS pack (issue #247, ADR 0285, 0289, 0294; CC0-1.0):
# the make_instruments_pack tool (release preset) reads
# tools/instruments/instruments-pack.json and its recipes, picks and processes
# the samples from the CC0 sources (read only, never committed), writes each
# instrument's .punk3sound and pun-basic-instruments-<version>.punk3pack, and checks
# every instrument by rendering it. The report is printed and written to
# build-report.txt in the output folder.
#
# Run from the repo root (loads the MSVC environment itself):
#   .\scripts\make-instruments-pack.ps1
#   .\scripts\make-instruments-pack.ps1 -Only grand-piano,upright   # some instruments only
#   .\scripts\make-instruments-pack.ps1 -Demo                       # also a short WAV of each to listen to
# By default the sources are ..\instrument-sources and the output
# ..\instrument-build, beside the repo (both outside it).

param(
    [string]$Sources = (Join-Path $PSScriptRoot '..\..\instrument-sources'),
    [string]$Out = (Join-Path $PSScriptRoot '..\..\instrument-build'),
    [string[]]$Only = @(),
    [switch]$Demo,
    [switch]$NoBuild
)

$ErrorActionPreference = 'Stop'
$repo = Resolve-Path (Join-Path $PSScriptRoot '..')
$Sources = [IO.Path]::GetFullPath($Sources)
$Out = [IO.Path]::GetFullPath($Out)
if (-not (Test-Path $Sources)) {
    throw "No sources at $Sources (the CC0 sample libraries: VSCO-2-CE and VCSL)."
}
if ($Out.StartsWith([string]$repo, [StringComparison]::OrdinalIgnoreCase)) {
    throw "The output folder must be outside the repo: $Out"
}

Push-Location $repo
try {
    if (-not $NoBuild) {
        . (Join-Path $PSScriptRoot 'dev-env.ps1') | Out-Null
        if (-not (Test-Path 'build\release\build.ninja')) {
            cmake --preset release
            if ($LASTEXITCODE -ne 0) { throw 'cmake configure failed' }
        }
        cmake --build --preset release --target make_instruments_pack
        if ($LASTEXITCODE -ne 0) { throw 'build failed' }
    }
    $tool = Join-Path $repo 'build\release\tools\make_instruments_pack.exe'
    $toolArgs = @('--pack', (Join-Path $repo 'tools\instruments\instruments-pack.json'),
                  '--sources', $Sources, '--out', $Out)
    if ($Only.Count -gt 0) { $toolArgs += @('--only', ($Only -join ',')) }
    if ($Demo) { $toolArgs += '--demo' }
    & $tool @toolArgs
    exit $LASTEXITCODE
} finally {
    Pop-Location
}
