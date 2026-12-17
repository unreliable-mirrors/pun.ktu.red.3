// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPEECH, DIRECTION REV (issue #408, ADR 0433 decision 10, ADR 0434 decision
// 6), with synthetic voices (support/test_speech.hpp): the reversed speech;
// a REV note is the FWD one backwards, in TUNE and ROBOT; TUNE sings the
// reversed voice's own intonation with CORRECT OFF; a held REV syllable holds
// in its vowel on the note and says its opening consonants after the key is
// up; PHRASE LOOP goes round backwards; the syllable said is the same one;
// the audio-thread guard. The panel and the set: speech_panel_test.cpp,
// speech_set_test.cpp.

#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"
#include "support/test_speech.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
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

SamplerZone zone_of(std::shared_ptr<const SpeechAudio> speech, SpeechWords words, SpeechMode mode,
                    PlayDirection direction, double correct_ms = SpeechControls::max_correct_ms)
{
    SamplerZone z;
    SpeechSettings s = pun::test::speech_settings("x", words);
    s.mode = mode;
    z.speech = SpeechSound::make(s, {{"x", std::move(speech)}});
    z.speech_controls.correct_ms = correct_ms; // the maximum: OFF
    z.amp = pun::test::instant_envelope();
    z.direction = direction;
    return z;
}

struct Pool {
    VoicePool pool{8, 4, 1};
    SamplerZone zone;
    Audio out;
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
        pool.set_direction(0, zone.direction);
    }
    void on(int note, std::uint32_t syllable = 0)
    {
        REQUIRE(pool.note_on(0, zone, false, nullptr, nullptr, nullptr, static_cast<std::uint8_t>(note), 1.0f,
                             static_cast<std::int64_t>(out.size()), SpeechNote{0, syllable}) == KeySource::speech);
    }
    void off(int note) { pool.note_off(static_cast<std::uint8_t>(note), static_cast<std::int64_t>(out.size())); }
    void render(std::size_t frames)
    {
        const std::size_t to = out.size() + frames;
        while (out.size() < to) {
            const std::size_t at = out.size();
            const std::size_t n = std::min<std::size_t>(64, to - at);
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

// A PHRASE note at `key`, said to its end.
Audio phrase(const std::shared_ptr<const SpeechAudio>& speech, SpeechMode mode, PlayDirection direction, int key = 60)
{
    Pool p(zone_of(speech, SpeechWords::phrase, mode, direction));
    p.on(key);
    p.render(static_cast<std::size_t>(speech->sample().frames()) * 2 + 4800);
    CHECK(p.ended > 0);
    return p.out;
}

double correlation(std::span<const double> a, std::span<const double> b)
{
    const std::size_t n = std::min(a.size(), b.size());
    double ma = 0.0;
    double mb = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        ma += a[i];
        mb += b[i];
    }
    ma /= static_cast<double>(n);
    mb /= static_cast<double>(n);
    double ab = 0.0;
    double aa = 0.0;
    double bb = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        ab += (a[i] - ma) * (b[i] - mb);
        aa += (a[i] - ma) * (a[i] - ma);
        bb += (b[i] - mb) * (b[i] - mb);
    }
    return ab / std::sqrt(aa * bb + 1e-30);
}

// The level every 5 ms over the first `length` frames; backwards if asked.
std::vector<double> envelope(const Audio& v, std::size_t length, bool backwards)
{
    constexpr std::size_t hop = 240;
    std::vector<double> out;
    for (std::size_t at = 0; at + hop <= length; at += hop) {
        out.push_back(pun::test::rms(part(v, at, at + hop)));
    }
    if (backwards) {
        std::reverse(out.begin(), out.end());
    }
    return out;
}

// The best correlation of `a` with `b` moved by up to `most` places either way.
double best_correlation(const std::vector<double>& a, const std::vector<double>& b, int most)
{
    double best = -1.0;
    for (int lag = -most; lag <= most; ++lag) {
        const std::size_t skip = static_cast<std::size_t>(std::abs(lag));
        const auto x = lag >= 0 ? std::span(a).subspan(skip) : std::span(a);
        const auto y = lag >= 0 ? std::span(b) : std::span(b).subspan(skip);
        best = std::max(best, correlation(x, y));
    }
    return best;
}

} // namespace

TEST_CASE("speech direction: the reversed speech is the audio backwards, each syllable mirrored", "[speech][direction]")
{
    const auto speech = pun::test::tone_speech(3);
    const SpeechAudio& back = speech->reversed();
    REQUIRE(&back != speech.get());
    CHECK(&back.reversed() == &back);
    const std::int64_t n = speech->sample().frames();
    REQUIRE(back.sample().frames() == n);
    const float* x = speech->sample().channel(0);
    const float* y = back.sample().channel(0);
    bool same = true;
    for (std::int64_t i = 0; i < n && same; ++i) {
        same = y[i] == x[n - 1 - i];
    }
    CHECK(same);
    REQUIRE(back.syllables().size() == 3);
    for (std::size_t i = 0; i < 3; ++i) {
        const SpeechSyllable& f = speech->syllables()[i];
        const SpeechSyllable& r = back.syllables()[2 - i];
        CAPTURE(i);
        CHECK(r.text == f.text);
        CHECK(r.start == n - f.end);
        CHECK(r.end == n - f.start);
        CHECK(r.vowel_start == n - f.vowel_end);
        CHECK(r.vowel_end == n - f.vowel_start);
    }
    // A voice's pitch and holds are found in it again.
    const auto sung = pun::test::sung_speech(118.0, 2.0, -2.0);
    CHECK_FALSE(sung->reversed().pitch().empty());
    CHECK(sung->reversed().hold(0).on());
}

