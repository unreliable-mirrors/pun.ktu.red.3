# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Third-party dependencies, fetched at configure time and pinned by tag + hash.
#
# Release tarballs (not git clones): one ~23 MB download for JUCE instead of a
# full clone, verified by SHA-256, and no submodule step in a fresh checkout.
# To bump a version: change the tag and the hash together.

include(FetchContent)

# A list of patches (sorted by name), their combined hash (a changed patch
# re-runs the patch step) and the list as one argument ("|" between items).
function(pun_patch_list dir out_list out_hash)
    file(GLOB patches "${dir}/*.patch")
    list(SORT patches)
    set(hash "")
    foreach(patch IN LISTS patches)
        file(SHA256 "${patch}" one)
        string(APPEND hash "${one}")
    endforeach()
    string(SHA256 hash "${hash}")
    string(REPLACE ";" "|" list "${patches}")
    set(${out_list} "${list}" PARENT_SCOPE)
    set(${out_hash} "${hash}" PARENT_SCOPE)
endfunction()

# JUCE 8.0.15 with cmake/patches/juce/ applied in order (issue #279: textures
# on OpenGL ES 3.0). The Android build passes its own download as
# FETCHCONTENT_SOURCE_DIR_JUCE, which skips this patch step: Gradle applies
# the same patches when it unpacks JUCE (android/app/build.gradle), and the
# check below fails the configure if they are missing.
if(PUN_BUILD_APP)
    pun_patch_list("${CMAKE_CURRENT_LIST_DIR}/patches/juce" pun_juce_patch_list pun_juce_patch_hash)
    FetchContent_Declare(juce
        URL https://github.com/juce-framework/JUCE/archive/refs/tags/8.0.15.tar.gz
        URL_HASH SHA256=0eafd736286c6e7bb6958d79fce18d42cb654b8e231890d327b7cece379bd156
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        PATCH_COMMAND "${CMAKE_COMMAND}"
            "-DPATCH_FILES=${pun_juce_patch_list}"
            "-DPATCHED_FILES=modules/juce_opengl/opengl/juce_OpenGLFrameBuffer.cpp|modules/juce_opengl/opengl/juce_OpenGLTexture.cpp"
            -DPATCH_HASH=${pun_juce_patch_hash}
            -P "${CMAKE_CURRENT_LIST_DIR}/PunApplyPatches.cmake"
        SYSTEM)
    FetchContent_MakeAvailable(juce)
    file(READ "${juce_SOURCE_DIR}/modules/juce_opengl/opengl/juce_OpenGLTexture.cpp" pun_juce_texture)
    string(FIND "${pun_juce_texture}" "const auto allocated = tryAllocTexture" pun_juce_patched)
    if(pun_juce_patched EQUAL -1)
        message(FATAL_ERROR "JUCE in ${juce_SOURCE_DIR} is missing cmake/patches/juce/ (issue #279). "
                            "A FETCHCONTENT_SOURCE_DIR_JUCE must have them applied (git apply, in order).")
    endif()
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

