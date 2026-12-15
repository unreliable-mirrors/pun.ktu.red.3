# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Builds the VOICES pack (issue #349, ADR 0413): the make_voices_pack tool
# (release preset) reads tools/voices/voices-pack.json, takes each voice's
# Piper files (<model>.onnx, <model>.onnx.json, its model card) from the
# sources folder (read only, never committed), refuses a voice whose licence
# (or its base voice's) isn't on the builder's allow-list
# (tools/voices/voice_licences.hpp), writes pun-voices-<version>.punk3pack
# with each voice's licence text, and checks it as the app will. The report is
# printed and written to build-report.txt in the output folder.
#
# Run from the repo root (loads the MSVC environment itself):
#   .\scripts\make-voices-pack.ps1
#   .\scripts\make-voices-pack.ps1 -Only en_US-ljspeech-medium     # some voices only
# By default the sources are ..\voice-sources and the output ..\voice-build,
# beside the repo (both outside it).
#
# Another pack: -Recipes <folder> reads that folder's pack.json (the same
# format as voices-pack.json), wherever the folder is; its output by default
# ..\pack-build-<folder name>, beside the repo.

param(
    [string]$Recipes = '',
    [string]$Sources = '',
    [string]$Out = '',
    [string[]]$Only = @(),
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
} elseif ($Out -eq '') {
    $Out = Join-Path $PSScriptRoot '..\..\voice-build'
}
if ($Sources -eq '') { $Sources = Join-Path $PSScriptRoot '..\..\voice-sources' }
$Sources = [IO.Path]::GetFullPath([IO.Path]::Combine((Get-Location).Path, $Sources))
if (-not (Test-Path $Sources)) {
    throw "No sources at $Sources (the Piper voices' .onnx and .onnx.json files)."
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
        cmake --build --preset release --target make_voices_pack
        if ($LASTEXITCODE -ne 0) { throw 'build failed' }
    }
    $tool = Join-Path $repo 'build\release\tools\make_voices_pack.exe'
    if ($Recipes -ne '') {
        $toolArgs = @('--recipes', $Recipes, '--out', $Out)
    } else {
        $toolArgs = @('--pack', (Join-Path $repo 'tools\voices\voices-pack.json'), '--out', $Out)
    }
    $toolArgs += @('--sources', $Sources)
    if ($Only.Count -gt 0) { $toolArgs += @('--only', ($Only -join ',')) }
    & $tool @toolArgs
    exit $LASTEXITCODE
} finally {
    Pop-Location
}
