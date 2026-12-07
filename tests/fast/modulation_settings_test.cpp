// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Modulator settings as targets (issue #117, ADR 0064, 0135, 0145): another
// modulator's continuous settings are targets (the modulator domain, by
// modulator and setting index; the range and curve are the target type's).
// Every sum of sub-block k on a setting is heard from sub-block k + 1,
// whatever the bank order; the modulator then runs on the effective setting
// as if it had been set. A modulator can't target its own settings.
//
// Most cases drive the matrix directly, with the last modulator of a chain
// on track 0's Level, UNI at depth 1, so the sub-block's sum is its value.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clock.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

using Catch::Approx;
using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;

template <typename E>
constexpr std::size_t at(E e) noexcept
{
    return static_cast<std::size_t>(e);
}

ModulatorSettings macro(float value, float smoothing_ms = 0.0f)
{
    ModulatorSettings s = default_modulator_settings(ModType::macro);
    s.values[at(MacroSetting::value)] = value;
    s.values[at(MacroSetting::smoothing_ms)] = smoothing_ms;
    return s;
}

ModulatorSettings free_lfo(LfoShape shape, float hz)
{
    ModulatorSettings s = default_modulator_settings(ModType::lfo);
    s.values[at(LfoSetting::shape)] = static_cast<float>(shape);
    s.values[at(LfoSetting::rate_mode)] = static_cast<float>(LfoRateMode::free);
    s.values[at(LfoSetting::free_hz)] = hz;
    return s;
}

ModAssignment on_setting(std::uint8_t from, std::size_t to, std::size_t setting, float depth,
                         ModPolarity polarity = ModPolarity::uni)
{
    ModAssignment a;
    a.modulator = from;
    a.target = modulator_setting_address(to, setting);
    const pun::engine::ModRange range = pun::engine::mod_range_of(depth, polarity);
    a.from = range.from;
    a.to = range.to;
    return a;
}

ModAssignment on_level(std::uint8_t from, float depth = 1.0f, ModPolarity polarity = ModPolarity::uni)
{
    ModAssignment a;
    a.modulator = from;
    a.target = channel_address(0, ChannelParam::level);
    const pun::engine::ModRange range = pun::engine::mod_range_of(depth, polarity);
    a.from = range.from;
    a.to = range.to;
    return a;
}

GridState grid_at(double beat)
{
    GridState g;
    g.tempo_bpm = g.next_tempo_bpm = 120.0;
    g.beat_position = beat;
    g.frames_to_next_beat = 0;
    return g;
}

// The matrix on 2 tracks: the bank is built first, then prepare(); later
// changes go to the matrix as requests. run() records the Level target's
// sum of every sub-block; `at_block(b)` runs at each block's first frame,
// before any sub-block of it is evaluated.
struct Rig {
    ModMatrix matrix;
    ModBank bank;
    ModParamIndex index{2};
    std::int64_t frame = 0;
    std::size_t blocks = 0;
    double beat = 0.0;
    std::vector<float> level;

    Rig() { matrix.init(2); }

    void set(std::uint8_t m, const ModulatorSettings& s)
    {
        ModRequest r;
        r.op = ModOp::set_modulator;
        r.modulator = m;
        r.settings = s;
        REQUIRE(bank.apply(r, index) == ModResult::ok);
    }
    void assign(const ModAssignment& a)
    {
        ModRequest r;
        r.op = ModOp::assign;
        r.modulator = a.modulator;
        r.assignment = a;
        REQUIRE(bank.apply(r, index) == ModResult::ok);
    }
    void start() { matrix.prepare(rate, 512, bank); }

    // While running.
    void setting(std::uint8_t m, std::size_t s, float v)
    {
        ModRequest r;
        r.op = ModOp::set_setting;
        r.modulator = m;
        r.setting = static_cast<std::uint8_t>(s);
        r.value = v;
        matrix.apply(r);
    }
    void retype(std::uint8_t m, const ModulatorSettings& s)
    {
        ModRequest r;
        r.op = ModOp::set_modulator;
        r.modulator = m;
        r.settings = s;
        matrix.apply(r);
    }

