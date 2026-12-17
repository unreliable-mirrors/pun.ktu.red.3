// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPEECH, MODE TUNE (issue #351, ADR 0374), with a synthetic voice
// (support/test_speech.hpp, sung_speech: a hiss, a vowel of known pitch and
// formants, a hiss): the marks; the pitch sung, over the range; the formants,
// the length and the hisses staying put; CORRECT; a held vowel; VARI, the
// pitch envelope, OCT, cents and GLIDE; the blocks; the audio-thread guard;
// BLEND (issue #422): its ends and middle, the hold and release, live moves.
// The real voice: speech_render_test.cpp.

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
using pun::test::cents_between;
using pun::test::dft_magnitude;
using pun::test::speech_settings;
using pun::test::sung_speech;

namespace {

constexpr double rate = 48000.0;
using Audio = std::vector<float>;

SamplerZone zone_of(std::shared_ptr<const SpeechAudio> speech, SpeechWords words = SpeechWords::syllables,
                    double correct_ms = 0.0, SpeechMode mode = SpeechMode::tune)
{
    SamplerZone z;
    SpeechSettings s = speech_settings("x", words);
    s.mode = mode;
    z.speech = SpeechSound::make(s, {{"x", std::move(speech)}});
    z.speech_controls.correct_ms = correct_ms;
    z.amp = pun::test::instant_envelope();
    return z;
}

struct Pool {
    VoicePool pool{8, 4, 1};
    SamplerZone zone;
    Audio out;
    std::uint32_t block = 64;
    std::int64_t ended = -1; // the first block's start with nothing sounding, after a note

