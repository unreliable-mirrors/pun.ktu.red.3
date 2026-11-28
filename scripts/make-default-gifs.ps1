# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Rebuilds the default visuals GIFs (ADR 0076) from their sources in
# assets/visuals/defaults/: NN-source.<ext> -> NN.gif.
# Limits (ADR 0076): fitted to 512x512, at most 256 frames, looping.
# Needs ffmpeg on PATH (winget install Gyan.FFmpeg). Run from the repo root:
#   .\scripts\make-default-gifs.ps1

$ErrorActionPreference = 'Stop'
$dir = Join-Path $PSScriptRoot '..\assets\visuals\defaults'
$ffmpeg = (Get-Command ffmpeg -ErrorAction Stop).Source

Get-ChildItem $dir -Filter '*-source.*' | ForEach-Object {
    $num = $_.BaseName -replace '-source$', ''
    $out = Join-Path $dir "$num.gif"
    # Fit inside 512x512 without upscaling, keep at most 256 frames, one palette for the whole clip.
    $vf = "scale='min(512,iw)':'min(512,ih)':force_original_aspect_ratio=decrease," +
          "select='lt(n,256)',split[a][b];[a]palettegen=stats_mode=full[p];[b][p]paletteuse=dither=none"
    & $ffmpeg -v error -y -i $_.FullName -vf $vf -loop 0 $out
    Write-Host "$($_.Name) -> $num.gif"
}