    void run(std::int64_t total, const std::vector<std::uint32_t>& sizes,
             const std::function<void(std::size_t)>& at_block = {})
    {
        const std::int64_t end = frame + total;
        const std::size_t dense = matrix.index().channel(0, ChannelParam::level);
        const double slope = 120.0 / (60.0 * rate);
        while (frame < end) {
            const auto frames =
                static_cast<std::uint32_t>(std::min<std::int64_t>(sizes[blocks % sizes.size()], end - frame));
            matrix.begin_block(frames, 0);
            matrix.set_time(0, grid_at(beat));
            if (at_block) {
                at_block(blocks);
            }
            matrix.advance(frames);
            const float* o = matrix.offsets(dense);
            for (std::uint32_t k = 0; k < matrix.sub_blocks(); ++k) {
                level.push_back(o != nullptr ? o[k] : 0.0f);
            }
            matrix.end_block();
            frame += frames;
            beat += frames * slope;
            ++blocks;
        }
    }
};

double frames_of(float ms)
{
    return std::round(static_cast<double>(ms) * 0.001 * rate);
}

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
    return pun::test::sampler_snapshot(pun::test::dc_sample(value, 96000), 60, pun::test::instant_envelope(), 0.0,
                                       1.0f);
}

template <typename Setup>
std::unique_ptr<Engine> dc_engine(Setup setup)
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->set_master_limit_on(false);
    setup(*engine);
    engine->prepare(rate, 512);
    engine->publish(0, dc_instrument(0.5f));
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f)));
    return engine;
}

std::vector<float> render(Engine& engine, std::size_t blocks, const std::vector<std::uint32_t>& sizes)
{
    std::vector<float> out;
    std::vector<float> l(512);
    std::vector<float> r(512);
    for (std::size_t b = 0; b < blocks; ++b) {
        const std::uint32_t n = sizes[b % sizes.size()];
        float* outputs[] = {l.data(), r.data()};
        engine.render(nullptr, 0, outputs, 2, n);
        out.insert(out.end(), l.begin(), l.begin() + n);
        Event e{};
        while (engine.pop_event(e)) {
        }
    }
    return out;
}

} // namespace

