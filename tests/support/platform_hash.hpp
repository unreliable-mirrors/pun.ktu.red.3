// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The "renders as before, bit for bit" tests compare a render's hash with
// one recorded when the code changed. A render is float maths through the C
// library (sin, exp, pow), and MSVC's CRT and glibc round some of those
// differently in the last bit, so the same code renders another hash on
// each (issue #265). Each platform keeps its own: on Windows the hash of the
// code before the change; on Linux the hash this code renders, recorded
// when the Linux build began (the same code matches the old hash on
// Windows), in debug and release alike.

#include <cstdint>

namespace pun::test {

[[nodiscard]] constexpr std::uint64_t platform_hash([[maybe_unused]] std::uint64_t windows,
                                                    [[maybe_unused]] std::uint64_t glibc) noexcept
{
#if defined(_WIN32)
    return windows;
#else
    return glibc;
#endif
}

} // namespace pun::test
