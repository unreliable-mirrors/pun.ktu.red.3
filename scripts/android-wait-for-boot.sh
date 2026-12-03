#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Waits until the device adb sees (CI: the emulator that
# .github/actions/start-android-emulator started) has booted, then turns the
# animations off and dismisses the lock screen (issue #275).
#
#   sh scripts/android-wait-for-boot.sh [<seconds>]
#
# <seconds>  how long to wait at most, default 600. Exit 1 if it hasn't
#            booted by then.

set -eu

limit=${1:-600}
start=$(date +%s)

timeout "$limit" adb wait-for-device
until [ "$(adb shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" = 1 ]; do
    if [ $(($(date +%s) - start)) -ge "$limit" ]; then
        echo "The device hasn't booted in $limit s."
        exit 1
    fi
    sleep 2
done

adb shell settings put global window_animation_scale 0
adb shell settings put global transition_animation_scale 0
adb shell settings put global animator_duration_scale 0
adb shell wm dismiss-keyguard || true
adb shell input keyevent 82 || true
echo "Booted (waited $(($(date +%s) - start)) s)."