TEST_CASE("modulation settings: the registry, the continuous settings of each type and their specs",
          "[modulation][settings]")
{
    const ModParamIndex index(16);
    for (std::size_t m = 0; m < modulator_count; ++m) {
        for (std::size_t s = 0; s < mod_setting_count; ++s) {
            const std::size_t i = index.index(modulator_setting_address(m, s));
            REQUIRE(i != ModParamIndex::npos);
            CHECK(i == index.modulator(m, s));
        }
    }
    CHECK(index.modulator(15, mod_setting_count - 1) == index.size() - 1); // the last domain
    CHECK_FALSE(index.valid(ModAddress{ModDomain::modulator, 1, 0, 0})); // global: no track

    const auto targets = [](ModType type) {
        std::vector<std::size_t> out;
        for (std::size_t s = 0; s < mod_type_setting_count; ++s) {
            if (modulator_setting_mod_spec(type, s) != nullptr) {
                out.push_back(s);
            }
        }
        return out;
    };
    CHECK(targets(ModType::none).empty());
    CHECK(targets(ModType::macro) == std::vector<std::size_t>{0, 1});
    CHECK(targets(ModType::lfo) == std::vector<std::size_t>{at(LfoSetting::division), at(LfoSetting::free_hz),
                                                            at(LfoSetting::phase_deg)});
    CHECK(targets(ModType::env) == std::vector<std::size_t>{at(EnvSetting::attack_ms), at(EnvSetting::decay_ms),
                                                            at(EnvSetting::sustain), at(EnvSetting::release_ms),
                                                            at(EnvSetting::velocity)});
    CHECK(targets(ModType::note) ==
          std::vector<std::size_t>{at(NoteSetting::low), at(NoteSetting::high), at(NoteSetting::glide_ms)});
    CHECK(targets(ModType::random) ==
          std::vector<std::size_t>{at(RandomSetting::division), at(RandomSetting::smoothing_ms)}); // not the seed
    const auto step = targets(ModType::step);
    REQUIRE(step.size() == 18);
    CHECK(step[0] == at(StepSetting::length)); // issue #300
    CHECK(step[1] == at(StepSetting::glide_ms));
    CHECK(step[2] == step_value_setting(0));
    CHECK(step[17] == step_value_setting(15));

    // Curves: rates and times log, levels linear.
    CHECK(modulator_setting_mod_spec(ModType::lfo, at(LfoSetting::free_hz))->curve == ModCurve::log);
    CHECK(modulator_setting_mod_spec(ModType::env, at(EnvSetting::attack_ms))->curve == ModCurve::log);
    CHECK(modulator_setting_mod_spec(ModType::env, at(EnvSetting::sustain))->curve == ModCurve::linear);
    CHECK(modulator_setting_mod_spec(ModType::step, step_value_setting(3))->curve == ModCurve::linear);
    CHECK(modulator_setting_mod_spec(ModType::macro, 1)->max == macro_smoothing_max_ms);

    // The effective value: the base as it is under 0 or on a choice; the
    // ends of the range; a log time pulled to the bottom is 0 ms, a FREE
    // rate 0.01 Hz.
    CHECK(modulator_setting_effective(ModType::lfo, at(LfoSetting::free_hz), 3.3f, 0.0f) == 3.3f);
    CHECK(modulator_setting_effective(ModType::lfo, at(LfoSetting::shape), 2.0f, 0.7f) == 2.0f);
    CHECK(modulator_setting_effective(ModType::random, at(RandomSetting::seed), 12.0f, 0.7f) == 12.0f);
    CHECK(modulator_setting_effective(ModType::lfo, at(LfoSetting::free_hz), 1.0f, 1.0f) == lfo_max_hz);
    CHECK(modulator_setting_effective(ModType::lfo, at(LfoSetting::free_hz), 1.0f, -1.0f) == lfo_min_hz);
    CHECK(modulator_setting_effective(ModType::env, at(EnvSetting::attack_ms), 100.0f, -1.0f) == 0.0f);
    CHECK(modulator_setting_effective(ModType::env, at(EnvSetting::attack_ms), 0.0f, 1.0f) == env_max_ms);
    CHECK(modulator_setting_effective(ModType::random, at(RandomSetting::smoothing_ms), 0.0f, 0.5f) ==
          Approx(std::sqrt(5000.0)).epsilon(1e-5));
    CHECK(modulator_setting_effective(ModType::step, step_value_setting(0), 0.2f, 0.5f) == Approx(0.7f));
    CHECK(modulator_setting_effective(ModType::note, at(NoteSetting::high), 127.0f, -0.5f) == Approx(63.5f));
}

TEST_CASE("modulation settings: a modulator can't target its own settings", "[modulation][settings][engine]")
{
    Engine engine(manual_config());
    REQUIRE(engine.set_modulator(2, macro(1.0f)) == ModResult::ok);
    REQUIRE(engine.set_modulator(3, free_lfo(LfoShape::sine, 1.0f)) == ModResult::ok);
    CHECK(engine.assign_modulation(on_setting(2, 2, 0, 0.5f)) == ModResult::invalid);
    CHECK(engine.assign_modulation(on_setting(3, 3, at(LfoSetting::free_hz), 0.5f)) == ModResult::invalid);
    CHECK(engine.modulation().assignment_count() == 0);
    CHECK(engine.assign_modulation(on_setting(2, 3, at(LfoSetting::free_hz), 0.5f)) == ModResult::ok);
    CHECK(engine.assign_modulation(on_setting(3, 2, 0, 0.5f)) == ModResult::ok); // both ways: allowed
    ModAssignment past = on_setting(2, 3, 0, 0.5f);
    past.target.param = static_cast<std::uint8_t>(mod_setting_count);
    CHECK(engine.assign_modulation(past) == ModResult::invalid);
    CHECK(engine.modulation().assignment_count() == 2);
}


