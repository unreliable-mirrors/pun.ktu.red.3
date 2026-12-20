# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# punk-render (issue #469, ADR 0492): renders a .punk3 set to audio files
# from the command line, as EXPORT does. No window, no audio device.
#
#   punk_render_args  the command line, the range and the output's name, the
#                     warnings: plain C++ over ui_model (no JUCE), unit
#                     tested in tests_app_fast
#   punk_render       the program, punk-render(.exe): a JUCE console app
#                     running export_job (the EXPORT panel's job)

add_library(punk_render_args STATIC
    src/render_args.cpp
    src/set_info.cpp
    include/pun/cli/set_info.hpp
    include/pun/cli/render_args.hpp)
target_include_directories(punk_render_args PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(punk_render_args PUBLIC ui_model)
pun_target_defaults(punk_render_args)
pun_precompile_std(punk_render_args)

# On Linux juce_modules defines JUCE_USE_CURL=1 (GET VOICES..., issue #394):
# the program's own define (from NEEDS_CURL) must say the same, as the app's.
set(pun_cli_needs_curl FALSE)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(pun_cli_needs_curl TRUE)
endif()
juce_add_console_app(punk_render
    PRODUCT_NAME "punk-render"
    COMPANY_NAME "unreliable-mirrors"
    VERSION "${PROJECT_VERSION}"
    NEEDS_CURL ${pun_cli_needs_curl})
set_target_properties(punk_render PROPERTIES OUTPUT_NAME "punk-render")
target_sources(punk_render PRIVATE src/punk_render_main.cpp)
target_compile_definitions(punk_render PRIVATE PUN_VERSION="${PROJECT_VERSION}")
# engine_alloc_hook: as the app, debug builds trap allocations on a thread
# marked as the audio thread (ADR 0003).
target_link_libraries(punk_render PRIVATE export_job punk_render_args platform ui_model engine_alloc_hook)
pun_target_defaults(punk_render)
pun_precompile_juce(punk_render)
