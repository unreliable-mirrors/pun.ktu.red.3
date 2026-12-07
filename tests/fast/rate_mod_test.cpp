// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Rate MOD (issue #302, ADR 0348): TREMOLO and AUTOPAN follow a modulator's
// output instead of their own cycle. TREMOLO: the output is the level.
// AUTOPAN: the output is the position. An empty or OFF source is no movement.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/fx_chain.hpp>
#include <pun/engine/mod_matrix.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

using pun::engine::AutopanEffect;
using pun::engine::Command;
using pun::engine::EffectType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::GateSetting;
using pun::engine::LfoRateMode;
using pun::engine::LfoSetting;
using pun::engine::LfoShape;
using pun::engine::MacroSetting;
using pun::engine::ModResult;
using pun::engine::ModType;
using pun::engine::ModulatorSettings;
using pun::engine::StepSetting;
using pun::engine::TremoloEffect;

namespace {

using A = AutopanEffect;
using T = TremoloEffect;

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr std::uint32_t max_block = 512;
constexpr float gain_step = 1.0f / 96.0f; // the slew limits per frame: a full swing per 2 ms
constexpr float pan_step = 2.0f / 96.0f;

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

template <typename Setting>
void put(ModulatorSettings& s, Setting setting, float value)
{
    s.values[static_cast<std::size_t>(setting)] = value;
}

ModulatorSettings macro(float value)
{
    ModulatorSettings s = pun::engine::default_modulator_settings(ModType::macro);
    put(s, MacroSetting::value, value);
    put(s, MacroSetting::smoothing_ms, 0.0f);
    return s;
}

ModulatorSettings lfo(LfoShape shape, float hz)
{
    ModulatorSettings s = pun::engine::default_modulator_settings(ModType::lfo);
    put(s, LfoSetting::shape, static_cast<float>(shape));
    put(s, LfoSetting::rate_mode, static_cast<float>(LfoRateMode::free));
    put(s, LfoSetting::free_hz, hz);
    return s;
}

// 1/16 steps (6000 frames at 120 BPM), four of them.
ModulatorSettings steps(const std::array<float, 4>& values)
{
    ModulatorSettings s = pun::engine::default_modulator_settings(ModType::step);
    put(s, StepSetting::count, 0.0f); // 4
    put(s, StepSetting::glide_ms, 0.0f);
    for (std::size_t i = 0; i < values.size(); ++i) {
        s.values[pun::engine::step_value_setting(i)] = values[i];
    }
    return s;
}

struct Out {
    std::vector<float> left;
    std::vector<float> right;
};

// A DC of 0.5 on track 0 (MAIN unity apart from a constant), with no
// assignment anywhere.
struct Rig {
    explicit Rig(EngineConfig config = manual_config()) : engine(config)
    {
        engine.set_master_limit_on(false); // bit-exact MAIN
        engine.prepare(rate, max_block);
        engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.5f, 960000), 60,
                                                      pun::test::instant_envelope()));
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
        dry = render(block).left[block / 2];
        REQUIRE(dry > 0.0f);
    }

    void fx(std::size_t slot, EffectType type, std::size_t m, float depth = 1.0f)
    {
        REQUIRE(engine.set_track_fx(0, slot, type));
        REQUIRE(engine.set_track_fx_param(0, slot, T::rate_mode, 2.0f)); // AUTOPAN's indexes are the same
        REQUIRE(engine.set_track_fx_param(0, slot, T::depth, depth));
        REQUIRE(engine.set_track_fx_rate_source(0, slot, m));
    }
    void source(std::size_t m, const ModulatorSettings& s) { REQUIRE(engine.set_modulator(m, s) == ModResult::ok); }

    // `frames` in blocks of `size`; as a share of the dry level when known.
    Out render(std::uint32_t frames, std::uint32_t size = block)
    {
        Out o;
        o.left.assign(frames, 0.0f);
        o.right.assign(frames, 0.0f);
        for (std::uint32_t at = 0; at < frames;) {
            const std::uint32_t n = std::min(size, frames - at);
            float* outputs[] = {o.left.data() + at, o.right.data() + at};
            engine.render(outputs, 2, n);
            Event e{};
            while (engine.pop_event(e)) {
            }
            at += n;
        }
        if (dry > 0.0f) {
            for (std::size_t i = 0; i < frames; ++i) {
                o.left[i] /= dry;
                o.right[i] /= dry;
            }
        }
        return o;
    }
    void settle() { (void)render(block * 16); } // past the 20 ms fade-in

    Engine engine;
    float dry = 0.0f;
};

