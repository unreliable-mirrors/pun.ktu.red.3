// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/test_tone.hpp>

#include <pun/engine/sample.hpp>

#include <cmath>
#include <cstddef>
#include <numbers>
#include <vector>

namespace pun::platform {

std::unique_ptr<engine::ProjectSnapshot> make_test_tone_snapshot()
{
    constexpr double rate = 48000.0;
    constexpr double seconds = 2.0;
    constexpr double frequency = 440.0;
    constexpr double amplitude = 0.25; // about -12 dBFS
    const auto frames = static_cast<std::size_t>(rate * seconds);

    std::vector<float> audio(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / rate;
        const double phase = 2.0 * std::numbers::pi * frequency * t;
        const double tone = std::sin(phase) + 0.3 * std::sin(2.0 * phase) + 0.15 * std::sin(3.0 * phase);
        const double fade = std::exp(-1.5 * t);
        audio[i] = static_cast<float>(amplitude * tone * fade / 1.45);
    }

    auto snapshot = std::make_unique<engine::ProjectSnapshot>();
    snapshot->zone.sample = engine::Sample::make_mono(rate, audio);
    snapshot->zone.root_key = test_tone_root_key;
    snapshot->zone.amp.attack_seconds = 0.005;
    snapshot->zone.amp.release_seconds = 0.1;
    return snapshot;
}

} // namespace pun::platform
