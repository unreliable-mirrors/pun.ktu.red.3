// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// A modulator's GATE (issue #298, ADR 0343): below LOW its output is LOW TO,
// above HIGH it is HIGH TO, between them it passes; SMOOTH glides a zone
// change. The assignments, driven modulators and readouts get the gated value.
//
// Most cases drive the matrix directly, the gated modulator on track 0's
// Level, 0..1, so a sub-block's sum is its gated output.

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

// `s` with its gate ON.
ModulatorSettings gated(ModulatorSettings s, float low = 0.5f, float low_to = 0.0f, float high = 0.5f,
                        float high_to = 1.0f, float smooth_ms = 0.0f)
{
    s.values[at(GateSetting::on)] = 1.0f;
    s.values[at(GateSetting::low)] = low;
    s.values[at(GateSetting::low_to)] = low_to;
    s.values[at(GateSetting::high)] = high;
    s.values[at(GateSetting::high_to)] = high_to;
    s.values[at(GateSetting::smooth_ms)] = smooth_ms;
    return s;
}

ModAssignment to_target(std::uint8_t m, const ModAddress& target, float from = 0.0f, float to = 1.0f)
{
    ModAssignment a;
    a.modulator = m;
    a.target = target;
    a.from = from;
    a.to = to;
    return a;
}

