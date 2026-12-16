# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# platform: adapters implementing the engine's interfaces with JUCE
# (audio device, MIDI, files, input sources; ADR 0001). Links engine + JUCE.

add_subdirectory(juce)
add_subdirectory(lame)
add_subdirectory(opus)

add_library(platform STATIC
    src/platform.cpp
    src/app_folders.cpp
    src/home_path.cpp
    src/document_copy.cpp
    src/input_permission.cpp
    src/process_clock.cpp
    src/rt_priority.cpp
    src/audio_device_adapter.cpp
    src/settings_file.cpp
    src/take_library.cpp
    src/recent_sounds.cpp
    src/clip_library.cpp
    src/sound_file.cpp
    src/dspreset_import.cpp
    src/test_tone.cpp
    src/input_manager.cpp
    src/midi_input_source.cpp
    src/computer_keyboard_source.cpp
    src/mapping_file.cpp
    src/set_file.cpp
    src/pack_file.cpp
    src/voice_pack.cpp
    src/voice_downloads.cpp
    src/set_io.cpp
    src/recovery_file.cpp
    src/export_resampler.cpp
    src/export_writer.cpp
    src/mp3_encoder.cpp
    src/opus_encoder.cpp
    src/sfz_import.cpp)
add_library(pun::platform ALIAS platform)

# One running app on Linux (issue #345) and Windows (issue #365); JUCE does it on macOS.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(platform PRIVATE src/instance_socket.cpp)
elseif(WIN32)
    target_sources(platform PRIVATE src/instance_pipe.cpp)
endif()

target_include_directories(platform PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include")

target_link_libraries(platform
    PUBLIC
        engine
        juce_modules
    PRIVATE
        lame_mp3
        opus_file)

pun_target_defaults(platform)
pun_precompile_juce(platform)
