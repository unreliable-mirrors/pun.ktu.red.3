# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Compiler settings for our own targets (engine, platform, app, tests).
# Third-party code (JUCE, Catch2) does not get these.

function(pun_target_defaults target)
    target_compile_features(${target} PUBLIC cxx_std_20)

    if(MSVC)
        target_compile_options(${target} PRIVATE
            /W4
            /permissive-
            /utf-8
            /Zc:__cplusplus
            /Zc:preprocessor
            # Headers from SYSTEM include dirs (JUCE, Catch2) don't warn.
            /external:W0
            /external:anglebrackets)
        if(PUN_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        # -Wno-missing-field-initializers (issue #265, ADR 0313): the code
        # leaves an aggregate's trailing members to their default member
        # initializers on purpose (TrackFxAction{kind, slot}, the views, the
        # test fixtures: hundreds of initializers). The warning can't tell
        # that from a forgotten member, and spelling the defaults out at each
        # one would copy the struct's defaults there, so a changed default
        # would no longer reach them. MSVC has no such warning.
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow
            -Wno-missing-field-initializers)
        # -Wno-sign-conversion for Clang (issue #268, ADR 0316): Clang's
        # -Wconversion includes -Wsign-conversion, GCC's doesn't for C++
        # (GCC keeps it a flag of its own). The code is held to the same
        # -Wconversion on both: conversions that change a value (narrowing,
        # float to int, 64 to 32 bits) warn on both; an int index into a
        # vector or a size into a signed count, which GCC and MSVC /W4 pass,
        # doesn't warn on either.
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            target_compile_options(${target} PRIVATE -Wno-sign-conversion)
        endif()
        if(PUN_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()
