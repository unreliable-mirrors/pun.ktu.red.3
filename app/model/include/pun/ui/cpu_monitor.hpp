// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The TOP BAR's CPU readout (issue #79, ADR 0070): the worst load of each
// second, as a share of the audio callback's budget (1.0: the callback took
// as long as its buffer lasts), sorted into three levels.
//
// - OK below 70%.
// - HIGH at 70-84% (and a worst of 85% or more that is not an alarm):
//   inverted green with the word HIGH, not red.
// - ALARM when a whole second averages 85% or more ("85% for 1 s"), or on
//   any dropout: red, counting the dropouts, latched until tapped (clear()).
//
// Dropouts are counted by the caller (the view model): device callbacks
// that overran their budget, plus the driver's xruns where it reports them.
// Plain code, message thread; no JUCE.

#include <array>
#include <cstddef>
#include <cstdint>

namespace pun::ui {

enum class CpuLevel : std::uint8_t { ok, high, alarm };

inline constexpr float cpu_high = 0.70f;
inline constexpr float cpu_alarm = 0.85f;

class CpuMonitor {
public:
    static constexpr std::size_t history_seconds = 60; // the CPU history at 2560

    // Once per second: the worst and the mean load of the second just ended
    // (no callbacks in it: both 0).
    void second(float worst, float mean) noexcept;
    // Every frame: the dropouts counted so far (a running total). A new one
    // raises the alarm at once.
    void dropouts(std::uint64_t total) noexcept;
    // A tap on the readout: the alarm goes; the level follows the readings.
    void clear() noexcept;

    [[nodiscard]] CpuLevel level() const noexcept;
    [[nodiscard]] bool alarm() const noexcept { return alarm_; }
    // Dropouts since the alarm was last cleared (or since the start).
    [[nodiscard]] std::uint64_t alarm_dropouts() const noexcept { return total_ - cleared_at_; }
    // How often the alarm came on this session (a tap does not take it back;
    // REPORT A BUG, issue #382).
    [[nodiscard]] std::uint64_t alarms() const noexcept { return alarms_; }
    [[nodiscard]] float worst() const noexcept { return worst_; }

    // The worst of each of the last seconds; ago 0 is the last full second.
    [[nodiscard]] std::size_t history_size() const noexcept { return count_; }
    [[nodiscard]] float history(std::size_t ago) const noexcept;

    friend bool operator==(const CpuMonitor&, const CpuMonitor&) = default;

private:
    void raise() noexcept;

    float worst_ = 0.0f;
    bool alarm_ = false;
    std::uint64_t total_ = 0;
    std::uint64_t cleared_at_ = 0;
    std::uint64_t alarms_ = 0;
    std::array<float, history_seconds> history_{};
    std::size_t head_ = 0; // next write
    std::size_t count_ = 0;
};

} // namespace pun::ui
