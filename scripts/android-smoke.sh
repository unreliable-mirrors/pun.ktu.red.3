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
# Android's own "<app> isn't responding" or "<app> keeps stopping" dialog
# about another process (the launcher or System UI on a slow emulator boot,
# issue #316) takes the focus from the app: the test presses its "Wait"
# ("Close app" for a crash dialog) and looks again; its screen dump is saved
# as system-dialog-<n>.xml. A dialog about the app itself is never dismissed:
# the test fails.
#
# Exit 0 when the app started and quit cleanly. Needs adb on PATH and, for the
# screenshots' checks, ImageMagick's identify and convert on the host.
#
#   sh scripts/android-smoke.sh --self-test
#
# checks the dialog handling against saved dumps
# (scripts/android-smoke-samples/), without a device.

set -eu

package=red.ktu.pun3

# Issue #316. Android's error dialog that has the focus, from `dumpsys
# window` on stdin: "anr <process>" (isn't responding) or "error <process>"
# (keeps stopping); nothing when none has it. The system titles the dialog's
# window "Application Not Responding: <process>" or "Application Error:
# <process>".
system_dialog() {
    tr -d '\r' \
        | sed -n -E 's/.*mCurrentFocus=Window\{[^ ]+ [^ ]+ Application (Not Responding|Error): ([^ }]+).*/\1 \2/p' \
        | sed -e 's/^Not Responding /anr /' -e 's/^Error /error /' | tail -n 1
}

# What to do about a dialog (system_dialog's output): "fail" when it is
# about the app (its process, or one of its own named processes), otherwise
# "tap <button's resource id>": "Wait" for an ANR, "Close app" for a crash.
dialog_action() {
    case "${1#* }" in
        "$package" | "$package":*) echo fail ;;
        *) case "$1" in
               anr\ *) echo "tap android:id/aerr_wait" ;;
               *) echo "tap android:id/aerr_close" ;;
           esac ;;
    esac
}

# The centre ("x y") of the node with resource id $1 in a uiautomator dump on
# stdin; nothing when it has none.
button_centre() {
    tr '>' '\n' | grep -F "resource-id=\"$1\"" | head -n 1 \
        | sed -n 's/.*bounds="\[\([0-9]*\),\([0-9]*\)\]\[\([0-9]*\),\([0-9]*\)\]".*/\1 \2 \3 \4/p' \
        | awk '{ print int(($1 + $3) / 2), int(($2 + $4) / 2) }'
}

# The app's window has the focus, from `dumpsys window` on stdin (an error
# dialog about the app has its name in the title too).
app_focused() {
    tr -d '\r' | grep "mCurrentFocus=" | grep -vE "Application (Not Responding|Error):" | grep -q "mCurrentFocus=.*$package"
}

if [ "${1:-}" = "--self-test" ]; then
    samples=$(dirname "$0")/android-smoke-samples
    errors=0
    expect() { # <what> <got> <expected>
        if [ "$2" = "$3" ]; then
            echo "ok: $1: \"$2\""
        else
            echo "FAIL: $1: \"$2\", expected \"$3\""
            errors=$((errors + 1))
        fi
    }
    check_window() { # <sample> <dialog> <action> <focused: yes|no>
        d=$(system_dialog < "$samples/$1")
        expect "$1 dialog" "$d" "$2"
        expect "$1 dialog (CRLF)" "$(sed 's/$/\r/' "$samples/$1" | system_dialog)" "$2"
        if [ -n "$d" ]; then expect "$1 action" "$(dialog_action "$d")" "$3"; fi
        if app_focused < "$samples/$1"; then f=yes; else f=no; fi
        expect "$1 app focused" "$f" "$4"
    }
    check_window window-no-dialog.txt "" "" yes
    check_window window-launcher-anr.txt "anr com.google.android.apps.nexuslauncher" "tap android:id/aerr_wait" no
    check_window window-systemui-anr.txt "anr com.android.systemui" "tap android:id/aerr_wait" no
    check_window window-launcher-error.txt "error com.google.android.apps.nexuslauncher" "tap android:id/aerr_close" no
    check_window window-app-anr.txt "anr $package" fail no
    expect "a process of the app" "$(dialog_action "anr $package:audio")" fail
    expect "a package that starts like the app's" "$(dialog_action "anr ${package}x")" "tap android:id/aerr_wait"
    expect "ui-launcher-anr.xml Wait" "$(button_centre android:id/aerr_wait < "$samples/ui-launcher-anr.xml")" "1280 884"
    expect "ui-systemui-anr.xml Wait" "$(button_centre android:id/aerr_wait < "$samples/ui-systemui-anr.xml")" "1280 884"
    expect "ui-launcher-error.xml Close app" "$(button_centre android:id/aerr_close < "$samples/ui-launcher-error.xml")" "1280 884"
    expect "ui-launcher-error.xml has no Wait" "$(button_centre android:id/aerr_wait < "$samples/ui-launcher-error.xml")" ""
    expect "ui-app-anr.xml Close app" "$(button_centre android:id/aerr_close < "$samples/ui-app-anr.xml")" "1280 788"
    if [ $errors -ne 0 ]; then
        echo "The self-test failed: $errors check(s)."
        exit 1
    fi
    echo "The self-test passed."
    exit 0
