// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The LFO modulator (issue #109, ADR 0064, 0137): five shapes (SINE,
// TRIANGLE, SAW, SQUARE, S&H), a rate synced to the bar grid (1/32 .. 8
// bars, straight / triplet / dotted) or FREE in Hz, a phase offset, and
// retrigger FREE / NOTE (a track's note-ons after its MIDI FX, at their
// frame) / SCENE (a scene launch, at its frame). A modulator's value in a
// sub-block is its value at the sub-block's first frame.
//
// Most cases drive the matrix directly: M1 on a track's Level, UNI at depth
// 1, so the sub-block's sum is the LFO's value. The engine cases read
// modulator_output() after 32-frame blocks: the value at the block's first
// frame.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clock.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/scene.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <set>
#include <vector>

using Catch::Approx;
using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
constexpr double pi = 3.14159265358979323846;

double frac(double x)
{
    return x - std::floor(x);
}

ModulatorSettings lfo(LfoShape shape, LfoRateMode mode = LfoRateMode::synced, float division = 3.0f,
                      float hz = 1.0f, LfoRetrigger retrigger = LfoRetrigger::free)
{
    ModulatorSettings s = default_modulator_settings(ModType::lfo);
    s.values[static_cast<std::size_t>(LfoSetting::shape)] = static_cast<float>(shape);
    s.values[static_cast<std::size_t>(LfoSetting::rate_mode)] = static_cast<float>(mode);
    s.values[static_cast<std::size_t>(LfoSetting::division)] = division;
    s.values[static_cast<std::size_t>(LfoSetting::free_hz)] = hz;
    s.values[static_cast<std::size_t>(LfoSetting::retrigger)] = static_cast<float>(retrigger);
    return s;
}

void set(ModulatorSettings& s, LfoSetting setting, float v)
{
    s.values[static_cast<std::size_t>(setting)] = v;
}

// A grid at a constant tempo, at absolute frame `at`.
GridState steady_grid(std::int64_t at, double bpm = 120.0)
{
    GridState g;
    g.tempo_bpm = g.next_tempo_bpm = bpm;
    g.beat_position = static_cast<double>(at) * bpm / (60.0 * rate);
    g.frames_to_next_beat = 0; // linear at the tempo from here
    return g;
}

// The matrix with M1 (and more) on track 0's Level, UNI at depth 1.
struct Rig {
    ModMatrix matrix;
    std::size_t level = 0;
    std::int64_t frame = 0; // absolute frame of the next block

    explicit Rig(const std::vector<ModulatorSettings>& mods)
    {
        matrix.init(2);
        ModBank bank;
        const ModParamIndex index(2);
        for (std::size_t m = 0; m < mods.size(); ++m) {
            ModRequest r;
            r.op = ModOp::set_modulator;
            r.modulator = static_cast<std::uint8_t>(m);
            r.settings = mods[m];
            REQUIRE(bank.apply(r, index) == ModResult::ok);
        }
        ModRequest a;
        a.op = ModOp::assign;
        a.modulator = 0;
        a.assignment.target = channel_address(0, ChannelParam::level);
        a.assignment.from = 0.0f;
        a.assignment.to = 1.0f;
        REQUIRE(bank.apply(a, index) == ModResult::ok);
        matrix.prepare(rate, 512, bank);
        level = matrix.index().channel(0, ChannelParam::level);
    }

    // Renders one block; each sub-block's (first frame, value). `notes`
    // (block frame, track) and `scene` (block frame, or -1) arrive at their
    // frames, as the engine's stretches would deliver them.
    std::vector<std::pair<std::int64_t, float>> block(std::uint32_t frames, double bpm = 120.0,
                                                      std::vector<std::pair<std::uint32_t, std::uint32_t>> notes = {},
                                                      int scene = -1)
    {
        matrix.begin_block(frames, 0);
        matrix.set_time(0, steady_grid(frame, bpm));
        for (const auto& [at, track] : notes) {
            matrix.advance(at);
            matrix.set_time(at, steady_grid(frame + at, bpm));
            matrix.note(ModNote{track, 60, 1.0f, true}, at);
        }
        if (scene >= 0) {
            matrix.advance(static_cast<std::uint32_t>(scene));
            matrix.scene_launch(static_cast<std::uint32_t>(scene));
        }
        matrix.advance(frames);
        std::vector<std::pair<std::int64_t, float>> out;
        const float* o = matrix.offsets(level);
        REQUIRE(o != nullptr);
        for (std::uint32_t k = 0; k < matrix.sub_blocks(); ++k) {
            out.emplace_back(frame + k * mod_sub_block, o[k]);
        }
        matrix.end_block();
        frame += frames;
        return out;
    }
};

} // namespace

