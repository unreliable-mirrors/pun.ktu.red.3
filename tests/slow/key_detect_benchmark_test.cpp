// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Analysis time of key detection (issue #12): a 30 s stereo sound at
// 48 kHz. Meaningful in release builds; recorded in ADR 0034.

#include "support/test_samples.hpp"

#include <pun/engine/pitch_detect.hpp>
#include <pun/engine/sample.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <numbers>
#include <vector>

using pun::engine::detect_pitch;
using pun::engine::PitchDetection;
using pun::engine::Sample;

TEST_CASE("key: analysis time of a 30 s stereo sound")
{
    constexpr double rate = 48000.0;
    const auto frames = static_cast<std::size_t>(30.0 * rate);
    // A harmonic tone at A2 (110 Hz, note 45), slightly different per channel.
    std::vector<float> left(frames);
    std::vector<float> right(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / rate;
        double l = 0.0;
        double r = 0.0;
        for (int k = 1; k <= 10; ++k) {
            l += std::sin(2.0 * std::numbers::pi * 110.0 * k * t) / k;
            r += std::sin(2.0 * std::numbers::pi * 110.0 * k * t + 0.5 * k) / k;
        }
        left[i] = static_cast<float>(0.3 * l);
        right[i] = static_cast<float>(0.3 * r);
    }
    const auto sound = Sample::make_stereo(rate, left, right);

    double best = 1e9;
    PitchDetection d;
    for (int run = 0; run < 3; ++run) {
        const auto t0 = std::chrono::steady_clock::now();
        d = detect_pitch(*sound);
        best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }
    std::printf("key analysis, 30 s stereo 48 kHz: %.1f ms (best of 3; %u frames), note %d %+.2f cents\n",
                best * 1000.0, d.frames, d.note, d.cents);
    CHECK(d.known);
    CHECK(d.note == 45);
#ifdef NDEBUG
    CHECK(best < 0.1); // the stated bound (release)
#endif
}
