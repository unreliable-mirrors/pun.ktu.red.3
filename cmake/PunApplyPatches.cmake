# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Applies pinned patches to a fetched dependency (a FetchContent PATCH_COMMAND;
# issue #9, ADR 0027). Script mode:
#
#   cmake -DPATCH_FILES=<a|b|...> -DPATCHED_FILES=<x|y|...> [-DPATCH_HASH=<hash>]
#         -P PunApplyPatches.cmake
#
# run in the dependency's source directory. PATCHED_FILES are the files the
# patches touch (relative to the source directory). The first run keeps a
# pristine copy of each as <file>.pun-orig; every run restores those copies
# and applies every patch in order, so the step is safe to re-run (a
# re-configure, or a changed patch list: PATCH_HASH, the patches' hash, is in
# the command line only so that a change to a patch re-runs the step).
#
# Uses `git apply` (git is needed to build anyway; no Python on the build
# machines). Line endings are kept as they are (core.autocrlf off).

if(NOT PATCH_FILES OR NOT PATCHED_FILES)
    message(FATAL_ERROR "PunApplyPatches: PATCH_FILES and PATCHED_FILES are required")
endif()

# Lists may be passed with "|" between items (a ";" would split the
# PATCH_COMMAND's arguments).
string(REPLACE "|" ";" PATCH_FILES "${PATCH_FILES}")
string(REPLACE "|" ";" PATCHED_FILES "${PATCHED_FILES}")

find_package(Git REQUIRED)

foreach(file IN LISTS PATCHED_FILES)
    if(NOT EXISTS "${file}.pun-orig")
        file(COPY_FILE "${file}" "${file}.pun-orig")
    endif()
    file(COPY_FILE "${file}.pun-orig" "${file}")
endforeach()

foreach(patch IN LISTS PATCH_FILES)
    # --unsafe-paths / --directory are not needed: the patches name files
    # relative to the source directory, which is the working directory. When
    # the build tree is inside a git work tree, git apply resolves paths from
    # the current directory all the same.
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -c core.autocrlf=false apply --whitespace=nowarn "${patch}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "PunApplyPatches: ${patch} did not apply:\n${out}${err}")
    endif()
    get_filename_component(name "${patch}" NAME)
    message(STATUS "Applied ${name}")
endforeach()
