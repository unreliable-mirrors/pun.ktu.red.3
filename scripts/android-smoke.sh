#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# The Android smoke test (issue #275): installs an APK on the device adb
# sees (CI: an x86_64 tablet emulator), starts the app, waits until it has
# drawn, takes a screenshot, and checks that the app is still running, has
# the focus, and that the log has no crash from it; that the frame has text
# and is full screen, and the log no JUCE OpenGL assertion (issue #279).
#
#   sh scripts/android-smoke.sh <apk> [<out-dir>]
#
# <out-dir>  default build/android-smoke: screenshot.png (the frame after it
#            drew), screenshot-later.png (once more after the app has run a
#            while), logcat.txt (the whole log from the launch on),
#            crash.txt (the lines that failed the check, if any),
#            gl-assertions.txt (JUCE's OpenGL assertions, counted, if any),
#            events.txt (what the system did to the app's activity),
#            screenshot-changed.png (after the settings changed) and
#            quit.txt (the log from the back button on).
#
# Then it changes the device's settings under the running app (dark mode,
# theme colours, text size, bold text, display size, language) and checks
# that the app keeps running (issue #310); they go back to Android's
# defaults afterwards. Last it quits the app with the back button, which
# must end it without a crash (issue #314).
#
# Exit 0 when the app started and quit cleanly. Needs adb on PATH and, for the
# screenshots' checks, ImageMagick's identify and convert on the host.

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

# The PNG's width and height ("0 0" when it can't be read).
png_size() {
    identify -format "%w %h" "$1" 2>/dev/null || echo "0 0"
}

