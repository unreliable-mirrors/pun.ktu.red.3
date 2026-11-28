// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/trim_snap.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

namespace {

float mid(const Sample& sound, std::int64_t f) noexcept
{
    float v = sound.channel(0)[f];
    if (sound.channel_count() > 1) {
        v += sound.channel(1)[f];
    }
    return v;
}

// A crossing at f: f is an end, the mid is zero there, or it changed sign
// from f - 1.
bool crossing_at(const Sample& sound, std::int64_t f) noexcept
{
    if (f <= 0 || f >= sound.frames()) {
        return true;
    }
    const float b = mid(sound, f);
    if (b == 0.0f) {
        return true;
    }
    const float a = mid(sound, f - 1);
    return (a < 0.0f && b > 0.0f) || (a > 0.0f && b < 0.0f);
}

} // namespace

const char* trim_snap_name(TrimSnap snap) noexcept
{
    switch (snap) {
    case TrimSnap::sixteenth: return "1/16";
    case TrimSnap::zero_x: return "ZERO-X";
    case TrimSnap::free: break;
    }
    return "FREE";
}

std::int64_t nearest_zero_crossing(const Sample& sound, std::int64_t frame, std::int64_t radius) noexcept
{
    const std::int64_t frames = sound.frames();
    frame = std::clamp<std::int64_t>(frame, 0, frames);
    radius = std::max<std::int64_t>(radius, 0);
    for (std::int64_t d = 0; d <= radius; ++d) {
        const std::int64_t before = frame - d;
        if (before >= 0 && crossing_at(sound, before)) {
            return before;
        }
        const std::int64_t after = frame + d;
        if (d > 0 && after <= frames && crossing_at(sound, after)) {
            return after;
        }
        if (before < 0 && after > frames) {
            break;
        }
    }
    return -1;
}

std::int64_t snap_trim_point(const Sample& sound, std::int64_t frame, TrimSnap snap, double tempo_bpm,
                             std::uint32_t beats_per_bar) noexcept
{
    const std::int64_t frames = sound.frames();
    frame = std::clamp<std::int64_t>(frame, 0, frames);
    switch (snap) {
    case TrimSnap::zero_x: {
        const std::int64_t f = nearest_zero_crossing(sound, frame);
        return f >= 0 ? f : frame;
    }
    case TrimSnap::sixteenth: {
        if (!(tempo_bpm > 0.0) || !std::isfinite(tempo_bpm) || beats_per_bar == 0 || !(sound.sample_rate() > 0.0)) {
            return frame;
        }
        const double step = 15.0 * sound.sample_rate() / tempo_bpm; // a quarter of a beat
        const double n = std::round(static_cast<double>(frame) / step);
        return std::clamp<std::int64_t>(std::llround(n * step), 0, frames);
    }
    case TrimSnap::free: break;
    }
    return frame;
}

} // namespace pun::engine
