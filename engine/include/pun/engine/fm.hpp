// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// FM on any sound (issue #170, ADR 0192): each zone has one FM operator, a
// sine per note (both layers, A and B, take the same one) at RATIO x the
// note's frequency, which phase-modulates the sound:
// - an oscillator's phase gets + index x sin(op) (classic 2-operator FM);
// - a sample's read position gets + index x sin(op) x (one period of the
//   note) / 2 pi, in frames of what the voice reads (the root, a pitch-cached
//   copy, or the live shifter's output), with the voice's interpolation.
//
// index = AMOUNT (0-10) x the note's FM envelope (an ADSR of its own, with
// the amp envelope's ranges and curves, run from the note on and released at
// the note off) x its VEL scale, 1 - VEL x (1 - velocity), taken at the
// note's start. FEEDBACK (0-1) feeds the operator's output back into its own
// phase, from a sine towards a saw-like tone: op = sin(2 pi phase + 1.5 x
// FEEDBACK x (the mean of its outputs two and three samples back: two
// chains that don't wait on each other)).
//
// AMOUNT 0 is FM off: the voice pool skips the operator, and its envelope
// catches up when it is next needed, so a zone at AMOUNT 0 renders exactly as
// without FM.
//
// No allocation anywhere here: the per-sample code runs on the audio thread.

#include <pun/engine/amp_envelope.hpp>

#include <cmath>
#include <cstdint>
#include <numbers>

namespace pun::engine {

struct FmSettings {
    static constexpr double min_ratio = 0.5;
    static constexpr double max_ratio = 16.0;
    static constexpr double max_fine_cents = 50.0;
    static constexpr double max_amount = 10.0;
    // The FM envelope of a new sound: A 1 ms, D 800 ms, S 0.3, R 300 ms.
    static constexpr AmpEnvelopeSettings default_envelope{0.001, 0.8, 0.3f, 0.3};

    double ratio = 1.0;      // 0.5..16: the operator's frequency / the note's (the UI steps it by 0.5)
    double fine_cents = 0.0; // -50..+50
    double amount = 0.0;     // the index, 0..10; 0: FM off
    double feedback = 0.0;   // 0..1
    AmpEnvelopeSettings envelope = default_envelope;
    float env_velocity = 0.0f; // VEL, 0-1: how much velocity scales AMOUNT

    [[nodiscard]] bool on() const noexcept { return amount > 0.0; }
    friend bool operator==(const FmSettings&, const FmSettings&) noexcept = default;
};

// Pulls every value into range (NaN: the default).
void clamp_fm(FmSettings& fm) noexcept;

// The largest feedback index (FEEDBACK 1).
inline constexpr double fm_max_feedback = 1.5;
// The highest phase step the operator runs at (frequency / sample rate).
inline constexpr double fm_max_step = 0.45;

// The settings as the voices run them at one sample rate.
struct FmTargets {
    double ratio = 1.0;    // RATIO x 2^(FINE / 1200)
    double amount = 0.0;   // 0..10
    double feedback = 0.0; // the feedback index, 0..fm_max_feedback
    AmpEnvelopeTimes envelope = AmpEnvelope::times(FmSettings::default_envelope, 48000.0);
    float env_velocity = 0.0f; // 0-1

    [[nodiscard]] bool on() const noexcept { return amount > 0.0; }
    friend bool operator==(const FmTargets&, const FmTargets&) noexcept = default;
};

[[nodiscard]] FmTargets fm_targets(const FmSettings& s, double sample_rate) noexcept;

// sin(2 pi x) for any x (|x| < 2^40), within 1e-7: an odd polynomial on a
// quarter period.
[[nodiscard]] inline double fm_sine(double x) noexcept
{
    constexpr double big = 1099511627776.0; // 2^40: the cast below is a floor for x > -big
    double r = x + 0.5 + big;
    r = static_cast<double>(static_cast<std::int64_t>(r)) - big;
    double u = x - r; // [-0.5, 0.5)
    u = u > 0.25 ? 0.5 - u : u < -0.25 ? -0.5 - u : u;
    const double t = 2.0 * std::numbers::pi * u;
    const double t2 = t * t;
    return t * (1.0 + t2 * (-1.0 / 6.0 +
                            t2 * (1.0 / 120.0 +
                                  t2 * (-1.0 / 5040.0 + t2 * (1.0 / 362880.0 + t2 * (-1.0 / 39916800.0))))));
}

} // namespace pun::engine