float largest_step(const std::vector<float>& v)
{
    float most = 0.0f;
    for (std::size_t i = 1; i < v.size(); ++i) {
        most = std::max(most, std::abs(v[i] - v[i - 1]));
    }
    return most;
}

// A mono source of 1 at position p.
void check_position(const Out& o, std::size_t i, float p)
{
    const auto m = A::pan_matrix(p);
    CAPTURE(i, p);
    CHECK(o.left[i] == Catch::Approx(m[0] + m[1]).margin(1e-4));
    CHECK(o.right[i] == Catch::Approx(m[2] + m[3]).margin(1e-4));
}

const A& pan_of(Engine& engine, std::size_t slot)
{
    const auto unit = engine.track_fx_chain(0)->unit(slot);
    return static_cast<const A&>(*unit->instance[unit->live]);
}

} // namespace

TEST_CASE("rate mod: the source is a choice beside the parameters", "[fx][rate_mod]")
{
    CHECK(pun::engine::effect_has_rate_source(EffectType::tremolo));
    CHECK(pun::engine::effect_has_rate_source(EffectType::autopan));
    CHECK_FALSE(pun::engine::effect_has_rate_source(EffectType::delay));
    CHECK_FALSE(pun::engine::effect_has_rate_source(EffectType::none));
    CHECK(pun::engine::effect_mod_spec(EffectType::tremolo, T::rate_mode) == nullptr);
    CHECK(pun::engine::effect_mod_spec(EffectType::autopan, A::rate_mode) == nullptr);

    Engine engine(manual_config());
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_fx(0, 0, EffectType::tremolo));
    REQUIRE(engine.set_track_fx(0, 1, EffectType::delay));
    CHECK(engine.track_fx(0).slots[0].rate_source == 0); // M1
    CHECK(engine.set_track_fx_rate_source(0, 0, 15));
    CHECK(engine.track_fx(0).slots[0].rate_source == 15);
    CHECK_FALSE(engine.set_track_fx_rate_source(0, 0, 16));
    CHECK_FALSE(engine.set_track_fx_rate_source(0, 1, 2)); // a DELAY has none
    CHECK_FALSE(engine.set_track_fx_rate_source(0, 2, 2)); // empty
    CHECK_FALSE(engine.set_track_fx_rate_source(0, 99, 2));
    CHECK_FALSE(engine.set_track_fx_rate_source(99, 0, 2));
    CHECK(engine.track_fx(0).slots[0].rate_source == 15);

    // It goes where the settings go: DUPLICATE in the chain, MOVE, the set,
    // DUPLICATE of the track.
    REQUIRE(engine.set_track_fx_param(0, 0, T::rate_mode, 2.0f));
    REQUIRE(engine.duplicate_track_fx(0, 0));
    CHECK(engine.track_fx(0).slots[1].type == EffectType::tremolo);
    CHECK(engine.track_fx(0).slots[1].rate_source == 15);
    REQUIRE(engine.set_track_fx_rate_source(0, 1, 4));
    REQUIRE(engine.move_track_fx(0, 1, -1));
    CHECK(engine.track_fx(0).slots[0].rate_source == 4);
    CHECK(engine.track_fx(0).slots[1].rate_source == 15);
    const auto channel = engine.capture_channel(0);
    CHECK(channel.fx.slots[0].rate_source == 4);
    CHECK(channel.fx.slots[1].rate_source == 15);
    REQUIRE(engine.duplicate_track(0, 3).ok);
    CHECK(engine.capture_channel(3).fx == channel.fx);

    // A new effect starts at M1.
    REQUIRE(engine.set_track_fx(0, 0, EffectType::autopan));
    CHECK(engine.track_fx(0).slots[0].rate_source == 0);
}

