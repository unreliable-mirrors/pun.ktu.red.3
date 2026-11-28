// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Warp markers, made and checked (issue #190, ADR 0209). The markers live
// in the sound's shape (SoundShape::warp, sound_shape.hpp: what they mean,
// and read_shape(), which uses those that select_warp() accepts); the
// stretched copy follows them (stretch_map(), sound_stretcher.hpp), and
// loops and slices map through them (shaped_frame()).
//
//   - tidy_warp(): for markers placed or moved by hand. Which are in use
//     and, for each other one, why not (out of order, outside S-E or the
//     bars, too steep, too many). A marker is never moved: it is used as
//     given or refused.
//   - auto_warp(): AUTO WARP. A marker at each detected hit
//     (detect_slices TRANSIENTS, slice_detect.hpp, at SENS), placed on the
//     stretcher's own onset where one is within a few ms (so the stretcher
//     keeps that hit an exact copy, landing on its beat: ADR 0213), and
//     pinned to the nearest 1/16 of the BARS grid where it lies now: the
//     take is taken to be roughly in time (each hit within 1/32 of its
//     line). Hits that snap to S's or E's line, or to a line another hit
//     took (the nearer one keeps it), are dropped.
//
// Not the audio thread (allocates, computes): a UI or worker thread runs
// these and the result goes to the engine in the sound's shape.

#include <pun/engine/sample.hpp>
#include <pun/engine/slice_detect.hpp>
#include <pun/engine/sound_shape.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace pun::engine {

// The bars' length in beats that `shape`'s markers are placed in, on
// `source`: bars x beats per bar (in bars mode; another mode: the bars it
// plays now, ShapeReadout::bars). 0 if none.
[[nodiscard]] double warp_beats(const Sample& source, const SoundShape& shape) noexcept;

struct WarpTidy {
    struct Refused {
        std::size_t index = 0; // into the markers given
        WarpMarker marker;
        WarpRefusal why = WarpRefusal::none;
    };
    std::vector<WarpMarker> kept; // in use, sorted (at most WarpMarkers::capacity)
    std::vector<Refused> refused; // the others, in the order given
};

// The markers in use for `shape` on `source` (as read_shape() would use
// them in bars mode with KEEP PITCH) and the refused ones with the reason.
[[nodiscard]] WarpTidy tidy_warp(std::span<const WarpMarker> markers, const Sample& source, const SoundShape& shape);

struct AutoWarpSettings {
    double sensitivity = default_slice_sensitivity; // SENS, 0..1, as for TRANSIENTS slices
    double grid_beats = 0.25;                       // the snap: 1/16 in 4/4
};

struct AutoWarpResult {
    std::vector<WarpMarker> markers; // for SoundShape::warp (in use: tidy_warp keeps them all)
    std::size_t hits = 0;            // hits detected after S
    std::size_t dropped = 0;         // hits left without a marker (an end's line, a collision, refused)
};

// AUTO WARP (above) over `shape`'s S..E on `source`, placed in
// warp_beats() beats. No beats or no hits: no markers.
[[nodiscard]] AutoWarpResult auto_warp(const Sample& source, const SoundShape& shape,
                                       const AutoWarpSettings& settings = {});

} // namespace pun::engine
