// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The filter envelope (issue #151, ADR 0174): each zone's filter has an ADSR
// of its own and a VEL amount. It runs per note, from the note on, and
// releases at the note off; the note still ends with its amp envelope. Env
// sweeps by Env x level x (1 - VEL x (1 - velocity)). A set from before it
// takes the amp ADSR (VEL 0) and renders exactly as it did.

#include "support/offline_render.hpp"
#include "support/platform_hash.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/amp_envelope.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/voice_filter.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

using Catch::Approx;
using pun::engine::AmpEnvelope;
using pun::engine::AmpEnvelopeSettings;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::FilterSettings;
using pun::engine::FilterType;
using pun::engine::ProjectSnapshot;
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

FilterSettings low_pass(double cutoff, double env, AmpEnvelopeSettings envelope, float vel = 0.0f)
{
    FilterSettings f;
    f.type = FilterType::low_pass;
    f.cutoff_hz = cutoff;
    f.resonance = 0.2f;
    f.env_octaves = env;
    f.envelope = envelope;
    f.env_velocity = vel;
    return f;
}

std::unique_ptr<ProjectSnapshot> a440(const FilterSettings& f, AmpEnvelopeSettings amp)
{
    auto s = pun::test::sampler_snapshot(pun::test::a440_sample(), 69, amp);
    s->zone.filter = f;
    return s;
}

AudioBuffer play(Engine& engine, std::int64_t frames, Script script = {}, BlockSizes blocks = BlockSizes::fixed(128))
{
    OfflineRenderOptions o;
    o.blocks = std::move(blocks);
    o.script = std::move(script);
    return pun::test::render_offline(engine, frames, o);
}

// The level an envelope at `e` has after `frames` frames, released after
// `off` frames (< 0: held).
float reference(const AmpEnvelopeSettings& e, std::int64_t frames, std::int64_t off = -1)
{
    AmpEnvelope env;
    env.start(e, rate);
    for (std::int64_t i = 0; i < frames; ++i) {
        if (i == off) {
            env.release();
        }
        (void)env.next();
    }
    if (frames == off) {
        env.release();
    }
    return env.level();
}

std::uint64_t fnv1a(const AudioBuffer& b)
{
    std::uint64_t h = 1469598103934665603ull;
    for (const auto& c : b.channels) {
        for (const float f : c) {
            std::uint32_t bits = 0;
            std::memcpy(&bits, &f, 4);
            for (int i = 0; i < 4; ++i) {
                h ^= (bits >> (8 * i)) & 0xFFu;
                h *= 1099511628211ull;
            }
        }
    }
    return h;
}

// A zone as a set from before ADR 0174 opens: the amp ADSR copied into the
// filter envelope, VEL 0. A and B (B shorter, so it ends first), LP or BP
// with a sweep up or down; root and live notes overlapping, random blocks.
AudioBuffer old_set_scene(FilterType type, double env)
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    Engine engine(config);
    engine.set_master_limit_on(false); // bit-exact MAIN
    engine.prepare(rate, 512);
    auto s = pun::test::sampler_snapshot(pun::test::a440_sample(), 69, adsr(0.005, 0.06, 0.5f, 0.04));
    s->zone.b.sample = pun::test::sine_sample(660.0, rate, 0.5, 0.3);
    s->zone.b.root_key = 69;
    s->zone.balance = 0.4f;
    s->zone.filter.type = type;
    s->zone.filter.cutoff_hz = 700.0;
    s->zone.filter.resonance = 0.5f;
    s->zone.filter.env_octaves = env;
    s->zone.filter.envelope = s->zone.amp; // what an old set opens with (set_file.cpp)
    s->zone.filter.env_velocity = 0.0f;
    engine.publish(std::move(s));
    return play(engine, 36000,
                {{0, Command::make_note_on(69, 1.0f)},
                 {2500, Command::make_note_on(72, 0.6f)},
                 {12000, Command::make_note_off(69)},
                 {15000, Command::make_note_on(64, 0.8f)},
                 {20000, Command::make_note_off(72)},
                 {30000, Command::make_note_off(64)}},
                BlockSizes::random(1, 512, 3));
}

} // namespace

