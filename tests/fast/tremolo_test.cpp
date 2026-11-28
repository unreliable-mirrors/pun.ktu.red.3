// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// TREMOLO (issue #43, ADR 0060): the level follows the shape at a rate
// synced to the bar grid (1/2 to 1/32, straight, triplet or dotted) or FREE
// (0.10 to 20.00 Hz), with Depth, Shape, Stereo phase and Mix, and restarts
// on a scene launch (On Scene Launch).

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/fx_chain.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using pun::engine::Command;
using pun::engine::EffectParams;
using pun::engine::EffectTime;
using pun::engine::EffectType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::TremoloEffect;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr double beats_per_frame = 2.0 / rate; // 120 BPM
constexpr float max_step = 1.0f / 96.0f;       // the slew limit: a full swing per 2 ms at 48 kHz

EffectParams params(int division, int feel, float depth, int shape, float stereo = 0.0f)
{
    EffectParams p = pun::engine::default_effect_params(EffectType::tremolo);
    p.values[TremoloEffect::division] = static_cast<float>(division);
    p.values[TremoloEffect::feel] = static_cast<float>(feel);
    p.values[TremoloEffect::depth] = depth;
    p.values[TremoloEffect::shape] = static_cast<float>(shape);
    p.values[TremoloEffect::stereo_phase] = stereo;
    return p;
}

struct Gains {
    std::vector<float> left;
    std::vector<float> right;
};

// Runs `e` on a DC of 1 (so the output is the gain) for `blocks` blocks,
// the grid at 120 BPM from `beat`.
Gains run(TremoloEffect& e, std::size_t blocks, double& beat)
{
    Gains g;
    for (std::size_t b = 0; b < blocks; ++b) {
        std::vector<float> l(block, 1.0f);
        std::vector<float> r(block, 1.0f);
        e.set_time({beat, beats_per_frame});
        e.process(l.data(), r.data(), block);
        g.left.insert(g.left.end(), l.begin(), l.end());
        g.right.insert(g.right.end(), r.begin(), r.end());
        beat += beats_per_frame * block;
    }
    return g;
}

float max_jump(const std::vector<float>& s)
{
    float m = 0.0f;
    for (std::size_t i = 1; i < s.size(); ++i) {
        m = std::max(m, std::fabs(s[i] - s[i - 1]));
    }
    return m;
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

std::unique_ptr<Engine> dc_engine(float value)
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine->prepare(rate, block);
    engine->publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(value, 480000), 60,
                                                   pun::test::instant_envelope()));
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    return engine;
}

// One block; returns the grid's beat at its first frame.
double render(Engine& engine, std::vector<float>& left, std::vector<float>& right)
{
    left.assign(block, 0.0f);
    right.assign(block, 0.0f);
    float* outputs[] = {left.data(), right.data()};
    engine.render(outputs, 2, block);
    Event e{};
    while (engine.pop_event(e)) {
    }
    return engine.grid_beat_position();
}

} // namespace

