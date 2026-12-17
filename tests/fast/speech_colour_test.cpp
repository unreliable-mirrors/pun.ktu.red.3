// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPEECH, MODE TUNE: the voice colour (issue #417, ADR 0433 decision 7):
// BRIGHT and BREATH, sung by the synthetic voice of support/test_speech.hpp
// (a hiss, a vowel, a closing hiss). BRIGHT: the 3 kHz band rises on the
// vowel and the hiss is untouched, a live change followed, 0 nothing at all.
// BREATH: before a note after a rest (live at the note; a clip's ahead of
// it), none between notes close together, the same every time. ROBOT
// ignores both; the audio-thread guard.

#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"
#include "support/test_speech.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/speech_colour.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

using namespace pun::engine;
using pun::test::speech_settings;
using pun::test::sung_speech;

namespace {

constexpr double rate = 48000.0;
using Audio = std::vector<float>;

constexpr std::size_t ms(double m)
{
    return static_cast<std::size_t>(m * 48.0);
}

SamplerZone zone_of(const SpeechControls& c, SpeechMode mode = SpeechMode::tune)
{
    SamplerZone z;
    SpeechSettings s = speech_settings("x");
    s.mode = mode;
    z.speech = SpeechSound::make(s, {{"x", sung_speech(118.0)}});
    z.speech_controls = c;
    z.amp = pun::test::instant_envelope();
    return z;
}

SpeechControls with(double bright, double breath)
{
    SpeechControls c;
    c.bright = bright;
    c.breath = breath;
    return c;
}

struct Pool {
    VoicePool pool{8, 4, 1};
    SamplerZone zone;
    Audio out;
    std::uint32_t block = 64;