TEST_CASE("filter envelope: its own ADSR, from the note on to its release at the note off", "[filter][filter-env]")
{
    // The filter: A 10 ms, D 100 ms, S 0.3, R 50 ms; the amp holds at 1 and
    // releases over 200 ms, so the note outlives the filter's release.
    const AmpEnvelopeSettings fenv = adsr(0.010, 0.100, 0.3f, 0.050);
    const AmpEnvelopeSettings amp = adsr(0.002, 0.0, 1.0f, 0.200);
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.prepare(rate, 512);
    engine.publish(a440(low_pass(500.0, 4.0, fenv), amp));
    constexpr std::int64_t off = 9600;
    std::int64_t t = 0;
    const auto step = [&](std::int64_t frames, Script script = {}) {
        (void)play(engine, frames, std::move(script));
        t += frames;
    };
    step(128, {{0, Command::make_note_on(69, 1.0f)}});
    while (t < 16000) {
        INFO("frame " << t);
        const auto info = engine.voices().info(0);
        CHECK(info.filter_envelope_level == reference(fenv, t, t >= off ? off : -1));
        // The amp envelope is not the filter's: it sits at 1 until the note off.
        if (t < off) {
            CHECK(info.envelope_level == 1.0f);
        }
        step(128, t == off ? Script{{off, Command::make_note_off(69)}} : Script{});
    }
    // The filter's release (50 ms) is over; the note sounds on in its amp
    // release, at the bare cutoff.
    CHECK(engine.voices().active_voices() == 1);
    CHECK(engine.voices().info(0).filter_envelope_level == 0.0f);
    CHECK(engine.voices().info(0).filter_cutoff_hz == Approx(500.0).epsilon(1e-6));
    // It ends with the amp envelope, 200 ms after the note off.
    step(off + 9600 + 256 - t);
    CHECK(engine.voices().active_voices() == 0);

    // The other way round: a long filter release does not keep the note.
    Engine other(pun::test::manual_pitch_cache({}, 0));
    other.prepare(rate, 512);
    other.publish(a440(low_pass(500.0, 4.0, adsr(0.001, 0.0, 1.0f, 2.0)), adsr(0.002, 0.0, 1.0f, 0.030)));
    (void)play(other, 4800, {{0, Command::make_note_on(69, 1.0f)}, {2400, Command::make_note_off(69)}});
    CHECK(other.voices().active_voices() == 0);
}

TEST_CASE("filter envelope: the cutoff follows it in octaves, and a new sound's defaults", "[filter][filter-env]")
{
    // Held at its sustain, the cutoff is cutoff x 2^(Env x S).
    for (const double env : {3.0, -2.0}) {
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.prepare(rate, 512);
        engine.publish(a440(low_pass(500.0, env, adsr(0.001, 0.02, 0.5f, 0.1)), adsr(0.002, 0.0, 1.0f, 0.03)));
        (void)play(engine, 4800, {{0, Command::make_note_on(69, 1.0f)}});
        CHECK(engine.voices().info(0).filter_cutoff_hz == Approx(500.0 * std::exp2(env * 0.5)).epsilon(1e-6));
    }
    // A new sound: A 1 ms, D 500 ms, S 0, R 300 ms, VEL 0; Env 0.
    const FilterSettings fresh;
    CHECK(fresh.envelope == adsr(0.001, 0.5, 0.0f, 0.3));
    CHECK(fresh.env_velocity == 0.0f);
    CHECK(fresh.env_octaves == 0.0);
    CHECK(pun::engine::SamplerZone{}.filter == fresh);
}

TEST_CASE("filter envelope: chord notes started at different times sweep independently", "[filter][filter-env]")
{
    const AmpEnvelopeSettings fenv = adsr(0.005, 0.300, 0.2f, 0.100);
    Engine engine(pun::test::manual_pitch_cache());
    engine.prepare(rate, 512);
    engine.publish(a440(low_pass(400.0, 5.0, fenv), adsr(0.002, 0.0, 1.0f, 0.05)));
    pun::test::fill_pitch_cache(engine, {72, 76});
    (void)play(engine, 128); // the copies are picked up
    const std::int64_t t0 = 128;
    // 69, then 72 200 ms later, then 76 100 ms after that.
    (void)play(engine, 19200,
               {{t0, Command::make_note_on(69, 1.0f)},
                {t0 + 9600, Command::make_note_on(72, 1.0f)},
                {t0 + 14400, Command::make_note_on(76, 1.0f)}});
    const std::int64_t now = t0 + 19200;
    float levels[3] = {};
    double cutoffs[3] = {};
    for (std::size_t s = 0; s < 3; ++s) {
        const auto info = engine.voices().info(s);
        REQUIRE(info.stage != AmpEnvelope::Stage::idle);
        levels[s] = info.filter_envelope_level;
        cutoffs[s] = info.filter_cutoff_hz;
    }
    CHECK(levels[0] == reference(fenv, now - t0));
    CHECK(levels[1] == reference(fenv, now - t0 - 9600));
    CHECK(levels[2] == reference(fenv, now - t0 - 14400));
    CHECK(levels[2] > levels[1]);
    CHECK(levels[1] > levels[0]);
    CHECK(cutoffs[2] > cutoffs[1]);
    CHECK(cutoffs[1] > cutoffs[0]);
    // Releasing one note releases only its own sweep.
    (void)play(engine, 1, {{now, Command::make_note_off(72)}});
    CHECK(engine.voices().info(0).filter_envelope_level == reference(fenv, now - t0 + 1));
    CHECK(engine.voices().info(1).filter_envelope_level == reference(fenv, now + 1 - t0 - 9600, now - t0 - 9600));
    CHECK(engine.voices().info(1).filter_envelope_level < reference(fenv, now + 1 - t0 - 9600));
}

