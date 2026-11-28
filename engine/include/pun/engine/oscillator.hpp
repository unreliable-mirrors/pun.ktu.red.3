// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Oscillator sounds (issue #168, ADR 0191): a sound (A or B) can be an
// oscillator instead of a sample.
//
// Waves: SINE, TRIANGLE, SAW, SQUARE and NOISE.
// - SAW and SQUARE are band-limited: each step of the naive wave gets a
//   band-limited step's residual added around it (a BLEP: the integral of a
//   Kaiser-windowed sinc, 16 samples long, cut off at 0.40 x the sample
//   rate, from a table built once at start-up). The 2-point polyBLEP ADR
//   0191 named measured only -27 dB of aliasing at a 4 kHz fundamental;
//   this one keeps it below -90 dB (ADR 0196). The output is 8 samples
//   behind the wave's phase; a note's start runs the oscillator ahead by
//   that much, so it is heard from its start phase at once.
// - TRIANGLE is the band-limited square integrated (trapezoid rule) by a
//   leaky integrator (the leak scales with the frequency, so the shape is
//   the same at every pitch and DC from a pitch change dies out in ~50
//   cycles), started on the triangle's value, so it has no DC.
// - NOISE is white (uniform), from a xorshift seeded per voice.
//
// Pitch: the note plays at its own pitch in equal temperament with A4 (MIDI
// 69) = 440 Hz, the tuning key detection uses (pitch_detect.hpp), so an
// oscillator and a sample at the same key are in tune: C3 (MIDI 60, the
// project's note names, ADR 0109) is 261.63 Hz. OCT (-3..+3) and fine tune
// (cents, -100..+100) shift it.
//
// Level: every wave has the same RMS as SINE at -6 dBFS peak (0.5 / sqrt 2),
// so switching waves doesn't jump in level.
//
// Phase: each note starts at phase 0; FREE starts it where an oscillator
// at the note's pitch that had run since engine time 0 would be
// (frequency x time), so a repeated note carries the wave on and the start
// does not depend on how a render is split.
//
// No allocation anywhere here: the per-sample code runs on the audio thread.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>

namespace pun::engine {

enum class OscWave : std::uint8_t {
    none, // not an oscillator: the sound is a sample (or empty)
    sine,
    triangle,
    saw,
    square,
    noise,
};
inline constexpr std::size_t osc_wave_count = 6; // none included

struct OscSettings {
    static constexpr int min_oct = -3;
    static constexpr int max_oct = 3;
    static constexpr double max_cents = 100.0;

    OscWave wave = OscWave::none;
    int oct = 0;        // -3..+3
    double cents = 0.0; // -100..+100
    bool free = false;  // FREE: the phase runs on between notes

