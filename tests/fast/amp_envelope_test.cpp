// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Amp ADSR per zone (issue #18, ADR 0025; as built: ADR 0055).
//
// A DC sample of 1 at the root key plays the envelope itself (velocity 1),
// so the output is the envelope's level frame by frame.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/amp_envelope.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

using pun::engine::AmpEnvelope;
using pun::engine::AmpEnvelopeSettings;
using pun::engine::AmpEnvelopeTimes;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::ProjectSnapshot;
using pun::engine::SoundSlot;
using pun::test::AudioBuffer;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;

namespace {

constexpr double rate = 48000.0;

AmpEnvelopeSettings adsr(double a, double d, float s, double r)
{
    AmpEnvelopeSettings e;
    e.attack_seconds = a;
    e.decay_seconds = d;
    e.sustain_level = s;
    e.release_seconds = r;
    return e;
}

std::unique_ptr<ProjectSnapshot> dc_snapshot(const AmpEnvelopeSettings& amp)
{
    return pun::test::sampler_snapshot(pun::test::dc_sample(1.0f, 20 * 48000), 60, amp);
}

// Renders `frames` more frames (absolute script times), mono.
AudioBuffer play(Engine& engine, std::int64_t frames, Script script = {}, BlockSizes blocks = BlockSizes::fixed(128))
{
    OfflineRenderOptions o;
    o.channels = 1;
    o.blocks = std::move(blocks);
    o.script = std::move(script);
    return pun::test::render_offline(engine, frames, o);
}

double max_step(std::span<const float> s)
{
    double m = 0.0;
    for (std::size_t i = 1; i < s.size(); ++i) {
        m = std::max(m, static_cast<double>(std::fabs(s[i] - s[i - 1])));
    }
    return m;
}

// The ADR's curves, closed form: the level at frame n (1-based) of a stage.
double attack_at(std::int64_t n, std::int64_t a) { return static_cast<double>(n) / static_cast<double>(a); }
double decay_at(std::int64_t n, std::int64_t d, double s)
{
    return s + (1.0 - s) * AmpEnvelope::curve(static_cast<double>(n) / static_cast<double>(d));
}
double release_at(std::int64_t n, std::int64_t r, double from)
{
    return from * AmpEnvelope::curve(static_cast<double>(n) / static_cast<double>(r));
}

} // namespace

TEST_CASE("the curve runs from 1 to exactly 0", "[envelope]")
{
    CHECK(AmpEnvelope::curve(0.0) == Catch::Approx(1.0).margin(1e-12));
    CHECK(AmpEnvelope::curve(1.0) == Catch::Approx(0.0).margin(1e-12));
    CHECK(AmpEnvelope::curve(0.5) == Catch::Approx((std::exp(-2.5) - std::exp(-5.0)) / (1.0 - std::exp(-5.0))));
    double last = 2.0;
    for (int i = 0; i <= 100; ++i) {
        const double c = AmpEnvelope::curve(i / 100.0);
        CHECK(c < last);
        last = c;
    }
}

TEST_CASE("ADSR stages follow the stated curves and land at the stated times", "[envelope]")
{
    const AmpEnvelopeSettings amp = adsr(0.010, 0.020, 0.5f, 0.050); // 480, 960, 0.5, 2400 frames
    const std::int64_t a = 480;
    const std::int64_t d = 960;
    const std::int64_t r = 2400;
    const std::int64_t on = 1000;
    const std::int64_t off = on + a + d + 1000;
    for (const bool random_blocks : {false, true}) {
        INFO("random blocks " << random_blocks);
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(rate, 512);
        engine.publish(dc_snapshot(amp));
        const AudioBuffer out =
            play(engine, off + r + 500, {{on, Command::make_note_on(60, 1.0f)}, {off, Command::make_note_off(60)}},
                 random_blocks ? BlockSizes::random(1, 512, 18) : BlockSizes::fixed(128));
        const auto s = std::span<const float>(out.channels[0]);
        CHECK(s[on - 1] == 0.0f);
        double worst = 0.0;
        for (std::int64_t n = 1; n <= a; ++n) {
            worst = std::max(worst, std::fabs(s[on + n - 1] - attack_at(n, a)));
        }
        for (std::int64_t n = 1; n <= d; ++n) {
            worst = std::max(worst, std::fabs(s[on + a + n - 1] - decay_at(n, d, 0.5)));
        }
        for (std::int64_t n = 1; n < r; ++n) {
            worst = std::max(worst, std::fabs(s[off + n - 1] - release_at(n, r, 0.5)));
        }
        CHECK(worst < 1e-5);
        CHECK(s[on + a - 1] == 1.0f);       // the attack lands on 1 at A
        CHECK(s[on + a + d - 1] == 0.5f);   // the decay on S at A + D
        CHECK(s[off - 1] == 0.5f);          // S held flat
        CHECK(s[off + r - 2] > 0.0f);       // the release lands on 0 at R
        CHECK(pun::test::all_zero(s.subspan(static_cast<std::size_t>(off + r - 1))));
        CHECK(engine.voices().active_voices() == 0);
    }
}

