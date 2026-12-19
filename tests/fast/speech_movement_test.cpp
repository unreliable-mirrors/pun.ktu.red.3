// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPEECH, MODE TUNE: the pitch movement (issue #413, ADR 0433 decision 3):
// VIBRATO, VIB RATE, VIB DELAY, DRIFT and SCOOP. The curves alone
// (SpeechMovement), then sung by the synthetic voice of support/test_speech.hpp
// with the pitch of a held note measured: the vibrato's rate and depth, its
// delay, a live change, SCOOP passing through the pitches between, DRIFT
// bounded and the same every time, ROBOT untouched, all of them 0 the sound
// of before; the audio-thread guard.

#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"
#include "support/test_speech.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/speech_movement.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

using Catch::Approx;
using namespace pun::engine;
using pun::test::speech_settings;
using pun::test::sung_speech;

namespace {

constexpr double rate = 48000.0;
using Audio = std::vector<float>;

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

SpeechControls flat() // CORRECT at once: the note exactly, so only the movement moves it
{
    SpeechControls c;
    c.correct_ms = 0.0;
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
            out.resize(at + n, 0.0f);
            Audio right(n, 0.0f);
            pool.render(out.data() + at, right.data(), static_cast<std::uint32_t>(n), static_cast<std::int64_t>(at));
        }
    }
};

// The pitch round frame `at` in cents from `hz`: over 20 ms, the
// autocorrelation's first peak nearly as high as its highest (not a period
// of two), between `below` and `above` (ratios) of `hz`.
double cents_at(const Audio& v, std::size_t at, double hz, double below = 1.5, double above = 1.5)
{
    constexpr std::size_t window = 960;
    const std::size_t from = at - window / 2;
    const auto lag_of = [&](double f) { return rate / f; };
    const auto lo = static_cast<std::size_t>(lag_of(hz * above));
    const auto hi = static_cast<std::size_t>(lag_of(hz / below)) + 1;
    // The window and its longest lag inside what was rendered (issue #464:
    // a track's last points read past the end).
    REQUIRE(at >= window / 2);
    REQUIRE(from + window + hi + 1 <= v.size());
    std::vector<double> r(hi + 2, 0.0);
    for (std::size_t lag = lo - 1; lag <= hi + 1; ++lag) {
        double xy = 0.0;
        double xx = 0.0;
        double yy = 0.0;
        for (std::size_t i = 0; i < window; ++i) {
            const double x = v[from + i];
            const double y = v[from + i + lag];
            xy += x * y;
            xx += x * x;
            yy += y * y;
        }
        r[lag] = xy / std::sqrt(xx * yy + 1.0e-30);
    }
    double most = 0.0;
    for (std::size_t lag = lo; lag <= hi; ++lag) {
        most = std::max(most, r[lag]);
    }
    std::size_t best = lo;
    for (std::size_t lag = lo; lag <= hi; ++lag) {
        if (r[lag] >= 0.9 * most && r[lag] >= r[lag - 1] && r[lag] >= r[lag + 1]) {
            best = lag;
            break;
        }
    }
    const double a = r[best - 1];
    const double b = r[best];
    const double c = r[best + 1];
    const double shift = 0.5 * (a - c) / (a - 2.0 * b + c);
    const double heard = rate / (static_cast<double>(best) + shift);
    return 1200.0 * std::log2(heard / hz);
}

// The track, every 5 ms from `from` to `to` (frames); a point needs 16 ms
// rendered after it (half the window and the longest lag).
std::vector<double> track(const Audio& v, std::size_t from, std::size_t to, double hz)
{
    std::vector<double> out;
    for (std::size_t at = from; at < to; at += 240) {
        out.push_back(cents_at(v, at, hz));
    }
    return out;
}

// Rises through +threshold after being below -threshold, per second of a
// track at 5 ms.
double cycles_per_second(const std::vector<double>& t, double threshold)
{
    int rises = 0;
    bool low = false;
    std::size_t first = 0;
    std::size_t last = 0;
    for (std::size_t i = 0; i < t.size(); ++i) {
        if (t[i] < -threshold) {
            low = true;
        } else if (low && t[i] > threshold) {
            low = false;
            if (rises == 0) {
                first = i;
            }
            last = i;
            ++rises;
        }
    }
    return rises < 2 ? 0.0 : static_cast<double>(rises - 1) / (static_cast<double>(last - first) * 0.005);
}

constexpr std::size_t ms(double m) { return static_cast<std::size_t>(m * 48.0); }

const double c4 = osc_frequency(60);

} // namespace

