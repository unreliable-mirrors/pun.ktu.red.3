// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Live material for key detection tests (issue #161): a note as a mic or an
// instrument input hears it, not a clean synthetic tone. Room noise (white
// plus a low rumble) runs through the whole take; the note starts after a
// pause, with a slow or fast attack, vibrato, slightly stretched harmonics
// (a string's inharmonicity), an exponential decay into the noise and a low
// level. Deterministic (a fixed noise seed). Test code only.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

namespace pun::test {

struct LiveNote {
    double note = 57.0;          // MIDI note (69 = 440 Hz)
    double seconds = 2.0;        // the whole take
    double start_seconds = 0.2;  // the pause before the note
    double attack_seconds = 0.01;
    double decay_seconds = 0.0;  // e-folding time; 0: held to the end
    double vibrato_cents = 0.0;  // depth, at 5.5 Hz
    double peak = 0.1;           // the note's level (0.1: -20 dBFS)
    double noise_dbfs = -50.0;   // room noise RMS
    double inharmonicity = 0.0;  // harmonic k at k * f * sqrt(1 + B k^2)
    std::uint32_t seed = 161;
};

[[nodiscard]] inline std::vector<float> live_note(double rate, const LiveNote& n)
{
    const auto frames = static_cast<std::size_t>(n.seconds * rate);
    const auto start = static_cast<std::size_t>(n.start_seconds * rate);
    const double hz = 440.0 * std::exp2((n.note - 69.0) / 12.0);
    std::vector<double> note(frames, 0.0);
    double phase[9] = {};
    double peak = 0.0;
    for (std::size_t i = start; i < frames; ++i) {
        const double t = static_cast<double>(i - start) / rate;
        const double vib = std::exp2(n.vibrato_cents / 1200.0 * std::sin(2.0 * std::numbers::pi * 5.5 * t));
        double env = n.attack_seconds > 0.0 ? std::min(1.0, t / n.attack_seconds) : 1.0;
        if (n.decay_seconds > 0.0) {
            env *= std::exp(-t / n.decay_seconds);
        }
        double v = 0.0;
        for (int k = 1; k <= 8; ++k) {
            const double f = k * hz * std::sqrt(1.0 + n.inharmonicity * k * k) * vib;
            if (f >= 0.45 * rate) {
                break;
            }
            phase[k] += 2.0 * std::numbers::pi * f / rate;
            v += std::sin(phase[k] + 0.4 * k) / k;
        }
        note[i] = env * v;
        peak = std::max(peak, std::abs(note[i]));
    }
    // Room noise: white plus a rumble (white through a one-pole low-pass),
    // scaled together to noise_dbfs RMS.
    std::vector<double> noise(frames);
    std::uint32_t x = n.seed;
    double low = 0.0;
    double energy = 0.0;
    for (std::size_t i = 0; i < frames; ++i) {
        x = x * 1664525u + 1013904223u;
        const double w = static_cast<double>(x >> 8) / 8388608.0 - 1.0;
        low += 0.02 * (w - low);
        noise[i] = w + 6.0 * low;
        energy += noise[i] * noise[i];
    }
    const double noise_gain =
        frames > 0 && energy > 0.0 ? std::pow(10.0, n.noise_dbfs / 20.0) / std::sqrt(energy / static_cast<double>(frames)) : 0.0;
    std::vector<float> out(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        const double v = (peak > 0.0 ? n.peak * note[i] / peak : 0.0) + noise_gain * noise[i];
        out[i] = static_cast<float>(v);
    }
    return out;
}

} // namespace pun::test
