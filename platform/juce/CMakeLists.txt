# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# juce_modules: the JUCE modules compiled once, as third-party code (no /W4).
#
# JUCE modules are CMake INTERFACE libraries whose .cpp files compile into
# whatever links them. Linking them PRIVATE into one static library and
# re-exporting only their include paths and definitions keeps JUCE out of our
# warning flags and avoids compiling JUCE twice (platform and app).
# Add modules here as platform/ needs them.

add_library(juce_modules STATIC)

target_link_libraries(juce_modules
    PRIVATE
        juce::juce_core
        juce::juce_events
        juce::juce_data_structures
        juce::juce_graphics
        juce::juce_gui_basics
        juce::juce_audio_basics
        juce::juce_audio_devices
        # WAV, AIFF and FLAC readers for loading sound files (issue #21).
        juce::juce_audio_formats
        # AudioDeviceSelectorComponent for the device window (issue #5).
        # Pulls in juce_audio_processors/juce_audio_formats/juce_gui_extra;
        # plugin hosting stays off (JUCE_PLUGINHOST_* default to 0, ADR 0007).
        juce::juce_audio_utils
        # The UI is drawn through an OpenGL context (issue #76, ADR 0032).
        juce::juce_opengl
        juce::juce_recommended_config_flags)

# Link-time optimisation only for shipping builds (PUN_LTO, the dist preset;
# issue #71, ADR 0083). /GL on the JUCE objects makes every executable that
# links them (the app, tests_platform_fast) link with /LTCG, ~50 s each time.
if(PUN_LTO)
    target_link_libraries(juce_modules PRIVATE juce::juce_recommended_lto_flags)
endif()

target_compile_definitions(juce_modules
    PUBLIC
        JUCE_STANDALONE_APPLICATION=1
        JUCE_WEB_BROWSER=0
        JUCE_DISABLE_JUCE_VERSION_PRINTING=1
        JUCE_WASAPI=1
        # DirectSound only as a cue device when WASAPI lists none (issue #103).
        JUCE_DIRECTSOUND=1
        JUCE_USE_WINDOWS_MIDI_SERVICES=0)

# ASIO (issue #5). The Steinberg ASIO SDK is not in this repo: its licence
# (Steinberg's proprietary licence or GPLv3) is the project owner's choice.
# Download it from Steinberg (https://www.steinberg.net/asiosdk) and unzip it
# so that ${PUN_ASIO_SDK_DIR}/common/iasiodrv.h exists; the default location
# is external/ASIOSDK in the repo (gitignored). ASIO is compiled in only when
# the SDK is found and PUN_ENABLE_ASIO is ON; otherwise the build is WASAPI
# only. JUCE then uses the SDK's own iasiodrv.h (JUCE_ASIO_USE_EXTERNAL_SDK).
option(PUN_ENABLE_ASIO "Build with ASIO when the ASIO SDK is found at PUN_ASIO_SDK_DIR." ON)
set(PUN_ASIO_SDK_DIR "${PROJECT_SOURCE_DIR}/external/ASIOSDK" CACHE PATH
    "Folder of the Steinberg ASIO SDK (the one containing common/iasiodrv.h).")

if(WIN32 AND PUN_ENABLE_ASIO AND EXISTS "${PUN_ASIO_SDK_DIR}/common/iasiodrv.h")
    message(STATUS "ASIO: enabled (SDK at ${PUN_ASIO_SDK_DIR}).")
    target_compile_definitions(juce_modules PUBLIC JUCE_ASIO=1 JUCE_ASIO_USE_EXTERNAL_SDK=1)
    target_include_directories(juce_modules SYSTEM PRIVATE "${PUN_ASIO_SDK_DIR}/common")
elseif(NOT WIN32)
    target_compile_definitions(juce_modules PUBLIC JUCE_ASIO=0)
else()
    message(STATUS "ASIO: disabled (no ASIO SDK at '${PUN_ASIO_SDK_DIR}', or PUN_ENABLE_ASIO=OFF). WASAPI only.")
    target_compile_definitions(juce_modules PUBLIC JUCE_ASIO=0)
endif()

# GET VOICES... (issue #394, ADR 0416) downloads over https with JUCE's URL:
# WinINet on Windows, NSURLSession on macOS, libcurl on Linux (libcurl4-openssl-dev,
# already among the packages the Linux build needs). Elsewhere curl is off.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(juce_modules PUBLIC JUCE_USE_CURL=1)
    target_link_libraries(juce_modules PUBLIC juce::pkgconfig_JUCE_CURL_LINUX_DEPS)
else()
    target_compile_definitions(juce_modules PUBLIC JUCE_USE_CURL=0)
endif()

# Linux (ADR 0311): ALSA, then JACK. JUCE loads libjack at run time (dlopen),
# so JACK needs only its headers to build (libjack-jackd2-dev); without them
# the build is ALSA only.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_path(PUN_JACK_INCLUDE_DIR jack/jack.h)
    if(PUN_JACK_INCLUDE_DIR)
        message(STATUS "JACK: enabled (headers at ${PUN_JACK_INCLUDE_DIR}).")
        target_compile_definitions(juce_modules PUBLIC JUCE_JACK=1)
    else()
        message(STATUS "JACK: disabled (no jack/jack.h). ALSA only.")
    endif()
endif()

# Re-export what consumers need to include JUCE headers. SYSTEM: our /W4 does
# not apply inside JUCE headers.
target_include_directories(juce_modules SYSTEM
    INTERFACE $<TARGET_PROPERTY:juce_modules,INCLUDE_DIRECTORIES>)
target_compile_definitions(juce_modules
    INTERFACE $<TARGET_PROPERTY:juce_modules,COMPILE_DEFINITIONS>)