TEST_CASE("speech movement: the curves, and nothing at all with every amount 0", "[speech][tune][movement]")
{
    const auto run = [](const SpeechControls& c, double from, double seconds, std::uint64_t seed = 7) {
        SpeechMovement m;
        m.start(seed, from, c);
        std::vector<std::pair<double, float>> out;
        for (std::int64_t played = 0; played < static_cast<std::int64_t>(seconds * rate); played += 16) {
            const double s = m.next(c, played, 16, rate);
            out.emplace_back(s, m.gain());
        }
        return out;
    };
    // All 0 (whatever the rate and delay), and a scoop with nowhere to come from: exactly nothing.
    SpeechControls none;
    none.vib_rate = 7.0;
    none.vib_delay_ms = 0.0;
    for (const auto& [s, g] : run(none, -0.6, 2.0)) {
        REQUIRE(s == 0.0);
        REQUIRE(g == 1.0f);
    }
    SpeechControls scoop_only;
    scoop_only.scoop_ms = 100.0;
    for (const auto& [s, g] : run(scoop_only, 0.0, 1.0)) {
        REQUIRE(s == 0.0);
    }

    // VIBRATO: nothing before the delay, all of it from delay + 300 ms, at the rate; the loudness in time.
    SpeechControls vib;
    vib.vibrato = 35.0;
    vib.vib_rate = 5.0;
    vib.vib_delay_ms = 200.0;
    const auto v = run(vib, 0.0, 2.0);
    double most = 0.0;
    for (std::size_t i = 0; i < v.size(); ++i) {
        const double t = static_cast<double>(i * 16) / rate;
        if (t < 0.2) {
            REQUIRE(v[i].first == 0.0);
        }
        if (t > 0.5) {
            const double phase = 5.0 * (t - 0.2);
            CHECK(v[i].first * 100.0 == Approx(35.0 * std::sin(2.0 * std::numbers::pi * phase)).margin(1.0));
            CHECK(static_cast<double>(v[i].second) ==
                  Approx(1.0 + 0.06 * v[i].first * 100.0 / 35.0).margin(1.0e-4)); // +/- 0.5 dB at 35 cents
        }
        most = std::max(most, std::abs(v[i].first));
    }
    CHECK(most * 100.0 == Approx(35.0).margin(0.1));

    // DRIFT: never past its amount, moving, and the same for the same seed.
    SpeechControls drift;
    drift.drift = 20.0;
    const auto d = run(drift, 0.0, 10.0);
    double low = 0.0;
    double high = 0.0;
    for (const auto& [s, g] : d) {
        low = std::min(low, s * 100.0);
        high = std::max(high, s * 100.0);
        REQUIRE(g == 1.0f);
    }
    CHECK(low >= -20.0);
    CHECK(high <= 20.0);
    CHECK(high - low > 15.0);
    CHECK(run(drift, 0.0, 2.0) == run(drift, 0.0, 2.0));
    CHECK(run(drift, 0.0, 2.0) != run(drift, 0.0, 2.0, 8));

    // SCOOP: from `from`, through the pitches between, onto the note at its end.
    SpeechControls scoop;
    scoop.scoop_ms = 200.0;
    const auto s = run(scoop, -12.0, 0.5);
    CHECK(s.front().first == -12.0);
    double last = -12.0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const double t = static_cast<double>(i * 16) / rate;
        CHECK(s[i].first >= last);
        last = s[i].first;
        if (std::abs(t - 0.1) < 0.0002) {
            CHECK(s[i].first == Approx(-6.0).margin(0.1)); // half-way, half the time
        }
        if (t >= 0.2) {
            CHECK(s[i].first == 0.0);
        }
    }
}

TEST_CASE("speech movement: a held note's vibrato has its rate and depth, after its delay, live", "[speech][tune][movement]")
{
    SpeechControls c = flat();
    c.vibrato = 35.0;
    c.vib_rate = 5.5;
    c.vib_delay_ms = 400.0;
    Pool p(zone_of(c));
    p.on(60);
    p.render(ms(2400));
    // Flat before the delay (the vowel from ~115 ms), then +/- 35 cents at 5.5 Hz.
    for (const double cents : track(p.out, ms(140), ms(390), c4)) {
        CHECK(std::abs(cents) < 3.0);
    }
    const auto full = track(p.out, ms(800), ms(2380), c4);
    const auto [lo, hi] = std::minmax_element(full.begin(), full.end());
    CHECK((*hi - *lo) / 2.0 == Approx(35.0).margin(5.0));
    CHECK(cycles_per_second(full, 15.0) == Approx(5.5).margin(0.25));

    // Live: deeper and faster while the note sounds.
    c.vibrato = 70.0;
    c.vib_rate = 7.5;
    p.zone.speech_controls = c;
    p.follow();
    p.render(ms(1600));
    const auto changed = track(p.out, ms(2600), ms(3980), c4);
    const auto [lo2, hi2] = std::minmax_element(changed.begin(), changed.end());
    CHECK((*hi2 - *lo2) / 2.0 == Approx(70.0).margin(9.0));
    CHECK(cycles_per_second(changed, 25.0) == Approx(7.5).margin(0.35));

    // And off again: flat once it has followed.
    c.vibrato = 0.0;
    p.zone.speech_controls = c;
    p.follow();
    p.render(ms(800));
    for (const double cents : track(p.out, ms(4200), ms(4760), c4)) {
        CHECK(std::abs(cents) < 3.0);
    }
}

