// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// CLICK (issue #78; see engine.hpp): the Engine's metronome members.
//
// The sounds are built in prepare() (control thread). The audio thread
// writes one block of click into click_buf_ as the clock passes the beats
// (advance_clock), then adds it to MAIN (master) or to the cue bus (cue).
// No allocation, locks, I/O or waiting there (ADR 0003).

#include <pun/engine/engine.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace pun::engine {

namespace {

constexpr double click_ms = 30.0;        // the blip's length
constexpr double click_decay_ms = 5.0;   // its exponential decay's time constant
constexpr double click_fade_ms = 2.0;    // a linear fade to 0 over its end
constexpr double click_beat_hz = 1000.0;
constexpr double click_accent_hz = 1600.0;
constexpr float click_beat_peak = 0.5f;  // -6 dB under the accent
constexpr float click_accent_peak = 1.0f;

void build_click(std::vector<float>& out, double sample_rate, double hz, float peak)
{
    const auto frames = static_cast<std::size_t>(std::max(1.0, std::round(click_ms * 0.001 * sample_rate)));
    const double fade = std::max(1.0, click_fade_ms * 0.001 * sample_rate);
    out.assign(frames, 0.0f);
    for (std::size_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / sample_rate;
        double env = std::exp(-t / (click_decay_ms * 0.001));
        const double to_end = static_cast<double>(frames - i);
        if (to_end < fade) {
            env *= to_end / fade;
        }
        // A quarter period in: the first frame is the peak, so the onset
        // lands on the beat's frame itself.
        out[i] = static_cast<float>(peak * env * std::cos(2.0 * std::numbers::pi * hz * t));
    }
}

} // namespace

void Engine::prepare_click(double sample_rate)
{
    build_click(click_beat_, sample_rate, click_beat_hz, click_beat_peak);
    build_click(click_accent_, sample_rate, click_accent_hz, click_accent_peak);
    click_buf_.assign(max_block_size_, 0.0f);
    click_fill_ = 0;
    click_used_ = false;
    click_table_ = nullptr;
    click_read_ = 0;
    click_left_ = 0;
    count_in_ = CountIn::none;
    count_in_left_.store(0, std::memory_order_relaxed);
}

bool Engine::set_click_level_db(float db) noexcept
{
    if (std::isnan(db)) {
        return false;
    }
    click_level_db_.store(std::min(db, click_level_max_db), std::memory_order_relaxed);
    return true;
}

bool Engine::set_count_in_bars(std::uint32_t bars) noexcept
{
    if (bars > count_in_max_bars) {
        return false;
    }
    count_in_bars_.store(bars, std::memory_order_relaxed);
    return true;
}

void Engine::click_render(std::uint32_t to) noexcept
{
    float* buf = click_buf_.data();
    while (click_fill_ < to) {
        if (click_left_ == 0) {
            if (click_used_) {
                std::fill(buf + click_fill_, buf + to, 0.0f);
            }
            click_fill_ = to;
            return;
        }
        if (!click_used_) { // the first sound in this block: silence before it
            std::fill_n(buf, click_fill_, 0.0f);
            click_used_ = true;
        }
        const std::uint32_t n = std::min(to - click_fill_, click_left_);
        const float* src = click_table_ + click_read_;
        for (std::uint32_t i = 0; i < n; ++i) {
            buf[click_fill_ + i] = src[i] * click_gain_;
        }
        click_fill_ += n;
        click_read_ += n;
        click_left_ -= n;
    }
}

void Engine::click_start(std::uint32_t at, bool accent) noexcept
{
    click_render(at); // the click before it, cut here
    const std::vector<float>& table = accent ? click_accent_ : click_beat_;
    click_table_ = table.data();
    click_read_ = 0;
    click_left_ = static_cast<std::uint32_t>(table.size());
    click_gain_ = level_gain(click_level_db_.load(std::memory_order_relaxed));
}

void Engine::click_beat(const GridState& g, std::uint32_t at, bool started) noexcept
{
    const bool bar_line = g.next_beat_in_bar() == 0;
    bool count = false;
    if (count_in_ == CountIn::waiting && bar_line) {
        count_in_ = CountIn::counting;
        // ADR 0323: bars of the meter from this bar line on.
        count_in_beats_ = count_in_bars_now_ * std::max<std::uint32_t>(1, g.next_boundary_beats_per_bar());
    }
    if (count_in_ == CountIn::counting) {
        count = true;
        --count_in_beats_;
    }
    if (!started) { // HUM's SING (issue #357)
        const std::uint64_t range = click_bars_.load(std::memory_order_relaxed);
        const auto bar = static_cast<std::uint32_t>(g.next_bar());
        count = count || (bar >= static_cast<std::uint32_t>(range >> 32) && bar < static_cast<std::uint32_t>(range));
    }
    const bool exporting = export_.load(std::memory_order_relaxed);
    if (!exporting && (count || (started && click_on_.load(std::memory_order_relaxed)))) {
        click_start(at, bar_line);
    }
}

} // namespace pun::engine
