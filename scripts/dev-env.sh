# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# The Linux and macOS counterpart of dev-env.ps1 (ADR 0311). There is no
# environment to load there: the compiler, CMake and Ninja are on PATH. This
# only checks that the tools are there, and names what is missing.
#
# Source it (or run it) from the repo root, then use the presets:
#
#   . ./scripts/dev-env.sh
#   cmake --preset linux-release          # also: linux-debug, linux-dist
#   cmake --build --preset linux-release
#   ctest --preset linux-release -L fast
#   ctest --preset linux-debug -L rt-guard
#
# On a Mac the presets are macos-debug, macos-release and macos-dist.
#
# On Linux it also checks, through pkg-config, the system packages JUCE
# builds against (README: "Building (Linux, GCC)"). Safe to run twice; it
# changes nothing in the calling shell but the exit status.

pun_dev_env_check() {
    pun_missing=''
    case "$(uname -s)" in
        Linux) pun_tools='cmake ninja gcc g++ pkg-config' ;;
        Darwin) pun_tools='cmake ninja clang clang++' ;;
        *) pun_tools='cmake ninja' ;;
    esac
    for pun_tool in $pun_tools; do
        command -v "$pun_tool" >/dev/null 2>&1 || pun_missing="$pun_missing $pun_tool"
    done
    if [ -n "$pun_missing" ]; then
        echo "dev-env: not on PATH:$pun_missing" >&2
        return 1
    fi

    # CMake 3.25 or newer (the presets are version 6).
    pun_cmake_version=$(cmake --version | sed -n 's/^cmake version \([0-9][0-9]*\.[0-9][0-9]*\).*/\1/p')
    pun_major=${pun_cmake_version%%.*}
    pun_minor=${pun_cmake_version#*.}
    if [ -z "$pun_cmake_version" ] || [ "$pun_major" -lt 3 ] ||
        { [ "$pun_major" -eq 3 ] && [ "$pun_minor" -lt 25 ]; }; then
        echo "dev-env: CMake 3.25 or newer needed, found '${pun_cmake_version:-unknown}'." >&2
        return 1
    fi

    if [ "$(uname -s)" = Linux ]; then
        # JUCE's system libraries (jack is optional and not checked).
        for pun_pkg in alsa x11 xrandr xinerama xcursor xext freetype2 fontconfig gl libcurl; do
            pkg-config --exists "$pun_pkg" 2>/dev/null || pun_missing="$pun_missing $pun_pkg"
        done
        if [ -n "$pun_missing" ]; then
            echo "dev-env: pkg-config can't find:$pun_missing (see the README for the apt packages)." >&2
            return 1
        fi
    fi

    echo "dev-env: $(uname -s) tools found (cmake $pun_cmake_version, ninja $(ninja --version))."
}

pun_dev_env_status=0
pun_dev_env_check || pun_dev_env_status=$?
unset pun_missing pun_tools pun_tool pun_pkg pun_cmake_version pun_major pun_minor
unset -f pun_dev_env_check
# 'return' when sourced, 'exit' when run as a script.
if [ "$pun_dev_env_status" -ne 0 ]; then
    unset pun_dev_env_status
    return 1 2>/dev/null || exit 1
fi
unset pun_dev_env_status
