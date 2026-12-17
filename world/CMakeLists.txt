# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# WORLD (M. Morise's vocoder, Modified BSD; PunDependencies.cmake): MODE
# WORLD's analysis and real-time voice (issues #419, #420; ADR 0433, 0436).
# Beside the engine, as Signalsmith Stretch is: plain C++, no files, no OS or
# device code, so the engine may link it (it never sees speech/).
#
#   world_vocoder  WORLD's library sources as they came (not its CMakeLists,
#                  which also builds its examples), without our warnings
#   pun_world      include/pun/world/world.hpp: analyse(), prepare() and the
#                  allocation-free Voice

set(world_src "${world_SOURCE_DIR}/src")
add_library(world_vocoder STATIC
    "${world_src}/cheaptrick.cpp"
    "${world_src}/codec.cpp"
    "${world_src}/common.cpp"
    "${world_src}/d4c.cpp"
    "${world_src}/dio.cpp"
    "${world_src}/fft.cpp"
    "${world_src}/harvest.cpp"
    "${world_src}/matlabfunctions.cpp"
    "${world_src}/stonemask.cpp"
    "${world_src}/synthesis.cpp"
    "${world_src}/synthesisrealtime.cpp")
target_include_directories(world_vocoder SYSTEM PUBLIC "${world_src}")
if(MSVC)
    target_compile_definitions(world_vocoder PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(world_vocoder PRIVATE /w)
else()
    target_compile_options(world_vocoder PRIVATE -w)
endif()
set_target_properties(world_vocoder PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)

add_library(pun_world STATIC src/world.cpp)
add_library(pun::world ALIAS pun_world)
target_include_directories(pun_world PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(pun_world PRIVATE world_vocoder)
pun_target_defaults(pun_world)
