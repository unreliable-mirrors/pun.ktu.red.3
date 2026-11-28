# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Precompiled headers (issue #68, ADR 0085). One PCH per target, per layer,
# so the PCH never widens what a target can see:
#   pun_precompile_std(<target>)    standard library only (engine, offline_render)
#   pun_precompile_tests(<target>)  standard library + Catch2 (tests_fast, tests_slow)
#   pun_precompile_juce(<target>)   standard library + the JUCE modules (platform, app)
#   pun_precompile_juce_tests(<t>)  the JUCE set + Catch2 (tests_platform_fast)
# The engine's PCH holds only standard headers, so the engine still never
# sees JUCE: its include paths are unchanged (the configure-time check) and
# isolation_check.cpp's __has_include guard still runs in every engine build.
#
# A PCH is force-included (/FI) into every source of the target, so a missing
# #include of a header in the PCH does not fail the build. Configure with
# -DPUN_PCH=OFF to build without PCHs and check that each file includes what
# it uses.

set(PUN_PCH_STD
    <algorithm> <array> <atomic> <bit> <cassert> <chrono> <cmath>
    <condition_variable> <cstddef> <cstdint> <cstdio> <cstdlib> <cstring>
    <functional> <limits> <memory> <mutex> <numbers> <span> <stdexcept>
    <stop_token> <string> <string_view> <thread> <type_traits> <utility>
    <vector>)

set(PUN_PCH_CATCH2
    <catch2/catch_test_macros.hpp>
    <catch2/catch_approx.hpp>)

# Only the modules juce_modules links (platform/juce/CMakeLists.txt).
set(PUN_PCH_JUCE
    <juce_core/juce_core.h>
    <juce_events/juce_events.h>
    <juce_audio_basics/juce_audio_basics.h>
    <juce_audio_devices/juce_audio_devices.h>
    <juce_audio_formats/juce_audio_formats.h>
    <juce_gui_basics/juce_gui_basics.h>
    <juce_audio_utils/juce_audio_utils.h>)

function(pun_precompile_std target)
    if(PUN_PCH)
        target_precompile_headers(${target} PRIVATE ${PUN_PCH_STD})
    endif()
endfunction()

function(pun_precompile_tests target)
    if(PUN_PCH)
        target_precompile_headers(${target} PRIVATE ${PUN_PCH_STD} ${PUN_PCH_CATCH2})
    endif()
endfunction()

function(pun_precompile_juce target)
    if(PUN_PCH)
        target_precompile_headers(${target} PRIVATE ${PUN_PCH_STD} ${PUN_PCH_JUCE})
    endif()
endfunction()

function(pun_precompile_juce_tests target)
    if(PUN_PCH)
        target_precompile_headers(${target} PRIVATE ${PUN_PCH_STD} ${PUN_PCH_JUCE} ${PUN_PCH_CATCH2})
    endif()
endfunction()
