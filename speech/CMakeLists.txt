# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# speech: text to speech with syllable marks (issue #347, ADR 0374), beside
# platform. The engine never links it (PunEngineIsolation.cmake). No JUCE, no
# files, no network, no audio device: text in, samples and marks out.
#
#   espeak_ng         eSpeak NG, compiled here from its sources (its own CMake
#                     isn't used: it git-clones libsonic and builds programs
#                     and a hundred languages). Its file access goes to the
#                     embedded data (espeak/embedded_files.h).
#   make_speech_data  a build tool: the same sources with real file access.
#                     Compiles eSpeak NG's phoneme tables and dictionaries and
#                     writes them as one C file.
#   (WORLD, its analysis and voice: world/, issue #420; the engine uses it too)
#   speech            the library: include/pun/speech/speech.hpp

set(es "${espeak-ng_SOURCE_DIR}")
set(es_lib "${es}/src/libespeak-ng")

# --- What ships -------------------------------------------------------------

# Dictionaries, by eSpeak NG's code, and the voices (its lang/ files) that use
# them (the languages VOICES packs bring are below, speech_pack_dictionaries).
# Left out: Mandarin and Cantonese (their word lists hold CC-CEDICT and
# JyutDict data under CC BY-SA, not the GPL), the very large lists (Faroese,
# Luxembourgish, Persian, Interlingua), dialects of small use and invented
# languages. Emoji names and the 23 MB extra Russian stress list are left out
# of every dictionary.
set(speech_dictionaries
    en es fr de it pt nl sv da no fi is
    pl cs sk hu ro hr bs sr sl bg mk sq el
    ru uk lt lv et tr ca eu ga gd cy la eo af
    id ms sw vi hi ko ja ar he)
set(speech_voices
    gmw/en gmw/en-US gmw/en-GB-x-rp gmw/en-GB-scotland gmw/en-GB-x-gbclan
    gmw/en-GB-x-gbcwmd gmw/en-029 gmw/en-US-nyc
    roa/es roa/es-419 roa/fr roa/fr-BE roa/fr-CH gmw/de roa/it
    roa/pt roa/pt-BR gmw/nl gmq/sv gmq/da gmq/nb urj/fi gmq/is
    zlw/pl zlw/cs zlw/sk urj/hu roa/ro zls/hr zls/bs zls/sr zls/sl zls/bg zls/mk
    ine/sq grk/el zle/ru zle/uk bat/lt bat/lv urj/et trk/tr
    roa/ca roa/ca-ba roa/ca-nw roa/ca-va eu
    cel/ga cel/gd cel/cy itc/la art/eo gmw/af
    poz/id poz/ms bnt/sw aav/vi inc/hi ko jpx/ja sem/ar sem/he)
# eSpeak NG's voice variants (its voices/!v/), as our name=its file (issue #362,
# ADR 0389); src/speech.cpp lists them by our names.
set(speech_variants
    amber=f1 willow=f2 silver=f4 mist=f5 flint=m5 slate=m7 hush=whisperf)

# --- eSpeak NG --------------------------------------------------------------

# Its public headers mark every function __declspec(dllexport) in a static
# Windows build, which would make our programs export them; a copy without it
# comes first on the include path.
foreach(header espeak_ng.h speak_lib.h)
    file(READ "${es}/src/include/espeak-ng/${header}" text)
    string(REPLACE "__declspec(dllexport)" "" text "${text}")
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/include/espeak-ng/${header}" CONTENT "${text}" @ONLY)
endforeach()

set(es_sources
    common.c dictionary.c encoding.c error.c intonation.c langopts.c mnemonics.c
    numbers.c phoneme.c phonemelist.c readclause.c setlengths.c soundicon.c
    speech.c ssml.c synthdata.c synthesize.c tr_languages.c translate.c
    translateword.c voices.c wavegen.c)
# Only the build tool compiles data.
set(es_compile_sources compiledata.c compiledict.c ieee80.c spect.c)
set(es_ucd_sources case.c categories.c ctype.c proplist.c scripts.c tostring.c)
list(TRANSFORM es_sources PREPEND "${es_lib}/")
list(TRANSFORM es_compile_sources PREPEND "${es_lib}/")
list(TRANSFORM es_ucd_sources PREPEND "${es}/src/ucd-tools/src/")

