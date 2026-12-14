// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Synthetic speech for SPEECH tests (issue #350): one tone per syllable, so
// the pitch heard tells which syllable is said. Each syllable is a quiet
// "consonant", a loud vowel and a quiet closing consonant, all the same tone.

#include <pun/engine/speech_sound.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

namespace pun::test {

inline constexpr double speech_rate = 24000.0;
inline constexpr std::int64_t syllable_frames = 6000; // 250 ms
inline constexpr std::int64_t vowel_from = 960;       // 40 ms into it
inline constexpr std::int64_t vowel_to = 4800;        // 200 ms; 50 ms of consonant after it
inline constexpr double vowel_level = 0.5;
inline constexpr double consonant_level = 0.1;

// The tone of syllable i: 300, 400, 500 ... Hz, from `first`.
[[nodiscard]] inline double syllable_hz(int i, double first = 300.0) noexcept { return first + 100.0 * i; }

[[nodiscard]] inline std::shared_ptr<const engine::SpeechAudio> tone_speech(int syllables, double first_hz = 300.0)
{
    std::vector<float> v;
    std::vector<engine::SpeechSyllable> marks;
    double phase = 0.0;
    for (int s = 0; s < syllables; ++s) {
        const std::int64_t at = s * syllable_frames;
        for (std::int64_t i = 0; i < syllable_frames; ++i) {
            // 10 ms from one level to the other, inside the vowel.
            const double in = static_cast<double>(std::min(i - vowel_from, vowel_to - i)) / 240.0;
            const double level = consonant_level + (vowel_level - consonant_level) * std::clamp(in, 0.0, 1.0);
            v.push_back(static_cast<float>(level * std::sin(phase)));
            phase += 2.0 * std::numbers::pi * syllable_hz(s, first_hz) / speech_rate;
        }
        engine::SpeechSyllable m;
        m.text = "s" + std::to_string(s);
        m.word = static_cast<std::uint32_t>(s / 2);
        m.start = at;
        m.end = at + syllable_frames;
        m.vowel_start = at + vowel_from;
        m.vowel_end = at + vowel_to;
        marks.push_back(m);
    }
    return engine::SpeechAudio::make(engine::Sample::make_mono(speech_rate, v), marks);
}

[[nodiscard]] inline engine::SpeechSettings speech_settings(std::string text,
                                                            engine::SpeechWords words = engine::SpeechWords::syllables)
{
    engine::SpeechSettings s;
    s.on = true;
    s.words = words;
    s.text = std::move(text);
    return s;
}

} // namespace pun::test