TEST_CASE("rate mod: a MACRO is the tremolo's level and the autopan's position", "[fx][rate_mod]")
{
    for (const float v : {0.0f, 0.25f, 0.5f, 1.0f}) {
        for (const float depth : {1.0f, 0.4f}) {
            CAPTURE(v, depth);
            Rig t;
            t.source(4, macro(v)); // M5, with no assignment
            t.fx(0, EffectType::tremolo, 4, depth);
            // What MOD ignores.
            REQUIRE(t.engine.set_track_fx_param(0, 0, T::stereo_phase, 180.0f));
            REQUIRE(t.engine.set_track_fx_param(0, 0, T::shape, 2.0f));
            t.settle();
            REQUIRE(t.engine.restart_track_fx(0));
            const Out o = t.render(2048);
            for (std::size_t i = 0; i < o.left.size(); i += 61) {
                CHECK(o.left[i] == Catch::Approx(1.0f - depth * (1.0f - v)).margin(1e-5));
                CHECK(o.right[i] == Catch::Approx(1.0f - depth * (1.0f - v)).margin(1e-5));
            }

            Rig a;
            a.source(4, macro(v));
            a.fx(0, EffectType::autopan, 4, depth);
            REQUIRE(a.engine.set_track_fx_param(0, 0, A::phase, 90.0f));
            a.settle();
            REQUIRE(a.engine.restart_track_fx(0));
            check_position(a.render(512), 511, depth * (2.0f * v - 1.0f));
            CHECK(pan_of(a.engine, 0).position() == Catch::Approx(depth * (2.0f * v - 1.0f)).margin(1e-6));
        }
    }
}

TEST_CASE("rate mod: the slot's Mix blends as in the other modes", "[fx][rate_mod]")
{
    Rig r;
    r.source(0, macro(0.0f));
    r.fx(0, EffectType::tremolo, 0);
    REQUIRE(r.engine.set_track_fx_mix(0, 0, 0.25f));
    r.settle();
    CHECK(r.render(block).left[block - 1] == Catch::Approx(0.75f).margin(1e-5));
}

TEST_CASE("rate mod: an LFO is followed in a straight line between its values", "[fx][rate_mod]")
{
    // SINE at 5 Hz: at most 2 pi 5 / 2 / 48000 a frame. A step per sub-block
    // would be 32 times that.
    const double slope = 3.14159265358979 * 5.0 / rate;
    for (const std::uint32_t size : {128u, 32u, 512u, 100u, 33u, 7u}) {
        CAPTURE(size);
        Rig t;
        t.source(1, lfo(LfoShape::sine, 5.0f));
        t.fx(0, EffectType::tremolo, 1);
        t.settle();
        const Out o = t.render(24000, size);
        CHECK(o.left == o.right);
        CHECK(*std::max_element(o.left.begin(), o.left.end()) > 0.99f);
        CHECK(*std::min_element(o.left.begin(), o.left.end()) < 0.01f);
        CHECK(largest_step(o.left) < static_cast<float>(slope * (size % 32 == 0 ? 1.05 : 2.0)));
    }

    // The autopan's position is the same movement, twice as large.
    Rig a;
    a.source(1, lfo(LfoShape::sine, 5.0f));
    a.fx(0, EffectType::tremolo, 1);
    a.fx(1, EffectType::autopan, 1);
    a.settle();
    for (int b = 0; b < 100; ++b) {
        // Two effects on one source move together: the power after both is
        // the tremolo's gain squared, twice.
        const Out o = a.render(block);
        const double v = 0.5 + 0.5 * static_cast<double>(pan_of(a.engine, 1).position());
        const auto l = static_cast<double>(o.left.back());
        const auto r = static_cast<double>(o.right.back());
        CAPTURE(b, v);
        REQUIRE(l * l + r * r == Catch::Approx(2.0 * v * v).margin(1e-3));
    }
}

TEST_CASE("rate mod: a STEP draws the tremolo, its edges at the slew limit", "[fx][rate_mod]")
{
    Rig t;
    t.source(0, steps({1.0f, 0.0f, 0.5f, 0.0f}));
    t.fx(0, EffectType::tremolo, 0);
    Rig a;
    a.source(0, steps({1.0f, 0.0f, 0.5f, 0.0f}));
    a.fx(0, EffectType::autopan, 0);
    // Whole blocks from the engine's start, so frame 0 is on no line: the
    // plateaus are found by their length.
    t.settle();
    a.settle();
    const Out o = t.render(48000); // two rounds of 4 x 6000 frames
    const auto plateau = [&](float v) {
        return std::count_if(o.left.begin(), o.left.end(), [v](float x) { return std::abs(x - v) < 1e-5f; });
    };
    CHECK(plateau(1.0f) == Catch::Approx(12000).margin(400));
    CHECK(plateau(0.5f) == Catch::Approx(12000).margin(400));
    CHECK(plateau(0.0f) == Catch::Approx(24000).margin(800));
    CHECK(largest_step(o.left) <= gain_step * 1.001f);
    CHECK(largest_step(o.left) > gain_step * 0.9f);

    const Out p = a.render(48000);
    std::size_t left = 0;
    std::size_t centre = 0;
    std::size_t right = 0;
    for (std::size_t i = 0; i < p.left.size(); ++i) {
        left += p.right[i] < 1e-4f ? 1u : 0u;
        centre += std::abs(p.left[i] - p.right[i]) < 1e-4f ? 1u : 0u;
        right += p.left[i] < 1e-4f ? 1u : 0u;
    }
    CHECK(static_cast<double>(left) == Catch::Approx(24000).margin(800));
    CHECK(static_cast<double>(centre) == Catch::Approx(12000).margin(400));
    CHECK(static_cast<double>(right) == Catch::Approx(12000).margin(400));
}