    explicit Pool(SamplerZone z, double vari = 1.0) : zone(std::move(z))
    {
        pool.prepare(rate);
        follow();
        pool.set_vari(vari);
    }
    void follow()
    {
        pool.set_balance(zone);
        pool.set_envelope(zone);
        pool.set_filter(zone);
        pool.set_osc(zone);
        pool.set_speech(zone);
        pool.set_fm(zone);
        pool.set_pitch_env(zone);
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

Audio play(const SamplerZone& z, int note, std::size_t frames, double vari = 1.0)
{
    Pool p(z, vari);
    p.on(note);
    p.render(frames);
    return p.out;
}

// The pitch heard near `hz`: where its strongest harmonic is.
double pitch_near(std::span<const float> v, double hz, double within = 1.03)
{
    int strongest = 1;
    double most = 0.0;
    for (int h = 1; h <= 8 && h * hz < 6000.0; ++h) {
        const double f = pun::test::peak_frequency(v, rate, h * hz / within, h * hz * within);
        if (const double m = dft_magnitude(v, rate, f); m > most) {
            most = m;
            strongest = h;
        }
    }
    return pun::test::peak_frequency(v, rate, strongest * hz / within, strongest * hz * within) / strongest;
}

// The energy between the harmonics (an octave down, a buzz, clicks) to theirs, in dB.
double between_db(std::span<const float> v, double hz)
{
    double on = 0.0;
    double between = 0.0;
    for (int h = 1; h * hz < 6000.0; ++h) {
        on += std::pow(dft_magnitude(v, rate, h * hz), 2.0);
        between += std::pow(dft_magnitude(v, rate, (h - 0.5) * hz), 2.0);
    }
    return 10.0 * std::log10(between / on);
}

// Frames of the output where the vowel and its second hiss begin, as spoken.
constexpr std::size_t vowel_at = static_cast<std::size_t>(pun::test::sung_vowel_from) * 2;
constexpr std::size_t vowel_end = static_cast<std::size_t>(pun::test::sung_vowel_to) * 2;
constexpr std::size_t all = static_cast<std::size_t>(pun::test::sung_frames) * 2;

} // namespace

TEST_CASE("speech tune: the voice's own pitch is found, the hisses have none", "[speech][tune]")
{
    for (const double hz : {75.0, 118.0, 210.0, 390.0}) {
        CAPTURE(hz);
        const std::array vowels{pun::test::vowel_a, pun::test::vowel_i};
        const auto speech = sung_speech(hz, 2.0, -2.0, vowels);
        const SpeechPitch& p = speech->pitch();
        REQUIRE(p.voiced().size() == 2);
        const double middle = osc_reference_note + 12.0 * std::log2(hz / osc_reference_hz);
        for (std::size_t s = 0; s < 2; ++s) {
            const SpeechPitch::Voiced& v = p.voiced()[s];
            const double from = static_cast<double>(s) * pun::test::sung_frames + pun::test::sung_vowel_from;
            const double length = pun::test::sung_vowel_to - pun::test::sung_vowel_from;
            CHECK(v.from == Approx(from).margin(400.0)); // 17 ms
            CHECK(v.to == Approx(from + length).margin(400.0));
            CHECK(p.middle(static_cast<std::int32_t>(s)) == Approx(middle).margin(0.3));
            double last = 0.0;
            for (const SpeechPitch::Mark& m : p.marks().subspan(v.first, v.count)) {
                const double at = static_cast<double>(m.at) / p.scale();
                const double along = (at - from) / length;
                CAPTURE(at);
                if (along > 0.05 && along < 0.95) {
                    CHECK(static_cast<double>(m.semitones) == Approx(middle + 2.0 - 4.0 * along).margin(0.25));
                    CHECK(at - last == Approx(static_cast<double>(m.period)).epsilon(0.05)); // one per period
                }
                last = at;
            }
        }
        CHECK(p.middle(-1) == Approx(middle).margin(0.3));
    }
    CHECK(pun::test::tone_speech(2)->pitch().empty());
}

TEST_CASE("speech tune: a held vowel sings the note, from C1 to C6, as loud everywhere", "[speech][tune]")
{
    // A low and a high voice, each with its own falling melody.
    for (const double hz : {110.0, 220.0}) {
        const auto speech = sung_speech(hz, 2.0, -2.0);
        for (int key = 36; key <= 96; key += 3) {
            CAPTURE(hz, key);
            const double note = osc_frequency(key);
            const Audio out = play(zone_of(speech), key, 96000);
            const auto v = part(out, 40000, 96000);
            // Below the voice's own pitch its upper partials waver with it; the note is exact.
            const double heard = key >= 48 ? pitch_near(v, note) : pun::test::peak_frequency(v, rate, note * 0.97, note * 1.03);
            CHECK(std::abs(cents_between(heard, note)) < 2.0);
            if (key >= 48 && key <= 84) { // C2 to C5
                CHECK(between_db(v, note) < -25.0);
                CHECK(pun::test::rms(v) == Approx(0.13).epsilon(0.3));
                CHECK(pun::test::peak(v) < 0.8);
            }
        }
    }
}

TEST_CASE("speech tune: the formants stay where they are an octave up", "[speech][tune]")
{
    // The part of the energy under 1 kHz and round 1.25 kHz, and above.
    const auto bands = [](std::span<const float> v, double hz) {
        std::array<double, 3> b{};
        double sum = 0.0;
        for (int h = 1; h * hz < 4500.0; ++h) {
            const double e = std::pow(dft_magnitude(v, rate, h * hz), 2.0);
            b[h * hz < 1000.0 ? 0 : h * hz < 1800.0 ? 1 : 2] += e;
            sum += e;
        }
        for (double& x : b) {
            x /= sum;
        }
        return b;
    };
    const auto far = [](const std::array<double, 3>& a, const std::array<double, 3>& b) {
        return std::max({std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2])});
    };
    // Where the first formant of the "a" (750 Hz) is heard.
    const auto first = [](std::span<const float> v, double hz) {
        double sum = 0.0;
        double at = 0.0;
        for (int h = 1; h * hz < 1000.0; ++h) {
            const double e = std::pow(dft_magnitude(v, rate, h * hz), 2.0);
            sum += e;
            at += e * h * hz;
        }
        return at / sum;
    };
    const auto a = zone_of(sung_speech(osc_frequency(48)));
    const auto own = play(a, 48, 72000);
    const auto up = play(a, 60, 72000);
    const auto i = play(zone_of(sung_speech(osc_frequency(48), 0.0, 0.0, {&pun::test::vowel_i, 1})), 60, 72000);
    const auto held = [](const Audio& v) { return part(v, 36000, 72000); };
    const double low = osc_frequency(48);
    const double high = osc_frequency(60);
    CHECK(far(bands(held(own), low), bands(held(up), high)) < 0.2);
    CHECK(first(held(i), high) < 400.0); // another vowel on the same note: an "i", 300 Hz
    CHECK(first(held(own), low) == Approx(750.0).margin(60.0));
    CHECK(first(held(up), high) == Approx(750.0).margin(75.0));
}

