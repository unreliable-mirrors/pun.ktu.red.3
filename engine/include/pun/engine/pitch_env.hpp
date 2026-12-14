// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The pitch envelope (issue #333, ADR 0367): on every sound (sample or
// oscillator, A and B together), each note starts AMOUNT semitones away from
// its pitch and falls back to it exponentially:
//
//   offset(t) = AMOUNT x 100^(-t / DECAY)  semitones,  t = time since the note on
//
// so DECAY is the time the offset takes to fall to 1% of AMOUNT (-40 dB of
// the distance: +24 st is 0.24 st away at DECAY, and 0.0024 st at twice
// DECAY). The pitch ratio 2^(offset / 12) multiplies the voice's playback
// rate (a sample) or frequency (an oscillator and its FM operator), as VARI
// does (voice_pool.hpp). Velocity doesn't scale it. AMOUNT 0 is off: the
// voices render exactly as without it.
//
// No allocation anywhere here: the per-voice code runs on the audio thread.

#include <cmath>
#include <numbers>

namespace pun::engine {

struct PitchEnvSettings {
    static constexpr double max_semitones = 48.0;
    static constexpr double min_decay_seconds = 0.001;
    static constexpr double max_decay_seconds = 2.0;
    static constexpr double default_decay_seconds = 0.1;

    double semitones = 0.0; // AMOUNT, -48..+48; 0: off
    double decay_seconds = default_decay_seconds; // DECAY, 0.001..2

    [[nodiscard]] bool on() const noexcept { return semitones != 0.0; }
    friend bool operator==(const PitchEnvSettings&, const PitchEnvSettings&) noexcept = default;
};

// Pulls both values into range (NaN: the default).
inline void clamp_pitch_env(PitchEnvSettings& p) noexcept
{
    const PitchEnvSettings d;
    p.semitones = p.semitones == p.semitones
                      ? std::fmin(std::fmax(p.semitones, -PitchEnvSettings::max_semitones), PitchEnvSettings::max_semitones)
                      : d.semitones;
    p.decay_seconds = p.decay_seconds == p.decay_seconds
                          ? std::fmin(std::fmax(p.decay_seconds, PitchEnvSettings::min_decay_seconds),
                                      PitchEnvSettings::max_decay_seconds)
                          : d.decay_seconds;
}

// The settings as the voices run them at one sample rate.
struct PitchEnvTargets {
    double semitones = 0.0; // AMOUNT
    double falloff = 0.0;   // ln(100) / DECAY in frames: offset(t) = AMOUNT x e^(-falloff x t)

    [[nodiscard]] bool on() const noexcept { return semitones != 0.0; }
    friend bool operator==(const PitchEnvTargets&, const PitchEnvTargets&) noexcept = default;
};

[[nodiscard]] inline PitchEnvTargets pitch_env_targets(const PitchEnvSettings& s, double sample_rate) noexcept
{
    PitchEnvSettings c = s;
    clamp_pitch_env(c);
    PitchEnvTargets t;
    t.semitones = c.semitones;
    t.falloff = std::numbers::ln10 * 2.0 / (c.decay_seconds * sample_rate);
    return t;
}

// Below this share of AMOUNT the envelope is over (48 st x 1e-6: 0.005 cents).
inline constexpr double pitch_env_floor = 1e-6;

// The pitch ratio `frames` after the note on; exactly 1 once the envelope is
// over (or off).
[[nodiscard]] inline double pitch_env_ratio(const PitchEnvTargets& t, double frames) noexcept
{
    const double share = std::exp(-t.falloff * frames);
    if (!(share >= pitch_env_floor) || t.semitones == 0.0) {
        return 1.0;
    }
    return std::exp2(t.semitones * share / 12.0);
}

} // namespace pun::engine
