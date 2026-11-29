// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The modulation matrix core (issue #108, ADR 0064, 0135, 0136): the
// parameter registry (addresses, specs, 0..1 mapping), the bank (assign,
// change, remove, clear, refused when full), MACRO, and the first targets:
// a track's Level, Pan and sends, summed per 32-frame sub-block as
// clamp(base + sum of FROM + v x (TO - FROM), 0, 1) and smoothed by the
// channel (ADR 0188).
//
// The renders are offline: a DC sound on track 0 (0.5 on both sides), the
// returns as pass-through, no limiter, so MAIN reads the channel's gains.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/track_channel.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

using Catch::Approx;
using pun::engine::channel_address;
using pun::engine::channel_level_spec;
using pun::engine::channel_pan_spec;
using pun::engine::ChannelParam;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::level_gain;
using pun::engine::MacroSetting;
using pun::engine::ModAddress;
using pun::engine::ModAssignment;
using pun::engine::ModBank;
using pun::engine::ModCurve;
using pun::engine::ModDomain;
using pun::engine::mod_from_unit;
using pun::engine::ModOp;
using pun::engine::ModParamIndex;
using pun::engine::ModParamSpec;
using pun::engine::ModPolarity;
using pun::engine::ModRequest;
using pun::engine::ModResult;
using pun::engine::mod_to_unit;
using pun::engine::ModType;
using pun::engine::ModulatorSettings;
using pun::engine::pan_gains;
using pun::engine::ProjectSnapshot;
using pun::engine::SendTap;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;
constexpr std::uint32_t ramp = 960; // 20 ms (EngineConfig::channel_smoothing_ms)
constexpr std::size_t settle = ramp / block + 2;
constexpr float inf = std::numeric_limits<float>::infinity();

struct Stereo {
    std::vector<float> left;
    std::vector<float> right;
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

void render(Engine& engine, Stereo& out, std::size_t blocks, std::uint32_t frames = block)
{
    for (std::size_t b = 0; b < blocks; ++b) {
        const std::size_t at = out.left.size();
        out.left.resize(at + frames);
        out.right.resize(at + frames);
        float* outputs[] = {out.left.data() + at, out.right.data() + at};
        engine.render(nullptr, 0, outputs, 2, frames);
        Event e{};
        while (engine.pop_event(e)) {
        }
    }
}

// Renders until the channel's ramps have landed; the last frame.
struct Frame {
    float left;
    float right;
};
Frame settled(Engine& engine)
{
    Stereo out;
    render(engine, out, settle);
    return {out.left.back(), out.right.back()};
}

template <typename Setup>
std::unique_ptr<Engine> dc_engine(Setup setup)
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->set_return_delay_on(false);
    engine->set_return_reverb_on(false);
    engine->set_master_limit_on(false);
    setup(*engine);
    engine->prepare(rate, 512);
    engine->publish(0, dc_instrument(0.5f));
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f)));
    return engine;
}

std::unique_ptr<Engine> dc_engine()
{
    return dc_engine([](Engine&) {});
}

// A MACRO at `value` that jumps (no smoothing).
ModulatorSettings macro(float value, float smoothing_ms = 0.0f)
{
    ModulatorSettings s = pun::engine::default_modulator_settings(ModType::macro);
    s.values[static_cast<std::size_t>(MacroSetting::value)] = value;
    s.values[static_cast<std::size_t>(MacroSetting::smoothing_ms)] = smoothing_ms;
    return s;
}

ModAssignment assign(std::uint8_t m, ChannelParam p, float depth, ModPolarity polarity = ModPolarity::uni,
                     std::size_t track = 0)
{
    ModAssignment a;
    a.modulator = m;
    a.target = channel_address(track, p);
    const pun::engine::ModRange range = pun::engine::mod_range_of(depth, polarity);
    a.from = range.from;
    a.to = range.to;
    return a;
}

// The level a unit sum gives from a base in dB.
float level_at(float base_db, float sum)
{
    const float u = std::clamp(mod_to_unit(channel_level_spec, base_db) + sum, 0.0f, 1.0f);
    return level_gain(mod_from_unit(channel_level_spec, u));
}

} // namespace