TEST_CASE("speech tune: the speech keeps its speed, and its hisses, at every note", "[speech][tune]")
{
    const std::array vowels{pun::test::vowel_a, pun::test::vowel_i};
    const auto speech = sung_speech(120.0, 1.0, -1.0, vowels);
    // As said, with nothing sung.
    const auto said = SpeechAudio::make(
        speech->audio(), std::vector<SpeechSyllable>(speech->syllables().begin(), speech->syllables().end()),
        SpeechAudio::Pitch::none);
    const Audio plain = play(zone_of(said, SpeechWords::phrase), 60, 2 * all + 4800);
    for (const int key : {48, 60, 72, 84}) {
        CAPTURE(key);
        Pool p(zone_of(speech, SpeechWords::phrase));
        p.on(key);
        p.render(2 * all + 4800);
        CHECK(p.ended >= static_cast<std::int64_t>(2 * all));
        CHECK(p.ended <= static_cast<std::int64_t>(2 * all + 64));
        CHECK(pun::test::all_zero(part(p.out, 2 * all, p.out.size())));
        for (std::size_t s = 0; s < 2; ++s) {
            // The hiss before each vowel, and after it.
            for (const auto& [from, to] : {std::pair{std::size_t{0}, vowel_at - 960}, std::pair{vowel_end + 960, all}}) {
                CHECK(std::equal(p.out.begin() + static_cast<std::ptrdiff_t>(s * all + from),
                                 p.out.begin() + static_cast<std::ptrdiff_t>(s * all + to),
                                 plain.begin() + static_cast<std::ptrdiff_t>(s * all + from)));
            }
            const auto v = part(p.out, s * all + vowel_at + 4000, s * all + vowel_end - 4000);
            CHECK(std::abs(cents_between(pitch_near(v, osc_frequency(key)), osc_frequency(key))) < 5.0);
        }
    }
}

TEST_CASE("speech tune: CORRECT, from flat on the note to the voice's own melody on it", "[speech][tune]")
{
    const double note = osc_frequency(57);
    // The vowel falls 4 semitones, its middle on the note: semitones off the
    // note near its beginning and its end.
    const auto off = [&](double correct_ms) {
        const Audio out = play(zone_of(sung_speech(118.0, 2.0, -2.0), SpeechWords::phrase, correct_ms), 57, all);
        const auto at = [&](double along) {
            const auto middle = vowel_at + static_cast<std::size_t>(along * static_cast<double>(vowel_end - vowel_at));
            return cents_between(pitch_near(part(out, middle - 1200, middle + 1200), note, 1.16), note) / 100.0;
        };
        return std::array{at(0.15), at(0.5), at(0.85)};
    };
    const auto hard = off(0.0);
    for (const double s : hard) {
        CHECK(std::abs(s) < 0.05);
    }
    const auto own = off(SpeechControls::max_correct_ms);
    CHECK(own[0] == Approx(1.4).margin(0.2));
    CHECK(own[1] == Approx(0.0).margin(0.2));
    CHECK(own[2] == Approx(-1.4).margin(0.2));
    // In between: from the voice's own pitch towards the note, the faster the shorter.
    const auto middle = off(100.0);
    CHECK(middle[0] > 0.2);
    CHECK(middle[0] < own[0] - 0.3);
    CHECK(middle[2] < -0.4);
    CHECK(middle[2] > own[2] + 0.3);
    const auto quick = off(20.0);
    CHECK(std::abs(quick[0]) < middle[0]);
    CHECK(std::abs(quick[2]) < std::abs(middle[2]));

    // Moved while a note sounds, it is followed: no jump, then flat.
    Pool p(zone_of(sung_speech(118.0, 2.0, -2.0), SpeechWords::syllables, SpeechControls::max_correct_ms));
    p.on(57);
    p.render(48000); // held: the intonation stays where it got to
    const double before = cents_between(pitch_near(part(p.out, 40000, 48000), note, 1.16), note);
    CHECK(before < -50.0);
    p.zone.speech_controls.correct_ms = 50.0;
    p.follow();
    p.render(48000);
    CHECK(std::abs(cents_between(pitch_near(part(p.out, 72000, 96000), note), note)) < 2.0);
}

