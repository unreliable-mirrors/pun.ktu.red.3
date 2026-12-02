// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "support/benchmark.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#endif

namespace pun::test {

#ifdef _WIN32

std::int64_t bench_ticks() noexcept
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

double bench_seconds_per_tick() noexcept
{
    static const double seconds = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return 1.0 / static_cast<double>(f.QuadPart);
    }();
    return seconds;
}

BenchmarkThreadScope::BenchmarkThreadScope()
{
    // Logical processor 2 (the second physical core on SMT machines): away
    // from processor 0, where Windows tends to put interrupts and DPCs.
    const unsigned count = std::thread::hardware_concurrency();
    const unsigned cpu = count > 2 ? 2u : (count > 0 ? count - 1 : 0u);
    const DWORD_PTR mask = DWORD_PTR{1} << cpu;
    const HANDLE thread = GetCurrentThread();
    const DWORD_PTR old = SetThreadAffinityMask(thread, mask);
    if (old != 0) {
        old_affinity_ = old;
        pinned_ = true;
    }
    old_priority_class_ = GetPriorityClass(GetCurrentProcess());
    priority_class_set_ = SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS) != 0;
    old_thread_priority_ = GetThreadPriority(thread);
    thread_priority_set_ = SetThreadPriority(thread, THREAD_PRIORITY_TIME_CRITICAL) != 0;

    char text[160];
    std::snprintf(text, sizeof text, "%s, process priority %s, thread priority %s",
                  pinned_ ? ("pinned to logical processor " + std::to_string(cpu)).c_str() : "not pinned",
                  priority_class_set_ ? "high" : "unchanged", thread_priority_set_ ? "time-critical" : "unchanged");
    description_ = text;
}

BenchmarkThreadScope::~BenchmarkThreadScope()
{
    const HANDLE thread = GetCurrentThread();
    if (thread_priority_set_) {
        SetThreadPriority(thread, old_thread_priority_);
    }
    if (priority_class_set_) {
        SetPriorityClass(GetCurrentProcess(), old_priority_class_);
    }
    if (pinned_) {
        SetThreadAffinityMask(thread, old_affinity_);
    }
}

#else

std::int64_t bench_ticks() noexcept
{
    return std::chrono::steady_clock::now().time_since_epoch().count();
}

double bench_seconds_per_tick() noexcept
{
    return static_cast<double>(std::chrono::steady_clock::period::num) /
           static_cast<double>(std::chrono::steady_clock::period::den);
}

BenchmarkThreadScope::BenchmarkThreadScope() : description_("not pinned, priority unchanged") {}
BenchmarkThreadScope::~BenchmarkThreadScope() = default;

#endif

void spin_cpu(double seconds) noexcept
{
    const std::int64_t end = bench_ticks() + static_cast<std::int64_t>(seconds / bench_seconds_per_tick());
    volatile double x = 1.0;
    while (bench_ticks() < end) {
        for (int i = 0; i < 1000; ++i) {
            x = x * 1.0000001 + 1e-9;
        }
    }
}

std::string machine_description()
{
    std::string cpu = "unknown CPU";
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
    int regs[4] = {};
    __cpuid(regs, static_cast<int>(0x80000000));
    if (static_cast<unsigned>(regs[0]) >= 0x80000004u) {
        char brand[49] = {};
        for (int i = 0; i < 3; ++i) {
            __cpuid(regs, static_cast<int>(0x80000002 + i));
            std::memcpy(brand + 16 * i, regs, 16);
        }
        cpu = brand;
        while (!cpu.empty() && (cpu.back() == ' ' || cpu.back() == '\0')) {
            cpu.pop_back();
        }
        const auto first = cpu.find_first_not_of(' ');
        cpu = first == std::string::npos ? std::string("unknown CPU") : cpu.substr(first);
    }
#endif
    std::string power;
#ifdef _WIN32
    SYSTEM_POWER_STATUS status{};
    if (GetSystemPowerStatus(&status) != 0 && status.ACLineStatus != 255) {
        power = status.ACLineStatus == 1 ? ", on AC power" : ", on battery";
    }
#endif
    return cpu + ", " + std::to_string(std::thread::hardware_concurrency()) + " logical processors" + power;
}

std::string build_description()
{
    std::string build = is_release_build() ? "release" : "debug";
#if defined(__SANITIZE_ADDRESS__)
    build += "-asan";
#endif
#if defined(_MSC_VER)
    build += ", MSVC " + std::to_string(_MSC_FULL_VER);
#elif defined(__clang__)
    build += ", Clang " __clang_version__;
#elif defined(__GNUC__)
    build += ", GCC " __VERSION__;
#endif
    return build;
}

double percentile_sorted(const std::vector<double>& sorted, double p) noexcept
{
    if (sorted.empty()) {
        return 0.0;
    }
    const auto n = static_cast<double>(sorted.size());
    auto rank = static_cast<std::size_t>(std::ceil(p * n));
    rank = rank == 0 ? 1 : (rank > sorted.size() ? sorted.size() : rank);
    return sorted[rank - 1];
}

} // namespace pun::test
