# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

<#
.SYNOPSIS
  Runs the release render benchmark: quick mode (some row families plus the
  smoke set) or the full run.

.DESCRIPTION
  From the repo root:

    .\scripts\bench.ps1 t16-dist,c+8    # quick: those families + the smoke set
    .\scripts\bench.ps1 smoke           # quick: the smoke set only
    .\scripts\bench.ps1                 # full: every row (about 11 minutes)

  Loads the MSVC environment, builds tests_slow (release), and runs the
  render benchmark test case through ctest with PUN_BENCH_ROWS set to the
  given families (issue #67, tests/slow/render_benchmark_test.cpp). The
  variable is cleared again afterwards, so a later ctest in this shell runs
  every row. The report goes to the console and to
  build/release/tests/render_benchmark.csv (the rows that ran).

  Row families: root, cache, live, c+4, c+8, c+12, c+16, c+24, ab-r, ab-c,
  flt-r, flt-c, t16-r, t16-c, t16-fx, mod16, t16-dist, t16-dist50, t16-lofi, t16-pan, t16-delay, t16-reverb, t16-eq, t16-compfx, t16-gate, t16-chop, t16-comp, t16-x8, master, osc, speech, fm,
  glide, stretch, keymap, keymap-vs, spectrum, blocks, rates, churn, clips, swaps.
#>
param(
    [string[]]$Rows = @()
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'dev-env.ps1')

cmake --build --preset release --target tests_slow
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

$previous = $env:PUN_BENCH_ROWS
try {
    $env:PUN_BENCH_ROWS = ($Rows -join ',')
    ctest --preset release -R '^slow\.render benchmark' -V
    $code = $LASTEXITCODE
} finally {
    $env:PUN_BENCH_ROWS = $previous
}
exit $code
