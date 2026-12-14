// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPEECH sounds (issue #350, ADR 0374), with synthetic speech (a tone per
// syllable, support/test_speech.hpp): the marks and the holds; a note's
// syllable held, let go early and late, PHRASE, the pitch; a text that isn't
// rendered. In the voice pool; speech_engine_test.cpp has the clips.

#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"
#include "support/test_speech.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <span>
#include <string>
#include <utility>
#include <vector>

using Catch::Approx;
using namespace pun::engine;
using pun::test::speech_settings;
using pun::test::syllable_hz;
using pun::test::tone_speech;

namespace {

constexpr double rate = 48000.0;

// A SPEECH zone: the default text "default", 4 syllables from 300 Hz.
SamplerZone speech_zone(SpeechWords words = SpeechWords::syllables, std::vector<SpeechRender> more = {})
{
    more.push_back({"default", tone_speech(4)});
    SamplerZone z;
    z.speech = SpeechSound::make(speech_settings("default", words), std::move(more));
    z.amp = pun::test::instant_envelope();
    return z;
}

struct Pool {
    VoicePool pool{8, 4, 2};
    SamplerZone zone;
    std::vector<float> out;

    explicit Pool(SamplerZone z) : zone(std::move(z))
    {
        pool.prepare(rate);
        pool.set_direction(zone.direction);
        pool.set_loop(zone);
        pool.set_balance(zone);
        pool.set_envelope(zone);
        pool.set_filter(zone);
        pool.set_fm(zone);
    }
    KeySource on(std::uint8_t note, std::uint32_t syllable, std::uint64_t text = 0)
    {
        return pool.note_on(0, zone, false, nullptr, nullptr, nullptr, note, 1.0f,
                            static_cast<std::int64_t>(out.size()), SpeechNote{text, syllable});
    }
    void off(std::uint8_t note) { pool.note_off(note, static_cast<std::int64_t>(out.size())); }
    void render(std::size_t frames)
    {
        const std::size_t to = out.size() + frames;
        while (out.size() < to) {
            const std::size_t at = out.size();
            const std::size_t n = std::min<std::size_t>(64, to - at);
            out.resize(at + n, 0.0f);
            std::vector<float> right(n, 0.0f);
            pool.render(out.data() + at, right.data(), static_cast<std::uint32_t>(n), static_cast<std::int64_t>(at));
        }
    }
    [[nodiscard]] VoiceInfo voice() const
    {
        for (std::size_t s = 0; s < pool.voice_count(); ++s) {
            if (pool.info(s).stage != AmpEnvelope::Stage::idle) {
                return pool.info(s);
            }
        }
        return {};
    }
    [[nodiscard]] bool sounding() const { return voice().stage != AmpEnvelope::Stage::idle; }
};

std::span<const float> part(const std::vector<float>& v, std::size_t from, std::size_t to)
{
    return std::span(v).subspan(from, to - from);
}

// The largest second difference: a click stands far over a tone's own.
double roughest(const std::vector<float>& v)
{
    double worst = 0.0;
    for (std::size_t i = 2; i < v.size(); ++i) {
        worst = std::max(worst, std::abs(static_cast<double>(v[i]) - 2.0 * static_cast<double>(v[i - 1]) +
                                         static_cast<double>(v[i - 2])));
    }
    return worst;
}
double tone_roughness(double hz)
{
    const double w = 2.0 * std::numbers::pi * hz / rate;
    return pun::test::vowel_level * w * w;
}

double tone_of(std::span<const float> v) { return pun::test::peak_frequency(v, rate, 100.0, 2000.0); }

} // namespace

