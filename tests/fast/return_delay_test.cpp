// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Return A's DELAY (issue #49, ADR 0066, 0089): synced (1/8D) or FREE
// time, Fdbk, HP / LP on the repeats, Mix, PING / ST, Tail on Stop, and a
// tape glide on time changes. Most tests run the ReturnDelay on its own, a
// block at a time, with the grid's time given per block; the last ones run
// it in the engine on return A.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/return_delay.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using pun::engine::Command;
using pun::engine::DelayParam;
using pun::engine::EffectTime;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::ProjectSnapshot;
using pun::engine::ReturnDelay;
using pun::engine::SendTap;
using pun::engine::TransportAction;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr double pi = 3.14159265358979323846;

struct Stereo {
    std::vector<float> left;
    std::vector<float> right;
};

Stereo silence(std::size_t frames)
{
    return {std::vector<float>(frames, 0.0f), std::vector<float>(frames, 0.0f)};
}

Stereo sine(std::size_t frames, double hz, float amplitude)
{
    Stereo s = silence(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        s.left[i] = amplitude * static_cast<float>(std::sin(2.0 * pi * hz * static_cast<double>(i) / rate));
        s.right[i] = s.left[i];
    }
    return s;
}

// Processes `s` in place, block by block, from frame `from`; the tempo and
// the transport per block come from `bpm_at` / `playing_at` (frame -> value).
template <typename Bpm, typename Playing>
void run(ReturnDelay& d, Stereo& s, Bpm bpm_at, Playing playing_at, std::size_t from = 0)
{
    for (std::size_t at = from; at < s.left.size(); at += block) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, s.left.size() - at));
        bool has = false;
        for (std::uint32_t i = 0; i < n; ++i) {
            has = has || s.left[at + i] != 0.0f || s.right[at + i] != 0.0f;
        }
        const double bpm = bpm_at(at);
        const EffectTime time{0.0, bpm / 60.0 / rate};
        (void)d.process(s.left.data() + at, s.right.data() + at, n, has, time, playing_at(at));
    }
}

void run(ReturnDelay& d, Stereo& s, double bpm = 120.0)
{
    run(d, s, [bpm](std::size_t) { return bpm; }, [](std::size_t) { return false; });
}

// A clean delay: filters OFF, the given feedback, wet only.
void clean(ReturnDelay& d, float feedback)
{
    REQUIRE(d.set_param(DelayParam::hp_hz, ReturnDelay::min_hz));
    REQUIRE(d.set_param(DelayParam::lp_hz, ReturnDelay::max_hz));
    REQUIRE(d.set_param(DelayParam::feedback, feedback));
}

float max_step(const std::vector<float>& x, std::size_t from, std::size_t to)
{
    float m = 0.0f;
    for (std::size_t i = std::max<std::size_t>(from, 1); i < to; ++i) {
        m = std::max(m, std::abs(x[i] - x[i - 1]));
    }
    return m;
}

double rms(const std::vector<float>& x, std::size_t from, std::size_t to)
{
    double sum = 0.0;
    for (std::size_t i = from; i < to; ++i) {
        sum += static_cast<double>(x[i]) * x[i];
    }
    return std::sqrt(sum / static_cast<double>(to - from));
}

// The bilinear (prewarped) 2-pole Butterworth's gain at `hz`.
double lp_gain(double hz, double cutoff)
{
    const double r = std::tan(pi * hz / rate) / std::tan(pi * cutoff / rate);
    return 1.0 / std::sqrt(1.0 + r * r * r * r);
}
double hp_gain(double hz, double cutoff)
{
    const double r = std::tan(pi * hz / rate) / std::tan(pi * cutoff / rate);
    return r * r / std::sqrt(1.0 + r * r * r * r);
}

} // namespace