TEST_CASE("release works from any stage, from where it is, over R", "[envelope]")
{
    const AmpEnvelopeSettings amp = adsr(0.010, 0.020, 0.5f, 0.050);
    const std::int64_t r = 2400;
    // Note offs in the attack, in the decay, in the sustain, and at the
    // attack's first frame.
    for (const std::int64_t held : {std::int64_t{200}, std::int64_t{800}, std::int64_t{3000}, std::int64_t{1}}) {
        INFO("note off after " << held << " frames");
        AmpEnvelope env;
        env.start(amp, rate);
        for (std::int64_t i = 0; i < held; ++i) {
            (void)env.next();
        }
        const float from = env.level();
        env.release();
        CHECK(env.stage() == AmpEnvelope::Stage::release);
        float last = from;
        double worst = 0.0;
        double step = 0.0;
        for (std::int64_t n = 1; n < r; ++n) {
            const float l = env.next();
            worst = std::max(worst, std::fabs(l - release_at(n, r, from)));
            step = std::max(step, static_cast<double>(last - l));
            CHECK(l <= last);
            last = l;
        }
        CHECK(worst < 1e-5);
        // The steepest step is the curve's start: from x k / (1 - e^-k) / R.
        CHECK(step <= from * 5.04 / static_cast<double>(r));
        CHECK(env.next() == 0.0f);
        CHECK(env.idle());
    }

    SECTION("in the engine, a note off in the attack releases at once")
    {
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(rate, 128);
        engine.publish(dc_snapshot(adsr(0.5, 0.0, 1.0f, 0.050)));
        const AudioBuffer out =
            play(engine, 6000, {{100, Command::make_note_on(60, 1.0f)}, {100 + 2400, Command::make_note_off(60)}});
        const auto s = std::span<const float>(out.channels[0]);
        const double from = 2400.0 / 24000.0;
        CHECK(s[2499] == Catch::Approx(from).margin(1e-5)); // the attack, summed in float
        CHECK(s[2500] == Catch::Approx(release_at(1, r, from)).margin(1e-5));
        CHECK(s[2500 + r - 2] > 0.0f);
        CHECK(pun::test::all_zero(s.subspan(2500 + r - 1)));
    }
}

TEST_CASE("defaults stay click-free and zero times still jump", "[envelope]")
{
    const AmpEnvelopeSettings defaults;
    CHECK(defaults.attack_seconds == 0.002);
    CHECK(defaults.decay_seconds == 0.0);
    CHECK(defaults.sustain_level == 1.0f);
    CHECK(defaults.release_seconds == 0.200); // ADR 0195 (was 30 ms)
    // Clamped: times to 0..max_seconds, sustain to 0-1.
    const AmpEnvelopeTimes t = AmpEnvelope::times(adsr(-1.0, 100.0, 2.0f, 0.0), rate);
    CHECK(t.attack == 0);
    CHECK(t.decay == static_cast<std::uint32_t>(AmpEnvelopeSettings::max_seconds * rate));
    CHECK(t.sustain == 1.0f);
    CHECK(t.release == 0);
    CHECK(AmpEnvelope::times(adsr(0.0, 0.0, -1.0f, 0.0), rate).sustain == 0.0f);
}

