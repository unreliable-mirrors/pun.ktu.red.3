# engine: the portable real-time core (ADR 0001, 0003).
# Plain C++20 and the standard library only: no JUCE, no OS or device APIs,
# nothing from platform/ or app/, no global state or singletons (ADR 0007).

add_library(engine STATIC
    src/version.cpp
    src/isolation_check.cpp)
add_library(pun::engine ALIAS engine)

target_include_directories(engine PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include")

pun_target_defaults(engine)