TEST_CASE("speech sound: texts, marks and holds", "[speech]")
{
    CHECK(speech_text_id("") == 0);
    CHECK(speech_text_id(" \n\t") == 0);
    CHECK(speech_text_id("a") != speech_text_id("b"));

    const auto speech = tone_speech(3);
    REQUIRE(speech->syllables().size() == 3);
    for (std::size_t i = 0; i < 3; ++i) {
        const SpeechHold& h = speech->hold(i);
        const SpeechSyllable& s = speech->syllables()[i];
        REQUIRE(h.on());
        CHECK(h.start - h.fade >= static_cast<double>(s.vowel_start));
        CHECK(h.end <= static_cast<double>(s.vowel_end));
        // Whole periods of the tone.
        const double periods = h.length() * syllable_hz(static_cast<int>(i)) / pun::test::speech_rate;
        CHECK(std::abs(periods - std::round(periods)) < 0.03);
    }
    // Marks out of order or range are pulled in.
    const auto bad = SpeechAudio::make(speech->audio(), {{"", 0, -5, 900000, 1000000, -7}, {"", 1, 3, 2, 1, 0}});
    for (const SpeechSyllable& s : bad->syllables()) {
        CHECK(0 <= s.start);
        CHECK(s.start <= s.vowel_start);
        CHECK(s.vowel_start <= s.vowel_end);
        CHECK(s.vowel_end <= s.end);
        CHECK(s.end <= speech->sample().frames());
    }
    CHECK_THROWS(SpeechAudio::make(nullptr, {}));

    // A sound finds a text by its id; 0 is the default.
    const auto sound = SpeechSound::make(speech_settings("one"), {{"two", tone_speech(1)}, {"one", speech}, {"", speech}});
    CHECK(sound->renders().size() == 2);
    CHECK(sound->find(0) == speech.get());
    CHECK(sound->find(speech_text_id("one")) == speech.get());
    CHECK(sound->find(speech_text_id("three")) == nullptr);
    // Other settings keep the renders, another voice doesn't.
    SpeechSettings other = speech_settings("two", SpeechWords::phrase);
    CHECK(SpeechSound::with_settings(sound, other)->renders().size() == 2);
    other.words_per_minute = 200;
    CHECK(SpeechSound::with_settings(sound, other)->renders().empty());
}

// Issue #364: a vowel's marks can take in the silence before the next
// consonant, and the quiet after the last one.
TEST_CASE("speech sound: a hold lies where the vowel sounds, whatever its marks take in", "[speech][hold]")
{
    constexpr double voice = 200.0; // Hz
    for (const std::int64_t sounds : {600, 960, 2400, 4000}) { // 25 to 167 ms, of a vowel marked 200 ms
        for (const std::int64_t from : {std::int64_t{0}, std::int64_t{480}}) {
            CAPTURE(sounds, from);
            std::vector<float> v(4800, 0.0f);
            for (std::int64_t i = from; i < from + sounds && i < 4800; ++i) {
                double s = 0.0;
                for (int h = 1; h <= 10; ++h) {
                    s += 0.1 * std::cos(2.0 * std::numbers::pi * voice * h * static_cast<double>(i) / pun::test::speech_rate);
                }
                v[static_cast<std::size_t>(i)] = static_cast<float>(s);
            }
            for (const auto pitch : {SpeechAudio::Pitch::find, SpeechAudio::Pitch::none}) {
                const auto speech = SpeechAudio::make(Sample::make_mono(pun::test::speech_rate, v), {{"a", 0, 0, 4800, 0, 4800}}, pitch);
                const SpeechHold& h = speech->hold(0);
                REQUIRE(h.on());
                CAPTURE(h.start, h.end, h.fade);
                CHECK(h.start - h.fade >= static_cast<double>(from) - 24.0); // 1 ms
                CHECK(h.end <= static_cast<double>(std::min<std::int64_t>(from + sounds, 4800)) + 24.0);
                const double periods = h.length() * voice / pun::test::speech_rate;
                CHECK(std::abs(periods - std::round(periods)) < 0.03);
                CHECK(periods > 1.5);
            }
        }
    }
    // A silent vowel still has one: its syllable lasts as long as the note.
    const auto silent = SpeechAudio::make(Sample::make_mono(pun::test::speech_rate, std::vector<float>(4800, 0.0f)), {{"a", 0, 0, 4800, 0, 4800}});
    CHECK(silent->hold(0).on());
}

TEST_CASE("speech sound: a clip note's syllable goes by its place; notes together share one", "[speech][clips]")
{
    const auto note = [](ClipTick start, std::uint8_t pitch = 60) {
        ClipNote n;
        n.pitch = pitch;
        n.start = start;
        n.length = 100;
        return n;
    };
    const std::vector<ClipNote> notes = {note(0), note(0, 64), note(20, 67), note(480), note(519), note(520)};
    CHECK(note_syllables(notes) == std::vector<std::uint32_t>{0, 0, 0, 1, 1, 2});
    ClipContents c;
    c.notes = {note(0), note(480)};
    c.text = "hi";
    const Clip clip(1, 1, c);
    CHECK(clip.text_id() == speech_text_id("hi"));
    CHECK(clip.note_syllable(1) == 1);
    c.text.assign(SpeechSettings::max_text_bytes - 1, 'a');
    c.text.append("\xC3\xA9"); // cut before the 2-byte letter
    CHECK(normalize(c).text.size() == SpeechSettings::max_text_bytes - 1);
}

