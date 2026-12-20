#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# The AppImage's entry point (AppRun; ADR 0317): the app, with the arguments
# as they are. Two of them are the AppImage's own and start no app (issue
# #345): --register-files and --unregister-files (register-files.sh). A
# first argument punk-render runs the command-line renderer instead (issue
# #474, ADR 0492), with the rest of the arguments:
#
#   pun.ktu.red.3-x86_64.AppImage punk-render song.punk3
#
# exec: its input, output, errors and exit status are the caller's own.

here=$(dirname "$(readlink -f "$0")")
case "${1:-}" in
    --register-files | --unregister-files)
        exec sh "$here/usr/share/pun.ktu.red.3/register-files.sh" "$1" "$here" "${APPIMAGE:-}"
        ;;
    punk-render)
        shift
        exec "$here/usr/bin/punk-render" "$@"
        ;;
esac
exec "$here/usr/bin/pun.ktu.red.3" "$@"