TEST_CASE("rate mod: the source is heard after its GATE", "[fx][rate_mod]")
{
    Rig r;
    ModulatorSettings m = macro(0.3f);
    put(m, GateSetting::on, 1.0f); // below 50%: 0, above: 1
    put(m, GateSetting::smooth_ms, 0.0f);
    r.source(2, m);
    r.fx(0, EffectType::tremolo, 2);
    r.settle();
    CHECK(r.render(block).left.back() == Catch::Approx(0.0f).margin(1e-5));
    put(m, MacroSetting::value, 0.7f);
    r.source(2, m);
    r.settle();
    CHECK(r.render(block).left.back() == Catch::Approx(1.0f).margin(1e-5));
}

TEST_CASE("rate mod: an empty or OFF source is no movement, an output of 0 is not", "[fx][rate_mod]")
{
    Rig r;
    r.fx(0, EffectType::tremolo, 7);
    r.fx(1, EffectType::autopan, 7);
    r.settle();
    const auto still = [&] {
        const Out o = r.render(1024);
        for (std::size_t i = 0; i < o.left.size(); ++i) {
            if (o.left[i] != 1.0f || o.right[i] != 1.0f) {
                return false;
            }
        }
        return true;
    };
    CHECK(still()); // no modulator at all: nothing runs

    r.source(0, macro(0.2f)); // another one runs, M8 is still empty
    r.settle();
    CHECK(still());

    ModulatorSettings m = macro(0.0f);
    r.source(7, m);
    r.settle();
    CHECK(r.render(block).left.back() == Catch::Approx(0.0f).margin(1e-5));
    CHECK(pan_of(r.engine, 1).position() == -1.0f);

    m.on = false;
    r.source(7, m);
    r.settle();
    CHECK(still());

    m.on = true;
    r.source(7, m);
    r.settle();
    CHECK(pan_of(r.engine, 1).position() == -1.0f);

    r.source(0, ModulatorSettings{}); // the bank goes back to empty
    r.source(7, ModulatorSettings{});
    r.settle();
    CHECK(still());
}

TEST_CASE("rate mod: depth 0 leaves the track as it is, bit for bit", "[fx][rate_mod]")
{
    Rig r;
    r.source(0, lfo(LfoShape::square, 20.0f));
    r.fx(0, EffectType::tremolo, 0, 0.0f);
    r.fx(1, EffectType::autopan, 0, 0.0f);
    const Out o = r.render(9600);
    CHECK(std::all_of(o.left.begin(), o.left.end(), [](float x) { return x == 1.0f; }));
    CHECK(std::all_of(o.right.begin(), o.right.end(), [](float x) { return x == 1.0f; }));
}

TEST_CASE("rate mod: switching the mode and the source doesn't click", "[fx][rate_mod]")
{
    for (const EffectType type : {EffectType::tremolo, EffectType::autopan}) {
        CAPTURE(static_cast<int>(type));
        Rig r;
        r.source(0, macro(0.0f));
        r.source(1, macro(1.0f));
        r.fx(0, type, 0);
        r.settle();
        Out all;
        const auto more = [&] {
            const Out o = r.render(1024);
            all.left.insert(all.left.end(), o.left.begin(), o.left.end());
            all.right.insert(all.right.end(), o.right.begin(), o.right.end());
        };
        more();
        REQUIRE(r.engine.set_track_fx_rate_source(0, 0, 1)); // 0 to 1
        more();
        REQUIRE(r.engine.set_track_fx_rate_source(0, 0, 9)); // an empty one
        more();
        REQUIRE(r.engine.set_track_fx_rate_source(0, 0, 0));
        more();
        for (const float mode : {0.0f, 2.0f, 1.0f, 2.0f}) { // SYNC, MOD, FREE, MOD
            REQUIRE(r.engine.set_track_fx_param(0, 0, T::rate_mode, mode));
            more();
        }
        // The autopan's gains move at most pi / 2 times its position (the
        // slope of the equal-power law), and a little more for the mono gain.
        const float most = type == EffectType::tremolo ? gain_step * 1.001f : pan_step * 1.7f;
        CHECK(largest_step(all.left) <= most);
        CHECK(largest_step(all.right) <= most);
        CHECK(largest_step(all.left) > gain_step * 0.5f); // it did move
    }
}

