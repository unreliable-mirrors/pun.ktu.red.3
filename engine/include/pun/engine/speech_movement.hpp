// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A sung note's pitch movement (issue #413, ADR 0433 decision 3), MODE TUNE:
// what moves the note's pitch away from the note, and the loudness with it.
// After sing-lab's variants B and C (local branch exp-sing).
//
//   VIBRATO    +/- depth cents at VIB RATE, from VIB DELAY into the note,
//              faded in over SpeechControls::vib_fade_ms (smoothstep); it
//              starts on its upswing. The loudness wobbles with it, in time:
//              +/- 6 % at 35 cents (about +/- 0.5 dB), in proportion.
//   DRIFT      a slow wander, two sines of about 0.37 and 0.83 Hz, 0.6 and
//              0.4 of the amount: never past +/- DRIFT cents. Their
//              frequencies (+/- 20 %) and phases come from the voice's seed,
//              so a render is the same every time.
//   SCOOP      the note starts at `from` semitones off (the previous note's
//              pitch on the track; with none before, 60 cents below, as
//              sing-lab's phrase starts) and slides onto itself over SCOOP
//              ms (smoothstep), counted from the note on. A legato note's
//              GLIDE slides instead.
//
// Live: VIBRATO's depth and DRIFT's amount follow a change over ~30 ms (a
// one-pole), VIB RATE moves the phase's speed, VIB DELAY and SCOOP the time.
// All amounts 0: an offset of exactly 0 and a gain of exactly 1 (the sound of
// before, to the bit). No allocation, no locks: the audio thread's.

#include <pun/engine/speech_sound.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace pun::engine {

class SpeechMovement {
public:
    static constexpr double smooth_seconds = 0.030;
    static constexpr double wobble_at_35_cents = 0.06;
    static constexpr double first_scoop = -0.6; // semitones: SCOOP's start with no note before

    // At the note's start. `seed`: the voice's own; `from`: where SCOOP
    // starts, in semitones from the note (0: no slide).
    void start(std::uint64_t seed, double from, const SpeechControls& c) noexcept
    {
        *this = SpeechMovement{};
        depth_ = c.vibrato;
        drift_ = c.drift;
        from_ = std::isfinite(from) ? std::clamp(from, -48.0, 48.0) : 0.0;
        for (int i = 0; i < 2; ++i) {
            seed = mix(seed);
            const double jitter = 0.8 + 0.4 * unit(seed);
            seed = mix(seed);
            drift_hz_[i] = (i == 0 ? 0.37 : 0.83) * jitter;
            drift_phase_[i] = unit(seed);
        }
    }

    // The offset in semitones from the note at `played` frames into it, for
    // the next `frames` frames; gain() its loudness. `rate`: the engine's.
    double next(const SpeechControls& c, std::int64_t played, std::uint32_t frames, double rate) noexcept
    {
        const double t = static_cast<double>(played) / rate;
        const double dt = static_cast<double>(frames) / rate;
        const double k = 1.0 - std::exp(-dt / smooth_seconds);
        depth_ = follow(depth_, c.vibrato, k);
        drift_ = follow(drift_, c.drift, k);
        gain_ = 1.0f;
        double cents = 0.0;
        if (depth_ > 0.0) {
            const double delay = c.vib_delay_ms * 0.001;
            if (t >= delay) {
                double u = std::min((t - delay) / (SpeechControls::vib_fade_ms * 0.001), 1.0);
                u = u * u * (3.0 - 2.0 * u);
                const double depth = depth_ * u;
                const double s = std::sin(2.0 * std::numbers::pi * phase_);
                cents += depth * s;
                gain_ = static_cast<float>(1.0 + wobble_at_35_cents * (depth / 35.0) * s);
                phase_ += c.vib_rate * dt;
                phase_ -= std::floor(phase_);
            }
        }
        if (drift_ > 0.0) {
            const auto wave = [&](int i) noexcept {
                return std::sin(2.0 * std::numbers::pi * (drift_hz_[i] * t + drift_phase_[i]));
            };
            cents += drift_ * (0.6 * wave(0) + 0.4 * wave(1));
        }
        double semitones = cents / 100.0;
        if (from_ != 0.0 && c.scoop_ms > 0.0) {
            const double u = t / (c.scoop_ms * 0.001);
            if (u < 1.0) {
                semitones += from_ * (1.0 - u * u * (3.0 - 2.0 * u));
            }
        }
        return semitones;
    }
    [[nodiscard]] float gain() const noexcept { return gain_; }

private:
    static double follow(double now, double to, double k) noexcept
    {
        const double next = now + (to - now) * k;
        return std::abs(to - next) < 1.0e-4 ? to : next;
    }
    static std::uint64_t mix(std::uint64_t h) noexcept // splitmix64
    {
        h += 0x9E3779B97F4A7C15ull;
        h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ull;
        h = (h ^ (h >> 27)) * 0x94D049BB133111EBull;
        return h ^ (h >> 31);
    }
    static double unit(std::uint64_t h) noexcept { return static_cast<double>(h >> 11) * 0x1.0p-53; }

    double depth_ = 0.0; // VIBRATO, followed
    double drift_ = 0.0; // DRIFT, followed
    double phase_ = 0.0; // the vibrato's, in cycles
    double drift_hz_[2] = {0.37, 0.83};
    double drift_phase_[2] = {0.0, 0.0};
    double from_ = 0.0;
    float gain_ = 1.0f;
};

} // namespace pun::engine