TEST_CASE("sounding notes follow ADSR changes without clicks", "[envelope]")
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    const auto start = [&](const AmpEnvelopeSettings& amp) {
        auto engine = std::make_unique<Engine>(config);
        engine->set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine->prepare(rate, 128);
        engine->publish(dc_snapshot(amp));
        return engine;
    };
    const auto glide_bound = [](double distance) {
        // The sustain glide's largest step: distance x its coefficient (5 ms one-pole).
        return distance * (1.0 - std::exp(-1.0 / (0.005 * rate))) + 1e-6;
    };

    SECTION("a moved sustain glides there while sustaining")
    {
        auto engine = start(adsr(0.002, 0.010, 0.5f, 0.030));
        AudioBuffer a = play(*engine, 4096, {{0, Command::make_note_on(60, 1.0f)}});
        CHECK(a.channels[0][4095] == 0.5f);
        engine->publish(dc_snapshot(adsr(0.002, 0.010, 1.0f, 0.030)));
        AudioBuffer b = play(*engine, 9600);
        const auto s = std::span<const float>(b.channels[0]);
        CHECK(s[0] < 0.51f); // follows from the next block, gliding
        CHECK(max_step(s) <= glide_bound(0.5));
        CHECK(std::fabs(s[4800] - 1.0f) < 1e-4f); // 100 ms: there
        CHECK(s[9599] == 1.0f);
        CHECK(engine->voices().info(0).stage == AmpEnvelope::Stage::sustain);
    }

    SECTION("a sustain moved to 0 while sustaining ends the note, gliding")
    {
        auto engine = start(adsr(0.002, 0.0, 0.8f, 0.030));
        (void)play(*engine, 2048, {{0, Command::make_note_on(60, 1.0f)}});
        engine->publish(dc_snapshot(adsr(0.002, 0.0, 0.0f, 0.030)));
        AudioBuffer b = play(*engine, 48000);
        const auto s = std::span<const float>(b.channels[0]);
        CHECK(max_step(s) <= glide_bound(0.8));
        CHECK(engine->voices().active_voices() == 0);
        CHECK(pun::test::all_zero(s.subspan(9600))); // gone within ~200 ms
    }

    SECTION("a shorter decay keeps its phase and runs the rest of the new time")
    {
        const std::int64_t d = 48000;   // 1 s
        const std::int64_t d2 = 9600;   // 0.2 s
        auto engine = start(adsr(0.0, 1.0, 0.25f, 0.030));
        const std::int64_t at = 128 * 94; // a block boundary, 25% into the decay
        AudioBuffer a = play(*engine, at, {{0, Command::make_note_on(60, 1.0f)}});
        engine->publish(dc_snapshot(adsr(0.0, 0.2, 0.25f, 0.030)));
        AudioBuffer b = play(*engine, d2);
        const auto s = std::span<const float>(b.channels[0]);
        CHECK(std::fabs(s[0] - a.channels[0][at - 1]) < 1e-3f); // no jump
        // Lands on S after (1 - p) of the new time (+- a frame).
        const double p = static_cast<double>(at) / static_cast<double>(d);
        const auto land = static_cast<std::int64_t>(std::llround((1.0 - p) * static_cast<double>(d2)));
        CHECK(s[static_cast<std::size_t>(land - 3)] > 0.25f);
        CHECK(s[static_cast<std::size_t>(land + 1)] == 0.25f);
        // On the same curve: halfway through the rest, the curve at the
        // phase halfway between p and 1.
        const double mid = 0.25 + 0.75 * AmpEnvelope::curve(p + (1.0 - p) / 2.0);
        CHECK(s[static_cast<std::size_t>(land / 2 - 1)] == Catch::Approx(mid).margin(2e-3));
    }

    SECTION("a release set to 0 mid-release still fades over 1 ms")
    {
        auto engine = start(adsr(0.002, 0.0, 1.0f, 2.0));
        AudioBuffer a = play(*engine, 4096, {{0, Command::make_note_on(60, 1.0f)}, {1000, Command::make_note_off(60)}});
        const float level = a.channels[0][4095];
        REQUIRE(level > 0.2f);
        engine->publish(dc_snapshot(adsr(0.002, 0.0, 1.0f, 0.0)));
        AudioBuffer b = play(*engine, 512);
        const auto s = std::span<const float>(b.channels[0]);
        CHECK(s[0] > 0.0f);
        CHECK(s[46] > 0.0f);                               // at least 1 ms (48 frames)
        CHECK(pun::test::all_zero(s.subspan(48)));         // and no more
        CHECK(max_step(s) <= level * 5.04 / 48.0 + 1e-6); // the curve's start over 48 frames
        CHECK(engine->voices().active_voices() == 0);
    }

    SECTION("an attack set to 0 mid-attack still rises over 1 ms")
    {
        auto engine = start(adsr(1.0, 0.0, 1.0f, 0.030));
        AudioBuffer a = play(*engine, 1280, {{0, Command::make_note_on(60, 1.0f)}});
        const float level = a.channels[0][1279];
        engine->publish(dc_snapshot(adsr(0.0, 0.0, 1.0f, 0.030)));
        AudioBuffer b = play(*engine, 256);
        const auto s = std::span<const float>(b.channels[0]);
        CHECK(s[46] < 1.0f);
        CHECK(s[47] == 1.0f);
        CHECK(max_step(s) <= (1.0 - level) / 48.0 + 1e-6);
    }

    SECTION("a longer release slows the release in progress, from where it is")
    {
        auto engine = start(adsr(0.0, 0.0, 1.0f, 0.1));
        AudioBuffer a = play(*engine, 1280, {{0, Command::make_note_on(60, 1.0f)}, {0, Command::make_note_off(60)}});
        engine->publish(dc_snapshot(adsr(0.0, 0.0, 1.0f, 1.0)));
        AudioBuffer b = play(*engine, 48000);
        const auto s = std::span<const float>(b.channels[0]);
        CHECK(std::fabs(s[0] - a.channels[0][1279]) < 1e-3f);
        // p = 1280 / 4800; the rest runs (1 - p) x 1 s.
        const auto land = static_cast<std::size_t>(std::llround((1.0 - 1280.0 / 4800.0) * 48000.0));
        CHECK(s[land - 3] > 0.0f);
        CHECK(pun::test::all_zero(s.subspan(land + 1)));
    }
}