# eSpeak NG (GPL-3.0-or-later): the CLASSIC voice of speech/ (issue #347, ADR
# 0374). Only its sources are used: speech/CMakeLists.txt compiles them.
# SOURCE_SUBDIR names a folder that doesn't exist, so its own CMakeLists, which
# would git-clone libsonic, never runs. cmake/patches/espeak-ng/ makes the same
# text give the same audio every time, the same sources the same compiled
# dictionaries (issue #429), and fixes reads and writes past its buffers that
# some typed texts caused.
if(PUN_BUILD_SPEECH)
    pun_patch_list("${CMAKE_CURRENT_LIST_DIR}/patches/espeak-ng" pun_espeak_patch_list pun_espeak_patch_hash)
    string(CONCAT pun_espeak_patched_files
        "src/libespeak-ng/compiledict.c|"
        "src/libespeak-ng/dictionary.c|"
        "src/libespeak-ng/dictionary.h|"
        "src/libespeak-ng/numbers.c|"
        "src/libespeak-ng/numbers.h|"
        "src/libespeak-ng/phonemelist.c|"
        "src/libespeak-ng/readclause.c|"
        "src/libespeak-ng/setlengths.c|"
        "src/libespeak-ng/synth_mbrola.c|"
        "src/libespeak-ng/synthdata.c|"
        "src/libespeak-ng/synthdata.h|"
        "src/libespeak-ng/synthesize.c|"
        "src/libespeak-ng/translate.c|"
        "src/libespeak-ng/translateword.c|"
        "src/libespeak-ng/translateword.h|"
        "src/libespeak-ng/wavegen.c")
    FetchContent_Declare(espeak-ng
        URL https://github.com/espeak-ng/espeak-ng/archive/refs/tags/1.52.0.tar.gz
        URL_HASH SHA256=bb4338102ff3b49a81423da8a1a158b420124b055b60fa76cfb4b18677130a23
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        PATCH_COMMAND "${CMAKE_COMMAND}"
            "-DPATCH_FILES=${pun_espeak_patch_list}"
            "-DPATCHED_FILES=${pun_espeak_patched_files}"
            -DPATCH_HASH=${pun_espeak_patch_hash}
            -P "${CMAKE_CURRENT_LIST_DIR}/PunApplyPatches.cmake"
        SOURCE_SUBDIR not-its-cmake
        SYSTEM)
    FetchContent_MakeAvailable(espeak-ng)
    file(STRINGS "${espeak-ng_SOURCE_DIR}/src/libespeak-ng/wavegen.c" pun_espeak_patch_1 REGEX "WavegenReset")
    file(STRINGS "${espeak-ng_SOURCE_DIR}/src/libespeak-ng/numbers.c" pun_espeak_patch_2 REGEX "N_NUMBER_PHONEMES")
    if(NOT pun_espeak_patch_1 OR NOT pun_espeak_patch_2)
        message(FATAL_ERROR "eSpeak NG in ${espeak-ng_SOURCE_DIR} is missing cmake/patches/espeak-ng/ (issue #347).")
    endif()
endif()

# OpenJTalk 1.11 (Modified BSD): the Japanese reading of speech/ (issue #395,
# ADR 0417): MeCab, NJD and JPCommon, text to full-context labels. The fork
# pyopenjtalk-plus vendors (tsukumijima/open_jtalk), which upstream Piper's and
# piper-plus's Japanese voices were trained with; pinned by commit, as GitHub's
# archive of it. Only its front-end sources are used (no HTS engine, no
# programs): speech/CMakeLists.txt compiles them. The archive also holds the
# dictionary's sources (CSV), which aren't used.
if(PUN_BUILD_SPEECH)
    FetchContent_Declare(openjtalk
        URL https://github.com/tsukumijima/open_jtalk/archive/2d90ae6ee98c16b7d424767a752442db3e4c6e51.tar.gz
        URL_HASH SHA256=2bc2c2e37e81fd5f8d1cfebb04c089f34317c98fda99a1db6c85c5b878af6aff
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SOURCE_SUBDIR not-its-cmake
        SYSTEM)
    FetchContent_MakeAvailable(openjtalk)
endif()

# WORLD (Modified BSD), M. Morise's vocoder: analyses speech into its pitch,
# spectral envelope and aperiodicity, and makes speech again from them at any
# pitch and length (issue #419, ADR 0433: MODE WORLD's evaluation). v1.0.1,
# pinned by commit, as GitHub's archive of it. Only its sources are used:
# world/CMakeLists.txt compiles them. Always: the engine plays MODE WORLD with
# it (issue #420).
FetchContent_Declare(world
    URL https://github.com/mmorise/World/archive/d625e7608ca23a870018f01e7c562ac683d9847f.tar.gz
    URL_HASH SHA256=4df012b972586b0579ef47ecc7f6b2841b420829e41585498c8cf64d41bddfa8
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR not-its-cmake
    SYSTEM)
FetchContent_MakeAvailable(world)

