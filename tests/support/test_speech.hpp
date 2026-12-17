// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Synthetic speech for SPEECH tests (issue #350): one tone per syllable, so
// the pitch heard tells which syllable is said. Each syllable is a quiet
// "consonant", a loud vowel and a quiet closing consonant, all the same tone.
// The tones are marked as having no pitch, so TUNE says them as they are,
// whatever the note. sung_speech() has one, for TUNE (issue #351).

#include <pun/engine/speech_sound.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <string>
#include <span>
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
    return engine::SpeechAudio::make(engine::Sample::make_mono(speech_rate, v), marks, engine::SpeechAudio::Pitch::none);
}

// A voice's formants, in Hz: an "a" and an "i".
struct Formants {
    double hz[3];
};
inline constexpr Formants vowel_a{{750.0, 1250.0, 2600.0}};
inline constexpr Formants vowel_i{{300.0, 2250.0, 2950.0}};

// A synthetic voice: syllables of 600 ms, a hiss (100 ms), a vowel (420 ms:
// pulses at the voice's pitch through three resonators) and a closing hiss
// (50 ms), 15 ms of silence round the vowel. The pitch falls from `high` to
// `low` semitones off `hz` along each vowel, exactly: a ramp of the pitch.
// The last `whispered` vowels are said without voice (issue #432).
inline constexpr std::int64_t sung_frames = 14400; // at speech_rate
inline constexpr std::int64_t sung_vowel_from = 2760;
inline constexpr std::int64_t sung_vowel_to = 12840;
[[nodiscard]] inline std::shared_ptr<const engine::SpeechAudio> sung_speech(double hz, double high = 0.0, double low = 0.0,
                                                                            std::span<const Formants> vowels = {&vowel_a, 1},
                                                                            std::size_t whispered = 0)
{
    std::vector<float> v;
    std::vector<engine::SpeechSyllable> marks;
    std::uint32_t seed = 1;
    const auto noise = [&seed] {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<double>(seed >> 8) / 8388608.0 - 1.0;
    };
    for (std::size_t s = 0; s < vowels.size(); ++s) {
        const auto at = static_cast<std::int64_t>(v.size());
        double y[3][2] = {};
        double phase = 0.999;
        double before = 0.0;
        for (std::int64_t i = 0; i < sung_frames; ++i) {
            double out = 0.0;
            if (i < 2400 || i >= 13200) {
                const double edge = static_cast<double>(std::min(i < 2400 ? std::min(i, 2400 - i) : sung_frames - i, std::int64_t{240}));
                const double white = noise();
                out = 0.06 * (white - before) * edge / 240.0; // high frequencies
                before = white;
            } else if (i >= sung_vowel_from && i < sung_vowel_to) {
                const double along = static_cast<double>(i - sung_vowel_from) / static_cast<double>(sung_vowel_to - sung_vowel_from);
                const double f0 = hz * std::exp2((high + (low - high) * along) / 12.0);
                phase += f0 / speech_rate;
                double pulse = 0.0;
                if (phase >= 1.0) { // between two frames, where it falls
                    phase -= 1.0;
                    pulse = 1.0;
                }
                const double split = pulse > 0.0 ? phase / (f0 / speech_rate) : 0.0;
                // Issue #432: the last `whispered` vowels said without voice: no
                // pulses, a hiss above the formants (as Japanese devoices i and u).
                const bool whisper = s + whispered >= vowels.size();
                if (whisper) {
                    pulse = 0.0;
                    const double white = noise();
                    out = 0.02 * (white - before);
                    before = white;
                }
                for (int f = 0; f < 3; ++f) {
                    const double width = 60.0 + 40.0 * f;
                    const double r = std::exp(-std::numbers::pi * width / speech_rate);
                    const double w = 2.0 * std::numbers::pi * vowels[s].hz[f] / speech_rate;
                    const double next = pulse * std::sin(w * (split + 1.0)) / (1.0 + f) + 2.0 * r * std::cos(w) * y[f][0] - r * r * y[f][1];
                    y[f][1] = y[f][0];
                    y[f][0] = next;
                    out += 0.2 * next;
                }
                out *= std::min(static_cast<double>(std::min(i - sung_vowel_from, sung_vowel_to - i)) / 240.0, 1.0);
            }
            v.push_back(static_cast<float>(out));
        }
        engine::SpeechSyllable m;
        m.text = "v" + std::to_string(s);
        m.start = at;
        m.end = at + sung_frames;
        m.vowel_start = at + sung_vowel_from;
        m.vowel_end = at + sung_vowel_to;
        marks.push_back(m);
    }
    return engine::SpeechAudio::make(engine::Sample::make_mono(speech_rate, v), marks);
}

[[nodiscard]] inline engine::SpeechSettings speech_settings(std::string text,
                                                            engine::SpeechWords words = engine::SpeechWords::syllables)
{
    engine::SpeechSettings s;
    s.on = true;
    s.voice = "classic";
    s.words = words;
    s.text = std::move(text);
    return s;
}

} // namespace pun::test
