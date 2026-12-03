// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The "renders as before, bit for bit" tests compare a render's hash with
// one recorded when the code changed. A render is float maths through the C
// library (sin, exp, pow), and MSVC's CRT, glibc and Apple's libm round some
// of those differently in the last bit, so the same code renders another
// hash on each (issue #265). Each platform keeps its own: on Windows the hash
// of the code before the change; on Linux the hash this code renders,
// recorded when the Linux build began (the same code matches the old hash on
// Windows), in debug and release alike; on macOS likewise, recorded when the
// macOS build began (issue #268), on Apple silicon (arm64: Clang fuses a
// multiply and an add there, so an Intel Mac's x86_64 slice may hash
// otherwise; no runner checks it).
//
// Android (issue #275): the engine tests run on an x86_64 emulator in CI,
// release. Bionic's libm renders glibc's hash in all but one of these tests;
// that one gives its Android hash as a fourth argument, recorded when the
// emulator run began. The arm64 build isn't run (no runner checks it).

#include <cstdint>

namespace pun::test {

[[nodiscard]] constexpr std::uint64_t platform_hash([[maybe_unused]] std::uint64_t windows,
                                                    [[maybe_unused]] std::uint64_t glibc,
                                                    [[maybe_unused]] std::uint64_t macos) noexcept
{
#if defined(_WIN32)
    return windows;
#elif defined(__APPLE__)
    return macos;
#else
    return glibc;
#endif
}

[[nodiscard]] constexpr std::uint64_t platform_hash([[maybe_unused]] std::uint64_t windows,
                                                    [[maybe_unused]] std::uint64_t glibc,
                                                    [[maybe_unused]] std::uint64_t macos,
                                                    [[maybe_unused]] std::uint64_t android) noexcept
{
#if defined(__ANDROID__)
    return android;
#else
    return platform_hash(windows, glibc, macos);
#endif
}

} // namespace pun::test
