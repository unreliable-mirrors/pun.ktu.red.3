// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPEECH, WORDS PHRASE LOOP (issue #409, ADR 0433 decision 11), with
// synthetic voices (support/test_speech.hpp): a held note says the whole text
// and again from its start, at the phrase's length less the 10 ms crossfade;
// nothing clicks at the wrap; the key up releases it as PHRASE; in TUNE the
// note's pitch on every round, in ROBOT the vocoder's; the audio-thread guard.
// The set round trip: speech_set_test.cpp.

#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"
#include "support/test_speech.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

using Catch::Approx;
using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
using Audio = std::vector<float>;

SamplerZone zone_of(std::shared_ptr<const SpeechAudio> speech, SpeechWords words, SpeechMode mode = SpeechMode::tune)
{
    SamplerZone z;
    SpeechSettings s = pun::test::speech_settings("x", words);
    s.mode = mode;
    z.speech = SpeechSound::make(s, {{"x", std::move(speech)}});
    z.speech_controls.correct_ms = 0.0;
    z.amp = pun::test::instant_envelope();
    return z;
}

struct Pool {
    VoicePool pool{8, 4, 1};
    SamplerZone zone;
    Audio out;
    std::uint32_t block = 64;
    std::int64_t ended = -1; // the first block's start with nothing sounding, after a note

    explicit Pool(SamplerZone z) : zone(std::move(z))
    {
        pool.prepare(rate);
        pool.set_balance(zone);
        pool.set_envelope(zone);
        pool.set_loop(zone);
        pool.set_filter(zone);
        pool.set_osc(zone);
        pool.set_speech(zone);
        pool.set_fm(zone);
        pool.set_pitch_env(zone);
    }
    void on(int note)
    {
        REQUIRE(pool.note_on(0, zone, false, nullptr, nullptr, nullptr, static_cast<std::uint8_t>(note), 1.0f,
                             static_cast<std::int64_t>(out.size()), SpeechNote{0, 0}) == KeySource::speech);
    }
    void off(int note) { pool.note_off(static_cast<std::uint8_t>(note), static_cast<std::int64_t>(out.size())); }
    void render(std::size_t frames)
    {
        const std::size_t to = out.size() + frames;
        while (out.size() < to) {
            const std::size_t at = out.size();
            const std::size_t n = std::min<std::size_t>(block, to - at);
            if (ended < 0 && pool.active_voices() == 0) {
                ended = static_cast<std::int64_t>(at);
            }
            out.resize(at + n, 0.0f);
            Audio right(n, 0.0f);
            pool.render(out.data() + at, right.data(), static_cast<std::uint32_t>(n), static_cast<std::int64_t>(at));
        }
    }
};

std::span<const float> part(const Audio& v, std::size_t from, std::size_t to) { return std::span(v).subspan(from, to - from); }

double biggest_step(std::span<const float> v)
{
    double most = 0.0;
    for (std::size_t i = 1; i < v.size(); ++i) {
        most = std::max(most, static_cast<double>(std::abs(v[i] - v[i - 1])));
    }
    return most;
}

// The output is at twice the speech's rate; the crossfade is 10 ms.
constexpr std::size_t crossfade = 480;
constexpr std::size_t tone_phrase = 3 * static_cast<std::size_t>(pun::test::syllable_frames) * 2; // 3 syllables
constexpr std::size_t tone_round = tone_phrase - crossfade; // a new round begins this often
constexpr std::size_t sung_phrase = static_cast<std::size_t>(pun::test::sung_frames) * 2;
constexpr std::size_t sung_round = sung_phrase - crossfade;
constexpr std::size_t vowel_at = static_cast<std::size_t>(pun::test::sung_vowel_from) * 2;
constexpr std::size_t vowel_end = static_cast<std::size_t>(pun::test::sung_vowel_to) * 2;

} // namespace

TEST_CASE("speech phrase loop: an unknown WORDS reads SYLLABLES, PHRASE LOOP stays", "[speech][phrase-loop]")
{
    SpeechSettings s = pun::test::speech_settings("x", SpeechWords::phrase_loop);
    clamp_speech(s);
    CHECK(s.words == SpeechWords::phrase_loop);
    CHECK(says_phrase(s.words));
    CHECK(says_phrase(SpeechWords::phrase));
    CHECK_FALSE(says_phrase(SpeechWords::syllables));
    s.words = static_cast<SpeechWords>(3);
    clamp_speech(s);
    CHECK(s.words == SpeechWords::syllables);
}

