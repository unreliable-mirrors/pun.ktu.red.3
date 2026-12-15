# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Enforces ADR 0001/0002: the engine is plain C++20. It must not link or
# include JUCE, nor anything from platform/, app/ or speech/ (ADR 0374).
#
# pun_check_engine_isolation(<target>) walks the target's link closure
# (LINK_LIBRARIES and INTERFACE_LINK_LIBRARIES, recursively) and the include
# directories of every target in it, and stops the configure with an error if
# it finds JUCE, platform/, app/, speech/, eSpeak NG, LAME or Opus. A second, compile-time guard lives in
# engine/src/isolation_check.cpp and tests/fast/engine_isolation_test.cpp
# (#error if a JUCE, platform or speech header is reachable).

function(pun_check_engine_isolation root)
    set(forbidden_targets platform app juce_modules speech pun::speech speech_render pun::speech_render espeak_ng espeak_ng_files lame_mp3 opus_codec opus_file ogg_pages)
    set(forbidden_dirs
        "${PROJECT_SOURCE_DIR}/platform"
        "${PROJECT_SOURCE_DIR}/app"
        "${PROJECT_SOURCE_DIR}/speech")
    if(DEFINED juce_SOURCE_DIR)
        list(APPEND forbidden_dirs "${juce_SOURCE_DIR}")
    endif()
    if(DEFINED lame_SOURCE_DIR)
        list(APPEND forbidden_dirs "${lame_SOURCE_DIR}")
    endif()
    foreach(dep opus libopusenc libogg)
        if(DEFINED ${dep}_SOURCE_DIR)
            list(APPEND forbidden_dirs "${${dep}_SOURCE_DIR}")
        endif()
    endforeach()
    if(DEFINED espeak-ng_SOURCE_DIR)
        list(APPEND forbidden_dirs "${espeak-ng_SOURCE_DIR}")
    endif()

    set(queue ${root})
    set(seen "")
    while(queue)
        list(POP_FRONT queue current)
        if(current IN_LIST seen OR NOT TARGET "${current}")
            continue()   # already visited, or a plain system library
        endif()
        list(APPEND seen "${current}")

        get_target_property(aliased "${current}" ALIASED_TARGET)
        if(aliased)
            list(APPEND queue "${aliased}")
            continue()
        endif()

        foreach(prop LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
            get_target_property(libs "${current}" ${prop})
            if(NOT libs)
                continue()
            endif()
            foreach(lib IN LISTS libs)
                string(REGEX REPLACE "^\\$<LINK_ONLY:(.*)>$" "\\1" lib "${lib}")
                string(TOLOWER "${lib}" lib_lower)
                if(lib IN_LIST forbidden_targets OR lib_lower MATCHES "juce")
                    message(FATAL_ERROR
                        "'${root}' must not depend on '${lib}' (found via '${current}'). "
                        "The engine is JUCE-free and never depends on platform/, app/ or speech/ (ADR 0001, 0002, 0374).")
                endif()
                list(APPEND queue "${lib}")
            endforeach()
        endforeach()

        foreach(prop INCLUDE_DIRECTORIES INTERFACE_INCLUDE_DIRECTORIES INTERFACE_SYSTEM_INCLUDE_DIRECTORIES)
            get_target_property(dirs "${current}" ${prop})
            if(NOT dirs)
                continue()
            endif()
            foreach(dir IN LISTS dirs)
                string(TOLOWER "${dir}" dir_lower)
                set(bad FALSE)
                if(dir_lower MATCHES "juce")
                    set(bad TRUE)
                endif()
                foreach(forbidden IN LISTS forbidden_dirs)
                    string(FIND "${dir}" "${forbidden}" pos)
                    if(pos GREATER_EQUAL 0)
                        set(bad TRUE)
                    endif()
                endforeach()
                if(bad)
                    message(FATAL_ERROR
                        "'${root}' must not see include directory '${dir}' (on '${current}', ${prop}). "
                        "The engine is JUCE-free and never includes platform/, app/ or speech/ (ADR 0001, 0002, 0374).")
                endif()
            endforeach()
        endforeach()
    endwhile()

    list(LENGTH seen count)
    message(STATUS "Engine isolation check passed (${count} target(s) in '${root}' link closure, no JUCE/platform/app/speech).")
endfunction()
