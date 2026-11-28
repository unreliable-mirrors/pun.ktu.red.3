// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Trim snap (ADR 0025, issue #21): ZERO-X for loaded files, BAR for takes.

#include <pun/engine/sample.hpp>
#include <pun/engine/trim_snap.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

using pun::engine::nearest_zero_crossing;
using pun::engine::Sample;
using pun::engine::snap_trim_point;
using pun::engine::TrimSnap;

namespace {

constexpr double rate = 48000.0;

// 100 Hz, phase offset so no frame is exactly zero: a rising crossing
// every 480 frames, a falling one halfway between.
std::vector<float> sine(std::int64_t frames, double offset = 0.0)
{
    std::vector<float> a(static_cast<std::size_t>(frames));
    for (std::size_t i = 0; i < a.size(); ++i) {
        a[i] = static_cast<float>(offset + 0.5 * std::sin(2.0 * 3.14159265358979 * 100.0 * (static_cast<double>(i) + 0.5) / rate));
    }
    return a;
}

} // namespace

TEST_CASE("zero-x snap lands on the nearest zero crossing; the ends count", "[snap]")
{
    const auto sound = Sample::make_mono(rate, sine(48000));
    // Crossings: between frame 480k-1 and 480k (rising) and 240 + 480k (falling).
    CHECK(nearest_zero_crossing(*sound, 0) == 0);
    CHECK(nearest_zero_crossing(*sound, 100) == 0);
    CHECK(nearest_zero_crossing(*sound, 130) == 240);
    CHECK(nearest_zero_crossing(*sound, 1000) == 960);
    CHECK(nearest_zero_crossing(*sound, 1100) == 1200);
    CHECK(nearest_zero_crossing(*sound, 48000) == 48000);
    CHECK(nearest_zero_crossing(*sound, 47990) == 48000);
    CHECK(nearest_zero_crossing(*sound, 99999) == 48000); // clamped

    CHECK(snap_trim_point(*sound, 1000, TrimSnap::zero_x) == 960);
    CHECK(snap_trim_point(*sound, 1000, TrimSnap::free) == 1000);
    CHECK(snap_trim_point(*sound, -5, TrimSnap::free) == 0);

    // The snapped frame starts the new half-period: the frame before has the other sign.
    const std::int64_t s = snap_trim_point(*sound, 12345, TrimSnap::zero_x);
    REQUIRE(s > 0);
    CHECK((sound->channel(0)[s - 1] < 0.0f) != (sound->channel(0)[s] < 0.0f));
}

TEST_CASE("zero-x snap on stereo uses the mid; no crossing in reach keeps the frame", "[snap]")
{
    auto left = sine(48000);
    auto right = sine(48000);
    for (auto& v : right) {
        v = -v * 0.5f; // the mid is still the left's shape, at half
    }
    const auto stereo = Sample::make_stereo(rate, left, right);
    CHECK(nearest_zero_crossing(*stereo, 1000) == 960);

    // Opposite channels cancel: the mid is zero everywhere, every frame is a crossing.
    for (std::size_t i = 0; i < right.size(); ++i) {
        right[i] = -left[i];
    }
    const auto silent_mid = Sample::make_stereo(rate, left, right);
    CHECK(nearest_zero_crossing(*silent_mid, 1000) == 1000);

    // DC: never crosses; the frame stays as given (only the ends count).
    const auto dc = Sample::make_mono(rate, sine(48000, 1.0));
    CHECK(nearest_zero_crossing(*dc, 10000) == -1);
    CHECK(snap_trim_point(*dc, 10000, TrimSnap::zero_x) == 10000);
    CHECK(snap_trim_point(*dc, 500, TrimSnap::zero_x) == 0); // the start is in reach
}

TEST_CASE("1/16 snap lands on the nearest 1/16 note at the shape's tempo (ADR 0126)", "[snap]")
{
    const auto sound = Sample::make_mono(rate, sine(48000 * 9));
    // 120 BPM: a beat is 0.5 s = 24000 frames, a 1/16 6000 frames, from frame 0.
    CHECK(snap_trim_point(*sound, 2900, TrimSnap::sixteenth, 120.0, 4) == 0);
    CHECK(snap_trim_point(*sound, 3100, TrimSnap::sixteenth, 120.0, 4) == 6000);
    CHECK(snap_trim_point(*sound, 50000, TrimSnap::sixteenth, 120.0, 4) == 48000);
    CHECK(snap_trim_point(*sound, 96000 + 8900, TrimSnap::sixteenth, 120.0, 4) == 96000 + 6000);
    CHECK(snap_trim_point(*sound, 96000 + 9100, TrimSnap::sixteenth, 120.0, 4) == 96000 + 12000);
    // The grid does not depend on the bar: 3/4 lands on the same 1/16s.
    CHECK(snap_trim_point(*sound, 50000, TrimSnap::sixteenth, 120.0, 3) == 48000);
    // 90 BPM: a 1/16 is 8000 frames.
    CHECK(snap_trim_point(*sound, 13000, TrimSnap::sixteenth, 90.0, 4) == 16000);
    CHECK(snap_trim_point(*sound, 48000 * 9, TrimSnap::sixteenth, 120.0, 4) == 48000 * 9); // clamped to the end
    CHECK(snap_trim_point(*sound, 50000, TrimSnap::sixteenth, 0.0, 4) == 50000);           // no tempo: as given
    CHECK(snap_trim_point(*sound, 50000, TrimSnap::sixteenth, 120.0, 0) == 50000);         // no bar: as given
    CHECK(std::string(pun::engine::trim_snap_name(TrimSnap::sixteenth)) == "1/16");
    CHECK(std::string(pun::engine::trim_snap_name(TrimSnap::zero_x)) == "ZERO-X");
    CHECK(std::string(pun::engine::trim_snap_name(TrimSnap::free)) == "FREE");
}
