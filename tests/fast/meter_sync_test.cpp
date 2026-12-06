// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Synced cycles count from where the meter started (issue #286, ADR 0327).
// FREE synced timing (a synced LFO, RANDOM's and ENV's GRID, STEP, the TRACK
// FX synced cycle: TREMOLO) counts from the meter anchor, the grid beat where
// the current meter started (0 if it never changed); SCENE retrigger from the
// later of the scene launch and the meter anchor. So after a change to 3/4
// mid-play a one-bar cycle starts on every new bar line.
//
// 48 kHz, 120 BPM: a beat is 24000 frames. Here the meter changes to 3/4
// on the bar line at beat 4 (frame 96000): bar lines at 4, 7, 10 ... A SCENE
// case launches a scene on beat 2 first (quantize BEAT).

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/scene.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <vector>

using Catch::Approx;
using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
constexpr std::int64_t beat_frames = 24000;
constexpr double meter_at = 4.0;  // the 3/4 bar line where the new meter starts
constexpr double launch_at = 2.0; // SCENE: the scene's beat

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// The beat a cycle counts from at grid beat `b`: the origin until the meter
// changes (0 for FREE, the launch for SCENE), the meter's bar line after.
double origin_of(double b, bool scene)
{
    if (b >= meter_at - 1e-9) {
        return meter_at;
    }
    if (scene) {
        return b >= launch_at - 1e-9 ? launch_at : 0.0;
    }
    return 0.0;
}

double beats_per_bar_of(double b)
{
    return b >= meter_at - 1e-9 ? 3.0 : 4.0;
}

// Distance (in cycles) from position `p` to the nearest whole cycle.
double off_whole(double p)
{
    return std::fabs(p - std::round(p));
}

// The engine, started, with a scene whose only clip (empty) is on track 0:
// launching it restarts SCENE modulators and track 0's TREMOLO.
struct Rig {
    std::unique_ptr<Engine> engine;
    SceneId scene = no_scene;
    std::uint32_t generation = 0;
    std::int64_t frame = 0;

    explicit Rig(std::uint32_t max_block)
    {
        engine = std::make_unique<Engine>(manual_config());
        engine->set_master_limit_on(false);
        engine->prepare(rate, max_block);
        ClipContents c;
        c.beats = 4;
        const ClipId clip = engine->clip_store().create(c);
        SceneContents contents;
        contents.slots = {clip};
        scene = engine->create_scene(contents);
        generation = static_cast<std::uint32_t>(engine->scene_store().generation());
        REQUIRE(engine->push_command(Command::make_transport(TransportAction::start)));
    }

    // Renders `total` frames in blocks of `block`, pushing the meter change
    // early (it waits for the bar line at beat 4) and, for SCENE, the launch
    // within beat 1 (it lands on beat 2). `check` runs after each block, with
    // the grid beat at its first frame.
    void run(std::int64_t total, std::uint32_t block, bool scene_launch, float* left, float* right,
             const std::function<void(double)>& check)
    {
        for (const std::int64_t end = frame + total; frame < end; frame += block) {
            if (!meter_sent && frame >= beat_frames / 8) {
                REQUIRE(engine->push_command(Command::make_set_beats_per_bar(3)));
                meter_sent = true;
            }
            if (scene_launch && !launch_sent && frame >= beat_frames + beat_frames / 2) {
                REQUIRE(engine->push_command(Command::make_launch_scene(scene, generation, LaunchQuantize::beat)));
                launch_sent = true;
            }
            float* outputs[] = {left, right};
            engine->render(outputs, 2, block);
            Event e{};
            while (engine->pop_event(e)) {
            }
            check(engine->grid_beat_position());
        }
    }

    void check_meter() const
    {
        REQUIRE(meter_sent);
        CHECK(engine->beats_per_bar() == 3);
        CHECK(engine->meter_beat() == 4);
    }

    bool meter_sent = false;
    bool launch_sent = false;
};

ModulatorSettings step_12_16(StepRetrigger retrigger)
{
    ModulatorSettings s = default_modulator_settings(ModType::step);
    s.values[static_cast<std::size_t>(StepSetting::count)] = static_cast<float>(StepCount::twelve);
    s.values[static_cast<std::size_t>(StepSetting::length)] = 0.0f; // 1/16
    s.values[static_cast<std::size_t>(StepSetting::glide_ms)] = 0.0f;
    s.values[static_cast<std::size_t>(StepSetting::retrigger)] = static_cast<float>(retrigger);
    for (std::size_t i = 0; i < step_max_count; ++i) {
        s.values[step_value_setting(i)] = static_cast<float>(i + 1) / 17.0f;
    }
    return s;
}