TEST_CASE("tremolo: shapes, divisions and parameters", "[fx][tremolo]")
{
    CHECK(pun::engine::valid_effect_type(EffectType::tremolo));
    CHECK(std::string(pun::engine::effect_type_name(EffectType::tremolo)) == "TREMOLO");
    CHECK(pun::engine::make_effect(EffectType::tremolo) != nullptr);

    // Cycles in beats (quarter notes).
    CHECK(TremoloEffect::cycle_beats(0, 0) == 2.0);   // 1/2
    CHECK(TremoloEffect::cycle_beats(1, 0) == 1.0);   // 1/4
    CHECK(TremoloEffect::cycle_beats(2, 0) == 0.5);   // 1/8
    CHECK(TremoloEffect::cycle_beats(3, 0) == 0.25);  // 1/16
    CHECK(TremoloEffect::cycle_beats(4, 0) == 0.125); // 1/32
    CHECK(TremoloEffect::cycle_beats(2, 1) == Catch::Approx(1.0 / 3.0)); // 1/8T
    CHECK(TremoloEffect::cycle_beats(2, 2) == 0.75);                      // 1/8D
    CHECK(TremoloEffect::cycle_beats(0, 2) == 3.0);                       // 1/2D
    CHECK(std::string(TremoloEffect::division_name(3, 1)) == "1/16T");

    // Levels: 1 is full level.
    using T = TremoloEffect;
    CHECK(T::level(T::sine, 0.0) == 1.0f);
    CHECK(T::level(T::sine, 0.5) == Catch::Approx(0.0).margin(1e-7));
    CHECK(T::level(T::sine, 0.25) == Catch::Approx(0.5));
    CHECK(T::level(T::triangle, 0.0) == 1.0f);
    CHECK(T::level(T::triangle, 0.25) == 0.5f);
    CHECK(T::level(T::triangle, 0.5) == 0.0f);
    CHECK(T::level(T::square, 0.1) == 1.0f);
    CHECK(T::level(T::square, 0.6) == 0.0f);
    CHECK(T::level(T::saw_up, 0.25) == 0.25f);
    CHECK(T::level(T::saw_down, 0.25) == 0.75f);
    CHECK(T::level(T::sine, 1.25) == T::level(T::sine, 0.25)); // wraps

    CHECK(TremoloEffect{}.tail_frames() == 0);
}

TEST_CASE("tremolo: depth 0 is bit-exact pass-through", "[fx][tremolo]")
{
    for (int shape = 0; shape < TremoloEffect::shape_count; ++shape) {
        CAPTURE(shape);
        TremoloEffect e;
        e.prepare(rate, block);
        e.set_params(params(4, 1, 0.0f, shape, 90.0f));
        double beat = 0.3;
        for (int b = 0; b < 20; ++b) {
            std::vector<float> l(block);
            std::vector<float> r(block);
            for (std::uint32_t i = 0; i < block; ++i) {
                l[i] = std::sin(0.01f * static_cast<float>(i + b * block));
                r[i] = -0.3f + 1e-30f * static_cast<float>(i);
            }
            const auto l0 = l;
            const auto r0 = r;
            e.set_time({beat, beats_per_frame});
            e.process(l.data(), r.data(), block);
            REQUIRE(l == l0);
            REQUIRE(r == r0);
            beat += beats_per_frame * block;
        }
    }

    // Back to 0 from a depth: once the gain has slewed back, bit-exact again.
    TremoloEffect e;
    e.prepare(rate, block);
    e.set_params(params(2, 0, 1.0f, TremoloEffect::square));
    double beat = 0.0;
    (void)run(e, 10, beat);
    e.set_params(params(2, 0, 0.0f, TremoloEffect::square));
    (void)run(e, 2, beat);
    std::vector<float> l(block, 0.7f);
    std::vector<float> r(block, -0.2f);
    e.set_time({beat, beats_per_frame});
    e.process(l.data(), r.data(), block);
    CHECK(l == std::vector<float>(block, 0.7f));
    CHECK(r == std::vector<float>(block, -0.2f));
}

TEST_CASE("tremolo: the level follows the shape at the synced rate", "[fx][tremolo]")
{
    struct Case {
        int division;
        int feel;
        int shape;
        float depth;
    };
    // SINE and TRIANGLE are below the slew limit: they follow exactly.
    const Case cases[] = {
        {1, 0, TremoloEffect::sine, 1.0f},     // 1/4: one cycle per beat
        {2, 1, TremoloEffect::sine, 0.6f},     // 1/8T
        {0, 2, TremoloEffect::triangle, 1.0f}, // 1/2D
        {3, 0, TremoloEffect::triangle, 0.5f}, // 1/16
        {4, 0, TremoloEffect::sine, 1.0f},     // 1/32
    };
    for (const auto& c : cases) {
        CAPTURE(c.division, c.feel, c.shape, c.depth);
        TremoloEffect e;
        e.prepare(rate, block);
        e.set_params(params(c.division, c.feel, c.depth, c.shape));
        const double start = 7.3; // anywhere on the grid
        double beat = start;
        const Gains g = run(e, 400, beat);
        const double cycle = TremoloEffect::cycle_beats(c.division, c.feel);
        for (std::size_t i = 0; i < g.left.size(); ++i) {
            const double b = start + beats_per_frame * static_cast<double>(i);
            const float expected = 1.0f - c.depth * (1.0f - TremoloEffect::level(c.shape, b / cycle));
            CAPTURE(i);
            REQUIRE(g.left[i] == Catch::Approx(expected).margin(1e-5));
            REQUIRE(g.right[i] == g.left[i]); // no stereo phase
        }
    }
}

