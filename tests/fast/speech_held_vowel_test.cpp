// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Held vowels move (issue #414, ADR 0433): in TUNE a held note goes through
// its vowel slowly, a diphthong's glide included, instead of going round one
// piece of it at once; the pitch stays on the note. Where the voice's pitch
// isn't steady there, the hold goes round as before (the fallback). Short
// notes, REV, BLEND; the audio-thread guard.

#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"
#include "support/test_speech.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/oscillator.hpp>
#include <pun/engine/speech_voice.hpp>
#include <pun/engine/voice_pool.hpp>
#include <pun/speech/render_set.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
constexpr int key = 57; // A3, 220 Hz
using Audio = std::vector<float>;

std::shared_ptr<const SpeechAudio> said(const char* text, const char* voice = "classic/silver")
{
    const auto r = pun::speech::render({voice, "en-us", 175, text});
    REQUIRE(r.ok());
    return r.speech;
}

// A syllable sung by the reader itself, as VoicePool's TUNE does (CORRECT
// hard on the note): `frames` of it, the key up at `up` (none: < 0).
// `spread`: issue #414's spread_over(), seconds; 0: the vowel doesn't move
// (as before it).
struct Sung {
    Audio out;
    std::int64_t held_at = -1; // the first frame the reader counts as held
    std::int64_t ended = -1;
};
Sung sing(const SpeechAudio& speech, std::uint32_t syllable, std::int64_t frames, double spread = -1.0,
          std::int64_t up = -1, bool reverse = false, double blend = 0.0)
{
    static const SincTable table;
    const SincResampler r(table);
    SpeechReader reader;
    REQUIRE(reader.start(speech, SpeechWords::syllables, syllable, rate, reverse));
    if (spread >= 0.0) {
        reader.spread_over(spread);
    }
    SpeechGrains g;
    const double step = speech.sample().sample_rate() / rate;
    Sung s;
    s.out.assign(static_cast<std::size_t>(frames), 0.0f);
    for (std::int64_t i = 0; i < frames; ++i) {
        if (i == up && !reader.release()) {
            s.ended = i; // released: the envelope would end it here
            break;
        }
        if (i % SpeechGrains::control_frames == 0) {
            reader.sing(g, key, 1.0, 1.0, rate);
            g.blend(blend, rate);
        }
        if (reader.done()) {
            s.ended = i;
            break;
        }
        if (s.held_at < 0 && reader.holding()) {
            s.held_at = i;
        }
        s.out[static_cast<std::size_t>(i)] = reader.next_tuned(r, g, step);
    }
    return s;
}

// The magnitudes of the note's harmonics up to 4.5 kHz over 40 ms from
// `at`, in dB: the spectrum's shape, the vowel, at the note's pitch.
std::vector<double> shape(const Audio& v, std::size_t at)
{
    const auto w = std::span<const float>(v).subspan(at, 1920);
    const double hz = osc_frequency(key);
    std::vector<double> out;
    for (int h = 1; h * hz < 4500.0; ++h) {
        out.push_back(20.0 * std::log10(pun::test::dft_magnitude(w, rate, h * hz) + 1.0e-6));
    }
    return out;
}
// How far apart two shapes are: the mean of the harmonics' differences, in
// dB, the overall level taken off.
double apart_db(const std::vector<double>& a, const std::vector<double>& b)
{
    double mean = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        mean += a[i] - b[i];
    }
    mean /= static_cast<double>(a.size());
    double sum = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        sum += std::abs(a[i] - b[i] - mean);
    }
    return sum / static_cast<double>(a.size());
}