TEST_CASE("filter envelope: VEL scales the sweep by velocity", "[filter][filter-env]")
{
    // Held at 1, Env +2 octaves on 500 Hz: the cutoff is 500 x 2^(2 x scale),
    // scale = 1 - VEL (1 - velocity).
    struct Case {
        float vel;
        float velocity;
        double scale;
    };
    for (const Case c : {Case{0.0f, 1.0f, 1.0}, Case{0.0f, 0.3f, 1.0}, Case{1.0f, 1.0f, 1.0}, Case{1.0f, 0.5f, 0.5},
                         Case{1.0f, 0.25f, 0.25}, Case{0.5f, 0.5f, 0.75}}) {
        INFO("VEL " << c.vel << " velocity " << c.velocity);
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.prepare(rate, 512);
        engine.publish(a440(low_pass(500.0, 2.0, pun::test::instant_envelope(), c.vel), adsr(0.002, 0.0, 1.0f, 0.03)));
        (void)play(engine, 2400, {{0, Command::make_note_on(69, c.velocity)}});
        CHECK(engine.voices().info(0).filter_cutoff_hz == Approx(500.0 * std::exp2(2.0 * c.scale)).epsilon(1e-5));
        CHECK(engine.voices().info(0).filter_envelope_level == 1.0f); // the level itself is before VEL
    }
    CHECK(pun::engine::filter_velocity_scale(0.5f, 0.5f) == 0.75f);
    CHECK(pun::engine::filter_velocity_scale(2.0f, 0.0f) == 0.0f); // clamped
    CHECK(pun::engine::filter_velocity_scale(std::nanf(""), 0.2f) == 1.0f);
}

TEST_CASE("filter envelope: it runs on while the filter is off, and a filter turned on finds it there",
          "[filter][filter-env]")
{
    const AmpEnvelopeSettings fenv = adsr(0.020, 0.400, 0.25f, 0.1);
    const AmpEnvelopeSettings amp = adsr(0.002, 0.0, 1.0f, 0.5); // the note outlives the filter's release
    FilterSettings f = low_pass(500.0, 3.0, fenv);
    f.type = FilterType::off;
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.prepare(rate, 512);
    engine.publish(a440(f, amp));
    (void)play(engine, 7040, {{0, Command::make_note_on(69, 1.0f)}});
    CHECK(engine.voices().info(0).filter_envelope_level == Approx(reference(fenv, 7040)).margin(1e-5));
    f.type = FilterType::low_pass;
    engine.publish(a440(f, amp));
    (void)play(engine, 7040);
    CHECK(engine.voices().info(0).filter_envelope_level == Approx(reference(fenv, 14080)).margin(1e-5));
    // Off again, released while off, on again in its release.
    f.type = FilterType::off;
    engine.publish(a440(f, amp));
    (void)play(engine, 4800, {{14080 + 1000, Command::make_note_off(69)}});
    f.type = FilterType::low_pass;
    engine.publish(a440(f, amp));
    (void)play(engine, 128);
    CHECK(engine.voices().info(0).filter_envelope_level ==
          Approx(reference(fenv, 14080 + 4800 + 128, 14080 + 1000)).margin(1e-5));
}

