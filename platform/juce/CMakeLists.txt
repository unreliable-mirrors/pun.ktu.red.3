# juce_modules: the JUCE modules compiled once, as third-party code (no /W4).
#
# JUCE modules are CMake INTERFACE libraries whose .cpp files compile into
# whatever links them. Linking them PRIVATE into one static library and
# re-exporting only their include paths and definitions keeps JUCE out of our
# warning flags and avoids compiling JUCE twice (platform and app).
# Add modules here as platform/ needs them (audio devices arrive with #5).

add_library(juce_modules STATIC)

target_link_libraries(juce_modules
    PRIVATE
        juce::juce_core
        juce::juce_events
        juce::juce_data_structures
        juce::juce_graphics
        juce::juce_gui_basics
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags)

target_compile_definitions(juce_modules
    PUBLIC
        JUCE_STANDALONE_APPLICATION=1
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_DISABLE_JUCE_VERSION_PRINTING=1)

# Re-export what consumers need to include JUCE headers. SYSTEM: our /W4 does
# not apply inside JUCE headers.
target_include_directories(juce_modules SYSTEM
    INTERFACE $<TARGET_PROPERTY:juce_modules,INCLUDE_DIRECTORIES>)
target_compile_definitions(juce_modules
    INTERFACE $<TARGET_PROPERTY:juce_modules,COMPILE_DEFINITIONS>)