TEST_CASE("speech phrase loop: a held note says the text again and again, with no click at the wrap", "[speech][phrase-loop]")
{
    // The tones have no pitch: TUNE reads them as they are, so each round is
    // the first, sample for sample.
    const auto speech = pun::test::tone_speech(3);
    Pool once(zone_of(speech, SpeechWords::phrase));
    once.on(60);
    once.render(tone_phrase + 4800);
    CHECK(once.ended <= static_cast<std::int64_t>(tone_phrase + 64)); // PHRASE: said once

    Pool p(zone_of(speech, SpeechWords::phrase_loop));
    p.on(60);
    p.render(3 * tone_round + 6000);
    CHECK(p.ended < 0);
    for (std::size_t round = 1; round <= 2; ++round) {
        CAPTURE(round);
        for (std::size_t k = crossfade; k < tone_round; ++k) {
            if (p.out[round * tone_round + k] != p.out[k]) {
                FAIL_CHECK("round " << round << " differs at " << k);
                break;
            }
        }
        // Each syllable's tone in its place again.
        for (int s = 0; s < 3; ++s) {
            const std::size_t middle = round * tone_round + static_cast<std::size_t>(s * 12000 + 6000);
            const auto v = part(p.out, middle - 2400, middle + 2400);
            CHECK(pun::test::estimate_frequency(v, rate) == Approx(pun::test::syllable_hz(s)).epsilon(0.01));
        }
        // The wrap: the end crossfaded into the start, no step bigger than
        // the tones' own (a 500 Hz tone at 0.1: 0.0065 a frame).
        const std::size_t wrap = round * tone_round;
        CHECK(biggest_step(part(p.out, wrap - 960, wrap + 960)) < 0.012);
        CHECK(pun::test::rms(part(p.out, wrap - 240, wrap + 240)) > 0.03); // no gap either
    }

    // The key up releases it, as PHRASE.
    const std::size_t up = p.out.size();
    p.off(60);
    p.render(9600);
    REQUIRE(p.ended >= 0);
    CHECK(p.ended <= static_cast<std::int64_t>(up + 4800));
    CHECK(pun::test::all_zero(part(p.out, static_cast<std::size_t>(p.ended), p.out.size())));
}

TEST_CASE("speech phrase loop: TUNE sings every round at the note, ROBOT vocodes every round", "[speech][phrase-loop]")
{
    const auto speech = pun::test::sung_speech(118.0, 2.0, -2.0);
    for (const auto mode : {SpeechMode::tune, SpeechMode::robot}) {
        CAPTURE(static_cast<int>(mode));
        for (const int key : {48, 67}) {
            CAPTURE(key);
            Pool p(zone_of(speech, SpeechWords::phrase_loop, mode));
            p.on(key);
            p.render(3 * sung_round + 4800);
            CHECK(p.ended < 0);
            const double hz = osc_frequency(key);
            double first = 0.0;
            for (std::size_t round = 0; round < 3; ++round) {
                CAPTURE(round);
                const auto vowel = part(p.out, round * sung_round + vowel_at + 4000, round * sung_round + vowel_end - 4000);
                const double level = pun::test::rms(vowel);
                CHECK(level > 0.01);
                if (round == 0) {
                    first = level;
                } else {
                    CHECK(level == Approx(first).epsilon(0.1)); // the repeat, at the phrase's length
                }
                const double f = pun::test::peak_frequency(vowel, rate, hz / 1.03, hz * 1.03);
                CHECK(std::abs(pun::test::cents_between(f, hz)) < 10.0);
            }
            const std::size_t up = p.out.size();
            p.off(key);
            p.render(9600);
            REQUIRE(p.ended >= 0);
            CHECK(p.ended <= static_cast<std::int64_t>(up + 4800));
        }
    }
}

TEST_CASE("speech phrase loop: going round doesn't allocate or lock on the audio thread",
          "[speech][phrase-loop][realtime][rt-guard]")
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
        auto snapshot = std::make_unique<ProjectSnapshot>();
        snapshot->zone = zone_of(pun::test::sung_speech(118.0, 2.0, -2.0), SpeechWords::phrase_loop, SpeechMode::tune);
        snapshot->zone.speech_controls.correct_ms = 40.0;
        snapshot->zone.b = sound_of(zone_of(pun::test::tone_speech(2), SpeechWords::phrase_loop, SpeechMode::robot),
                                    SoundSlot::a);
        engine.publish(0, std::move(snapshot));
        Audio left(512);
        Audio right(512);
        double loudest = 0.0;
        for (int round = 0; round < 6; ++round) {
            const auto key = static_cast<std::uint8_t>(45 + round * 5);
            REQUIRE(engine.push_command(Command::make_note_on(key, 0.8f)));
            for (int i = 0; i < 2 * 60 + 10; ++i) { // two rounds and more of the longer phrase
                float* outputs[2] = {left.data(), right.data()};
                engine.render(outputs, 2, 512);
                loudest = std::max(loudest, pun::test::peak(left));
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
            REQUIRE(engine.push_command(Command::make_note_off(key)));
        }
        CHECK(loudest > 0.05);
        CHECK(log.total() == 0);
    }
}