TEST_CASE("modulation: the registry maps units to 0..1 and back, by curve", "[modulation]")
{
    // dB: linear in dB, the bottom (-60) and below are 0, and 0 is -inf.
    CHECK(mod_to_unit(channel_level_spec, -inf) == 0.0f);
    CHECK(mod_to_unit(channel_level_spec, -60.0f) == 0.0f);
    CHECK(mod_to_unit(channel_level_spec, 6.0f) == 1.0f);
    CHECK(mod_to_unit(channel_level_spec, 0.0f) == Approx(60.0 / 66.0));
    CHECK(std::isinf(mod_from_unit(channel_level_spec, 0.0f)));
    CHECK(mod_from_unit(channel_level_spec, 1.0f) == 6.0f);
    CHECK(mod_from_unit(channel_level_spec, 0.5f) == Approx(-27.0));
    // linear: pan, the centre is 0.5 and maps back exactly.
    CHECK(mod_to_unit(channel_pan_spec, 0.0f) == 0.5f);
    CHECK(mod_from_unit(channel_pan_spec, 0.5f) == 0.0f);
    CHECK(mod_from_unit(channel_pan_spec, 0.0f) == -1.0f);
    CHECK(mod_from_unit(channel_pan_spec, 2.0f) == 1.0f);
    // log: a frequency, the middle is the geometric mean.
    constexpr ModParamSpec hz{20.0f, 20000.0f, ModCurve::log};
    CHECK(mod_to_unit(hz, 20.0f) == 0.0f);
    CHECK(mod_to_unit(hz, 20000.0f) == 1.0f);
    CHECK(mod_from_unit(hz, 0.5f) == Approx(std::sqrt(20.0 * 20000.0)));
    CHECK(mod_to_unit(hz, mod_from_unit(hz, 0.3f)) == Approx(0.3));
    CHECK(mod_to_unit(hz, std::numeric_limits<float>::quiet_NaN()) == 0.0f);

    // Addresses: the channel of every track; the domains not built yet are
    // not modulatable.
    const ModParamIndex index(16);
    CHECK(index.valid(channel_address(0, ChannelParam::level)));
    CHECK(index.valid(channel_address(15, ChannelParam::send_b)));
    CHECK_FALSE(index.valid(channel_address(16, ChannelParam::level)));
    CHECK_FALSE(index.valid(ModAddress{ModDomain::channel, 0, 0, 4}));
    CHECK_FALSE(index.valid(ModAddress{ModDomain::channel, 0, 1, 0}));
    CHECK(index.valid(ModAddress{ModDomain::modulator, 0, 15, 19}));      // #117: every setting of every modulator
    CHECK_FALSE(index.valid(ModAddress{ModDomain::modulator, 0, 16, 0})); // no M17
    CHECK_FALSE(index.valid(ModAddress{ModDomain::modulator, 0, 0, 20}));
    CHECK_FALSE(index.valid(ModAddress{ModDomain::master, 0, 1, 2})); // LIMIT lookahead: the latency (#116)
    // The channel, the sound (#114), MIDI FX and TRACK FX (#115), the track
    // compressor, the returns and the master (#116: 16 x 6, 2 x 11, 3 x 6),
    // the modulators' settings (#117: 16 x 20). TRACK FX by 8 slots (ADR
    // 0245), MIDI FX by 4.
    CHECK(index.size() ==
          64 + 16 * 2 * pun::engine::sound_param_count + 16 * 4 * 9 + 16 * 8 * 9 + 16 * 6 + 2 * 11 + 3 * 6 + 16 * 20);
    std::vector<bool> seen(index.size(), false);
    for (std::size_t t = 0; t < 16; ++t) {
        for (std::size_t p = 0; p < pun::engine::channel_param_count; ++p) {
            const std::size_t i = index.index(channel_address(t, static_cast<ChannelParam>(p)));
            REQUIRE(i < index.size());
            CHECK_FALSE(seen[i]);
            seen[i] = true;
            CHECK(i == index.channel(t, static_cast<ChannelParam>(p)));
        }
    }
}

