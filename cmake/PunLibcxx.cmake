# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# libc++ (macOS, issue #268, ADR 0316). The engine's worker threads are
# std::jthread with std::stop_token (and condition_variable_any's wait on a
# stop token). libc++ before LLVM 20, which Apple's Clang ships, has them only
# behind -fexperimental-library; they are header-only there (the atomic wait
# they use is in the system's libc++ from macOS 11), so the flag is a compile
# flag only. The configure checks whether the plain build has them first.

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR MSVC)
    return()
endif()

include(CheckCXXSourceCompiles)

set(pun_jthread_probe [[
#include <condition_variable>
#include <mutex>
#include <stop_token>
#include <thread>
int main()
{
    std::mutex m;
    std::condition_variable_any cv;
    std::jthread t([&](std::stop_token stop) {
        std::unique_lock lock(m);
        cv.wait(lock, stop, [] { return false; });
    });
    t.request_stop();
    return 0;
}
]])

set(CMAKE_REQUIRED_FLAGS "-std=c++20")
check_cxx_source_compiles("${pun_jthread_probe}" PUN_HAS_JTHREAD)
if(NOT PUN_HAS_JTHREAD)
    set(CMAKE_REQUIRED_DEFINITIONS "-fexperimental-library")
    check_cxx_source_compiles("${pun_jthread_probe}" PUN_HAS_JTHREAD_EXPERIMENTAL)
    unset(CMAKE_REQUIRED_DEFINITIONS)
    if(PUN_HAS_JTHREAD_EXPERIMENTAL)
        message(STATUS "libc++: std::jthread needs -fexperimental-library (libc++ before LLVM 20); compiling with it.")
        add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fexperimental-library>)
    else()
        message(FATAL_ERROR "This C++ library has no std::jthread / std::stop_token, even with -fexperimental-library.")
    endif()
endif()
unset(CMAKE_REQUIRED_FLAGS)
