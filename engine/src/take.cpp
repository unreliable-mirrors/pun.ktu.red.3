// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/take.hpp>

#include <cmath>
#include <cstdio>

namespace pun::engine {

std::string TakeLengthCheck::reason() const
{
    if (fits) {
        return {};
    }
    if (!valid) {
        return std::to_string(bars) + " BARS IS NOT A TAKE LENGTH";
    }
    char text[96];
    std::snprintf(text, sizeof text, "%u BARS = %.2f S > %.2f S BUFFER", bars, seconds, limit_seconds);
    return text;
}

TakeLengthCheck check_take_length(std::uint32_t bars, double tempo_bpm, std::uint32_t beats_per_bar,
                                  double limit_seconds) noexcept
{
    TakeLengthCheck c;
    c.bars = bars;
    c.valid = is_take_length(bars);
    c.limit_seconds = limit_seconds;
    if (tempo_bpm > 0.0 && std::isfinite(tempo_bpm)) {
        c.seconds = static_cast<double>(bars) * static_cast<double>(beats_per_bar) * 60.0 / tempo_bpm;
    }
    // A little slack, so 8 bars at 64 BPM (exactly 30 s) fits.
    c.fits = c.valid && tempo_bpm > 0.0 && c.seconds <= limit_seconds + 1e-9;
    return c;
}

std::uint32_t fitting_take_bars(std::uint32_t chosen, double tempo_bpm, std::uint32_t beats_per_bar,
                                double limit_seconds) noexcept
{
    std::uint32_t best = 1;
    for (const std::uint32_t b : take_lengths) {
        if (b <= chosen && check_take_length(b, tempo_bpm, beats_per_bar, limit_seconds).fits) {
            best = b;
        }
    }
    return best;
}

SoundShape take_shape(std::int64_t frames, double sample_rate, double tempo_bpm, std::uint32_t beats_per_bar) noexcept
{
    SoundShape shape;
    shape.mode = TimeMode::speed; // ADR 0148: SPEED 1x, so a trim never changes the pitch
    shape.speed = 1.0;
    shape.tempo_bpm = tempo_bpm;
    shape.beats_per_bar = beats_per_bar;
    if (sample_rate > 0.0 && beats_per_bar > 0) {
        shape.bars = static_cast<double>(frames) * tempo_bpm / (60.0 * static_cast<double>(beats_per_bar) * sample_rate);
        shape.seconds = static_cast<double>(frames) / sample_rate;
    }
    return shape;
}

} // namespace pun::engine