    [[nodiscard]] bool on() const noexcept { return wave != OscWave::none; }
    friend bool operator==(const OscSettings&, const OscSettings&) noexcept = default;
};

// Pulls every value into range (an unknown wave is none; NaN cents are 0).
void clamp_osc(OscSettings& osc) noexcept;

// The pitch offset OCT and cents give, in semitones.
[[nodiscard]] inline double osc_semitones(const OscSettings& osc) noexcept
{
    return 12.0 * static_cast<double>(osc.oct) + osc.cents / 100.0;
}

// The tuning (see the top of this file).
inline constexpr double osc_reference_hz = 440.0;
inline constexpr double osc_reference_note = 69.0;

// The frequency of a (fractional) MIDI note.
[[nodiscard]] inline double osc_frequency(double note) noexcept
{
    return osc_reference_hz * std::exp2((note - osc_reference_note) / 12.0);
}

// The RMS every wave is matched to: SINE at -6 dBFS peak.
inline constexpr double osc_sine_peak = 0.5;
inline constexpr double osc_rms = osc_sine_peak / std::numbers::sqrt2;

// The gain that brings a wave's raw (-1..1) signal to osc_rms: SINE 0.5;
// SAW, TRIANGLE and NOISE (uniform) have RMS 1/sqrt 3; SQUARE 1.
[[nodiscard]] constexpr float osc_gain(OscWave wave) noexcept
{
    switch (wave) {
    case OscWave::sine: return static_cast<float>(osc_sine_peak);
    case OscWave::triangle:
    case OscWave::saw:
    case OscWave::noise: return static_cast<float>(osc_rms * std::numbers::sqrt3);
    case OscWave::square: return static_cast<float>(osc_rms);
    case OscWave::none: return 0.0f;
    }
    return 0.0f;
}

// The highest phase step an oscillator runs at (frequency / sample rate): a
// note above it plays at it (one step per sample at most).
inline constexpr double osc_max_step = 0.45;

// The band-limited step (see the top of this file): its half-length in
// samples (the output's delay), and its table's resolution per sample.
inline constexpr int osc_blep_half = 8;
inline constexpr int osc_blep_resolution = 128;
inline constexpr std::size_t osc_blep_table_size = 2 * osc_blep_half * osc_blep_resolution + 2;
// The band-limited unit step at t = -half + i / resolution samples from the
// step (0 to 1), i < osc_blep_table_size; immutable, built before main().
[[nodiscard]] const float* osc_blep_table() noexcept;

// The band-limited step minus the ideal one, `t` samples from the step
// (-half <= t < half); `after`: t >= 0.
[[nodiscard]] inline float osc_blep_residual(const float* table, double t, bool after) noexcept
{
    const double x = (t + static_cast<double>(osc_blep_half)) * static_cast<double>(osc_blep_resolution);
    const auto i = static_cast<std::size_t>(x);
    const auto f = static_cast<float>(x - static_cast<double>(i));
    const float v = table[i] + (table[i + 1] - table[i]) * f;
    return after ? v - 1.0f : v;
}

// One oscillator's running state (a voice's layer).
struct OscState {
    static constexpr std::uint32_t ring_size = 2 * osc_blep_half; // a power of two
    static constexpr std::uint32_t ring_mask = ring_size - 1;

    double phase = 0.0;      // 0..1, of the sample being made (SAW / SQUARE / TRIANGLE: osc_blep_half ahead of the output)
    double tri = 0.0;        // TRIANGLE: the integrator
    float last_square = 0.0f; // TRIANGLE: the band-limited square's last output
    std::uint32_t pos = 0;   // the ring slot of the sample being made
    std::uint64_t noise = 1; // NOISE: xorshift64 (never 0)
    float ring[ring_size] = {}; // samples made, not output yet, with the steps' residuals
    // TRIANGLE under FM (issue #182): each sample's phase move, by its ring
    // slot, so the integrator takes the move of the square sample it is
    // output with (osc_blep_half behind), not the one being made.
    double moves[ring_size] = {};

    // Starts `wave` at `phase` (0..1, heard at the first output) with step
    // dt. `seed`: NOISE's sequence (0 is replaced).
    void start(OscWave wave, double start_phase, std::uint64_t seed, double dt) noexcept
    {
        noise = seed != 0 ? seed : 0x9E3779B97F4A7C15ull;
        tri = 0.0;
        last_square = 0.0f;
        pos = 0;
        for (float& r : ring) {
            r = 0.0f;
        }
        for (double& m : moves) {
            m = dt > 0.0 ? dt : 0.0;
        }
        const double p = start_phase - std::floor(start_phase);
        if (wave != OscWave::saw && wave != OscWave::square && wave != OscWave::triangle) {
            phase = p;
            return;
        }
        // Run ahead: the first output is the sample at `p` (made at the 10th
        // of 17 steps), and the sample before it, with every residual that
        // reaches them in place (a step before the first sample made reaches
        // 8 samples on at most).
        const double dt_ = dt > 0.0 ? dt : 0.0;
        phase = p - static_cast<double>(osc_blep_half + 2) * dt_;
        phase -= std::floor(phase);
        const float* table = osc_blep_table();
        float out = 0.0f;
        for (int i = 0; i < 2 * osc_blep_half + 1; ++i) {
            out = wave == OscWave::saw ? saw(table, dt_) : square(table, dt_);
        }
        // TRIANGLE: integrated from the sample before the first (at p - dt).
        last_square = out;
        double before = p - dt_;
        before -= std::floor(before);
        tri = before < 0.5 ? -1.0 + 4.0 * before : 3.0 - 4.0 * before;
    }

