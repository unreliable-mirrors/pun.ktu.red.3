# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# engine: the portable real-time core (ADR 0001, 0003).
# Plain C++20 and the standard library only: no JUCE, no OS or device APIs,
# nothing from platform/ or app/, no global state or singletons (ADR 0007).

add_library(engine STATIC
    src/version.cpp
    src/isolation_check.cpp
    src/audio_thread_guard.cpp
    src/housekeeping_thread.cpp
    src/engine.cpp
    src/engine_take.cpp
    src/listen_buffer.cpp
    src/track_channel.cpp
    src/effect.cpp
    src/lofi_effect.cpp
    src/autopan_effect.cpp
    src/delay_effect.cpp
    src/eq_effect.cpp
    src/comp_effect.cpp
    src/gate_effect.cpp
    src/chop_effect.cpp
    src/reverb_effect.cpp
    src/fx_chain.cpp
    src/midi_fx.cpp
    src/track_compressor.cpp
    src/master_limiter.cpp
    src/reverb_network.cpp
    src/played_notes.cpp
    src/add_last.cpp
    src/engine_record.cpp
    src/engine_click.cpp
    src/engine_audition.cpp
    src/engine_hear.cpp
    src/engine_preview.cpp
    src/engine_mod.cpp
    src/engine_analysis.cpp
    src/analysis_tap.cpp
    src/mod_matrix.cpp
    src/mod_params.cpp
    src/mod_readout.cpp
    src/audition.cpp
    src/take.cpp
    src/internal_clock.cpp
    src/sample.cpp
    src/resampler.cpp
    src/voice_pool.cpp
    src/voice_pool_world.cpp
    src/fm.cpp
    src/oscillator.cpp
    src/pitch_shifter.cpp
    src/pitch_cache.cpp
    src/time_stretch.cpp
    src/sound_shape.cpp
    src/sound_shaper.cpp
    src/sound_stretcher.cpp
    src/trim_snap.cpp
    src/slice_detect.cpp
    src/warp.cpp
    src/loop.cpp
    src/keymap.cpp
    src/speech_sound.cpp
    src/speech_pitch.cpp
    src/speech_bands.cpp
    src/speech_world.cpp
    src/vocoder.cpp
    src/engine_speech.cpp
    src/pitch_detect.cpp
    src/hum_to_clip.cpp
    src/key_analyzer.cpp
    src/input_mapping.cpp
    src/project_snapshot.cpp
    src/clip.cpp
    src/clip_store.cpp
    src/clips_part.cpp
    src/clip_edit.cpp
    src/engine_clip_edit.cpp
    src/engine_print_fx.cpp
    src/midi_fx_print.cpp
    src/scene.cpp
    src/engine_scene.cpp
    src/chain.cpp
    src/engine_chain.cpp
    src/engine_chain_play.cpp
    src/engine_tempo.cpp
    src/engine_set.cpp
    src/engine_duplicate.cpp
    src/engine_fx_keys.cpp
    src/export_render.cpp
    src/preview.cpp
    src/worker_pool.cpp)
add_library(pun::engine ALIAS engine)

target_include_directories(engine PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include")

pun_target_defaults(engine)
pun_precompile_std(engine)

# The pitch shifter (issue #9): Signalsmith Stretch, header-only, used only
# in pitch_shifter.cpp (PRIVATE: its headers stay out of the engine's
# interface). Its include directories are SYSTEM, so /W4 /WX does not apply
# to it. Its many templates need /bigobj under MSVC.
target_link_libraries(engine PRIVATE signalsmith-stretch)
# MODE WORLD (issue #420): WORLD's analysis and voice (world/), used only in
# speech_world.cpp and voice_pool_world.cpp; its headers stay out of the
# engine's interface.
target_link_libraries(engine PRIVATE pun_world)
if(MSVC)
    set_source_files_properties(src/pitch_shifter.cpp PROPERTIES COMPILE_OPTIONS /bigobj)
endif()

# Debug-build allocation trap (ADR 0003): replaces the global operator new /
# operator delete so allocations on a thread marked as the audio thread are
# reported. The global allocation functions are process-wide by language
# rule, so this is an object library that each executable opts into (tests
# now, the standalone app later), not part of the engine library. In release
# builds the source compiles to nothing.
add_library(engine_alloc_hook OBJECT
    src/alloc_hook.cpp)
add_library(pun::engine_alloc_hook ALIAS engine_alloc_hook)
target_link_libraries(engine_alloc_hook PUBLIC engine)
pun_target_defaults(engine_alloc_hook)
