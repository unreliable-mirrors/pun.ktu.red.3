# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Third-party dependencies, fetched at configure time and pinned by tag + hash.
#
# Release tarballs (not git clones): one ~23 MB download for JUCE instead of a
# full clone, verified by SHA-256, and no submodule step in a fresh checkout.
# To bump a version: change the tag and the hash together.

include(FetchContent)

if(PUN_BUILD_APP)
    FetchContent_Declare(juce
        URL https://github.com/juce-framework/JUCE/archive/refs/tags/8.0.15.tar.gz
        URL_HASH SHA256=0eafd736286c6e7bb6958d79fce18d42cb654b8e231890d327b7cece379bd156
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SYSTEM)
    FetchContent_MakeAvailable(juce)
endif()

if(PUN_BUILD_TESTS)
    FetchContent_Declare(Catch2
        URL https://github.com/catchorg/Catch2/archive/refs/tags/v3.16.1.tar.gz
        URL_HASH SHA256=d16bd1b8b2364918bd472cb216394acb93bde6784890df0d91bccfb3f28d777d
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SYSTEM)
    set(CATCH_INSTALL_DOCS OFF CACHE BOOL "" FORCE)
    set(CATCH_INSTALL_EXTRAS OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(Catch2)
    list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")
endif()

# Signalsmith Stretch (MIT): the pitch shifter (ADR 0002, 0024, 0027; issue
# #9), for the pitch cache's renders and the live shifters. Header-only; the
# engine uses it in one source file (engine/src/pitch_shifter.cpp). It needs
# Signalsmith Linear (MIT, its FFT and STFT), declared first so Stretch's own
# CMakeLists doesn't git-clone it. Both are JUCE-free, so the engine may link
# them.
#
# Stretch 1.4.0 is off pitch by up to ~70 cents. The proposed fixes from
# upstream issues #31, #32 and #33 (unmerged) are applied in a patch step:
# cmake/patches/signalsmith-stretch/, applied in order by PunApplyPatches.cmake.
FetchContent_Declare(signalsmith-linear
    URL https://github.com/Signalsmith-Audio/linear/archive/refs/tags/0.6.4.tar.gz
    URL_HASH SHA256=2cb10d84b96c626255ab46c4aa4c80f64ae532be487063cff6a08903c1445a56
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SYSTEM)
file(GLOB pun_stretch_patches "${CMAKE_CURRENT_LIST_DIR}/patches/signalsmith-stretch/*.patch")
list(SORT pun_stretch_patches)
set(pun_stretch_patch_hash "")
foreach(patch IN LISTS pun_stretch_patches)
    file(SHA256 "${patch}" hash)
    string(APPEND pun_stretch_patch_hash "${hash}")
endforeach()
string(SHA256 pun_stretch_patch_hash "${pun_stretch_patch_hash}")
string(REPLACE ";" "|" pun_stretch_patch_list "${pun_stretch_patches}")
FetchContent_Declare(signalsmith-stretch
    URL https://github.com/Signalsmith-Audio/signalsmith-stretch/archive/refs/tags/1.4.0.tar.gz
    URL_HASH SHA256=077235709ecf2a358545e3ca7bdf32859f70f5c9afb4493e078bd753c9aff284
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    PATCH_COMMAND "${CMAKE_COMMAND}"
        "-DPATCH_FILES=${pun_stretch_patch_list}"
        -DPATCHED_FILES=signalsmith-stretch.h
        -DPATCH_HASH=${pun_stretch_patch_hash}
        -P "${CMAKE_CURRENT_LIST_DIR}/PunApplyPatches.cmake"
    SYSTEM)
FetchContent_MakeAvailable(signalsmith-linear signalsmith-stretch)