TEST_CASE("delay: parameters, defaults and the buffer", "[delay]")
{
    ReturnDelay d;
    d.prepare(rate);
    const auto s = d.status(120.0);
    CHECK(s.on);
    CHECK(s.params[static_cast<std::size_t>(DelayParam::time_mode)] == 0.0f); // synced
    CHECK(std::string(s.division_name) == "1/8D");
    CHECK(s.time_ms == Catch::Approx(375.0f));
    CHECK(s.params[static_cast<std::size_t>(DelayParam::feedback)] == 0.35f);
    CHECK(s.params[static_cast<std::size_t>(DelayParam::mix)] == 1.0f);
    CHECK(s.params[static_cast<std::size_t>(DelayParam::ping_pong)] == 0.0f);    // ST
    CHECK(s.params[static_cast<std::size_t>(DelayParam::tail_on_stop)] == 1.0f); // on

    CHECK(d.set_param(DelayParam::feedback, 1.5f));
    CHECK(d.param(DelayParam::feedback) == ReturnDelay::max_feedback);
    CHECK(d.set_param(DelayParam::free_ms, 5000.0f));
    CHECK(d.param(DelayParam::free_ms) == 2000.0f);
    CHECK(d.set_param(DelayParam::free_ms, 0.0f));
    CHECK(d.param(DelayParam::free_ms) == 1.0f);
    CHECK(d.set_param(DelayParam::division, 3.4f));
    CHECK(d.param(DelayParam::division) == 3.0f);
    CHECK_FALSE(d.set_param(DelayParam::mix, std::numeric_limits<float>::quiet_NaN()));
    CHECK(d.param(DelayParam::mix) == 1.0f);
    CHECK(d.status(90.0).time_ms == Catch::Approx(250.0f)); // 1/16D at 90 bpm: 0.375 beats
    CHECK(d.set_param(DelayParam::time_mode, 1.0f));
    CHECK(d.status(90.0).time_ms == 1.0f);

    // 2000 ms at 192 kHz, stereo, allocated in prepare().
    CHECK(d.buffer_bytes() >= static_cast<std::size_t>(2 * 384000 * sizeof(float)));
    CHECK(ReturnDelay::synced_ms(0, 2, 30.0) == Catch::Approx(6000.0)); // clamped to 2000 in use
}

TEST_CASE("delay: repeat times are exact, synced and FREE", "[delay]")
{
    SECTION("synced 1/8D at 120 bpm: 18000 frames")
    {
        ReturnDelay d;
        clean(d, 0.5f);
        d.prepare(rate);
        Stereo s = silence(60000);
        s.left[100] = 0.5f;
        s.right[100] = -0.5f;
        run(d, s);
        CHECK(d.delay_frames() == 18000.0);
        for (std::size_t i = 0; i < s.left.size(); ++i) {
            const float expect = i == 18100 ? 0.5f : i == 36100 ? 0.25f : i == 54100 ? 0.125f : 0.0f;
            CAPTURE(i);
            REQUIRE(s.left[i] == expect);
            REQUIRE(s.right[i] == -expect);
        }
    }
    SECTION("FREE 250 ms, 1 ms and 2000 ms; beyond 2000 ms is clamped")
    {
        for (const float ms : {250.0f, 1.0f, 2000.0f, 3000.0f}) {
            ReturnDelay d;
            clean(d, 0.0f);
            REQUIRE(d.set_param(DelayParam::time_mode, 1.0f));
            REQUIRE(d.set_param(DelayParam::free_ms, ms));
            d.prepare(rate);
            Stereo s = silence(100000);
            s.left[10] = 1.0f;
            run(d, s);
            const auto frames = static_cast<std::size_t>(std::min(ms, 2000.0f) * 48.0f);
            CAPTURE(ms);
            CHECK(s.left[10 + frames] == 1.0f);
            float others = 0.0f;
            for (std::size_t i = 0; i < s.left.size(); ++i) {
                others = std::max(others, i == 10 + frames ? 0.0f : std::abs(s.left[i]));
            }
            CHECK(others == 0.0f);
        }
    }
    SECTION("a fractional time (1/4T at 133 bpm, 14436.09 frames) is interpolated")
    {
        ReturnDelay d;
        clean(d, 0.0f);
        REQUIRE(d.set_param(DelayParam::division, 1.0f));
        REQUIRE(d.set_param(DelayParam::feel, 1.0f));
        d.prepare(rate);
        const double hz = 200.0;
        Stereo s = sine(30000, hz, 0.5f);
        run(d, s, 133.0);
        const double frames = 2.0 / 3.0 * 60.0 / 133.0 * rate;
        CHECK(d.delay_frames() == Catch::Approx(frames).margin(1e-9));
        float err = 0.0f;
        for (std::size_t i = 15000; i < s.left.size(); ++i) {
            const double t = static_cast<double>(i) - frames;
            err = std::max(err, std::abs(s.left[i] - 0.5f * static_cast<float>(std::sin(2.0 * pi * hz * t / rate))));
        }
        CHECK(err < 1e-5f);
    }
}

