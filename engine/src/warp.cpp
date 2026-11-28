// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/warp.hpp>

#include <pun/engine/time_stretch.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

namespace {

// AUTO WARP places a marker on the stretcher's onset when one lies this
// close after the slice detector's hit (which sits just before the attack,
// ~1-3 ms early) or a little before it.
constexpr double onset_before_ms = 2.0;
constexpr double onset_after_ms = 12.0;

} // namespace

double warp_beats(const Sample& source, const SoundShape& shape) noexcept
{
    if (source.frames() <= 0) {
        return 0.0;
    }
    const ShapeReadout r = read_shape(source, shape);
    if (shape.mode == TimeMode::bars) {
        return r.beats;
    }
    const double per_bar = shape.beats_per_bar > 0 ? static_cast<double>(shape.beats_per_bar) : 4.0;
    return r.bars * per_bar;
}

WarpTidy tidy_warp(std::span<const WarpMarker> markers, const Sample& source, const SoundShape& shape)
{
    WarpTidy result;
    std::vector<WarpRefusal> why(markers.size(), WarpRefusal::none);
    WarpMarkers kept;
    if (source.frames() > 0) {
        const ShapeReadout r = read_shape(source, shape);
        kept.count = static_cast<std::uint32_t>(
            select_warp(markers, r.start, r.end, warp_beats(source, shape), r.frames, kept.points, why));
    } else {
        std::fill(why.begin(), why.end(), WarpRefusal::outside_trim);
    }
    result.kept.assign(kept.markers().begin(), kept.markers().end());
    for (std::size_t i = 0; i < markers.size(); ++i) {
        if (why[i] != WarpRefusal::none) {
            result.refused.push_back({i, markers[i], why[i]});
        }
    }
    return result;
}

AutoWarpResult auto_warp(const Sample& source, const SoundShape& shape, const AutoWarpSettings& settings)
{
    AutoWarpResult result;
    if (source.frames() <= 0 || !(source.sample_rate() > 0.0)) {
        return result;
    }
    const ShapeReadout r = read_shape(source, shape);
    const double beats = warp_beats(source, shape);
    const double grid = settings.grid_beats > 0.0 && std::isfinite(settings.grid_beats) ? settings.grid_beats : 0.25;
    if (!(beats > 0.0) || r.end <= r.start) {
        return result;
    }

    SliceSettings slicing;
    slicing.mode = SliceMode::transients;
    slicing.sensitivity = settings.sensitivity;
    std::vector<std::int64_t> hits = detect_slices(source, r.start, r.end, slicing);
    if (!hits.empty() && hits.front() == r.start) {
        hits.erase(hits.begin()); // S is the map's start, not a hit
    }
    result.hits = hits.size();
    if (hits.empty()) {
        return result;
    }

    // The stretcher's onsets over the trim, in source frames: a marker on
    // one makes it the centre of its 1:1 region (ADR 0213).
    std::span<const float> channels[Sample::max_channels];
    for (std::uint32_t c = 0; c < source.channel_count(); ++c) {
        channels[c] = std::span<const float>(source.channel(c) + r.start, static_cast<std::size_t>(r.end - r.start));
    }
    const Sample trim(source.sample_rate(), std::span<const std::span<const float>>(channels, source.channel_count()));
    std::vector<std::int64_t> onsets = detect_stretch_transients(trim);
    for (std::int64_t& o : onsets) {
        o += r.start;
    }
    const double ms = source.sample_rate() / 1000.0;

    struct Candidate {
        WarpMarker marker;
        double off = 0.0; // beats from its line
    };
    std::vector<Candidate> candidates;
    const auto length = static_cast<double>(r.end - r.start);
    for (const std::int64_t hit : hits) {
        std::int64_t at = hit;
        const auto lo = static_cast<std::int64_t>(std::floor(static_cast<double>(hit) - onset_before_ms * ms));
        const auto hi = static_cast<std::int64_t>(std::ceil(static_cast<double>(hit) + onset_after_ms * ms));
        const auto o = std::lower_bound(onsets.begin(), onsets.end(), lo);
        if (o != onsets.end() && *o <= hi) {
            at = *o;
        }
        const double u = static_cast<double>(at - r.start) / length * beats;
        const double line = std::round(u / grid) * grid;
        if (line <= 0.0 || line >= beats - 1e-9) {
            ++result.dropped; // on S's or E's line: they are pinned already
            continue;
        }
        if (!candidates.empty() && candidates.back().marker.beat == line) {
            ++result.dropped; // two hits on one line: the nearer keeps it
            if (std::abs(u - line) < candidates.back().off) {
                candidates.back() = {{at, line}, std::abs(u - line)};
            }
            continue;
        }
        candidates.push_back({{at, line}, std::abs(u - line)});
    }
    std::vector<WarpMarker> markers;
    markers.reserve(candidates.size());
    for (const Candidate& c : candidates) {
        markers.push_back(c.marker);
    }
    WarpTidy tidy = tidy_warp(markers, source, shape);
    result.dropped += tidy.refused.size();
    result.markers = std::move(tidy.kept);
    return result;
}

} // namespace pun::engine
