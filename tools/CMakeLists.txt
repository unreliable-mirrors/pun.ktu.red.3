# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# tools: build-time tools that aren't part of the app.
#
# The instruments pack builder (issue #247, ADR 0285, 0289):
#   instrument_dsp        trimming, loop finding, levels and the render
#                         checks' measures; plain C++ (no JUCE, no engine),
#                         so tests_fast checks it on synthetic audio;
#                         and (issue #254, ADR 0297) the synthesis voices
#                         (FM, the plucked string, drums, noise beds) and
#                         the lo-fi chain, instrument_synth.cpp
#   make_instruments_pack the builder (JUCE for WAV read and Ogg write, the
#                         platform's sound and pack files, the engine for
#                         the checks by rendering); run it through
#                         scripts/make-instruments-pack.ps1
#
# The VOICES packs builder (issue #349, #392; ADR 0413, 0415):
#   make_voices_pack      packs Piper voices (the platform's VoicePack),
#                         each with its licence status (FREE ... RESERVED);
#                         run it through scripts/make-voices-pack.ps1

add_library(instrument_dsp STATIC
    instruments/instrument_dsp.cpp
    instruments/instrument_synth.cpp)
target_include_directories(instrument_dsp PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/instruments")
pun_target_defaults(instrument_dsp)
pun_precompile_std(instrument_dsp)

if(TARGET platform)
    add_executable(make_instruments_pack
        instruments/make_instruments_pack.cpp)
    target_link_libraries(make_instruments_pack PRIVATE instrument_dsp platform)
    pun_target_defaults(make_instruments_pack)
    pun_precompile_juce(make_instruments_pack)
endif()

# WORLD's evaluation (issue #419, ADR 0433): analysis and synthesis costs and
# the sing-lab line through WORLD and TUNE; see tools/world_eval/world_eval.cpp.
if(TARGET platform AND TARGET speech_render)
    add_executable(world_eval world_eval/world_eval.cpp)
    target_link_libraries(world_eval PRIVATE platform speech speech_render pun_world world_vocoder ui_model)
    pun_target_defaults(world_eval)
    target_compile_definitions(world_eval PRIVATE _CRT_SECURE_NO_WARNINGS)
    pun_precompile_juce(world_eval)
endif()

if(TARGET platform)
    # The builder itself a library (issue #400): the platform tests build a
    # pack with it.
    add_library(voices_pack_builder STATIC
        voices/voices_pack_builder.cpp)
    target_include_directories(voices_pack_builder PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/voices")
    target_link_libraries(voices_pack_builder PUBLIC platform)
    pun_target_defaults(voices_pack_builder)
    pun_precompile_juce(voices_pack_builder)

    # Each voice's speaking pitch measured by speaking it (issue #407): the
    # speech library and the runtime beside the tool.
    if(TARGET speech)
        add_executable(make_voices_pack
            voices/make_voices_pack.cpp)
        target_link_libraries(make_voices_pack PRIVATE voices_pack_builder speech)
        pun_target_defaults(make_voices_pack)
        pun_precompile_juce(make_voices_pack)
        pun_copy_neural_runtime(make_voices_pack)
    endif()
endif()
