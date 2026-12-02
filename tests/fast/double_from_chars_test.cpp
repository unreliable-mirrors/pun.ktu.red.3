// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Issue #268: double_from_chars reads a double as std::from_chars does, also
// where libc++ has no double from_chars (macOS), so a tempo typed, an SFZ
// or a DecentSampler preset reads the same on every platform.

#include <pun/engine/double_from_chars.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstddef>
#include <limits>
#include <string_view>
#include <system_error>

namespace {

struct Read {
    double value = -12345.0; // left as is on an error
    std::errc ec = std::errc{};
    std::size_t used = 0;
};

Read read(std::string_view s)
{
    Read r;
    const auto [p, ec] = pun::engine::double_from_chars(s.data(), s.data() + s.size(), r.value);
    r.ec = ec;
    r.used = static_cast<std::size_t>(p - s.data());
    return r;
}

} // namespace

TEST_CASE("double_from_chars reads numbers as std::from_chars does", "[text]")
{
    const auto whole = [](std::string_view s, double expected) {
        const Read r = read(s);
        CHECK(r.ec == std::errc{});
        CHECK(r.used == s.size());
        CHECK(r.value == expected);
    };
    whole("120", 120.0);
    whole("0", 0.0);
    whole("-2.5", -2.5);
    whole("0.1", 0.1); // correctly rounded: the double nearest 0.1
    whole(".5", 0.5);
    whole("1.", 1.0);
    whole("1e3", 1000.0);
    whole("2.5E-3", 0.0025);
    whole("1e+2", 100.0);
    whole("0.00209999999999999987", 0.0021);
    whole("123456789012345678901234567890", 123456789012345678901234567890.0);

    // Stops where the number ends.
    CHECK(read("60.0abc").used == 4);
    CHECK(read("1e").used == 1);
    CHECK(read("1e+").used == 1);
    CHECK(read("1.5.2").used == 3);
    CHECK(read("0x10").used == 1); // no hex
    CHECK(read("12 ").used == 2);

    // Infinity and NaN, any case.
    CHECK(read("inf").value == std::numeric_limits<double>::infinity());
    CHECK(read("-Infinity").value == -std::numeric_limits<double>::infinity());
    CHECK(read("-Infinity").used == 9);
    CHECK(std::isnan(read("NaN").value));
    CHECK(read("nan(123)").used == 8);

    // Not a number: nothing read, the value untouched.
    for (const std::string_view bad : {"", "+1", " 1", "-", ".", "e5", "abc", "-x"}) {
        const Read r = read(bad);
        CHECK(r.ec == std::errc::invalid_argument);
        CHECK(r.used == 0);
        CHECK(r.value == -12345.0);
    }

    // Out of range (the value isn't checked: MSVC's from_chars leaves it
    // infinite, the standard says untouched).
    const Read big = read("1e999");
    CHECK(big.ec == std::errc::result_out_of_range);
    CHECK(big.used == 5);
}