ModAssignment on_level(std::uint8_t m, float to = 1.0f)
{
    return to_target(m, channel_address(0, ChannelParam::level), 0.0f, to);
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

TEST_CASE("modulation gate: the settings, after every type's own, their clamps and targets", "[modulation][gate]")
{
    // p22..p27 of every modulator; the types' own addresses are as before.
    STATIC_REQUIRE(at(GateSetting::on) == 21);
    STATIC_REQUIRE(at(GateSetting::smooth_ms) == 26);
    STATIC_REQUIRE(mod_setting_count == 27);
    CHECK(default_modulator_settings(ModType::none) == ModulatorSettings{}); // an empty slot stays one
    for (const ModType type : {ModType::lfo, ModType::env, ModType::note, ModType::random, ModType::step,
                               ModType::macro, ModType::scene}) {
        const ModulatorSettings s = default_modulator_settings(type);
        CHECK(s.values[at(GateSetting::on)] == 0.0f);
        CHECK(s.values[at(GateSetting::low)] == 0.5f);
        CHECK(s.values[at(GateSetting::low_to)] == 0.0f);
        CHECK(s.values[at(GateSetting::high)] == 0.5f);
        CHECK(s.values[at(GateSetting::high_to)] == 1.0f);
        CHECK(s.values[at(GateSetting::smooth_ms)] == 0.0f);
        const auto clamped = [type](GateSetting g, float x) {
            REQUIRE(clamp_modulator_setting(type, at(g), x));
            return x;
        };
        CHECK(clamped(GateSetting::on, 0.7f) == 1.0f);
        CHECK(clamped(GateSetting::low, -1.0f) == 0.0f);
        CHECK(clamped(GateSetting::high_to, 3.0f) == 1.0f);
        CHECK(clamped(GateSetting::smooth_ms, 1500.0f) == 1500.0f);
        CHECK(clamped(GateSetting::smooth_ms, 9000.0f) == gate_smooth_max_ms);
        CHECK(modulator_setting_mod_spec(type, at(GateSetting::on)) == nullptr); // a switch
        for (const GateSetting g : {GateSetting::low, GateSetting::low_to, GateSetting::high, GateSetting::high_to}) {
            REQUIRE(modulator_setting_mod_spec(type, at(g)) != nullptr);
            CHECK(modulator_setting_mod_spec(type, at(g))->curve == ModCurve::linear);
        }
        REQUIRE(modulator_setting_mod_spec(type, at(GateSetting::smooth_ms)) != nullptr);
        CHECK(modulator_setting_mod_spec(type, at(GateSetting::smooth_ms))->curve == ModCurve::log);
        CHECK(modulator_setting_effective(type, at(GateSetting::smooth_ms), 0.0f, 1.0f) == gate_smooth_max_ms);
        CHECK(modulator_setting_effective(type, at(GateSetting::smooth_ms), 100.0f, -1.0f) == 0.0f);
    }
    CHECK(modulator_setting_mod_spec(ModType::lfo, mod_setting_count) == nullptr);
}

TEST_CASE("modulation gate: each zone and its exact edges", "[modulation][gate]")
{
    const auto out = [](float v, float low, float high) {
        Rig rig;
        rig.set(0, gated(macro(v), low, 0.1f, high, 0.9f));
        rig.assign(on_level(0));
        rig.start();
        const float before = rig.matrix.output(0); // the readout before the first block
        rig.run(64, {64});
        CHECK(rig.level[0] == before);
        CHECK(rig.level[1] == before);
        CHECK(rig.matrix.output(0) == before);
        return before;
    };
    const float below = std::nextafter(0.25f, 0.0f);
    const float above = std::nextafter(0.75f, 1.0f);
    CHECK(out(0.0f, 0.25f, 0.75f) == 0.1f);
    CHECK(out(below, 0.25f, 0.75f) == 0.1f);
    CHECK(out(0.25f, 0.25f, 0.75f) == 0.25f); // on LOW: passes
    CHECK(out(0.6f, 0.25f, 0.75f) == 0.6f);
    CHECK(out(0.75f, 0.25f, 0.75f) == 0.75f); // on HIGH: passes
    CHECK(out(above, 0.25f, 0.75f) == 0.9f);
    CHECK(out(1.0f, 0.25f, 0.75f) == 0.9f);
    // LOW = HIGH: no middle, HIGH TO from the threshold on.
    CHECK(out(below, 0.25f, 0.25f) == 0.1f);
    CHECK(out(0.25f, 0.25f, 0.25f) == 0.9f);
    CHECK(out(0.0f, 0.0f, 0.0f) == 0.9f);
    CHECK(out(1.0f, 1.0f, 1.0f) == 0.9f);
    // LOW above HIGH: HIGH = LOW.
    CHECK(out(0.5f, 0.75f, 0.25f) == 0.1f);
    CHECK(out(0.75f, 0.75f, 0.25f) == 0.9f);
}

TEST_CASE("modulation gate: a STEP and a MACRO sitting exactly on LOW = HIGH switch", "[modulation][gate][step]")
{
    ModulatorSettings s = default_modulator_settings(ModType::step);
    s.values[at(StepSetting::count)] = static_cast<float>(StepCount::four);
    s.values[at(StepSetting::length)] = 0.0f; // 1/16: 6000 frames
    const float steps[] = {0.3f, 0.29f, 0.3f, 0.0f};
    for (std::size_t i = 0; i < 4; ++i) {
        s.values[step_value_setting(i)] = steps[i];
    }
    Rig rig;
    rig.set(0, gated(s, 0.3f, 0.0f, 0.3f, 1.0f));
    rig.assign(on_level(0));
    rig.start();
    rig.run(24000, {480});
    const auto sub = [&](std::size_t step) { return rig.level[(step * 6000 + 3000) / 32]; }; // the middle of a step
    CHECK(sub(0) == 1.0f);
    CHECK(sub(1) == 0.0f);
    CHECK(sub(2) == 1.0f);
    CHECK(sub(3) == 0.0f);

    Rig knob;
    knob.set(0, gated(macro(0.0f), 0.3f, 0.0f, 0.3f, 1.0f));
    knob.assign(on_level(0));
    knob.start();
    knob.run(64 * 3, {64}, [&](std::size_t block) {
        knob.setting(0, at(MacroSetting::value), block == 1 ? 0.3f : 0.1f);
    });
    CHECK(knob.level == std::vector<float>{0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f});
}

TEST_CASE("modulation gate: a SINE becomes a square", "[modulation][gate][lfo]")
{
    const auto run = [](const ModulatorSettings& s) {
        Rig rig;
        rig.set(0, s);
        rig.assign(on_level(0));
        rig.start();
        rig.run(48000, {512});
        return rig.level;
    };
    const std::vector<float> sine = run(free_lfo(LfoShape::sine, 3.0f));
    const std::vector<float> square = run(gated(free_lfo(LfoShape::sine, 3.0f)));
    REQUIRE(sine.size() == square.size());
    std::size_t edges = 0;
    for (std::size_t k = 0; k < sine.size(); ++k) {
        REQUIRE(square[k] == (sine[k] >= 0.5f ? 1.0f : 0.0f));
        edges += k > 0 && square[k] != square[k - 1] ? 1u : 0u;
    }
    CHECK(edges >= 5); // 3 cycles: up and down
    CHECK(edges <= 6);
}

TEST_CASE("modulation gate: SMOOTH glides into, between and out of the zones, following the value",
          "[modulation][gate]")
{
    // 20 ms: 960 frames, 30 sub-blocks. A change at sub-block c has run one
    // sub-block by then (as MACRO's smoothing) and lands at c + 29.
    Rig rig;
    rig.set(0, gated(macro(0.5f), 0.25f, 0.1f, 0.75f, 0.9f, 20.0f));
    rig.assign(on_level(0));
    rig.start();
    rig.run(1280 * 5, {1280 / 4}, [&](std::size_t block) { // 10 sub-blocks a block, 40 a move
        const auto value = at(MacroSetting::value);
        switch (block) {
        case 4: rig.setting(0, value, 0.0f); break;   // 40: into LOW
        case 8: rig.setting(0, value, 1.0f); break;   // 80: LOW to HIGH
        case 12: rig.setting(0, value, 0.4f); break;  // 120: out, to 0.4 ...
        case 13: rig.setting(0, value, 0.6f); break;  // 130: ... which moves to 0.6 on the way
        case 16: rig.setting(0, value, 0.5f); break;  // 160: inside the middle, no glide
        case 17: rig.setting(0, value, 1.0f); break;  // 170: to HIGH ...
        case 18: rig.setting(0, value, 0.0f); break;  // 180: ... and to LOW from part way
        default: break;
        }
    });
    const auto& l = rig.level;
    REQUIRE(l.size() == 200);
    const auto glide = [](float from, float to, std::size_t k) {
        return Approx(from + (to - from) * std::min(1.0, static_cast<double>(k + 1) / 30.0)).margin(1e-6);
    };
    for (std::size_t k = 0; k < 40; ++k) {
        INFO("sub-block " << k << " of a move");
        CHECK(l[k] == 0.5f); // the first value lands at once
        CHECK(l[40 + k] == glide(0.5f, 0.1f, k));
        CHECK(l[80 + k] == glide(0.1f, 0.9f, k));
        CHECK(l[120 + k] == glide(0.9f, k < 10 ? 0.4f : 0.6f, k));
    }
    CHECK(l[69] == 0.1f); // landed exactly
    CHECK(l[68] != 0.1f);
    CHECK(l[160] == 0.5f);
    CHECK(l[179] == glide(0.5f, 0.9f, 9));
    for (std::size_t k = 0; k < 20; ++k) {
        CHECK(l[180 + k] == glide(l[179], 0.1f, k));
    }
}

TEST_CASE("modulation gate: LOW moved by another LFO, from the next sub-block; LOW above HIGH reads as HIGH = LOW",
          "[modulation][gate][settings]")
{
    Rig rig;
    rig.set(0, free_lfo(LfoShape::triangle, 5.0f));
    rig.set(1, gated(macro(0.5f), 0.0f, 0.1f, 0.4f, 0.9f));
    rig.assign(to_target(0, modulator_setting_address(1, at(GateSetting::low))));
    rig.assign(on_level(1));
    rig.assign(to_target(0, channel_address(1, ChannelParam::level)));
    rig.start();
    rig.run(48000, {480});
    std::vector<float> seen;
    double position = 0.0;
    float low = 0.0f;
    for (const float out : rig.level) {
        REQUIRE(out == (low <= 0.5f ? 0.9f : 0.1f)); // v is past HIGH, until LOW passes it
        seen.push_back(out);
        low = lfo_value(LfoShape::triangle, position, 0);
        position += 32.0 * 5.0 / rate;
    }
    CHECK(std::count(seen.begin(), seen.end(), 0.1f) > 600);
    CHECK(std::count(seen.begin(), seen.end(), 0.9f) > 600);
    CHECK(rig.matrix.bank().modulator(1).values[at(GateSetting::low)] == 0.0f); // the base stays the player's
}

TEST_CASE("modulation gate: a modulator passes its gated value on to the one it drives", "[modulation][gate][settings]")
{
    Rig rig;
    rig.set(0, gated(macro(0.6f)));
    rig.set(1, macro(0.0f));
    rig.assign(to_target(0, modulator_setting_address(1, at(MacroSetting::value)), 0.0f, 0.5f));
    rig.assign(on_level(1));
    rig.start();
    rig.run(128, {128});
    CHECK(rig.level == std::vector<float>{0.0f, 0.5f, 0.5f, 0.5f}); // 1 x 0.5, not 0.6 x 0.5
}

TEST_CASE("modulation gate: a type change keeps it, and glides a zone change; ON glides, OFF is immediate",
          "[modulation][gate]")
{
    ModulatorSettings off = gated(macro(1.0f), 0.2f, 0.3f, 0.6f, 0.7f, 20.0f);
    off.on = false;
    const ModulatorSettings lfo = modulator_settings_as(off, ModType::lfo);
    ModulatorSettings expected = gated(default_modulator_settings(ModType::lfo), 0.2f, 0.3f, 0.6f, 0.7f, 20.0f);
    expected.on = false;
    CHECK(lfo == expected);
    CHECK(modulator_settings_as(ModulatorSettings{}, ModType::env) == default_modulator_settings(ModType::env));

    // MACRO at 1 (HIGH TO 1), then NOTE, which starts at 0 (LOW TO 0).
    Rig rig;
    rig.set(0, gated(macro(1.0f), 0.5f, 0.0f, 0.5f, 1.0f, 20.0f));
    rig.assign(on_level(0));
    rig.start();
    rig.run(320 * 5, {320}, [&](std::size_t block) {
        if (block == 1) {
            rig.retype(0, modulator_settings_as(rig.matrix.bank().modulator(0), ModType::note));
        }
    });
    CHECK(rig.level[9] == 1.0f);
    for (std::size_t k = 10; k < 50; ++k) {
        CHECK(rig.level[k] == Approx(1.0 - std::min(1.0, static_cast<double>(k - 9) / 30.0)).margin(1e-6));
    }

    Rig sw;
    ModulatorSettings s = gated(macro(0.6f), 0.5f, 0.0f, 0.5f, 1.0f, 20.0f);
    s.values[at(GateSetting::on)] = 0.0f;
    sw.set(0, s);
    sw.assign(on_level(0));
    sw.start();
    sw.run(320 * 3, {320}, [&](std::size_t block) {
        if (block > 0) {
            sw.setting(0, at(GateSetting::on), block == 1 ? 1.0f : 0.0f);
        }
    });
    CHECK(sw.level[9] == 0.6f);
    CHECK(sw.level[10] == Approx(0.6 + 0.4 / 30.0));
    CHECK(sw.level[19] == Approx(0.6 + 0.4 / 3.0));
    CHECK(sw.level[20] == 0.6f);
}

TEST_CASE("modulation gate: every type is gated", "[modulation][gate]")
{
    for (const ModType type : {ModType::lfo, ModType::env, ModType::note, ModType::random, ModType::step,
                               ModType::macro, ModType::scene}) {
        INFO("type " << static_cast<int>(type));
        Rig rig;
        rig.set(0, gated(default_modulator_settings(type), 0.5f, 0.2f, 0.5f, 0.8f));
        rig.assign(on_level(0));
        rig.start();
        rig.run(96000, {480}, [&](std::size_t block) {
            if (block % 20 == 5) {
                rig.matrix.note(ModNote{0, 60, 1.0f, block % 40 == 5}, 0);
            }
        });
        CHECK(std::all_of(rig.level.begin(), rig.level.end(), [](float x) { return x == 0.2f || x == 0.8f; }));
        if (type == ModType::lfo || type == ModType::env || type == ModType::note) {
            CHECK(std::count(rig.level.begin(), rig.level.end(), 0.2f) > 0);
            CHECK(std::count(rig.level.begin(), rig.level.end(), 0.8f) > 0);
        }
    }
}

TEST_CASE("modulation gate: the same at any block size of whole sub-blocks", "[modulation][gate]")
{
    const auto run = [](const std::vector<std::uint32_t>& sizes) {
        Rig rig;
        rig.set(0, gated(free_lfo(LfoShape::sine, 4.0f), 0.3f, 0.6f, 0.7f, 0.1f, 15.0f));
        rig.set(1, free_lfo(LfoShape::triangle, 7.0f));
        rig.assign(to_target(1, modulator_setting_address(0, at(GateSetting::high)), -0.3f, 0.3f));
        rig.assign(to_target(1, modulator_setting_address(0, at(GateSetting::smooth_ms)), -0.1f, 0.1f));
        rig.assign(on_level(0));
        rig.start();
        rig.run(48000, sizes);
        return rig.level;
    };
    const std::vector<float> a = run({512});
    REQUIRE(a.size() == 1500);
    CHECK(a == run({64}));
    CHECK(a == run({32, 96, 256, 160}));
}

TEST_CASE("modulation gate: OFF renders bit for bit as without it, whatever its settings", "[modulation][gate][engine]")
{
    const auto base = [](Engine& x, const ModulatorSettings& s) {
        REQUIRE(x.set_modulator(1, s) == ModResult::ok);
        REQUIRE(x.assign_modulation(on_level(1, -0.4f)) == ModResult::ok);
    };
    const ModulatorSettings plain = free_lfo(LfoShape::sine, 3.0f);
    ModulatorSettings off = gated(plain, 0.2f, 0.9f, 0.6f, 0.1f, 100.0f);
    off.values[at(GateSetting::on)] = 0.0f;
    const std::vector<std::uint32_t> sizes{128, 77, 512, 32};
    auto a = dc_engine([&](Engine& x) { base(x, plain); });
    auto b = dc_engine([&](Engine& x) {
        base(x, off);
        REQUIRE(x.set_modulator(0, free_lfo(LfoShape::sine, 2.0f)) == ModResult::ok); // moving the gate's settings
        REQUIRE(x.assign_modulation(to_target(0, modulator_setting_address(1, at(GateSetting::low)))) == ModResult::ok);
    });
    auto c = dc_engine([&](Engine& x) { base(x, gated(plain)); });
    const std::vector<float> dry = render(*a, 60, sizes);
    CHECK(dry == render(*b, 60, sizes));
    CHECK(dry != render(*c, 60, sizes));
}

TEST_CASE("modulation gate: the readouts give the gated value", "[modulation][gate][engine]")
{
    auto e = dc_engine([](Engine& x) {
        REQUIRE(x.set_modulator(0, gated(macro(0.3f), 0.5f, 0.25f)) == ModResult::ok);
        REQUIRE(x.assign_modulation(on_level(0, -1.0f)) == ModResult::ok);
    });
    (void)render(*e, 20, {128});
    CHECK(e->modulator_output(0) == 0.25f);
    const ModReadout& r = e->mod_readout();
    CHECK(r.modulators[0].output == 0.25f);
    REQUIRE(r.count == 1);
    CHECK(r.assignments[0].contribution == -0.25f);
    CHECK(r.assignments[0].value == Approx(r.assignments[0].base - 0.25f));
}

TEST_CASE("modulation gate: gates while rendering do not allocate or lock",
          "[modulation][gate][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        engine.publish(0, dc_instrument(0.5f));
        const ModType types[] = {ModType::macro,  ModType::lfo,  ModType::env,  ModType::note,
                                 ModType::random, ModType::step, ModType::scene};
        for (std::uint8_t m = 0; m < 7; ++m) {
            REQUIRE(engine.set_modulator(m, gated(default_modulator_settings(types[m]), 0.3f, 0.1f, 0.6f, 0.8f, 5.0f)) ==
                    ModResult::ok);
            REQUIRE(engine.assign_modulation(on_level(m, 0.1f)) == ModResult::ok);
            for (std::size_t s = at(GateSetting::low); s <= at(GateSetting::smooth_ms); ++s) {
                REQUIRE(engine.assign_modulation(to_target(m, modulator_setting_address((m + 1u) % 7u, s), -0.3f, 0.3f)) ==
                        ModResult::ok);
            }
        }
        float l[512];
        float r[512];
        float* outputs[] = {l, r};
        for (int round = 0; round < 200; ++round) {
            const auto m = static_cast<std::uint8_t>(round % 7);
            const auto setting = at(GateSetting::on) + static_cast<std::size_t>(round % 6);
            REQUIRE(engine.set_modulator_setting(m, setting, static_cast<float>(round % 3) * 0.4f) == ModResult::ok);
            if (round % 25 == 24) {
                const ModulatorSettings now = engine.modulation().modulator(m);
                REQUIRE(engine.set_modulator(m, modulator_settings_as(now, types[(m + 2u) % 7u])) == ModResult::ok);
            }
            const auto pitch = static_cast<std::uint8_t>(60 + round % 5);
            REQUIRE(engine.push_command(Command::make_note_on(pitch, 0.7f, 10, 0)));
            REQUIRE(engine.push_command(Command::make_note_off(pitch, 60, 0)));
            engine.render(nullptr, 0, outputs, 2, round % 3 == 0 ? 512u : 77u);
            Event e{};
            while (engine.pop_event(e)) {
            }
        }
        CHECK(log.total() == 0);
    }
}
