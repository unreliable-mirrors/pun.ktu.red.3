# app: the Windows desktop application (ADR 0001). Links platform; engine and
# JUCE come through it. For now (issue #5) a device setup and diagnostics
# window; the product UI comes later.

juce_add_gui_app(app
    PRODUCT_NAME "pun.ktu.red.3"
    COMPANY_NAME "unreliable-mirrors"
    BUNDLE_ID "red.ktu.pun3"
    VERSION "${PROJECT_VERSION}")

target_sources(app PRIVATE
    src/Main.cpp
    src/DeviceSetupComponent.cpp
    src/DeviceSetupComponent.h
    src/RecentClipsComponent.cpp
    src/RecentClipsComponent.h
    src/StepGridComponent.cpp
    src/StepGridComponent.h)

target_compile_definitions(app PRIVATE
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:app,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:app,JUCE_VERSION>")

# engine_alloc_hook: in debug builds, allocations on the audio thread (the
# device callback, marked by the engine's guard) are trapped (ADR 0003).
target_link_libraries(app PRIVATE
    platform
    engine_alloc_hook)

pun_target_defaults(app)
pun_precompile_juce(app)
