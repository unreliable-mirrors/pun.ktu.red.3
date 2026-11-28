// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/loop.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

namespace {

LoopPoints finish_frames(double start, double end, double crossfade, double frames) noexcept
{
    LoopPoints p;
    if (!(frames > 0.0)) {
        return p;
    }
    start = std::clamp(start, 0.0, frames);
    end = std::clamp(end, 0.0, frames);
    if (end < start) {
        std::swap(start, end);
    }
    if (end - start < LoopPoints::min_frames) {
        end = std::min(frames, start + LoopPoints::min_frames);
        start = std::max(0.0, end - LoopPoints::min_frames);
    }
    if (!(end > start)) {
        return p;
    }
    p.on = true;
    p.start = start;
    p.end = end;
    const double x = std::isfinite(crossfade) ? crossfade : 0.0;
    p.crossfade = std::clamp(x, 0.0, std::min(start, 0.5 * (end - start)));
    return p;
}

LoopPoints finish(double start, double end, double crossfade_ms, double frames, double sample_rate) noexcept
{
    const double ms = std::isfinite(crossfade_ms) ? std::clamp(crossfade_ms, 0.0, ZoneLoop::max_crossfade_ms) : 0.0;
    return finish_frames(start, end, ms * 0.001 * (sample_rate > 0.0 ? sample_rate : 48000.0), frames);
}

} // namespace

LoopPoints loop_points(double start, double end, double crossfade, std::int64_t frames) noexcept
{
    if (!std::isfinite(start) || !std::isfinite(end)) {
        return {};
    }
    return finish_frames(start, end, crossfade, static_cast<double>(frames));
}

LoopPoints resolve_loop(const ZoneLoop& loop, const Sample& sound, const ShapeReadout& shape, bool shaped) noexcept
{
    if (!loop.on) {
        return {};
    }
    const double frames = static_cast<double>(sound.frames());
    // Source frames -> frames of the sound. A readout that does not
    // describe a render (none yet) maps as is.
    // A warped sound (issue #190) maps along its warp map (shaped_frame), so
    // the points stay on the same musical positions.
    const bool mapped = shaped && shape.end > shape.start && shape.frames > 0;
    double lo = 0.0;
    double hi = frames;
    if (mapped) {
        lo = static_cast<double>(shape.start);
        hi = static_cast<double>(shape.end);
    }
    double start = std::clamp(static_cast<double>(loop.start), lo, hi);
    double end = loop.end < 0 ? hi : std::clamp(static_cast<double>(loop.end), lo, hi);
    if (mapped) {
        start = shaped_frame(shape, start);
        end = shaped_frame(shape, end);
    }
    return finish(start, end, loop.crossfade_ms, frames, sound.sample_rate());
}

LoopPoints clamp_loop(const LoopPoints& loop, std::int64_t frames) noexcept
{
    if (!loop.on) {
        return {};
    }
    const double n = static_cast<double>(frames);
    if (loop.end <= n) {
        return loop;
    }
    LoopPoints p = loop;
    p.end = n;
    p.start = std::min(p.start, std::max(0.0, n - LoopPoints::min_frames));
    p.on = p.end > p.start;
    p.crossfade = std::clamp(p.crossfade, 0.0, std::min(p.start, 0.5 * (p.end - p.start)));
    return p;
}

ZoneLoop default_loop(const Sample& source, const ShapeReadout& shape, TrimSnap snap, double tempo_bpm,
                      std::uint32_t beats_per_bar) noexcept
{
    const std::int64_t frames = source.frames();
    std::int64_t s = std::clamp<std::int64_t>(shape.start, 0, frames);
    std::int64_t e = shape.end > s ? std::min(shape.end, frames) : frames;
    ZoneLoop loop;
    loop.on = true;
    loop.end = e;
    loop.start = s;
    const double speed = shape.speed > 0.0 && std::isfinite(shape.speed) ? shape.speed : 1.0;
    if (!(tempo_bpm > 0.0) || !std::isfinite(tempo_bpm) || beats_per_bar == 0 || !(source.sample_rate() > 0.0)) {
        return loop;
    }
    // One bar as played, in source frames.
    const double bar = 60.0 * static_cast<double>(beats_per_bar) * source.sample_rate() / tempo_bpm * speed;
    const auto from = static_cast<std::int64_t>(std::llround(static_cast<double>(e) - bar));
    if (from <= s) {
        return loop; // shorter than a bar: all of S..E
    }
    // The bar grid as played: bar lines `bar` source frames apart.
    std::int64_t start = snap_trim_point(source, from, snap, tempo_bpm / speed, beats_per_bar);
    if (start <= s || start >= e) {
        start = from;
    }
    loop.start = start;
    return loop;
}

} // namespace pun::engine