TEST_CASE("modulation: the bank assigns, changes, removes and clears; refused when full", "[modulation]")
{
    const ModParamIndex index(16);
    ModBank bank;
    ModRequest r;
    r.op = ModOp::assign;
    r.modulator = 2;
    r.assignment = assign(2, ChannelParam::level, 0.4f);
    CHECK(bank.apply(r, index) == ModResult::ok);
    CHECK(bank.assignment_count() == 1);
    r.assignment.from = 3.0f;
    r.assignment.to = -3.0f; // a change, clamped
    CHECK(bank.apply(r, index) == ModResult::ok);
    REQUIRE(bank.assignment_count() == 1);
    CHECK(bank.assignments()[0].from == 1.0f);
    CHECK(bank.assignments()[0].to == -1.0f); // TO below FROM: kept, inverted
    r.assignment.follow_selected = true; // SEL is another assignment
    CHECK(bank.apply(r, index) == ModResult::ok);
    CHECK(bank.assignment_count() == 2);
    r.assignment.to = std::numeric_limits<float>::quiet_NaN();
    CHECK(bank.apply(r, index) == ModResult::invalid);
    r.assignment.to = 0.5f;
    r.assignment.target = ModAddress{ModDomain::modulator, 0, 2, 0}; // its own settings (M3 is r.modulator)
    CHECK(bank.apply(r, index) == ModResult::invalid);
    r.modulator = 16;
    CHECK(bank.apply(r, index) == ModResult::invalid);

    ModRequest remove;
    remove.op = ModOp::remove;
    remove.modulator = 2;
    remove.assignment.target = channel_address(0, ChannelParam::level);
    CHECK(bank.apply(remove, index) == ModResult::ok);
    CHECK(bank.apply(remove, index) == ModResult::not_found);
    CHECK(bank.assignment_count() == 1);
    CHECK(bank.assignments()[0].follow_selected);

    // Full: 4 modulators x 64 targets = 256; the next one is refused, a
    // change still works, and a removal makes room again.
    ModRequest clear;
    clear.op = ModOp::clear;
    clear.modulator = 2;
    CHECK(bank.apply(clear, index) == ModResult::ok);
    CHECK(bank.assignment_count() == 0);
    for (std::uint8_t m = 0; m < 4; ++m) {
        for (std::size_t t = 0; t < 16; ++t) {
            for (std::size_t p = 0; p < 4; ++p) {
                ModRequest a;
                a.op = ModOp::assign;
                a.modulator = m;
                a.assignment = assign(m, static_cast<ChannelParam>(p), 0.1f, ModPolarity::uni, t);
                REQUIRE(bank.apply(a, index) == ModResult::ok);
            }
        }
    }
    CHECK(bank.assignment_count() == pun::engine::mod_assignment_capacity);
    ModRequest more;
    more.op = ModOp::assign;
    more.modulator = 4;
    more.assignment = assign(4, ChannelParam::pan, 0.1f);
    CHECK(bank.apply(more, index) == ModResult::full);
    ModRequest change;
    change.op = ModOp::assign;
    change.modulator = 1;
    change.assignment = assign(1, ChannelParam::pan, 0.9f, ModPolarity::uni, 7);
    CHECK(bank.apply(change, index) == ModResult::ok);
    CHECK(bank.assignments()[bank.find(1, channel_address(7, ChannelParam::pan), false)].to == 0.9f);
    clear.modulator = 3;
    CHECK(bank.apply(clear, index) == ModResult::ok);
    CHECK(bank.assignment_count() == 192);
    CHECK(bank.targets_of(3) == 0);
    CHECK(bank.apply(more, index) == ModResult::ok);
}

TEST_CASE("modulation: the engine refuses a full matrix at the call, with nothing sent", "[modulation][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    for (std::uint8_t m = 0; m < 4; ++m) {
        for (std::size_t t = 0; t < 16; ++t) {
            for (std::size_t p = 0; p < 4; ++p) {
                REQUIRE(engine.assign_modulation(assign(m, static_cast<ChannelParam>(p), 0.1f, ModPolarity::uni, t)) ==
                        ModResult::ok);
            }
            Stereo out;
            render(engine, out, 1); // keep the queue moving
        }
    }
    CHECK(engine.assign_modulation(assign(5, ChannelParam::level, 0.1f)) == ModResult::full);
    CHECK(engine.modulation().assignment_count() == 256);
    CHECK(engine.assign_modulation(assign(0, ChannelParam::level, 0.3f)) == ModResult::ok); // a change
    CHECK(engine.remove_modulation(0, channel_address(0, ChannelParam::level)) == ModResult::ok);
    CHECK(engine.remove_modulation(0, channel_address(0, ChannelParam::level)) == ModResult::not_found);
    CHECK(engine.assign_modulation(assign(5, ChannelParam::level, 0.1f)) == ModResult::ok);
    CHECK(engine.set_modulator(16, macro(0.5f)) == ModResult::invalid);
    CHECK(engine.set_modulator_setting(0, 0, std::numeric_limits<float>::quiet_NaN()) == ModResult::invalid);
}