TEST_CASE("speech tune: a vowel held long neither clicks nor buzzes", "[speech][tune]")
{
    for (const double correct_ms : {0.0, 100.0, 1000.0}) {
        for (const int key : {48, 60, 79}) {
            CAPTURE(correct_ms, key);
            Pool p(zone_of(sung_speech(118.0, 1.0, -1.0), SpeechWords::syllables, correct_ms));
            p.on(key);
            p.render(240000); // 5 s
            // Steady: its level every 20 ms, and nothing between the harmonics.
            double least = 1.0;
            double most = 0.0;
            for (std::size_t at = 48000; at + 1920 <= p.out.size(); at += 960) {
                const double r = pun::test::rms(part(p.out, at, at + 1920));
                least = std::min(least, r);
                most = std::max(most, r);
            }
            CHECK(most < least * 1.45); // the voice's own, 3 times a second
            const auto late = part(p.out, 144000, 240000);
            CHECK(between_db(late, pitch_near(late, osc_frequency(key), 1.12)) < -30.0);
            // Let go: the closing hiss is said, then nothing.
            p.off(key);
            p.render(24000);
            CHECK(pun::test::peak(part(p.out, 240000 + 1500, 240000 + 4000)) > 0.02);
            CHECK(p.ended > 240000);
            CHECK(p.ended < 240000 + 6000);
        }
    }
}

TEST_CASE("speech tune: VARI, the pitch envelope, OCT and cents move the note sung, not the speed", "[speech][tune]")
{
    const auto speech = sung_speech(118.0, 1.0, -1.0);
    const double note = osc_frequency(60);
    const auto heard = [&](const Audio& out, double near) {
        return pitch_near(part(out, vowel_at + 4000, vowel_end - 4000), near);
    };
    const SamplerZone z = zone_of(speech, SpeechWords::phrase);
    for (const double vari : {0.5, 1.5, 2.0}) {
        CAPTURE(vari);
        Pool p(z, vari);
        p.on(60);
        p.render(all + 4800);
        CHECK(std::abs(cents_between(heard(p.out, note * vari), note * vari)) < 5.0);
        CHECK(p.ended >= static_cast<std::int64_t>(all)); // as long as ever
        CHECK(p.ended <= static_cast<std::int64_t>(all + 64));
    }
    SamplerZone tuned = z;
    tuned.osc.oct = 1;
    tuned.osc.cents = -40.0;
    CHECK(std::abs(cents_between(heard(play(tuned, 60, all), note * 2.0), note * 2.0) + 40.0) < 3.0);

    SamplerZone drop = zone_of(speech); // held
    drop.pitch_env.semitones = 12.0;
    drop.pitch_env.decay_seconds = 0.6;
    const Audio out = play(drop, 60, 144000);
    const double early = pitch_near(part(out, vowel_at + 600, vowel_at + 3000), note * 1.6, 1.25);
    CHECK(early > note * 1.2);
    CHECK(early < note * 2.0);
    CHECK(std::abs(cents_between(pitch_near(part(out, 110000, 144000), note), note)) < 5.0);
}

