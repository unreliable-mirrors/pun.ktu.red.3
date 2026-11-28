// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The zone's loop (issue #22, ADR 0010, 0025, 0046): on / off, a start and
// an end inside S..E, and an X-Fade time.
//
// Where the points live: like S and E, in **source frames** (ZoneLoop), so
// a loop stays on the same material when the speed or the trim changes.
// The voices play the shaped sound (ADR 0033); resolve_loop() maps the
// points onto its frames,
//   shaped = (source - S) x frames / (E - S)   (about (source - S) / speed),
// as fractional frames, and clamps them to the sound. A zone without a
// source plays `sample` as given; its loop is in that sample's frames.
//
// The seam (FWD and REV loops). The loop is the region [start, end) played
// as a periodic signal. With an X-Fade of X frames, the last X frames
// before the end, [end - X, end), are a smoothstep crossfade from the sound
// into the X frames before the start, [start - X, start): at end - X it is
// the sound, at the end it is the frame before the start, so the jump from
// end to start is continuous in value and slope. The crossfade is a
// function of the read position only, the same for either direction and
// for any key (root, cached copies, a live shifter's input). X is clamped
// to the frames before the start and to half the loop: a loop that starts
// at the sound's first frame has a hard seam.
//
// P-P (ping-pong, PlayDirection::ping_pong) needs the loop: without it the
// direction is refused ("P-P NEEDS LOOP", direction_refusal() in
// project_snapshot.hpp) and the zone plays forward. A P-P note starts
// forward from the first frame and turns at the loop's points with the 5 ms
// turnaround of ADR 0042, timed so the old direction's read fades out just
// as it reaches the point. The X-Fade is not used by P-P.
//
// Any thread, no allocation.

#include <pun/engine/sample.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/engine/trim_snap.hpp>

#include <cstdint>

namespace pun::engine {

struct ZoneLoop {
    static constexpr double default_crossfade_ms = 10.0;
    static constexpr double max_crossfade_ms = 2000.0;

    bool on = false;
    // In source frames (the sample's, for a zone without a source): start
    // is the first looped frame, end one past the last; end < 0 means E.
    // Clamped to S..E by resolve_loop().
    std::int64_t start = 0;
    std::int64_t end = -1;
    double crossfade_ms = default_crossfade_ms; // X-Fade; 0: a hard seam

    friend bool operator==(const ZoneLoop&, const ZoneLoop&) = default;
};

// A loop resolved onto the playable sound's frames: what the voices read.
struct LoopPoints {
    // Loops shorter than this are lengthened (from the start, else back
    // from the end), so a loop is never degenerate.
    static constexpr double min_frames = 64.0;

    bool on = false;
    double start = 0.0;     // first looped frame (fractional)
    double end = 0.0;       // one past the last
    double crossfade = 0.0; // X-Fade in frames of the sound: <= start, <= (end - start) / 2

    [[nodiscard]] double length() const noexcept { return end - start; }
    friend bool operator==(const LoopPoints&, const LoopPoints&) = default;
};

// `sound`: the playable sound (the zone's sample). `shape`: what it is (the
// zone's shape_readout); `shaped`: the zone has a source, so `loop` is in
// source frames and is mapped through `shape`. Off, or nothing to loop:
// an off LoopPoints.
[[nodiscard]] LoopPoints resolve_loop(const ZoneLoop& loop, const Sample& sound, const ShapeReadout& shape,
                                      bool shaped) noexcept;

// The same loop clamped to a sound of `frames` frames (a stale copy).
[[nodiscard]] LoopPoints clamp_loop(const LoopPoints& loop, std::int64_t frames) noexcept;

// A loop given in frames of a sound of `frames` frames, clamped as
// resolve_loop() clamps (at least min_frames long, the X-Fade `crossfade`
// frames at most the frames before the start and half the loop). Off for
// an empty sound. The audition voice's region (issue #105, audition.hpp).
[[nodiscard]] LoopPoints loop_points(double start, double end, double crossfade, std::int64_t frames) noexcept;

// The seam of a FWD / REV loop (issue #22; shared with the audition voice,
// issue #105): over the crossfade zone [end - crossfade, end) the read at
// the position crossfades, along a smoothstep, into the read one loop length
// earlier (the frames before the start), so the loop's last frame flows into
// its first.
struct LoopSeam {
    double from = 0.0; // end - crossfade (from == end: no zone)
    double end = 0.0;
    double length = 0.0;
    double inv_crossfade = 0.0;

    // The share of the read at `position`; the rest goes to the read at
    // position - length. 1 outside the zone (and for LoopSeam{}: no seam).
    [[nodiscard]] float weight(double position) const noexcept
    {
        if (position < from || position >= end) {
            return 1.0f;
        }
        const double t = (end - position) * inv_crossfade;
        return static_cast<float>(t * t * (3.0 - 2.0 * t));
    }
};

[[nodiscard]] inline LoopSeam seam_of(const LoopPoints& loop) noexcept
{
    LoopSeam s;
    s.end = loop.end;
    s.length = loop.length();
    s.from = loop.end;
    if (loop.crossfade > 0.0) {
        s.from = loop.end - loop.crossfade;
        s.inv_crossfade = 1.0 / loop.crossfade;
    }
    return s;
}

// A FWD / REV loop's step: a read that steps over the end (forward) or below
// the start (back) from inside the loop goes on a loop length away. A read
// outside the loop goes on as it is.
[[nodiscard]] inline double loop_wrap(double position, double rate, const LoopPoints& loop) noexcept
{
    const double next = position + rate;
    if (rate >= 0.0) {
        return position < loop.end && next >= loop.end ? next - loop.length() : next;
    }
    return position >= loop.start && next < loop.start ? next + loop.length() : next;
}

// Turning the loop on (ADR 0025): the last bar of S..E, as played (a bar at
// the shape's tempo, times its speed, in source frames), with its start on
// the sound's snap (1/16: the nearest 1/16 note as played; ZERO-X: the
// nearest zero crossing; ADR 0126).
// The end is E. A sound shorter than a bar loops S..E whole. `source`: the
// sound S and E are frames of; `shape`: the zone's resolved shape (its
// start, end and speed); tempo and beats per bar: the shape's.
[[nodiscard]] ZoneLoop default_loop(const Sample& source, const ShapeReadout& shape, TrimSnap snap,
                                    double tempo_bpm, std::uint32_t beats_per_bar) noexcept;

} // namespace pun::engine