ModulatorSettings lfo_1_bar(LfoRetrigger retrigger)
{
    ModulatorSettings s = default_modulator_settings(ModType::lfo);
    s.values[static_cast<std::size_t>(LfoSetting::shape)] = static_cast<float>(LfoShape::saw);
    s.values[static_cast<std::size_t>(LfoSetting::rate_mode)] = static_cast<float>(LfoRateMode::synced);
    s.values[static_cast<std::size_t>(LfoSetting::division)] = 5.0f; // 1 bar
    s.values[static_cast<std::size_t>(LfoSetting::retrigger)] = static_cast<float>(retrigger);
    return s;
}

constexpr std::uint32_t random_seed = 1234;

ModulatorSettings random_1_bar()
{
    ModulatorSettings s = default_modulator_settings(ModType::random);
    s.values[static_cast<std::size_t>(RandomSetting::trigger)] = static_cast<float>(RandomTrigger::grid);
    s.values[static_cast<std::size_t>(RandomSetting::division)] = 4.0f; // 1 bar
    s.values[static_cast<std::size_t>(RandomSetting::seed)] = static_cast<float>(random_seed);
    s.values[static_cast<std::size_t>(RandomSetting::smoothing_ms)] = 0.0f;
    return s;
}

// M1 set to `m`, on track 0's Level (the modulator runs only when assigned).
void use_modulator(Engine& engine, const ModulatorSettings& m)
{
    REQUIRE(engine.set_modulator(0, m) == ModResult::ok);
    ModAssignment a;
    a.modulator = 0;
    a.target = channel_address(0, ChannelParam::level);
    a.from = 0.0f;
    a.to = 0.5f;
    REQUIRE(engine.assign_modulation(a) == ModResult::ok);
}

} // namespace

TEST_CASE("meter sync: after a change to 3/4 mid-play, a 12 x 1/16 STEP starts on every new bar line",
          "[modulation][step][meter][engine]")
{
    for (const bool scene : {false, true}) {
        // 32 frames a block (one sub-block: the step after it is the block's
        // first frame's); 500 (the bar line inside a block: the last
        // sub-block's step, at 480 frames in).
        for (const std::uint32_t block : {32u, 500u}) {
            CAPTURE(scene, block);
            Rig rig(block);
            use_modulator(*rig.engine, step_12_16(scene ? StepRetrigger::scene : StepRetrigger::free));
            std::set<std::int64_t> bars_started;
            float l[512];
            float r[512];
            const std::uint32_t last = (block - 1) / mod_sub_block * mod_sub_block;
            rig.run(16 * beat_frames, block, scene, l, r, [&](double b0) {
                const double b = b0 + static_cast<double>(last) * 2.0 / rate;
                const double origin = origin_of(b, scene);
                const double pos = (b - origin) / 0.25; // in steps
                if (off_whole(pos) < 1e-5) {
                    return; // within a hair of a step boundary
                }
                const auto p = static_cast<std::int64_t>(std::floor(pos));
                const int expected = static_cast<int>(p % 12);
                INFO("beat " << b);
                REQUIRE(rig.engine->modulator_step(0) == expected);
                if (b >= meter_at) {
                    // Within the first 1/16 of a bar of the new meter: step 1.
                    const double from = b - meter_at;
                    if (from - 3.0 * std::floor(from / 3.0) < 0.25) {
                        REQUIRE(rig.engine->modulator_step(0) == 0);
                        bars_started.insert(static_cast<std::int64_t>(std::floor(from / 3.0)));
                    }
                }
            });
            rig.check_meter();
            CHECK(bars_started.size() >= 4); // bar lines at 4, 7, 10, 13
        }
    }
}

TEST_CASE("meter sync: after a change to 3/4 mid-play, a 1-bar LFO starts on every new bar line",
          "[modulation][lfo][meter][engine]")
{
    for (const bool scene : {false, true}) {
        CAPTURE(scene);
        Rig rig(32);
        use_modulator(*rig.engine, lfo_1_bar(scene ? LfoRetrigger::scene : LfoRetrigger::free));
        float l[32];
        float r[32];
        std::size_t checked = 0;
        rig.run(16 * beat_frames, 32, scene, l, r, [&](double b) {
            const double pos = (b - origin_of(b, scene)) / beats_per_bar_of(b);
            if (off_whole(pos) < 1e-5) {
                return;
            }
            INFO("beat " << b);
            REQUIRE(rig.engine->modulator_output(0) == Approx(pos - std::floor(pos)).margin(1e-5));
            ++checked;
        });
        rig.check_meter();
        CHECK(checked > 10000);
    }
}

TEST_CASE("meter sync: after a change to 3/4 mid-play, a 1-bar RANDOM draws on every new bar line",
          "[modulation][random][meter][engine]")
{
    Rig rig(32);
    use_modulator(*rig.engine, random_1_bar());
    float l[32];
    float r[32];
    std::size_t checked = 0;
    rig.run(16 * beat_frames, 32, false, l, r, [&](double b) {
        const double pos = (b - origin_of(b, false)) / beats_per_bar_of(b);
        if (off_whole(pos) < 1e-5) {
            return;
        }
        INFO("beat " << b);
        const auto k = static_cast<std::int64_t>(std::floor(pos));
        REQUIRE(rig.engine->modulator_output(0) == random_value(random_seed, 0, k));
        ++checked;
    });
    rig.check_meter();
    CHECK(checked > 10000);
}

