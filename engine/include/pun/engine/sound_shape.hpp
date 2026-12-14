// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The shaped sound (ADR 0024 steps 2-3, 0025, 0026; issue #11): trim the
// source to S..E, then set its time as a speed or a duration. Varispeed:
// the pitch follows the speed, like tape.
//
// The source stays whole; S..E and the time are settings (SoundShape). The
// playable sound is rendered from them off the audio thread (render_shape)
// with the windowed-sinc resampler (resample(), ADR 0031) and published to
// the voices by snapshot swap (see Engine and SoundShaper).
//
// The time is set one of three ways (TimeMode):
//   - speed: free, no semitone snap (ADR 0026);
//   - duration in bars: the product's default (ADR 0026); the speed is
//     derived from the bars and the tempo stored with the setting (the song
//     tempo at the moment it was set), so a later tempo change does not
//     change the sound;
//   - duration in seconds.
// In bars mode KEEP PITCH (keep_pitch, issue #188) time-stretches instead
// of varispeeding: the readout says `stretch`, and the Engine renders the
// copy with the stretcher (sound_stretcher.hpp) and keeps the tempo at the
// song's.
// read_shape() resolves a setting against its source into what is rendered
// and the readouts: speed, duration in seconds and bars, pitch change in
// semitones.

#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace pun::engine {

enum class TimeMode : std::uint8_t {
    speed,
    bars,
    seconds,
};

// Warp (issue #190, ADR 0209): a marker pins a frame of the recording to a
// beat of the sound's BARS length, so a loosely played take locks to the
// grid. The sound is stretched piece by piece between the markers (the
// stretcher's TimeMap, time_stretch.hpp): S lands on beat 0, E on the bars'
// end (bars x beats per bar), each marker on its beat. Only BARS with KEEP
// PITCH uses them; in any other setting they are kept and unused.
//
// The markers in use (read_shape: ShapeReadout::warp) are those that are
// inside S..E (source) and inside the bars (beat), strictly increasing in
// both, with every piece between them played at a speed within
// [SoundShape::min_speed, max_speed]; select_warp() says why any other is
// refused (warp.hpp: tidy_warp() for markers edited by hand, auto_warp()).
struct WarpMarker {
    std::int64_t source = 0; // a source frame, like S and E
    double beat = 0.0;       // where it lands: beats from S (0) to the bars' end

    friend bool operator==(const WarpMarker&, const WarpMarker&) = default;
};

struct WarpMarkers {
    static constexpr std::size_t capacity = 64;

    std::array<WarpMarker, capacity> points{}; // [0, count): the markers
    std::uint32_t count = 0;

    [[nodiscard]] std::span<const WarpMarker> markers() const noexcept { return {points.data(), count}; }
    [[nodiscard]] bool empty() const noexcept { return count == 0; }
    // Sets the markers (the first `capacity` of them, as given).
    void set_markers(std::span<const WarpMarker> markers) noexcept
    {
        count = static_cast<std::uint32_t>(std::min(markers.size(), capacity));
        points.fill(WarpMarker{});
        std::copy_n(markers.begin(), count, points.begin());
    }

    friend bool operator==(const WarpMarkers& x, const WarpMarkers& y) noexcept
    {
        return std::ranges::equal(x.markers(), y.markers());
    }
};

// Why select_warp() leaves a marker out.
enum class WarpRefusal : std::uint8_t {
    none,           // in use
    not_finite,     // the beat is NaN or infinite
    outside_trim,   // the source frame is not strictly inside S..E
    outside_bars,   // the beat is not strictly inside 0..the bars' length
    not_increasing, // out of order with the others (source and beat must both increase)
    too_steep,      // a piece next to it would play faster than max_speed or slower than min_speed
    too_many,       // past WarpMarkers::capacity markers in use
};

[[nodiscard]] const char* warp_refusal_name(WarpRefusal why) noexcept; // "OUT OF ORDER", ...

struct SoundShape {
    // Speeds are clamped to this range (-36 / +36 semitones): a slower
    // speed renders a longer sound (1/8 of a 30 s stereo sound is 92 MB).
    static constexpr double min_speed = 0.125;
    static constexpr double max_speed = 8.0;

    // Trim, in source frames: start is the first frame played, end one past
    // the last; end < 0 means the source's end. Clamped to the source, at
    // least one frame.
    std::int64_t start = 0;
    std::int64_t end = -1;

    // Time: the value of the active mode is used; the others are kept (the
    // UI's last value for each).
    TimeMode mode = TimeMode::speed;
    double speed = 1.0;   // x; 1.5 = faster, shorter and +7.02 semitones
    double bars = 1.0;    // the trimmed sound's duration in bars
    double seconds = 1.0; // its duration in seconds

    // The song tempo when the setting was made: derives the speed in bars
    // mode, and the bars readout in every mode. With KEEP PITCH in bars
    // mode the Engine keeps it at the song's tempo (it follows the tempo).
    double tempo_bpm = 120.0;
    std::uint32_t beats_per_bar = 4;

    // KEEP PITCH (issue #188, ADR 0209): in bars mode, the trim is
    // time-stretched to the bars' length instead of varispeeded, so its
    // pitch stays; tape-style (false) is varispeed as in the other modes.
    // On for new sounds; a set without it opens with it off. Only bars mode
    // reads it.
    bool keep_pitch = true;

    // Warp markers (issue #190, above): used in bars mode with keep_pitch.
    // None (the default, and a set without them) renders as before.
    WarpMarkers warp;