TEST_CASE("modulation: a macro moves Level, Pan and a send", "[modulation][engine]")
{
    SECTION("Level: +0.5 of 0..1 from 0 dB clamps at +6 dB")
    {
        auto e = dc_engine();
        REQUIRE(e->set_modulator(0, macro(1.0f)) == ModResult::ok);
        REQUIRE(e->assign_modulation(assign(0, ChannelParam::level, 0.5f)) == ModResult::ok);
        const Frame f = settled(*e);
        CHECK(f.left == 0.5f * level_gain(6.0f));
        CHECK(f.right == 0.5f * level_gain(6.0f));
        // The macro to 0.25: 0 dB + a quarter of the depth.
        REQUIRE(e->set_modulator_setting(0, static_cast<std::size_t>(MacroSetting::value), 0.25f) == ModResult::ok);
        const Frame g = settled(*e);
        CHECK(g.left == Approx(0.5f * level_at(0.0f, 0.125f)).epsilon(1e-5));
        CHECK(e->modulator_output(0) == 0.25f);
    }
    SECTION("Pan: BI swings around the centre")
    {
        auto e = dc_engine();
        REQUIRE(e->set_modulator(0, macro(1.0f)) == ModResult::ok);
        REQUIRE(e->assign_modulation(assign(0, ChannelParam::pan, 0.5f, ModPolarity::bi)) == ModResult::ok);
        Frame f = settled(*e);
        CHECK(f.left == Approx(0.0f).margin(1e-6)); // hard right
        CHECK(f.right == Approx(0.5f * pan_gains(1.0f).right));
        REQUIRE(e->set_modulator_setting(0, 0, 0.0f) == ModResult::ok); // BI 0: -1 x 0.5: hard left
        f = settled(*e);
        CHECK(f.left == Approx(0.5f * pan_gains(-1.0f).left));
        CHECK(f.right == Approx(0.0f).margin(1e-6));
        REQUIRE(e->set_modulator_setting(0, 0, 0.5f) == ModResult::ok); // BI 0.5: no swing
        f = settled(*e);
        CHECK(f.left == 0.5f);
        CHECK(f.right == 0.5f);
    }
    SECTION("Send A: from off (PRE, the track's Level at -inf: MAIN is the return)")
    {
        auto e = dc_engine([](Engine& x) {
            REQUIRE(x.set_track_level(0, -inf));
            REQUIRE(x.set_track_send_tap(0, 0, SendTap::pre));
        });
        CHECK(settled(*e).left == 0.0f);
        REQUIRE(e->set_modulator(3, macro(1.0f)) == ModResult::ok);
        REQUIRE(e->assign_modulation(assign(3, ChannelParam::send_a, 60.0f / 66.0f)) == ModResult::ok);
        const Frame f = settled(*e);
        CHECK(f.left == Approx(0.5f).epsilon(1e-4)); // about 0 dB
        CHECK(f.right == Approx(0.5f).epsilon(1e-4));
        // Send B is not modulated: still off (a pass-through return would add it).
        CHECK(e->track_sends(0).amount_db[1] == -inf);
    }
    SECTION("only the assigned track moves")
    {
        auto e = dc_engine();
        REQUIRE(e->set_modulator(0, macro(1.0f)) == ModResult::ok);
        REQUIRE(e->assign_modulation(assign(0, ChannelParam::level, -1.0f, ModPolarity::uni, 1)) == ModResult::ok);
        CHECK(settled(*e).left == 0.5f);
    }
}

TEST_CASE("modulation: two modulators add, then clamp; BI, UNI and a negative depth", "[modulation][engine]")
{
    SECTION("a sum")
    {
        auto e = dc_engine([](Engine& x) { REQUIRE(x.set_track_level(0, -30.0f)); });
        REQUIRE(e->set_modulator(0, macro(1.0f)) == ModResult::ok);
        REQUIRE(e->set_modulator(1, macro(1.0f)) == ModResult::ok);
        REQUIRE(e->assign_modulation(assign(0, ChannelParam::level, 0.1f)) == ModResult::ok);
        REQUIRE(e->assign_modulation(assign(1, ChannelParam::level, 0.05f)) == ModResult::ok);
        CHECK(settled(*e).left == Approx(0.5f * level_at(-30.0f, 0.15f)).epsilon(1e-5));
    }
    SECTION("a clamp at the top and at the bottom")
    {
        auto e = dc_engine([](Engine& x) { REQUIRE(x.set_track_level(0, -30.0f)); });
        REQUIRE(e->set_modulator(0, macro(1.0f)) == ModResult::ok);
        REQUIRE(e->set_modulator(1, macro(1.0f)) == ModResult::ok);
        REQUIRE(e->assign_modulation(assign(0, ChannelParam::level, 0.6f)) == ModResult::ok);
        REQUIRE(e->assign_modulation(assign(1, ChannelParam::level, 0.6f)) == ModResult::ok);
        CHECK(settled(*e).left == 0.5f * level_gain(6.0f));
        REQUIRE(e->assign_modulation(assign(0, ChannelParam::level, -1.0f)) == ModResult::ok);
        REQUIRE(e->assign_modulation(assign(1, ChannelParam::level, -0.5f)) == ModResult::ok);
        CHECK(settled(*e).left == 0.0f); // 0: -inf
    }
    SECTION("BI and UNI hear the same macro differently")
    {
        auto e = dc_engine([](Engine& x) { REQUIRE(x.set_track_level(0, -30.0f)); });
        REQUIRE(e->set_modulator(0, macro(0.25f)) == ModResult::ok);
        REQUIRE(e->assign_modulation(assign(0, ChannelParam::level, 0.4f)) == ModResult::ok);
        CHECK(settled(*e).left == Approx(0.5f * level_at(-30.0f, 0.1f)).epsilon(1e-5)); // UNI: +0.25 x 0.4
        REQUIRE(e->assign_modulation(assign(0, ChannelParam::level, 0.4f, ModPolarity::bi)) == ModResult::ok);
        CHECK(settled(*e).left == Approx(0.5f * level_at(-30.0f, -0.2f)).epsilon(1e-5)); // BI: -0.5 x 0.4
        REQUIRE(e->modulation().assignment_count() == 1);
    }
    SECTION("a negative depth inverts")
    {
        auto e = dc_engine([](Engine& x) { REQUIRE(x.set_track_level(0, -30.0f)); });
        REQUIRE(e->set_modulator(0, macro(1.0f)) == ModResult::ok);
        REQUIRE(e->assign_modulation(assign(0, ChannelParam::level, -0.2f)) == ModResult::ok);
        CHECK(settled(*e).left == Approx(0.5f * level_at(-30.0f, -0.2f)).epsilon(1e-5));
        REQUIRE(e->assign_modulation(assign(0, ChannelParam::level, -0.2f, ModPolarity::bi)) == ModResult::ok);
        CHECK(settled(*e).left == Approx(0.5f * level_at(-30.0f, -0.2f)).epsilon(1e-5)); // BI 1: +1 x -0.2
    }
    SECTION("a modulator switched off adds nothing")
    {
        auto e = dc_engine([](Engine& x) { REQUIRE(x.set_track_level(0, -30.0f)); });
        ModulatorSettings s = macro(1.0f);
        s.on = false;
        REQUIRE(e->set_modulator(0, s) == ModResult::ok);
        REQUIRE(e->assign_modulation(assign(0, ChannelParam::level, 0.5f)) == ModResult::ok);
        CHECK(settled(*e).left == 0.5f * level_gain(-30.0f));
    }
}