TEST_CASE("meter sync: after a change to 3/4 mid-play, a 1/2D (one 3/4 bar) TREMOLO starts on every new bar line",
          "[fx][tremolo][meter][engine]")
{
    for (const bool scene : {false, true}) {
        CAPTURE(scene);
        constexpr std::uint32_t block = 128;
        Rig rig(block);
        rig.engine->publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.5f, 960000), 60,
                                                           pun::test::instant_envelope()));
        REQUIRE(rig.engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
        std::vector<float> l(block);
        std::vector<float> r(block);
        float dry = 0.0f;
        rig.run(block, block, false, l.data(), r.data(), [&](double) { dry = l[block / 2]; });
        REQUIRE(dry > 0.0f);
        REQUIRE(rig.engine->set_track_fx(0, 1, EffectType::tremolo));
        REQUIRE(rig.engine->set_track_fx_param(0, 1, TremoloEffect::division, 0.0f)); // 1/2
        REQUIRE(rig.engine->set_track_fx_param(0, 1, TremoloEffect::feel, 2.0f));     // dotted: 3 beats
        REQUIRE(rig.engine->set_track_fx_param(0, 1, TremoloEffect::depth, 1.0f));
        REQUIRE(rig.engine->set_track_fx_param(0, 1, TremoloEffect::shape, static_cast<float>(TremoloEffect::sine)));
        std::size_t checked = 0;
        rig.run(14 * beat_frames, block, scene, l.data(), r.data(), [&](double b0) {
            for (std::uint32_t i = 0; i < block; i += 16) {
                const double b = b0 + 2.0 / rate * static_cast<double>(i);
                // Past the fade-in and the slew after each jump (the launch,
                // the meter change): a quarter beat after them.
                const bool settled = b > 0.5 && !(b >= launch_at && b < launch_at + 0.25) &&
                                     !(b >= meter_at && b < meter_at + 0.25);
                if (!settled) {
                    continue;
                }
                const double origin = origin_of(b, scene);
                const float gain = TremoloEffect::level(TremoloEffect::sine, (b - origin) / 3.0);
                INFO("beat " << b);
                REQUIRE(l[i] / dry == Approx(gain).margin(1e-4));
                REQUIRE(r[i] / dry == Approx(gain).margin(1e-4));
                ++checked;
            }
        });
        rig.check_meter();
        CHECK(checked > 10000);
    }
}

TEST_CASE("meter sync: a meter change with synced modulators and TREMOLO doesn't allocate or lock",
          "[meter][modulation][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.5f, 960000), 60,
                                                      pun::test::instant_envelope()));
        ClipContents c;
        c.beats = 4;
        const ClipId clip = engine.clip_store().create(c);
        SceneContents contents;
        contents.slots = {clip};
        const SceneId scene = engine.create_scene(contents);
        const auto generation = static_cast<std::uint32_t>(engine.scene_store().generation());
        REQUIRE(engine.set_modulator(0, step_12_16(StepRetrigger::scene)) == ModResult::ok);
        REQUIRE(engine.set_modulator(1, lfo_1_bar(LfoRetrigger::free)) == ModResult::ok);
        REQUIRE(engine.set_modulator(2, random_1_bar()) == ModResult::ok);
        ModulatorSettings env = default_modulator_settings(ModType::env);
        env.values[static_cast<std::size_t>(EnvSetting::trigger)] = static_cast<float>(EnvTrigger::grid);
        REQUIRE(engine.set_modulator(3, env) == ModResult::ok);
        for (std::size_t m = 0; m < 4; ++m) {
            ModAssignment a;
            a.modulator = static_cast<std::uint8_t>(m);
            a.target = channel_address(0, ChannelParam::level);
            a.from = 0.0f;
            a.to = 0.1f;
            REQUIRE(engine.assign_modulation(a) == ModResult::ok);
        }
        REQUIRE(engine.set_track_fx(0, 1, EffectType::tremolo));
        REQUIRE(engine.set_track_fx_param(0, 1, TremoloEffect::feel, 2.0f));
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        std::vector<float> l(500);
        std::vector<float> r(500);
        float* outputs[] = {l.data(), r.data()};
        for (int round = 0; round < 12; ++round) {
            REQUIRE(engine.push_command(Command::make_set_beats_per_bar(round % 2 == 0 ? 3u : 4u)));
            REQUIRE(engine.push_command(Command::make_launch_scene(scene, generation, LaunchQuantize::beat)));
            for (int b = 0; b < 400; ++b) { // 200000 frames: past the next bar line
                engine.render(outputs, 2, 500);
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
        }
        CHECK(log.total() == 0);
    }
}