# Compiled with its own language level and no warnings of ours; espeak/config.h
# turns off everything optional (sonic, pcaudio, mbrola, klatt, speech-player,
# async).
function(pun_espeak_options target visibility)
    target_include_directories(${target} SYSTEM ${visibility}
        "${CMAKE_CURRENT_BINARY_DIR}/include"
        "${es}/src/include"
        "${es}/src/ucd-tools/src/include")
    target_include_directories(${target} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/espeak"
        "${es_lib}"
        "${es}/src/include/compat")
    target_compile_definitions(${target} ${visibility} LIBESPEAK_NG_EXPORT=1)
    if(MSVC)
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
        target_compile_options(${target} PRIVATE /w /utf-8
            "/FI${CMAKE_CURRENT_SOURCE_DIR}/espeak/embedded_files.h")
    else()
        target_compile_options(${target} PRIVATE -w -fwrapv
            -include "${CMAKE_CURRENT_SOURCE_DIR}/espeak/embedded_files.h")
        target_link_libraries(${target} PRIVATE m)
    endif()
    set_target_properties(${target} PROPERTIES
        C_STANDARD 11 C_EXTENSIONS ON POSITION_INDEPENDENT_CODE ON)
endfunction()

add_library(espeak_ng_files STATIC ${es_sources} ${es_compile_sources} ${es_ucd_sources}
    espeak/parameter.c)
pun_espeak_options(espeak_ng_files PUBLIC)
target_compile_definitions(espeak_ng_files PRIVATE N_PATH_HOME=1024)