TEST_CASE("filter envelope: skip() lands where frame by frame does", "[filter][filter-env][envelope]")
{
    std::mt19937 rng(17);
    std::uniform_real_distribution<double> time(0.0, 0.05);
    std::uniform_real_distribution<float> level(0.0f, 1.0f);
    std::uniform_int_distribution<int> frames(0, 6000);
    for (int round = 0; round < 200; ++round) {
        const AmpEnvelopeSettings e = adsr(time(rng), time(rng), round % 5 == 0 ? 0.0f : level(rng), time(rng));
        AmpEnvelope stepped;
        AmpEnvelope skipped;
        stepped.start(e, rate);
        skipped.start(e, rate);
        for (int k = 0; k < 6; ++k) {
            const auto n = static_cast<std::uint64_t>(frames(rng));
            for (std::uint64_t i = 0; i < n; ++i) {
                (void)stepped.next();
            }
            skipped.skip(n);
            INFO("round " << round << " step " << k);
            REQUIRE(skipped.stage() == stepped.stage());
            REQUIRE(skipped.level() == Approx(stepped.level()).margin(1e-4)); // next() adds up float steps
            if (k == 2) {
                stepped.release();
                skipped.release();
            }
            if (k == 1) { // a sustain moved: it glides in both
                AmpEnvelopeSettings moved = e;
                moved.sustain_level = level(rng);
                stepped.retime(AmpEnvelope::times(moved, rate));
                skipped.retime(AmpEnvelope::times(moved, rate));
            }
        }
    }
}

TEST_CASE("filter envelope: a set from before it (the amp ADSR copied in, VEL 0) renders as it did",
          "[filter][filter-env][sets]")
{
    // The hashes of the same scenes rendered at 5f67186, before ADR 0174,
    // when Env followed the amp envelope.
    CHECK(fnv1a(old_set_scene(FilterType::low_pass, 3.5)) == pun::test::platform_hash(0x822ff25eca6a5923ull, 0x5974e4c6be4d5093ull, 0x5974e4c6be4d5093ull));
    CHECK(fnv1a(old_set_scene(FilterType::band_pass, -2.0)) == pun::test::platform_hash(0x1106a4a183030f9bull, 0xee31c537f182ea93ull, 0xee31c537f182ea93ull));
}

TEST_CASE("filter envelope changes every block run under the audio-thread guard",
          "[filter][filter-env][realtime][rt-guard]")
{
    pun::test::ViolationLog log;
    {
        EngineConfig config = pun::test::manual_pitch_cache({}, 0);
        config.voices = 4; // steals: the filter envelope moves with a stolen note
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        config.housekeeping_period = std::chrono::milliseconds{1};
        Engine engine(config);
        engine.prepare(rate, 256);
        const auto sample = pun::test::a440_sample();
        std::vector<float> left(256);
        std::vector<float> right(256);
        float* channels[] = {left.data(), right.data()};
        BlockSizes blocks = BlockSizes::random(1, 256, 11);
        for (int i = 0; i < 2000; ++i) {
            if (i % 3 == 0) {
                auto s = pun::test::sampler_snapshot(sample, 69, adsr(0.001, 0.02, 0.7f, 0.01 * (i % 4)));
                FilterSettings f = low_pass(200.0 + 37.0 * (i % 50), (i % 21) - 10.0,
                                            adsr(0.002 * (i % 7), 0.01 * (i % 11), 0.1f * static_cast<float>(i % 11),
                                                 0.005 * (i % 9)),
                                            0.1f * static_cast<float>(i % 11));
                f.type = (i / 40) % 3 == 0 ? FilterType::off : FilterType::low_pass; // off: it catches up
                s->zone.filter = f;
                engine.publish(std::move(s));
            }
            if (i % 5 == 0) {
                (void)engine.push_command(Command::make_note_on(static_cast<std::uint8_t>(69 + i % 3),
                                                                0.2f + 0.1f * static_cast<float>(i % 8),
                                                                static_cast<std::uint32_t>(i % 100)));
            }
            if (i % 13 == 0) {
                (void)engine.push_command(Command::make_note_off(static_cast<std::uint8_t>(69 + i % 3), 0));
            }
            if (i % 401 == 0) {
                (void)engine.panic();
            }
            engine.render(channels, 2, blocks.next());
            pun::engine::Event e{};
            while (engine.pop_event(e)) {
            }
            for (const float x : left) {
                REQUIRE(std::isfinite(x));
            }
        }
        CHECK(engine.voices().steals() > 0);
    }
    CHECK(log.total() == 0);
}