    // The phase heard now (the next output's).
    [[nodiscard]] double heard_phase(OscWave wave, double dt) const noexcept
    {
        if (wave != OscWave::saw && wave != OscWave::square && wave != OscWave::triangle) {
            return phase;
        }
        // The next output is the sample made osc_blep_half steps before the next one.
        const double p = phase - static_cast<double>(osc_blep_half - 1) * dt;
        return p - std::floor(p);
    }

    // Adds a step of `height` that happened `d` samples (0..1) before the
    // sample being made.
    void step(const float* table, float height, double d) noexcept
    {
        for (int j = -osc_blep_half; j < osc_blep_half; ++j) {
            ring[(pos + static_cast<std::uint32_t>(j)) & ring_mask] +=
                height * osc_blep_residual(table, static_cast<double>(j) + d, j >= 0);
        }
    }

    // Makes the next sample `naive` and returns the one osc_blep_half before it.
    [[nodiscard]] float emit(float naive) noexcept
    {
        ring[pos] += naive;
        const std::uint32_t out = (pos + osc_blep_half) & ring_mask;
        const float v = ring[out];
        ring[out] = 0.0f;
        pos = (pos + 1) & ring_mask;
        return v;
    }

    [[nodiscard]] float saw(const float* table, double dt) noexcept
    {
        phase += dt;
        if (phase >= 1.0) {
            phase -= 1.0;
            step(table, -2.0f, phase / dt);
        }
        return emit(static_cast<float>(2.0 * phase - 1.0));
    }

    [[nodiscard]] float square(const float* table, double dt) noexcept
    {
        const double before = phase;
        phase += dt;
        if (phase >= 1.0) {
            phase -= 1.0;
            step(table, 2.0f, phase / dt);
        } else if (before < 0.5 && phase >= 0.5) {
            step(table, -2.0f, (phase - 0.5) / dt);
        }
        return emit(phase < 0.5 ? 1.0f : -1.0f);
    }

    // FM (issue #170): the phase moves by `move` (any sign or size; its
    // band-limited steps at every edge it crosses, at most max_pm_steps per
    // sample, the nearest).
    static constexpr int max_pm_steps = 4;
    [[nodiscard]] float saw_pm(const float* table, double move) noexcept
    {
        const double before = phase;
        double after = before + move;
        if (after >= 1.0 || after < 0.0) {
            const double fl = std::floor(after);
            if (move > 0.0) { // up through 1, 2, ... fl: each drops by 2
                for (double k = std::max(1.0, fl - (max_pm_steps - 1)); k <= fl; k += 1.0) {
                    step(table, -2.0f, (after - k) / move);
                }
            } else { // down through 0, -1, ... fl + 1: each rises by 2
                for (double k = std::min(0.0, fl + max_pm_steps); k >= fl + 1.0; k -= 1.0) {
                    step(table, 2.0f, (after - k) / move);
                }
            }
            after -= fl;
        }
        phase = after;
        return emit(static_cast<float>(2.0 * phase - 1.0));
    }

    [[nodiscard]] float square_pm(const float* table, double move) noexcept
    {
        // Edges at every half cycle: K / 2, rising (to +1) at even K, falling at odd.
        const double before = phase;
        double after = before + move;
        const double ub = std::floor(2.0 * before);
        const double ua = std::floor(2.0 * after);
        if (ua != ub) {
            if (move > 0.0) {
                for (double k = std::max(ub + 1.0, ua - (max_pm_steps - 1)); k <= ua; k += 1.0) {
                    const bool rising = std::fmod(k, 2.0) == 0.0;
                    step(table, rising ? 2.0f : -2.0f, (after - 0.5 * k) / move);
                }
            } else {
                for (double k = std::min(ub, ua + max_pm_steps); k >= ua + 1.0; k -= 1.0) {
                    const bool rising = std::fmod(k, 2.0) == 0.0; // crossed downwards: the reverse
                    step(table, rising ? -2.0f : 2.0f, (after - 0.5 * k) / move);
                }
            }
        }
        after -= std::floor(after);
        phase = after;
        return emit(phase < 0.5 ? 1.0f : -1.0f);
    }

