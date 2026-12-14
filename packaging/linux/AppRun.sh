#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# The AppImage's entry point (AppRun; ADR 0317): the app, with the arguments
# as they are. Two of them are the AppImage's own and start no app (issue
# #345): --register-files and --unregister-files (register-files.sh).

here=$(dirname "$(readlink -f "$0")")
case "${1:-}" in
    --register-files | --unregister-files)
        exec sh "$here/usr/share/pun.ktu.red.3/register-files.sh" "$1" "$here" "${APPIMAGE:-}"
        ;;
esac
exec "$here/usr/bin/pun.ktu.red.3" "$@"
