// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPEECH, MODE ROBOT (issue #352, ADR 0374), with a synthetic voice
// (support/test_speech.hpp, sung_speech: a hiss, a vowel of known pitch and
// formants, a hiss): the carrier's pitch and level over the range; the
// speech's formants, gaps and hisses followed; BANDS, SHIFT and BLEND, also
// moved while a note sounds; chords; the track's other sound as the carrier;
// a held vowel; VARI, the pitch envelope, OCT, cents, GLIDE and FM; stealing
// and PANIC; the blocks; the audio-thread guard. The real voice:
// speech_render_test.cpp.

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
#include <functional>
#include <memory>
#include <numbers>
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

SamplerZone zone_of(std::shared_ptr<const SpeechAudio> speech, SpeechWords words = SpeechWords::syllables)
{
    SamplerZone z;
    SpeechSettings s = speech_settings("x", words);
    s.mode = SpeechMode::robot;
    z.speech = SpeechSound::make(s, {{"x", std::move(speech)}});
    z.amp = pun::test::instant_envelope();
    return z;
}

struct Pool {
    VoicePool pool;
    SamplerZone zone;
    Audio out;
    std::uint32_t block = 64;

    explicit Pool(SamplerZone z, double vari = 1.0, std::size_t voices = 8) : pool(voices, 4, 1), zone(std::move(z))
    {
        pool.prepare(rate);
        follow();
        pool.set_vari(vari);
    }
    void follow()
    {
        pool.set_balance(zone);
        pool.set_envelope(zone);
        pool.set_loop(zone);
        pool.set_filter(zone);
        pool.set_osc(zone);
        pool.set_speech(zone);
        pool.set_fm(zone);
        pool.set_pitch_env(zone);
    }
    KeySource on(int note, std::uint32_t syllable = 0, float velocity = 1.0f)
    {
        return pool.note_on(0, zone, false, nullptr, nullptr, nullptr, static_cast<std::uint8_t>(note), velocity,
                            static_cast<std::int64_t>(out.size()), SpeechNote{0, syllable});
    }
    void off(int note) { pool.note_off(static_cast<std::uint8_t>(note), static_cast<std::int64_t>(out.size())); }
    void render(std::size_t frames)
    {
        const std::size_t to = out.size() + frames;
        while (out.size() < to) {
            const std::size_t at = out.size();
            const std::size_t n = std::min<std::size_t>(block, to - at);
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
    (void)p.on(note);
    REQUIRE(p.pool.active_voices() == 1);
    p.render(frames);
    return p.out;
}

double db(double ratio) { return 20.0 * std::log10(std::max(ratio, 1.0e-9)); }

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

// The energy between the harmonics to theirs, in dB.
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

// The part of the harmonics' energy in [low, high) Hz.
double share(std::span<const float> v, double hz, double low, double high)
{
    double in = 0.0;
    double sum = 0.0;
    for (int h = 1; h * hz < 9000.0; ++h) {
        const double e = std::pow(dft_magnitude(v, rate, h * hz), 2.0);
        sum += e;
        in += h * hz >= low && h * hz < high ? e : 0.0;
    }
    return in / sum;
}
// The middle of their energy, in Hz.
double brightness(std::span<const float> v, double hz)
{
    double sum = 0.0;
    double at = 0.0;
    for (int h = 1; h * hz < 9000.0; ++h) {
        const double e = std::pow(dft_magnitude(v, rate, h * hz), 2.0);
        sum += e;
        at += e * h * hz;
    }
    return at / sum;
}

// The roughest millisecond: the RMS of a fourth difference, which a click has
// and these voices (nothing above 10 kHz) hardly.
double roughest(std::span<const float> v)
{
    double most = 0.0;
    for (std::size_t at = 4; at + 48 <= v.size(); at += 48) {
        double sum = 0.0;
        for (std::size_t i = at; i < at + 48; ++i) {
            const double d = static_cast<double>(v[i]) - 4.0 * static_cast<double>(v[i - 1]) +
                             6.0 * static_cast<double>(v[i - 2]) - 4.0 * static_cast<double>(v[i - 3]) +
                             static_cast<double>(v[i - 4]);
            sum += d * d;
        }
        most = std::max(most, std::sqrt(sum / 48.0));
    }
    return most;
}

constexpr std::size_t vowel_at = static_cast<std::size_t>(pun::test::sung_vowel_from) * 2;
constexpr std::size_t vowel_end = static_cast<std::size_t>(pun::test::sung_vowel_to) * 2;
constexpr std::size_t whole = static_cast<std::size_t>(pun::test::sung_frames) * 2;

std::span<const float> held(const Audio& v) { return part(v, 40000, 88000); }

} // namespace

TEST_CASE("speech robot: a held vowel is on the note, as loud everywhere, whatever the voice's pitch", "[speech][robot]")
{
    for (const double hz : {110.0, 220.0}) {
        const auto speech = sung_speech(hz, 2.0, -2.0); // its own melody isn't heard
        double least = 1.0;
        double most = 0.0;
        for (int key = 36; key <= 96; key += 3) {
            CAPTURE(hz, key);
            const double note = osc_frequency(key);
            const Audio out = play(zone_of(speech), key, 88000);
            CHECK(std::abs(cents_between(pitch_near(held(out), note), note)) < 1.0);
            CHECK(between_db(held(out), note) < -25.0);
            CHECK(pun::test::peak(out) < 0.7);
            if (key >= 48 && key <= 84) { // C2 to C5
                const double level = pun::test::rms(held(out));
                least = std::min(least, level);
                most = std::max(most, level);
            }
        }
        CAPTURE(db(least), db(most));
        CHECK(db(most / least) < 5.0);
        CHECK(std::sqrt(most * least) == Approx(0.13).epsilon(0.35)); // the voice's
    }
}

TEST_CASE("speech robot: the speech's bands come through: formants, gaps and hisses", "[speech][robot]")
{
    const std::array vowels{pun::test::vowel_a, pun::test::vowel_i};
    const auto speech = sung_speech(118.0, 1.0, -1.0, vowels);
    SamplerZone z = zone_of(speech, SpeechWords::phrase);
    const double note = osc_frequency(45);
    const Audio out = play(z, 45, 2 * whole);
    const auto a = part(out, vowel_at + 3000, vowel_end - 3000);
    const auto i = part(out, whole + vowel_at + 3000, whole + vowel_end - 3000);
    // "a": 750, 1250, 2600 Hz; "i": 300, 2250, 2950 Hz.
    CHECK(share(a, note, 600.0, 1450.0) > 0.6);
    CHECK(share(i, note, 600.0, 1450.0) < 0.1);
    CHECK(share(i, note, 150.0, 500.0) > 0.5);
    CHECK(share(a, note, 150.0, 500.0) < 0.2);

    // BLEND at its end is the voice as it is: what the bands are measured against.
    z.speech_controls.blend = 1.0;
    const Audio plain = play(z, 45, 2 * whole);
    // The hisses are said as they are, as loud.
    for (const std::size_t from : {std::size_t{800}, whole + 800}) {
        const double wanted = pun::test::rms(part(plain, from, from + 3200));
        CHECK(pun::test::rms(part(out, from, from + 3200)) == Approx(wanted).epsilon(0.05));
        CHECK(wanted > 0.02);
    }
    // The gap between a hiss and the vowel stays one, and the level follows
    // every 20 ms, with no tail after the vowel.
    CHECK(pun::test::rms(part(out, 4900, 5200)) < 0.1 * pun::test::rms(a));
    CHECK(pun::test::rms(part(out, vowel_end + 300, vowel_end + 600)) < 0.1 * pun::test::rms(a));
    for (std::size_t at = vowel_at + 960; at + 1920 < vowel_end; at += 960) {
        const double wanted = pun::test::rms(part(plain, at, at + 960));
        const double got = pun::test::rms(part(out, at, at + 960));
        CAPTURE(at, wanted, got);
        CHECK(std::abs(db(got / wanted)) < 4.0);
    }
    // PHRASE ends when the text does.
    const Audio after = play(zone_of(speech, SpeechWords::phrase), 45, 2 * whole + 4800);
    CHECK(pun::test::all_zero(part(after, 2 * whole + 64, 2 * whole + 4800)));
}

TEST_CASE("speech robot: SHIFT moves the formants, not the pitch", "[speech][robot]")
{
    SamplerZone z = zone_of(sung_speech(118.0));
    const double note = osc_frequency(45);
    double last = 0.0;
    double middle = 0.0;
    for (const double shift : {-12.0, -6.0, 0.0, 6.0, 12.0}) {
        CAPTURE(shift);
        z.speech_controls.shift = shift;
        const Audio out = play(z, 45, 88000);
        CHECK(std::abs(cents_between(pitch_near(held(out), note), note)) < 1.0);
        const double bright = brightness(held(out), note);
        CHECK(bright > last * 1.2);
        last = bright;
        middle = shift == 0.0 ? bright : middle;
        // Its first two formants (750 and 1250 Hz), moved.
        const double up = std::exp2(shift / 12.0);
        CHECK(share(held(out), note, 600.0 * up, 1450.0 * up) > 0.55);
    }
    CHECK(last > middle * 1.7);
}

TEST_CASE("speech robot: BANDS splits the speech finer or coarser", "[speech][robot]")
{
    // How much sound is left in the hole between the "i"'s formants (300 and 2250 Hz).
    const auto speech = sung_speech(118.0, 0.0, 0.0, {&pun::test::vowel_i, 1});
    const auto hole = [&](int bands) {
        SamplerZone z = zone_of(speech);
        z.speech_controls.bands = bands;
        const Audio out = play(z, 45, 88000);
        CHECK(pun::test::rms(held(out)) > 0.05);
        return share(held(out), osc_frequency(45), 500.0, 1300.0);
    };
    const double fine = hole(32);
    const double usual = hole(SpeechControls{}.bands);
    const double coarse = hole(8);
    CAPTURE(fine, usual, coarse);
    CHECK(fine < 0.03);
    CHECK(usual < 0.06);
    CHECK(coarse > 2.0 * fine);
}

TEST_CASE("speech robot: BLEND's ends are the vocoder alone and the voice alone", "[speech][robot]")
{
    const auto speech = sung_speech(118.0);
    SamplerZone z = zone_of(speech, SpeechWords::phrase);
    const auto vowel = [](const Audio& v) { return part(v, vowel_at + 2000, vowel_end - 2000); };
    const double note = osc_frequency(62); // no harmonic of 118 Hz near its first ones
    const auto tone = [&](const Audio& v) { return dft_magnitude(vowel(v), rate, 3.0 * note); };
    const auto own = [&](const Audio& v) { return dft_magnitude(vowel(v), rate, 6.0 * 118.0); };
    const Audio robot = play(z, 62, whole);
    z.speech_controls.blend = 1.0;
    const Audio voice = play(z, 62, whole);
    z.speech_controls.blend = 0.5;
    const Audio both = play(z, 62, whole);
    CHECK(own(robot) < 0.02 * own(voice));
    CHECK(tone(voice) < 0.05 * tone(robot));
    // The voice alone is the speech, frame by frame (here at twice its rate).
    const float* said = speech->sample().channel(0);
    double off = 0.0;
    for (std::size_t i = 400; i + 600 < whole; i += 2) {
        off = std::max(off, static_cast<double>(std::abs(voice[i] - said[i / 2])));
    }
    CHECK(off < 2.0e-3);
    // Half-way both are 3 dB down.
    CHECK(tone(both) == Approx(tone(robot) * std::sqrt(0.5)).epsilon(0.1));
    CHECK(own(both) == Approx(own(voice) * std::sqrt(0.5)).epsilon(0.1));
}

TEST_CASE("speech robot: each note of a chord has its own carrier", "[speech][robot]")
{
    const SamplerZone z = zone_of(sung_speech(118.0));
    Pool chord(z);
    Audio apart(88000, 0.0f);
    for (const int key : {48, 55, 63}) {
        REQUIRE(chord.on(key) == KeySource::speech);
        const Audio one = play(z, key, 88000);
        std::transform(apart.begin(), apart.end(), one.begin(), apart.begin(), std::plus<>());
    }
    chord.render(88000);
    double off = 0.0;
    for (std::size_t i = 0; i < apart.size(); ++i) {
        off = std::max(off, static_cast<double>(std::abs(apart[i] - chord.out[i])));
    }
    CHECK(off < 1.0e-5);
    for (const int key : {48, 55, 63}) {
        CAPTURE(key);
        const double third = 5.0 * osc_frequency(key);
        CHECK(std::abs(cents_between(pun::test::peak_frequency(held(chord.out), rate, third * 0.99, third * 1.01), third)) < 2.0);
    }
    CHECK(pun::test::peak(chord.out) < 1.2);
}

TEST_CASE("speech robot: the track's other sound is the carrier, and isn't heard itself", "[speech][robot]")
{
    const auto speech = sung_speech(118.0);
    const double note = osc_frequency(45);

    // B a SQUARE, an octave up: only odd harmonics of that note. The balance does nothing.
    SamplerZone z = zone_of(speech);
    z.b.osc.wave = OscWave::square;
    z.b_offset_semitones = 12;
    const Audio square = play(z, 45, 88000);
    CHECK(std::abs(cents_between(pitch_near(held(square), 2.0 * note), 2.0 * note)) < 1.0);
    CHECK(between_db(held(square), 2.0 * note) < -30.0);
    CHECK(dft_magnitude(held(square), rate, 4.0 * note) < 0.05 * dft_magnitude(held(square), rate, 6.0 * note));
    CHECK(share(held(square), 2.0 * note, 600.0, 1450.0) > 0.6); // the "a"
    z.balance = 0.1f;
    CHECK((play(z, 45, 88000) == square));
    // Silent where the speech is (15 ms before the vowel).
    CHECK(pun::test::rms(part(square, 4900, 5200)) < 0.1 * pun::test::rms(held(square)));

    // The other way round: A the oscillator, B the speech.
    SamplerZone back;
    back.osc.wave = OscWave::square;
    back.osc.oct = 1;
    back.b = sound_of(zone_of(speech), SoundSlot::a);
    back.amp = pun::test::instant_envelope();
    const Audio other = play(back, 45, 88000);
    CHECK(std::abs(cents_between(pitch_near(held(other), 2.0 * note), 2.0 * note)) < 1.0);
    CHECK(db(pun::test::rms(held(other)) / pun::test::rms(held(square))) == Approx(0.0).margin(0.2));

    // A quiet, dull sample carries the words as well, at its own pitch, and
    // as loud: 220 Hz, 40 dB down, played on its root.
    Audio dull(48000);
    for (std::size_t i = 0; i < dull.size(); ++i) {
        double s = 0.0;
        for (int h = 1; h <= 40; ++h) {
            s += std::sin(2.0 * std::numbers::pi * 220.0 * h * static_cast<double>(i) / rate) / (h * h);
        }
        dull[i] = static_cast<float>(0.01 * s);
    }
    SamplerZone s = zone_of(speech);
    s.b.sample = Sample::make_mono(rate, dull);
    s.b.root_key = 45;
    const Audio sampled = play(s, 45, 60000);
    CHECK(std::abs(cents_between(pitch_near(part(sampled, 30000, 46000), 220.0), 220.0)) < 1.0);
    CHECK(share(part(sampled, 24000, 46000), 220.0, 600.0, 1450.0) > 0.6);
    CHECK(pun::test::rms(part(sampled, 24000, 46000)) == Approx(0.13).epsilon(0.4));
    // The sample has ended: so has what it carried.
    CHECK(pun::test::peak(part(sampled, 50000, 60000)) < 1.0e-3);

    // A sound with nothing on the note (no copy of the key yet): the saw, so
    // the words aren't lost.
    const Audio alone = play(zone_of(speech), 52, 48000);
    CHECK((play(s, 52, 48000) == alone));
    // Two SPEECH sounds don't carry each other: each has its saw, at the balance.
    SamplerZone two = zone_of(speech);
    two.b = sound_of(zone_of(speech), SoundSlot::a);
    const Audio pair = play(two, 52, 48000);
    CHECK(pun::test::rms(part(pair, 30000, 48000)) ==
          Approx(std::sqrt(2.0) * pun::test::rms(part(alone, 30000, 48000))).epsilon(0.05));
}

TEST_CASE("speech robot: a vowel held long is steady; let go, its closing hiss is said", "[speech][robot]")
{
    const auto speech = sung_speech(118.0, 1.0, -1.0);
    for (const bool carried : {false, true}) {
        for (const int key : {45, 48, 60, 79}) {
            CAPTURE(carried, key);
            SamplerZone z = zone_of(speech);
            z.b.osc.wave = carried ? OscWave::saw : OscWave::none;
            z.amp.release_seconds = 0.05;
            Pool p(z);
            (void)p.on(key);
            p.render(240000); // 5 s
            double least = 1.0;
            double most = 0.0;
            for (std::size_t at = 48000; at + 1920 <= p.out.size(); at += 960) {
                const double r = pun::test::rms(part(p.out, at, at + 1920));
                least = std::min(least, r);
                most = std::max(most, r);
            }
            CAPTURE(least, most);
            CHECK(most < least * 1.1);
            p.off(key);
            p.render(24000);
            CHECK(pun::test::peak(part(p.out, 240000 + 1500, 240000 + 4000)) > 0.02);
            CHECK(p.pool.active_voices() == 0);
            CHECK(pun::test::all_zero(part(p.out, 240000 + 6000, p.out.size())));
        }
    }
}

TEST_CASE("speech robot: BANDS, SHIFT and BLEND follow at once, without a click", "[speech][robot]")
{
    const auto speech = sung_speech(118.0);
    for (int which = 0; which < 3; ++which) {
        CAPTURE(which);
        const auto set = [which](Pool& p, bool there) {
            SpeechControls& c = p.zone.speech_controls;
            if (which == 0) {
                c.bands = there ? 8 : 32;
            } else if (which == 1) {
                c.shift = there ? 12.0 : -12.0;
            } else {
                c.blend = there ? 1.0 : 0.0;
            }
            p.follow();
        };
        // As rough as either setting is by itself, no more.
        double steady = 0.0;
        for (const bool there : {false, true}) {
            Pool still(zone_of(speech));
            set(still, there);
            (void)still.on(48);
            still.render(72000);
            steady = std::max(steady, roughest(part(still.out, 36000, 72000)));
        }
        Pool p(zone_of(speech));
        set(p, false);
        (void)p.on(48);
        p.render(36000);
        for (int i = 0; i < 12; ++i) {
            set(p, i % 2 == 0);
            p.render(3000);
        }
        const double moved = roughest(part(p.out, 36000, 72000));
        CAPTURE(steady, moved);
        CHECK(moved < steady * 1.4);
        // And it arrives: as a note played so from its start.
        set(p, true);
        p.render(40000);
        Pool still(zone_of(speech));
        set(still, true);
        (void)still.on(48);
        still.render(112000);
        CHECK(db(pun::test::rms(part(p.out, 80000, 112000)) / pun::test::rms(part(still.out, 80000, 112000))) ==
              Approx(0.0).margin(0.1));
    }
}

TEST_CASE("speech robot: VARI, the pitch envelope, OCT and cents move the carrier, not the speed or the formants",
          "[speech][robot]")
{
    const auto speech = sung_speech(118.0);
    const double note = osc_frequency(48);
    const auto vowel = [](const Audio& v) { return part(v, vowel_at + 4000, vowel_end - 2000); };
    const SamplerZone z = zone_of(speech, SpeechWords::phrase);
    for (const double vari : {0.5, 1.5, 2.0}) {
        for (const bool carried : {false, true}) {
            CAPTURE(vari, carried);
            SamplerZone c = z;
            c.b.osc.wave = carried ? OscWave::saw : OscWave::none;
            const Audio out = play(c, 48, whole + 4800, vari);
            CHECK(std::abs(cents_between(pitch_near(vowel(out), note * vari), note * vari)) < 3.0);
            CHECK(share(vowel(out), note * vari, 600.0, 1450.0) > 0.55);
            CHECK(pun::test::peak(part(out, whole - 2400, whole - 480)) > 0.02); // as long as ever
            CHECK(pun::test::all_zero(part(out, whole + 64, whole + 4800)));
        }
    }
    SamplerZone tuned = z;
    tuned.osc.oct = 1;
    tuned.osc.cents = -40.0;
    CHECK(std::abs(cents_between(pitch_near(vowel(play(tuned, 48, whole)), note * 2.0), note * 2.0) + 40.0) < 2.0);

    SamplerZone drop = zone_of(speech);
    drop.pitch_env.semitones = 12.0;
    drop.pitch_env.decay_seconds = 0.6;
    const Audio out = play(drop, 48, 144000);
    CHECK(pitch_near(part(out, vowel_at + 600, vowel_at + 3000), note * 1.6, 1.25) > note * 1.2);
    CHECK(std::abs(cents_between(pitch_near(part(out, 110000, 144000), note), note)) < 3.0);

    // FM moves the saw's phase: sidebands between its harmonics.
    SamplerZone fm = zone_of(speech);
    fm.fm.ratio = 1.5;
    fm.fm.amount = 1.5;
    fm.fm.envelope = pun::test::instant_envelope();
    CHECK(between_db(held(play(fm, 48, 88000)), note) > -15.0);
}

TEST_CASE("speech robot: GLIDE's legato note says its own syllable, its carrier sliding from the last one's pitch",
          "[speech][robot]")
{
    const std::array vowels{pun::test::vowel_a, pun::test::vowel_i};
    const auto speech = sung_speech(118.0, 0.0, 0.0, vowels);
    // Issue #411: the slide waits through the hiss for the vowel (its first
    // voiced frame, at 48 kHz), as in TUNE.
    const auto lead = static_cast<std::size_t>(
        std::lround((speech->pitch().voiced()[1].from - static_cast<double>(speech->syllables()[1].start)) * 2.0));
    CHECK(lead > 5000);
    for (const bool carried : {false, true}) {
        CAPTURE(carried);
        SamplerZone z = zone_of(speech);
        z.b.osc.wave = carried ? OscWave::saw : OscWave::none;
        Pool p(z);
        (void)p.on(43);
        p.render(48000);
        CHECK_FALSE(p.pool.legato(0, p.zone, nullptr, 43, 55, 24000, 48000)); // a fresh note, then
        (void)p.on(55, 1);
        p.off(43);
        for (std::size_t s = 0; s < p.pool.voice_count(); ++s) {
            for (const SoundSlot layer : {SoundSlot::a, SoundSlot::b}) {
                if (const VoiceInfo v = p.pool.info(s, layer); v.note == 55 && v.stage != AmpEnvelope::Stage::idle) {
                    CHECK(v.glide_left == static_cast<std::int64_t>(lead) + 24000); // the speech, and its carrier
                }
            }
        }
        p.render(72000);
        const auto half = pitch_near(part(p.out, 48000 + lead + 11000, 48000 + lead + 13000), osc_frequency(49), 1.10);
        CHECK(std::abs(cents_between(half, osc_frequency(49))) < 80.0);
        const auto there = part(p.out, 84000, 120000);
        CHECK(std::abs(cents_between(pitch_near(there, osc_frequency(55)), osc_frequency(55))) < 2.0);
        CHECK(share(there, osc_frequency(55), 600.0, 1450.0) < 0.15); // the "i"
    }
}

TEST_CASE("speech robot: a stolen, a panicked and a released note take their carrier with them", "[speech][robot]")
{
    SamplerZone z = zone_of(sung_speech(118.0));
    z.b.osc.wave = OscWave::saw;
    z.amp.release_seconds = 0.1;
    Pool p(z, 1.0, 2);
    (void)p.on(48);
    (void)p.on(52);
    p.render(40000);
    const double before = roughest(part(p.out, 30000, 40000));
    (void)p.on(55, 0, 0.5f); // the first goes, over 1 ms
    p.render(2000);
    CHECK(p.pool.active_voices() == 2);
    CHECK(roughest(part(p.out, 39000, 40200)) < before * 3.0);
    p.pool.release_all(static_cast<std::int64_t>(p.out.size()), 480);
    p.render(1000);
    CHECK(p.pool.active_voices() == 0);
    CHECK(pun::test::all_zero(part(p.out, 42000 + 500, 43000)));
    for (std::size_t s = 0; s < 6; ++s) {
        CHECK(p.pool.info(s, SoundSlot::b).stage == AmpEnvelope::Stage::idle);
    }
    // A key let go before the vowel's hold: the release ends both.
    (void)p.on(48);
    p.render(8000);
    CHECK(p.pool.active_voices() == 1);
    p.off(48);
    p.render(5000);
    CHECK(p.pool.active_voices() == 0);
}

TEST_CASE("speech robot: the output doesn't depend on the block size", "[speech][robot][determinism]")
{
    const auto speech = sung_speech(118.0, 2.0, -2.0);
    for (const bool carried : {false, true}) {
        CAPTURE(carried);
        const auto run = [&](std::uint32_t block) {
            SamplerZone z = zone_of(speech);
            if (carried) {
                z.b.osc.wave = OscWave::square;
            } else {
                z.b = sound_of(zone_of(speech, SpeechWords::phrase), SoundSlot::a);
                z.b.speech_controls.shift = 5.0;
            }
            z.speech_controls.blend = 0.3;
            z.speech_controls.bands = 13;
            z.fm.ratio = 2.0;
            z.fm.amount = 0.6;
            z.pitch_env.semitones = -5.0;
            z.pitch_env.decay_seconds = 0.2;
            z.amp.release_seconds = 0.05;
            Pool p(z);
            p.block = block;
            (void)p.on(52);
            p.render(30000);
            (void)p.pool.legato(0, p.zone, nullptr, 52, 64, 9000, 30000);
            (void)p.on(64);
            p.off(52);
            p.zone.speech_controls.bands = 30;
            p.zone.speech_controls.blend = 0.0;
            p.follow();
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
}

TEST_CASE("speech robot: it doesn't allocate or lock on the audio thread", "[speech][robot][realtime][rt-guard]")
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
            if (round % 8 == 0) { // its saw, then an oscillator; other settings
                auto snapshot = std::make_unique<ProjectSnapshot>();
                snapshot->zone = zone_of(speech);
                snapshot->zone.b.osc.wave = round % 16 == 0 ? OscWave::none : OscWave::saw;
                snapshot->zone.speech_controls.bands = 8 + round / 2;
                snapshot->zone.speech_controls.blend = round % 16 == 0 ? 0.0 : 0.5;
                snapshot->zone.fm.amount = 0.5;
                snapshot->zone.pitch_env.semitones = 7.0;
                engine.publish(0, std::move(snapshot));
            }
            const auto key = static_cast<std::uint8_t>(40 + (round / 2 * 7) % 40);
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
