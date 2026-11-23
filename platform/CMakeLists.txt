# platform: adapters implementing the engine's interfaces with JUCE
# (audio device, MIDI, files, input sources; ADR 0001). Links engine + JUCE.

add_subdirectory(juce)

add_library(platform STATIC
    src/platform.cpp
    src/audio_device_adapter.cpp
    src/settings_file.cpp
    src/test_tone.cpp)
add_library(pun::platform ALIAS platform)

target_include_directories(platform PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include")

target_link_libraries(platform
    PUBLIC
        engine
        juce_modules)

pun_target_defaults(platform)
