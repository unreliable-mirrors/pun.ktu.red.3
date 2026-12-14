// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/sound_shape.hpp>

#include <algorithm>
#include <cmath>
#include <span>
#include <vector>

namespace pun::engine {

namespace {

// resample()'s output length: every n with n x step < frames.
std::int64_t resampled_frames(std::int64_t frames, double step) noexcept
{
    const auto end = static_cast<double>(frames);
    auto count = static_cast<std::int64_t>(std::ceil(end / step));
    while (count > 0 && static_cast<double>(count - 1) * step >= end) {
        --count;
    }
    while (static_cast<double>(count) * step < end) {
        ++count;
    }
    return count;
}

bool positive(double v) noexcept
{
    return v > 0.0 && std::isfinite(v);
}

// select_warp() looks at this many markers at most (its scratch is on the stack).
constexpr std::size_t warp_scan_max = 256;

} // namespace

const char* warp_refusal_name(WarpRefusal why) noexcept
{
    switch (why) {
    case WarpRefusal::none: return "IN USE";
    case WarpRefusal::not_finite: return "NOT A BEAT";
    case WarpRefusal::outside_trim: return "OUTSIDE S-E";
    case WarpRefusal::outside_bars: return "OUTSIDE BARS";
    case WarpRefusal::not_increasing: return "OUT OF ORDER";
    case WarpRefusal::too_steep: return "TOO STEEP";
    case WarpRefusal::too_many: return "TOO MANY";
    }
    return "?";
}

const char* sound_channels_name(SoundChannels channels) noexcept
{
    switch (channels) {
    case SoundChannels::stereo: return "STEREO";
    case SoundChannels::left: return "L";
    case SoundChannels::right: return "R";
    case SoundChannels::mono: return "MONO";
    }
    return "?";
}

std::size_t select_warp(std::span<const WarpMarker> markers, std::int64_t start, std::int64_t end, double beats,
                        std::int64_t frames, std::span<WarpMarker> out, std::span<WarpRefusal> why) noexcept
{
    const bool tell = why.size() == markers.size();
    const auto refuse = [&](std::size_t i, WarpRefusal r) noexcept {
        if (tell) {
            why[i] = r;
        }
    };
    for (std::size_t i = 0; i < markers.size(); ++i) {
        refuse(i, i < warp_scan_max ? WarpRefusal::none : WarpRefusal::too_many);
    }
    const std::size_t room = std::min(out.size(), WarpMarkers::capacity);
    if (end <= start || frames <= 0 || !positive(beats) || room == 0) {
        for (std::size_t i = 0; i < std::min(markers.size(), warp_scan_max); ++i) {
            refuse(i, !std::isfinite(markers[i].beat) ? WarpRefusal::not_finite
                      : end <= start                  ? WarpRefusal::outside_trim
                      : room == 0                     ? WarpRefusal::too_many
                                                      : WarpRefusal::outside_bars);
        }
        return 0;
    }

    // 1. Inside the trim and the bars.
    std::array<std::uint16_t, warp_scan_max> order{};
    std::size_t n = 0;
    for (std::size_t i = 0; i < std::min(markers.size(), warp_scan_max); ++i) {
        const WarpMarker& m = markers[i];
        if (!std::isfinite(m.beat)) {
            refuse(i, WarpRefusal::not_finite);
        } else if (m.source <= start || m.source >= end) {
            refuse(i, WarpRefusal::outside_trim);
        } else if (m.beat <= 0.0 || m.beat >= beats) {
            refuse(i, WarpRefusal::outside_bars);
        } else {
            order[n++] = static_cast<std::uint16_t>(i);
        }
    }
    // By source frame, then beat, then as given (insertion sort: stable).
    const auto before = [&](std::uint16_t a, std::uint16_t b) noexcept {
        const WarpMarker& x = markers[a];
        const WarpMarker& y = markers[b];
        return x.source != y.source ? x.source < y.source : x.beat < y.beat;
    };
    for (std::size_t i = 1; i < n; ++i) {
        const std::uint16_t v = order[i];
        std::size_t j = i;
        while (j > 0 && before(v, order[j - 1])) {
            order[j] = order[j - 1];
            --j;
        }
        order[j] = v;
    }

    // 2. The longest run increasing in both (the earliest such run on a tie).
    std::array<std::uint16_t, warp_scan_max> length{};
    std::array<std::int16_t, warp_scan_max> previous{};
    std::size_t best = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const WarpMarker& m = markers[order[i]];
        length[i] = 1;
        previous[i] = -1;
        for (std::size_t j = 0; j < i; ++j) {
            const WarpMarker& p = markers[order[j]];
            if (p.source < m.source && p.beat < m.beat && length[j] + 1 > length[i]) {
                length[i] = static_cast<std::uint16_t>(length[j] + 1);
                previous[i] = static_cast<std::int16_t>(j);
            }
        }
        if (length[i] > length[best]) {
            best = i;
        }
    }
    std::array<bool, warp_scan_max> in_run{};
    if (n > 0) {
        for (auto i = static_cast<std::int16_t>(best); i >= 0; i = previous[static_cast<std::size_t>(i)]) {
            in_run[static_cast<std::size_t>(i)] = true;
        }
    }

