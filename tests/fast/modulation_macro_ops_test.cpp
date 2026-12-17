// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// MACRO with two inputs and an operation (issue #441, ADR 0464): A (KNOB or a
// modulator), B (NONE, KNOB or a modulator), INV on each (BI -x, UNI 1 - x),
// the operation (A+B, A-B, AxB, A/B, MIN, MAX), the result BI when an input
// is, clamped; A/B near 0 clamps with A's sign; evaluated in bank order per
// sub-block; the defaults are the MACRO before.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clock.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/set_state.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <functional>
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

// A MACRO reading modulator `a` (or KNOB: -1) and `b` (NONE: -1, KNOB: -2).
ModulatorSettings combine(int a, MacroOp op, int b, bool a_inv = false, bool b_inv = false, float value = 0.0f)
{
    ModulatorSettings s = macro(value);
    s.values[at(MacroSetting::a)] = a < 0 ? 0.0f : macro_a_of(static_cast<std::size_t>(a));
    s.values[at(MacroSetting::b)] =
        b == -1 ? 0.0f : (b == -2 ? macro_b_knob : macro_b_of(static_cast<std::size_t>(b)));
    s.values[at(MacroSetting::op)] = static_cast<float>(op);
    s.values[at(MacroSetting::a_inv)] = a_inv ? 1.0f : 0.0f;
    s.values[at(MacroSetting::b_inv)] = b_inv ? 1.0f : 0.0f;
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

GridState grid_at(double beat)
{
    GridState g;
    g.tempo_bpm = g.next_tempo_bpm = 120.0;
    g.beat_position = beat;
    g.frames_to_next_beat = 0;
    return g;
}

// The matrix with the bank built first; run() records every modulator's
// output of every sub-block (outputs()).
struct Rig {
    ModMatrix matrix;
    ModBank bank;
    ModParamIndex index{2};
    double beat = 0.0;
    std::size_t blocks = 0;
    std::array<std::vector<float>, modulator_count> out;

    Rig() { matrix.init(2); }

    void set(std::uint8_t m, const ModulatorSettings& s)
    {
        ModRequest r;
        r.op = ModOp::set_modulator;
        r.modulator = m;
        r.settings = s;
        REQUIRE(bank.apply(r, index) == ModResult::ok);
    }
    void start() { matrix.prepare(rate, 512, bank); }
    void setting(std::uint8_t m, std::size_t s, float v)
    {
        ModRequest r;
        r.op = ModOp::set_setting;
        r.modulator = m;
        r.setting = static_cast<std::uint8_t>(s);
        r.value = v;
        matrix.apply(r);
    }

    void run(std::uint32_t total, std::uint32_t size, const std::function<void(std::size_t)>& at_block = {})
    {
        const double slope = 120.0 / (60.0 * rate);
        for (std::uint32_t done = 0; done < total;) {
            const std::uint32_t frames = std::min(size, total - done);
            matrix.begin_block(frames, 0);
            matrix.set_time(0, grid_at(beat));
            if (at_block) {
                at_block(blocks);
            }
            matrix.advance(frames);
            for (std::size_t m = 0; m < modulator_count; ++m) {
                for (std::uint32_t k = 0; k < matrix.sub_blocks(); ++k) {
                    out[m].push_back(matrix.outputs()[m * matrix.outputs_stride() + k]);
                }
            }
            matrix.end_block();
            done += frames;
            beat += frames * slope;
            ++blocks;
        }
    }
};

float combined(float va, bool a_bi, float vb, bool b_bi, MacroOp op, bool* bi = nullptr, bool a_inv = false,
               bool b_inv = false)
{
    bool b = false;
    const float v = macro_combine(va, a_bi, a_inv, true, vb, b_bi, b_inv, op, b);
    if (bi != nullptr) {
        *bi = b;
    }
    return v;
}

} // namespace

