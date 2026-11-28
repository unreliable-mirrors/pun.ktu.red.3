# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# AddressSanitizer for the debug-asan preset. Applied globally (our code and
# third-party code alike) because MSVC refuses to link ASan and non-ASan
# objects that share STL containers. JUCE is not built in that configuration
# (PUN_BUILD_APP=OFF): the sanitized build covers the engine and its tests.

if(NOT PUN_ENABLE_ASAN)
    return()
endif()

if(PUN_BUILD_APP)
    message(WARNING "PUN_ENABLE_ASAN with PUN_BUILD_APP=ON also instruments JUCE; this is untested.")
endif()

if(MSVC)
    # /RTC* runtime checks are incompatible with /fsanitize=address (CMP0184).
    set(CMAKE_MSVC_RUNTIME_CHECKS "")
    add_compile_options(/fsanitize=address)
    add_link_options(/INCREMENTAL:NO)
else()
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()