    // 3. Every piece within the speed range, from S onward.
    const double frames_per_beat = static_cast<double>(frames) / beats;
    const auto playable = [&](double s0, double b0, double s1, double b1) noexcept {
        const double speed = (s1 - s0) / ((b1 - b0) * frames_per_beat);
        return speed >= SoundShape::min_speed * (1.0 - 1e-9) && speed <= SoundShape::max_speed * (1.0 + 1e-9);
    };
    const auto e = static_cast<double>(end);
    double s0 = static_cast<double>(start);
    double b0 = 0.0;
    std::size_t kept = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const WarpMarker& m = markers[order[i]];
        if (!in_run[i]) {
            refuse(order[i], WarpRefusal::not_increasing);
            continue;
        }
        const auto s = static_cast<double>(m.source);
        if (!playable(s0, b0, s, m.beat) || !playable(s, m.beat, e, beats)) {
            refuse(order[i], WarpRefusal::too_steep);
            continue;
        }
        if (kept == room) {
            refuse(order[i], WarpRefusal::too_many);
            continue;
        }
        out[kept++] = m;
        s0 = s;
        b0 = m.beat;
    }
    return kept;
}

double shaped_frame(const ShapeReadout& shape, double source_frame) noexcept
{
    if (!(shape.end > shape.start) || shape.frames <= 0) {
        return source_frame;
    }
    const auto length = static_cast<double>(shape.end - shape.start);
    const auto frames = static_cast<double>(shape.frames);
    const double x = source_frame - static_cast<double>(shape.start);
    if (!shape.warped() || !(shape.beats > 0.0) || x <= 0.0 || x >= length) {
        return x * (frames / length); // as loops and slices always mapped (bit for bit)
    }
    // Piecewise between S -> 0, the markers, E -> frames.
    const double per_beat = frames / shape.beats;
    double s0 = 0.0;
    double u0 = 0.0;
    for (const WarpMarker& m : shape.warp.markers()) {
        const double s1 = static_cast<double>(m.source - shape.start);
        const double u1 = m.beat * per_beat;
        if (x < s1) {
            return u0 + (x - s0) * (u1 - u0) / (s1 - s0);
        }
        s0 = s1;
        u0 = u1;
    }
    return u0 + (x - s0) * (frames - u0) / (length - s0);
}

ShapeReadout read_shape(const Sample& source, const SoundShape& shape) noexcept
{
    const std::int64_t frames = source.frames();
    ShapeReadout r;
    r.start = std::clamp<std::int64_t>(shape.start, 0, frames - 1);
    r.end = shape.end < 0 ? frames : std::clamp<std::int64_t>(shape.end, r.start + 1, frames);

    const double tempo = positive(shape.tempo_bpm) ? shape.tempo_bpm : 120.0;
    r.tempo_bpm = tempo;
    const double beats = shape.beats_per_bar > 0 ? static_cast<double>(shape.beats_per_bar) : 4.0;
    const double bar_seconds = 60.0 * beats / tempo;
    const double length = static_cast<double>(r.end - r.start) / source.sample_rate();

    double speed = 1.0;
    switch (shape.mode) {
    case TimeMode::speed:
        speed = shape.speed;
        break;
    case TimeMode::bars:
        speed = positive(shape.bars) ? length / (shape.bars * bar_seconds) : 1.0;
        break;
    case TimeMode::seconds:
        speed = positive(shape.seconds) ? length / shape.seconds : 1.0;
        break;
    }
    if (!positive(speed) || std::abs(speed - 1.0) < 1e-9) {
        speed = 1.0;
    }
    const bool clamped = speed < SoundShape::min_speed || speed > SoundShape::max_speed;
    r.speed = std::clamp(speed, SoundShape::min_speed, SoundShape::max_speed);
    r.frames = resampled_frames(r.end - r.start, r.speed);
    r.seconds = length / r.speed;
    r.bars = r.seconds / bar_seconds;
    r.semitones = 12.0 * std::log2(r.speed);
    r.as_is = r.start == 0 && r.end == frames && r.speed == 1.0;
    if (shape.mode == TimeMode::bars) {
        // Issue #190: the bars' beats (those the speed plays when it was
        // clamped), and the markers in use, placed in them.
        r.beats = positive(shape.bars) && !clamped ? shape.bars * beats : r.bars * beats;
        if (shape.keep_pitch && !shape.warp.empty()) {
            r.warp.count = static_cast<std::uint32_t>(
                select_warp(shape.warp.markers(), r.start, r.end, r.beats, r.frames, r.warp.points));
        }
    }
    if (shape.mode == TimeMode::bars && shape.keep_pitch && (r.speed != 1.0 || !r.warp.empty())) {
        r.stretch = true; // issue #188: the pitch stays
        r.semitones = 0.0;
        r.as_is = false;
    }
    return r;
}

ShapeReadout ShapeReadout::tape() const noexcept
{
    ShapeReadout r = *this;
    if (r.stretch) {
        r.stretch = false;
        r.semitones = 12.0 * std::log2(r.speed);
        r.warp = WarpMarkers{};
    }
    return r;
}

SoundShape in_time_mode(const Sample& source, SoundShape shape, TimeMode mode) noexcept
{
    const ShapeReadout r = read_shape(source, shape);
    shape.mode = mode;
    switch (mode) {
    case TimeMode::speed: shape.speed = r.speed; break;
    case TimeMode::bars: shape.bars = r.bars; break;
    case TimeMode::seconds: shape.seconds = r.seconds; break;
    }
    return shape;
}

std::shared_ptr<const Sample> render_shape(const Sample& source, const ShapeReadout& shape, const SincTable& table)
{
    const auto length = static_cast<std::size_t>(shape.end - shape.start);
    std::vector<float> rendered[Sample::max_channels];
    std::span<const float> channels[Sample::max_channels];
    for (std::uint32_t c = 0; c < source.channel_count(); ++c) {
        rendered[c] = resample(std::span<const float>(source.channel(c) + shape.start, length), shape.speed, table);
        channels[c] = rendered[c];
    }
    return std::make_shared<const Sample>(source.sample_rate(),
                                          std::span<const std::span<const float>>(channels, source.channel_count()));
}

} // namespace pun::engine
