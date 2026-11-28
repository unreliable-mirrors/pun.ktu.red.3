// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Render time of a shaped sound (issue #11): a 30 s stereo sound at
// 48 kHz, trimmed and varispeeded through resample() (ADR 0031). Meaningful
// in release builds; recorded in ADR 0033.

#include "support/test_samples.hpp"

#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/sound_shape.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <vector>

using pun::engine::read_shape;
using pun::engine::render_shape;
using pun::engine::Sample;
using pun::engine::SincTable;
using pun::engine::SoundShape;
using pun::engine::TimeMode;

TEST_CASE("shape: render time of a 30 s stereo sound")
{
    constexpr double rate = 48000.0;
    const auto frames = static_cast<std::size_t>(30.0 * rate);
    const auto left = pun::test::sine_wave(220.0, rate, frames, 0.5);
    const auto right = pun::test::sine_wave(330.0, rate, frames, 0.5);
    const auto source = Sample::make_stereo(rate, left, right);
    const SincTable table;

    for (const double speed : {0.5, 0.75, 1.5, 2.0, 4.0}) {
        SoundShape shape;
        shape.mode = TimeMode::speed;
        shape.speed = speed;
        const auto r = read_shape(*source, shape);
        double best = 1e9;
        for (int run = 0; run < 3; ++run) {
            const auto t0 = std::chrono::steady_clock::now();
            const auto sound = render_shape(*source, r, table);
            const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            best = std::min(best, s);
            REQUIRE(sound->frames() == r.frames);
        }
        std::printf("shape render, 30 s stereo 48 kHz at %.2fx: %.1f ms (%.0fx real time)\n", speed, best * 1000.0,
                    30.0 / best);
    }
}