TEST_CASE("A and B run the zone's one envelope in step", "[envelope][ab]")
{
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.prepare(rate, 128);
    const auto snapshot = [](const AmpEnvelopeSettings& amp) {
        auto s = dc_snapshot(amp);
        s->zone.b.sample = pun::test::dc_sample(1.0f, 20 * 48000);
        s->zone.b.root_key = 60;
        return s;
    };
    engine.publish(snapshot(adsr(0.010, 0.050, 0.4f, 0.1)));
    (void)play(engine, 1000, {{0, Command::make_note_on(60, 1.0f)}});
    const auto in_step = [&] {
        const auto a = engine.voices().info(0, SoundSlot::a);
        const auto b = engine.voices().info(0, SoundSlot::b);
        CHECK(a.stage == b.stage);
        CHECK(a.envelope_level == b.envelope_level);
    };
    in_step();
    engine.publish(snapshot(adsr(0.010, 0.2, 0.7f, 0.5)));
    (void)play(engine, 3000);
    in_step();
    (void)play(engine, 500, {{engine.sample_time(), Command::make_note_off(60)}});
    in_step();
    CHECK(engine.voices().info(0, SoundSlot::a).stage == AmpEnvelope::Stage::release);
}

TEST_CASE("ADSR changes every block run under the audio-thread guard", "[envelope][realtime][rt-guard]")
{
    pun::test::ViolationLog log;
    {
        EngineConfig config = pun::test::manual_pitch_cache({}, 0);
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        config.housekeeping_period = std::chrono::milliseconds{1};
        Engine engine(config);
        engine.prepare(rate, 256);
        const auto sample = pun::test::dc_sample(0.1f, 4 * 48000);
        std::vector<float> left(256);
        float* channels[] = {left.data()};
        BlockSizes blocks = BlockSizes::random(1, 256, 7);
        for (int i = 0; i < 2000; ++i) {
            if (i % 3 == 0) {
                auto s = pun::test::sampler_snapshot(sample, 60,
                                                     adsr(0.001 * (i % 50), 0.002 * (i % 30), 0.01f * static_cast<float>(i % 101),
                                                          0.001 * (i % 70)));
                engine.publish(std::move(s));
            }
            const auto note = static_cast<std::uint8_t>(60);
            if (i % 7 == 0) {
                (void)engine.push_command(Command::make_note_on(note, 0.8f, static_cast<std::uint32_t>(i % 100)));
            }
            if (i % 11 == 0) {
                (void)engine.push_command(Command::make_note_off(note, 0));
            }
            engine.render(channels, 1, blocks.next());
            pun::engine::Event e{};
            while (engine.pop_event(e)) {
            }
        }
    }
    CHECK(log.total() == 0);
}
