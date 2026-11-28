// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Slice detection (ADR 0209, issue #184): where a sound's slice markers go,
// over its S-E range, for the three ways of making slices:
//
//   - TRANSIENTS: at each detected hit, with SENS 0..1 (0-100 %);
//   - EQUAL: 4, 8, 16 or 32 equal parts of S-E;
//   - GRID: every 1/4, 1/8 or 1/16 at the sound's tempo.
//
// The result is a sorted list of slice start frames (source frames, like S
// and E), the first one always S, at most max_slices, no two closer than
// min_slice_gap_seconds (a marker closer than that to the one before it, or
// to E, is dropped; S always stays). Slice i ends where slice i + 1 starts;
// the last one ends at E.
//
// TRANSIENTS, the onset detector (constants in slice_detect.cpp):
//   1. the channels' mean, read around S-E from the whole sound (a hit
//      just after S is seen with its real context, not as a start from
//      silence);
//   2. the onset function, a banded log spectral flux: Hann frames of about
//      21 ms (1024 at 48 kHz) every 1/8 frame (2.7 ms); the bins grouped
//      six bands to the octave from 30 Hz to 16 kHz (each at least one
//      bin, so a kick's few low bins weigh like a hat's many high ones);
//      each band's level log(1 + 1000 x mean magnitude). A frame's flux is
//      the mean over the bands of each band's rise over its own max in the
//      frames from 1/4 to 1 1/4 frame earlier, less a 2.6 dB dead zone:
//      noise, decays and vibrato rarely rise that far over their own recent
//      max; a hit does, in many bands at once;
//   3. peaks: the frames whose flux is the highest within +-20 ms;
//   4. a peak's strength: its flux / (the median flux 100 ms before to
//      50 ms after it + a floor). It counts when the strength reaches the
//      SENS threshold: 10 at SENS 0, 0.625 at 100 %, geometric in between
//      (2.5 at the default 50 %). The peaks and strengths do not depend on
//      SENS, so more SENS never gives fewer slices;
//   5. a hit's place: the same flux at a quarter of the frame (256 at
//      48 kHz) every 1/16 of it (0.33 ms), searched from 8 ms before to
//      12 ms after the peak frame's centre; its highest frame, less a 1 ms
//      pre-roll, is the slice start (just before the attack);
//   6. strongest first, a hit is kept unless it is within 10 ms of S, E or
//      a hit kept already; at most 63 after S.
// Measured on synthetic material (tests/fast/slice_detect_test.cpp): drum
// loops and plucks within ~2.3 ms of the true start, always before it; no
// hits on white noise or a held pad at the default SENS. A quiet hat right
// after a snare (only a few dB over its noise tail) can be missed.
//
// GRID's tempo, the convention: `tempo_bpm` is the tempo the sound is
// heard against and `speed` its playback speed (source frames per output
// frame, ShapeReadout::speed). A 1/16 is 15 / tempo seconds of playback,
// 15 x rate x speed / tempo source frames, counted from S:
//   - a sound in BARS: the shape's tempo_bpm and the readout's speed, so the
//     grid divides S-E into bars x beats-per-bar x 4 sixteenths exactly;
//   - otherwise: the song's tempo and the sound's speed (1 at SPEED 1x).
//
// Not the audio thread (allocates, computes): a UI or worker thread runs it,
// and the result goes to the engine as the sound's slice markers.

#include <pun/engine/sample.hpp>

#include <cstdint>
#include <span>
#include <vector>

namespace pun::engine {

enum class SliceMode : std::uint8_t {
    transients,
    equal,
    grid,
};

enum class SliceGrid : std::uint8_t {
    quarter,   // 1/4: every beat
    eighth,    // 1/8
    sixteenth, // 1/16
};

[[nodiscard]] const char* slice_mode_name(SliceMode mode) noexcept; // "TRANSIENTS", "EQUAL", "GRID"
[[nodiscard]] const char* slice_grid_name(SliceGrid grid) noexcept; // "1/4", "1/8", "1/16"

inline constexpr std::size_t max_slices = 64;
inline constexpr double min_slice_gap_seconds = 0.010;
inline constexpr double default_slice_sensitivity = 0.5; // SENS 50 %

struct SliceSettings {
    SliceMode mode = SliceMode::transients;
    double sensitivity = default_slice_sensitivity; // TRANSIENTS: SENS, 0..1 (clamped)
    std::uint32_t equal_parts = 16;                 // EQUAL: 4, 8, 16 or 32 (any 1..64 works)
    SliceGrid grid = SliceGrid::sixteenth;          // GRID
    double tempo_bpm = 120.0;                       // GRID: see the convention above
    double speed = 1.0;                             // GRID: the sound's playback speed
};

// The slice starts over [start, end) of a sound given as its channels (1 or
// 2 arrays of equal length; more are mixed the same way) at `sample_rate`.
// start and end are clamped to [0, frames]; an empty range, an empty sound
// or a rate <= 0 gives {} (no slices). An invalid GRID tempo or speed gives
// {start}.
[[nodiscard]] std::vector<std::int64_t> detect_slices(std::span<const std::span<const float>> channels,
                                                      double sample_rate, std::int64_t start, std::int64_t end,
                                                      const SliceSettings& settings);

// The same for a Sample.
[[nodiscard]] std::vector<std::int64_t> detect_slices(const Sample& sound, std::int64_t start, std::int64_t end,
                                                      const SliceSettings& settings);

// The cap and dedupe rule on any marker list (also for markers edited by
// hand): sorts, drops markers outside (start, end), puts `start` first,
// drops a marker closer than min_slice_gap_seconds to the one kept before
// it or to `end`, and keeps the first max_slices. {} if start >= end.
[[nodiscard]] std::vector<std::int64_t> tidy_slices(std::vector<std::int64_t> markers, double sample_rate,
                                                    std::int64_t start, std::int64_t end);

} // namespace pun::engine