TEST_CASE("lfo: the five shapes, their cycles, and S&H per cycle", "[modulation][lfo]")
{
    for (const double x : {0.0, 0.1, 0.25, 0.4, 0.5, 0.6, 0.75, 0.9}) {
        INFO("x " << x);
        CHECK(lfo_value(LfoShape::sine, x, 0) == Approx(0.5 + 0.5 * std::sin(2.0 * pi * x)).margin(1e-6));
        const double tri = x < 0.25 ? 0.5 + 2 * x : x < 0.75 ? 1.5 - 2 * x : 2 * x - 1.5;
        CHECK(lfo_value(LfoShape::triangle, x, 0) == Approx(tri).margin(1e-6));
        CHECK(lfo_value(LfoShape::saw, x, 0) == Approx(x).margin(1e-6));
        CHECK(lfo_value(LfoShape::square, x, 0) == (x < 0.5 ? 1.0f : 0.0f));
        // Any cycle reads the same (S&H aside), negative positions too.
        CHECK(lfo_value(LfoShape::saw, x + 7.0, 0) == Approx(x).margin(1e-6));
        CHECK(lfo_value(LfoShape::triangle, x - 3.0, 0) == Approx(tri).margin(1e-6));
    }
    CHECK(lfo_value(LfoShape::sine, 0.25, 0) == Approx(1.0f));
    CHECK(lfo_value(LfoShape::triangle, 0.75, 0) == Approx(0.0f).margin(1e-6));
    // A rounding error below a whole cycle is on it: SAW at its bottom.
    CHECK(lfo_value(LfoShape::saw, 3.0 - 1e-12, 0) == 0.0f);

    // S&H: one value per cycle, in 0..1, repeatable; cycles and seeds differ.
    std::set<float> seen;
    for (int c = -4; c < 60; ++c) {
        const float v = lfo_value(LfoShape::sample_hold, c + 0.01, 3);
        CHECK(v >= 0.0f);
        CHECK(v < 1.0f);
        CHECK(lfo_value(LfoShape::sample_hold, c + 0.99, 3) == v);
        CHECK(lfo_value(LfoShape::sample_hold, c + 0.5, 3) == v);
        seen.insert(v);
    }
    CHECK(seen.size() == 64);
    CHECK(lfo_value(LfoShape::sample_hold, 5.5, 3) != lfo_value(LfoShape::sample_hold, 5.5, 4));

    // Cycles: a beat is a quarter note, a bar beats_per_bar beats.
    CHECK(lfo_cycle_beats(0, LfoFeel::straight, 4) == 0.125);
    CHECK(lfo_cycle_beats(3, LfoFeel::straight, 4) == 1.0);
    CHECK(lfo_cycle_beats(4, LfoFeel::straight, 4) == 2.0);
    CHECK(lfo_cycle_beats(5, LfoFeel::straight, 4) == 4.0);
    CHECK(lfo_cycle_beats(8, LfoFeel::straight, 4) == 32.0);
    CHECK(lfo_cycle_beats(5, LfoFeel::straight, 3) == 3.0);
    CHECK(lfo_cycle_beats(2, LfoFeel::triplet, 4) == Approx(1.0 / 3.0));
    CHECK(lfo_cycle_beats(3, LfoFeel::dotted, 4) == 1.5);
}

