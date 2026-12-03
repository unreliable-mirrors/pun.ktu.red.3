#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# The engine's fast tests on Android (issue #275): pushes a tests_fast built
# with the NDK (no JUCE, no app: the engine has no OS code) to the device adb
# sees, runs it there with a Catch2 test spec, and pulls its JUnit report.
#
#   sh scripts/android-engine-tests.sh <tests_fast> <name> <test spec> [<out-dir>]
#
# <name>       release or debug: the folder on the device and the report's
#              name (<out-dir>/tests-<name>.xml, <out-dir>/tests-<name>.txt)
# <test spec>  as on the desktop: '~[slow]' (the fast suite) or
#              '[rt-guard]~[slow]' (the guard tests, debug)
# <out-dir>    default build/android-tests
#
# The whole suite runs in one process (CTest runs each test case in its own
# on the desktop). Temp files go to the test's own folder on the device
# (TMPDIR; Android has no /tmp). Exit: the test run's.

set -eu

exe=${1:?usage: android-engine-tests.sh <tests_fast> <name> <test spec> [<out-dir>]}
name=${2:?name}
spec=${3:?test spec}
out=${4:-build/android-tests}
dir=/data/local/tmp/pun-tests-$name

mkdir -p "$out"
adb shell "rm -rf $dir && mkdir -p $dir/tmp"
adb push "$exe" "$dir/tests_fast" >/dev/null
adb shell "chmod 755 $dir/tests_fast"

echo "== tests_fast ($name) on $(adb shell getprop ro.product.cpu.abi | tr -d '\r'), Android $(adb shell getprop ro.build.version.release | tr -d '\r'): $spec"
status=0
adb shell "cd $dir && TMPDIR=$dir/tmp ./tests_fast '$spec' --durations no -r console -r junit::out=$dir/tests.xml" \
    > "$out/tests-$name.txt" 2>&1 || status=$?
tr -d '\r' < "$out/tests-$name.txt" | tail -n 60
adb pull "$dir/tests.xml" "$out/tests-$name.xml" >/dev/null 2>&1 || echo "(no JUnit report)"
adb shell "rm -rf $dir" || true
echo "tests_fast ($name): exit $status"
exit $status