    explicit Pool(SamplerZone z) : zone(std::move(z))
    {
        pool.prepare(rate);
        follow();
        pool.set_vari(1.0);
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
    [[nodiscard]] std::int64_t now() const { return static_cast<std::int64_t>(out.size()); }
    void on(int note) { (void)pool.note_on(0, zone, false, nullptr, nullptr, nullptr, static_cast<std::uint8_t>(note), 1.0f, now(), SpeechNote{0, 0}); }
    void off(int note) { pool.note_off(static_cast<std::uint8_t>(note), now()); }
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

std::span<const float> part(const Audio& v, std::size_t from, std::size_t to)
{
    return std::span(v).subspan(from, to - from);
}

// The energy of `v` in a band round `hz` (a band-pass, Q 2, run from the
// window's start).
double band(std::span<const float> v, double hz)
{
    const BiquadCoeffs c = BiquadCoeffs::band(hz, 2.0, rate);
    BiquadState s;
    double sum = 0.0;
    for (const float x : v) {
        const float y = s.run(c, x);
        sum += static_cast<double>(y) * y;
    }
    return sum;
}

Audio minus(const Audio& a, const Audio& b)
{
    REQUIRE(a.size() == b.size());
    Audio d(a.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        d[i] = a[i] - b[i];
    }
    return d;
}

bool silent(std::span<const float> v)
{
    return std::all_of(v.begin(), v.end(), [](float x) { return x == 0.0f; });
}

// A held note: the hiss (0-100 ms), the vowel from 115 ms on.
Audio held_note(const SpeechControls& c, SpeechMode mode = SpeechMode::tune)
{
    Pool p(zone_of(c, mode));
    p.on(52);
    p.render(ms(500));
    p.off(52);
    p.render(ms(300));
    return p.out;
}

} // namespace

TEST_CASE("speech colour: BRIGHT's mix, nothing at all at 0", "[speech][tune][colour]")
{
    const BrightEq eq = BrightEq::at(rate, 16);
    SpeechBright b;
    std::uint32_t seed = 7;
    for (int block = 0; block < 100; ++block) {
        b.aim(eq, 0.0, block % 3 == 0 ? 1.0f : 0.4f, 16);
        for (int i = 0; i < 16; ++i) {
            const float x = BreathFilters::white(seed);
            CHECK(b.run(eq, x) == x);
        }
    }
    // At 100 % on a vowel: a 3 kHz sine 6 dB up, a 300 Hz one hardly moved.
    const auto gain_at = [&](double hz) {
        SpeechBright on;
        double in = 0.0;
        double out = 0.0;
        for (int i = 0; i < 48000; ++i) {
            if (i % 16 == 0) {
                on.aim(eq, 1.0, 1.0f, 16);
            }
            const auto x = static_cast<float>(std::sin(2.0 * std::numbers::pi * hz * i / rate));
            const float y = on.run(eq, x);
            if (i >= 24000) {
                in += static_cast<double>(x) * x;
                out += static_cast<double>(y) * y;
            }
        }
        return 10.0 * std::log10(out / in);
    };
    CHECK(std::abs(gain_at(3000.0) - 6.0) < 0.3);
    CHECK(std::abs(gain_at(300.0)) < 0.5);
}

TEST_CASE("speech colour: BRIGHT lifts the vowel's 3 kHz, not the hiss", "[speech][tune][colour]")
{
    const Audio plain = held_note(with(0.0, 0.0));
    const Audio bright = held_note(with(1.0, 0.0));
    REQUIRE(pun::test::peak(plain) > 0.05);
    // The hiss before the vowel: to the bit.
    CHECK((std::vector<float>(bright.begin(), bright.begin() + ms(110)) ==
           std::vector<float>(plain.begin(), plain.begin() + ms(110))));
    // In the vowel: the band round 3 kHz up (+6 dB at its middle; at least
    // +3 dB over the band), the low band hardly.
    const auto vowel_plain = part(plain, ms(200), ms(480));
    const auto vowel_bright = part(bright, ms(200), ms(480));
    const double up = 10.0 * std::log10(band(vowel_bright, 3000.0) / band(vowel_plain, 3000.0));
    const double low = 10.0 * std::log10(band(vowel_bright, 400.0) / band(vowel_plain, 400.0));
    INFO("3 kHz " << up << " dB, 400 Hz " << low << " dB");
    CHECK(up > 3.0);
    CHECK(up < 7.0);
    CHECK(std::abs(low) < 1.0);
    // Half: about half the lift in dB.
    const Audio half = held_note(with(0.5, 0.0));
    const double mid = 10.0 * std::log10(band(part(half, ms(200), ms(480)), 3000.0) / band(vowel_plain, 3000.0));
    CHECK(mid > 1.5);
    CHECK(mid < up - 1.0);
}

TEST_CASE("speech colour: BRIGHT follows a live change", "[speech][tune][colour]")
{
    const auto run = [](bool change) {
        Pool p(zone_of(with(0.0, 0.0)));
        p.on(52);
        p.render(ms(250));
        if (change) {
            p.zone.speech_controls.bright = 1.0;
            p.follow();
        }
        p.render(ms(250));
        return p.out;
    };
    const Audio plain = run(false);
    const Audio changed = run(true);
    CHECK((std::vector<float>(changed.begin(), changed.begin() + ms(250)) ==
           std::vector<float>(plain.begin(), plain.begin() + ms(250))));
    const double up = 10.0 * std::log10(band(part(changed, ms(350), ms(490)), 3000.0) /
                                        band(part(plain, ms(350), ms(490)), 3000.0));
    CHECK(up > 3.0);
}

TEST_CASE("speech colour: BREATH live, from a note after a rest; none between notes close together",
          "[speech][tune][colour][breath]")
{
    const auto run = [](double breath) {
        Pool p(zone_of(with(0.0, breath)));
        p.on(52); // the first: after a rest
        p.render(ms(200));
        p.off(52);
        p.render(ms(100));
        p.on(55); // 100 ms on: none
        p.render(ms(100));
        p.on(59); // a chord's, held: none
        p.render(ms(200));
        p.off(55);
        p.off(59);
        p.render(ms(500));
        p.on(52); // 500 ms on: one
        p.render(ms(400));
        p.off(52);
        p.render(ms(300));
        return p.out;
    };
    const Audio plain = run(0.0);
    const Audio breathed = run(1.0);
    REQUIRE(pun::test::peak(plain) > 0.05);
    const Audio breath = minus(breathed, plain);
    // At the first note, at_note_seconds (150 ms), then nothing.
    CHECK(pun::test::rms(part(breath, ms(20), ms(130))) > 0.0);
    CHECK(silent(part(breath, ms(151), ms(1100))));
    // The one after the rest: at 1100 ms.
    const double after = pun::test::rms(part(breath, ms(1120), ms(1230)));
    CHECK(after > 0.0);
    CHECK(silent(part(breath, ms(1251), breath.size())));
    // About 20 dB under the vowels at its top (its RMS over its middle).
    const double vowel = pun::test::rms(part(plain, ms(1300), ms(1480)));
    const double top = pun::test::rms(part(breath, ms(1100 + 80), ms(1100 + 110)));
    const double db = 20.0 * std::log10(top / vowel);
    INFO("breath " << db << " dB under the vowel");
    CHECK(db > -28.0);
    CHECK(db < -14.0);
    // The same every time.
    CHECK((run(1.0) == breathed));
}

TEST_CASE("speech colour: BREATH ahead of a note known in advance", "[speech][tune][colour][breath]")
{
    // A note at 1000 ms after a 600 ms rest: a breath of 300 ms ending 20 ms
    // before it; at its note on, no other.
    const auto run = [](double breath, std::int64_t asked_at) {
        Pool p(zone_of(with(0.0, breath)));
        p.render(static_cast<std::size_t>(asked_at));
        p.pool.breathe_before(0, p.zone, SpeechNote{0, 0}, 1.0f, static_cast<std::int64_t>(ms(1000)),
                              static_cast<double>(ms(600)), p.now());
        p.render(ms(1000) - static_cast<std::size_t>(asked_at));
        p.on(52);
        p.render(ms(400));
        return p.out;
    };
    const Audio plain = run(0.0, ms(500));
    const Audio breath = minus(run(1.0, ms(500)), plain);
    CHECK(silent(part(breath, 0, ms(680))));
    CHECK(pun::test::rms(part(breath, ms(700), ms(960))) > 0.0);
    CHECK(silent(part(breath, ms(980), breath.size())));
    // Asked late (at 850 ms): what is left of it, from there.
    const Audio late = minus(run(1.0, ms(850)), plain);
    CHECK(silent(part(late, 0, ms(850))));
    CHECK(pun::test::rms(part(late, ms(860), ms(960))) > 0.0);
    CHECK(silent(part(late, ms(980), late.size())));
    // Too late (at 920 ms: 60 ms left, under shortest_seconds): none ahead;
    // no key was down for the rest, so its note breathes from its note on.
    const Audio too_late = minus(run(1.0, ms(920)), plain);
    CHECK(silent(part(too_late, 0, ms(1000))));
    CHECK(pun::test::rms(part(too_late, ms(1010), ms(1140))) > 0.0);
    // A rest too short: none.
    Pool p(zone_of(with(0.0, 1.0)));
    p.pool.breathe_before(0, p.zone, SpeechNote{0, 0}, 1.0f, static_cast<std::int64_t>(ms(500)),
                          static_cast<double>(ms(200)), 0);
    p.render(ms(500));
    CHECK(silent(p.out));
}

TEST_CASE("speech colour: ROBOT ignores BRIGHT and BREATH", "[speech][robot][colour]")
{
    const Audio robot = held_note(with(0.0, 0.0), SpeechMode::robot);
    CHECK(pun::test::peak(robot) > 0.01);
    CHECK((held_note(with(1.0, 1.0), SpeechMode::robot) == robot));
}

namespace {

constexpr std::size_t beat = 24000; // frames at 120 BPM

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

ClipNote clip_note(ClipTick start, ClipTick length)
{
    ClipNote n;
    n.pitch = 52;
    n.start = start;
    n.length = length;
    n.velocity = 127;
    return n;
}

// A clip of a bar: A at 0 (1/4), B at beat 2 after a 750 ms rest, C 62.5 ms
// after B's end. Rendered from its launch for `frames`.
Audio clip_render(const SpeechControls& c, std::size_t frames, std::size_t& start)
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    auto s = std::make_unique<ProjectSnapshot>();
    s->zone = zone_of(c);
    engine.publish(0, std::move(s));
    ClipContents clip;
    clip.beats = 4;
    clip.text = "x";
    clip.notes = {clip_note(0, 480), clip_note(1920, 480), clip_note(2520, 480)};
    const ClipId id = engine.clip_store().create(clip);
    Audio out;
    std::int64_t played_at = -1;
    const auto render = [&](std::size_t n) {
        Audio right(128);
        for (std::size_t done = 0; done < n; done += 128) {
            const std::size_t at = out.size();
            out.resize(at + 128, 0.0f);
            float* outputs[2] = {out.data() + at, right.data()};
            engine.render(outputs, 2, 128);
            Event e{};
            while (engine.pop_event(e)) {
                if (e.type == EventType::transport && e.payload.transport.playing && played_at < 0) {
                    played_at = e.sample_time;
                }
            }
        }
    };
    render(beat);
    REQUIRE(engine.launch_clip(0, id, LaunchQuantize::immediate));
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    while (played_at < 0) {
        render(128);
    }
    start = static_cast<std::size_t>(played_at);
    render(start + frames - out.size());
    out.resize(start + frames);
    return out;
}

} // namespace

TEST_CASE("speech colour: a clip's BREATH ahead of a note after a rest, none between close ones, the same each time",
          "[speech][tune][colour][breath][engine][clips]")
{
    std::size_t s = 0;
    std::size_t s1 = 0;
    const Audio plain = clip_render(with(0.0, 0.0), 2 * 4 * beat, s);
    const Audio breathed = clip_render(with(0.0, 1.0), 2 * 4 * beat, s1);
    REQUIRE(s == s1);
    REQUIRE(pun::test::peak(plain) > 0.05);
    const Audio breath = minus(breathed, plain);
    const std::size_t b = s + 2 * beat;       // B
    const std::size_t a2 = s + 4 * beat;      // A, the next pass
    const std::size_t before = ms(20) + ms(300); // its breath's start, before the note
    // Before B: 300 ms, ending 20 ms before it.
    CHECK(silent(part(breath, s + ms(300), b - before - ms(5))));
    CHECK(pun::test::rms(part(breath, b - before + ms(10), b - ms(30))) > 0.0);
    // (The clip's notes fall up to a block after the transport's start.)
    // From 20 ms before B, through B and C (62.5 ms after B), nothing.
    CHECK(silent(part(breath, b - ms(15), a2 - before - ms(5))));
    // Before A in the next pass (a 437.5 ms rest round the loop): one too.
    CHECK(pun::test::rms(part(breath, a2 - before + ms(10), a2 - ms(30))) > 0.0);
    CHECK(silent(part(breath, a2 - ms(15), a2 + 2 * beat - before - ms(5))));
    // The same every time.
    std::size_t s2 = 0;
    CHECK((clip_render(with(0.0, 1.0), 2 * 4 * beat, s2) == breathed));
}

TEST_CASE("speech colour: doesn't allocate or lock on the audio thread", "[speech][tune][colour][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        const SpeechControls c = with(1.0, 1.0);
        auto snapshot = std::make_unique<ProjectSnapshot>();
        snapshot->zone = zone_of(c);
        snapshot->zone.b = sound_of(zone_of(c), SoundSlot::a);
        engine.publish(0, std::move(snapshot));
        ClipContents clip;
        clip.beats = 4;
        clip.text = "x";
        clip.notes = {clip_note(0, 480), clip_note(1920, 480), clip_note(2520, 480)};
        const ClipId id = engine.clip_store().create(clip);
        REQUIRE(engine.launch_clip(0, id, LaunchQuantize::immediate));
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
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
