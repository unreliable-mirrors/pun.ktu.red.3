# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Checks that an AppImage, or the AppDir one is made from, opens sets
# (.punk3; issue #345, ADR 0371): its desktop entry, its MIME type, and
# --register-files / --unregister-files; and that it runs punk-render (issue
# #474): AppImage punk-render --version. scripts/make-appimage.sh runs it on
# what it made.
#
#   sh scripts/check-appimage.sh <file.AppImage | AppDir>
#
# Everything is registered in a temporary folder (HOME and the XDG folders
# point there), never for the user. Nothing plays and no window opens: the
# app itself isn't started. desktop-file-validate, update-mime-database and
# gio check it as a desktop would, where they are installed; what is missing
# is said.

set -eu

[ $# -eq 1 ] || { echo "usage: sh scripts/check-appimage.sh <file.AppImage | AppDir>" >&2; exit 2; }

name=pun.ktu.red.3
type=application/x-punk3
given=$(realpath "$1")
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

fail() {
    echo "check-appimage: $*" >&2
    exit 1
}
has() {
    command -v "$1" > /dev/null || { echo "check-appimage: no $1 here: not checked with it"; return 1; }
}
same() {
    [ "$2" = "$3" ] || fail "$1: expected [$2], got [$3]"
}

if [ -d "$given" ]; then
    appdir=$given
else
    (cd "$tmp" && "$given" --appimage-extract > /dev/null) || fail "can't unpack $given"
    appdir="$tmp/squashfs-root"
fi

# The files.
entry="$appdir/$name.desktop"
xml="$appdir/usr/share/mime/packages/$name.xml"
for f in "$appdir/AppRun" "$appdir/usr/bin/$name" "$appdir/usr/bin/punk-render" "$appdir/usr/share/$name/register-files.sh"; do
    [ -x "$f" ] || fail "missing, or can't be run: ${f#"$appdir/"}"
done
for f in "$entry" "$xml" "$appdir/usr/share/icons/hicolor/256x256/apps/$name.png"; do
    [ -f "$f" ] || fail "missing: ${f#"$appdir/"}"
done
cmp -s "$entry" "$appdir/usr/share/applications/$name.desktop" || fail "the two desktop entries differ"

# The desktop entry says it opens the type the XML defines, one file a time.
grep -qx "Exec=$name %f" "$entry" || fail "the desktop entry's Exec takes no file"
grep -qx "MimeType=$type;" "$entry" || fail "the desktop entry's MimeType isn't $type"
grep -q "<mime-type type=\"$type\">" "$xml" || fail "the MIME file doesn't define $type"
grep -q '<glob pattern="\*\.punk3"/>' "$xml" || fail "the MIME file doesn't know *.punk3"
if has desktop-file-validate; then
    desktop-file-validate "$entry" || fail "desktop-file-validate"
fi

# punk-render through AppRun (issue #474, ADR 0492): a first argument
# punk-render runs it with the rest; its output, errors and exit status come
# back as they are. $1: how it is started (AppRun, or the AppImage).
check_render() {
    said=$("$@" punk-render --version) || fail "$* punk-render --version failed"
    printf '%s\n' "$said" | grep -Eqx 'punk-render [0-9]+\.[0-9]+\.[0-9]+' ||
        fail "$* punk-render --version says [$said]"
    status=0
    "$@" punk-render --no-such-option > "$tmp/render.out" 2> "$tmp/render.err" || status=$?
    same "punk-render's exit status for a bad option" 2 "$status"
    [ -s "$tmp/render.err" ] || fail "punk-render said nothing on stderr for a bad option"
    [ ! -s "$tmp/render.out" ] || fail "punk-render wrote to stdout for a bad option"
    echo "check-appimage: $said, through ${1##*/}"
}
check_render "$appdir/AppRun"

# Registering, in a home of its own: an AppImage in a folder with everything
# a path may have in it. It's a stand-in that notes what it was started
# with, so no app starts.
home="$tmp/home"
XDG_DATA_HOME="$home/.local/share"
export HOME="$home" XDG_DATA_HOME XDG_CONFIG_HOME="$home/.config" XDG_CACHE_HOME="$home/.cache"
mkdir -p "$XDG_DATA_HOME/applications" "$tmp/Müsic 100% \"live\" \$x \`y\` \\z"
echo "[Desktop Entry]" > "$XDG_DATA_HOME/applications/other.desktop"
image="$tmp/Müsic 100% \"live\" \$x \`y\` \\z/pun.AppImage"
printf '#!/bin/sh\nprintf "%%s\\n" "$#" "$@" > "%s.new" && mv "%s.new" "%s"\n' "$tmp/started" "$tmp/started" "$tmp/started" > "$image"
chmod 755 "$image"
(unset APPIMAGE; "$appdir/AppRun" --register-files 2> /dev/null) && fail "registered without an AppImage"
APPIMAGE="$image" "$appdir/AppRun" --register-files || fail "--register-files"

mine="$XDG_DATA_HOME/applications/$name.desktop"
grep -qx "MimeType=$type;" "$mine" || fail "the registered entry has no MimeType"
same "Exec lines" 1 "$(grep -c '^Exec=' "$mine")"
if has desktop-file-validate; then
    desktop-file-validate "$mine" || fail "desktop-file-validate, registered"
fi
if has update-mime-database; then
    grep -q ":$type:\*\.punk3\$" "$XDG_DATA_HOME/mime/globs2" || fail "*.punk3 isn't known after registering"
fi

# As a desktop sees it: a set by its name; by its content only without one;
# other zips as before; and the entry starts the AppImage with the file.
if has update-mime-database && has gio; then
    zip_of() { # the local header of a zip's first, empty entry, its name ($1) 8 long
        printf 'PK\003\004\012\000\000\010\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\010\000\000\000%s' "$1"
    }
    sets="$tmp/My Sätze"
    mkdir -p "$sets"
    zip_of set.json > "$sets/Gig 1.punk3"
    zip_of set.json > "$sets/unnamed"
    zip_of set.json > "$sets/named.zip"
    zip_of set.jso2 > "$sets/another"
    type_of() { gio info -a standard::content-type "$sets/$1" | sed -n 's/.*standard::content-type: //p'; }
    same "a .punk3's type" "$type" "$(type_of "Gig 1.punk3")"
    same "a set without a name's type" "$type" "$(type_of unnamed)"
    same "a .zip's type" application/zip "$(type_of named.zip)"
    same "another zip's type" application/zip "$(type_of another)"

    if gio help launch > /dev/null 2>&1; then
        gio launch "$mine" "$sets/Gig 1.punk3" || fail "gio launch"
        for _ in 1 2 3 4 5 6 7 8 9 10; do
            [ -f "$tmp/started" ] || sleep 0.5
        done
        same "started with" "$(printf '1\n%s' "$sets/Gig 1.punk3")" "$(cat "$tmp/started" 2> /dev/null)"
    fi
fi

# Again (moved, or a newer version), then gone, others' files left alone.
APPIMAGE="$image" "$appdir/AppRun" --register-files > /dev/null 2>&1 || fail "--register-files again"
APPIMAGE="$image" "$appdir/AppRun" --unregister-files || fail "--unregister-files"
left=$(find "$XDG_DATA_HOME" -name "$name*")
[ -z "$left" ] || fail "left after --unregister-files: $left"
[ -f "$XDG_DATA_HOME/applications/other.desktop" ] || fail "--unregister-files took another's file"
if [ -f "$XDG_DATA_HOME/mime/globs2" ] && grep -q punk3 "$XDG_DATA_HOME/mime/globs2"; then
    fail "*.punk3 still known after --unregister-files"
fi

# The AppImage itself passes the option on, and its own path.
if [ ! -d "$given" ]; then
    "$given" --appimage-extract-and-run --register-files || fail "the AppImage's --register-files"
    grep -qxF "TryExec=$given" "$mine" || fail "the registered entry isn't this AppImage's: $(grep TryExec "$mine")"
    # And punk-render: AppImage punk-render --version (without FUSE here).
    check_render "$given" --appimage-extract-and-run
fi
echo "check-appimage: $1 opens sets"