TEST_CASE("macro ops: the settings, their defaults and clamps", "[modulation][macro]")
{
    STATIC_REQUIRE(at(MacroSetting::a) == 2);
    STATIC_REQUIRE(at(MacroSetting::b_inv) == 6);
    const ModulatorSettings d = default_modulator_settings(ModType::macro);
    CHECK(d.values[at(MacroSetting::value)] == 0.0f);
    CHECK(d.values[at(MacroSetting::smoothing_ms)] == macro_default_smoothing_ms);
    CHECK(d.values[at(MacroSetting::a)] == 0.0f);     // KNOB
    CHECK(d.values[at(MacroSetting::b)] == 0.0f);     // NONE
    CHECK(d.values[at(MacroSetting::a_inv)] == 0.0f);
    CHECK(d.values[at(MacroSetting::b_inv)] == 0.0f);
    CHECK(d.values[at(MacroSetting::op)] == static_cast<float>(MacroOp::mul));
    CHECK(macro_input_a(d.values, 3) == MacroInput{MacroInput::Kind::knob, 0});
    CHECK(macro_input_b(d.values, 3) == MacroInput{});
    const auto clamped = [](MacroSetting s, float x) {
        REQUIRE(clamp_modulator_setting(ModType::macro, at(s), x));
        return x;
    };
    CHECK(clamped(MacroSetting::a, 16.4f) == 16.0f);
    CHECK(clamped(MacroSetting::a, 40.0f) == 16.0f);
    CHECK(clamped(MacroSetting::b, 40.0f) == 17.0f);
    CHECK(clamped(MacroSetting::b, -3.0f) == 0.0f);
    CHECK(clamped(MacroSetting::op, 9.0f) == 5.0f);
    CHECK(clamped(MacroSetting::a_inv, 0.7f) == 1.0f);
    // Choices, not targets.
    for (const MacroSetting s : {MacroSetting::a, MacroSetting::a_inv, MacroSetting::op, MacroSetting::b,
                                 MacroSetting::b_inv}) {
        CHECK(modulator_setting_mod_spec(ModType::macro, at(s)) == nullptr);
    }
    // The inputs: M1..M16; itself reads as KNOB (A) and NONE (B).
    const ModulatorSettings s = combine(4, MacroOp::add, 6);
    CHECK(macro_input_a(s.values, 0) == MacroInput{MacroInput::Kind::modulator, 4});
    CHECK(macro_input_b(s.values, 0) == MacroInput{MacroInput::Kind::modulator, 6});
    CHECK(macro_input_a(s.values, 4) == MacroInput{MacroInput::Kind::knob, 0});
    CHECK(macro_input_b(s.values, 6) == MacroInput{});
    CHECK(macro_input_b(combine(-1, MacroOp::add, -2).values, 0) == MacroInput{MacroInput::Kind::knob, 0});
    CHECK(set_modulator_setting_count(ModType::macro) == 7);
}