// The pitch heard every 10 ms over `from` to `to`, in cents off the note:
// the strongest of the first harmonics, by its peak.
std::vector<double> cents(const Audio& v, std::size_t from, std::size_t to)
{
    const double hz = osc_frequency(key);
    std::vector<double> out;
    for (std::size_t at = from; at + 2400 <= to; at += 480) {
        const auto w = std::span<const float>(v).subspan(at, 2400);
        int strongest = 1;
        for (int h = 2; h <= 4; ++h) {
            if (pun::test::dft_magnitude(w, rate, h * hz) > pun::test::dft_magnitude(w, rate, strongest * hz)) {
                strongest = h;
            }
        }
        const double f = pun::test::peak_frequency(w, rate, strongest * hz * 0.94, strongest * hz * 1.06) / strongest;
        out.push_back(pun::test::cents_between(f, hz));
    }
    return out;
}
double spread_of(const std::vector<double>& c)
{
    double mean = 0.0;
    for (const double x : c) {
        mean += x;
    }
    mean /= static_cast<double>(c.size());
    double sum = 0.0;
    for (const double x : c) {
        sum += (x - mean) * (x - mean);
    }
    return std::sqrt(sum / static_cast<double>(c.size()));
}
// The energy between the note's harmonics against that on them, in dB: a
// buzz, an octave down, clicks.
double between_db(std::span<const float> v)
{
    const double hz = osc_frequency(key);
    double on = 0.0;
    double between = 0.0;
    for (int h = 1; h * hz < 6000.0; ++h) {
        on += std::pow(pun::test::dft_magnitude(v, rate, h * hz), 2.0);
        between += std::pow(pun::test::dft_magnitude(v, rate, (h - 0.5) * hz), 2.0);
    }
    return 10.0 * std::log10(between / on);
}

// Where the read comes to the moving vowel, in output frames.
std::size_t moving_at(const SpeechAudio& speech, std::uint32_t syllable)
{
    return static_cast<std::size_t>((speech.move(syllable).from - static_cast<double>(speech.syllables()[syllable].start)) *
                                    rate / speech.sample().sample_rate());
}

// A held syllable in a VoicePool, TUNE, CORRECT hard on the note: `frames`
// of it, the key up at `up` (none: < 0); BLEND `blend`; REV.
Audio held(const std::shared_ptr<const SpeechAudio>& speech, std::uint32_t syllable, std::int64_t frames,
           std::int64_t up = -1, double blend = 0.0, bool reverse = false)
{
    SamplerZone zone;
    zone.speech = SpeechSound::make(pun::test::speech_settings("x"), {{"x", speech}});
    zone.amp = AmpEnvelopeSettings{0.0, 0.0, 1.0f, 0.0};
    zone.speech_controls.correct_ms = 0.0;
    zone.speech_controls.blend = blend;
    zone.direction = reverse ? PlayDirection::reverse : PlayDirection::forward;
    VoicePool pool{4, 4, 1};
    pool.prepare(rate);
    pool.set_balance(zone);
    pool.set_envelope(zone);
    pool.set_speech(zone);
    pool.set_direction(0, zone.direction);
    REQUIRE(pool.note_on(0, zone, false, nullptr, nullptr, nullptr, static_cast<std::uint8_t>(key), 1.0f, 0,
                         SpeechNote{0, syllable}) == KeySource::speech);
    Audio out(static_cast<std::size_t>(frames), 0.0f);
    Audio right(64);
    for (std::int64_t at = 0; at < frames; at += 64) {
        if (at == up) {
            pool.note_off(static_cast<std::uint8_t>(key), at);
        }
        pool.render(out.data() + at, right.data(), static_cast<std::uint32_t>(std::min<std::int64_t>(64, frames - at)), at);
    }
    return out;
}

// A vowel of creaky voice: pulses 4 to 8 ms apart, at random,
// through an "a"'s formants, between two hisses (24 kHz).
std::shared_ptr<const SpeechAudio> creaky()
{
    constexpr double sr = pun::test::speech_rate;
    std::vector<float> v(14400, 0.0f);
    std::uint32_t seed = 1;
    for (std::size_t i = 0; i < v.size(); ++i) {
        seed = seed * 1664525u + 1013904223u;
        if (i < 2400 || i >= 13200) {
            v[i] = 0.03f * (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f);
        }
    }
    double y[3][2] = {};
    std::int64_t next = 2760;
    for (std::int64_t i = 2760; i < 12840; ++i) {
        const double pulse = i == next ? 1.0 : 0.0;
        if (pulse > 0.0) {
            seed = seed * 1664525u + 1013904223u;
            next += static_cast<std::int64_t>(sr * (0.004 + 0.004 * static_cast<double>(seed >> 8) / 16777216.0));
        }
        double out = 0.0;
        for (int f = 0; f < 3; ++f) {
            const double r = std::exp(-3.14159265358979 * (60.0 + 40.0 * f) / sr);
            const double w = 2.0 * 3.14159265358979 * pun::test::vowel_a.hz[f] / sr;
            const double n = pulse / (1.0 + f) + 2.0 * r * std::cos(w) * y[f][0] - r * r * y[f][1];
            y[f][1] = y[f][0];
            y[f][0] = n;
            out += 0.2 * n;
        }
        v[static_cast<std::size_t>(i)] = static_cast<float>(out * std::min(static_cast<double>(std::min(i - 2760, 12840 - i)) / 240.0, 1.0));
    }
    SpeechSyllable s;
    s.text = "ah";
    s.start = 0;
    s.end = 14400;
    s.vowel_start = 2760;
    s.vowel_end = 12840;
    return SpeechAudio::make(Sample::make_mono(sr, v), {s});
}

} // namespace