# The OpenJTalk dictionary: pyopenjtalk-plus's compiled one (NAIST-JDIC with
# jpreprocess's fixes and UniDic-CSJ entries; BSD-3-Clause notices, its
# COPYING), the one the VOICES JAPANESE pack carries (ADR 0424, issue #402):
# for the tests only. The app never carries it: the pack does (ADR 0417).
# Its compiled files, not the CSVs, at commit 6aa4309 of
# tsukumijima/pyopenjtalk-plus (pyopenjtalk/dictionary/), each pinned by
# SHA-256. There is no archive of the folder alone, so each file is downloaded
# into _deps/pyopenjtalk_plus_dic-src (CI caches _deps/*-src); a file already
# there with its hash isn't downloaded again. A new dictionary is a new pin
# here and in the pack together.
if(PUN_BUILD_SPEECH AND PUN_BUILD_TESTS)
    set(pun_dic_commit 6aa4309)
    set(pun_dic_files
        COPYING      f4eca42ebd930e2c6e57fca58319d989bebcd1510cb7714b149c50f5425135ea
        char.bin     1a3ade6a84c0e6b1cfbd04f3803f32aefe37139724359f2a6cc72abf68099b06
        char.def     fef85b0a5548fb55067b17b942681b56861791a90874399c0db8d7573e583a3e
        left-id.def  db1adac8a7f9e5854cd82ea044c85115249206c8181b9d88cf92ae2ee5e87b84
        matrix.bin   62fd16b4f64c851d5dc352ef0d5740c5fc83ddc7c203b2b0b1fc5271969a14ce
        pos-id.def   3460aa742053085af47cdfc889a1e0e6f557e89b406e501ba81c9ccc286de0c7
        rewrite.def  7f7c8dfbfe24092e8a149a9b6e0a3a7f1c2cf37d6c3dc29d1cccc6c004da9c1c
        right-id.def db1adac8a7f9e5854cd82ea044c85115249206c8181b9d88cf92ae2ee5e87b84
        sys.dic      23287ce5d518164b8b97683b1d9534df095556e446f3470a6c52bd737be74527
        unk.def      1bb584c5d3bfe518e0a1764440e69a8ec55563f88a53b49839e823ac584ecdda
        unk.dic      f8ce58a6b49795680d68c4f2c5801296d4d3b047b4b7708baa1610f7e2d91f1f)
    if(FETCHCONTENT_BASE_DIR)
        set(pun_dic_dir "${FETCHCONTENT_BASE_DIR}/pyopenjtalk_plus_dic-src")
    else()
        set(pun_dic_dir "${CMAKE_BINARY_DIR}/_deps/pyopenjtalk_plus_dic-src")
    endif()
    file(MAKE_DIRECTORY "${pun_dic_dir}")
    list(LENGTH pun_dic_files pun_dic_n)
    math(EXPR pun_dic_last "${pun_dic_n} - 1")
    foreach(i RANGE 0 ${pun_dic_last} 2)
        math(EXPR j "${i} + 1")
        list(GET pun_dic_files ${i} pun_dic_name)
        list(GET pun_dic_files ${j} pun_dic_hash)
        set(pun_dic_file "${pun_dic_dir}/${pun_dic_name}")
        set(pun_dic_have "")
        if(EXISTS "${pun_dic_file}")
            file(SHA256 "${pun_dic_file}" pun_dic_have)
        endif()
        if(NOT pun_dic_have STREQUAL pun_dic_hash)
            message(STATUS "Downloading the OpenJTalk dictionary's ${pun_dic_name} (pyopenjtalk-plus ${pun_dic_commit})")
            file(DOWNLOAD
                "https://raw.githubusercontent.com/tsukumijima/pyopenjtalk-plus/${pun_dic_commit}/pyopenjtalk/dictionary/${pun_dic_name}"
                "${pun_dic_file}.part"
                EXPECTED_HASH SHA256=${pun_dic_hash}
                TLS_VERIFY ON
                STATUS pun_dic_status)
            list(GET pun_dic_status 0 pun_dic_code)
            if(NOT pun_dic_code EQUAL 0)
                file(REMOVE "${pun_dic_file}.part")
                message(FATAL_ERROR "The OpenJTalk dictionary's ${pun_dic_name} didn't download: ${pun_dic_status}")
            endif()
            file(RENAME "${pun_dic_file}.part" "${pun_dic_file}")
        endif()
    endforeach()
    set(openjtalk_dic_SOURCE_DIR "${pun_dic_dir}")
endif()