TEST_CASE("rate mod: renders alike at any block size of whole sub-blocks", "[fx][rate_mod]")
{
    const auto run = [](std::uint32_t size, EffectType type, bool modulated) {
        Rig r;
        r.source(0, lfo(LfoShape::triangle, 7.0f));
        r.source(1, steps({1.0f, 0.2f, 0.7f, 0.0f}));
        r.source(2, macro(1.0f));
        r.fx(0, type, 0, 0.8f);
        r.fx(1, type, 1, 0.5f);
        if (modulated) { // the chain runs sub-block by sub-block
            pun::engine::ModAssignment a;
            a.modulator = 2;
            a.target = pun::engine::track_fx_address(0, 2, 0);
            a.to = 0.5f;
            REQUIRE(r.engine.assign_modulation(a) == ModResult::ok);
        }
        r.settle();
        return r.render(19200, size);
    };
    const std::vector<std::pair<std::uint32_t, bool>> sizes{{32u, false}, {64u, false}, {512u, false}, {512u, true}};
    for (const EffectType type : {EffectType::tremolo, EffectType::autopan}) {
        const Out want = run(128, type, false);
        for (const auto& [size, modulated] : sizes) {
            CAPTURE(static_cast<int>(type), size, modulated);
            const Out got = run(size, type, modulated);
            float most = 0.0f;
            for (std::size_t i = 0; i < want.left.size(); ++i) {
                most = std::max({most, std::abs(got.left[i] - want.left[i]), std::abs(got.right[i] - want.right[i])});
            }
            CHECK(most < 1e-4f);
        }
    }
}

TEST_CASE("rate mod: SYNC and FREE don't hear the source", "[fx][rate_mod]")
{
    for (const EffectType type : {EffectType::tremolo, EffectType::autopan}) {
        for (const float mode : {0.0f, 1.0f}) {
            const auto run = [&](bool source) {
                Rig r;
                if (source) {
                    r.source(3, lfo(LfoShape::square, 9.0f));
                }
                r.fx(0, type, source ? 3u : 0u);
                REQUIRE(r.engine.set_track_fx_param(0, 0, T::rate_mode, mode));
                return r.render(9600);
            };
            const Out a = run(false);
            const Out b = run(true);
            CAPTURE(static_cast<int>(type), mode);
            CHECK(a.left == b.left);
            CHECK(a.right == b.right);
        }
    }
}

TEST_CASE("rate mod: following, switching and moving doesn't allocate or lock on the audio thread",
          "[fx][rate_mod][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Rig r(config);
        r.source(0, lfo(LfoShape::sine, 11.0f));
        r.source(1, steps({1.0f, 0.0f, 1.0f, 0.5f}));
        for (std::size_t s = 0; s < pun::engine::fx_slot_count; ++s) {
            r.fx(s, s % 2 == 0 ? EffectType::tremolo : EffectType::autopan, s % 3, 0.5f);
        }
        for (std::size_t round = 0; round < 60; ++round) {
            const std::size_t slot = round % pun::engine::fx_slot_count;
            (void)r.engine.set_track_fx_rate_source(0, slot, round % 4);
            (void)r.engine.set_track_fx_param(0, slot, T::rate_mode, static_cast<float>((round / 8 + 2) % 3));
            if (round % 5 == 0) {
                (void)r.engine.move_track_fx(0, round % 7, 1);
            }
            if (round % 11 == 0) {
                r.source(2, round % 2 == 0 ? macro(0.5f) : ModulatorSettings{});
            }
            const Out o = r.render(384, round % 2 == 0 ? 128 : 100);
            REQUIRE(std::all_of(o.left.begin(), o.left.end(), [](float x) { return std::isfinite(x); }));
        }
        CHECK(log.total() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
