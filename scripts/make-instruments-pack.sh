#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# The Linux and macOS counterpart of make-instruments-pack.ps1 (ADR 0311),
# with the same arguments. Builds the BASIC INSTRUMENTS pack (issue #247,
# ADR 0285, 0289, 0294; CC0-1.0): the make_instruments_pack tool (the release
# preset of this host: linux-release, or macos-release on a Mac) reads
# tools/instruments/instruments-pack.json and its recipes, picks and
# processes the samples from the CC0 sources (read only, never committed),
# writes each instrument's .punk3sound and pun-basic-instruments-<version>.punk3pack,
# and checks every instrument by rendering it. The report is printed and
# written to build-report.txt in the output folder.
#
# Run from the repo root:
#   ./scripts/make-instruments-pack.sh
#   ./scripts/make-instruments-pack.sh -Only grand-piano,upright   # some instruments only
#   ./scripts/make-instruments-pack.sh -Demo                       # also a short WAV of each to listen to
# By default the sources are ../instrument-sources and the output
# ../instrument-build, beside the repo (both outside it).
#
# Another pack (issue #254, ADR 0297): -Recipes <folder> reads that folder's
# pack.json and its recipes, wherever the folder is (a private repo's too):
#   ./scripts/make-instruments-pack.sh -Recipes ../pun.ktu.red.3-packs/lofi -Demo
#   ./scripts/make-instruments-pack.sh -Recipes tools/instruments/examples/synth-demo
# Its name, version, credits, README and licence come from its pack.json. Its
# sources are -Sources if given, else its pack.json's "sources" (beside it),
# else none (synthesized sounds only); its output by default
# ../pack-build-<folder name>, beside the repo.
#
# Options (case does not matter, as in PowerShell; --recipes etc. work too):
#   -Recipes <folder>  -Sources <folder>  -Out <folder>  -Only <a,b,...>
#   -Demo  -NoBuild

set -eu

fail() {
    echo "make-instruments-pack: $*" >&2
    exit 1
}

# An absolute path with . and .. resolved, without needing it to exist.
abspath() {
    case $1 in
        /*) p=$1 ;;
        *) p=$PWD/$1 ;;
    esac
    printf '%s\n' "$p" | awk -F/ '{
        n = 0
        for (i = 1; i <= NF; i++) {
            if ($i == "" || $i == ".") continue
            if ($i == "..") { if (n > 0) n--; continue }
            s[++n] = $i
        }
        out = ""
        for (i = 1; i <= n; i++) out = out "/" s[i]
        print (out == "" ? "/" : out)
    }'
}

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
repo=$(CDPATH= cd -- "$script_dir/.." && pwd)

recipes=''
sources=''
out=''
only=''
demo=0
nobuild=0
while [ $# -gt 0 ]; do
    opt=$(printf '%s' "$1" | sed 's/^--*//' | tr '[:upper:]' '[:lower:]')
    case $opt in
        recipes|sources|out|only)
            [ $# -ge 2 ] || fail "$1 needs a value"
            case $opt in
                recipes) recipes=$2 ;;
                sources) sources=$2 ;;
                out) out=$2 ;;
                only) only=$2 ;;
            esac
            shift 2
            if [ "$opt" = only ]; then
                # -Only a,b or -Only a b (PowerShell's array forms).
                while [ $# -gt 0 ]; do
                    case $1 in -*) break ;; esac
                    only="$only,$1"
                    shift
                done
            fi
            ;;
        demo) demo=1; shift ;;
        nobuild|no-build) nobuild=1; shift ;;
        h|help)
            sed -n '5,33p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *) fail "unknown argument: $1" ;;
    esac
done

if [ -n "$recipes" ]; then
    recipes=$(abspath "$recipes")
    [ -f "$recipes/pack.json" ] || fail "No pack.json in $recipes"
    [ -n "$out" ] || out="$repo/../pack-build-$(basename -- "$recipes")"
else
    [ -n "$sources" ] || sources="$repo/../instrument-sources"
    [ -n "$out" ] || out="$repo/../instrument-build"
fi
if [ -n "$sources" ]; then
    sources=$(abspath "$sources")
    [ -e "$sources" ] || fail "No sources at $sources (for BASIC INSTRUMENTS: the CC0 sample libraries VSCO-2-CE and VCSL)."
fi
out=$(abspath "$out")
case "$out/" in
    "$repo"/*) fail "The output folder must be outside the repo: $out" ;;
esac

case "$(uname -s)" in
    Darwin) preset=macos-release ;;
    *) preset=linux-release ;;
esac

cd "$repo"
if [ "$nobuild" -eq 0 ]; then
    . "$script_dir/dev-env.sh" >/dev/null
    if [ ! -f "build/$preset/build.ninja" ]; then
        cmake --preset "$preset"
    fi
    cmake --build --preset "$preset" --target make_instruments_pack
fi

tool="$repo/build/$preset/tools/make_instruments_pack"
if [ -n "$recipes" ]; then
    set -- --recipes "$recipes" --out "$out"
else
    set -- --pack "$repo/tools/instruments/instruments-pack.json" --out "$out"
fi
[ -z "$sources" ] || set -- "$@" --sources "$sources"
[ -z "$only" ] || set -- "$@" --only "$only"
[ "$demo" -eq 0 ] || set -- "$@" --demo
exec "$tool" "$@"