# piper-plus's English and Mandarin front-end data (issue #398, ADR 0418): the
# CMU dictionary as piper-plus's JSON (BSD-style, CMU; the VOICES packs'
# piper-plus-en) and pypinyin's tables (MIT; piper-plus-zh), for the tests
# only, as the OpenJTalk dictionary above: each file from piper-plus's
# src/rust/piper-plus-g2p/data/ at the commit speech/third_party/piper-plus
# is from, pinned by SHA-256, into _deps/piper_plus_data-src.
if(PUN_BUILD_SPEECH AND PUN_BUILD_TESTS)
    set(pun_pp_commit a09704d166d20d3570ec3efd0a59f45b9afbbb8c)
    set(pun_pp_files
        cmudict_data.json   f78ed3bfa40146b70b9de78a7c67ef3be6b6c11671bb2a050442f232252a3f01
        pinyin_single.json  bb792f0978b9b7c1d677fb8caa58cd24116f7a625e4d31d82fa816e4c7296614
        pinyin_phrases.json b246884cfea40bbf5d92d06250ed2d754ac21cf78cc894433656b78afee79858)
    if(FETCHCONTENT_BASE_DIR)
        set(pun_pp_dir "${FETCHCONTENT_BASE_DIR}/piper_plus_data-src")
    else()
        set(pun_pp_dir "${CMAKE_BINARY_DIR}/_deps/piper_plus_data-src")
    endif()
    file(MAKE_DIRECTORY "${pun_pp_dir}")
    list(LENGTH pun_pp_files pun_pp_n)
    math(EXPR pun_pp_last "${pun_pp_n} - 1")
    foreach(i RANGE 0 ${pun_pp_last} 2)
        math(EXPR j "${i} + 1")
        list(GET pun_pp_files ${i} pun_pp_name)
        list(GET pun_pp_files ${j} pun_pp_hash)
        set(pun_pp_file "${pun_pp_dir}/${pun_pp_name}")
        set(pun_pp_have "")
        if(EXISTS "${pun_pp_file}")
            file(SHA256 "${pun_pp_file}" pun_pp_have)
        endif()
        if(NOT pun_pp_have STREQUAL pun_pp_hash)
            message(STATUS "Downloading piper-plus's ${pun_pp_name} (${pun_pp_commit})")
            file(DOWNLOAD
                "https://raw.githubusercontent.com/ayutaz/piper-plus/${pun_pp_commit}/src/rust/piper-plus-g2p/data/${pun_pp_name}"
                "${pun_pp_file}.part"
                EXPECTED_HASH SHA256=${pun_pp_hash}
                TLS_VERIFY ON
                STATUS pun_pp_status)
            list(GET pun_pp_status 0 pun_pp_code)
            if(NOT pun_pp_code EQUAL 0)
                file(REMOVE "${pun_pp_file}.part")
                message(FATAL_ERROR "piper-plus's ${pun_pp_name} didn't download: ${pun_pp_status}")
            endif()
            file(RENAME "${pun_pp_file}.part" "${pun_pp_file}")
        endif()
    endforeach()
    set(piper_plus_data_SOURCE_DIR "${pun_pp_dir}")
endif()

