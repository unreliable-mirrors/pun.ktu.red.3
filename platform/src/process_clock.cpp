// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/process_clock.hpp>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <time.h>
#include <unistd.h>

#include <fstream>
#include <iterator>
#include <string>
#endif

#include <algorithm>
#include <charconv>
#include <chrono>
#include <system_error>

namespace pun::platform {

std::optional<std::uint64_t> proc_stat_start_ticks(std::string_view stat)
{
    const auto close = stat.rfind(')');
    if (close == std::string_view::npos) {
        return std::nullopt;
    }
    // After ") ": field 3 (state) onwards; starttime is field 22, the 20th.
    std::string_view rest = stat.substr(close + 1);
    int field = 2;
    while (!rest.empty()) {
        const auto start = rest.find_first_not_of(' ');
        if (start == std::string_view::npos) {
            break;
        }
        rest = rest.substr(start);
        const auto end = std::min(rest.find(' '), rest.size());
        ++field;
        if (field == 22) {
            std::uint64_t ticks = 0;
            const auto token = rest.substr(0, end);
            const auto [p, ec] = std::from_chars(token.data(), token.data() + token.size(), ticks);
            if (ec != std::errc{} || p != token.data() + token.size()) {
                return std::nullopt;
            }
            return ticks;
        }
        rest = rest.substr(end);
    }
    return std::nullopt;
}

namespace {

#if !defined(_WIN32)
const auto static_start = std::chrono::steady_clock::now();
#endif

#if defined(__linux__)
// How long the process had run when this library was initialised; 0 if
// /proc can't tell.
double ms_before_static_init()
{
    std::ifstream in("/proc/self/stat");
    const std::string stat((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto ticks = proc_stat_start_ticks(stat);
    const long per_second = sysconf(_SC_CLK_TCK);
    timespec now{};
    if (!ticks || per_second <= 0 || clock_gettime(CLOCK_BOOTTIME, &now) != 0) {
        return 0.0;
    }
    const double now_ms = static_cast<double>(now.tv_sec) * 1000.0 + static_cast<double>(now.tv_nsec) / 1.0e6;
    const double start_ms = static_cast<double>(*ticks) * 1000.0 / static_cast<double>(per_second);
    const double ms = now_ms - start_ms;
    return ms > 0.0 && ms < 600'000.0 ? ms : 0.0; // a sane value, else none
}
const double before_static_init = ms_before_static_init();
#endif

} // namespace

double ms_since_process_start()
{
#if defined(_WIN32)
    FILETIME created{}, exited{}, kernel{}, user{}, now{};
    if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user) == 0) {
        return -1.0;
    }
    GetSystemTimePreciseAsFileTime(&now);
    const auto ticks = [](const FILETIME& t) {
        return (static_cast<unsigned long long>(t.dwHighDateTime) << 32) | t.dwLowDateTime;
    };
    return static_cast<double>(ticks(now) - ticks(created)) / 10000.0; // 100 ns units
#else
    const double since_init =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - static_start).count();
#if defined(__linux__)
    return before_static_init + since_init;
#else
    return since_init;
#endif
#endif
}

} // namespace pun::platform