TEST_CASE("delay: feedback decays by Fdbk per repeat and can't run away", "[delay]")
{
    SECTION("measured decay")
    {
        ReturnDelay d;
        clean(d, 0.6f);
        REQUIRE(d.set_param(DelayParam::time_mode, 1.0f));
        REQUIRE(d.set_param(DelayParam::free_ms, 100.0f));
        d.prepare(rate);
        Stereo s = silence(4800 * 8 + 10);
        s.left[0] = 0.9f;
        run(d, s);
        for (int n = 1; n < 8; ++n) {
            CAPTURE(n);
            CHECK(s.left[4800 * n] == Catch::Approx(0.9 * std::pow(0.6, n - 1)).epsilon(1e-5));
        }
        // Repeat n+1 / repeat n:
        CHECK(s.left[4800 * 5] / s.left[4800 * 4] == Catch::Approx(0.6).epsilon(1e-5));
    }
    SECTION("Fdbk at its 0.95 ceiling, loud noise for 10 s: bounded by the saturation")
    {
        ReturnDelay d;
        REQUIRE(d.set_param(DelayParam::feedback, 1.0f)); // clamped to 0.95
        REQUIRE(d.set_param(DelayParam::time_mode, 1.0f));
        REQUIRE(d.set_param(DelayParam::free_ms, 20.0f));
        d.prepare(rate);
        Stereo s = silence(480000);
        std::uint32_t seed = 1;
        for (std::size_t i = 0; i < s.left.size(); ++i) {
            seed = seed * 1664525u + 1013904223u;
            s.left[i] = static_cast<float>(seed >> 8) / 8388608.0f - 1.0f;
            s.right[i] = -s.left[i];
        }
        run(d, s);
        float peak = 0.0f;
        for (std::size_t i = 0; i < s.left.size(); ++i) {
            REQUIRE(std::isfinite(s.left[i]));
            peak = std::max({peak, std::abs(s.left[i]), std::abs(s.right[i])});
        }
        CHECK(peak < 3.0f); // input 1 + saturated feedback (ceiling 2), filtered
        CHECK(peak > 1.0f);
    }
}

TEST_CASE("delay: HP and LP on the repeats, measured", "[delay]")
{
    const auto measure = [](float hp, float lp, double hz) {
        ReturnDelay d;
        REQUIRE(d.set_param(DelayParam::hp_hz, hp));
        REQUIRE(d.set_param(DelayParam::lp_hz, lp));
        REQUIRE(d.set_param(DelayParam::feedback, 0.5f));
        REQUIRE(d.set_param(DelayParam::time_mode, 1.0f));
        REQUIRE(d.set_param(DelayParam::free_ms, 500.0f));
        d.prepare(rate);
        Stereo s = sine(24000 * 4, hz, 0.5f);
        std::fill(s.left.begin() + 9600, s.left.end(), 0.0f); // a 200 ms burst
        std::fill(s.right.begin() + 9600, s.right.end(), 0.0f);
        const double in = rms(sine(9600, hz, 0.5f).left, 2400, 7200);
        run(d, s);
        // The middle of each repeat (away from the burst's edges).
        const double first = rms(s.left, 24000 + 2400, 24000 + 7200);
        const double second = rms(s.left, 48000 + 2400, 48000 + 7200);
        return std::pair<double, double>{first / in, second / first};
    };
    SECTION("LP 1 kHz, 4 kHz tone: -24.5 dB per pass")
    {
        const auto m = measure(ReturnDelay::min_hz, 1000.0f, 4000.0);
        const double once = m.first;
        const double next = m.second;
        const double h = lp_gain(4000.0, 1000.0);
        CHECK(20.0 * std::log10(h) == Catch::Approx(-24.5).margin(0.1));
        CHECK(once == Catch::Approx(h).epsilon(0.01));
        CHECK(next == Catch::Approx(0.5 * h).epsilon(0.01));
    }
    SECTION("HP 1 kHz, 250 Hz tone: -24.1 dB per pass")
    {
        const auto m = measure(1000.0f, ReturnDelay::max_hz, 250.0);
        const double once = m.first;
        const double next = m.second;
        const double h = hp_gain(250.0, 1000.0);
        CHECK(once == Catch::Approx(h).epsilon(0.01));
        CHECK(next == Catch::Approx(0.5 * h).epsilon(0.01));
    }
    SECTION("at the cutoff: -3 dB; in the passband: nearly 0 dB")
    {
        const double at = measure(ReturnDelay::min_hz, 2000.0f, 2000.0).first;
        CHECK(20.0 * std::log10(at) == Catch::Approx(-3.01).margin(0.05));
        const auto pm = measure(100.0f, 10000.0f, 1000.0);
        const double pass = pm.first;
        const double pass_next = pm.second;
        CHECK(20.0 * std::log10(pass) == Catch::Approx(0.0).margin(0.1));
        CHECK(pass_next == Catch::Approx(0.5).epsilon(0.01));
    }
}