fi

apk=${1:?usage: android-smoke.sh <apk> [<out-dir>] | --self-test}
out=${2:-build/android-smoke}
# How long the app keeps running after its first frame before the second
# look: its audio and housekeeping threads, the frame's timers.
run_seconds=${PUN_SMOKE_RUN_SECONDS:-20}

mkdir -p "$out"
rm -f "$out/screenshot.png" "$out/screenshot-later.png" "$out/logcat.txt" "$out/crash.txt" "$out"/system-dialog-*.xml "$out/app-dialog.xml"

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

# Issue #316. Android's error dialog about another process in front: press
# its button and look again (three times at most). One about the app is
# reported as a failure, once, and left alone.
dialogs_seen=0
own_dialog_reported=0
clear_system_dialogs() {
    sd_try=0
    while [ $sd_try -lt 3 ]; do
        sd_dialog=$(adb shell dumpsys window | system_dialog)
        [ -n "$sd_dialog" ] || return 0
        sd_action=$(dialog_action "$sd_dialog")
        if [ "$sd_action" = fail ]; then
            if [ $own_dialog_reported -eq 0 ]; then
                own_dialog_reported=1
                fail "Android's dialog about the app itself is in front ($sd_dialog): the app isn't responding or crashed"
                adb shell uiautomator dump /sdcard/pun-smoke-ui.xml >/dev/null 2>&1 \
                    && adb exec-out cat /sdcard/pun-smoke-ui.xml > "$out/app-dialog.xml" || true
            fi
            return 0
        fi
        dialogs_seen=$((dialogs_seen + 1))
        sd_dump="$out/system-dialog-$dialogs_seen.xml"
        adb shell uiautomator dump /sdcard/pun-smoke-ui.xml >/dev/null 2>&1 \
            && adb exec-out cat /sdcard/pun-smoke-ui.xml > "$sd_dump" || : > "$sd_dump"
        sd_xy=$(button_centre "${sd_action#tap }" < "$sd_dump")
        case $sd_action in *aerr_wait) sd_button=Wait ;; *) sd_button="Close app" ;; esac
        if [ -n "$sd_xy" ]; then
            echo "Android's own dialog is in front ($sd_dialog), not the app's: pressing \"$sd_button\" at $sd_xy"
            # shellcheck disable=SC2086 # "x y": two arguments
            adb shell input tap $sd_xy
        else
            echo "Android's own dialog is in front ($sd_dialog), not the app's; no \"$sd_button\" button in the screen dump: closing the system dialogs"
            adb shell am broadcast -a android.intent.action.CLOSE_SYSTEM_DIALOGS >/dev/null 2>&1 || true
        fi
        sleep 2
        sd_try=$((sd_try + 1))
    done
    echo "Android's dialog ($sd_dialog) is still in front after 3 tries"
}

has_focus() {
    clear_system_dialogs
    adb shell dumpsys window | app_focused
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
clear_system_dialogs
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
clear_system_dialogs
screenshot "$out/screenshot-later.png"
echo "screenshot later: $(colours "$out/screenshot-later.png") colours"

pid=$(app_pid)
if [ -n "$pid" ]; then
    echo "process: $package, pid $pid"
else
    fail "$package isn't running"
fi

clear_system_dialogs
focus=$(adb shell dumpsys window | tr -d '\r' | grep -E 'mCurrentFocus|mFocusedApp' || true)
echo "$focus"
echo "$focus" | app_focused || fail "the app's window doesn't have the focus (a dialog, or another app, is in front)"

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
clear_system_dialogs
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