TEST_CASE("tremolo: SQUARE and SAW edges are softened, no clicks", "[fx][tremolo]")
{
    for (const int shape : {TremoloEffect::square, TremoloEffect::saw_up, TremoloEffect::saw_down}) {
        CAPTURE(shape);
        TremoloEffect e;
        e.prepare(rate, block);
        e.set_params(params(4, 1, 1.0f, shape)); // 1/32T: the fastest synced rate
        double beat = 0.0;
        Gains g = run(e, 200, beat);
        CHECK(max_jump(g.left) <= max_step * 1.0001f);
        // The swing is still full.
        float lo = 1.0f;
        float hi = 0.0f;
        for (const float v : g.left) {
            lo = std::min(lo, v);
            hi = std::max(hi, v);
        }
        CHECK(lo < 0.05f);
        CHECK(hi == 1.0f);
    }

    // A square settles on its plateaus: the middle of each half is exact.
    TremoloEffect e;
    e.prepare(rate, block);
    e.set_params(params(1, 0, 0.75f, TremoloEffect::square)); // 1/4: 24000 frames
    double beat = 0.0;
    const Gains g = run(e, 400, beat);
    CHECK(g.left[6000] == 1.0f);
    CHECK(g.left[18000] == 0.25f);
    CHECK(g.left[30000] == 1.0f);

    // A change of rate, shape or depth jumps nowhere either.
    TremoloEffect f;
    f.prepare(rate, block);
    f.set_params(params(1, 0, 1.0f, TremoloEffect::sine));
    beat = 0.1;
    Gains all = run(f, 30, beat);
    const EffectParams changes[] = {params(3, 2, 1.0f, TremoloEffect::sine), params(3, 2, 1.0f, TremoloEffect::square),
                                    params(0, 1, 0.2f, TremoloEffect::saw_up), params(4, 0, 1.0f, TremoloEffect::triangle)};
    for (const auto& p : changes) {
        f.set_params(p);
        const Gains part = run(f, 30, beat);
        all.left.insert(all.left.end(), part.left.begin(), part.left.end());
    }
    CHECK(max_jump(all.left) <= max_step * 1.0001f);
}

TEST_CASE("tremolo: stereo phase leads the right side", "[fx][tremolo]")
{
    for (const float degrees : {90.0f, 180.0f, 45.0f}) {
        CAPTURE(degrees);
        TremoloEffect e;
        e.prepare(rate, block);
        e.set_params(params(1, 0, 1.0f, TremoloEffect::sine, degrees));
        double beat = 2.0;
        const Gains g = run(e, 200, beat);
        const double lead = static_cast<double>(degrees) / 360.0;
        for (std::size_t i = 0; i < g.left.size(); i += 37) {
            const double b = 2.0 + beats_per_frame * static_cast<double>(i);
            CAPTURE(i);
            REQUIRE(g.left[i] == Catch::Approx(TremoloEffect::level(TremoloEffect::sine, b)).margin(1e-5));
            REQUIRE(g.right[i] == Catch::Approx(TremoloEffect::level(TremoloEffect::sine, b + lead)).margin(1e-5));
        }
        if (degrees == 180.0f) { // opposite: the two sides sum to full level
            for (std::size_t i = 0; i < g.left.size(); i += 101) {
                REQUIRE(g.left[i] + g.right[i] == Catch::Approx(1.0f).margin(1e-5));
            }
        }
    }
    // Out of range: clamped to 0..180.
    TremoloEffect e;
    e.prepare(rate, block);
    e.set_params(params(1, 0, 1.0f, TremoloEffect::sine, 720.0f));
    double beat = 0.0;
    const Gains g = run(e, 2, beat);
    CHECK(g.left[0] == 1.0f);
    CHECK(g.right[0] == Catch::Approx(0.0f).margin(1e-6));
}