TEST_CASE("delay: PING alternates the channels; ST keeps them", "[delay]")
{
    for (const bool ping : {true, false}) {
        ReturnDelay d;
        clean(d, 0.5f);
        REQUIRE(d.set_param(DelayParam::ping_pong, ping ? 1.0f : 0.0f));
        d.prepare(rate);
        Stereo s = silence(18000 * 5);
        s.left[0] = 0.5f;
        s.right[0] = 0.5f;
        run(d, s);
        CAPTURE(ping);
        if (ping) {
            // Mono into the left line; each repeat crosses over.
            CHECK(s.left[18000] == 0.5f);
            CHECK(s.right[18000] == 0.0f);
            CHECK(s.left[36000] == 0.0f);
            CHECK(s.right[36000] == 0.25f);
            CHECK(s.left[54000] == 0.125f);
            CHECK(s.right[54000] == 0.0f);
            CHECK(s.left[72000] == 0.0f);
            CHECK(s.right[72000] == 0.0625f);
        } else {
            for (const std::size_t n : {1u, 2u, 3u, 4u}) {
                const float expect = 0.5f * static_cast<float>(std::pow(0.5, n - 1));
                CHECK(s.left[18000 * n] == expect);
                CHECK(s.right[18000 * n] == expect);
            }
        }
    }
}

TEST_CASE("delay: a tempo change glides the time (tape), click-free, and lands exactly", "[delay]")
{
    ReturnDelay d;
    clean(d, 0.0f);
    d.prepare(rate);
    const double hz = 440.0;
    const float amp = 0.5f;
    Stereo s = sine(48000 * 6, hz, amp);
    // 120 bpm, then 140 at 1 s, then 90 at 3 s.
    const auto bpm = [](std::size_t at) { return at < 48000 ? 120.0 : at < 144000 ? 140.0 : 90.0; };
    run(d, s, bpm, [](std::size_t) { return true; });
    const float nominal = static_cast<float>(2.0 * pi * hz / rate) * amp; // the sine's largest step
    const float steady = max_step(s.left, 20000, 48000);
    CHECK(steady == Catch::Approx(nominal).epsilon(0.01));
    // Shortening (140 bpm): the head runs at most 2x (an octave up), so a
    // step is at most twice the sine's; lengthening (90 bpm) slows it.
    const float shorter = max_step(s.left, 48000, 144000);
    const float longer = max_step(s.left, 144000, s.left.size());
    CHECK(shorter <= 2.0f * nominal * 1.05f);
    CHECK(longer <= nominal * 1.05f);
    CHECK(shorter < 0.15f * amp); // a jump of the read head would step by up to 2 x amp
    // Lands exactly on 1/8D at 90 bpm.
    CHECK(d.target_frames() == Catch::Approx(0.75 * 60.0 / 90.0 * rate));
    CHECK(d.delay_frames() == d.target_frames());
}

