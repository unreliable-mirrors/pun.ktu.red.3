# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# EXPORT's Opus (issue #383, ADR 0409), compiled here from the release
# sources (BSD-3-Clause); their own builds aren't used.
#
# - opus_codec: libopus 1.5.2, the floating-point build. Only the library's
#   C: no programs, tests or docs, no DNN (deep PLC, DRED, OSCE), no SIMD or
#   assembly, so every platform runs the same code. Its source lists are read
#   from the archive's own *_sources.mk.
# - opus_file: libopusenc 0.2.1, which writes the Ogg Opus file (its own Ogg
#   page writer). Its resampler is compiled in but never used: the writer
#   always gives it 48 kHz.
# - ogg_pages: libogg 1.3.6, for the tests' decoder only.
#
# Only platform links opus_codec and opus_file, never the engine.

# The files of `var` in `mk` (an automake list: "VAR = \ a.c \ b.c").
function(pun_opus_sources out mk var)
    file(READ "${opus_SOURCE_DIR}/${mk}" text)
    string(REPLACE "\r" "" text "${text}")
    string(REPLACE "\\\n" " " text "${text}")
    string(REGEX MATCH "(^|\n)${var} =[^\n]*" line "${text}")
    string(REGEX REPLACE "^\n?${var} =" "" line "${line}")
    separate_arguments(files UNIX_COMMAND "${line}")
    if(NOT files)
        message(FATAL_ERROR "Opus: no ${var} in ${mk}")
    endif()
    list(TRANSFORM files PREPEND "${opus_SOURCE_DIR}/")
    set(${out} ${${out}} ${files} PARENT_SCOPE)
endfunction()

set(opus_files "")
pun_opus_sources(opus_files celt_sources.mk CELT_SOURCES)
pun_opus_sources(opus_files silk_sources.mk SILK_SOURCES)
pun_opus_sources(opus_files silk_sources.mk SILK_SOURCES_FLOAT)
pun_opus_sources(opus_files opus_sources.mk OPUS_SOURCES)
pun_opus_sources(opus_files opus_sources.mk OPUS_SOURCES_FLOAT)

file(STRINGS "${opus_SOURCE_DIR}/package_version" opus_version REGEX "^PACKAGE_VERSION=")
string(REGEX REPLACE "^PACKAGE_VERSION=\"?([^\"]*)\"?$" "\\1" opus_version "${opus_version}")

add_library(opus_codec STATIC ${opus_files})
target_include_directories(opus_codec SYSTEM PUBLIC "${opus_SOURCE_DIR}/include")
target_include_directories(opus_codec PRIVATE
    "${opus_SOURCE_DIR}"
    "${opus_SOURCE_DIR}/celt"
    "${opus_SOURCE_DIR}/silk"
    "${opus_SOURCE_DIR}/silk/float"
    "${opus_SOURCE_DIR}/dnn")
target_compile_definitions(opus_codec PRIVATE OPUS_BUILD "PACKAGE_VERSION=\"${opus_version}\"")
if(MSVC)
    # No variable-length arrays in MSVC's C.
    target_compile_definitions(opus_codec PRIVATE USE_ALLOCA)
else()
    target_compile_definitions(opus_codec PRIVATE VAR_ARRAYS HAVE_LRINT HAVE_LRINTF)
endif()

set(opusenc "${libopusenc_SOURCE_DIR}")
file(STRINGS "${opusenc}/package_version" opusenc_version REGEX "^PACKAGE_VERSION=")
string(REGEX REPLACE "^PACKAGE_VERSION=\"?([^\"]*)\"?$" "\\1" opusenc_version "${opusenc_version}")

add_library(opus_file STATIC
    "${opusenc}/src/ogg_packer.c"
    "${opusenc}/src/opus_header.c"
    "${opusenc}/src/opusenc.c"
    "${opusenc}/src/picture.c"
    "${opusenc}/src/resample.c"
    "${opusenc}/src/unicode_support.c")
target_include_directories(opus_file SYSTEM PUBLIC "${opusenc}/include")
target_include_directories(opus_file PRIVATE "${opusenc}/src")
target_compile_definitions(opus_file PRIVATE
    OPE_BUILD OUTSIDE_SPEEX RANDOM_PREFIX=libopusenc RESAMPLE_FULL_SINC_TABLE=1
    "PACKAGE_NAME=\"libopusenc\"" "PACKAGE_VERSION=\"${opusenc_version}\"")
target_link_libraries(opus_file PUBLIC opus_codec)

set(ogg "${libogg_SOURCE_DIR}")
add_library(ogg_pages STATIC "${ogg}/src/bitwise.c" "${ogg}/src/framing.c")
# config_types.h (configure's) from ours; the archive's own headers after it.
target_include_directories(ogg_pages SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/config" "${ogg}/include")
# JUCE's Ogg Vorbis reader has its own libogg with the same C names: every
# function of ogg.h gets a pun_ prefix, here and in whatever includes it.
file(STRINGS "${ogg}/include/ogg/ogg.h" ogg_functions REGEX "^extern .*ogg[A-Za-z0-9_]*\\(")
list(TRANSFORM ogg_functions REPLACE "^.*[ *](ogg[A-Za-z0-9_]*)\\(.*$" "\\1=pun_\\1")
target_compile_definitions(ogg_pages PUBLIC ${ogg_functions})

# No warnings of ours on them, and their symbols stay inside the program.
foreach(lib opus_codec opus_file ogg_pages)
    if(MSVC)
        target_compile_definitions(${lib} PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
        target_compile_options(${lib} PRIVATE /w)
    else()
        target_compile_options(${lib} PRIVATE -w)
    endif()
    set_target_properties(${lib} PROPERTIES
        C_STANDARD 11
        C_EXTENSIONS ON
        C_VISIBILITY_PRESET hidden
        POSITION_INDEPENDENT_CODE ON)
endforeach()
if(NOT MSVC)
    target_link_libraries(opus_codec PRIVATE m)
endif()
