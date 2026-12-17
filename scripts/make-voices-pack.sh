#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# The Linux and macOS counterpart of make-voices-pack.ps1, with the same
# arguments. Builds a VOICES pack (issue #349, #392; ADR 0413, 0414): the
# make_voices_pack tool (the release preset of this host: linux-release, or
# macos-release on a Mac) reads the recipe tools/voices/packs/<Pack>.json
# (-Pack: starter, the default; one recipe per pack), takes each voice's
# Piper files (<model>.onnx, <model>.onnx.json, its model card) from
# the sources folder (read only, never committed), records each voice's
# licence status (FREE, CREDIT, NC, RESEARCH, UNKNOWN, RESERVED: its
# licence's or its base voice's, the more restrictive; ADR 0415), writes pun-<pack name>-<version>.punk3pack
# (pun-voices-starter-1.0.0.punk3pack) with each voice's licence text and a
# README listing the voices with their status and licence, and checks it as
# the app will. The report is printed and written to build-report.txt in the
# output folder.
#
# Run from the repo root:
#   ./scripts/make-voices-pack.sh                         # VOICES STARTER
#   ./scripts/make-voices-pack.sh -Pack english           # tools/voices/packs/english.json
#   ./scripts/make-voices-pack.sh -Only en_US-ljspeech-medium     # some voices only
#   ./scripts/make-voices-pack.sh -NoPitch                # without measuring each voice's pitch (issue #407)
# By default the sources are ../voice-sources and the output
# ../voice-build/<Pack>, beside the repo (both outside it).
#
# Another pack: -Recipes <folder> reads that folder's pack.json (the same
# format as a recipe), wherever the folder is; its output by default
# ../pack-build-<folder name>, beside the repo.
#
# Options (case does not matter, as in PowerShell; --recipes etc. work too):
#   -Pack <recipe name>  -Recipes <folder>  -Sources <folder>  -Out <folder>  -Only <a,b,...>
#   -NoBuild  -NoPitch

set -eu

fail() {
    echo "make-voices-pack: $*" >&2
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

pack=starter
recipes=''
sources=''
out=''
only=''
nobuild=0
nopitch=0
while [ $# -gt 0 ]; do
    opt=$(printf '%s' "$1" | sed 's/^--*//' | tr '[:upper:]' '[:lower:]')
    case $opt in
        pack|recipes|sources|out|only)
            [ $# -ge 2 ] || fail "$1 needs a value"
            case $opt in
                pack) pack=$2 ;;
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
        nobuild|no-build) nobuild=1; shift ;;
        nopitch|no-pitch) nopitch=1; shift ;;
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
fi
if [ -z "$recipes" ]; then
    recipe="$repo/tools/voices/packs/$pack.json"
    if [ ! -f "$recipe" ]; then
        known=$(cd "$repo/tools/voices/packs" && ls -- *.json | sed 's/\.json$//' | tr '\n' ' ')
        fail "No recipe tools/voices/packs/$pack.json (there are: $known)"
    fi
    [ -n "$out" ] || out="$repo/../voice-build/$pack"
fi
[ -n "$sources" ] || sources="$repo/../voice-sources"
sources=$(abspath "$sources")
[ -e "$sources" ] || fail "No sources at $sources (the Piper voices' .onnx and .onnx.json files)."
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
    cmake --build --preset "$preset" --target make_voices_pack
fi

tool="$repo/build/$preset/tools/make_voices_pack"
if [ -n "$recipes" ]; then
    set -- --recipes "$recipes" --out "$out"
else
    set -- --pack "$recipe" --out "$out"
fi
set -- "$@" --sources "$sources"
[ -z "$only" ] || set -- "$@" --only "$only"
[ "$nopitch" -eq 0 ] || set -- "$@" --no-pitch
exec "$tool" "$@"