    // The next raw sample of `W` at step dt, its phase first moved by `d`
    // cycles (FM, issue #170). NOISE ignores it.
    template <OscWave W>
    [[nodiscard]] float next_pm(const float* table, double dt, double d) noexcept
    {
        if constexpr (W == OscWave::sine) {
            double p = phase + d;
            p -= std::floor(p);
            const auto out = static_cast<float>(std::sin(2.0 * std::numbers::pi * p));
            p += dt;
            phase = p >= 1.0 ? p - 1.0 : p;
            return out;
        } else if constexpr (W == OscWave::saw) {
            return saw_pm(table, dt + d);
        } else if constexpr (W == OscWave::square) {
            return square_pm(table, dt + d);
        } else if constexpr (W == OscWave::triangle) {
            // The square sample output now was made osc_blep_half samples
            // ago: it is integrated over that sample's move (issue #182:
            // with this sample's, the moves and the delayed square drifted
            // apart under FM and the triangle grew far past its level).
            const double move = dt + d;
            const std::uint32_t made = pos;
            moves[made] = move;
            const float s = square_pm(table, move);
            const double heard = moves[(made + osc_blep_half) & ring_mask];
            tri = tri * (1.0 - 0.02 * std::fabs(heard)) +
                  2.0 * heard * (static_cast<double>(s) + static_cast<double>(last_square));
            last_square = s;
            return static_cast<float>(tri);
        } else {
            return next<W>(table, dt);
        }
    }

    // The next raw sample (-1..1) of `W` at step dt. `table`: osc_blep_table().
    template <OscWave W>
    [[nodiscard]] float next(const float* table, double dt) noexcept
    {
        if constexpr (W == OscWave::sine) {
            const auto out = static_cast<float>(std::sin(2.0 * std::numbers::pi * phase));
            phase += dt;
            phase -= phase >= 1.0 ? 1.0 : 0.0;
            return out;
        } else if constexpr (W == OscWave::saw) {
            return saw(table, dt);
        } else if constexpr (W == OscWave::square) {
            return square(table, dt);
        } else if constexpr (W == OscWave::triangle) {
            // A half period of the +-1 square, integrated at 4 dt per
            // sample, rises by 2: a +-1 triangle. The leak (2% of dt per
            // sample) keeps it centred.
            moves[pos] = dt; // for FM's integrator (next_pm), should it start
            const float s = square(table, dt);
            tri = tri * (1.0 - 0.02 * dt) + 2.0 * dt * (static_cast<double>(s) + static_cast<double>(last_square));
            last_square = s;
            return static_cast<float>(tri);
        } else if constexpr (W == OscWave::noise) {
            noise ^= noise << 13;
            noise ^= noise >> 7;
            noise ^= noise << 17;
            // The top 24 bits as -1..1.
            return static_cast<float>(static_cast<double>(noise >> 40) * (2.0 / 16777216.0) - 1.0);
        } else {
            return 0.0f;
        }
    }
};

// A voice's NOISE seed: a hash of where and when the note starts (the
// track, the layer, the note and the engine time of its note on), so the
// same set rendered from a fresh engine gives the same noise (ADR 0182).
[[nodiscard]] inline std::uint64_t osc_seed(std::size_t zone, std::size_t layer, std::uint8_t note,
                                            std::int64_t time) noexcept
{
    std::uint64_t h = 0x243F6A8885A308D3ull ^ (static_cast<std::uint64_t>(zone) << 48) ^
                      (static_cast<std::uint64_t>(layer) << 40) ^ (static_cast<std::uint64_t>(note) << 32);
    h ^= static_cast<std::uint64_t>(time) + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    // splitmix64's finaliser.
    h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ull;
    h = (h ^ (h >> 27)) * 0x94D049BB133111EBull;
    return h ^ (h >> 31);
}

} // namespace pun::engine
