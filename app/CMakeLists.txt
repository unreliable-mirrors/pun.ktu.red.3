# app: the Windows desktop application (ADR 0001). Links platform only;
# engine and JUCE come through it.

juce_add_gui_app(app
    PRODUCT_NAME "pun.ktu.red.3"
    COMPANY_NAME "unreliable-mirrors"
    BUNDLE_ID "red.ktu.pun3"
    VERSION "${PROJECT_VERSION}")

target_sources(app PRIVATE
    src/Main.cpp)

target_compile_definitions(app PRIVATE
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:app,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:app,JUCE_VERSION>")

target_link_libraries(app PRIVATE
    platform)

pun_target_defaults(app)
