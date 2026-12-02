#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# The Linux and macOS counterpart of bench.ps1 (ADR 0311): runs the release
# render benchmark, quick mode (some row families plus the smoke set) or the
# full run. From the repo root:
#
#   ./scripts/bench.sh t16-dist,c+8     # quick: those families + the smoke set
#   ./scripts/bench.sh t16-dist c+8     #   (the same; spaces or commas)
#   ./scripts/bench.sh smoke            # quick: the smoke set only
#   ./scripts/bench.sh                  # full: every row
#
# Checks the tools (dev-env.sh), configures the release preset of this host
# (linux-release, or macos-release on a Mac) if it isn't yet, builds
# tests_slow, and runs the render benchmark test case through ctest with
# PUN_BENCH_ROWS set to the given families (issue #67,
# tests/slow/render_benchmark_test.cpp), for that ctest only. The report goes
# to the console and to build/<preset>/tests/render_benchmark.csv (the rows
# that ran). The row families are listed in bench.ps1 and the SOP.

set -eu

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
repo=$(CDPATH= cd -- "$script_dir/.." && pwd)
. "$script_dir/dev-env.sh"

case "$(uname -s)" in
    Darwin) preset=macos-release ;;
    *) preset=linux-release ;;
esac

rows=$(printf '%s' "$*" | tr ' ' ',')

cd "$repo"
if [ ! -f "build/$preset/build.ninja" ]; then
    cmake --preset "$preset"
fi
cmake --build --preset "$preset" --target tests_slow

code=0
PUN_BENCH_ROWS=$rows ctest --preset "$preset" -R '^slow\.render benchmark' -V || code=$?
exit "$code"
