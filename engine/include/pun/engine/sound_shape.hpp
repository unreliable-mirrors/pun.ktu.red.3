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

#include <cstdint>
#include <memory>

namespace pun::engine {

enum class TimeMode : std::uint8_t {
    speed,
    bars,
    seconds,
};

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

    friend bool operator==(const SoundShape&, const SoundShape&) = default;
};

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

    // True if both describe the same rendered audio (trim, speed, stretch).
    [[nodiscard]] bool same_render(const ShapeReadout& other) const noexcept
    {
        return start == other.start && end == other.end && speed == other.speed && stretch == other.stretch;
    }

    // The same setting played tape-style (varispeed): what a stretched
    // sound plays until its stretched copy is ready. Itself if not stretched.
    [[nodiscard]] ShapeReadout tape() const noexcept;
};

// Any thread. Resolves `shape` against `source`. A non-positive or
// non-finite speed or duration resolves to speed 1; a speed within 1e-9 of
// 1 is 1 exactly (a duration matching the trimmed length plays it as is).
[[nodiscard]] ShapeReadout read_shape(const Sample& source, const SoundShape& shape) noexcept;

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