# ONNX Runtime 1.32.0 (MIT): runs the NEURAL voices' models in speech/ (issue
# #348, ADR 0374, 0412). Microsoft's prebuilt CPU packages from its GitHub
# release; the hashes are the release's own (its assets' sha256 digests). Only
# the headers are compiled against: speech/ loads the shared library at run
# time (dlopen / LoadLibrary, one symbol, OrtGetApiBase), so the app starts and
# CLASSIC speaks without it, and the library ships beside the app. There is no
# x86_64 macOS package: a universal Mac build carries the arm64 library, and
# an Intel Mac has no NEURAL voices. Not on other platforms or processors.
set(PUN_NEURAL_RUNTIME "")
if(PUN_BUILD_SPEECH)
    if(WIN32 AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|x86_64)$")
        FetchContent_Declare(onnxruntime
            URL https://github.com/microsoft/onnxruntime/releases/download/v1.32.0/onnxruntime-win-x64-1.32.0.zip
            URL_HASH SHA256=aaa1d04fcf86bd31e84b90bc0cbde80e632bd0720dcc5d8ba05c4fe45c09d127
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
            SOURCE_SUBDIR not-its-cmake
            SYSTEM)
        set(pun_ort_file "lib/onnxruntime.dll")
    elseif(APPLE)
        FetchContent_Declare(onnxruntime
            URL https://github.com/microsoft/onnxruntime/releases/download/v1.32.0/onnxruntime-osx-arm64-1.32.0.tgz
            URL_HASH SHA256=8ddca23f532b9d4fbb279ba9b08dab6c0ac94fdc9aec2eb44a1db7049216c043
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
            SOURCE_SUBDIR not-its-cmake
            SYSTEM)
        set(pun_ort_file "lib/libonnxruntime.1.32.0.dylib")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
        FetchContent_Declare(onnxruntime
            URL https://github.com/microsoft/onnxruntime/releases/download/v1.32.0/onnxruntime-linux-x64-1.32.0.tgz
            URL_HASH SHA256=bb169b7e374731730d2ae406fb39de7be4b315f413a9132efe896261c31bb503
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
            SOURCE_SUBDIR not-its-cmake
            SYSTEM)
        set(pun_ort_file "lib/libonnxruntime.so.1.32.0")
    endif()
    if(DEFINED pun_ort_file)
        FetchContent_MakeAvailable(onnxruntime)
        # The library, as found in the package.
        set(PUN_NEURAL_RUNTIME "${onnxruntime_SOURCE_DIR}/${pun_ort_file}")
        if(NOT EXISTS "${PUN_NEURAL_RUNTIME}")
            message(FATAL_ERROR "ONNX Runtime: no ${pun_ort_file} in ${onnxruntime_SOURCE_DIR}")
        endif()
    endif()
endif()

# LAME 3.100 (LGPL-2.0-or-later): EXPORT's MP3 320 (issue #361, ADR 0386). Only
# its encoder sources are used: platform/lame/CMakeLists.txt compiles them. The
# release archive from the LAME project on SourceForge.
if(PUN_BUILD_APP)
    FetchContent_Declare(lame
        URL https://downloads.sourceforge.net/project/lame/lame/3.100/lame-3.100.tar.gz
        URL_HASH SHA256=ddfe36cab873794038ae2c1210557ad34857a4b6bdc515785d1da9e175b1da1e
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SOURCE_SUBDIR not-its-cmake
        SYSTEM)
    FetchContent_MakeAvailable(lame)
endif()

# Opus (BSD-3-Clause): EXPORT's OPUS 128 / 192 / 256 (issue #383, ADR 0409).
# libopus 1.5.2 (the codec), libopusenc 0.2.1 (its Ogg Opus file writer) and
# libogg 1.3.6 (Ogg pages; only the tests' decoder reads them). The release
# archives from Xiph.Org; the hashes are the ones in their SHA256SUMS. Their
# own builds aren't used: platform/opus/CMakeLists.txt compiles the library
# sources alone (no programs, docs, DNN or SIMD extras).
if(PUN_BUILD_APP)
    FetchContent_Declare(opus
        URL https://downloads.xiph.org/releases/opus/opus-1.5.2.tar.gz
        URL_HASH SHA256=65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SOURCE_SUBDIR not-its-cmake
        SYSTEM)
    FetchContent_Declare(libopusenc
        URL https://downloads.xiph.org/releases/opus/libopusenc-0.2.1.tar.gz
        URL_HASH SHA256=8298db61a8d3d63e41c1a80705baa8ce9ff3f50452ea7ec1c19a564fe106cbb9
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SOURCE_SUBDIR not-its-cmake
        SYSTEM)
    FetchContent_Declare(libogg
        URL https://downloads.xiph.org/releases/ogg/libogg-1.3.6.tar.gz
        URL_HASH SHA256=83e6704730683d004d20e21b8f7f55dcb3383cdf84c0daedf30bde175f774638
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SOURCE_SUBDIR not-its-cmake
        SYSTEM)
    FetchContent_MakeAvailable(opus libopusenc libogg)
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
pun_patch_list("${CMAKE_CURRENT_LIST_DIR}/patches/signalsmith-stretch" pun_stretch_patch_list pun_stretch_patch_hash)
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