TEST_CASE("delay: Tail on Stop", "[delay]")
{
    const auto stop_run = [](bool tail) {
        ReturnDelay d;
        clean(d, 0.8f);
        REQUIRE(d.set_param(DelayParam::tail_on_stop, tail ? 1.0f : 0.0f));
        d.prepare(rate);
        Stereo s = sine(48000 * 3, 440.0, 0.5f);
        std::fill(s.left.begin() + 9600, s.left.end(), 0.0f); // 200 ms of input
        std::fill(s.right.begin() + 9600, s.right.end(), 0.0f);
        s.left[96000] = 0.25f; // played after the stop (at 1.5 s)
        // The transport stops at frame 40960 (a block boundary), in the second repeat.
        run(d, s, [](std::size_t) { return 120.0; }, [](std::size_t at) { return at < 40960; });
        return s;
    };
    SECTION("on: the repeats ring on")
    {
        const Stereo s = stop_run(true);
        CHECK(rms(s.left, 54000 + 1000, 54000 + 8000) > 0.1);
    }
    SECTION("off: faded out over 10 ms, forgotten; what is played after the stop echoes")
    {
        const Stereo s = stop_run(false);
        // The second repeat (36000 .. 45600) is sounding at the stop: it fades.
        CHECK(max_step(s.left, 40950, 40960 + 960) < 0.07f); // the sine's step + the fade's
        CHECK(rms(s.left, 36000 + 1000, 40000) > 0.2);
        for (std::size_t i = 40960 + 480; i < 96000; ++i) {
            REQUIRE(s.left[i] == 0.0f);
        }
        CHECK(s.left[96000 + 18000] == 0.25f);
        CHECK(s.left[96000 + 36000] == Catch::Approx(0.2f));
    }
}

TEST_CASE("delay: Mix, ON / OFF and going idle", "[delay]")
{
    SECTION("OFF is bit-exact pass-through; Mix 0 is the input")
    {
        for (const bool off : {true, false}) {
            ReturnDelay d;
            d.set_on(!off);
            if (!off) {
                REQUIRE(d.set_param(DelayParam::mix, 0.0f));
            }
            d.prepare(rate);
            const Stereo in = sine(20000, 300.0, 0.7f);
            Stereo s = in;
            run(d, s);
            CHECK(s.left == in.left);
            CHECK(s.right == in.right);
            CHECK(d.running() == !off);
        }
    }
    SECTION("Mix 0.5: half the input, half the repeat")
    {
        ReturnDelay d;
        clean(d, 0.0f);
        REQUIRE(d.set_param(DelayParam::mix, 0.5f));
        d.prepare(rate);
        Stereo s = silence(20000);
        s.left[0] = 1.0f;
        run(d, s);
        CHECK(s.left[0] == 0.5f);
        CHECK(s.left[18000] == 0.5f);
    }
    SECTION("turning it off and on crossfades (no step)")
    {
        ReturnDelay d;
        clean(d, 0.0f);
        REQUIRE(d.set_param(DelayParam::mix, 0.5f));
        d.prepare(rate);
        Stereo s = sine(48000, 200.0, 0.5f);
        for (std::size_t at = 0; at < s.left.size(); at += block) {
            d.set_on(at < 24000 || at >= 36000);
            const EffectTime time{0.0, 2.0 / rate};
            (void)d.process(s.left.data() + at, s.right.data() + at, block, true, time, false);
        }
        const float nominal = static_cast<float>(2.0 * pi * 200.0 / rate) * 0.5f;
        CHECK(max_step(s.left, 1, s.left.size()) < 2.2f * nominal);
    }
    SECTION("with no input, it stops running once the tail is gone")
    {
        ReturnDelay d;
        clean(d, 0.5f);
        d.prepare(rate);
        std::vector<float> l(block, 0.0f);
        std::vector<float> r(block, 0.0f);
        const EffectTime time{0.0, 2.0 / rate};
        const auto quiet = [&] {
            std::fill(l.begin(), l.end(), 0.0f);
            std::fill(r.begin(), r.end(), 0.0f);
            return d.process(l.data(), r.data(), block, false, time, false);
        };
        l[0] = 1.0f;
        CHECK(d.process(l.data(), r.data(), block, true, time, false));
        int blocks = 1;
        while (quiet() && blocks < 100000) {
            ++blocks;
        }
        // 0.5^n < 1e-6 after 20 repeats of 18000 frames, plus one time.
        CHECK(blocks * block > 20 * 18000);
        CHECK(blocks * block < 23 * 18000);
        CHECK_FALSE(quiet());
        CHECK(std::all_of(l.begin(), l.end(), [](float v) { return v == 0.0f; }));
    }
}

