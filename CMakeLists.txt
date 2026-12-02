# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

cmake_minimum_required(VERSION 3.25...4.2)

project(pun_ktu_red_3
    VERSION 3.0.1
    DESCRIPTION "pun.ktu.red.3: a sampler and instrument built to be played live"
    LANGUAGES C CXX)

if(NOT PROJECT_IS_TOP_LEVEL)
    message(FATAL_ERROR "pun.ktu.red.3 is meant to be built as the top-level project.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# No C++20 modules are used. Without this, CMake (3.28+) scans every source for
# them and Ninja loads a dyndep file per target; Ninja 1.12's dyndep handling
# hit "Assertion failed: edge && !edge->outputs_ready()" (build.cc:423) and
# aborted every release build once ui_model gained a source.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

option(PUN_BUILD_APP "Build platform/ and app/ (pulls in JUCE). OFF gives an engine + tests only build." ON)
option(PUN_BUILD_TESTS "Build the tests and register them with CTest." ON)
option(PUN_WARNINGS_AS_ERRORS "Treat warnings in our own targets as errors." ON)
option(PUN_ENABLE_ASAN "Build everything with AddressSanitizer (MSVC /fsanitize=address). Use with PUN_BUILD_APP=OFF." OFF)
option(PUN_LTO "Link-time optimisation (MSVC /GL + /LTCG, GCC/Clang -flto) for the JUCE modules and what links them. ON only in the dist preset: it makes every app link ~50 s (ADR 0083)." OFF)
option(PUN_PCH "Precompiled headers, one per target and layer (ADR 0085). OFF checks that every file includes what it uses." ON)

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")
include(PunTargetDefaults)
include(PunSanitizers)
include(PunLibcxx)
include(PunDependencies)
include(PunEngineIsolation)
include(PunPrecompiledHeaders)

add_subdirectory(engine)

if(PUN_BUILD_APP)
    add_subdirectory(platform)
    add_subdirectory(app)
endif()

# Build-time tools (issue #247: the instruments pack builder).
add_subdirectory(tools)

if(PUN_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# ADR 0001/0002: app -> platform -> engine, and the engine never sees JUCE.
# Runs after every target exists; fails the configure if the rule is broken.
pun_check_engine_isolation(engine)