TEST_CASE("speech tune: GLIDE's legato note sings its own syllable, sliding from the last one's pitch", "[speech][tune]")
{
    const std::array vowels{pun::test::vowel_a, pun::test::vowel_i};
    const auto speech = sung_speech(118.0, 0.0, 0.0, vowels);
    Pool p(zone_of(speech));
    p.on(55);
    p.render(48000);
    CHECK_FALSE(p.pool.legato(0, p.zone, nullptr, 55, 67, 24000, 48000)); // a fresh note, then
    p.on(67, 1);
    p.off(55);
    // Issue #411: the slide waits at the old pitch through the hiss, for the
    // vowel, where it is heard: from the second vowel's first voiced frame.
    const auto voiced = speech->pitch().voiced()[1].from - static_cast<double>(speech->syllables()[1].start);
    const auto lead = static_cast<std::size_t>(std::lround(voiced * 2.0)); // 24 kHz speech, at 48 kHz
    CHECK(lead > 5000);
    CHECK(lead < 6000);
    std::int64_t left = -1;
    for (std::size_t s = 0; s < p.pool.voice_count(); ++s) {
        if (const VoiceInfo v = p.pool.info(s, SoundSlot::a); v.note == 67 && v.stage != AmpEnvelope::Stage::idle) {
            left = v.glide_left;
        }
    }
    CHECK(left == static_cast<std::int64_t>(lead) + 24000);
    p.render(72000);
    // Along the slide, linear in semitones over its TIME, then there. (The old
    // syllable's end is over by then.)
    const std::size_t from = 48000 + lead;
    for (const double along : {0.05, 0.25, 0.5, 0.75}) {
        CAPTURE(along);
        const double expected = osc_frequency(55.0 + 12.0 * along);
        const auto at = from + static_cast<std::size_t>(along * 24000.0);
        const auto heard = pitch_near(part(p.out, at - 1000, at + 1000), expected, 1.10);
        CHECK(std::abs(cents_between(heard, expected)) < 60.0);
    }
    const auto there = part(p.out, 84000, 120000);
    CHECK(std::abs(cents_between(pitch_near(there, osc_frequency(67)), osc_frequency(67))) < 2.0);
    // The next plain note doesn't slide.
    p.off(67);
    p.render(24000);
    const std::size_t at = p.out.size();
    p.on(55);
    p.render(all);
    const auto vowel = part(p.out, at + vowel_at + 1000, at + vowel_at + 8000);
    CHECK(std::abs(cents_between(pitch_near(vowel, osc_frequency(55)), osc_frequency(55))) < 5.0);
}

TEST_CASE("speech tune: the output doesn't depend on the block size", "[speech][tune][determinism]")
{
    const auto speech = sung_speech(118.0, 2.0, -2.0);
    const auto run = [&](std::uint32_t block) {
        SamplerZone z = zone_of(speech, SpeechWords::syllables, 80.0);
        z.b = sound_of(zone_of(speech, SpeechWords::phrase, 1000.0), SoundSlot::a);
        z.b.osc.cents = 30.0;
        z.fm.ratio = 2.0;
        z.fm.amount = 0.6;
        z.pitch_env.semitones = -5.0;
        z.pitch_env.decay_seconds = 0.2;
        z.amp.release_seconds = 0.05;
        Pool p(z);
        p.block = block;
        p.on(52);
        p.render(30000);
        (void)p.pool.legato(0, p.zone, nullptr, 52, 64, 9000, 30000);
        p.on(64);
        p.off(52);
        p.render(40000);
        p.off(64);
        p.render(20000);
        return p.out;
    };
    const Audio reference = run(512);
    CHECK(pun::test::peak(reference) > 0.1);
    CHECK((run(64) == reference));
    CHECK((run(37) == reference));
}

// Issue #422 (ADR 0434): BLEND in TUNE.
namespace {

SamplerZone blended(std::shared_ptr<const SpeechAudio> speech, double blend, SpeechWords words = SpeechWords::phrase)
{
    SamplerZone z = zone_of(std::move(speech), words);
    z.speech_controls.blend = blend;
    return z;
}

// The same speech with no pitch found: said as it is, never sung.
std::shared_ptr<const SpeechAudio> unsung(const SpeechAudio& speech)
{
    return SpeechAudio::make(speech.audio(),
                             std::vector<SpeechSyllable>(speech.syllables().begin(), speech.syllables().end()),
                             SpeechAudio::Pitch::none);
}

// ROBOT's BLEND at 100 %: the same reader's plain read, the hold the pitched
// speech's own (not the one an unpitched speech would get).
SamplerZone robot_plain(std::shared_ptr<const SpeechAudio> speech)
{
    SamplerZone z = zone_of(std::move(speech), SpeechWords::syllables, 0.0, SpeechMode::robot);
    z.speech_controls.blend = 1.0;
    return z;
}

double most_apart(std::span<const float> a, std::span<const float> b)
{
    double most = 0.0;
    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
        most = std::max(most, static_cast<double>(std::abs(a[i] - b[i])));
    }
    return most;
}

} // namespace