TEST_CASE("speech held vowel: a diphthong held 1.5 s moves through its vowel over the note, on the note", "[speech][tune]")
{
    for (const char* voice : {"classic/silver", "classic/flint"}) {
        for (const char* text : {"light", "home"}) {
            const auto speech = said(text, voice);
            CAPTURE(voice, text);
            REQUIRE(speech->move(0).on());
            const Audio moving = held(speech, 0, 72000);
            const Audio looped = sing(*speech, 0, 72000, 0.0).out; // as before: round the hold at once
            const std::size_t t0 = moving_at(*speech, 0);
            // The vowel's shape moves from 150 to 650 ms into it, far more
            // than going round the hold, and is still moving from 400 to 750.
            const double early = apart_db(shape(moving, t0 + 7200), shape(moving, t0 + 31200));
            const double before = apart_db(shape(looped, t0 + 7200), shape(looped, t0 + 31200));
            const double late = apart_db(shape(moving, t0 + 19200), shape(moving, t0 + 36000));
            CAPTURE(early, before, late);
            CHECK(early > 4.0);
            CHECK(early > 1.5 * before);
            CHECK(late > 2.0);
            // On the note all the way, steady; no click, no buzz.
            const auto c = cents(moving, t0 + 4800, 72000);
            double mean = 0.0;
            for (const double x : c) {
                mean += x / static_cast<double>(c.size());
            }
            CAPTURE(mean, spread_of(c));
            CHECK(std::abs(mean) < 3.0);
            CHECK(spread_of(c) < 3.0);
            CHECK(between_db(std::span<const float>(moving).subspan(t0, 72000 - t0)) < -50.0);
        }
    }
}

TEST_CASE("speech held vowel: where the pitch isn't steady, the hold goes round as before", "[speech][tune]")
{
    // Creak: voiced only in pieces, its periods all over the place.
    const auto speech = creaky();
    REQUIRE(speech->hold(0).on());
    CHECK_FALSE(speech->move(0).on());
    CHECK(sing(*speech, 0, 48000).out == sing(*speech, 0, 48000, 0.0).out);
    // In a real line: Silver's "through" (the only one of its 9).
    const auto line = said("carry me home, through the falling light");
    REQUIRE(line->syllables().size() == 9);
    int moving = 0;
    for (std::uint32_t i = 0; i < 9; ++i) {
        moving += line->move(i).on() ? 1 : 0;
    }
    CHECK(moving == 8);
    CHECK_FALSE(line->move(4).on());
    CHECK(line->hold(4).on());
    CHECK(sing(*line, 4, 48000).out == sing(*line, 4, 48000, 0.0).out);
}

TEST_CASE("speech held vowel: a note let go before its vowel is as before; in it, the closing consonant comes at once",
          "[speech][tune]")
{
    const auto speech = said("light");
    REQUIRE(speech->move(0).on());
    const auto t0 = static_cast<std::int64_t>(moving_at(*speech, 0));
    const SpeechSyllable& s = speech->syllables()[0];
    const double per_frame = speech->sample().sample_rate() / rate;
    // Let go before the vowel moves: the same as before, to the end.
    const Sung short_now = sing(*speech, 0, 48000, -1.0, t0 - 480);
    const Sung short_was = sing(*speech, 0, 48000, 0.0, t0 - 480);
    CHECK(short_now.out == short_was.out);
    CHECK(short_now.ended == short_was.ended);
    // Let go 300 ms into the moving vowel: on to its end at once (10 ms),
    // the "t" said, then nothing.
    const std::int64_t up = t0 + 14400;
    const Sung moved = sing(*speech, 0, 96000, -1.0, up);
    const double coda = static_cast<double>(s.end - s.vowel_end) / per_frame;
    CAPTURE(coda, moved.ended - up);
    REQUIRE(moved.ended > up);
    CHECK(static_cast<double>(moved.ended - up) < coda + 0.015 * rate);
    CHECK(static_cast<double>(moved.ended - up) > coda);
    CHECK(moved.held_at >= 0);
    CHECK(moved.held_at <= t0 + 64);
}

