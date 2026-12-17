# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Builds a VOICES pack (issue #349, #392; ADR 0413, 0414): the
# make_voices_pack tool (release preset) reads the recipe
# tools/voices/packs/<Pack>.json (-Pack: starter, the default; one recipe per
# pack: the starter, then one per language), takes each voice's
# Piper files (<model>.onnx, <model>.onnx.json, its model card) from the
# sources folder (read only, never committed), records each voice's licence
# status (FREE, CREDIT, NC, RESEARCH, UNKNOWN, RESERVED: its licence's or its
# base voice's, the more restrictive; ADR 0415), writes pun-<pack name>-<version>.punk3pack
# (pun-voices-starter-1.0.0.punk3pack) with each voice's licence text and a
# README listing the voices with their status and licence, and checks it as
# the app will. The report is printed and written to build-report.txt in the
# output folder.
#
# Run from the repo root (loads the MSVC environment itself):
#   .\scripts\make-voices-pack.ps1                       # VOICES STARTER
#   .\scripts\make-voices-pack.ps1 -Pack english          # tools/voices/packs/english.json
#   .\scripts\make-voices-pack.ps1 -Only en_US-ljspeech-medium     # some voices only
#   .\scripts\make-voices-pack.ps1 -NoPitch             # without measuring each voice's pitch (issue #407)
# By default the sources are ..\voice-sources and the output
# ..\voice-build\<Pack>, beside the repo (both outside it).
#
# Another pack: -Recipes <folder> reads that folder's pack.json (the same
# format as a recipe), wherever the folder is; its output by default
# ..\pack-build-<folder name>, beside the repo.

param(
    [string]$Pack = 'starter',
    [string]$Recipes = '',
    [string]$Sources = '',
    [string]$Out = '',
    [string[]]$Only = @(),
    [switch]$NoBuild,
    [switch]$NoPitch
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
    $recipe = Join-Path $repo ('tools\voices\packs\' + $Pack + '.json')
    if (-not (Test-Path $recipe)) {
        $known = (Get-ChildItem (Join-Path $repo 'tools\voices\packs') -Filter *.json | ForEach-Object { $_.BaseName }) -join ', '
        throw "No recipe tools\voices\packs\$Pack.json (there are: $known)"
    }
    if ($Out -eq '') { $Out = Join-Path $PSScriptRoot ('..\..\voice-build\' + $Pack) }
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
        $toolArgs = @('--pack', $recipe, '--out', $Out)
    }
    $toolArgs += @('--sources', $Sources)
    if ($Only.Count -gt 0) { $toolArgs += @('--only', ($Only -join ',')) }
    if ($NoPitch) { $toolArgs += @('--no-pitch') }
    & $tool @toolArgs
    exit $LASTEXITCODE
} finally {
    Pop-Location
}
