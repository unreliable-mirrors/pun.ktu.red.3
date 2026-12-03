#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# The Android smoke test (issue #275): installs an APK on the device adb
# sees (CI: an x86_64 tablet emulator), starts the app, waits until it has
# drawn, takes a screenshot, and checks that the app is still running, has
# the focus, and that the log has no crash from it.
#
#   sh scripts/android-smoke.sh <apk> [<out-dir>]
#
# <out-dir>  default build/android-smoke: screenshot.png (the frame after it
#            drew), screenshot-later.png (once more after the app has run a
#            while), logcat.txt (the whole log from the launch on) and
#            crash.txt (the lines that failed the check, if any).
#
# Exit 0 when the app started cleanly. Needs adb on PATH and, for the
# "has drawn" check, ImageMagick's identify on the host.

set -eu

apk=${1:?usage: android-smoke.sh <apk> [<out-dir>]}
out=${2:-build/android-smoke}
package=red.ktu.pun3
# How long the app keeps running after its first frame before the second
# look: its audio and housekeeping threads, the frame's timers.
run_seconds=${PUN_SMOKE_RUN_SECONDS:-20}

mkdir -p "$out"
rm -f "$out/screenshot.png" "$out/screenshot-later.png" "$out/logcat.txt" "$out/crash.txt"

failed=0
fail() {
    echo "SMOKE FAIL: $*"
    failed=1
}

# The number of distinct colours in a PNG: 1 for a blank screen, thousands
# for the frame (text, gradients, the visuals).
colours() {
    identify -format '%k' "$1" 2>/dev/null || echo 0
}

screenshot() {
    adb exec-out screencap -p > "$1"
}

has_focus() {
    adb shell dumpsys window | tr -d '\r' | grep -q "mCurrentFocus=.*$package"
}

echo "== Device"
adb shell getprop ro.build.version.release | tr -d '\r' | sed 's/^/Android /'
adb shell getprop ro.product.cpu.abi | tr -d '\r' | sed 's/^/ABI /'
adb shell wm size | tr -d '\r'
adb shell wm density | tr -d '\r'

echo "== Install $apk"
adb uninstall "$package" >/dev/null 2>&1 || true
adb install -r -g "$apk"

echo "== Launch"
adb logcat -c
# The launcher activity, as the home screen starts it.
component=$(adb shell cmd package resolve-activity --brief -a android.intent.action.MAIN \
    -c android.intent.category.LAUNCHER "$package" | tr -d '\r' | tail -n 1)
echo "launcher activity: $component"
adb shell am start -W -n "$component" | tr -d '\r'

# Drawn: ActivityTaskManager logs "Displayed <package>/<activity>" once the
# first frame is on screen; then the frame must have more than a flat
# colour (JUCE's OpenGL frame draws after the window is shown).
echo "== Waiting for the first frame"
displayed=0
i=0
while [ $i -lt 60 ]; do
    if adb logcat -d -s ActivityTaskManager:I | grep -q "Displayed $package/"; then
        displayed=1
        break
    fi
    sleep 1
    i=$((i + 1))
done
if [ $displayed -eq 1 ]; then
    adb logcat -d -s ActivityTaskManager:I | grep "Displayed $package/" | tr -d '\r'
else
    fail "no \"Displayed $package/...\" in the log after 60 s"
fi

drawn=0
i=0
while [ $i -lt 30 ]; do
    # The app's window in front (the home screen has colours too).
    if has_focus; then
        screenshot "$out/screenshot.png"
        n=$(colours "$out/screenshot.png")
        echo "screenshot after $((i * 2)) s: $n colours"
        if [ "$n" -ge 256 ]; then
            drawn=1
            break
        fi
    else
        echo "after $((i * 2)) s: the app's window isn't in front"
    fi
    sleep 2
    i=$((i + 1))
done
# One more after the frame has settled (fonts, the visuals' first frames).
sleep 3
screenshot "$out/screenshot.png"
echo "screenshot: $(colours "$out/screenshot.png") colours, $(identify -format '%wx%h' "$out/screenshot.png" 2>/dev/null)"
[ $drawn -eq 1 ] || fail "the app didn't draw its frame in 60 s (not in front, or fewer than 256 colours)"

echo "== Running for $run_seconds s"
sleep "$run_seconds"
screenshot "$out/screenshot-later.png"
echo "screenshot later: $(colours "$out/screenshot-later.png") colours"

pid=$(adb shell pidof "$package" | tr -d '\r' || true)
if [ -n "$pid" ]; then
    echo "process: $package, pid $pid"
else
    fail "$package isn't running"
fi

focus=$(adb shell dumpsys window | tr -d '\r' | grep -E 'mCurrentFocus|mFocusedApp' || true)
echo "$focus"
echo "$focus" | grep -q "mCurrentFocus=.*$package" || fail "the app's window doesn't have the focus (a dialog, or another app, is in front)"

adb logcat -d -v threadtime > "$out/logcat.txt"

# A crash: a Java exception that ends the process, a native signal or abort
# in the app's process (its tombstone names it), JUCE's assertions breaking
# into the (absent) debugger, an ANR, or the system reporting it died.
grep -E "Process: $package|Fatal signal.*\($package\)|>>> $package <<<|ANR in $package|Process $package .*has died|libjuce_jni.*(abort|Abort|SIGSEGV|SIGABRT)|$package.*(SIGSEGV|SIGABRT|SIGILL|SIGTRAP)" \
    "$out/logcat.txt" > "$out/crash.txt" || true
if [ -s "$out/crash.txt" ]; then
    fail "the log has a crash:"
    cat "$out/crash.txt"
else
    rm -f "$out/crash.txt"
fi

# Any other process's crash, for information only (the system image's own
# services sometimes log one while booting).
other=$(grep -cE "FATAL EXCEPTION|Fatal signal" "$out/logcat.txt" || true)
echo "crash lines from any process: $other"

# The app's own lines (JUCE's DBG and the app's log go to the "JUCE" tag).
echo "== The app's log"
if [ -n "$pid" ]; then
    grep -E "^[0-9-]+ [0-9:.]+ +$pid " "$out/logcat.txt" | grep -vE " (V|D) (OpenGLRenderer|EGL_emulation|HostConnection|gralloc|eglCodecCommon|Gralloc4)" | tail -n 80 || true
fi

echo "== Quit"
adb shell am force-stop "$package"

if [ $failed -ne 0 ]; then
    echo "The smoke test failed."
    exit 1
fi
echo "The smoke test passed: the app started, drew its frame and ran for $run_seconds s without a crash."