TEST_CASE("speech held vowel: REV moves through the reversed vowel", "[speech][tune][direction]")
{
    const auto speech = said("light");
    const SpeechAudio& back = speech->reversed();
    REQUIRE(back.move(0).on());
    const Audio moving = held(speech, 0, 72000, -1, 0.0, true);
    const Audio looped = sing(*speech, 0, 72000, 0.0, -1, true).out;
    const std::size_t t0 = moving_at(back, 0);
    const double early = apart_db(shape(moving, t0 + 7200), shape(moving, t0 + 31200));
    const double before = apart_db(shape(looped, t0 + 7200), shape(looped, t0 + 31200));
    const auto c = cents(moving, t0 + 4800, 72000);
    CAPTURE(early, before, spread_of(c));
    CHECK(early > 4.0);
    CHECK(early > 1.5 * before);
    CHECK(spread_of(c) < 3.0);
    CHECK(between_db(std::span<const float>(moving).subspan(t0, 72000 - t0)) < -50.0);
}

TEST_CASE("speech held vowel: with BLEND the plain voice isn't slowed: the vowel is said at its speed, then held",
          "[speech][tune][blend]")
{
    const auto speech = said("light");
    const SpeechSyllable& s = speech->syllables()[0];
    const double per_frame = speech->sample().sample_rate() / rate;
    const auto spoken = static_cast<std::int64_t>((speech->hold(0).start - static_cast<double>(s.start)) / per_frame);
    // BLEND from the note's start: round the syllable's own hold, reached at
    // the speech's speed, as before.
    const Sung half = sing(*speech, 0, 48000, -1.0, -1, false, 0.5);
    const Sung half_was = sing(*speech, 0, 48000, 0.0, -1, false, 0.5);
    CHECK(half.out == half_was.out);
    CHECK(std::abs(half.held_at - spoken) <= 2);
    // Sung alone it moves, and is held from the vowel's start on.
    const Sung alone = sing(*speech, 0, 48000);
    CHECK(alone.held_at <= static_cast<std::int64_t>(moving_at(*speech, 0)) + 2);
    // BLEND at 100 % from the start: the voice as it is said, held as before.
    const Audio whole = held(speech, 0, 48000, -1, 1.0);
    const Audio plain = sing(*speech, 0, 48000, 0.0, -1, false, 1.0).out;
    double most = 0.0;
    for (std::size_t i = 0; i < whole.size(); ++i) {
        most = std::max(most, static_cast<double>(std::abs(whole[i] - plain[i])));
    }
    CHECK(most < 1.0e-5);
}

TEST_CASE("speech held vowel: moving vowels don't allocate or lock on the audio thread", "[speech][tune][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = pun::test::manual_pitch_cache({}, 0);
        config.sound_shaper.background = false;
        config.key_analyzer.background = false;
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        const auto speech = said("light home");
        Audio left(512);
        Audio right(512);
        double loudest = 0.0;
        for (int round = 0; round < 24; ++round) {
            if (round % 6 == 0) { // REV and BLEND moved while notes sound
                auto snapshot = std::make_unique<ProjectSnapshot>();
                snapshot->zone.speech = SpeechSound::make(pun::test::speech_settings("x"), {{"x", speech}});
                snapshot->zone.speech_controls.correct_ms = 40.0;
                snapshot->zone.speech_controls.vibrato = 30.0;
                snapshot->zone.speech_controls.blend = round % 12 == 0 ? 0.0 : 0.3;
                snapshot->zone.direction = round % 12 == 6 ? PlayDirection::reverse : PlayDirection::forward;
                engine.publish(0, std::move(snapshot));
            }
            const auto note = static_cast<std::uint8_t>(48 + (round / 2 * 5) % 24);
            REQUIRE(engine.push_command(round % 2 == 0 ? Command::make_note_on(note, 0.8f) : Command::make_note_off(note)));
            for (int i = 0; i < 40; ++i) { // ~0.4 s: through the moving vowel
                float* outputs[2] = {left.data(), right.data()};
                engine.render(outputs, 2, 512);
                loudest = std::max(loudest, pun::test::peak(left));
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
        }
        CHECK(loudest > 0.05);
        CHECK(log.total() == 0);
    }
}
