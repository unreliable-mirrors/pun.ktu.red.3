// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Where a held syllable goes round (issue #364): inside the part of its vowel
// that sounds, in every voice. The marks of a vowel can also hold the silence
// before a k, t or p.

#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"
#include "support/test_speech.hpp"

#include <pun/engine/oscillator.hpp>
#include <pun/engine/voice_pool.hpp>
#include <pun/speech/render_set.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

using namespace pun::engine;

namespace {

constexpr int key = 57;

double db(double ratio) { return 20.0 * std::log10(std::max(ratio, 1.0e-9)); }

// 0.4 s of a syllable held on `key`, from 1.2 s on, at 48 kHz: round the hold,
// after a TUNE note's moving vowel has got there (issue #414).
std::vector<float> held(const std::shared_ptr<const SpeechAudio>& speech, SpeechMode mode, std::uint32_t syllable)
{
    SpeechSettings settings = pun::test::speech_settings("x");
    settings.mode = mode;
    SamplerZone zone;
    zone.speech = SpeechSound::make(settings, {{"x", speech}});
    zone.amp = AmpEnvelopeSettings{0.0, 0.0, 1.0f, 0.0};
    VoicePool pool{4, 4, 1};
    pool.prepare(48000.0);
    pool.set_balance(zone);
    pool.set_envelope(zone);
    REQUIRE(pool.note_on(0, zone, false, nullptr, nullptr, nullptr, static_cast<std::uint8_t>(key), 1.0f, 0,
                         SpeechNote{0, syllable}) == KeySource::speech);
    std::vector<float> left(76800);
    std::vector<float> right(64);
    for (std::size_t at = 0; at < left.size(); at += 64) {
        pool.render(left.data() + at, right.data(), 64, static_cast<std::int64_t>(at));
    }
    left.erase(left.begin(), left.begin() + 57600);
    return left;
}

// The loudest and the quietest RMS over `seconds` in a part of the audio.
struct Levels {
    double loudest = 0.0;
    double quietest = 1.0e9;
};
Levels levels(std::span<const float> part, double rate, double seconds)
{
    Levels out;
    const std::size_t window = std::min(static_cast<std::size_t>(rate * seconds), part.size());
    for (std::size_t at = 0; at + window <= part.size(); at += 8) {
        const double level = pun::test::rms(part.subspan(at, window));
        out.loudest = std::max(out.loudest, level);
        out.quietest = std::min(out.quietest, level);
    }
    return out;
}
std::span<const float> part(const SpeechAudio& speech, double from, double to)
{
    return {speech.sample().channel(0) + static_cast<std::size_t>(from), static_cast<std::size_t>(to - from)};
}
double loudest_of_vowel(const SpeechAudio& speech, std::size_t syllable)
{
    const SpeechSyllable& s = speech.syllables()[syllable];
    return levels(part(speech, static_cast<double>(s.vowel_start), static_cast<double>(s.vowel_end)),
                  speech.sample().sample_rate(), 0.020)
        .loudest;
}

// Held in TUNE and ROBOT: how loud, against the loud part of the vowel as it
// is said, and how steady (the levels of 50 ms each), in dB.
void check_held(const std::shared_ptr<const SpeechAudio>& speech, std::size_t syllable, bool whisper)
{
    const double loud = loudest_of_vowel(*speech, syllable);
    for (const SpeechMode mode : {SpeechMode::tune, SpeechMode::robot}) {
        const bool tune = mode == SpeechMode::tune;
        const std::vector<float> v = held(speech, mode, static_cast<std::uint32_t>(syllable));
        const double level = db(pun::test::rms(v) / loud);
        const Levels steps = levels(v, 48000.0, 0.050);
        CAPTURE(tune, level, db(steps.loudest / steps.quietest));
        // TUNE: a vowel that moves is held where it has got to, near the end
        // of what sounds (issue #414), up to 3 dB under its usual level.
        CHECK(level > (whisper ? -10.0 : tune ? -4.5 : -5.5));
        CHECK(level < 4.0);
        CHECK(db(steps.loudest / steps.quietest) < (tune ? 4.0 : 1.5));
        if (whisper) {
            continue; // no pitch to check
        }
        const double hz = osc_frequency(key);
        double on = 0.0;
        double between = 0.0;
        int strongest = 1;
        double most = 0.0;
        for (int h = 1; h * hz < 6000.0; ++h) {
            const double m = pun::test::dft_magnitude(v, 48000.0, h * hz);
            const double off = pun::test::dft_magnitude(v, 48000.0, (h - 0.5) * hz);
            on += m * m;
            between += off * off;
            if (h <= 4 && m > most) {
                most = m;
                strongest = h;
            }
        }
        const double heard = pun::test::peak_frequency(v, 48000.0, strongest * hz * 0.97, strongest * hz * 1.03);
        CHECK(std::abs(pun::test::cents_between(heard, strongest * hz)) < 3.0);
        CHECK(between < on * 0.01);
    }
}

} // namespace