TEST_CASE("macro ops: each operation, the result's polarity and its clamp", "[modulation][macro]")
{
    bool bi = true;
    // UNI x UNI: UNI, 0..1.
    CHECK(combined(0.5f, false, 0.4f, false, MacroOp::mul, &bi) == Approx(0.2f));
    CHECK_FALSE(bi);
    CHECK(combined(0.5f, false, 0.4f, false, MacroOp::add) == Approx(0.9f));
    CHECK(combined(0.8f, false, 0.4f, false, MacroOp::add) == 1.0f); // clamped
    CHECK(combined(0.5f, false, 0.2f, false, MacroOp::sub) == Approx(0.3f));
    CHECK(combined(0.2f, false, 0.5f, false, MacroOp::sub) == 0.0f); // UNI: not below 0
    CHECK(combined(0.2f, false, 0.5f, false, MacroOp::div) == Approx(0.4f));
    CHECK(combined(0.5f, false, 0.2f, false, MacroOp::div) == 1.0f);
    CHECK(combined(0.2f, false, 0.5f, false, MacroOp::min) == Approx(0.2f));
    CHECK(combined(0.2f, false, 0.5f, false, MacroOp::max) == Approx(0.5f));
    // A BI input makes the result BI: x = 2v - 1, put out as (x + 1) / 2.
    // LFO at its top (x = 1) times 0.5: x 0.5, v 0.75.
    CHECK(combined(1.0f, true, 0.5f, false, MacroOp::mul, &bi) == Approx(0.75f));
    CHECK(bi);
    CHECK(combined(0.0f, true, 0.5f, false, MacroOp::mul) == Approx(0.25f)); // x -0.5
    CHECK(combined(0.5f, false, 0.0f, true, MacroOp::mul, &bi) == Approx(0.25f));
    CHECK(bi);
    // BI x BI: -1 x -1 = 1.
    CHECK(combined(0.0f, true, 0.0f, true, MacroOp::mul) == Approx(1.0f));
    // BI sums clamp to -1..1.
    CHECK(combined(0.0f, true, 0.0f, true, MacroOp::add) == 0.0f);    // -2: -1
    CHECK(combined(1.0f, true, 1.0f, true, MacroOp::add) == 1.0f);    // 2: 1
    CHECK(combined(0.0f, true, 0.5f, false, MacroOp::sub) == 0.0f);   // -1 - 0.5: -1
    CHECK(combined(0.75f, true, 0.5f, false, MacroOp::add) == 1.0f);  // 0.5 + 0.5
    CHECK(combined(0.25f, true, 0.75f, true, MacroOp::min) == Approx(0.25f));
    CHECK(combined(0.25f, true, 0.75f, true, MacroOp::max) == Approx(0.75f));
    // A BI MIN with a UNI input: the UNI 0 is the middle of the BI range.
    CHECK(combined(0.25f, true, 0.0f, false, MacroOp::max) == Approx(0.5f));
    // B NONE: A as it is (no op), its own polarity.
    bool b2 = false;
    CHECK(macro_combine(0.3f, true, false, false, 0.9f, false, false, MacroOp::mul, b2) == 0.3f);
    CHECK(b2);
    CHECK(macro_combine(0.3f, false, false, false, 0.0f, false, false, MacroOp::div, b2) == 0.3f);
    CHECK_FALSE(b2);
}

TEST_CASE("macro ops: A/B with B near 0 clamps with A's sign", "[modulation][macro]")
{
    // UNI: A > 0 gives the top, A = 0 gives 0.
    CHECK(combined(0.5f, false, 0.0f, false, MacroOp::div) == 1.0f);
    CHECK(combined(0.5f, false, 0.01f, false, MacroOp::div) == 1.0f); // below 1/64
    CHECK(combined(0.0f, false, 0.0f, false, MacroOp::div) == 0.0f);
    // BI: A's sign, whatever B's.
    CHECK(combined(0.25f, true, 0.5f, true, MacroOp::div) == 0.0f); // x -0.5 / 0: -1
    CHECK(combined(0.75f, true, 0.5f, true, MacroOp::div) == 1.0f); // 0.5 / 0: 1
    CHECK(combined(0.5f, true, 0.5f, true, MacroOp::div) == 0.5f);  // 0 / 0: 0
    // From 1/64 on, the quotient (B's sign counts), clamped.
    CHECK(combined(0.6f, true, 0.25f, true, MacroOp::div) == Approx(0.3f)); // 0.2 / -0.5 = -0.4: v 0.3
    CHECK(combined(0.1f, false, 0.4f, false, MacroOp::div) == Approx(0.25f));
    CHECK(combined(0.1f, false, macro_div_min, false, MacroOp::div) == 1.0f); // 6.4: clamped
}