TEST_CASE("modulation: a FROM / TO range adds FROM + v x (TO - FROM); inverted; 0 / 0 removes", "[modulation][engine]")
{
    using pun::engine::mod_contribution;
    using pun::engine::mod_range_of;
    using pun::engine::ModRange;
    // The formula (ADR 0188), and the old forms it takes over exactly.
    CHECK(mod_contribution(-0.2f, 0.6f, 0.0f) == -0.2f);
    CHECK(mod_contribution(-0.2f, 0.6f, 1.0f) == 0.6f);
    CHECK(mod_contribution(-0.2f, 0.6f, 0.25f) == Approx(0.0f).margin(1e-7));
    CHECK(mod_contribution(0.5f, 0.1f, 0.0f) == 0.5f); // inverted: v = 0 at FROM, the top
    CHECK(mod_contribution(0.5f, 0.1f, 1.0f) == Approx(0.1f));
    CHECK(mod_contribution(0.5f, 0.1f, 0.5f) == Approx(0.3f));
    CHECK(mod_range_of(0.4f, ModPolarity::bi) == ModRange{-0.4f, 0.4f});
    CHECK(mod_range_of(0.4f, ModPolarity::uni) == ModRange{0.0f, 0.4f});
    CHECK(mod_range_of(-0.6f, ModPolarity::uni) == ModRange{0.0f, -0.6f}); // a TO below 0
    CHECK(mod_range_of(-0.3f, ModPolarity::bi) == ModRange{0.3f, -0.3f});
    for (const float v : {0.0f, 0.1f, 0.25f, 0.37f, 0.5f, 0.9f, 1.0f}) {
        for (const float d : {0.2f, -0.5f, 0.05f, 1.0f}) {
            const ModRange bi = mod_range_of(d, ModPolarity::bi);
            const ModRange uni = mod_range_of(d, ModPolarity::uni);
            CHECK(mod_contribution(bi.from, bi.to, v) == d * (2.0f * v - 1.0f)); // as BI summed
            CHECK(mod_contribution(uni.from, uni.to, v) == d * v);              // as UNI summed
        }
    }

    const auto ranged = [](std::uint8_t m, float from, float to) {
        ModAssignment a;
        a.modulator = m;
        a.target = channel_address(0, ChannelParam::level);
        a.from = from;
        a.to = to;
        return a;
    };
    SECTION("a lopsided range follows the macro from FROM to TO")
    {
        auto e = dc_engine([](Engine& x) { REQUIRE(x.set_track_level(0, -30.0f)); });
        REQUIRE(e->set_modulator(0, macro(0.0f)) == ModResult::ok);
        REQUIRE(e->assign_modulation(ranged(0, -0.1f, 0.3f)) == ModResult::ok);
        CHECK(settled(*e).left == Approx(0.5f * level_at(-30.0f, -0.1f)).epsilon(1e-5));
        REQUIRE(e->set_modulator_setting(0, static_cast<std::size_t>(MacroSetting::value), 0.75f) == ModResult::ok);
        CHECK(settled(*e).left == Approx(0.5f * level_at(-30.0f, 0.2f)).epsilon(1e-5));
        REQUIRE(e->set_modulator_setting(0, static_cast<std::size_t>(MacroSetting::value), 1.0f) == ModResult::ok);
        CHECK(settled(*e).left == Approx(0.5f * level_at(-30.0f, 0.3f)).epsilon(1e-5));
    }
    SECTION("TO below FROM inverts")
    {
        auto e = dc_engine([](Engine& x) { REQUIRE(x.set_track_level(0, -30.0f)); });
        REQUIRE(e->set_modulator(0, macro(0.0f)) == ModResult::ok);
        REQUIRE(e->assign_modulation(ranged(0, 0.3f, -0.1f)) == ModResult::ok);
        CHECK(settled(*e).left == Approx(0.5f * level_at(-30.0f, 0.3f)).epsilon(1e-5));
        REQUIRE(e->set_modulator_setting(0, static_cast<std::size_t>(MacroSetting::value), 1.0f) == ModResult::ok);
        CHECK(settled(*e).left == Approx(0.5f * level_at(-30.0f, -0.1f)).epsilon(1e-5));
        REQUIRE(e->modulation().assignments()[0].from == 0.3f);
        CHECK(e->modulation().assignments()[0].to == -0.1f);
    }
    SECTION("ranges clamp to -1..1; the sum clamps as before")
    {
        auto e = dc_engine([](Engine& x) { REQUIRE(x.set_track_level(0, -30.0f)); });
        REQUIRE(e->set_modulator(0, macro(1.0f)) == ModResult::ok);
        REQUIRE(e->assign_modulation(ranged(0, -4.0f, 2.0f)) == ModResult::ok);
        CHECK(e->modulation().assignments()[0].from == -1.0f);
        CHECK(e->modulation().assignments()[0].to == 1.0f);
        CHECK(settled(*e).left == 0.5f * level_gain(6.0f));
        CHECK(e->assign_modulation(ranged(0, std::numeric_limits<float>::quiet_NaN(), 0.2f)) == ModResult::invalid);
    }
    SECTION("FROM = TO = 0 removes the assignment; nothing there: nothing to do")
    {
        auto e = dc_engine([](Engine& x) { REQUIRE(x.set_track_level(0, -30.0f)); });
        REQUIRE(e->set_modulator(0, macro(1.0f)) == ModResult::ok);
        REQUIRE(e->set_modulator(1, macro(1.0f)) == ModResult::ok);
        REQUIRE(e->assign_modulation(ranged(0, 0.0f, 0.2f)) == ModResult::ok);
        REQUIRE(e->assign_modulation(ranged(1, 0.0f, 0.1f)) == ModResult::ok);
        CHECK(settled(*e).left == Approx(0.5f * level_at(-30.0f, 0.3f)).epsilon(1e-5));
        CHECK(e->assign_modulation(ranged(0, 0.0f, 0.0f)) == ModResult::ok);
        REQUIRE(e->modulation().assignment_count() == 1);
        CHECK(e->modulation().assignments()[0].modulator == 1);
        CHECK(settled(*e).left == Approx(0.5f * level_at(-30.0f, 0.1f)).epsilon(1e-5));
        CHECK(e->assign_modulation(ranged(0, 0.0f, 0.0f)) == ModResult::ok); // not there
        CHECK(e->modulation().assignment_count() == 1);
        CHECK(e->assign_modulation(ranged(1, -0.0f, 0.0f)) == ModResult::ok);
        CHECK(e->modulation().assignment_count() == 0);
        CHECK(settled(*e).left == 0.5f * level_gain(-30.0f));
    }
}