TEST_CASE("lfo: settings default and clamp", "[modulation][lfo]")
{
    const ModulatorSettings d = default_modulator_settings(ModType::lfo);
    CHECK(d.values[static_cast<std::size_t>(LfoSetting::shape)] == 0.0f);
    CHECK(d.values[static_cast<std::size_t>(LfoSetting::rate_mode)] == 0.0f);
    CHECK(d.values[static_cast<std::size_t>(LfoSetting::division)] == 5.0f);
    CHECK(d.values[static_cast<std::size_t>(LfoSetting::free_hz)] == 1.0f);
    CHECK(d.values[static_cast<std::size_t>(LfoSetting::retrigger)] == 0.0f);
    CHECK(pun::engine::default_mod_range(ModType::lfo) == pun::engine::ModRange{-0.25f, 0.25f}); // ADR 0188

    const auto clamped = [](LfoSetting s, float v) {
        REQUIRE(clamp_modulator_setting(ModType::lfo, static_cast<std::size_t>(s), v));
        return v;
    };
    CHECK(clamped(LfoSetting::shape, 7.0f) == 4.0f);
    CHECK(clamped(LfoSetting::shape, 1.4f) == 1.0f);
    CHECK(clamped(LfoSetting::division, -2.0f) == 0.0f);
    CHECK(clamped(LfoSetting::division, 12.0f) == 8.0f);
    CHECK(clamped(LfoSetting::feel, 2.6f) == 2.0f);
    CHECK(clamped(LfoSetting::free_hz, 0.0f) == lfo_min_hz);
    CHECK(clamped(LfoSetting::free_hz, 100.0f) == lfo_max_hz);
    CHECK(clamped(LfoSetting::phase_deg, 400.0f) == 360.0f);
    CHECK(clamped(LfoSetting::retrigger, 5.0f) == 2.0f);
    CHECK(clamped(LfoSetting::note_track, 3.2f) == 3.0f);
    float nan = std::nanf("");
    CHECK_FALSE(clamp_modulator_setting(ModType::lfo, 0, nan));
}

TEST_CASE("lfo: synced to the grid, by division and feel, with a phase offset", "[modulation][lfo]")
{
    struct Case {
        LfoShape shape;
        float division;
        LfoFeel feel;
        float phase_deg;
        double cycle; // beats
    };
    for (const Case c : {Case{LfoShape::saw, 3, LfoFeel::straight, 0, 1.0},
                         Case{LfoShape::sine, 2, LfoFeel::triplet, 0, 1.0 / 3.0},
                         Case{LfoShape::triangle, 4, LfoFeel::dotted, 90, 3.0},
                         Case{LfoShape::square, 0, LfoFeel::straight, 180, 0.125},
                         Case{LfoShape::sine, 5, LfoFeel::straight, 45, 4.0}}) {
        INFO("division " << c.division << " feel " << static_cast<int>(c.feel) << " phase " << c.phase_deg);
        ModulatorSettings s = lfo(c.shape, LfoRateMode::synced, c.division);
        set(s, LfoSetting::feel, static_cast<float>(c.feel));
        set(s, LfoSetting::phase_deg, c.phase_deg);
        Rig rig({s});
        for (int b = 0; b < 200; ++b) {
            for (const auto& [f, v] : rig.block(b % 3 == 0 ? 512u : 77u, 133.0)) {
                const double beat = static_cast<double>(f) * 133.0 / (60.0 * rate);
                const double x = beat / c.cycle + c.phase_deg / 360.0;
                const float want = lfo_value(c.shape, x, 0);
                if (c.shape == LfoShape::square && std::abs(frac(x) - 0.5) < 1e-6) {
                    continue; // on the edge
                }
                REQUIRE(v == Approx(want).margin(1e-4));
            }
        }
    }
}

TEST_CASE("lfo: synced stays locked to the clock's grid across tempo changes", "[modulation][lfo]")
{
    // The matrix hears the grid once per 512-frame block; a reference clock
    // stepped by sub-blocks says where the grid is at each sub-block.
    InternalClock clock;
    InternalClock reference;
    clock.prepare(rate);
    reference.prepare(rate);
    Rig rig({lfo(LfoShape::saw, LfoRateMode::synced, 2)}); // 1/8: half a beat
    const double tempos[] = {120.0, 97.3, 174.0, 60.0, 133.7};
    std::size_t checked = 0;
    for (int b = 0; b < 600; ++b) {
        if (b % 100 == 50) {
            const double bpm = tempos[(b / 100) % 5];
            (void)clock.set_tempo(bpm);
            (void)reference.set_tempo(bpm);
        }
        rig.matrix.begin_block(512, 0);
        rig.matrix.set_time(0, clock.grid());
        rig.matrix.advance(512);
        const float* o = rig.matrix.offsets(rig.level);
        for (std::uint32_t k = 0; k < 16; ++k) {
            const double beat = reference.grid().beat_position;
            REQUIRE(o[k] == Approx(lfo_value(LfoShape::saw, beat / 0.5, 0)).margin(2e-4));
            ++checked;
            reference.advance(mod_sub_block);
        }
        rig.matrix.end_block();
        clock.advance(512);
    }
    CHECK(checked == 9600);
}