TEST_CASE("macro ops: INV mirrors a BI input as -x and a UNI one as 1 - x", "[modulation][macro]")
{
    bool bi = false;
    // UNI: 1 - x. INV 0.2 x 1 = 0.8.
    CHECK(combined(0.2f, false, 1.0f, false, MacroOp::mul, &bi, true, false) == Approx(0.8f));
    // BI: -x. INV of x 0.5 (v 0.75) is x -0.5; times UNI 1: v 0.25.
    CHECK(combined(0.75f, true, 1.0f, false, MacroOp::mul, &bi, true, false) == Approx(0.25f));
    CHECK(bi);
    // On B: LFO x (1 - ENV): the ENV at 0 lets the LFO through, at 1 mutes it.
    CHECK(combined(1.0f, true, 0.0f, false, MacroOp::mul, nullptr, false, true) == Approx(1.0f));
    CHECK(combined(1.0f, true, 1.0f, false, MacroOp::mul, nullptr, false, true) == Approx(0.5f)); // x 0
    CHECK(combined(1.0f, true, 0.75f, false, MacroOp::mul, nullptr, false, true) == Approx(0.625f));
    // B NONE: INV on A alone, either polarity, is 1 - v.
    CHECK(macro_combine(0.3f, false, true, false, 0.0f, false, false, MacroOp::mul, bi) == Approx(0.7f));
    CHECK(macro_combine(0.3f, true, true, false, 0.0f, false, false, MacroOp::mul, bi) == Approx(0.7f));
}

TEST_CASE("macro ops: the result's polarity through other MACROs, and the range a tap assigns",
          "[modulation][macro]")
{
    std::array<ModulatorSettings, modulator_count> bank{};
    bank[0] = free_lfo(LfoShape::sine, 1.0f);
    bank[1] = default_modulator_settings(ModType::env);
    bank[2] = combine(1, MacroOp::mul, -1);          // M3 = M2 (ENV): UNI
    bank[3] = combine(0, MacroOp::mul, 1, false, true); // M4 = M1 x INV M2: BI
    bank[4] = combine(3, MacroOp::add, -2);          // M5 = M4 + KNOB: BI through M4
    bank[5] = combine(6, MacroOp::add, -1);          // M6 and M7 read each other: a loop, UNI
    bank[6] = combine(5, MacroOp::add, -1);
    bank[7] = macro(0.5f);
    CHECK(mod_output_bipolar(bank, 0));
    CHECK_FALSE(mod_output_bipolar(bank, 1));
    CHECK_FALSE(mod_output_bipolar(bank, 2));
    CHECK(mod_output_bipolar(bank, 3));
    CHECK(mod_output_bipolar(bank, 4));
    CHECK_FALSE(mod_output_bipolar(bank, 5));
    CHECK_FALSE(mod_output_bipolar(bank, 7));
    CHECK(default_mod_range(bank, 3) == ModRange{-0.25f, 0.25f});
    CHECK(default_mod_range(bank, 2) == ModRange{0.0f, 0.25f});
    CHECK(default_mod_range(bank, 7) == default_mod_range(ModType::macro));
    CHECK(default_mod_range(bank, 0) == default_mod_range(ModType::lfo));
}

TEST_CASE("macro ops: the defaults run as the MACRO before, its glide included", "[modulation][macro]")
{
    // A MACRO with no inputs puts out its value, glides over SMOOTH to a new
    // one and lands exactly; with A INV, 1 - value.
    Rig rig;
    rig.set(0, macro(0.6f, 0.0f));
    ModulatorSettings inv = macro(0.6f, 0.0f);
    inv.values[at(MacroSetting::a_inv)] = 1.0f;
    rig.set(1, inv);
    rig.set(2, macro(0.0f, 10.0f)); // 480 frames: 15 sub-blocks
    rig.start();
    rig.run(4096, 512, [&](std::size_t b) {
        if (b == 2) {
            rig.setting(2, at(MacroSetting::value), 1.0f);
        }
    });
    for (const float v : rig.out[0]) {
        REQUIRE(v == 0.6f);
    }
    for (const float v : rig.out[1]) {
        REQUIRE(v == Approx(0.4f));
    }
    const auto& g = rig.out[2];
    REQUIRE(g.size() == 128);
    CHECK(g[31] == 0.0f);                       // before the change
    CHECK(g[32] == Approx(32.0f / 480.0f));     // the glide's first sub-block
    CHECK(g[32 + 7] == Approx(256.0f / 480.0f));
    CHECK(g[32 + 14] == 1.0f);                  // 480 frames on: landed exactly
    CHECK(g.back() == 1.0f);
}