TEST_CASE("modulation settings: one sub-block later, whatever the bank order; chains add one each",
          "[modulation][settings]")
{
    // M1 -> M2's value -> M3's value -> Level, and the same chain backwards
    // (M3 -> M2 -> M1 -> Level). The source moves at block 1 (sub-block 4):
    // the middle follows at 5, the last (and the Level) at 6.
    const auto chain = [](bool backwards) {
        Rig rig;
        const std::uint8_t a = backwards ? 2 : 0;
        const std::uint8_t b = 1;
        const std::uint8_t c = backwards ? 0 : 2;
        rig.set(a, macro(0.0f));
        rig.set(b, macro(0.0f));
        rig.set(c, macro(0.0f));
        rig.assign(on_setting(a, b, at(MacroSetting::value), 1.0f));
        rig.assign(on_setting(b, c, at(MacroSetting::value), 1.0f));
        rig.assign(on_level(c));
        rig.start();
        rig.run(128 * 3, {128}, [&](std::size_t block) {
            if (block == 1) {
                rig.setting(a, at(MacroSetting::value), 0.6f);
            }
        });
        CHECK(rig.matrix.output(b) == 0.6f);
        CHECK(rig.matrix.effective_setting(b, at(MacroSetting::value)) == 0.6f);
        CHECK(rig.matrix.effective_setting(c, at(MacroSetting::value)) == 0.6f);
        CHECK(rig.matrix.bank().modulator(c).values[at(MacroSetting::value)] == 0.0f); // the base stays the player's
        return rig.level;
    };
    std::vector<float> expected(12, 0.0f);
    for (std::size_t k = 6; k < expected.size(); ++k) {
        expected[k] = 0.6f;
    }
    CHECK(chain(false) == expected);
    CHECK(chain(true) == expected);

    // Two modulators on each other's value: no loop within a sub-block, each
    // hears the other's output of the sub-block before.
    Rig loop;
    loop.set(0, macro(0.2f));
    loop.set(1, macro(0.1f));
    loop.assign(on_setting(0, 1, at(MacroSetting::value), 0.5f));
    loop.assign(on_setting(1, 0, at(MacroSetting::value), 0.5f));
    loop.assign(on_level(1));
    loop.start();
    loop.run(512, {128});
    float m1 = 0.2f;
    float m2 = 0.1f;
    for (std::size_t k = 0; k < loop.level.size(); ++k) {
        if (k > 0) {
            const float s1 = 0.5f * m1;
            const float s2 = 0.5f * m2;
            m1 = modulator_setting_effective(ModType::macro, 0, 0.2f, s2);
            m2 = modulator_setting_effective(ModType::macro, 0, 0.1f, s1);
        }
        CHECK(loop.level[k] == m2);
    }
}

TEST_CASE("modulation settings: a modulated MACRO value glides over its smoothing", "[modulation][settings]")
{
    Rig rig;
    rig.set(0, macro(0.0f));
    rig.set(1, macro(0.0f, 20.0f)); // 960 frames: 30 sub-blocks
    rig.assign(on_setting(0, 1, at(MacroSetting::value), 1.0f));
    rig.assign(on_level(1));
    rig.start();
    rig.run(128 * 12, {128}, [&](std::size_t block) {
        if (block == 1) {
            rig.setting(0, at(MacroSetting::value), 1.0f); // M1 at sub-block 4, M2 from 5
        }
    });
    for (std::size_t k = 0; k <= 4; ++k) {
        CHECK(rig.level[k] == 0.0f);
    }
    for (std::size_t k = 5; k < 34; ++k) {
        CHECK(rig.level[k] == Approx(static_cast<double>(k - 4) * 32.0 / 960.0).margin(1e-5));
    }
    CHECK(rig.level[34] == 1.0f); // lands exactly
    CHECK(rig.level.back() == 1.0f);
}