TEST_CASE("speech direction: a REV note is the FWD one backwards, in TUNE and ROBOT", "[speech][direction]")
{
    // The tones have no pitch: TUNE reads them as they are, sample for sample
    // backwards (but for the fades at the ends).
    const auto tones = pun::test::tone_speech(3);
    const std::size_t length = static_cast<std::size_t>(tones->sample().frames()) * 2;
    {
        const Audio fwd = phrase(tones, SpeechMode::tune, PlayDirection::forward);
        const Audio rev = phrase(tones, SpeechMode::tune, PlayDirection::reverse);
        std::vector<double> a;
        std::vector<double> b;
        for (std::size_t k = 960; k + 960 < length; ++k) {
            a.push_back(fwd[k]);
            b.push_back(rev[length - 1 - k]);
        }
        double best = -1.0;
        for (int lag = -3; lag <= 3; ++lag) {
            const std::size_t skip = static_cast<std::size_t>(std::abs(lag));
            best = std::max(best, lag >= 0 ? correlation(std::span(a).subspan(skip), b)
                                           : correlation(a, std::span(b).subspan(skip)));
        }
        CHECK(best > 0.99);
    }
    // A voice, CORRECT OFF; ROBOT a saw at the note: the levels over time,
    // backwards.
    const auto sung = pun::test::sung_speech(118.0, 2.0, -2.0);
    const std::size_t sung_length = static_cast<std::size_t>(sung->sample().frames()) * 2;
    for (const auto mode : {SpeechMode::tune, SpeechMode::robot}) {
        CAPTURE(static_cast<int>(mode));
        const Audio fwd = phrase(sung, mode, PlayDirection::forward);
        const Audio rev = phrase(sung, mode, PlayDirection::reverse);
        CHECK(pun::test::rms(rev) == Approx(pun::test::rms(fwd)).epsilon(0.15));
        const double c = best_correlation(envelope(fwd, sung_length, false), envelope(rev, sung_length, true), 4);
        CHECK(c > 0.9);
        if (mode != SpeechMode::robot) {
            continue;
        }
        // ROBOT: the vowel at the note, the saw's.
        const std::size_t from = (14400 - 12840) * 2 + 4000;
        const std::size_t to = (14400 - 2760) * 2 - 4000;
        const double hz = osc_frequency(60);
        const double f = pun::test::peak_frequency(part(rev, from, to), rate, hz / 1.03, hz * 1.03);
        CHECK(std::abs(pun::test::cents_between(f, hz)) < 10.0);
    }
}

TEST_CASE("speech direction: TUNE with CORRECT OFF sings the reversed voice's intonation", "[speech][direction]")
{
    // The voice falls from +2 to -2 semitones along its vowel: backwards it
    // rises, round the note.
    const auto sung = pun::test::sung_speech(118.0, 2.0, -2.0);
    const double hz = osc_frequency(60);
    const auto pitch_at = [&](const Audio& v, std::size_t from) {
        return pun::test::peak_frequency(part(v, from, from + 3600), rate, hz / 1.25, hz * 1.25);
    };
    const Audio fwd = phrase(sung, SpeechMode::tune, PlayDirection::forward);
    const Audio rev = phrase(sung, SpeechMode::tune, PlayDirection::reverse);
    // Forward the vowel is at 2760-12840 of the speech, backwards 1560-11640; twice that out.
    CHECK(pitch_at(fwd, 2760 * 2 + 1500) > hz * 1.03);
    CHECK(pitch_at(fwd, 12840 * 2 - 5100) < hz / 1.03);
    CHECK(pitch_at(rev, 1560 * 2 + 1500) < hz / 1.03);
    CHECK(pitch_at(rev, 11640 * 2 - 5100) > hz * 1.03);
}

