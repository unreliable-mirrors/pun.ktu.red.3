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
#
# Another pack (issue #254, ADR 0297): -Recipes <folder> reads that folder's
# pack.json and its recipes, wherever the folder is (a private repo's too):
#   .\scripts\make-instruments-pack.ps1 -Recipes ..\pun.ktu.red.3-packs\lofi -Demo
#   .\scripts\make-instruments-pack.ps1 -Recipes tools\instruments\examples\synth-demo
# Its name, version, credits, README and licence come from its pack.json. Its
# sources are -Sources if given, else its pack.json's "sources" (beside it),
# else none (synthesized sounds only); its output by default
# ..\pack-build-<folder name>, beside the repo.

param(
    [string]$Recipes = '',
    [string]$Sources = '',
    [string]$Out = '',
    [string[]]$Only = @(),
    [switch]$Demo,
    [switch]$NoBuild
)

$ErrorActionPreference = 'Stop'
$repo = Resolve-Path (Join-Path $PSScriptRoot '..')
if ($Recipes -ne '') {
    $Recipes = [IO.Path]::GetFullPath([IO.Path]::Combine((Get-Location).Path, $Recipes))
    if (-not (Test-Path (Join-Path $Recipes 'pack.json'))) {
        throw "No pack.json in $Recipes"
    }
    if ($Out -eq '') {
        $Out = Join-Path $PSScriptRoot ('..\..\pack-build-' + (Split-Path $Recipes -Leaf))
    }
} else {
    if ($Sources -eq '') { $Sources = Join-Path $PSScriptRoot '..\..\instrument-sources' }
    if ($Out -eq '') { $Out = Join-Path $PSScriptRoot '..\..\instrument-build' }
}
if ($Sources -ne '') {
    $Sources = [IO.Path]::GetFullPath([IO.Path]::Combine((Get-Location).Path, $Sources))
    if (-not (Test-Path $Sources)) {
        throw "No sources at $Sources (for BASIC INSTRUMENTS: the CC0 sample libraries VSCO-2-CE and VCSL)."
    }
}
$Out = [IO.Path]::GetFullPath([IO.Path]::Combine((Get-Location).Path, $Out))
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
    if ($Recipes -ne '') {
        $toolArgs = @('--recipes', $Recipes, '--out', $Out)
    } else {
        $toolArgs = @('--pack', (Join-Path $repo 'tools\instruments\instruments-pack.json'), '--out', $Out)
    }
    if ($Sources -ne '') { $toolArgs += @('--sources', $Sources) }
    if ($Only.Count -gt 0) { $toolArgs += @('--only', ($Only -join ',')) }
    if ($Demo) { $toolArgs += '--demo' }
    & $tool @toolArgs
    exit $LASTEXITCODE
} finally {
    Pop-Location
}