TEST_CASE("modulation settings: a MACRO speeds and slows a FREE LFO, its phase running on",
          "[modulation][settings][lfo]")
{
    for (const float depth : {0.4f, -0.3f}) {
        Rig rig;
        rig.set(0, macro(1.0f));
        rig.set(1, free_lfo(LfoShape::saw, 2.0f));
        rig.assign(on_setting(0, 1, at(LfoSetting::free_hz), depth));
        rig.assign(on_level(1));
        rig.start();
        // The macro goes to 0 at block 4 (sub-block 16): the base rate from 17.
        rig.run(128 * 10, {128}, [&](std::size_t block) {
            if (block == 4) {
                rig.setting(0, at(MacroSetting::value), 0.0f);
            }
        });
        const float fast = modulator_setting_effective(ModType::lfo, at(LfoSetting::free_hz), 2.0f, depth * 1.0f);
        CHECK((depth > 0.0f ? fast > 2.0f : fast < 2.0f));
        double position = 0.0;
        for (std::size_t k = 0; k < rig.level.size(); ++k) {
            CHECK(rig.level[k] == Approx(lfo_value(LfoShape::saw, position, 1)).margin(1e-6));
            const float hz = k >= 1 && k <= 16 ? fast : 2.0f; // the rate this sub-block ran at
            position += 32.0 * static_cast<double>(hz) / rate;
        }
    }
}

TEST_CASE("modulation settings: a MACRO moves a STEP's value; the step plays it from the next sub-block",
          "[modulation][settings][step]")
{
    ModulatorSettings s = default_modulator_settings(ModType::step);
    s.values[at(StepSetting::count)] = static_cast<float>(StepCount::four);
    s.values[at(StepSetting::length)] = 4.0f; // a bar a step
    s.values[step_value_setting(0)] = 0.2f;
    s.values[step_value_setting(1)] = 0.9f;
    Rig rig;
    rig.set(0, macro(1.0f));
    rig.set(1, s);
    rig.assign(on_setting(0, 1, step_value_setting(0), 0.5f));
    rig.assign(on_setting(0, 1, step_value_setting(1), -0.5f)); // not playing: heard when step 2 plays
    rig.assign(on_level(1));
    rig.start();
    rig.run(512, {128}, [&](std::size_t block) {
        if (block == 2) {
            rig.setting(0, at(MacroSetting::value), 0.5f); // at sub-block 8: the step's value from 9
        }
    });
    CHECK(rig.level[0] == 0.2f); // the first sub-block: the step's own value
    for (std::size_t k = 1; k <= 8; ++k) {
        CHECK(rig.level[k] == Approx(0.7f));
    }
    for (std::size_t k = 9; k < rig.level.size(); ++k) {
        CHECK(rig.level[k] == Approx(0.45f));
    }
    CHECK(rig.matrix.effective_setting(1, step_value_setting(1)) == Approx(0.65f));
    CHECK(rig.matrix.step_index(1) == 0);
}