TEST_CASE("speech movement: SCOOP slides each note in from the last one's pitch", "[speech][tune][movement]")
{
    SpeechControls c = flat();
    c.scoop_ms = 300.0;
    Pool p(zone_of(c));
    // The first note: from a little below (60 cents).
    p.on(55);
    p.render(ms(1000));
    const double g3 = osc_frequency(55);
    const double first = cents_at(p.out, ms(130), g3); // 130 ms of 300: 40 % of the way left
    CHECK(first < -15.0);
    CHECK(first > -50.0);
    CHECK(std::abs(cents_at(p.out, ms(600), g3)) < 3.0);
    p.off(55);
    p.render(ms(300));
    // Then from G3 up to G4: through the pitches between, rising, onto the note.
    const std::size_t at = p.out.size();
    p.on(67);
    p.render(ms(800));
    const double g4 = osc_frequency(67);
    double last = -1300.0;
    int between = 0;
    for (double t = 135.0; t <= 285.0; t += 15.0) {
        const double cents = cents_at(p.out, at + ms(t), g4, 2.2, 1.2);
        CAPTURE(t, cents);
        CHECK(cents > last - 10.0);
        last = cents;
        between += cents > -1100.0 && cents < -100.0 ? 1 : 0;
    }
    CHECK(between >= 8);
    const double half = cents_at(p.out, at + ms(150), g4, 2.2, 1.2); // half the time: half-way
    CHECK(half == Approx(-600.0).margin(80.0));
    CHECK(std::abs(cents_at(p.out, at + ms(500), g4)) < 3.0);
}

TEST_CASE("speech movement: DRIFT wanders within its amount, the same every time", "[speech][tune][movement]")
{
    SpeechControls c = flat();
    c.drift = 20.0;
    const auto run = [&] {
        Pool p(zone_of(c));
        p.on(60);
        p.render(ms(4000));
        return p.out;
    };
    const Audio out = run();
    const auto t = track(out, ms(140), ms(3980), c4);
    const auto [lo, hi] = std::minmax_element(t.begin(), t.end());
    CHECK(*lo > -23.0);
    CHECK(*hi < 23.0);
    CHECK(*hi - *lo > 8.0); // it moves
    CHECK((run() == out));
}

TEST_CASE("speech movement: all 0 sounds as before; ROBOT doesn't move", "[speech][tune][movement]")
{
    // The amounts 0: VIB RATE and VIB DELAY change nothing, to the bit,
    // through a chord, a scoop's nowhere and a GLIDE.
    const auto run = [](const SpeechControls& c, SpeechMode mode) {
        Pool p(zone_of(c, mode));
        p.on(52);
        p.on(59);
        p.render(ms(500));
        p.off(52);
        (void)p.pool.legato(0, p.zone, nullptr, 59, 64, 4800, static_cast<std::int64_t>(p.out.size()));
        p.on(64);
        p.off(59);
        p.render(ms(700));
        p.off(64);
        p.render(ms(200));
        return p.out;
    };
    SpeechControls zero = flat();
    SpeechControls other = flat();
    other.vib_rate = 3.0;
    other.vib_delay_ms = 0.0;
    const Audio reference = run(zero, SpeechMode::tune);
    CHECK(pun::test::peak(reference) > 0.05);
    CHECK((run(other, SpeechMode::tune) == reference));

    SpeechControls moving = flat();
    moving.vibrato = 60.0;
    moving.vib_delay_ms = 0.0;
    moving.drift = 15.0;
    moving.scoop_ms = 200.0;
    CHECK_FALSE((run(moving, SpeechMode::tune) == reference));
    const Audio robot = run(zero, SpeechMode::robot);
    CHECK(pun::test::peak(robot) > 0.01);
    CHECK((run(moving, SpeechMode::robot) == robot));
}

TEST_CASE("speech movement: doesn't allocate or lock on the audio thread", "[speech][tune][movement][realtime][rt-guard]")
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
        SpeechControls c = flat();
        c.vibrato = 50.0;
        c.vib_rate = 6.0;
        c.vib_delay_ms = 50.0;
        c.drift = 10.0;
        c.scoop_ms = 120.0;
        auto snapshot = std::make_unique<ProjectSnapshot>();
        snapshot->zone = zone_of(c);
        snapshot->zone.b = sound_of(zone_of(c), SoundSlot::a);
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