TEST_CASE("speech tune: BLEND goes from the note sung to the voice as it is said", "[speech][tune][blend]")
{
    // A flat voice at 118 Hz, sung at C5: the two pitches lie far apart.
    const auto speech = sung_speech(118.0, 0.0, 0.0);
    const double own = 118.0;
    const double note = osc_frequency(72);
    const Audio said = play(zone_of(unsung(*speech), SpeechWords::phrase), 72, all + 4800);
    const auto vowel = [&](const Audio& v) { return part(v, vowel_at + 4000, vowel_end - 4000); };
    // The voice's own harmonics that are no harmonic of the note, against the note's.
    const auto own_to_note_db = [&](std::span<const float> v) {
        double mine = 0.0;
        double sung = 0.0;
        for (int h = 1; h * own < 3000.0; ++h) {
            const double r = h * own / note;
            if (std::abs(r - std::round(r)) > 0.1) {
                mine += std::pow(dft_magnitude(v, rate, h * own), 2.0);
            }
        }
        for (int h = 1; h * note < 3000.0; ++h) {
            sung += std::pow(dft_magnitude(v, rate, h * note), 2.0);
        }
        return 10.0 * std::log10(mine / sung);
    };

    const Audio none = play(blended(speech, 0.0), 72, all + 4800);
    const Audio half = play(blended(speech, 0.5), 72, all + 4800);
    const Audio whole = play(blended(speech, 1.0), 72, all + 4800);
    // 0 %: the note alone. 100 %: the voice as it is said, frame for frame.
    CHECK(std::abs(cents_between(pitch_near(vowel(none), note), note)) < 2.0);
    CHECK(own_to_note_db(vowel(none)) < -20.0);
    CHECK(most_apart(whole, said) < 1.0e-5f);
    CHECK(pun::test::peak(said) > 0.1);
    CHECK(own_to_note_db(vowel(whole)) > 20.0);
    // 50 %: both, each well heard, about as loud as either end.
    CHECK(std::abs(own_to_note_db(vowel(half))) < 10.0);
    const double r0 = pun::test::rms(vowel(none));
    const double r1 = pun::test::rms(vowel(whole));
    const double rh = pun::test::rms(vowel(half));
    CHECK(rh > std::min(r0, r1) * 0.7);
    CHECK(rh < std::max(r0, r1) * 1.45);
    // The hisses are said as they are at every BLEND (as ROBOT's).
    const std::size_t hiss_to = vowel_at - 960;
    CHECK(most_apart(part(half, 0, hiss_to), part(said, 0, hiss_to)) < 1.0e-5f);
    CHECK(most_apart(part(none, 0, hiss_to), part(said, 0, hiss_to)) < 1.0e-5f);
}

TEST_CASE("speech tune: BLEND's plain voice holds and lets go as the sung one does", "[speech][tune][blend]")
{
    const auto speech = sung_speech(118.0, 1.0, -1.0);
    const auto held = [&](const SamplerZone& z) {
        Pool p(z);
        p.on(60);
        p.render(96000); // round the vowel's hold
        p.off(60);
        p.render(24000);
        return std::pair{p.out, p.ended};
    };
    const auto [said, said_end] = held(robot_plain(speech));
    const auto [whole, whole_end] = held(blended(speech, 1.0, SpeechWords::syllables));
    const auto [none, none_end] = held(blended(speech, 0.0, SpeechWords::syllables));
    CHECK(most_apart(whole, said) < 1.0e-5f);
    CHECK(whole_end == said_end);
    CHECK(whole_end == none_end);
    CHECK(pun::test::peak(part(whole, 96000 + 1500, 96000 + 4000)) > 0.02); // the closing hiss
}

