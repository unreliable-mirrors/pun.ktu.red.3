// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Where the S and E handles land (ADR 0025, 0126): free by default; while
// SHIFT is held, 1/16 for a sound in BARS or SPEED, ZERO-X for one in SECONDS.
//
//   - sixteenth: the nearest 1/16 note (a quarter of a beat), counted from
//     the sound's first frame, at the shape's tempo; bar lines are on it;
//   - zero_x: the nearest zero crossing of the sound (the mid of its
//     channels), within `zero_x_radius` frames; the sound's two ends always
//     count as crossings. No crossing in reach: the frame as given;
//   - free: the frame as given.
// Every result is clamped to [0, frames].
//
// Any thread, no allocation (the UI calls it while dragging).

#include <pun/engine/sample.hpp>

#include <cstdint>

namespace pun::engine {

enum class TrimSnap : std::uint8_t {
    free,
    sixteenth,
    zero_x,
};

[[nodiscard]] const char* trim_snap_name(TrimSnap snap) noexcept; // "FREE", "1/16", "ZERO-X"

// About 20 ms at 48 kHz: further than half a period of anything above 25 Hz.
inline constexpr std::int64_t zero_x_radius = 1024;

// The nearest frame f in [frame - radius, frame + radius] where the mid
// signal crosses zero: mid(f) == 0, or mid(f - 1) and mid(f) have opposite
// signs (f is then the frame after the crossing, so a trim starting there
// starts on the rising or falling edge, not before it). 0 and frames()
// count as crossings. Ties go to the earlier frame. -1 if none in reach.
[[nodiscard]] std::int64_t nearest_zero_crossing(const Sample& sound, std::int64_t frame,
                                                 std::int64_t radius = zero_x_radius) noexcept;

// The S or E handle at `frame`, snapped. `tempo_bpm` and `beats_per_bar`
// are used by sixteenth only (the grid does not depend on beats_per_bar,
// which is kept for the callers' symmetry; 0 still means no grid).
[[nodiscard]] std::int64_t snap_trim_point(const Sample& sound, std::int64_t frame, TrimSnap snap,
                                           double tempo_bpm = 120.0, std::uint32_t beats_per_bar = 4) noexcept;

} // namespace pun::engine