# Issue #279. The distinct colours in the top <percent>% of a PNG, full
# width: the frame's top bar when it is full screen. Its tiles' labels are
# antialiased text (hundreds of colours); without text the band holds the
# tiles' borders and a meter (about a dozen, issue #275's screenshots).
band_colours() {
    size=$(png_size "$1")
    w=${size% *}
    h=${size#* }
    convert "$1" -crop "${w}x$((h * $2 / 100))+0+0" +repage -format '%k' info: 2>/dev/null || echo 0
}

# The mean brightness (0-1) of the bottom <percent>% of a PNG: the frame's
# dark bottom strip when it is full screen, Android's light taskbar when not.
bottom_brightness() {
    size=$(png_size "$1")
    w=${size% *}
    h=${size#* }
    band=$((h * $2 / 100))
    convert "$1" -crop "${w}x${band}+0+$((h - band))" +repage -colorspace Gray -format '%[fx:mean]' info: \
        2>/dev/null || echo 1
}

has_focus() {
    adb shell dumpsys window | tr -d '\r' | grep -q "mCurrentFocus=.*$package"
}

# crash_lines <log>. A crash: a Java exception that ends the process, a
# native signal or abort in the app's process (its tombstone names it), JUCE's
# assertions breaking into the (absent) debugger, an ANR, or the system
# reporting it died.
crash_lines() {
    grep -E "Process: $package|Fatal signal.*\($package\)|>>> $package <<<|ANR in $package|Process $package .*has died|libjuce_jni.*(abort|Abort|SIGSEGV|SIGABRT)|$package.*(SIGSEGV|SIGABRT|SIGILL|SIGTRAP)" "$1" || true
}

app_pid() {
    adb shell pidof "$package" | tr -d '\r' || true
}

# What the system did to the app's activity and process (the events log). A
# relaunch's last field is the configuration change it was for
# (ActivityInfo.CONFIG_*, in hex).
app_events() {
    adb logcat -b events -d -v threadtime | tr -d '\r' \
        | grep -E "(wm_(create|relaunch|restart|destroy|finish|on_create|on_destroy)[a-z_]*|am_(proc_start|proc_died|kill|crash|anr)) *:.*($package|android\.app\.Activity)" || true
}

# The configuration the activity runs with.
app_config() {
    adb shell dumpsys activity activities | tr -d '\r' \
        | awk -v p="$package/" '/[*] Hist/ { mine = index($0, p) } mine && !done && /CurrentConfiguration=/ { print; done = 1 }'
}

# change <name> <adb shell command>: the app must take the change and go on
# in the same process. It is started again if it didn't, so that every
# change is tried.
change() {
    old_pid=$(app_pid)
    old_config=$(app_config)
    adb shell "$2" >/dev/null
    sleep 5
    new_pid=$(app_pid)
    new_config=$(app_config)
    # A slow emulator can take longer (the theme colours took 9 s in #314).
    i=0
    while [ $i -lt 25 ] && [ -n "$new_pid" ] && [ "$new_pid" = "$old_pid" ] && [ "$new_config" = "$old_config" ]; do
        sleep 1
        new_pid=$(app_pid)
        new_config=$(app_config)
        i=$((i + 1))
    done
    if [ $i -gt 0 ]; then # it has just changed: the app gets a moment to take it
        sleep 3
        new_pid=$(app_pid)
    fi
    if [ -z "$old_pid" ] || [ "$new_pid" != "$old_pid" ]; then
        fail "$1: the app quit by itself"
        app_events | tail -n 8
        adb shell am start -W -n "$component" >/dev/null
        sleep 5
    elif [ "$new_config" = "$old_config" ]; then
        fail "$1: the activity's configuration didn't change, so nothing was tested"
    else
        echo "$1: still running"
    fi
    echo "$new_config"
}

echo "== Device"
adb shell getprop ro.build.version.release | tr -d '\r' | sed 's/^/Android /'
adb shell getprop ro.product.cpu.abi | tr -d '\r' | sed 's/^/ABI /'
adb shell wm size | tr -d '\r'
adb shell wm density | tr -d '\r'

echo "== Install $apk"
adb uninstall "$package" >/dev/null 2>&1 || true
adb install -r -g "$apk"
# Android shows a one-time "Viewing full screen" notice the first time an app
# goes immersive, and it takes the focus. A player sees it once and taps
# "Got it"; the test marks it as seen so it doesn't stand in front of the app.
adb shell settings put secure immersive_mode_confirmations confirmed

echo "== Launch"
adb logcat -c
adb logcat -b events -G 4M
adb logcat -b events -c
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

# Issue #279: text is drawn (OpenGL ES 3.0 drew none before JUCE's texture
# patch, cmake/patches/juce/), and the frame is immersive (no status bar,
# no taskbar).
text=$(band_colours "$out/screenshot.png" 5)
echo "top bar band (top 5%): $text colours"
[ "$text" -ge 64 ] || fail "no text in the top bar (the top 5% has $text colours, fewer than 64)"
bottom=$(bottom_brightness "$out/screenshot.png" 3)
echo "bottom band (bottom 3%): mean brightness $bottom"
awk -v b="$bottom" 'BEGIN { exit !(b < 0.5) }' || fail "not full screen: the bottom 3% is light ($bottom), Android's taskbar"
echo "system bars:"
adb shell dumpsys window | tr -d '\r' | grep -E "InsetsSource.*(statusBars|navigationBars)|mStatusBar|isStatusBarVisible|mTopIsFullscreen" \
    | sed 's/^ */  /' | head -n 12 || true

echo "== Running for $run_seconds s"
sleep "$run_seconds"
screenshot "$out/screenshot-later.png"
echo "screenshot later: $(colours "$out/screenshot-later.png") colours"

pid=$(app_pid)
if [ -n "$pid" ]; then
    echo "process: $package, pid $pid"
else
    fail "$package isn't running"
fi

focus=$(adb shell dumpsys window | tr -d '\r' | grep -E 'mCurrentFocus|mFocusedApp' || true)
echo "$focus"
echo "$focus" | grep -q "mCurrentFocus=.*$package" || fail "the app's window doesn't have the focus (a dialog, or another app, is in front)"

# Issue #310: a change the manifest's configChanges doesn't list makes the
# system recreate the activity, and JUCE ends the process when its activity
# is destroyed. Android changes some of these by itself (dark mode at
# sunset, the theme colours after a boot or with the wallpaper).
echo "== The device's settings change"
[ -n "$(app_pid)" ] || { adb shell am start -W -n "$component" >/dev/null; sleep 5; }
change "dark mode" "cmd uimode night yes"
change "theme colours" "settings put secure theme_customization_overlay_packages '{\"android.theme.customization.system_palette\":\"B1611C\",\"android.theme.customization.accent_color\":\"B1611C\",\"android.theme.customization.color_source\":\"preset\"}'"
change "text size" "settings put system font_scale 1.3"
change "bold text" "settings put secure font_weight_adjustment 300"
change "display size" "wm density 280"
change "language (right to left)" "cmd locale set-app-locales $package --locales ar-EG"
screenshot "$out/screenshot-changed.png"
n=$(colours "$out/screenshot-changed.png")
echo "screenshot after the changes: $n colours"
[ "$n" -ge 256 ] || fail "the frame isn't drawn after the changes ($n colours)"
adb shell "cmd locale set-app-locales $package --locales ''; wm density reset; settings delete secure font_weight_adjustment; settings put system font_scale 1.0; settings delete secure theme_customization_overlay_packages; cmd uimode night no" >/dev/null || true
sleep 5

adb logcat -d -v threadtime > "$out/logcat.txt"
app_events > "$out/events.txt"

# Issue #310: an exit that nobody asked for and that is no crash.
if grep -E " $package *: System.exit called" "$out/logcat.txt"; then
    fail "the app quit by itself (System.exit, not a crash); the activity's events:"
    cat "$out/events.txt"
fi

crash_lines "$out/logcat.txt" > "$out/crash.txt"
if [ -s "$out/crash.txt" ]; then
    fail "the log has a crash:"
    cat "$out/crash.txt"
else
    rm -f "$out/crash.txt"
fi

# Issue #279: JUCE's OpenGL assertions (debug builds log them): a texture
# that couldn't be made or filled draws nothing.
grep -E "JUCE Assertion failure in juce_OpenGL" "$out/logcat.txt" | sort | uniq -c > "$out/gl-assertions.txt" || true
if [ -s "$out/gl-assertions.txt" ]; then
    fail "JUCE's OpenGL assertions in the log:"
    cat "$out/gl-assertions.txt"
else
    rm -f "$out/gl-assertions.txt"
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

# Issue #314: the back button finishes the activity; JUCE then runs the app's
# shutdown and ends the process with System.exit. A crash on the way gives a
# crash notice after a normal quit. (Not `am force-stop`: it kills the
# process, and none of that runs.)
echo "== Quit"
if [ -n "$(app_pid)" ] && has_focus; then
    adb shell log -t pun-smoke quit
    adb shell input keyevent KEYCODE_BACK
    i=0
    while [ $i -lt 20 ] && [ -n "$(app_pid)" ]; do
        sleep 1
        i=$((i + 1))
    done
    still=$(app_pid)
    sleep 3 # the system's report of a crash comes after the process is gone
    adb logcat -d -v threadtime | tr -d '\r' | sed -n '/ pun-smoke *: quit/,$p' > "$out/quit.txt"
    # "has died" is also what the system logs after a normal exit.
    crash=$(crash_lines "$out/quit.txt" | grep -v "Process $package .*has died" || true)
    if [ -n "$crash" ]; then
        fail "the app crashed while quitting:"
        echo "$crash"
        grep -E " F DEBUG *: +#[0-9]+ pc" "$out/quit.txt" | head -n 40 || true
    elif [ -n "$still" ]; then
        fail "the app is still running 20 s after the back button"
    elif ! grep -E " $package *: System.exit called, status: 0" "$out/quit.txt"; then
        fail "the app ended without its normal exit (no System.exit in the log)"
    else
        echo "quit cleanly"
    fi
else
    fail "the app isn't running in front, so quitting wasn't tested"
fi
adb shell am force-stop "$package"

if [ $failed -ne 0 ]; then
    echo "The smoke test failed."
    exit 1
fi
echo "The smoke test passed: the app started, drew its frame with text, full screen, ran for $run_seconds s and quit without a crash."
