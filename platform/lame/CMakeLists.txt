# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# lame_mp3: LAME 3.100's encoder library (LGPL-2.0-or-later), for EXPORT's MP3
# 320 (issue #361, ADR 0386), compiled here from its release sources. Its own
# build isn't used. Left out: the frontend, the decoder (mpglib) and the
# assembly and SSE code, so every platform runs the same C. Only platform
# links it, never the engine.

set(lame "${lame_SOURCE_DIR}/libmp3lame")

add_library(lame_mp3 STATIC
    "${lame}/VbrTag.c"
    "${lame}/bitstream.c"
    "${lame}/encoder.c"
    "${lame}/fft.c"
    "${lame}/gain_analysis.c"
    "${lame}/id3tag.c"
    "${lame}/lame.c"
    "${lame}/newmdct.c"
    "${lame}/presets.c"
    "${lame}/psymodel.c"
    "${lame}/quantize.c"
    "${lame}/quantize_pvt.c"
    "${lame}/reservoir.c"
    "${lame}/set_get.c"
    "${lame}/tables.c"
    "${lame}/takehiro.c"
    "${lame}/util.c"
    "${lame}/vbrquantize.c"
    "${lame}/version.c")

target_include_directories(lame_mp3 SYSTEM PUBLIC "${lame_SOURCE_DIR}/include")
target_include_directories(lame_mp3 PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/config" # our config.h
    "${lame}")
target_compile_definitions(lame_mp3 PRIVATE HAVE_CONFIG_H=1)

# No warnings of ours on it, and its symbols stay inside the program.
if(MSVC)
    target_compile_definitions(lame_mp3 PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
    target_compile_options(lame_mp3 PRIVATE /w)
else()
    target_compile_options(lame_mp3 PRIVATE -w)
    target_link_libraries(lame_mp3 PRIVATE m)
endif()
set_target_properties(lame_mp3 PROPERTIES
    C_STANDARD 11
    C_EXTENSIONS ON
    C_VISIBILITY_PRESET hidden
    POSITION_INDEPENDENT_CODE ON)