TEST_CASE("macro ops: LFO x (1 - ENV) ducks the LFO while the envelope is up", "[modulation][macro]")
{
    // M1 a 1 Hz SQUARE (x = +1 for half a second), M2 an AD envelope on
    // track 1 (instant attack, 30 s decay: about 1 from the note on), M3 =
    // M1 x INV M2, no smoothing. Before the note M3 is the LFO (v 1); from
    // the note's sub-block on it is about 0 (v 0.5).
    Rig rig;
    rig.set(0, free_lfo(LfoShape::square, 1.0f));
    ModulatorSettings env = default_modulator_settings(ModType::env);
    env.values[at(EnvSetting::mode)] = static_cast<float>(EnvMode::ad);
    env.values[at(EnvSetting::attack_ms)] = 0.0f;
    env.values[at(EnvSetting::decay_ms)] = env_max_ms;
    rig.set(1, env);
    rig.set(2, combine(0, MacroOp::mul, 1, false, true));
    rig.start();
    rig.run(8192, 512, [&](std::size_t b) {
        if (b == 8) { // frame 4096: sub-block 128
            rig.matrix.note(ModNote{0, 60, 1.0f, true}, 0);
        }
    });
    const auto& m3 = rig.out[2];
    REQUIRE(m3.size() == 256);
    for (std::size_t k = 1; k < 128; ++k) {
        REQUIRE(m3[k] == Approx(1.0f));
    }
    // From the note: the envelope at its peak, INV'd to 0, the product 0.
    for (std::size_t k = 129; k < 256; ++k) {
        REQUIRE(m3[k] == Approx(0.5f).margin(0.01));
    }
}

TEST_CASE("macro ops: an input earlier in the bank is read this sub-block, a later one the sub-block before",
          "[modulation][macro]")
{
    // M2 a 10 Hz SAW (a new value every sub-block). M1 (before it) and M3
    // (after it) read it alone (B NONE): M3 is M2 in the same sub-block, M1
    // is M2 one sub-block late. At any block size.
    for (const std::uint32_t size : {512u, 77u}) {
        INFO("block " << size);
        Rig rig;
        rig.set(1, free_lfo(LfoShape::saw, 10.0f));
        rig.set(0, combine(1, MacroOp::mul, -1));
        rig.set(2, combine(1, MacroOp::mul, -1));
        rig.start();
        rig.run(48000, size);
        const auto& m1 = rig.out[0];
        const auto& m2 = rig.out[1];
        const auto& m3 = rig.out[2];
        REQUIRE(m2.size() > 1000);
        bool moved = false;
        for (std::size_t k = 1; k < m2.size(); ++k) {
            REQUIRE(m3[k] == m2[k]);
            REQUIRE(m1[k] == m2[k - 1]); // the sub-block before, at any block size
            moved = moved || m2[k] != m2[k - 1];
        }
        CHECK(moved);
    }
}