TEST_CASE("tremolo: FREE runs at its rate in Hz, clamped to 0.10..20.00", "[fx][tremolo]")
{
    TremoloEffect e;
    e.prepare(rate, block);
    EffectParams p = params(1, 0, 1.0f, TremoloEffect::sine);
    p.values[TremoloEffect::rate_mode] = 1.0f;
    p.values[TremoloEffect::free_hz] = 3.0f;
    e.set_params(p);
    double beat = 123.4; // the grid has no say
    const Gains g = run(e, 300, beat);
    for (std::size_t i = 0; i < g.left.size(); i += 53) {
        const double phase = 3.0 * static_cast<double>(i) / rate;
        REQUIRE(g.left[i] == Catch::Approx(TremoloEffect::level(TremoloEffect::sine, phase)).margin(1e-4));
    }

    // Clamped: 100 Hz runs at 20, 0 at 0.1.
    p.values[TremoloEffect::free_hz] = 100.0f;
    e.set_params(p);
    e.reset();
    (void)run(e, 3, beat);
    CHECK(e.free_phase() == Catch::Approx(20.0 * 3 * block / rate));
    p.values[TremoloEffect::free_hz] = 0.0f;
    e.set_params(p);
    e.reset();
    (void)run(e, 3, beat);
    CHECK(e.free_phase() == Catch::Approx(0.1 * 3 * block / rate));

    // restart() sets the phase to 0.
    e.restart();
    CHECK(e.free_phase() == 0.0);
}

TEST_CASE("tremolo: restart re-anchors the phase, unless On Scene Launch is off", "[fx][tremolo]")
{
    TremoloEffect e;
    e.prepare(rate, block);
    e.set_params(params(2, 1, 1.0f, TremoloEffect::sine)); // 1/8T: not on the bar lines
    double beat = 0.0;
    (void)run(e, 50, beat);
    CHECK(e.anchor_beat() == 0.0);

    const double launch = beat;
    e.set_time({beat, beats_per_frame});
    e.restart();
    CHECK(e.anchor_beat() == launch);
    const Gains g = run(e, 100, beat);
    const double cycle = TremoloEffect::cycle_beats(2, 1);
    // Phase 0 (full level) at the launch, reached within 2 ms by the slew limit.
    for (std::size_t i = 96; i < g.left.size(); i += 41) {
        const double b = beats_per_frame * static_cast<double>(i);
        REQUIRE(g.left[i] == Catch::Approx(TremoloEffect::level(TremoloEffect::sine, b / cycle)).margin(1e-5));
    }
    CHECK(max_jump(g.left) <= max_step * 1.0001f);

    // reset() goes back to the grid's origin.
    e.reset();
    CHECK(e.anchor_beat() == 0.0);

    // On Scene Launch off: restart does nothing.
    EffectParams p = params(2, 1, 1.0f, TremoloEffect::sine);
    p.values[TremoloEffect::on_scene_launch] = 0.0f;
    e.set_params(p);
    e.set_time({beat, beats_per_frame});
    e.restart();
    CHECK(e.anchor_beat() == 0.0);
}

TEST_CASE("tremolo: copy_state_from carries the phase over", "[fx][tremolo]")
{
    TremoloEffect a;
    TremoloEffect b;
    a.prepare(rate, block);
    b.prepare(rate, block);
    EffectParams p = params(2, 0, 0.8f, TremoloEffect::square);
    p.values[TremoloEffect::rate_mode] = 1.0f;
    p.values[TremoloEffect::free_hz] = 7.0f;
    a.set_params(p);
    b.set_params(p);
    double beat = 0.0;
    (void)run(a, 33, beat);
    b.copy_state_from(a);
    double beat_b = beat;
    const Gains ga = run(a, 20, beat);
    const Gains gb = run(b, 20, beat_b);
    CHECK(ga.left == gb.left);
    CHECK(ga.right == gb.right);
}