TEST_CASE("speech direction: a held REV syllable holds in its vowel on the note; its onset comes at the key up",
          "[speech][direction]")
{
    // sung_speech: 100 ms of hiss, the vowel, 50 ms of hiss. REV the 50 ms
    // come first and the 100 ms after the key up; FWD the other way round.
    const auto sung = pun::test::sung_speech(118.0, 2.0, -2.0);
    for (const auto mode : {SpeechMode::tune, SpeechMode::robot}) {
        for (const int key : {52, 64}) {
            CAPTURE(static_cast<int>(mode), key);
            const double hz = osc_frequency(key);
            std::size_t ends[2] = {};
            for (const auto direction : {PlayDirection::forward, PlayDirection::reverse}) {
                Pool p(zone_of(sung, SpeechWords::syllables, mode, direction, 0.0));
                p.on(key);
                p.render(static_cast<std::size_t>(2.5 * rate));
                CHECK(p.ended < 0);
                CHECK(p.pool.info(0).vowel_held);
                for (const double t : {1.0, 2.0}) {
                    const auto at = static_cast<std::size_t>(t * rate);
                    const auto held = part(p.out, at, at + 9600);
                    CHECK(pun::test::rms(held) > 0.01);
                    const double f = pun::test::peak_frequency(held, rate, hz / 1.03, hz * 1.03);
                    CHECK(std::abs(pun::test::cents_between(f, hz)) < 10.0);
                }
                const std::size_t up = p.out.size();
                p.off(key);
                p.render(static_cast<std::size_t>(0.3 * rate));
                REQUIRE(p.ended > 0);
                ends[direction == PlayDirection::reverse ? 1 : 0] = static_cast<std::size_t>(p.ended) - up;
                if (direction == PlayDirection::reverse) {
                    // The onset's hiss, backwards, after the key is up.
                    CHECK(pun::test::rms(part(p.out, up + 3600, up + 4560)) > 0.01);
                }
            }
            CHECK(ends[0] < static_cast<std::size_t>(0.085 * rate));
            CHECK(ends[1] > static_cast<std::size_t>(0.11 * rate));
            CHECK(ends[1] < static_cast<std::size_t>(0.14 * rate));
        }
    }
}

TEST_CASE("speech direction: SYLLABLES REV says the same syllable backwards; PHRASE LOOP goes round backwards",
          "[speech][direction][phrase-loop]")
{
    const auto tones = pun::test::tone_speech(3);
    for (std::uint32_t s = 0; s < 3; ++s) {
        CAPTURE(s);
        Pool p(zone_of(tones, SpeechWords::syllables, SpeechMode::tune, PlayDirection::reverse));
        p.on(60, s + 3); // wraps
        p.render(4800);
        CHECK(p.pool.info(0).syllable == static_cast<std::int32_t>(s));
        CHECK(pun::test::estimate_frequency(part(p.out, 2400, 4800), rate) ==
              Approx(pun::test::syllable_hz(static_cast<int>(s))).epsilon(0.01));
    }

    // The output is twice the speech's rate; the crossfade 10 ms.
    constexpr std::size_t crossfade = 480;
    constexpr std::size_t round_length = 3 * static_cast<std::size_t>(pun::test::syllable_frames) * 2 - crossfade;
    Pool p(zone_of(tones, SpeechWords::phrase_loop, SpeechMode::tune, PlayDirection::reverse));
    p.on(60);
    p.render(3 * round_length + 6000);
    CHECK(p.ended < 0);
    for (std::size_t round = 0; round <= 2; ++round) {
        CAPTURE(round);
        if (round > 0) {
            bool same = true;
            for (std::size_t k = crossfade; k < round_length && same; ++k) {
                same = p.out[round * round_length + k] == p.out[k];
            }
            CHECK(same);
        }
        for (int s = 0; s < 3; ++s) { // the last syllable's tone first
            const std::size_t middle = round * round_length + static_cast<std::size_t>(s * 12000 + 6000);
            CHECK(pun::test::estimate_frequency(part(p.out, middle - 2400, middle + 2400), rate) ==
                  Approx(pun::test::syllable_hz(2 - s)).epsilon(0.01));
        }
    }
    const std::size_t up = p.out.size();
    p.off(60);
    p.render(9600);
    REQUIRE(p.ended >= 0);
    CHECK(p.ended <= static_cast<std::int64_t>(up + 4800));
}

TEST_CASE("speech direction: REV notes don't allocate or lock on the audio thread",
          "[speech][direction][realtime][rt-guard]")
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
        snapshot->zone = zone_of(pun::test::sung_speech(118.0, 2.0, -2.0), SpeechWords::syllables, SpeechMode::tune,
                                 PlayDirection::reverse, 40.0);
        snapshot->zone.speech_controls.vibrato = 30.0;
        snapshot->zone.b = sound_of(zone_of(pun::test::tone_speech(2), SpeechWords::phrase_loop, SpeechMode::robot,
                                            PlayDirection::reverse),
                                    SoundSlot::a);
        engine.publish(0, std::move(snapshot));
        Audio left(512);
        Audio right(512);
        double loudest = 0.0;
        for (int round = 0; round < 6; ++round) {
            const auto key = static_cast<std::uint8_t>(45 + round * 5);
            REQUIRE(engine.push_command(Command::make_note_on(key, 0.8f)));
            for (int i = 0; i < 60; ++i) {
                float* outputs[2] = {left.data(), right.data()};
                engine.render(outputs, 2, 512);
                loudest = std::max(loudest, pun::test::peak(left));
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
            REQUIRE(engine.push_command(Command::make_note_off(key)));
            for (int i = 0; i < 10; ++i) {
                float* outputs[2] = {left.data(), right.data()};
                engine.render(outputs, 2, 512);
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
        }
        CHECK(loudest > 0.05);
        CHECK(log.total() == 0);
    }
}
