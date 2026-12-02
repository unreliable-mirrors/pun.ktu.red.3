// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Timing helpers for benchmarks (issue #7). Test code only; the platform
// specifics (Windows: QueryPerformanceCounter, thread affinity and priority)
// live in benchmark.cpp so <windows.h> stays out of the tests.

#include <cstdint>
#include <string>
#include <vector>

namespace pun::test {

// The high-resolution counter (QueryPerformanceCounter on Windows,
// std::chrono::steady_clock elsewhere).
[[nodiscard]] std::int64_t bench_ticks() noexcept;
[[nodiscard]] double bench_seconds_per_tick() noexcept;

[[nodiscard]] inline double bench_seconds(std::int64_t ticks) noexcept
{
    return static_cast<double>(ticks) * bench_seconds_per_tick();
}

// For its lifetime, pins the calling thread to one logical processor and
// raises its priority (Windows: process HIGH_PRIORITY_CLASS, thread
// THREAD_PRIORITY_TIME_CRITICAL), then restores both. Best effort:
// description() says what was actually applied.
class BenchmarkThreadScope {
public:
    BenchmarkThreadScope();
    ~BenchmarkThreadScope();

    BenchmarkThreadScope(const BenchmarkThreadScope&) = delete;
    BenchmarkThreadScope& operator=(const BenchmarkThreadScope&) = delete;

    [[nodiscard]] const std::string& description() const noexcept { return description_; }

private:
#ifdef _WIN32 // elsewhere the scope changes nothing (issue #268: unused there)
    std::uintptr_t old_affinity_ = 0;
    int old_thread_priority_ = 0;
    unsigned long old_priority_class_ = 0;
    bool pinned_ = false;
    bool thread_priority_set_ = false;
    bool priority_class_set_ = false;
#endif
    std::string description_;
};

// Busy-waits for `seconds`, so the CPU leaves its idle clock before timing.
void spin_cpu(double seconds) noexcept;

// "AMD Ryzen ..., 16 logical processors, on AC power" (CPU brand string
// from CPUID; the power source matters on laptops).
[[nodiscard]] std::string machine_description();

// "release", "debug" or "debug-asan", plus the compiler.
[[nodiscard]] std::string build_description();

[[nodiscard]] constexpr bool is_release_build() noexcept
{
#ifdef NDEBUG
    return true;
#else
    return false;
#endif
}

// Nearest-rank percentile (p in [0, 1]) of data sorted ascending; 0 if empty.
[[nodiscard]] double percentile_sorted(const std::vector<double>& sorted, double p) noexcept;

} // namespace pun::test