TEST_CASE("lfo: FREE rate in Hz runs on its own, across block sizes", "[modulation][lfo]")
{
    for (const float hz : {0.01f, 3.0f, 40.0f}) {
        INFO("hz " << hz);
        ModulatorSettings s = lfo(LfoShape::saw, LfoRateMode::free, 3, hz);
        set(s, LfoSetting::phase_deg, 90.0f);
        Rig rig({s});
        for (int b = 0; b < 300; ++b) {
            // The tempo doesn't matter to a FREE LFO.
            for (const auto& [f, v] : rig.block(b % 2 == 0 ? 100u : 333u, b < 150 ? 120.0 : 77.0)) {
                const double x = static_cast<double>(f) * hz / rate + 0.25;
                REQUIRE(v == Approx(frac(x)).margin(1e-4));
            }
        }
    }
    // A rate change keeps the phase: no jump.
    Rig rig({lfo(LfoShape::saw, LfoRateMode::free, 3, 2.0f)});
    (void)rig.block(512);
    const float before = rig.block(32)[0].second;
    ModRequest r;
    r.op = ModOp::set_setting;
    r.modulator = 0;
    r.setting = static_cast<std::uint8_t>(LfoSetting::free_hz);
    r.value = 10.0f;
    rig.matrix.apply(r);
    const float after = rig.block(32)[0].second;
    CHECK(after == Approx(before + 32.0 * 2.0 / rate).margin(1e-5));
}

TEST_CASE("lfo: NOTE restarts at the note's frame on its track", "[modulation][lfo]")
{
    SECTION("FREE rate")
    {
        ModulatorSettings s = lfo(LfoShape::saw, LfoRateMode::free, 3, 5.0f, LfoRetrigger::note);
        set(s, LfoSetting::note_track, 1.0f);
        Rig rig({s});
        CHECK(rig.matrix.hears_notes());
        std::int64_t restart = 0;
        for (int b = 0; b < 40; ++b) {
            std::vector<std::pair<std::uint32_t, std::uint32_t>> notes;
            if (b == 10) {
                notes = {{77, 0}}; // another track: ignored
            }
            if (b == 12) {
                notes = {{45, 1}}; // inside sub-block 1
                restart = rig.frame + 45;
            }
            if (b == 20) {
                notes = {{64, 1}}; // on a sub-block's first frame
                restart = rig.frame + 64;
            }
            const bool restarts = b == 12 || b == 20;
            for (const auto& [f, v] : rig.block(256, 120.0, notes)) {
                if (restarts && f < restart) {
                    continue; // before the restart in its block: the earlier run
                }
                REQUIRE(v == Approx(frac(static_cast<double>(f - restart) * 5.0 / rate)).margin(1e-5));
            }
        }
    }
    SECTION("synced: restarts its cycle at the note's beat")
    {
        Rig rig({lfo(LfoShape::saw, LfoRateMode::synced, 3, 1.0f, LfoRetrigger::note)});
        double anchor = 0.0;
        std::int64_t restart = 0;
        for (int b = 0; b < 300; ++b) {
            std::vector<std::pair<std::uint32_t, std::uint32_t>> notes;
            if (b == 101) {
                notes = {{13, 0}};
                restart = rig.frame + 13;
                anchor = static_cast<double>(restart) * 2.0 / rate;
            }
            for (const auto& [f, v] : rig.block(128, 120.0, notes)) {
                if (f < restart && b == 101) {
                    continue;
                }
                const double beat = static_cast<double>(f) * 2.0 / rate;
                REQUIRE(v == Approx(frac(beat - anchor)).margin(1e-5));
            }
        }
    }
}

