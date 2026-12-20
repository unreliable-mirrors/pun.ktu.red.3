# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# app: the Windows desktop application (ADR 0001). Links platform; engine and
# JUCE come through it. For now (issue #5) a device setup and diagnostics
# window; the product UI comes later. Issue #76: the screen frame (src/ui) over
# ui_model (model/: the JUCE-free layout, switcher and view model).
add_subdirectory(model)

# ui_fonts (issue #91): the bundled UI font, OCR A from the Tsukurimashou
# project, compiled into the exe so there is nothing to install or lose. Its
# notice (assets/fonts/OCRA-NOTICE.txt) ships next to it.
juce_add_binary_data(ui_fonts
    NAMESPACE PunFonts
    HEADER_NAME PunFonts.h
    SOURCES "${PROJECT_SOURCE_DIR}/assets/fonts/OCRA.otf")

# ui_visuals (issue #89): the default VISUALS GIFs (ADR 0076), compiled into
# the exe: assets/visuals/defaults/NN.gif (01-10, made from their sources by
# scripts/make-default-gifs.ps1). Only the ones that exist ship.
file(GLOB pun_default_gifs CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/assets/visuals/defaults/[0-9][0-9].gif")
juce_add_binary_data(ui_visuals
    NAMESPACE PunVisuals
    HEADER_NAME PunVisuals.h
    SOURCES ${pun_default_gifs})

# ui_sounds (issue #182, ADR 0208): the factory sounds library, our own JSON
# (assets/sounds/factory-sounds.json, the set's per-track format), compiled in.
juce_add_binary_data(ui_sounds
    NAMESPACE PunSounds
    HEADER_NAME PunSounds.h
    SOURCES "${PROJECT_SOURCE_DIR}/assets/sounds/factory-sounds.json")

# ui_licence (issue #210, ADR 0241): the texts the LICENCE panel shows (the
# AGPLv3's Appropriate Legal Notices), compiled into the exe so they show
# offline: THIRD-PARTY-NOTICES, CONTENT-LICENSE and the AGPLv3 (LICENSE).
juce_add_binary_data(ui_licence
    NAMESPACE PunLicence
    HEADER_NAME PunLicence.h
    SOURCES
        "${PROJECT_SOURCE_DIR}/THIRD-PARTY-NOTICES"
        "${PROJECT_SOURCE_DIR}/CONTENT-LICENSE"
        "${PROJECT_SOURCE_DIR}/LICENSE")

# pun_build_info (issue #401, ADR 0421): the commit, build date and preset the
# ABOUT tab shows, a header made on every build (cmake/PunBuildInfo.cmake;
# rewritten only when it changes). "unknown" without git (a source tarball).
find_package(Git QUIET)
set(pun_build_info_dir "${CMAKE_CURRENT_BINARY_DIR}/build_info")
set(pun_build_info_header "${pun_build_info_dir}/pun_build_info.h")
set(pun_build_info_args
    -DOUT=${pun_build_info_header}
    -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -DGIT=${GIT_EXECUTABLE}
    -DLTO=${PUN_LTO})
file(MAKE_DIRECTORY "${pun_build_info_dir}")
if(NOT EXISTS "${pun_build_info_header}")
    execute_process(COMMAND "${CMAKE_COMMAND}" ${pun_build_info_args} -DCONFIG=${CMAKE_BUILD_TYPE}
                            -P "${PROJECT_SOURCE_DIR}/cmake/PunBuildInfo.cmake")
endif()
add_custom_target(pun_build_info
    COMMAND "${CMAKE_COMMAND}" ${pun_build_info_args} -DCONFIG=$<CONFIG>
            -P "${PROJECT_SOURCE_DIR}/cmake/PunBuildInfo.cmake"
    BYPRODUCTS "${pun_build_info_header}"
    COMMENT "Build info for ABOUT"
    VERBATIM)

# export_job (issue #469, ADR 0492): EXPORT's job (the render feeding the
# writer, the stems, progress, cancel), no GUI code: the EXPORT panel and
# punk-render (cli/) both run it.
add_library(export_job STATIC
    export/ExportJob.cpp
    export/ExportJob.h)
target_include_directories(export_job PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/export")
target_link_libraries(export_job PUBLIC ui_model platform)
pun_target_defaults(export_job)
pun_precompile_juce(export_job)

# punk-render (issue #469, ADR 0492): the command-line renderer.
if(NOT PUN_ANDROID)
    add_subdirectory(cli)
endif()

# ui_controls (issue #77): the theme, the control primitives and their
# gallery, as a library so tests_app_fast can click them in a real window.
add_library(ui_controls STATIC
    src/ui/Theme.cpp
    src/ui/Theme.h
    src/ui/AssignMode.cpp
    src/ui/AssignMode.h
    src/ui/Chain.cpp
    src/ui/Chain.h
    src/ui/ClipBar.cpp
    src/ui/ClipBar.h
    src/ui/Controls.cpp
    src/ui/Controls.h
    src/ui/ControlGallery.cpp
    src/ui/ControlGallery.h
    src/ui/CueOutputs.cpp
    src/ui/CueOutputs.h
    src/ui/SettingsWindow.cpp
    src/ui/SettingsWindow.h
    src/ui/ExportPanel.cpp
    src/ui/ExportPanel.h
    src/ui/FactorySounds.cpp
    src/ui/FactorySounds.h
    src/ui/FilePicker.cpp
    src/ui/FilePicker.h
    src/ui/FrameCapture.cpp
    src/ui/FrameCapture.h
    src/ui/FreeKnob.cpp
    src/ui/FreeKnob.h
    src/ui/FromSet.cpp
    src/ui/FromSet.h
    src/ui/FromSetPanel.cpp
    src/ui/FromSetPanel.h
    src/ui/GetVoices.cpp
    src/ui/GetVoices.h
    src/ui/HumPanel.cpp
    src/ui/HumPanel.h
    src/ui/KeymapEditor.cpp
    src/ui/KeymapEditor.h
    src/ui/LayerCache.cpp
    src/ui/LayerCache.h
    src/ui/BuildInfo.cpp
    src/ui/BuildInfo.h
    src/ui/LicencePanel.cpp
    src/ui/LicencePanel.h
    src/ui/PanelKnobs.cpp
    src/ui/PanelKnobs.h
    src/ui/TopBar.cpp
    src/ui/TopBar.h
    src/ui/MacroKnobs.cpp
    src/ui/MacroKnobs.h
    src/ui/MappingsPanel.cpp
    src/ui/MappingsPanel.h
    src/ui/MasterTab.cpp
    src/ui/MasterTab.h
    src/ui/Modulators.cpp
    src/ui/Modulators.h
    src/ui/MidiFxRow.cpp
    src/ui/MidiFxRow.h
    src/ui/ModBrackets.cpp
    src/ui/ModBrackets.h
    src/ui/SaveSound.cpp
    src/ui/SaveSound.h
    src/ui/SceneClipList.cpp
    src/ui/SceneClipList.h
    src/ui/Scenes.cpp
    src/ui/Scenes.h
    src/ui/SetSession.cpp
    src/ui/SetSession.h
    src/ui/TrackFx.cpp
    src/ui/TrackFx.h
    src/ui/TracksRow.cpp
    src/ui/TracksRow.h
    src/ui/UiClock.cpp
    src/ui/UiClock.h
    src/ui/SoundIn.cpp
    src/ui/SoundIn.h
    src/ui/SoundLoader.cpp
    src/ui/SoundLoader.h
    src/ui/SoundPicker.cpp
    src/ui/SoundPicker.h
    src/ui/SpeechKit.cpp
    src/ui/SpeechKit.h
    src/ui/SpeechPanel.cpp
    src/ui/SpeechPanel.h
    src/ui/SpectrumView.cpp
    src/ui/SpectrumView.h
    src/ui/SwitcherTiles.cpp
    src/ui/SwitcherTiles.h
    src/ui/Shape.cpp
    src/ui/Shape.h
    src/ui/ShapeControls.cpp
    src/ui/ShapeControls.h
    src/ui/Shortcut.h
    src/ui/TextCache.cpp
    src/ui/TextCache.h
    src/ui/TextField.cpp
    src/ui/TextField.h
    src/ui/Visuals.cpp
    src/ui/Visuals.h
    src/ui/WindowPlacement.cpp
    src/ui/WindowPlacement.h)
target_include_directories(ui_controls PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/ui")
target_link_libraries(ui_controls PUBLIC ui_model platform export_job juce_modules PRIVATE ui_fonts ui_visuals ui_sounds ui_licence)
target_include_directories(ui_controls PRIVATE "${pun_build_info_dir}")
add_dependencies(ui_controls pun_build_info)
# Issue #353: SPEECH's words are made by speech_render (not on Android, ADR
# 0380: without it a set's SPEECH sounds play, new words can't be made).
if(TARGET speech_render)
    target_link_libraries(ui_controls PRIVATE speech_render)
    target_compile_definitions(ui_controls PRIVATE PUN_SPEECH_RENDER=1)
else()
    target_compile_definitions(ui_controls PRIVATE PUN_SPEECH_RENDER=0)
endif()
pun_target_defaults(ui_controls)
pun_precompile_juce(ui_controls)

# The utility window's content (--utility: device setup and the engine test
# bench), as a library so tests_app_fast can drive its edits with the set's
# UNDO guard on (issue #465).
add_library(ui_utility STATIC
    src/DeviceSetupComponent.cpp
    src/DeviceSetupComponent.h
    src/RecentClipsComponent.cpp
    src/RecentClipsComponent.h
    src/StepGridComponent.cpp
    src/StepGridComponent.h)
target_include_directories(ui_utility PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(ui_utility PUBLIC ui_controls ui_model platform juce_modules)
pun_target_defaults(ui_utility)
pun_precompile_juce(ui_utility)

# The icon (issue #317, ADR 0355): macOS's .icns is made by JUCE from this;
# Windows' is in src/version.rc.in.
set(pun_app_icon)
if(APPLE)
    set(pun_app_icon ICON_BIG "${PROJECT_SOURCE_DIR}/assets/icon/A-mac-1024.png")
endif()

# macOS (issue #344, ADR 0371): .punk3 is the app's document type, so a double
# click in the Finder opens a set. Its own type (UTI), exported: a document of
# data in one file. Not a kind of zip (public.zip-archive), though it is one, so
# the Finder and Quick Look don't treat it as an archive to unpack. The MIME type
# is the Linux one (packaging/linux). Not .punset, the older sets: the app opens
# them, but doesn't claim them. AppIcon.icns is the name JUCE gives the app's icon.
# The rest of the Info.plist is JUCE's, merged with this.
set(pun_set_type "red.ktu.pun3.set")
set(pun_plist [=[
<plist version="1.0">
<dict>
  <key>CFBundleDocumentTypes</key>
  <array>
    <dict>
      <key>CFBundleTypeName</key><string>pun.ktu.red/3 set</string>
      <key>CFBundleTypeRole</key><string>Editor</string>
      <key>CFBundleTypeIconFile</key><string>AppIcon.icns</string>
      <key>LSHandlerRank</key><string>Owner</string>
      <key>LSItemContentTypes</key><array><string>@pun_set_type@</string></array>
    </dict>
  </array>
  <key>UTExportedTypeDeclarations</key>
  <array>
    <dict>
      <key>UTTypeIdentifier</key><string>@pun_set_type@</string>
      <key>UTTypeDescription</key><string>pun.ktu.red/3 set</string>
      <key>UTTypeIconFile</key><string>AppIcon.icns</string>
      <key>UTTypeConformsTo</key><array><string>public.data</string><string>public.content</string></array>
      <key>UTTypeTagSpecification</key>
      <dict>
        <key>public.filename-extension</key><array><string>punk3</string></array>
        <key>public.mime-type</key><array><string>application/x-punk3</string></array>
      </dict>
    </dict>
  </array>
</dict>
</plist>]=])
string(CONFIGURE "${pun_plist}" pun_plist @ONLY)

# Issue #394: GET VOICES... downloads over https; on Linux JUCE's URL needs curl,
# and juce_modules defines JUCE_USE_CURL=1 there: the app's own define (from
# NEEDS_CURL) must say the same.
set(pun_app_needs_curl FALSE)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(pun_app_needs_curl TRUE)
endif()
juce_add_gui_app(app
    ${pun_app_icon}
    PLIST_TO_MERGE "${pun_plist}"
    PRODUCT_NAME "pun.ktu.red.3"
    COMPANY_NAME "unreliable-mirrors"
    BUNDLE_ID "red.ktu.pun3"
    VERSION "${PROJECT_VERSION}"
    # macOS (issue #268, ADR 0311): the app bundle's Info.plist asks for the
    # microphone (NSMicrophoneUsageDescription), or CoreAudio's inputs stay
    # silent. Not signed (ad hoc at most) until there's an Apple Developer
    # account (before-a-paid-release.md).
    MICROPHONE_PERMISSION_ENABLED TRUE
    MICROPHONE_PERMISSION_TEXT "pun.ktu.red.3 records and plays live input."
    NEEDS_CURL ${pun_app_needs_curl})

target_sources(app PRIVATE
    src/Main.cpp
    src/ui/FrameComponent.cpp
    src/ui/FrameComponent.h)

# Android (issue #273, ADR 0318): juce_add_gui_app makes app a shared library
# there, and JUCE's Java glue (com.rmsl.juce.Java) loads it by the name the
# Projucer's exporter gives it: System.loadLibrary("juce_jni").
if(PUN_ANDROID)
    set_target_properties(app PROPERTIES OUTPUT_NAME juce_jni)
endif()

target_compile_definitions(app PRIVATE
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:app,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:app,JUCE_VERSION>")

# The visible name is pun.ktu.red/3 (ADR 0239). PRODUCT_NAME above stays
# pun.ktu.red.3: it names the exe, and getApplicationName() names the log and
# settings files. Our own version resource replaces JUCE's, so Windows shows
# pun.ktu.red/3 (FileDescription, ProductName) in the taskbar and Task Manager.
configure_file(src/version.rc.in "${CMAKE_CURRENT_BINARY_DIR}/version.rc" @ONLY)
target_compile_definitions(app PRIVATE JUCE_USER_DEFINED_RC_FILE="${CMAKE_CURRENT_BINARY_DIR}/version.rc")

# engine_alloc_hook: in debug builds, allocations on the audio thread (the
# device callback, marked by the engine's guard) are trapped (ADR 0003).
target_link_libraries(app PRIVATE
    platform
    ui_model
    ui_controls
    ui_utility
    engine_alloc_hook)

pun_target_defaults(app)
pun_precompile_juce(app)

# ONNX Runtime beside the program, for the NEURAL voices (issue #348, ADR
# 0412): the build folder holds what ships.
if(COMMAND pun_copy_neural_runtime)
    pun_copy_neural_runtime(app)
endif()
