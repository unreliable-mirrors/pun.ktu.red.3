# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Opening sets from the Finder on macOS (issue #344, ADR 0371), checked on a
# built app: its Info.plist declares .punk3, macOS takes the app as the one
# for it, and sets macOS passes to the app open: with the app closed, while it
# starts, while it runs, two at once. `open <file>` is what a double click
# does. About half a minute.
#
#   sh scripts/check-macos-open.sh <pun.ktu.red.3.app>
#
# For GitHub's runners: it registers the app with macOS (LaunchServices) and
# starts and ends it. No audio device (--driver=none), its own settings
# folder. CI's macOS job runs it on the release build, the macOS zip workflow
# on the app out of the zip.

set -eu

if [ $# -ne 1 ] || [ ! -d "$1" ]; then
    echo "usage: sh scripts/check-macos-open.sh <pun.ktu.red.3.app>" >&2
    exit 2
fi

app=$(cd "$1" && pwd -P)
bin="$app/Contents/MacOS/pun.ktu.red.3"
plist="$app/Contents/Info.plist"
type=red.ktu.pun3.set
tmp=$(mktemp -d "${TMPDIR:-/tmp}/pun-open.XXXXXX")
tmp=$(cd "$tmp" && pwd -P)
dir="$tmp/first" # the current run's settings folder

running() { pgrep -f "$bin" > /dev/null; }

stop_app() {
    pkill -f "$bin" || true
    for _ in $(seq 50); do
        running || return 0
        sleep 0.2
    done
    pkill -9 -f "$bin" || true
    sleep 0.5
}

cleanup() {
    stop_app > /dev/null 2>&1 || true
    rm -rf "$tmp"
}
trap cleanup EXIT

fail() {
    echo "check-macos-open: $*" >&2
    for log in "$tmp"/*/pun.ktu.red.3.log; do
        [ -f "$log" ] || continue
        echo "--- $log" >&2
        cat "$log" >&2
        cat "$(dirname "$log")/recent-sets.txt" >&2 || true
    done
    exit 1
}

if running; then
    echo "check-macos-open: the app is already running: $bin" >&2
    trap 'rm -rf "$tmp"' EXIT
    exit 1
fi

# ---- the Info.plist ---------------------------------------------------------

plutil -lint "$plist"
is() { # <key path> <value>
    got=$(plutil -extract "$1" raw "$plist") || fail "the Info.plist has no $1"
    [ "$got" = "$2" ] || fail "the Info.plist's $1 is \"$got\", not \"$2\""
}
icon=$(plutil -extract CFBundleIconFile raw "$plist")
[ -f "$app/Contents/Resources/$icon" ] || fail "no icon $icon in the app"
is CFBundleDocumentTypes 1
is CFBundleDocumentTypes.0.CFBundleTypeName "pun.ktu.red/3 set"
is CFBundleDocumentTypes.0.CFBundleTypeRole Editor
is CFBundleDocumentTypes.0.CFBundleTypeIconFile "$icon"
is CFBundleDocumentTypes.0.LSHandlerRank Owner
is CFBundleDocumentTypes.0.LSItemContentTypes 1
is CFBundleDocumentTypes.0.LSItemContentTypes.0 "$type"
is UTExportedTypeDeclarations 1
is UTExportedTypeDeclarations.0.UTTypeIdentifier "$type"
is UTExportedTypeDeclarations.0.UTTypeDescription "pun.ktu.red/3 set"
is UTExportedTypeDeclarations.0.UTTypeIconFile "$icon"
is UTExportedTypeDeclarations.0.UTTypeConformsTo 2
is UTExportedTypeDeclarations.0.UTTypeConformsTo.0 public.data
is UTExportedTypeDeclarations.0.UTTypeConformsTo.1 public.content
is "UTExportedTypeDeclarations.0.UTTypeTagSpecification.public\\.filename-extension" 1
is "UTExportedTypeDeclarations.0.UTTypeTagSpecification.public\\.filename-extension.0" punk3
echo "Info.plist: .punk3 is $type, the app its owner"

# ---- punk-render ------------------------------------------------------------

# The command-line renderer inside the bundle (issue #474, ADR 0492): the zip
# puts it there (scripts/make-macos-zip.sh); a plain build's bundle has none.
render="$app/Contents/MacOS/punk-render"
if [ -e "$render" ]; then
    said=$("$render" --version) || fail "punk-render --version failed"
    want="punk-render $(plutil -extract CFBundleShortVersionString raw "$plist")"
    [ "$said" = "$want" ] || fail "punk-render --version says \"$said\", not \"$want\""
    echo "punk-render: $said"
else
    echo "punk-render: not in this bundle (the macOS zip puts it there)"
fi

# ---- macOS's own view -------------------------------------------------------

# The smallest set: a zip with a set.json.
sets="$tmp/My Sets"
mkdir -p "$sets" "$tmp/zip"
printf '{ "format": 1 }\n' > "$tmp/zip/set.json"
(cd "$tmp/zip" && zip -q -X "$tmp/set.zip" set.json)
for name in "Gig 1" "Frühling" 'The 12" mix' "late" "pair a" "pair b"; do
    cp "$tmp/set.zip" "$sets/$name.punk3"
done

/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister -f "$app"
seen=
for _ in $(seq 25); do
    seen=$(osascript -l JavaScript - "$sets/Gig 1.punk3" <<'JXA'
ObjC.import('AppKit')
function run(argv) {
    const ws = $.NSWorkspace.sharedWorkspace
    const url = ws.URLForApplicationToOpenURL($.NSURL.fileURLWithPath(argv[0]))
    const type = ws.typeOfFileError(argv[0], null)
    const archive = ws.typeConformsToType(type, 'public.archive') || ws.typeConformsToType(type, 'public.directory')
    return [ObjC.unwrap(type), archive ? 'an archive' : 'a document',
            ObjC.unwrap(ws.localizedDescriptionForType(type)), url.isNil() ? 'none' : ObjC.unwrap(url.path)].join('|')
}
JXA
    )
    [ "$seen" = "$type|a document|pun.ktu.red/3 set|$app" ] && break
    sleep 0.4
done
echo "macOS: $seen"
[ "$seen" = "$type|a document|pun.ktu.red/3 set|$app" ] || fail "macOS doesn't take the app as .punk3's"

# ---- opening ----------------------------------------------------------------

# The newest of OPEN RECENT (recent-sets.txt, under its header) is the set that
# opened last: the app writes it once a set is open. Its accents as typed here
# (macOS may pass them taken apart).
opened() { # <set's name> <what is checked>
    for _ in $(seq 150); do
        last=$(sed -n 2p "$dir/recent-sets.txt" 2> /dev/null | iconv -f UTF-8-MAC -t UTF-8 || true)
        case $last in
        *"/My Sets/$1.punk3")
            echo "opened: $2"
            return 0
            ;;
        esac
        sleep 0.2
    done
    fail "not opened: $2"
}
one_app() {
    [ "$(pgrep -f "$bin" | wc -l)" -eq 1 ] || fail "not one running app"
}
start() { # <settings folder's name>, then the files
    dir="$tmp/$1"
    shift
    mkdir -p "$dir"
    open "$@" --args --driver=none --settings="$dir/audio-device.xml" --sets-folder="$sets"
}

start first "$sets/Gig 1.punk3"
opened "Gig 1" "a set with the app closed"
open "$sets/Frühling.punk3"
opened "Frühling" "a set while the app runs"
open "$sets/The 12\" mix.punk3"
opened 'The 12" mix' "a set with a quote in its name"
open "$sets/pair a.punk3" "$sets/pair b.punk3"
for _ in $(seq 50); do
    grep -q "OTHER FILE IGNORED" "$dir/pun.ktu.red.3.log" && break
    sleep 0.2
done
line=$(tr -d '\r' < "$dir/pun.ktu.red.3.log" | grep "OTHER FILE IGNORED") || # the log's lines end in CR LF
    fail "two sets at once: the second wasn't said to be ignored"
case $line in
*"/pair a.punk3 (1 OTHER FILE IGNORED)") opened "pair a" "two sets at once, the first" ;;
*"/pair b.punk3 (1 OTHER FILE IGNORED)") opened "pair b" "two sets at once, the first macOS passed (the second named)" ;;
*) fail "two sets at once: $line" ;;
esac
one_app
grep "from outside\|another start" "$dir/pun.ktu.red.3.log"
stop_app

# A second set right after the first, before the app's window: both reach it,
# the last stays open.
start second "$sets/Gig 1.punk3"
open "$sets/late.punk3"
opened late "a second set while the app starts"
one_app
if grep -q "BUSY" "$dir/pun.ktu.red.3.log"; then fail "a set was turned away"; fi
grep "from outside\|another start\|still starting\|window shown" "$dir/pun.ktu.red.3.log"
stop_app

# Another start by hand (not through macOS) hands its set over (ADR 0373).
dir="$tmp/third"
mkdir -p "$dir"
"$bin" --instance-id=check --driver=none --settings="$dir/audio-device.xml" &
for _ in $(seq 100); do
    grep -qs "window painted" "$dir/pun.ktu.red.3.log" && break
    sleep 0.2
done
(cd "$sets" && "$bin" --instance-id=check --driver=none --settings="$dir/audio-device.xml" "Gig 1.punk3")
opened "Gig 1" "a set named on a second start's command line"
one_app
stop_app
wait 2> /dev/null || true

echo "check-macos-open: passed"