add_executable(make_speech_data tools/make_speech_data.cpp)
target_link_libraries(make_speech_data PRIVATE espeak_ng_files)
target_include_directories(make_speech_data PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/espeak")
pun_target_defaults(make_speech_data)

# Dictionaries that come in VOICES packs instead (issue #427, ADR 0453): the
# data folders espeak-<code> for the packs whose NEURAL voices speak them.
# Mandarin's has CC-CEDICT's compounds (CC BY-SA); its pack carries that
# licence. `cmake --build --preset release --target speech_pack_dictionaries`
# writes them to <build>/speech/espeak-packs.
set(speech_pack_dictionaries hy bn cmn fa ka gu kn kk ku lb ml mr ne si ta te ur uz)
set(speech_pack_folder "${CMAKE_CURRENT_BINARY_DIR}/espeak-packs")
set(speech_pack_stamps "")
foreach(code IN LISTS speech_pack_dictionaries)
    list(APPEND speech_pack_stamps "${speech_pack_folder}/espeak-${code}/stamp")
endforeach()
add_custom_command(
    OUTPUT ${speech_pack_stamps}
    COMMAND make_speech_data --folders "${es}" "${CMAKE_CURRENT_BINARY_DIR}/pack-data" "${speech_pack_folder}"
            ${speech_pack_dictionaries}
    DEPENDS make_speech_data
    COMMENT "Compiling the VOICES packs' eSpeak NG dictionaries"
    VERBATIM)
add_custom_target(speech_pack_dictionaries DEPENDS ${speech_pack_stamps})
# The tests speak each of them (tests/fast/speech_pack_languages_test.cpp).
set_property(GLOBAL PROPERTY PUN_SPEECH_PACK_FOLDER "${speech_pack_folder}")
set_property(GLOBAL PROPERTY PUN_SPEECH_PACK_DICTIONARIES "${speech_pack_dictionaries}")

set(speech_data "${CMAKE_CURRENT_BINARY_DIR}/speech_data.c")
add_custom_command(
    OUTPUT "${speech_data}"
    COMMAND make_speech_data "${es}" "${CMAKE_CURRENT_BINARY_DIR}/data" "${speech_data}"
            --dictionaries ${speech_dictionaries}
            --voices ${speech_voices}
            --variants ${speech_variants}
    # The sources are a pinned archive: a new one rebuilds the tool as well.
    DEPENDS make_speech_data
    COMMENT "Compiling eSpeak NG's phonemes and dictionaries"
    VERBATIM)

# synthesize.c is compiled through synthesize_events.c, which names its
# phoneme events with espeak/phoneme_events.c.
set(es_player_sources ${es_sources})
list(REMOVE_ITEM es_player_sources "${es_lib}/synthesize.c")
add_library(espeak_ng STATIC ${es_player_sources} ${es_ucd_sources}
    espeak/embedded_files.c
    espeak/parameter.c
    espeak/phoneme_events.c
    espeak/synthesize_events.c
    espeak/trace_stubs.c
    "${speech_data}")
pun_espeak_options(espeak_ng PUBLIC)
target_compile_definitions(espeak_ng PRIVATE PUN_SPEECH_EMBEDDED=1)

# --- OpenJTalk (issue #395, ADR 0417) ---------------------------------------

# The front end only: MeCab (reads the dictionary a VOICES pack installs), NJD
# and JPCommon, as the fork's own src/CMakeLists.txt lists them, without its
# programs or the HTS engine. Its MeCab is C++ of its time (std::binary_function),
# so C++14; UTF-8 only. Its config.h is written here, not into its sources.
set(oj "${openjtalk_SOURCE_DIR}/src")
set(oj_dirs jpcommon mecab2njd njd njd2jpcommon njd_set_accent_phrase njd_set_accent_type
    njd_set_digit njd_set_long_vowel njd_set_pronunciation njd_set_unvoiced_vowel text2mecab)
set(oj_sources "")
set(oj_includes "${oj}/mecab/src")
foreach(dir IN LISTS oj_dirs)
    file(GLOB found "${oj}/${dir}/*.c")
    list(APPEND oj_sources ${found})
    list(APPEND oj_includes "${oj}/${dir}")
endforeach()
file(GLOB oj_mecab_sources "${oj}/mecab/src/*.cpp")
list(SORT oj_sources)
list(SORT oj_mecab_sources)

include(CheckIncludeFile)
include(CheckSymbolExists)
foreach(header ctype.h dirent.h fcntl.h inttypes.h io.h memory.h setjmp.h stdint.h stdlib.h
               strings.h string.h sys/mman.h sys/stat.h sys/times.h sys/types.h unistd.h windows.h)
    string(TOUPPER "HAVE_${header}" var)
    string(REGEX REPLACE "[/.]" "_" var "${var}")
    check_include_file(${header} ${var})
endforeach()
check_symbol_exists(getenv stdlib.h HAVE_GETENV)
check_symbol_exists(getpagesize unistd.h HAVE_GETPAGESIZE)
check_symbol_exists(mmap sys/mman.h HAVE_MMAP)
check_symbol_exists(opendir dirent.h HAVE_OPENDIR)
check_symbol_exists(setjmp setjmp.h HAVE_SETJMP)
check_symbol_exists(strstr string.h HAVE_STRSTR)
set(HAVE_SQRT 1)
set(SIZEOF_CHAR 1)
set(SIZEOF_SHORT 2)
set(SIZEOF_INT 4)
set(SIZEOF_LONG_LONG 8)
set(SIZEOF_SIZE_T ${CMAKE_SIZEOF_VOID_P})
if(WIN32)
    set(SIZEOF_LONG 4)
else()
    set(SIZEOF_LONG ${CMAKE_SIZEOF_VOID_P})
endif()
configure_file("${oj}/mecab/config.h.in" "${CMAKE_CURRENT_BINARY_DIR}/openjtalk/config.h")

add_library(openjtalk STATIC ${oj_sources} ${oj_mecab_sources})
target_include_directories(openjtalk SYSTEM PUBLIC ${oj_includes})
target_include_directories(openjtalk PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/openjtalk")
target_compile_definitions(openjtalk PRIVATE
    HAVE_CONFIG_H DIC_VERSION=102 MECAB_DEFAULT_RC="dummy" MECAB_WITHOUT_SHARE_DIC
    PACKAGE="open_jtalk" VERSION="1.11"
    CHARSET_UTF_8 MECAB_CHARSET=utf-8 MECAB_UTF8_USE_ONLY)
if(MSVC)
    target_compile_definitions(openjtalk PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS
        _HAS_AUTO_PTR_ETC=1 _SILENCE_ALL_CXX17_DEPRECATION_WARNINGS)
    target_compile_options(openjtalk PRIVATE /w /utf-8)
else()
    target_compile_options(openjtalk PRIVATE -w)
endif()
set_target_properties(openjtalk PROPERTIES
    C_STANDARD 99 C_EXTENSIONS ON CXX_STANDARD 14 CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)

# piper-plus's Japanese front end (MIT, third_party/piper-plus/README.md): the
# NJD pipeline with pyopenjtalk-plus's accent rules, the N variants and the
# question marks. Compiled as it came, without our warnings.
add_library(piper_plus_ja STATIC
    third_party/piper-plus/openjtalk_api.c
    third_party/piper-plus/openjtalk_phonemize_utils.cpp)
target_include_directories(piper_plus_ja SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/piper-plus")
target_link_libraries(piper_plus_ja PUBLIC openjtalk)
if(MSVC)
    target_compile_definitions(piper_plus_ja PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(piper_plus_ja PRIVATE /w /utf-8)
else()
    target_compile_options(piper_plus_ja PRIVATE -w)
endif()
set_target_properties(piper_plus_ja PROPERTIES C_STANDARD 99 POSITION_INDEPENDENT_CODE ON)

# piper-plus's front ends for English, Mandarin, Spanish, French and Portuguese
# (MIT, the same commit; issue #398, ADR 0418): English from the CMU
# dictionary a VOICES pack installs (voices/piper-plus-en), Mandarin from
# pypinyin's tables (voices/piper-plus-zh), the others by rule. With nlohmann's
# JSON (MIT) and utfcpp (BSL-1.0), as piper-plus carries them. Compiled as they
# came, without our warnings.
add_library(piper_plus_g2p STATIC
    third_party/piper-plus/english_phonemize.cpp
    third_party/piper-plus/chinese_phonemize.cpp
    third_party/piper-plus/spanish_phonemize.cpp
    third_party/piper-plus/french_phonemize.cpp
    third_party/piper-plus/portuguese_phonemize.cpp
    third_party/piper-plus/non_ja_prosody.cpp
    third_party/piper-plus/cjk_punctuation.cpp)
target_include_directories(piper_plus_g2p SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/piper-plus")
if(MSVC)
    target_compile_definitions(piper_plus_g2p PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(piper_plus_g2p PRIVATE /w /utf-8 /EHsc)
else()
    target_compile_options(piper_plus_g2p PRIVATE -w)
endif()
set_target_properties(piper_plus_g2p PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)


# --- The library ------------------------------------------------------------

add_library(speech STATIC
    src/speech.cpp
    src/syllables.cpp
    # NEURAL voices (issue #348, ADR 0412)
    src/neural.cpp
    src/neural_align.cpp
    src/neural_config.cpp
    src/neural_runtime.cpp
    # Japanese through OpenJTalk (issue #395, ADR 0417)
    src/japanese.cpp
    # piper-plus's other languages (issue #398, ADR 0418)
    src/plus_languages.cpp
    # A voice's speaking pitch (issue #407)
    src/voice_pitch.cpp)
add_library(pun::speech ALIAS speech)
target_include_directories(speech
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/espeak")
target_link_libraries(speech PRIVATE espeak_ng piper_plus_ja piper_plus_g2p pun_world)
if(UNIX)
    target_link_libraries(speech PRIVATE ${CMAKE_DL_LIBS})
endif()

# ONNX Runtime (PunDependencies.cmake): its headers only. Its library is
# opened at run time (src/neural_runtime.cpp), so nothing links it; it is
# copied beside each program that may load it (pun_copy_neural_runtime).
if(PUN_NEURAL_RUNTIME)
    target_include_directories(speech SYSTEM PRIVATE "${onnxruntime_SOURCE_DIR}/include")
    target_compile_definitions(speech PRIVATE PUN_NEURAL_RUNTIME=1)
else()
    target_compile_definitions(speech PRIVATE PUN_NEURAL_RUNTIME=0)
endif()

# Copies the runtime beside a program after each build, where the program
# looks for it: its own folder; in a macOS bundle, Contents/Frameworks.
function(pun_copy_neural_runtime target)
    if(NOT PUN_NEURAL_RUNTIME)
        return()
    endif()
    get_filename_component(name "${PUN_NEURAL_RUNTIME}" NAME)
    get_target_property(bundle ${target} MACOSX_BUNDLE)
    if(APPLE AND bundle)
        set(dir "$<TARGET_BUNDLE_CONTENT_DIR:${target}>/Frameworks")
    else()
        set(dir "$<TARGET_FILE_DIR:${target}>")
    endif()
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${dir}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${PUN_NEURAL_RUNTIME}" "${dir}/${name}"
        VERBATIM)
endfunction()
pun_target_defaults(speech)
pun_precompile_std(speech)

# The library and the engine put together (issue #350): renders a set's missing
# speech. The one target here that sees the engine; the engine sees neither.
add_library(speech_render STATIC
    render/src/render_set.cpp)
add_library(pun::speech_render ALIAS speech_render)
target_include_directories(speech_render PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/render/include")
target_link_libraries(speech_render PUBLIC engine speech)
pun_target_defaults(speech_render)
pun_precompile_std(speech_render)