TEST_CASE("modulation settings: an ENV's attack is the effective one at the trigger, latched",
          "[modulation][settings][env]")
{
    ModulatorSettings s = default_modulator_settings(ModType::env);
    s.values[at(EnvSetting::mode)] = static_cast<float>(EnvMode::ad);
    s.values[at(EnvSetting::attack_ms)] = 100.0f;
    s.values[at(EnvSetting::decay_ms)] = 0.0f; // AD with no decay: 0 after the attack
    Rig rig;
    rig.set(0, macro(1.0f));
    rig.set(1, s);
    rig.assign(on_setting(0, 1, at(EnvSetting::attack_ms), 0.05f));
    rig.assign(on_level(1));
    rig.start();
    const float attack_ms = modulator_setting_effective(ModType::env, at(EnvSetting::attack_ms), 100.0f, 0.05f);
    const double attack = frames_of(attack_ms);
    REQUIRE(attack > frames_of(100.0f) * 1.5);
    const std::size_t second = 100; // the block of the second note (sub-block 400)
    rig.run(128 * 140, {128}, [&](std::size_t block) {
        if (block == 1 || block == second) {
            rig.matrix.note(ModNote{0, 60, 1.0f, true}, 0);
        }
        if (block == 10) {
            rig.setting(0, at(MacroSetting::value), 0.0f); // during the attack: it keeps its time
        }
    });
    CHECK(rig.matrix.effective_setting(1, at(EnvSetting::attack_ms)) == 100.0f);
    const auto level = [](double t, double a) { return t < a ? t / a : 0.0; };
    for (std::size_t k = 4; k < second * 4; ++k) {
        CHECK(rig.level[k] == Approx(level(32.0 * static_cast<double>(k - 4), attack)).margin(1e-6));
    }
    for (std::size_t k = second * 4; k < rig.level.size(); ++k) { // the base: 100 ms
        CHECK(rig.level[k] ==
              Approx(level(32.0 * static_cast<double>(k - second * 4), frames_of(100.0f))).margin(1e-6));
    }
}

TEST_CASE("modulation settings: a MACRO sets a RANDOM's smoothing, latched at the trigger",
          "[modulation][settings][random]")
{
    ModulatorSettings s = default_modulator_settings(ModType::random);
    s.values[at(RandomSetting::trigger)] = static_cast<float>(RandomTrigger::note);
    Rig rig;
    rig.set(0, macro(0.5f));
    rig.set(1, s); // smoothing 0: jumps
    rig.assign(on_setting(0, 1, at(RandomSetting::smoothing_ms), 1.0f));
    rig.assign(on_level(1));
    rig.start();
    const double glide =
        frames_of(modulator_setting_effective(ModType::random, at(RandomSetting::smoothing_ms), 0.0f, 0.5f));
    REQUIRE(glide == frames_of(70.710678f));
    rig.run(128 * 40, {128}, [&](std::size_t block) {
        if (block == 1 || block == 35) {
            rig.matrix.note(ModNote{0, 60, 1.0f, true}, 0);
        }
        if (block == 34) {
            rig.setting(0, at(MacroSetting::value), 0.0f); // back to 0 ms from sub-block 137
        }
    });
    const double first = random_value(0, 1, 0);
    const double second = random_value(0, 1, 1);
    for (std::size_t k = 0; k <= 4; ++k) {
        CHECK(rig.level[k] == 0.5f);
    }
    for (std::size_t k = 4; k < 140; ++k) {
        const double t = 32.0 * static_cast<double>(k - 4);
        CHECK(rig.level[k] == Approx(t < glide ? 0.5 + (first - 0.5) * t / glide : first).margin(1e-6));
    }
    for (std::size_t k = 140; k < rig.level.size(); ++k) {
        CHECK(rig.level[k] == static_cast<float>(second)); // jumps
    }
}

