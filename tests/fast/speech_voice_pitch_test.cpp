// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// A voice's speaking pitch (issue #407, ADR 0433 decision 16): the median F0
// of a test text, measured on a known tone; and the CLASSIC voices' table
// measured again, so it fails (with the new values) when eSpeak NG's voices
// change and the table needs them.

#include <pun/speech/speech.hpp>
#include <pun/speech/voice_pitch.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <numbers>
#include <vector>

namespace sp = pun::speech;

TEST_CASE("speech voice pitch: the median F0 of a buzz is its pitch; silence has none", "[speech][pitch]")
{
    constexpr double rate = 22050.0;
    std::vector<float> audio(static_cast<std::size_t>(rate)); // a second
    for (std::size_t i = 0; i < audio.size(); ++i) {
        const double t = static_cast<double>(i) / rate;
        // 150 Hz for 0.6 s, then 220 Hz: the median is the longer one's.
        const double hz = t < 0.6 ? 150.0 : 220.0;
        double s = 0.0;
        for (int h = 1; h <= 6; ++h) {
            s += std::sin(2.0 * std::numbers::pi * hz * h * t) / h;
        }
        audio[i] = static_cast<float>(0.3 * s);
    }
    CHECK(sp::median_pitch(audio.data(), audio.size(), rate) == Catch::Approx(150.0).epsilon(0.03));
    const std::vector<float> silence(audio.size(), 0.0f);
    CHECK(sp::median_pitch(silence.data(), silence.size(), rate) == 0.0);
    CHECK(sp::median_pitch(nullptr, 0, rate) == 0.0);
}

TEST_CASE("speech voice pitch: English voices read the Rainbow Passage, the others count", "[speech][pitch]")
{
    CHECK(sp::pitch_test_text("en-us").starts_with("When the sunlight"));
    CHECK(sp::pitch_test_text("en").starts_with("When the sunlight"));
    CHECK(sp::pitch_test_text("EN-GB").starts_with("When the sunlight"));
    CHECK(sp::pitch_test_text("de").starts_with("1, 2, 3"));
    CHECK(sp::pitch_test_text("eu").starts_with("1, 2, 3")); // Basque, not English
    CHECK(sp::pitch_test_text("").starts_with("1, 2, 3"));
}

TEST_CASE("speech voice pitch: the CLASSIC voices' table is what they measure", "[speech][pitch]")
{
    for (const sp::Voice& v : sp::voices()) {
        const double measured = sp::speaking_pitch(v.id, "en-us");
        INFO(v.id << ": table " << v.pitch << " Hz, measured " << measured << " Hz");
        if (v.kind == sp::VoiceKind::whisper) {
            CHECK(measured == 0.0);
            CHECK(v.pitch == 0.0);
        } else {
            CHECK(measured > 0.0);
            CHECK(v.pitch == Catch::Approx(measured).epsilon(0.02));
        }
    }
}

TEST_CASE("speech voice pitch: a voice that isn't here has none", "[speech][pitch]")
{
    CHECK(sp::speaking_pitch("classic/nobody", "en-us") == 0.0);
}