TEST_CASE("modulation: remove and clear give the player's value back", "[modulation][engine]")
{
    auto e = dc_engine([](Engine& x) {
        REQUIRE(x.set_track_level(0, -12.0f));
        REQUIRE(x.set_track_pan(0, -0.5f));
    });
    const Frame base = settled(*e);
    REQUIRE(e->set_modulator(0, macro(1.0f)) == ModResult::ok);
    REQUIRE(e->set_modulator(1, macro(1.0f)) == ModResult::ok);
    REQUIRE(e->assign_modulation(assign(0, ChannelParam::level, 0.3f)) == ModResult::ok);
    REQUIRE(e->assign_modulation(assign(0, ChannelParam::pan, 0.5f)) == ModResult::ok);
    REQUIRE(e->assign_modulation(assign(1, ChannelParam::level, 0.1f)) == ModResult::ok);
    Frame f = settled(*e);
    CHECK(f.left != base.left);
    // M1's level gone: M2's alone, and M1's pan.
    REQUIRE(e->remove_modulation(0, channel_address(0, ChannelParam::level)) == ModResult::ok);
    f = settled(*e);
    CHECK(f.left == Approx(0.5f * level_at(-12.0f, 0.1f) * pan_gains(0.5f).left).epsilon(1e-5));
    CHECK(f.right == Approx(0.5f * level_at(-12.0f, 0.1f) * pan_gains(0.5f).right).epsilon(1e-5));
    // M1 cleared: its pan goes, M2 stays.
    REQUIRE(e->clear_modulator(0) == ModResult::ok);
    CHECK(e->modulation().modulator(0).type == ModType::none);
    CHECK(e->modulation().assignment_count() == 1);
    f = settled(*e);
    CHECK(f.left == Approx(0.5f * level_at(-12.0f, 0.1f) * pan_gains(-0.5f).left).epsilon(1e-5));
    REQUIRE(e->clear_modulator(1) == ModResult::ok);
    f = settled(*e);
    CHECK(f.left == base.left);
    CHECK(f.right == base.right);
}