TEST_CASE("modulation settings: a type change keeps the address; a choice or the seed is not moved",
          "[modulation][settings]")
{
    Rig rig;
    rig.set(0, macro(1.0f));
    rig.set(1, free_lfo(LfoShape::sine, 1.0f));
    rig.assign(on_setting(0, 1, 4, 0.5f));                     // LFO free_hz; ENV release; RANDOM track
    rig.assign(on_setting(0, 1, at(LfoSetting::shape), 1.0f)); // a choice
    rig.assign(on_setting(0, 1, 2, 1.0f));                     // LFO division; ENV decay; RANDOM seed
    rig.start();
    rig.run(128, {128});
    CHECK(rig.matrix.effective_setting(1, 4) ==
          modulator_setting_effective(ModType::lfo, at(LfoSetting::free_hz), 1.0f, 0.5f));
    CHECK(rig.matrix.effective_setting(1, at(LfoSetting::shape)) == 0.0f);
    CHECK(rig.matrix.effective_setting(1, 2) == static_cast<float>(lfo_division_count - 1)); // issue #300

    rig.retype(1, default_modulator_settings(ModType::env)); // at once, with the sums it has
    CHECK(rig.matrix.effective_setting(1, 4) ==
          modulator_setting_effective(ModType::env, 4, env_default_release_ms, 0.5f));
    CHECK(rig.matrix.effective_setting(1, 2) == env_max_ms);
    rig.run(128, {128});
    CHECK(rig.matrix.effective_setting(1, at(EnvSetting::release_ms)) > env_default_release_ms);

    ModulatorSettings r = default_modulator_settings(ModType::random);
    r.values[at(RandomSetting::seed)] = 7.0f;
    rig.retype(1, r);
    rig.run(128, {128});
    CHECK(rig.matrix.effective_setting(1, at(RandomSetting::note_track)) == 0.0f);
    CHECK(rig.matrix.effective_setting(1, at(RandomSetting::seed)) == 7.0f);
}

TEST_CASE("modulation settings: the same at any block size (whole sub-blocks)", "[modulation][settings]")
{
    // LFOs on each other's rate and phase; the second is on Level.
    const auto run = [](const std::vector<std::uint32_t>& sizes) {
        Rig rig;
        rig.set(0, free_lfo(LfoShape::sine, 0.7f));
        rig.set(1, free_lfo(LfoShape::saw, 3.0f));
        rig.set(2, free_lfo(LfoShape::triangle, 5.0f));
        rig.assign(on_setting(0, 1, at(LfoSetting::free_hz), 0.4f, ModPolarity::bi));
        rig.assign(on_setting(2, 1, at(LfoSetting::phase_deg), 0.25f));
        rig.assign(on_setting(1, 2, at(LfoSetting::free_hz), -0.2f));
        rig.assign(on_level(1));
        rig.start();
        rig.run(48000, sizes);
        return rig.level;
    };
    const std::vector<float> a = run({512});
    REQUIRE(a.size() == 1500);
    CHECK(a == run({64}));
    CHECK(a == run({32, 96, 256, 160}));
    CHECK(*std::max_element(a.begin(), a.end()) > 0.9f);
}

TEST_CASE("modulation settings: rendering is identical without setting targets, or with ones that move nothing",
          "[modulation][settings][engine]")
{
    const auto base = [](Engine& x) {
        REQUIRE(x.set_modulator(1, free_lfo(LfoShape::sine, 3.0f)) == ModResult::ok);
        REQUIRE(x.assign_modulation(on_level(1, 0.3f, ModPolarity::bi)) == ModResult::ok);
    };
    auto plain = dc_engine(base);
    auto zero = dc_engine([&](Engine& x) {
        base(x);
        REQUIRE(x.set_modulator(0, macro(0.0f)) == ModResult::ok);
        REQUIRE(x.set_modulator(2, macro(1.0f)) == ModResult::ok);
        REQUIRE(x.set_modulator(3, macro(0.5f)) == ModResult::ok);
        REQUIRE(x.assign_modulation(on_setting(0, 1, at(LfoSetting::free_hz), 0.8f)) == ModResult::ok); // UNI at 0
        REQUIRE(x.assign_modulation(on_setting(2, 1, at(LfoSetting::shape), 1.0f)) == ModResult::ok);  // a choice
        REQUIRE(x.assign_modulation(on_setting(2, 1, at(LfoSetting::rate_mode), -1.0f)) == ModResult::ok);
        REQUIRE(x.assign_modulation(on_setting(3, 1, at(LfoSetting::phase_deg), 0.6f, ModPolarity::bi)) ==
                ModResult::ok); // BI at 0.5
    });
    const std::vector<std::uint32_t> sizes{128, 77, 512, 32};
    const std::vector<float> a = render(*plain, 60, sizes);
    CHECK(a == render(*zero, 60, sizes));
    CHECK(a.back() != 0.0f);
}

