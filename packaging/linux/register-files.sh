#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# A double click on a .punk3 opens it in this AppImage (issue #345, ADR
# 0371), for a player without a tool that integrates AppImages. Only ever on
# request:
#
#   ./pun.ktu.red.3-<version>-x86_64.AppImage --register-files
#   ./pun.ktu.red.3-<version>-x86_64.AppImage --unregister-files
#
# It writes the desktop entry (with the AppImage's path), the MIME type and
# the icon into this user's $XDG_DATA_HOME (~/.local/share), then refreshes
# the desktop's lists. Unregistering removes those files and nothing else.
# Nothing is set as a default: a program the player chose for sets stays.
# Run it again after moving the AppImage.
#
# AppRun calls it: register-files.sh <option> <AppDir> <AppImage>

set -eu

name=pun.ktu.red.3
option=$1
appdir=$2
image=$3

fail() {
    echo "$name: $*" >&2
    exit 1
}

data=${XDG_DATA_HOME:-}
case "$data" in
    /*) ;;
    *) data=${HOME:?}/.local/share ;; # unset, or relative, which doesn't count
esac
entry="$data/applications/$name.desktop"
type="$data/mime/packages/$name.xml"
icons="$data/icons/hicolor"
sizes="16 24 32 48 256"

# The desktop's lists. Without these tools the desktop reads the files at its
# next chance, or not at all, so it is said.
refresh() {
    missing=
    if ! command -v update-mime-database > /dev/null; then
        missing=" update-mime-database"
    elif [ -d "$data/mime/packages" ]; then
        update-mime-database "$data/mime"
    fi
    if ! command -v update-desktop-database > /dev/null; then
        missing="$missing update-desktop-database"
    elif [ -d "$data/applications" ]; then
        update-desktop-database "$data/applications"
    fi
    if [ -d "$icons" ]; then
        touch "$icons" # a newer folder is read again
        if [ -f "$icons/icon-theme.cache" ] && command -v gtk-update-icon-cache > /dev/null; then
            gtk-update-icon-cache -q -t "$icons" || true
        fi
    fi
    if [ -n "$missing" ]; then
        echo "$name: your desktop may not notice, not found:$missing" >&2
    fi
}

if [ "$option" = --unregister-files ]; then
    rm -f "$entry" "$type"
    for size in $sizes; do
        rm -f "$icons/${size}x$size/apps/$name.png"
    done
    refresh
    echo "$name: .punk3 files are no longer registered"
    exit 0
fi

[ "$option" = --register-files ] || fail "unknown option $option"
[ -n "$image" ] && [ -f "$image" ] || fail "--register-files is for the AppImage"
case "$image" in
    *'
'*) fail "the AppImage's path has a line break in it" ;;
esac

# The path as the desktop entry's Exec wants it: quoted, with \ before
# \ " ` $, then each \ doubled (a string's own escape), and % doubled.
# TryExec is a string only: \ doubled.
exec_path=$(printf '%s\n' "$image" | sed -e 's/[\\"`$]/\\&/g' -e 's/\\/\\\\/g' -e 's/%/%%/g')
try_path=$(printf '%s\n' "$image" | sed -e 's/\\/\\\\/g')
# GNOME looks for the program before it makes %% a % again, so not in that place.
run=
case "$image" in
    *%*) run="env " ;;
esac

mkdir -p "$data/applications" "$data/mime/packages"
{
    grep -v -e '^Exec=' -e '^TryExec=' "$appdir/$name.desktop"
    printf 'Exec=%s"%s" %%f\n' "$run" "$exec_path"
    printf 'TryExec=%s\n' "$try_path" # the AppImage deleted: the entry goes from the menus
} > "$entry.new"
mv -f "$entry.new" "$entry"
cp "$appdir/usr/share/mime/packages/$name.xml" "$type"
for size in $sizes; do
    mkdir -p "$icons/${size}x$size/apps"
    cp "$appdir/usr/share/icons/hicolor/${size}x$size/apps/$name.png" "$icons/${size}x$size/apps/$name.png"
done
refresh
echo "$name: .punk3 files open in $image"