TEST_CASE("macro ops: a MACRO reads another MACRO, SMOOTH glides the result", "[modulation][macro]")
{
    // M1 a MACRO knob at 0.5; M2 = M1 x KNOB (its own value 0.5): 0.25; M3 =
    // M2 + M1: 0.75; SMOOTH on M3 glides when M1 moves.
    Rig rig;
    rig.set(0, macro(0.5f));
    rig.set(1, combine(0, MacroOp::mul, -2, false, false, 0.5f));
    ModulatorSettings m3 = combine(1, MacroOp::add, 0);
    m3.values[at(MacroSetting::smoothing_ms)] = 10.0f; // 15 sub-blocks
    rig.set(2, m3);
    rig.start();
    rig.run(4096, 512, [&](std::size_t b) {
        if (b == 4) { // sub-block 64
            rig.setting(0, at(MacroSetting::value), 1.0f);
        }
    });
    CHECK(rig.out[1][10] == Approx(0.25f));
    CHECK(rig.out[2][0] == Approx(0.75f)); // the first result lands at once
    CHECK(rig.out[2][63] == Approx(0.75f));
    // M1 at 1: M2 0.5, M3's target 1.5, clamped to 1: it glides there.
    CHECK(rig.out[1][64] == Approx(0.5f));
    CHECK(rig.out[2][64] > 0.75f);
    CHECK(rig.out[2][64] < 0.8f);
    CHECK(rig.out[2][127] == Approx(1.0f));
}

TEST_CASE("macro ops: a set doesn't let a MACRO read itself", "[modulation][macro][sets]")
{
    SetModulators mods;
    mods.slots[2] = combine(2, MacroOp::add, 2, true, true); // M3 reading M3
    mods.slots[3] = combine(2, MacroOp::div, 0);             // M4 reading M3 and M1
    clamp_set_modulators(mods);
    CHECK(mods.slots[2].values[at(MacroSetting::a)] == 0.0f);
    CHECK(mods.slots[2].values[at(MacroSetting::b)] == 0.0f);
    CHECK(mods.slots[2].values[at(MacroSetting::a_inv)] == 1.0f);
    CHECK(mods.slots[3].values[at(MacroSetting::a)] == macro_a_of(2));
    CHECK(mods.slots[3].values[at(MacroSetting::b)] == macro_b_of(0));
    CHECK(mods.slots[3].values[at(MacroSetting::op)] == static_cast<float>(MacroOp::div));
}

TEST_CASE("macro ops: MACROs with inputs while rendering do not allocate or lock",
          "[modulation][macro][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = pun::test::manual_pitch_cache({}, 12);
        config.sound_shaper.background = false;
        config.key_analyzer.background = false;
        config.take_copier_background = false;
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.5f, 96000), 60,
                                                      pun::test::instant_envelope(), 0.0, 1.0f));
        REQUIRE(engine.set_modulator(0, free_lfo(LfoShape::sine, 3.0f)) == ModResult::ok);
        REQUIRE(engine.set_modulator(1, default_modulator_settings(ModType::env)) == ModResult::ok);
        REQUIRE(engine.set_modulator(2, combine(0, MacroOp::mul, 1, false, true, 0.0f)) == ModResult::ok);
        REQUIRE(engine.set_modulator(3, combine(4, MacroOp::div, 2, true, false, 0.3f)) == ModResult::ok);
        REQUIRE(engine.set_modulator(4, combine(-1, MacroOp::max, -2, false, true, 0.7f)) == ModResult::ok);
        for (std::uint8_t m = 2; m < 5; ++m) {
            ModAssignment a;
            a.modulator = m;
            a.target = channel_address(0, ChannelParam::level);
            a.from = -0.2f;
            a.to = 0.2f;
            REQUIRE(engine.assign_modulation(a) == ModResult::ok);
        }
        float l[512];
        float r[512];
        float* outputs[] = {l, r};
        for (int round = 0; round < 200; ++round) {
            const auto m = static_cast<std::uint8_t>(2 + round % 3);
            const auto setting = at(MacroSetting::smoothing_ms) + static_cast<std::size_t>(round % 6);
            REQUIRE(engine.set_modulator_setting(m, setting, static_cast<float>(round % 5)) == ModResult::ok);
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