TEST_CASE("modulation settings: a chain M1 -> M2 -> Level through the engine", "[modulation][settings][engine]")
{
    auto e = dc_engine([](Engine& x) {
        REQUIRE(x.set_modulator(0, macro(0.0f)) == ModResult::ok);
        REQUIRE(x.set_modulator(1, macro(0.0f)) == ModResult::ok);
        REQUIRE(x.assign_modulation(on_setting(0, 1, at(MacroSetting::value), 1.0f)) == ModResult::ok);
        REQUIRE(x.assign_modulation(on_level(1, -1.0f)) == ModResult::ok);
    });
    const std::vector<float> open = render(*e, 20, {128});
    CHECK(open.back() == Approx(0.5f));
    REQUIRE(e->set_modulator_setting(0, at(MacroSetting::value), 1.0f) == ModResult::ok);
    const std::vector<float> shut = render(*e, 20, {128}); // Level pulled to -inf
    CHECK(shut.back() == 0.0f);
    CHECK(e->modulation().modulator(1).values[at(MacroSetting::value)] == 0.0f);
    CHECK(e->modulator_output(1) == 1.0f);
}

TEST_CASE("modulation settings: modulated settings while rendering do not allocate or lock",
          "[modulation][settings][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        engine.publish(0, dc_instrument(0.5f));
        const ModType types[] = {ModType::macro, ModType::lfo,    ModType::env,
                                 ModType::note,  ModType::random, ModType::step};
        for (std::uint8_t m = 0; m < 6; ++m) {
            REQUIRE(engine.set_modulator(m, default_modulator_settings(types[m])) == ModResult::ok);
            REQUIRE(engine.assign_modulation(on_level(m, 0.1f)) == ModResult::ok);
            for (std::size_t s = 0; s < mod_setting_count; s += 3) {
                REQUIRE(engine.assign_modulation(on_setting(m, (m + 1u) % 6u, s, 0.3f, ModPolarity::bi)) ==
                        ModResult::ok);
            }
        }
        float l[512];
        float r[512];
        float* outputs[] = {l, r};
        for (int round = 0; round < 200; ++round) {
            const auto m = static_cast<std::uint8_t>(round % 6);
            const auto setting = static_cast<std::size_t>(round % static_cast<int>(mod_setting_count));
            REQUIRE(engine.set_modulator_setting(m, setting, static_cast<float>(round % 3) * 0.4f) == ModResult::ok);
            if (round % 25 == 24) {
                REQUIRE(engine.set_modulator(m, default_modulator_settings(types[(m + 2u) % 6u])) == ModResult::ok);
            }
            if (round % 40 == 39) {
                (void)engine.remove_modulation(m, modulator_setting_address((m + 1u) % 6u, 0), false);
            }
            const auto pitch = static_cast<std::uint8_t>(60 + round % 5);
            const auto at_frame = static_cast<std::uint32_t>(round * 7 % 300);
            REQUIRE(engine.push_command(Command::make_note_on(pitch, 0.7f, at_frame, 0)));
            REQUIRE(engine.push_command(Command::make_note_off(pitch, at_frame + 50, 0)));
            engine.render(nullptr, 0, outputs, 2, round % 3 == 0 ? 512u : 77u);
            Event e{};
            while (engine.pop_event(e)) {
            }
        }
        CHECK(log.total() == 0);
    }
}