TEST_CASE("lfo: SCENE restarts at the launch; FREE retrigger ignores it", "[modulation][lfo]")
{
    ModulatorSettings scene = lfo(LfoShape::saw, LfoRateMode::synced, 5, 1.0f, LfoRetrigger::scene);
    ModulatorSettings free_rate = lfo(LfoShape::saw, LfoRateMode::free, 3, 2.0f, LfoRetrigger::scene);
    ModulatorSettings ignores = lfo(LfoShape::saw, LfoRateMode::synced, 5, 1.0f, LfoRetrigger::free);
    for (const ModulatorSettings& s : {scene, free_rate, ignores}) {
        const bool synced = s.values[static_cast<std::size_t>(LfoSetting::rate_mode)] == 0.0f;
        const bool restarts = s.values[static_cast<std::size_t>(LfoSetting::retrigger)] != 0.0f;
        Rig rig({s});
        CHECK_FALSE(rig.matrix.hears_notes());
        std::int64_t launch = -1;
        for (int b = 0; b < 400; ++b) {
            int at = -1;
            if (b == 211) {
                at = 100;
                launch = rig.frame + at;
            }
            for (const auto& [f, v] : rig.block(512, 120.0, {}, at)) {
                if (b == 211 && f < launch) {
                    continue;
                }
                const std::int64_t from = restarts && launch >= 0 ? launch : 0;
                const double x = synced ? static_cast<double>(f - from) * 2.0 / rate / 4.0
                                        : static_cast<double>(f - from) * 2.0 / rate;
                REQUIRE(v == Approx(frac(x)).margin(1e-5));
            }
        }
    }
}

TEST_CASE("lfo: offline renders repeat; synced S&H is the same at the same grid position", "[modulation][lfo]")
{
    const auto run = [](const ModulatorSettings& s, std::uint32_t frames, int blocks) {
        Rig rig({s});
        std::vector<std::pair<std::int64_t, float>> all;
        for (int b = 0; b < blocks; ++b) {
            const auto v = rig.block(frames, 120.0, b == 7 ? std::vector<std::pair<std::uint32_t, std::uint32_t>>{{3, 0}}
                                                           : std::vector<std::pair<std::uint32_t, std::uint32_t>>{});
            all.insert(all.end(), v.begin(), v.end());
        }
        return all;
    };
    const ModulatorSettings free_sh = lfo(LfoShape::sample_hold, LfoRateMode::free, 3, 37.0f, LfoRetrigger::note);
    CHECK(run(free_sh, 160, 300) == run(free_sh, 160, 300));

    const ModulatorSettings synced_sh = lfo(LfoShape::sample_hold, LfoRateMode::synced, 0);
    const auto a = run(synced_sh, 128, 300);
    const auto b = run(synced_sh, 96, 400);
    std::size_t common = 0;
    for (const auto& [f, v] : a) {
        if (f % 384 == 0) {
            const auto it = std::find_if(b.begin(), b.end(), [&](const auto& p) { return p.first == f; });
            REQUIRE(it != b.end());
            CHECK(it->second == v);
            ++common;
        }
    }
    CHECK(common == 100);
    std::set<float> values;
    for (const auto& [f, v] : a) {
        values.insert(v);
    }
    CHECK(values.size() == 13); // 1/32 at 120 BPM: a new value every 3000 frames, 38400 frames
}

namespace {

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

void render32(Engine& engine)
{
    float l[32];
    float r[32];
    float* outputs[] = {l, r};
    engine.render(nullptr, 0, outputs, 2, 32);
    Event e{};
    while (engine.pop_event(e)) {
    }
}

} // namespace

TEST_CASE("lfo: through the engine, synced to the grid across a tempo change", "[modulation][lfo][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    REQUIRE(engine.set_modulator(0, lfo(LfoShape::saw, LfoRateMode::synced, 3)) == ModResult::ok);
    for (int b = 0; b < 4000; ++b) {
        if (b == 1000) {
            REQUIRE(engine.push_command(Command::make_set_tempo(171.0)));
        }
        if (b == 2500) {
            REQUIRE(engine.push_command(Command::make_set_tempo(83.5)));
        }
        render32(engine);
        // The output at the block's end is the value at its first frame.
        REQUIRE(engine.modulator_output(0) == Approx(frac(engine.grid_beat_position())).margin(1e-5));
    }
    CHECK(engine.tempo_bpm() == 83.5);
}