TEST_CASE("speech tune: BLEND moved while a note sounds is followed, without a click", "[speech][tune][blend]")
{
    const auto speech = sung_speech(118.0, 0.0, 0.0);
    const Audio said = play(robot_plain(speech), 72, 96000);
    Pool p(blended(speech, 0.0, SpeechWords::syllables));
    p.on(72);
    p.render(48000);
    p.zone.speech_controls.blend = 1.0;
    p.follow();
    p.render(48000);
    // There after its glide: the voice as it is, round the hold at its own
    // speed. Not frame for frame: sung alone, the held vowel went through
    // slowly (issue #414), so the place in the hold is another.
    const auto after = part(p.out, 60000, 96000);
    CHECK(std::abs(cents_between(pitch_near(after, 118.0), 118.0)) < 5.0);
    CHECK(pun::test::dft_magnitude(after, rate, osc_frequency(72)) <
          0.05 * pun::test::dft_magnitude(after, rate, pitch_near(after, 118.0) * 4.0));
    CHECK(std::abs(20.0 * std::log10(pun::test::rms(after) / pun::test::rms(part(said, 60000, 96000)))) < 1.0);
    CHECK(most_apart(part(p.out, 40000, 48000), part(said, 40000, 48000)) > 0.01); // sung before
    // No step: from frame to frame it moves no more than the voice itself does.
    const auto steepest = [](std::span<const float> v) {
        double most = 0.0;
        for (std::size_t i = 1; i < v.size(); ++i) {
            most = std::max(most, static_cast<double>(std::abs(v[i] - v[i - 1])));
        }
        return most;
    };
    const double around = std::max(steepest(part(p.out, 36000, 47000)), steepest(part(p.out, 60000, 72000)));
    CHECK(steepest(part(p.out, 47000, 52000)) < around * 1.3);
    // And back: the sung voice alone again.
    p.zone.speech_controls.blend = 0.0;
    p.follow();
    p.render(48000);
    const auto late = part(p.out, 110000, 144000);
    CHECK(std::abs(cents_between(pitch_near(late, osc_frequency(72)), osc_frequency(72))) < 2.0);
}

TEST_CASE("speech tune: BLEND's output doesn't depend on the block size", "[speech][tune][blend][determinism]")
{
    const auto speech = sung_speech(118.0, 2.0, -2.0);
    const auto run = [&](std::uint32_t block) {
        SamplerZone z = blended(speech, 0.4, SpeechWords::syllables);
        z.fm.ratio = 2.0;
        z.fm.amount = 0.6;
        z.speech_controls.vibrato = 40.0;
        Pool p(z);
        p.block = block;
        p.on(55);
        p.render(30000);
        p.zone.speech_controls.blend = 0.8;
        p.follow();
        p.render(30000);
        p.off(55);
        p.render(20000);
        return p.out;
    };
    const Audio reference = run(512);
    CHECK(pun::test::peak(reference) > 0.1);
    CHECK((run(64) == reference));
    CHECK((run(37) == reference));
}

TEST_CASE("speech tune: singing doesn't allocate or lock on the audio thread", "[speech][tune][realtime][rt-guard]")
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
        const std::array vowels{pun::test::vowel_a, pun::test::vowel_i};
        auto snapshot = std::make_unique<ProjectSnapshot>();
        snapshot->zone = zone_of(sung_speech(118.0, 2.0, -2.0, vowels), SpeechWords::syllables, 60.0);
        snapshot->zone.b = sound_of(zone_of(sung_speech(210.0), SpeechWords::phrase), SoundSlot::a);
        snapshot->zone.fm.amount = 0.5;
        snapshot->zone.pitch_env.semitones = 7.0;
        engine.publish(0, std::move(snapshot));
        Audio left(512);
        Audio right(512);
        double loudest = 0.0;
        for (int round = 0; round < 40; ++round) {
            const auto key = static_cast<std::uint8_t>(40 + (round / 2 * 7) % 60);
            REQUIRE(engine.push_command(round % 2 == 0 ? Command::make_note_on(key, 0.8f) : Command::make_note_off(key)));
            for (int i = 0; i < 12; ++i) {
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

TEST_CASE("speech tune: BLEND doesn't allocate or lock on the audio thread", "[speech][tune][blend][realtime][rt-guard]")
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
        const std::array vowels{pun::test::vowel_a, pun::test::vowel_i};
        const auto speech = sung_speech(118.0, 2.0, -2.0, vowels);
        Audio left(512);
        Audio right(512);
        double loudest = 0.0;
        for (int round = 0; round < 40; ++round) {
            if (round % 4 == 0) { // BLEND moved while notes sound
                auto snapshot = std::make_unique<ProjectSnapshot>();
                snapshot->zone = zone_of(speech, SpeechWords::syllables, 60.0);
                snapshot->zone.speech_controls.blend = static_cast<double>(round % 12) / 8.0;
                snapshot->zone.speech_controls.vibrato = 30.0;
                snapshot->zone.fm.amount = 0.5;
                engine.publish(0, std::move(snapshot));
            }
            const auto key = static_cast<std::uint8_t>(40 + (round / 2 * 7) % 60);
            REQUIRE(engine.push_command(round % 2 == 0 ? Command::make_note_on(key, 0.8f) : Command::make_note_off(key)));
            for (int i = 0; i < 12; ++i) {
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