TEST_CASE("modulation: a macro glides over its smoothing; the channel smooths each sub-block", "[modulation][engine]")
{
    auto e = dc_engine();
    REQUIRE(e->set_modulator(0, macro(0.0f, 20.0f)) == ModResult::ok); // 960 frames
    REQUIRE(e->assign_modulation(assign(0, ChannelParam::level, -1.0f)) == ModResult::ok);
    Stereo warm;
    render(*e, warm, 2);
    REQUIRE(e->set_modulator_setting(0, static_cast<std::size_t>(MacroSetting::value), 1.0f) == ModResult::ok);
    Stereo out;
    render(*e, out, 1);
    CHECK(e->modulator_output(0) == Approx(128.0 / 960.0).epsilon(1e-4));
    render(*e, out, 20);
    CHECK(e->modulator_output(0) == 1.0f);
    CHECK(out.left.back() == 0.0f); // 0 dB - 1: -inf
    // No step bigger than a smooth fade's.
    float step = 0.0f;
    for (std::size_t i = 1; i < out.left.size(); ++i) {
        step = std::max(step, std::fabs(out.left[i] - out.left[i - 1]));
    }
    CHECK(step < 0.5f / 400.0f);
    CHECK(out.left.front() > 0.49f);
}

TEST_CASE("modulation: rendering is identical without assignments, or with ones that add nothing",
          "[modulation][engine]")
{
    // The same mix: Level, Pan, a POST send and a PRE send, and a Level move
    // half way (its ramp runs across the sub-blocks).
    const auto setup = [](Engine& x) {
        REQUIRE(x.set_track_level(0, -7.0f));
        REQUIRE(x.set_track_pan(0, 0.3f));
        REQUIRE(x.set_track_send(0, 0, -3.0f));
        REQUIRE(x.set_track_send(0, 1, -9.0f));
        REQUIRE(x.set_track_send_tap(0, 1, SendTap::pre));
    };
    const auto run = [](Engine& x, Stereo& out) {
        render(x, out, 10, 500);
        REQUIRE(x.set_track_level(0, -1.0f));
        REQUIRE(x.set_track_send(0, 0, -20.0f));
        render(x, out, 10, 333);
    };
    auto plain = dc_engine(setup);
    auto idle = dc_engine(setup); // a macro, no assignments
    REQUIRE(idle->set_modulator(0, macro(0.7f)) == ModResult::ok);
    auto zero = dc_engine(setup); // assignments that add 0 (a UNI macro at 0; a BI one at 0.5; depth 0)
    REQUIRE(zero->set_modulator(0, macro(0.0f)) == ModResult::ok);
    REQUIRE(zero->set_modulator(1, macro(0.5f)) == ModResult::ok);
    REQUIRE(zero->set_modulator(2, macro(1.0f)) == ModResult::ok);
    REQUIRE(zero->assign_modulation(assign(0, ChannelParam::level, 0.8f)) == ModResult::ok);
    REQUIRE(zero->assign_modulation(assign(1, ChannelParam::pan, 0.8f, ModPolarity::bi)) == ModResult::ok);
    REQUIRE(zero->assign_modulation(assign(2, ChannelParam::send_a, 0.0f)) == ModResult::ok);
    REQUIRE(zero->assign_modulation(assign(0, ChannelParam::send_b, -0.3f)) == ModResult::ok);
    Stereo a;
    Stereo b;
    Stereo c;
    run(*plain, a);
    run(*idle, b);
    run(*zero, c);
    CHECK(a.left == b.left);
    CHECK(a.right == b.right);
    CHECK(a.left == c.left);
    CHECK(a.right == c.right);
    CHECK(a.left.back() != 0.0f);
}