TEST_CASE("tremolo: in a track's chain, synced to the grid while the transport is stopped", "[fx][tremolo][engine]")
{
    auto engine = dc_engine(0.5f);
    std::vector<float> l;
    std::vector<float> r;
    (void)render(*engine, l, r);
    const float dry = l[block / 2];
    REQUIRE(dry > 0.0f);
    REQUIRE(engine->transport_mode() != Engine::transport_playing);

    REQUIRE(engine->set_track_fx(0, 1, EffectType::tremolo));
    const auto set = [&](std::size_t index, float v) { REQUIRE(engine->set_track_fx_param(0, 1, index, v)); };
    set(TremoloEffect::division, 1.0f); // 1/4
    set(TremoloEffect::depth, 1.0f);
    set(TremoloEffect::stereo_phase, 180.0f);
    const auto status = engine->track_fx(0);
    CHECK(status.slots[1].type == EffectType::tremolo);
    CHECK(status.slots[1].params.values[TremoloEffect::division] == 1.0f);

    for (int b = 0; b < 12; ++b) { // past the 20 ms fade-in
        (void)render(*engine, l, r);
    }
    for (int b = 0; b < 400; ++b) {
        const double beat = render(*engine, l, r);
        for (std::uint32_t i = 0; i < block; i += 16) {
            const double at = beat + beats_per_frame * static_cast<double>(i);
            CAPTURE(b, i);
            REQUIRE(l[i] / dry == Catch::Approx(TremoloEffect::level(TremoloEffect::sine, at)).margin(1e-4));
            REQUIRE(r[i] / dry == Catch::Approx(TremoloEffect::level(TremoloEffect::sine, at + 0.5)).margin(1e-4));
        }
    }

    // Mix: half dry, half tremolo.
    REQUIRE(engine->set_track_fx_mix(0, 1, 0.5f));
    for (int b = 0; b < 12; ++b) {
        (void)render(*engine, l, r);
    }
    const double beat = render(*engine, l, r);
    for (std::uint32_t i = 0; i < block; i += 16) {
        const double at = beat + beats_per_frame * static_cast<double>(i);
        REQUIRE(l[i] / dry ==
                Catch::Approx(0.5f + 0.5f * TremoloEffect::level(TremoloEffect::sine, at)).margin(1e-4));
    }

    // A scene launch restarts it from the block it lands in.
    REQUIRE(engine->restart_track_fx(0));
    CHECK_FALSE(engine->restart_track_fx(engine->track_count()));
    const double launch = render(*engine, l, r);
    const auto unit = engine->track_fx_chain(0)->unit(1);
    const auto& tremolo = static_cast<const TremoloEffect&>(*unit->instance[unit->live]);
    CHECK(tremolo.anchor_beat() == launch);
}

TEST_CASE("tremolo: running and restarting in every slot doesn't allocate or lock on the audio thread",
          "[fx][tremolo][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            engine.publish(t, pun::test::sampler_snapshot(pun::test::dc_sample(0.02f, 96000), 60,
                                                          pun::test::instant_envelope()));
            REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, static_cast<std::uint8_t>(t))));
            for (std::size_t s = 0; s < 4; ++s) {
                REQUIRE(engine.set_track_fx(t, s, EffectType::tremolo));
            }
        }
        std::vector<float> l;
        std::vector<float> r;
        for (int round = 0; round < 40; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                const auto k = static_cast<std::size_t>(round * 5 + static_cast<int>(t) * 3);
                (void)engine.set_track_fx_param(t, k % 4, k % 8, static_cast<float>(k % 5));
                if (k % 3 == 0) {
                    (void)engine.restart_track_fx(t);
                }
                if (k % 7 == 0) {
                    (void)engine.move_track_fx(t, k % 3, 1);
                }
            }
            for (int b = 0; b < 3; ++b) {
                (void)render(engine, l, r);
                for (const float v : l) {
                    REQUIRE(std::isfinite(v));
                }
            }
        }
        CHECK(log.total() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
