# engine: the portable real-time core (ADR 0001, 0003).
# Plain C++20 and the standard library only: no JUCE, no OS or device APIs,
# nothing from platform/ or app/, no global state or singletons (ADR 0007).

add_library(engine STATIC
    src/version.cpp
    src/isolation_check.cpp
    src/audio_thread_guard.cpp
    src/housekeeping_thread.cpp
    src/engine.cpp
    src/internal_clock.cpp
    src/sample.cpp
    src/voice_pool.cpp
    src/input_mapping.cpp)
add_library(pun::engine ALIAS engine)

target_include_directories(engine PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include")

pun_target_defaults(engine)

# Debug-build allocation trap (ADR 0003): replaces the global operator new /
# operator delete so allocations on a thread marked as the audio thread are
# reported. The global allocation functions are process-wide by language
# rule, so this is an object library that each executable opts into (tests
# now, the standalone app later), not part of the engine library. In release
# builds the source compiles to nothing.
add_library(engine_alloc_hook OBJECT
    src/alloc_hook.cpp)
add_library(pun::engine_alloc_hook ALIAS engine_alloc_hook)
target_link_libraries(engine_alloc_hook PUBLIC engine)
pun_target_defaults(engine_alloc_hook)
