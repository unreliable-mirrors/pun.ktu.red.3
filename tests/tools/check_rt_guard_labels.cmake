# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Checks that the [rt-guard] test cases carry both CTest labels, "fast" and
# "rt-guard" (issue #65). Run by CTest as the test
# "fast.rt-guard tests carry both labels":
#   cmake -DCTEST=<ctest> -DBUILD_DIR=<build dir> -P check_rt_guard_labels.cmake
#
# Several -L options must all match (CTest 3.29 and later), so
# "-L fast -L rt-guard" counts the tests that have both labels.

function(count_tests out_var)
    execute_process(
        COMMAND "${CTEST}" -N ${ARGN}
        WORKING_DIRECTORY "${BUILD_DIR}"
        OUTPUT_VARIABLE output
        ERROR_VARIABLE output
        RESULT_VARIABLE result)
    if(NOT output MATCHES "Total Tests: ([0-9]+)")
        message(FATAL_ERROR "ctest -N ${ARGN} printed no test count (exit ${result}):\n${output}")
    endif()
    set(${out_var} "${CMAKE_MATCH_1}" PARENT_SCOPE)
endfunction()

count_tests(guard -L rt-guard)
count_tests(both -L fast -L rt-guard)
message(STATUS "rt-guard tests: ${guard}, with the fast label too: ${both}")

# This check itself carries both labels, so there must be more than one.
if(guard LESS 2)
    message(FATAL_ERROR "no test case has the rt-guard label: check pun_discover_tests in tests/CMakeLists.txt")
endif()
if(NOT guard EQUAL both)
    message(FATAL_ERROR "${guard} tests have the rt-guard label but only ${both} also have the fast label")
endif()