TEST_CASE("modulation: a bank set before prepare() is the one that plays", "[modulation][engine]")
{
    auto e = dc_engine([](Engine& x) {
        REQUIRE(x.set_modulator(0, macro(1.0f)) == ModResult::ok);
        REQUIRE(x.assign_modulation(assign(0, ChannelParam::level, 1.0f)) == ModResult::ok);
    });
    CHECK(settled(*e).left == 0.5f * level_gain(6.0f));
    e->prepare(rate, 256); // again: the bank stays
    e->publish(0, dc_instrument(0.5f));
    REQUIRE(e->push_command(Command::make_note_on(60, 1.0f)));
    CHECK(settled(*e).left == 0.5f * level_gain(6.0f));
}

TEST_CASE("modulation: changing the bank while rendering does not allocate or lock",
          "[modulation][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.set_cue_output(2);
        engine.prepare(rate, 512);
        engine.publish(0, dc_instrument(0.5f));
        engine.publish(1, dc_instrument(0.25f));
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f)));
        REQUIRE(engine.set_track_cue(1, true));
        for (int round = 0; round < 40; ++round) {
            const auto m = static_cast<std::uint8_t>(round % 5);
            switch (round % 6) {
            case 0: REQUIRE(engine.set_modulator(m, macro(0.1f * static_cast<float>(round % 10), 5.0f)) == ModResult::ok); break;
            case 1:
                REQUIRE(engine.assign_modulation(assign(m, static_cast<ChannelParam>(round % 4), 0.3f,
                                                        round % 2 == 0 ? ModPolarity::bi : ModPolarity::uni,
                                                        static_cast<std::size_t>(round % 3))) == ModResult::ok);
                break;
            case 2: REQUIRE(engine.set_modulator_setting(m, 0, 0.9f) == ModResult::ok); break;
            case 3: {
                ModAssignment a = assign(m, ChannelParam::pan, 0.5f);
                a.follow_selected = true;
                REQUIRE(engine.assign_modulation(a) == ModResult::ok);
                (void)engine.select_track(static_cast<std::size_t>(round % 2));
                break;
            }
            case 4: (void)engine.remove_modulation(m, channel_address(0, ChannelParam::level)); break;
            default: REQUIRE(engine.clear_modulator(m) == ModResult::ok); break;
            }
            for (int b = 0; b < 3; ++b) {
                float* outputs[4]{};
                std::vector<float> buffers[4];
                for (std::uint32_t c = 0; c < 4; ++c) {
                    buffers[c].assign(512, 0.0f);
                    outputs[c] = buffers[c].data();
                }
                engine.render(nullptr, 0, outputs, round % 4 == 0 ? 2u : 4u, round % 3 == 0 ? 512u : 77u);
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
        }
        CHECK(log.total() == 0);
    }
}

TEST_CASE("modulation: FROM / TO ranges (lopsided, inverted, 0 / 0) while rendering do not allocate or lock",
          "[modulation][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        engine.publish(0, dc_instrument(0.5f));
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f)));
        REQUIRE(engine.set_modulator(0, macro(0.3f, 5.0f)) == ModResult::ok);
        REQUIRE(engine.set_modulator(1, macro(0.8f, 5.0f)) == ModResult::ok);
        for (int round = 0; round < 48; ++round) {
            const auto m = static_cast<std::uint8_t>(round % 2);
            ModAssignment a;
            a.modulator = m;
            a.target = channel_address(0, static_cast<ChannelParam>(round % 4));
            switch (round % 4) {
            case 0: a.from = -0.1f; a.to = 0.4f; break; // lopsided
            case 1: a.from = 0.5f; a.to = -0.3f; break; // inverted
            case 2: a.from = -0.2f; a.to = 0.2f; break; // symmetric
            default: a.from = 0.0f; a.to = 0.0f; break; // removes
            }
            REQUIRE(engine.assign_modulation(a) == ModResult::ok);
            for (int b = 0; b < 3; ++b) {
                float* outputs[2]{};
                std::vector<float> buffers[2];
                for (std::uint32_t c = 0; c < 2; ++c) {
                    buffers[c].assign(512, 0.0f);
                    outputs[c] = buffers[c].data();
                }
                engine.render(nullptr, 0, outputs, 2u, round % 3 == 0 ? 512u : 77u);
                (void)engine.mod_readout(); // the readouts' lo / hi from the ranges
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
        }
        CHECK(log.total() == 0);
    }
}
