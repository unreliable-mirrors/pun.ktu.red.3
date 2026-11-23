# tests: headless engine tests (ADR 0001). Link engine only, never JUCE.
#
# Two executables, one per CTest label:
#   tests_fast  -> label "fast": unit tests, short offline renders (every commit)
#   tests_slow  -> label "slow": long renders, stress tests, benchmarks
# Each Catch2 TEST_CASE becomes its own CTest test (catch_discover_tests).

include(Catch)

function(pun_add_test_suite name label)
    add_executable(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE engine Catch2::Catch2WithMain)
    pun_target_defaults(${name})
    pun_check_engine_isolation(${name})
    catch_discover_tests(${name}
        TEST_PREFIX "${label}."
        PROPERTIES LABELS ${label}
        DISCOVERY_MODE PRE_TEST)
endfunction()

pun_add_test_suite(tests_fast fast
    fast/engine_isolation_test.cpp
    fast/version_test.cpp)

pun_add_test_suite(tests_slow slow
    slow/placeholder_slow_test.cpp)