TEST_CASE("speech hold: a vowel before a k is held where it sounds, not in the silence after it", "[speech][hold]")
{
    struct Case {
        const char* text;
        double sounds_ms; // from the vowel's start, by its 6 ms levels; the marks have over 40 ms more
    };
    // Alone, and with a particle after it, when it is said faster.
    for (const Case& c : {Case{"だれか", 143.0}, Case{"だれかの", 34.0}, Case{"だれかが うたう", 34.0}}) {
        const auto r = pun::speech::render({"classic/silver", "ja", 150, c.text});
        REQUIRE(r.ok());
        REQUIRE(r.speech->syllables().size() >= 3);
        const SpeechHold& hold = r.speech->hold(1);
        const auto from = static_cast<double>(r.speech->syllables()[1].vowel_start);
        const double ms = 1000.0 / r.speech->sample().sample_rate();
        CAPTURE(c.text, (hold.start - from) * ms, (hold.end - from) * ms);
        REQUIRE(hold.on());
        CHECK((hold.end - from) * ms < c.sounds_ms + 3.0);
        CHECK(hold.length() * ms > 10.0);
        const double loud = loudest_of_vowel(*r.speech, 1);
        const Levels in_hold = levels(part(*r.speech, hold.start - hold.fade, hold.end), r.speech->sample().sample_rate(), 0.012);
        CHECK(db(in_hold.quietest / loud) > -6.0);
        check_held(r.speech, 1, false);
    }
}

TEST_CASE("speech hold: every voice holds its vowels where they are loud, at every speed", "[speech][hold]")
{
    struct Line {
        const char* language;
        const char* text;
    };
    for (const pun::speech::Voice& voice : pun::speech::voices()) {
        for (const Line& line : {Line{"ja", "だれか きっと かっぱ、またね"}, Line{"en-us", "kick it back, take a picture"},
                                 Line{"de", "Katze tut gut"}, Line{"es", "tapa pico taco"}, Line{"fi", "kukka takka"},
                                 Line{"it", "gatto pitta notte"}, Line{"ru", "кот так пить"}}) {
            for (const int speed : {80, 150, 250, 450}) {
                const auto r = pun::speech::render({voice.id, line.language, speed, line.text});
                REQUIRE(r.ok());
                const double rate = r.speech->sample().sample_rate();
                for (std::size_t i = 0; i < r.speech->syllables().size(); ++i) {
                    const SpeechSyllable& s = r.speech->syllables()[i];
                    const SpeechHold& hold = r.speech->hold(i);
                    CAPTURE(voice.id, line.language, speed, i, static_cast<double>(s.vowel_end - s.vowel_start) / rate, hold.start / rate, hold.length() / rate);
                    REQUIRE(hold.on());
                    CHECK(hold.start - hold.fade >= static_cast<double>(s.vowel_start));
                    CHECK(hold.end <= static_cast<double>(s.vowel_end));
                    const double loud = loudest_of_vowel(*r.speech, i);
                    const double mean = db(pun::test::rms(part(*r.speech, hold.start, hold.end)) / loud);
                    const double quietest = db(levels(part(*r.speech, hold.start - hold.fade, hold.end), rate, 0.012).quietest / loud);
                    CAPTURE(mean, quietest);
                    CHECK(mean > (voice.kind == pun::speech::VoiceKind::whisper ? -8.0 : -5.0));
                    CHECK(quietest > -10.0);
                }
            }
        }
    }
}

TEST_CASE("speech hold: held before k, t, p and a pause, every voice keeps its level and its pitch", "[speech][hold]")
{
    for (const pun::speech::Voice& voice : pun::speech::voices()) {
        const auto r = pun::speech::render({voice.id, "ja", 150, "だれかの きっぷ、また"});
        REQUIRE(r.ok());
        for (std::size_t i = 0; i < r.speech->syllables().size(); ++i) {
            CAPTURE(voice.id, i);
            check_held(r.speech, i, voice.kind == pun::speech::VoiceKind::whisper);
        }
    }
}
