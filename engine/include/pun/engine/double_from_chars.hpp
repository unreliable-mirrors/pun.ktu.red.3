// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// std::from_chars for a double, everywhere (issue #268). libc++ before LLVM
// 20, which Apple's Clang ships, has from_chars for integers only (the double
// overload is deleted). There, the number's extent is found by from_chars's
// own grammar (chars_format::general: an optional '-', digits with an
// optional point, an optional exponent; "inf", "infinity", "nan",
// "nan(...)", any case; no '+', no leading space, no hex), and that text is
// converted by a stream in the classic locale (correctly rounded, whatever
// the C locale is). Elsewhere it is std::from_chars itself. Not for the
// audio thread: the libc++ path allocates.

#include <charconv>
#include <system_error>

#if defined(_LIBCPP_VERSION)
#include <cctype>
#include <cstddef>
#include <limits>
#include <locale>
#include <sstream>
#include <string>
#endif

namespace pun::engine {

#if defined(_LIBCPP_VERSION)

namespace detail {

[[nodiscard]] inline bool starts_with_word(const char* p, const char* last, const char* word) noexcept
{
    for (; *word != '\0'; ++p, ++word) {
        if (p == last || std::tolower(static_cast<unsigned char>(*p)) != *word) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline bool is_digit(char c) noexcept
{
    return c >= '0' && c <= '9';
}

} // namespace detail

[[nodiscard]] inline std::from_chars_result double_from_chars(const char* first, const char* last, double& value)
{
    const char* p = first;
    const bool negative = p != last && *p == '-';
    if (negative) {
        ++p;
    }
    const double sign = negative ? -1.0 : 1.0;
    if (detail::starts_with_word(p, last, "inf")) {
        p += detail::starts_with_word(p, last, "infinity") ? 8 : 3;
        value = sign * std::numeric_limits<double>::infinity();
        return {p, std::errc{}};
    }
    if (detail::starts_with_word(p, last, "nan")) {
        p += 3;
        if (p != last && *p == '(') {
            const char* q = p + 1;
            while (q != last && (std::isalnum(static_cast<unsigned char>(*q)) != 0 || *q == '_')) {
                ++q;
            }
            if (q != last && *q == ')') {
                p = q + 1;
            }
        }
        value = sign * std::numeric_limits<double>::quiet_NaN();
        return {p, std::errc{}};
    }
    const char* digits = p;
    while (p != last && detail::is_digit(*p)) {
        ++p;
    }
    bool any_digit = p != digits;
    if (p != last && *p == '.') {
        const char* q = p + 1;
        while (q != last && detail::is_digit(*q)) {
            ++q;
        }
        if (any_digit || q != p + 1) {
            any_digit = true;
            p = q;
        }
    }
    if (!any_digit) {
        return {first, std::errc::invalid_argument};
    }
    if (p != last && (*p == 'e' || *p == 'E')) {
        const char* q = p + 1;
        if (q != last && (*q == '+' || *q == '-')) {
            ++q;
        }
        const char* exponent = q;
        while (q != last && detail::is_digit(*q)) {
            ++q;
        }
        if (q != exponent) {
            p = q;
        }
    }
    std::istringstream in(std::string(first, static_cast<std::size_t>(p - first)));
    in.imbue(std::locale::classic());
    double v = 0.0;
    in >> v;
    if (in.fail()) {
        return {p, std::errc::result_out_of_range}; // the grammar matched: only the range can fail
    }
    value = v;
    return {p, std::errc{}};
}

#else

[[nodiscard]] inline std::from_chars_result double_from_chars(const char* first, const char* last, double& value)
{
    return std::from_chars(first, last, value);
}

#endif

} // namespace pun::engine