TEST_CASE("lfo: through the engine, a note restarts NOTE at its frame; a scene launch SCENE",
          "[modulation][lfo][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 48000), 60,
                                                  pun::test::instant_envelope()));
    ModulatorSettings note = lfo(LfoShape::saw, LfoRateMode::free, 3, 5.0f, LfoRetrigger::note);
    REQUIRE(engine.set_modulator(0, note) == ModResult::ok);
    REQUIRE(engine.set_modulator(1, lfo(LfoShape::saw, LfoRateMode::free, 3, 5.0f, LfoRetrigger::scene)) ==
            ModResult::ok);
    const SceneId scene = engine.create_scene(SceneContents{});
    std::int64_t note_at = 0;
    std::int64_t launch_at = 0;
    // Scenes launch while the transport rolls: PLAY, from the bar line after frame 0.
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    for (int b = 0; b < 3600; ++b) {
        const std::int64_t start = static_cast<std::int64_t>(b) * 32;
        if (b == 100) {
            REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 11, 0))); // track 0
            note_at = start + 11;
        }
        if (b == 150) {
            REQUIRE(engine.push_command(Command::make_note_on(62, 1.0f, 5, 1))); // track 1: ignored
        }
        if (b == 3300) {
            REQUIRE(engine.push_command(
                Command::make_launch_scene(scene, engine.scene_store().generation(), LaunchQuantize::immediate, 7)));
            launch_at = start + 7;
        }
        render32(engine);
        if (b == 100 || b == 3300) {
            continue; // the block's first frame is before the restart
        }
        REQUIRE(engine.modulator_output(0) ==
                Approx(frac(static_cast<double>(start - note_at) * 5.0 / rate)).margin(1e-5));
        REQUIRE(engine.modulator_output(1) ==
                Approx(frac(static_cast<double>(start - launch_at) * 5.0 / rate)).margin(1e-5));
    }
}

TEST_CASE("lfo: running, retriggered and changed does not allocate or lock",
          "[modulation][lfo][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 48000), 60,
                                                      pun::test::instant_envelope()));
        const SceneId scene = engine.create_scene(SceneContents{});
        for (std::uint8_t m = 0; m < 10; ++m) {
            ModulatorSettings s = lfo(static_cast<LfoShape>(m % 5), m % 2 == 0 ? LfoRateMode::synced : LfoRateMode::free,
                                      static_cast<float>(m % 9), 3.0f, static_cast<LfoRetrigger>(m % 3));
            REQUIRE(engine.set_modulator(m, s) == ModResult::ok);
            ModAssignment a;
            a.modulator = m;
            a.target = channel_address(0, static_cast<ChannelParam>(m % pun::engine::channel_param_count));
            a.from = -0.3f;
            a.to = 0.3f;
            REQUIRE(engine.assign_modulation(a) == ModResult::ok);
        }
        float l[512];
        float r[512];
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start))); // scenes launch while it rolls
        float* outputs[] = {l, r};
        for (int round = 0; round < 300; ++round) {
            const auto m = static_cast<std::uint8_t>(round % 10);
            REQUIRE(engine.set_modulator_setting(m, static_cast<std::size_t>(round % 8),
                                                 static_cast<float>(round % 4)) == ModResult::ok);
            REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, static_cast<std::uint32_t>(round * 7 % 300), 0)));
            REQUIRE(engine.push_command(Command::make_note_off(60, static_cast<std::uint32_t>(round * 7 % 300 + 50), 0)));
            if (round % 10 == 3) {
                REQUIRE(engine.push_command(
                    Command::make_launch_scene(scene, engine.scene_store().generation(), LaunchQuantize::immediate, 99)));
            }
            if (round % 20 == 9) {
                REQUIRE(engine.push_command(Command::make_set_tempo(90.0 + round)));
            }
            engine.render(nullptr, 0, outputs, 2, round % 3 == 0 ? 512u : 77u);
            Event e{};
            while (engine.pop_event(e)) {
            }
        }
        CHECK(log.total() == 0);
    }
}