TEST_CASE("speech sound: a held note stretches the vowel, without clicks", "[speech][voice-pool]")
{
    for (const int key : {60, 67, 48}) { // these tones have no voice to sing: any key says them as they are
        CAPTURE(key);
        const double hz = syllable_hz(1);
        Pool p(speech_zone());
        REQUIRE(p.on(static_cast<std::uint8_t>(key), 1) == KeySource::speech);
        p.render(96000); // 2 s of a 250 ms syllable
        CHECK(p.voice().syllable == 1);
        CHECK(p.voice().vowel_held);
        for (std::size_t at = 24000; at < 96000; at += 12000) {
            const auto v = part(p.out, at, at + 12000);
            CHECK(std::abs(pun::test::cents_between(tone_of(v), hz)) < 5.0);
            CHECK(pun::test::peak(v) == Approx(pun::test::vowel_level).epsilon(0.03));
            CHECK(pun::test::rms(v) == Approx(pun::test::vowel_level / std::numbers::sqrt2).epsilon(0.03));
        }
        // Let go: the vowel stops, the closing consonant is said, then nothing.
        const std::size_t off = p.out.size();
        p.off(static_cast<std::uint8_t>(key));
        p.render(64);
        CHECK(p.voice().speech_leaving);
        p.render(48000);
        CHECK_FALSE(p.sounding());
        const auto tail = static_cast<std::size_t>(0.050 * rate);
        CHECK(pun::test::peak(part(p.out, off + 1100, off + tail - 100)) ==
              Approx(pun::test::consonant_level).epsilon(0.25));
        CHECK(pun::test::all_zero(part(p.out, off + tail + 1000, p.out.size())));
        CHECK(roughest(p.out) < 2.0 * tone_roughness(hz));
    }
}

TEST_CASE("speech sound: a short note ends its syllable early, click-free", "[speech][voice-pool]")
{
    SamplerZone z = speech_zone();
    z.amp.release_seconds = 0.010;
    Pool p(z);
    REQUIRE(p.on(60, 0) == KeySource::speech);
    p.render(2880); // 60 ms: before the vowel's hold
    p.off(60);
    p.render(9600);
    CHECK_FALSE(p.sounding());
    CHECK(pun::test::all_zero(part(p.out, 2880 + 1500, p.out.size())));
    CHECK(roughest(p.out) < 3.0 * tone_roughness(syllable_hz(0)));
}

TEST_CASE("speech sound: the syllable wraps past the last, PHRASE says it all once", "[speech][voice-pool]")
{
    Pool p(speech_zone());
    REQUIRE(p.on(60, 6) == KeySource::speech); // 4 syllables: the third
    p.render(8000);
    CHECK(tone_of(part(p.out, 3000, 7000)) == Approx(syllable_hz(2)).margin(6.0));

    Pool q(speech_zone(SpeechWords::phrase));
    REQUIRE(q.on(60, 2) == KeySource::speech);
    q.render(60000); // 4 x 250 ms = 48000
    for (int i = 0; i < 4; ++i) {
        const auto at = static_cast<std::size_t>(i) * 12000;
        CHECK(tone_of(part(q.out, at + 3000, at + 8000)) == Approx(syllable_hz(i)).margin(6.0));
    }
    CHECK_FALSE(q.sounding());
    CHECK(pun::test::all_zero(part(q.out, 48001, 60000)));

    // ROBOT (issue #352) says it at its own speed too, whatever the note. The key up cuts it.
    SamplerZone robot = speech_zone(SpeechWords::phrase);
    SpeechSettings settings = robot.speech->settings();
    settings.mode = SpeechMode::robot;
    robot.speech = SpeechSound::with_settings(robot.speech, settings);
    Pool r(robot);
    REQUIRE(r.on(72, 0) == KeySource::speech);
    r.render(40000);
    CHECK(r.sounding());
    CHECK(pun::test::rms(part(r.out, 39000, 40000)) > 0.05); // the fourth syllable's vowel
    r.off(72);
    r.render(4000);
    CHECK_FALSE(r.sounding());
}

TEST_CASE("speech sound: a text that isn't rendered, or with no syllables, is silent", "[speech][voice-pool]")
{
    Pool p(speech_zone(SpeechWords::syllables, {{"dots", SpeechAudio::make(tone_speech(1)->audio(), {})}}));
    CHECK(p.on(60, 0, speech_text_id("not yet")) == KeySource::none);
    CHECK(p.on(60, 0, speech_text_id("dots")) == KeySource::none);
    p.render(1000);
    CHECK(pun::test::all_zero(p.out));
    CHECK_FALSE(p.sounding());
}
