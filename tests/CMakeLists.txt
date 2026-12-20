# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# tests: headless engine tests (ADR 0001). Link engine only, never JUCE
# (except tests_platform_fast at the end, which tests platform/).
#
# Two executables, one per CTest label:
#   tests_fast  -> label "fast": unit tests, short offline renders (every commit)
#   tests_slow  -> label "slow": long renders, stress tests, benchmarks
# Each Catch2 TEST_CASE becomes its own CTest test (catch_discover_tests).
#
# Both link pun::engine_alloc_hook, so in debug builds allocations on a
# thread marked as the audio thread are trapped (ADR 0003).
# tests/support/ holds helpers shared by both suites.
#
# Fast test cases tagged [rt-guard] only mean something with the debug
# audio-thread guard (issue #65): they also get the CTest label "rt-guard".
# Daily loop: the whole fast suite in release, plus the guard tests in debug:
#   ctest --preset release -L fast
#   ctest --preset debug -L rt-guard

include(Catch)

# Registers each Catch2 test case of `target` as a CTest test "<label>.<name>"
# with label <label>. With SPLIT_RT_GUARD, test cases tagged [rt-guard] also
# get the label "rt-guard" (two discoveries with complementary test specs).
function(pun_discover_tests target label)
    cmake_parse_arguments(PARSE_ARGV 2 arg "SPLIT_RT_GUARD" "" "")
    if(arg_SPLIT_RT_GUARD)
        # Two labels in one property value. Catch2 3.16's catch_discover_tests
        # re-expands PROPERTIES as an unquoted list several times (at
        # configure time, then in CatchAddTests.cmake at ctest time), and
        # each pass eats backslashes in front of a ';'. Seven backslashes
        # (found by trying) leave LABELS [==[fast;rt-guard]==], two labels,
        # in the generated set_tests_properties(); fewer split the list.
        # The test "fast.rt-guard tests carry both labels" (below) fails if
        # this ever stops working, e.g. after a Catch2 update.
        string(REPEAT "\\" 7 escape)
        catch_discover_tests(${target}
            TEST_SPEC "[rt-guard]~[slow]"
            TEST_PREFIX "${label}."
            PROPERTIES LABELS "${label}${escape};rt-guard"
            DISCOVERY_MODE PRE_TEST)
        catch_discover_tests(${target}
            TEST_SPEC "~[rt-guard]~[slow]"
            TEST_PREFIX "${label}."
            PROPERTIES LABELS ${label}
            DISCOVERY_MODE PRE_TEST)
        # Issue #173: a case tagged [slow] (a wall-clock budget) is in the
        # slow suite, one test at a time, as in tests_app_fast.
        catch_discover_tests(${target}
            TEST_SPEC "[slow]"
            TEST_PREFIX "slow."
            PROPERTIES LABELS slow RUN_SERIAL TRUE
            DISCOVERY_MODE PRE_TEST)
    else()
        # The slow suite (benchmarks, which measure CPU and time) runs one
        # test at a time, alone, even though the presets run in parallel
        # (issue #66).
        catch_discover_tests(${target}
            TEST_PREFIX "${label}."
            PROPERTIES LABELS ${label} RUN_SERIAL TRUE
            DISCOVERY_MODE PRE_TEST)
    endif()
endfunction()

