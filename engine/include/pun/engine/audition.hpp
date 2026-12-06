// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The audition voice (issue #105, ADR 0130, 0133): a sound's region played
// on a loop while a SHAPE marker is held, so the trim can be heard.
//
// What it plays: the sound's own frames (the zone's source, as recorded or
// loaded; the sample itself for a zone without one), at the sound's own
// pitch and speed (rate = the sound's sample rate / the engine's), with no
// envelope, filter, tape or FX, looping [start, end). Without an X-Fade the
// wrap is not smoothed (a click at the seam is heard as it is: that is what
// trimming listens for); with one (a loop marker's audition, ADR 0133) the
// seam is read as the zone's loop reads it (loop.hpp: LoopSeam, a function
// of the read position), clamped the same way (loop_points()).
//
// A moved region (move()): a changed start jumps the read to the new start
// (you hear the cut attack); a changed end only moves the wrap, and a read
// already past the new end wraps at once (to the start).
//
// fade_out() ends it over fade_ms (linear), then it is idle. The Engine
// keeps two (engine.hpp, "Audition"): the one playing and one fading out.
//
// Audio thread; no allocation. The sound is read through a raw pointer: the
// Engine holds the snapshot it came from while the voice uses it.

#include <pun/engine/loop.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>

#include <cstdint>

namespace pun::engine {

// A region of a sound, in its own frames (source frames).
struct AuditionRegion {
    std::int64_t start = 0;  // the first frame played
    std::int64_t end = 0;    // one past the last
    double crossfade = 0.0;  // the X-Fade in frames of the sound; 0: a raw wrap
};

class AuditionVoice {
public:
    static constexpr double fade_ms = 5.0;

    // Off the audio thread (Engine::prepare): the fade's length at the
    // engine's rate. Ends any audition.
    void prepare(double engine_rate) noexcept;

    // Plays `region` of `sound` from its start (replacing what it played,
    // at once: the Engine fades the old one out in another voice).
    // `channels`: the sound's CHANNELS (issue #294), as the voices read it.
    void start(const Sample& sound, const AuditionRegion& region,
               SoundChannels channels = SoundChannels::stereo) noexcept;
    // The region moves (start: jump; end: the wrap). The X-Fade stays the
    // one start() was given. Nothing while idle or fading.
    void move(std::int64_t start, std::int64_t end) noexcept;
    // Fades out over fade_ms, then idle (a fade under way goes on).
    void fade_out() noexcept;
    // Idle at once.
    void stop_now() noexcept;

    [[nodiscard]] bool active() const noexcept { return sound_ != nullptr; }
    [[nodiscard]] bool fading() const noexcept { return fade_left_ > 0; }
    [[nodiscard]] const Sample* sound() const noexcept { return sound_; }
    [[nodiscard]] const LoopPoints& loop() const noexcept { return loop_; }
    [[nodiscard]] double position() const noexcept { return position_; }

    // Adds the next `frames` frames into left / right (mono: both). Idle:
    // nothing. Goes idle when a fade ends.
    void render_add(const SincResampler& resampler, float* left, float* right, std::uint32_t frames) noexcept;

private:
    const Sample* sound_ = nullptr;
    LoopPoints loop_;
    LoopSeam seam_;
    double crossfade_ = 0.0; // as given to start()
    SoundChannels channels_ = SoundChannels::stereo;
    double position_ = 0.0;
    double rate_ = 1.0;
    double engine_rate_ = 48000.0;
    std::uint32_t fade_frames_ = 240;
    std::uint32_t fade_left_ = 0; // > 0: fading out
};

} // namespace pun::engine
