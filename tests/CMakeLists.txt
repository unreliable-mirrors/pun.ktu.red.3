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

include(Catch)

function(pun_add_test_suite name label)
    add_executable(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE engine engine_alloc_hook Catch2::Catch2WithMain)
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    pun_target_defaults(${name})
    pun_check_engine_isolation(${name})
    catch_discover_tests(${name}
        TEST_PREFIX "${label}."
        PROPERTIES LABELS ${label}
        DISCOVERY_MODE PRE_TEST)
endfunction()

pun_add_test_suite(tests_fast fast
    fast/ab_test.cpp
    fast/amp_envelope_test.cpp
    fast/audio_thread_guard_test.cpp
    fast/bar_grid_test.cpp
    fast/clip_test.cpp
    fast/clip_launch_test.cpp
    fast/clip_play_test.cpp
    fast/clip_store_test.cpp
    fast/clip_edit_test.cpp
    fast/shared_clip_test.cpp
    fast/clock_test.cpp
    fast/direction_test.cpp
    fast/engine_render_test.cpp
    fast/filter_test.cpp
    fast/instruments_test.cpp
    fast/track_channels_test.cpp
    fast/track_fx_test.cpp
    fast/tremolo_test.cpp
    fast/distortion_test.cpp
    fast/engine_input_test.cpp
    fast/engine_isolation_test.cpp
    fast/input_mapping_test.cpp
    fast/key_detect_test.cpp
    fast/loop_test.cpp
    fast/offline_harness_test.cpp
    fast/played_notes_test.cpp
    fast/add_last_test.cpp
    fast/record_test.cpp
    fast/pitch_shift_test.cpp
    fast/resampler_test.cpp
    fast/sampler_test.cpp
    fast/snapshot_exchange_test.cpp
    fast/sound_shape_test.cpp
    fast/spsc_queue_test.cpp
    fast/take_test.cpp
    fast/tape_resume_test.cpp
    fast/tape_test.cpp
    fast/track_listen_test.cpp
    fast/transport_test.cpp
    fast/trim_snap_test.cpp
    fast/version_test.cpp)

pun_add_test_suite(tests_slow slow
    slow/engine_render_stress_test.cpp
    slow/key_detect_benchmark_test.cpp
    slow/render_benchmark_test.cpp
    slow/sampler_stress_test.cpp
    slow/snapshot_exchange_stress_test.cpp
    slow/sound_shape_benchmark_test.cpp
    slow/spsc_queue_stress_test.cpp
    support/benchmark.cpp)

# The render benchmark (issue #7) writes render_benchmark.csv and
# input_benchmark.csv here, next to the tests, for later phases to compare.
target_compile_definitions(tests_slow PRIVATE PUN_BENCHMARK_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}")

# Offline render harness as a command-line tool (issue #3): renders the engine
# to a WAV file for inspection and prints the render speed. Links the
# allocation trap like the test suites, since it runs the render path.
add_executable(offline_render tools/offline_render_main.cpp)
target_link_libraries(offline_render PRIVATE engine engine_alloc_hook)
target_include_directories(offline_render PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
pun_target_defaults(offline_render)
pun_check_engine_isolation(offline_render)

add_test(NAME "fast.offline render tool writes a WAV file"
    COMMAND offline_render --seconds 1 --random-blocks
            --out "${CMAKE_CURRENT_BINARY_DIR}/offline_render_smoke.wav")
set_tests_properties("fast.offline render tool writes a WAV file" PROPERTIES LABELS fast)

# Platform tests (issues #5, #6): the audio device adapter against a fake JUCE
# driver, and the input sources, manager and mapping files. These link
# platform (and so JUCE), so they are a separate
# executable outside the engine isolation check, built only with JUCE. Same
# "fast" label and test-name prefix as tests_fast.
if(TARGET platform)
    add_executable(tests_platform_fast
        fast/audio_device_adapter_test.cpp
        fast/audio_device_opening_test.cpp
        fast/computer_keyboard_source_test.cpp
        fast/input_manager_test.cpp
        fast/mapping_file_test.cpp
        fast/midi_input_source_test.cpp
        fast/take_library_test.cpp
        fast/recent_sounds_test.cpp
        fast/clip_library_test.cpp
        fast/sound_file_test.cpp
        support/pump_messages.cpp)
    target_link_libraries(tests_platform_fast PRIVATE platform engine_alloc_hook Catch2::Catch2WithMain)
    target_include_directories(tests_platform_fast PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    pun_target_defaults(tests_platform_fast)
    catch_discover_tests(tests_platform_fast
        TEST_PREFIX "fast."
        PROPERTIES LABELS fast
        DISCOVERY_MODE PRE_TEST)
endif()