    // CHANNELS (issue #294, ADR 0337; sample.hpp): which channels of a
    // stereo sound the voices play. It doesn't change the render (cached
    // and shaped copies stay stereo; the voices pick what they read). A
    // note takes it at its note on. STEREO for new sounds and for sets and
    // sounds saved without it.
    SoundChannels channels = SoundChannels::stereo;

    friend bool operator==(const SoundShape&, const SoundShape&) = default;
};

// "STEREO", "L", "R", "MONO".
[[nodiscard]] const char* sound_channels_name(SoundChannels channels) noexcept;

// A setting resolved against its source: what render_shape() renders, and
// the readouts.
struct ShapeReadout {
    std::int64_t start = 0;  // clamped trim, source frames
    std::int64_t end = 0;
    double speed = 1.0;      // clamped to [min_speed, max_speed]
    std::int64_t frames = 0; // of the rendered sound (resample()'s count)
    double seconds = 0.0;    // its duration: (end - start) / (rate x speed)
    double bars = 0.0;       // the same at the setting's tempo
    double semitones = 0.0;  // the pitch change: 12 log2(speed); 0 when stretched
    bool as_is = true;       // the whole source at speed 1: played without a render
    // KEEP PITCH (issue #188): bars mode with keep_pitch at a speed other
    // than 1. The sound is the trim time-stretched to `frames` frames (the
    // varispeed render's count, so frames map the same way), its pitch
    // unchanged (semitones 0). `speed` still says how much faster it plays.
    bool stretch = false;
    // Warp (issue #190): the shape's markers in use (select_warp), only
    // when stretched; `beats` is the bars' length in beats they are placed
    // in (bars mode: bars x beats per bar; 0 in the other modes). With
    // markers, the trim is stretched along
    // the warp map (shaped_frame()) instead of uniformly, and it is
    // stretched at speed 1 too (a take of the right length but loose
    // timing). Empty: a uniform stretch, as before.
    WarpMarkers warp;
    double beats = 0.0;

    // The tempo the setting was resolved at (SoundShape::tempo_bpm).
    double tempo_bpm = 120.0;

    // True if both describe the same rendered audio (trim, speed, stretch, warp).
    [[nodiscard]] bool same_render(const ShapeReadout& other) const noexcept
    {
        return start == other.start && end == other.end && speed == other.speed && stretch == other.stretch &&
               warp == other.warp && (warp.empty() || beats == other.beats);
    }
    [[nodiscard]] bool warped() const noexcept { return stretch && !warp.empty(); }

    // The same setting played tape-style (varispeed, no warp): what a
    // stretched sound plays until its stretched copy is ready. Itself if
    // not stretched.
    [[nodiscard]] ShapeReadout tape() const noexcept;
};

// Any thread. Resolves `shape` against `source`. A non-positive or
// non-finite speed or duration resolves to speed 1; a speed within 1e-9 of
// 1 is 1 exactly (a duration matching the trimmed length plays it as is).
// Bars mode with keep_pitch and warp markers in use (select_warp) is
// stretched (`stretch`, `warp`), at speed 1 too.
[[nodiscard]] ShapeReadout read_shape(const Sample& source, const SoundShape& shape) noexcept;

// Any thread, no allocation. Which of `markers` (any order) are in use for
// a trim [start, end) rendered to `frames` frames that are `beats` beats
// long (see WarpMarker): writes them, sorted, to `out` (at most out.size()
// and WarpMarkers::capacity; the rest are too_many) and returns how many.
// `why` (empty, or one per marker) gets each marker's refusal (none: in
// use). The rules, in order: finite, inside the trim and the bars; then the
// most markers that increase in both source and beat (a marker out of
// order with the others is refused, not moved); then, from S onward, a
// marker whose piece from the one before or to E would play outside
// [min_speed, max_speed] is refused. More than 256 markers: the rest are
// too_many.
std::size_t select_warp(std::span<const WarpMarker> markers, std::int64_t start, std::int64_t end, double beats,
                        std::int64_t frames, std::span<WarpMarker> out, std::span<WarpRefusal> why = {}) noexcept;

// Any thread, no allocation. A source frame's place in the rendered sound
// `shape` describes (fractional, not clamped): (source - S) x frames /
// (E - S) for a uniform render (varispeed or stretched), or along the warp
// map for a warped one (piecewise between S -> 0, each marker -> beat x
// frames / beats, and E -> frames; uniform outside S..E). Loops (loop.hpp)
// and slices map through it. A readout without a render (no frames) maps
// the frame as is.
[[nodiscard]] double shaped_frame(const ShapeReadout& shape, double source_frame) noexcept;

// Any thread. `shape` with its time set in `mode`, playing as it does now:
// the new mode's value is the current speed, seconds or bars (at the
// shape's own tempo). A new sound A keeps the old A's time mode this way
// (issue #102, ADR 0127).
[[nodiscard]] SoundShape in_time_mode(const Sample& source, SoundShape shape, TimeMode mode) noexcept;

// Off the audio thread (allocates, computes). Renders source frames
// [shape.start, shape.end) at shape.speed through resample() into a new
// sample at the source's rate (zero outside the trim). shape.frames frames.
// Always varispeed: a stretched shape's copy is render_stretched_shape()'s
// (sound_stretcher.hpp).
[[nodiscard]] std::shared_ptr<const Sample> render_shape(const Sample& source, const ShapeReadout& shape,
                                                         const SincTable& table);

} // namespace pun::engine