namespace {

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

std::unique_ptr<ProjectSnapshot> dc_instrument(float value)
{
    return pun::test::sampler_snapshot(pun::test::dc_sample(value, 96000 * 4), 60, pun::test::instant_envelope(),
                                       0.0, 1.0f);
}

// MAIN's left side for `frames`, from a DC track at 0.5 sent PRE at 0 dB
// into return A, its own Level at -inf (MAIN is return A alone).
std::vector<float> return_a(bool delay_on, std::size_t frames)
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->set_return_delay_on(delay_on);
    REQUIRE(engine->set_return_delay_param(DelayParam::hp_hz, ReturnDelay::min_hz));
    REQUIRE(engine->set_return_delay_param(DelayParam::lp_hz, ReturnDelay::max_hz));
    REQUIRE(engine->set_return_delay_param(DelayParam::feedback, 0.0f));
    REQUIRE(engine->set_track_level(0, -std::numeric_limits<float>::infinity()));
    REQUIRE(engine->set_track_send(0, 0, 0.0f));
    REQUIRE(engine->set_track_send_tap(0, 0, SendTap::pre));
    engine->prepare(rate, block);
    engine->publish(0, dc_instrument(0.5f));
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f)));
    std::vector<float> l(frames);
    std::vector<float> r(frames);
    for (std::size_t at = 0; at < frames; at += block) {
        float* out[] = {l.data() + at, r.data() + at};
        engine->render(nullptr, 0, out, 2, block);
        Event e{};
        while (engine->pop_event(e)) {
        }
    }
    return l;
}

std::size_t onset(const std::vector<float>& x)
{
    for (std::size_t i = 0; i < x.size(); ++i) {
        if (x[i] != 0.0f) {
            return i;
        }
    }
    return x.size();
}

} // namespace

TEST_CASE("delay: on return A in the engine, synced to the grid's tempo", "[delay][engine]")
{
    const std::size_t frames = 128 * 200;
    const std::vector<float> dry = return_a(false, frames);
    const std::vector<float> wet = return_a(true, frames);
    const std::size_t start = onset(dry);
    REQUIRE(start < 1000);
    CHECK(onset(wet) == start + 18000); // 1/8D at the default 120 bpm
    CHECK(wet[frames - 1] == Catch::Approx(dry[frames - 1]));
    CHECK(Engine(manual_config()).return_delay_status().time_ms == Catch::Approx(375.0f));
}

TEST_CASE("delay: moving every parameter, tempo and transport doesn't allocate or lock on the audio thread",
          "[delay][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        engine.publish(0, dc_instrument(0.3f));
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f)));
        REQUIRE(engine.set_track_send(0, 0, 0.0f));
        std::vector<float> l(block);
        std::vector<float> r(block);
        for (int b = 0; b < 3000; ++b) {
            const int k = b * 7;
            if (b % 50 == 0) {
                REQUIRE(engine.set_return_delay_param(DelayParam::time_mode, static_cast<float>((b / 50) % 2)));
                REQUIRE(engine.set_return_delay_param(DelayParam::division, static_cast<float>(k % 5)));
                REQUIRE(engine.set_return_delay_param(DelayParam::feel, static_cast<float>(k % 3)));
                REQUIRE(engine.set_return_delay_param(DelayParam::free_ms, static_cast<float>(1 + k % 2000)));
                REQUIRE(engine.set_return_delay_param(DelayParam::feedback, static_cast<float>(k % 100) / 100.0f));
                REQUIRE(engine.set_return_delay_param(DelayParam::hp_hz, static_cast<float>(20 + k % 3000)));
                REQUIRE(engine.set_return_delay_param(DelayParam::lp_hz, static_cast<float>(500 + k % 20000)));
                REQUIRE(engine.set_return_delay_param(DelayParam::mix, static_cast<float>(k % 11) / 10.0f));
                REQUIRE(engine.set_return_delay_param(DelayParam::ping_pong, static_cast<float>(k % 2)));
                REQUIRE(engine.set_return_delay_param(DelayParam::tail_on_stop, static_cast<float>((k / 2) % 2)));
                engine.set_return_delay_on(b % 700 < 650);
                REQUIRE(engine.push_command(Command::make_set_tempo(60.0 + static_cast<double>(k % 120))));
                REQUIRE(engine.push_command(
                    Command::make_transport((b / 50) % 3 == 0 ? TransportAction::stop : TransportAction::start)));
            }
            float* out[] = {l.data(), r.data()};
            engine.render(nullptr, 0, out, 2, block);
            for (const float v : l) {
                REQUIRE(std::isfinite(v));
            }
            Event e{};
            while (engine.pop_event(e)) {
            }
        }
        CHECK(log.total() == 0);
        CHECK(engine.dropped_events() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