# Issue #464: an MSVC debug runtime check (assert, checked iterator) reports
# to stderr and ends the test program instead of opening a dialog that hangs
# an unattended run. Every test program gets it.
function(pun_crt_reports target)
    target_sources(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/support/crt_reports.cpp")
endfunction()

function(pun_add_test_suite name label)
    add_executable(${name} ${ARGN})
    pun_crt_reports(${name})
    target_link_libraries(${name} PRIVATE engine engine_alloc_hook Catch2::Catch2WithMain)
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    pun_target_defaults(${name})
    pun_precompile_tests(${name})
    pun_check_engine_isolation(${name})
    if(label STREQUAL "fast")
        pun_discover_tests(${name} ${label} SPLIT_RT_GUARD)
    else()
        pun_discover_tests(${name} ${label})
    endif()
endfunction()

pun_add_test_suite(tests_fast fast
    fast/ab_test.cpp
    fast/remove_b_test.cpp # issue #436: REMOVE B
    fast/amp_envelope_test.cpp
    fast/arp_mod_test.cpp
    fast/arp_rate_slider_test.cpp
    fast/arp_test.cpp
    fast/audio_thread_guard_test.cpp
    fast/bar_grid_test.cpp
    fast/chorder_test.cpp
    fast/clip_test.cpp
    fast/clip_launch_test.cpp
    fast/clip_play_test.cpp
    fast/clip_store_test.cpp
    fast/clip_edit_test.cpp
    fast/clip_hidden_notes_test.cpp
    fast/shared_clip_test.cpp
    fast/scene_test.cpp
    fast/scene_launch_test.cpp
    fast/scene_bars_test.cpp
    fast/chain_test.cpp
    fast/chain_play_test.cpp
    fast/scene_tempo_test.cpp
    fast/export_render_test.cpp
    fast/preview_test.cpp # issue #449: FROM SET preview
    fast/clock_test.cpp
    fast/direction_test.cpp
    fast/direction_per_sound_test.cpp # issue #442: Direction per sound
    fast/engine_render_test.cpp
    fast/filter_test.cpp
    fast/filter_envelope_test.cpp
    fast/filter_key_test.cpp # issue #440: Cutoff KEY
    fast/oscillator_test.cpp
    fast/fm_test.cpp
    fast/instruments_test.cpp
    fast/instrument_dsp_test.cpp
    fast/instrument_synth_test.cpp
    fast/track_channels_test.cpp
    fast/track_solo_test.cpp
    fast/track_fx_test.cpp
    fast/midi_fx_chord_arp_test.cpp
    fast/print_fx_test.cpp
    fast/midi_fx_test.cpp
    fast/glide_test.cpp
    fast/glide_land_test.cpp
    fast/sound_channels_test.cpp
    fast/vari_test.cpp
    fast/pitch_env_test.cpp
    fast/offset_test.cpp
    fast/offset_slide_test.cpp
    fast/tremolo_test.cpp
    fast/distortion_test.cpp
    fast/bitcrusher_test.cpp
    fast/lofi_test.cpp
    fast/autopan_test.cpp
    fast/rate_mod_test.cpp
    fast/delay_effect_test.cpp
    fast/eq_test.cpp
    fast/comp_effect_test.cpp
    fast/comp_key_test.cpp
    fast/gate_effect_test.cpp
    fast/chop_effect_test.cpp
    fast/reverb_effect_test.cpp
    fast/track_filter_test.cpp
    fast/track_compressor_test.cpp
    fast/master_chain_test.cpp
    fast/cue_test.cpp
    fast/click_test.cpp
    fast/audition_test.cpp
    fast/hear_test.cpp
    fast/modulation_test.cpp
    fast/modulation_lfo_test.cpp
    fast/modulation_env_test.cpp
    fast/modulation_note_test.cpp
    fast/modulation_random_test.cpp
    fast/modulation_step_test.cpp
    fast/modulation_scene_test.cpp
    fast/modulation_sound_test.cpp
    fast/modulation_fx_test.cpp
    fast/modulation_master_test.cpp
    fast/modulation_gate_test.cpp
    fast/modulation_macro_ops_test.cpp
    fast/modulation_settings_test.cpp
    fast/modulation_lengths_test.cpp
    fast/modulation_sel_test.cpp
    fast/modulation_readout_test.cpp
    fast/panic_test.cpp
    fast/reverb_network_test.cpp
    fast/sends_removed_test.cpp
    fast/analysis_tap_test.cpp
    fast/engine_input_test.cpp
    fast/engine_isolation_test.cpp
    fast/hum_to_clip_test.cpp
    fast/input_mapping_test.cpp
    fast/double_from_chars_test.cpp
    fast/key_detect_test.cpp
    fast/licence_headers_test.cpp
    fast/loop_test.cpp
    fast/meter_test.cpp
    fast/meter_sync_test.cpp
    fast/offline_harness_test.cpp
    fast/played_notes_test.cpp
    fast/add_last_test.cpp
    fast/record_test.cpp
    fast/pitch_shift_test.cpp
    fast/time_stretch_test.cpp
    fast/stretch_render_test.cpp
    fast/warp_test.cpp
    fast/resampler_test.cpp
    fast/sampler_test.cpp
    fast/set_state_test.cpp
    fast/set_undo_engine_test.cpp
    fast/set_clips_test.cpp
    fast/set_modulators_test.cpp
    fast/duplicate_track_test.cpp
    fast/slice_detect_test.cpp
    fast/slices_test.cpp
    fast/keymap_test.cpp
    fast/keymap_varispeed_test.cpp
    fast/speech_sound_test.cpp
    fast/speech_tune_test.cpp
    fast/speech_movement_test.cpp
    fast/speech_colour_test.cpp
    fast/speech_early_test.cpp
    fast/speech_robot_test.cpp
    fast/speech_phrase_loop_test.cpp
    fast/speech_direction_test.cpp
    fast/speech_mod_test.cpp
    fast/speech_engine_test.cpp
    fast/speech_world_mode_test.cpp # issue #420: MODE WORLD
    fast/snapshot_exchange_test.cpp
    fast/sound_shape_test.cpp
    fast/spsc_queue_test.cpp
    fast/take_test.cpp
    fast/take_rec_test.cpp
    fast/tape_per_sound_test.cpp
    fast/tape_resume_test.cpp
    fast/tape_test.cpp
    fast/track_listen_test.cpp
    fast/transport_test.cpp
    fast/trim_snap_test.cpp
    fast/version_test.cpp)

# Issue #247: the instruments pack builder's sample processing (tools/, no JUCE).
target_link_libraries(tests_fast PRIVATE instrument_dsp)

# Issue #207: the licence header test scans the repo's own source folders.
target_compile_definitions(tests_fast PRIVATE PUN_REPO_ROOT="${PROJECT_SOURCE_DIR}")

pun_add_test_suite(tests_slow slow
    slow/engine_render_stress_test.cpp
    slow/key_detect_benchmark_test.cpp
    slow/render_benchmark_test.cpp
    slow/reverb_network_benchmark_test.cpp
    slow/sampler_stress_test.cpp
    slow/snapshot_exchange_stress_test.cpp
    slow/sound_shape_benchmark_test.cpp
    slow/spsc_queue_stress_test.cpp
    slow/time_stretch_quality_test.cpp
    support/benchmark.cpp)

# The render benchmark (issue #7) writes render_benchmark.csv and
# input_benchmark.csv here, next to the tests, for later phases to compare.
target_compile_definitions(tests_slow PRIVATE PUN_BENCHMARK_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}")

# Offline render harness as a command-line tool (issue #3): renders the engine
# to a WAV file for inspection and prints the render speed. Links the
# allocation trap like the test suites, since it runs the render path.
add_executable(offline_render tools/offline_render_main.cpp)
target_link_libraries(offline_render PRIVATE engine engine_alloc_hook)
pun_crt_reports(offline_render)
target_include_directories(offline_render PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
pun_target_defaults(offline_render)
pun_precompile_std(offline_render)
pun_check_engine_isolation(offline_render)

add_test(NAME "fast.offline render tool writes a WAV file"
    COMMAND offline_render --seconds 1 --random-blocks
            --out "${CMAKE_CURRENT_BINARY_DIR}/offline_render_smoke.wav")
set_tests_properties("fast.offline render tool writes a WAV file" PROPERTIES LABELS fast)

# Issue #254: the pack builder builds its example pack, every sound
# synthesized (tools/instruments/examples/synth-demo: FM, a plucked string, a
# kit with round robins, a noise bed, each through the lo-fi chain), from its
# folder, and checks each sound by rendering it: exit 0 when all pass. Issue
# #260: the bed is one_pitch across keys 48-72 (a zone per key, one sample).
# Issue #263 (ADR 0307): FM BASS, a looped FM sound saturated hard, plays
# VARISPEED by default (no pitch-cache copies) and passes the click check
# against its own seam-free score; the report says so (a second test, after
# the build).
if(TARGET make_instruments_pack)
    add_test(NAME "fast.pack builder builds the synth demo pack from its folder"
        COMMAND make_instruments_pack
                --recipes "${PROJECT_SOURCE_DIR}/tools/instruments/examples/synth-demo"
                --out "${CMAKE_CURRENT_BINARY_DIR}/synth_demo_pack")
    set_tests_properties("fast.pack builder builds the synth demo pack from its folder" PROPERTIES LABELS fast
        FIXTURES_SETUP synth_demo_pack)
    add_test(NAME "fast.pack builder plays the synth demo looped FM BASS VARISPEED"
        COMMAND "${CMAKE_COMMAND}"
                "-DREPORT=${CMAKE_CURRENT_BINARY_DIR}/synth_demo_pack/build-report.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_synth_demo_report.cmake")
    set_tests_properties("fast.pack builder plays the synth demo looped FM BASS VARISPEED" PROPERTIES LABELS fast
        FIXTURES_REQUIRED synth_demo_pack)
endif()

# Platform tests (issues #5, #6): the audio device adapter against a fake JUCE
# driver, and the input sources, manager and mapping files. These link
# platform (and so JUCE), so they are a separate
# executable outside the engine isolation check, built only with JUCE. Same
# "fast" label and test-name prefix as tests_fast.
if(TARGET platform)
    add_executable(tests_platform_fast
        fast/audio_device_adapter_test.cpp
        fast/app_folders_test.cpp
        fast/home_path_test.cpp
        fast/document_copy_test.cpp
        fast/input_permission_test.cpp
        fast/audio_device_opening_test.cpp
        fast/cue_device_test.cpp
        fast/rt_priority_test.cpp
        fast/computer_keyboard_source_test.cpp
        fast/input_manager_test.cpp
        fast/mapping_file_test.cpp
        fast/midi_input_source_test.cpp
        fast/take_library_test.cpp
        fast/recent_sounds_test.cpp
        fast/clip_library_test.cpp
        fast/sound_file_test.cpp
        fast/set_file_test.cpp
        fast/keymap_set_test.cpp
        fast/speech_set_test.cpp
        fast/pack_file_test.cpp
        fast/dspreset_import_test.cpp
        fast/set_fuzz_test.cpp
        fast/set_migration_test.cpp
        fast/legacy_sends_test.cpp
        fast/set_save_stream_test.cpp
        fast/sfz_import_test.cpp
        fast/set_io_test.cpp
        fast/export_resampler_test.cpp
        fast/export_mp3_test.cpp
        fast/export_opus_test.cpp
        fast/export_writer_test.cpp
        support/mp3_decoder.cpp
        support/opus_decoder.cpp
        support/pump_messages.cpp)
    target_link_libraries(tests_platform_fast PRIVATE platform engine_alloc_hook Catch2::Catch2WithMain)
    pun_crt_reports(tests_platform_fast)
    # The Opus files (issue #383) read back with libopus and libogg directly.
    target_link_libraries(tests_platform_fast PRIVATE opus_codec ogg_pages)
    # Issue #349: the VOICES pack and its builder's allow-list; with speech, its
    # voices listed after an install (the ONNX Runtime this build ships).
    target_sources(tests_platform_fast PRIVATE fast/voice_pack_test.cpp fast/voice_downloads_test.cpp) # + issue #394
    target_include_directories(tests_platform_fast PRIVATE "${PROJECT_SOURCE_DIR}/tools")
    # Issue #400: a pack of a voice with a non-ASCII name built with the builder.
    if(TARGET voices_pack_builder)
        target_link_libraries(tests_platform_fast PRIVATE voices_pack_builder)
        target_compile_definitions(tests_platform_fast PRIVATE PUN_TEST_VOICES_BUILDER=1)
    endif()
    if(TARGET speech)
        target_link_libraries(tests_platform_fast PRIVATE speech)
        target_compile_definitions(tests_platform_fast PRIVATE PUN_TEST_SPEECH=1)
        if(PUN_NEURAL_RUNTIME)
            target_compile_definitions(tests_platform_fast PRIVATE "PUN_TEST_NEURAL_RUNTIME=\"${PUN_NEURAL_RUNTIME}\"")
        endif()
    endif()
    # The MP3 encoder (issue #361), platform's own: tested with a disk that fills up.
    target_include_directories(tests_platform_fast PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/platform/src")
    # JUCE's MP3 decoder, compiled for the tests only: its flag comes before the header.
    set_source_files_properties(support/mp3_decoder.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    # Issue #200: the stored sets of each format change (tests/data/sets).
    target_compile_definitions(tests_platform_fast PRIVATE PUN_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_sources(tests_platform_fast PRIVATE fast/instance_socket_test.cpp) # issue #345
        target_link_libraries(tests_platform_fast PRIVATE ui_model) # the command line it carries
    elseif(WIN32)
        target_sources(tests_platform_fast PRIVATE fast/instance_pipe_test.cpp) # issue #365
        target_link_libraries(tests_platform_fast PRIVATE ui_model)
    endif()
    pun_target_defaults(tests_platform_fast)
    pun_precompile_juce_tests(tests_platform_fast)
    pun_discover_tests(tests_platform_fast fast SPLIT_RT_GUARD)
endif()

# Speech (issue #347, ADR 0374): links speech, which the engine isolation check
# keeps out of tests_fast. Same "fast" label and test-name prefix.
if(TARGET speech)
    add_executable(tests_speech_fast
        fast/speech_test.cpp
        fast/speech_syllables_test.cpp
        fast/speech_quotes_test.cpp # issue #412: quoted words are one note
        fast/speech_hold_test.cpp # issue #364
        fast/speech_held_vowel_test.cpp # issue #414: held vowels move
        fast/speech_closing_test.cpp # issue #415: closing consonants end with the note
        fast/speech_render_test.cpp # issue #350: with the engine
        fast/speech_neural_test.cpp # issue #348: NEURAL voices
        fast/speech_japanese_test.cpp # issue #395: Japanese through OpenJTalk
        fast/speech_japanese_classic_test.cpp # issue #397: CLASSIC reads kanji through it
        fast/speech_plus_languages_test.cpp # issue #398: piper-plus's other languages
        fast/speech_world_test.cpp # issue #419: WORLD analysis and resynthesis
        fast/speech_world_classic_test.cpp # issue #420: MODE WORLD with a CLASSIC voice
        fast/speech_pack_languages_test.cpp # issue #427: eSpeak NG dictionaries from VOICES packs
        fast/speech_dictionary_bytes_test.cpp # issue #429: the same dictionary bytes every run
        fast/speech_voice_pitch_test.cpp) # issue #407: the voices' speaking pitch
    # The allocation hook: the WORLD voice's guard test (issue #419).
    target_link_libraries(tests_speech_fast PRIVATE speech speech_render pun_world engine_alloc_hook Catch2::Catch2WithMain)
    pun_crt_reports(tests_speech_fast)
    # The ONNX Runtime this build ships, loaded by its path in the download.
    if(PUN_NEURAL_RUNTIME)
        target_compile_definitions(tests_speech_fast PRIVATE "PUN_TEST_NEURAL_RUNTIME=\"${PUN_NEURAL_RUNTIME}\"")
    endif()
    # The OpenJTalk dictionary fetched for the tests (issue #395).
    if(DEFINED openjtalk_dic_SOURCE_DIR)
        target_compile_definitions(tests_speech_fast PRIVATE "PUN_TEST_OPENJTALK_DIC=\"${openjtalk_dic_SOURCE_DIR}\"")
    endif()
    # piper-plus's English and Mandarin data fetched for the tests (issue #398),
    # and its golden fixtures (tests/data/piper-plus).
    if(DEFINED piper_plus_data_SOURCE_DIR)
        target_compile_definitions(tests_speech_fast PRIVATE "PUN_TEST_PIPER_PLUS_DATA=\"${piper_plus_data_SOURCE_DIR}\"")
    endif()
    target_compile_definitions(tests_speech_fast PRIVATE PUN_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
    # The VOICES packs' eSpeak NG dictionaries (issue #427), as make_speech_data
    # makes them for the packs: the tests speak each.
    get_property(pack_folder GLOBAL PROPERTY PUN_SPEECH_PACK_FOLDER)
    get_property(pack_dictionaries GLOBAL PROPERTY PUN_SPEECH_PACK_DICTIONARIES)
    list(JOIN pack_dictionaries "," pack_dictionaries)
    add_dependencies(tests_speech_fast speech_pack_dictionaries)
    target_compile_definitions(tests_speech_fast PRIVATE "PUN_TEST_ESPEAK_PACKS=\"${pack_folder}\""
        "PUN_TEST_ESPEAK_PACK_CODES=\"${pack_dictionaries}\""
        # The tool itself and its sources, run again by the test (issue #429).
        "PUN_TEST_MAKE_SPEECH_DATA=\"$<TARGET_FILE:make_speech_data>\""
        "PUN_TEST_ESPEAK_SOURCE=\"${espeak-ng_SOURCE_DIR}\"")
    # syllables.hpp, the split without the voice.
    target_include_directories(tests_speech_fast PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/speech/src")
    pun_target_defaults(tests_speech_fast)
    pun_precompile_tests(tests_speech_fast)
    pun_discover_tests(tests_speech_fast fast SPLIT_RT_GUARD)
endif()

# UI model tests (issue #76): the frame layout, the switcher and the view
# model (app/model). ui_model is JUCE-free but lives under app/, which the
# engine isolation check keeps out of tests_fast, so it has its own
# executable, built with the app. Same "fast" label and test-name prefix.
if(TARGET ui_model AND TARGET ui_controls)
    # Issue #77: also the control primitives (ui_controls, with JUCE), clicked
    # in a real window with the platform's keyboard source listening.
    add_executable(tests_app_fast
        fast/about_panel_ui_test.cpp
        fast/about_view_test.cpp
        fast/assign_mode_test.cpp
        fast/assign_mode_ui_test.cpp
        fast/channels_shape_test.cpp
        fast/channels_shape_ui_test.cpp
        fast/clip_bar_test.cpp
        fast/clip_bar_ui_test.cpp
        fast/clip_text_test.cpp
        fast/clip_text_ui_test.cpp
        fast/control_dump_test.cpp
        fast/controls_test.cpp
        fast/controls_ui_test.cpp
        fast/demo_device_test.cpp
        fast/demo_learn_test.cpp
        fast/demo_settings_test.cpp
        fast/desktop_window_ui_test.cpp
        fast/export_panel_test.cpp
        fast/export_panel_ui_test.cpp
        fast/factory_sounds_test.cpp
        fast/factory_sounds_render_test.cpp
        fast/feedback_test.cpp
        fast/fm_shape_test.cpp
        fast/fm_shape_ui_test.cpp
        fast/frame_capture_test.cpp
        fast/frame_layout_test.cpp
        fast/free_knob_test.cpp
        fast/from_set_test.cpp
        fast/from_set_panel_test.cpp
        fast/from_set_panel_ui_test.cpp
        fast/from_set_preview_test.cpp
        fast/free_knob_ui_test.cpp
        fast/gif_decoder_test.cpp
        fast/get_voices_test.cpp
        fast/get_voices_ui_test.cpp
        fast/gl_shaders_test.cpp
        fast/help_topics_test.cpp
        fast/hum_panel_ui_test.cpp
        fast/hum_preview_test.cpp
        fast/hum_sing_test.cpp
        fast/import_sound_test.cpp
        fast/import_sound_ui_test.cpp
        fast/instruments_tab_test.cpp
        fast/instruments_ui_test.cpp
        fast/keep_pitch_shape_test.cpp
        fast/keymap_actions_test.cpp
        fast/keymap_actions_ui_test.cpp
        fast/keymap_edit_test.cpp
        fast/keymap_edit_ui_test.cpp
        fast/keymap_undo_test.cpp
        fast/keymap_varispeed_edit_test.cpp
        fast/keymap_varispeed_ui_test.cpp
        fast/launch_test.cpp
        fast/layer_cache_test.cpp
        fast/layer_cache_ui_test.cpp
        fast/licence_panel_ui_test.cpp
        fast/licence_view_test.cpp
        fast/keep_pitch_shape_ui_test.cpp
        fast/macro_knobs_test.cpp
        fast/macro_knobs_ui_test.cpp
        fast/mapping_list_test.cpp
        fast/mappings_panel_ui_test.cpp
        fast/master_cue_device_ui_test.cpp
        fast/master_tab_test.cpp
        fast/master_tab_ui_test.cpp
        fast/midi_fx_copy_test.cpp
        fast/midi_fx_copy_ui_test.cpp
        fast/midi_fx_row_test.cpp
        fast/midi_fx_row_ui_test.cpp
        fast/print_fx_ui_test.cpp
        fast/mod_brackets_test.cpp
        fast/mod_brackets_ui_test.cpp
        fast/mod_lengths_ui_test.cpp
        fast/mod_targets_test.cpp
        fast/mod_targets_ui_test.cpp
        fast/modulators_editor_test.cpp
        fast/modulators_editor_ui_test.cpp
        fast/modulators_gate_test.cpp
        fast/modulators_scene_test.cpp
        fast/modulators_scene_ui_test.cpp
        fast/modulators_tab_test.cpp
        fast/modulators_tab_ui_test.cpp
        fast/osc_sound_test.cpp
        fast/osc_sound_ui_test.cpp
        fast/speech_panel_test.cpp
        fast/speech_singing_panel_test.cpp
        fast/speech_kind_defaults_test.cpp
        fast/speech_panel_ui_test.cpp
        fast/own_sounds_test.cpp
        fast/own_sounds_ui_test.cpp
        fast/pack_tabs_test.cpp
        fast/pack_tabs_ui_test.cpp
        fast/pitch_env_shape_test.cpp
        fast/pitch_env_shape_ui_test.cpp
        fast/panel_knobs_master_mod_test.cpp
        fast/panel_knobs_master_mod_ui_test.cpp
        fast/panel_knobs_test.cpp
        fast/panel_knobs_ui_test.cpp
        fast/punk_render_args_test.cpp # issue #469: punk-render's command line
        fast/punk_render_test.cpp      # issue #469: the program, end to end
        fast/rate_mod_ui_test.cpp
        fast/arp_rate_mod_ui_test.cpp
        fast/recent_sets_test.cpp
        fast/recovery_test.cpp
        fast/recovery_ui_test.cpp
        fast/saved_sound_test.cpp
        fast/saved_sound_ui_test.cpp
        fast/scene_clip_list_test.cpp
        fast/scene_clip_list_ui_test.cpp
        fast/scene_tempo_ui_test.cpp
        fast/scenes_view_test.cpp
        fast/scenes_view_ui_test.cpp
        fast/set_session_test.cpp
        fast/set_session_ui_test.cpp
        fast/settings_cue_ui_test.cpp
        fast/remove_b_shape_test.cpp # issue #436: REMOVE B in SHAPE
        fast/shape_controls_test.cpp
        fast/shape_fixed_layout_test.cpp # issue #444: the fixed layout
        fast/filter_key_shape_test.cpp # issue #440: Cutoff HZ / KEY in SHAPE
        fast/shape_panels_test.cpp
        fast/shape_panels_ui_test.cpp
        fast/shape_release_test.cpp
        fast/shape_test.cpp
        fast/shape_ui_test.cpp
        fast/shape_zoom_test.cpp
        fast/shape_zoom_ui_test.cpp
        fast/shortcut_ui_test.cpp
        fast/slices_shape_test.cpp
        fast/slices_shape_ui_test.cpp
        fast/slice_to_clip_test.cpp
        fast/slice_to_clip_ui_test.cpp
        fast/song_chain_test.cpp
        fast/song_chain_ui_test.cpp
        fast/sound_in_test.cpp
        fast/sound_in_ui_test.cpp
        fast/sound_picker_ui_test.cpp
        fast/spectrum_test.cpp
        fast/switcher_test.cpp
        fast/switcher_tiles_ui_test.cpp
        fast/tempo_from_loop_test.cpp
        fast/tempo_from_loop_ui_test.cpp
        fast/text_cache_test.cpp
        fast/top_bar_test.cpp
        fast/top_bar_ui_test.cpp
        fast/track_fx_comp_ui_test.cpp
        fast/track_fx_gate_ui_test.cpp
        fast/track_fx_chop_ui_test.cpp
        fast/track_fx_copy_test.cpp
        fast/track_fx_copy_ui_test.cpp
        fast/track_fx_move_test.cpp
        fast/track_fx_move_ui_test.cpp
        fast/track_fx_spectrum_test.cpp
        fast/track_fx_spectrum_ui_test.cpp
        fast/track_fx_tab_test.cpp
        fast/track_fx_tab_ui_test.cpp
        fast/track_reset_test.cpp
        fast/tracks_row_test.cpp
        fast/tracks_row_ui_test.cpp
        fast/trim_audition_test.cpp
        fast/vari_shape_test.cpp
        fast/vari_shape_ui_test.cpp
        fast/set_history_test.cpp
        fast/set_history_modulators_test.cpp
        fast/clip_undo_test.cpp
        fast/shape_undo_test.cpp
        fast/set_history_channel_test.cpp
        fast/sound_undo_test.cpp
        fast/set_history_midi_fx_test.cpp
        fast/set_history_scenes_test.cpp
        fast/set_history_tracks_test.cpp
        fast/set_undo_every_action_ui_test.cpp
        fast/utility_window_undo_test.cpp
        fast/view_model_test.cpp
        fast/visuals_test.cpp
        fast/visuals_ui_test.cpp
        fast/warp_shape_test.cpp
        fast/warp_shape_ui_test.cpp
        fast/window_placement_test.cpp
        fast/window_placement_ui_test.cpp
        support/app_actions.cpp
        support/desktop_lock.cpp
        support/desktop_window.cpp
        support/headless_window.cpp
        support/pump_messages.cpp
        support/ui_clock.cpp)
    # Issue #465: ui_utility, the utility window's content.
    target_link_libraries(tests_app_fast PRIVATE ui_model ui_controls ui_utility platform engine_alloc_hook
                                                 Catch2::Catch2WithMain)
    # Issue #469: punk-render's plain part, and the program the smoke test runs.
    if(TARGET punk_render)
        target_link_libraries(tests_app_fast PRIVATE punk_render_args export_job)
        add_dependencies(tests_app_fast punk_render)
        target_compile_definitions(tests_app_fast PRIVATE PUN_PUNK_RENDER_EXE="$<TARGET_FILE:punk_render>")
    endif()
    pun_crt_reports(tests_app_fast)
    # Issue #265: on Linux a failed X request (a window manager's atom that a
    # bare Xvfb lacks) is ignored, as the app's JUCE handler does, instead of
    # ending the test (support/x11_errors.cpp).
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        find_package(X11 REQUIRED)
        target_sources(tests_app_fast PRIVATE support/x11_errors.cpp)
        target_link_libraries(tests_app_fast PRIVATE X11::X11)
    endif()
    target_include_directories(tests_app_fast PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    # Issue #89: the shipped default GIFs.
    target_compile_definitions(tests_app_fast PRIVATE PUN_ASSETS_DIR="${PROJECT_SOURCE_DIR}/assets")
    pun_target_defaults(tests_app_fast)
    pun_precompile_juce_tests(tests_app_fast)
    catch_discover_tests(tests_app_fast
        TEST_SPEC "~[desktop]~[slow]"
        TEST_PREFIX "fast."
        PROPERTIES LABELS fast
        DISCOVERY_MODE PRE_TEST)
    # Issue #80: the cases tagged [desktop] open a real window and need the
    # OS keyboard focus, which is one per desktop: run in parallel, they took
    # it from each other (the top bar's case failed under load, ADR 0106).
    # They share a lock, so they run one at a time; the rest stays parallel.
    # Issue #156: across ctest runs (two worktrees at once) a named lock in
    # the test executable does the same (support/desktop_lock.cpp).
    # Issue #173: the focus cases run in a headless window (JUCE's focus,
    # no OS window), so they are not [desktop] and run in parallel.
    catch_discover_tests(tests_app_fast
        TEST_SPEC "[desktop]~[slow]"
        TEST_PREFIX "fast."
        PROPERTIES LABELS fast RESOURCE_LOCK desktop_focus
        DISCOVERY_MODE PRE_TEST)
    # Issue #160: cases tagged [slow] (timed: the live engine's deadline while
    # an export runs) are in the slow suite, one test at a time.
    catch_discover_tests(tests_app_fast
        TEST_SPEC "[slow]"
        TEST_PREFIX "slow."
        PROPERTIES LABELS slow RUN_SERIAL TRUE
        DISCOVERY_MODE PRE_TEST)
endif()

# Issue #65: the [rt-guard] test cases must carry both labels, or the daily
# loop silently skips them (release -L fast) or finds none (debug -L rt-guard).
add_test(NAME "fast.rt-guard tests carry both labels"
    COMMAND "${CMAKE_COMMAND}"
            "-DCTEST=${CMAKE_CTEST_COMMAND}"
            "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_rt_guard_labels.cmake")
set_tests_properties("fast.rt-guard tests carry both labels" PROPERTIES LABELS "fast;rt-guard")
