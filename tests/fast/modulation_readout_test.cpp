// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Modulation: the readouts (issue #119, ADR 0135, 0147). The audio thread
// publishes, at the end of a block, every modulator's output and per
// assignment its target's base, its swing range and the target's effective
// value (0..1), through a triple buffer the UI reads once per frame; a
// control-side helper turns a 0..1 value of any address into its units.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/mod_readout.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <thread>
#include <vector>

using Catch::Approx;
using pun::engine::channel_address;
using pun::engine::ChannelParam;
using pun::engine::Command;
using pun::engine::CompParam;
using pun::engine::DistortionEffect;
using pun::engine::EffectType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::LfoSetting;
using pun::engine::LimitParam;
using pun::engine::MacroSetting;
using pun::engine::master_address;
using pun::engine::midi_fx_address;
using pun::engine::MidiFxType;
using pun::engine::mod_display_value;
using pun::engine::mod_target_spec;
using pun::engine::mod_to_unit;
using pun::engine::ModAddress;
using pun::engine::ModAssignment;
using pun::engine::ModAssignmentReadout;
using pun::engine::ModParamSpec;
using pun::engine::ModPolarity;
using pun::engine::ModReadout;
using pun::engine::ModReadoutBuffer;
using pun::engine::ModResult;
using pun::engine::ModType;
using pun::engine::ModulatorSettings;
using pun::engine::modulator_setting_address;
using pun::engine::PassThroughEffect;
using pun::engine::sound_address;
using pun::engine::SoundParam;
using pun::engine::track_comp_address;
using pun::engine::track_fx_address;
using pun::engine::track_fx_mix_param;

namespace {

constexpr double rate = 48000.0;

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

ModulatorSettings macro(float value, bool on = true)
{
    ModulatorSettings s = pun::engine::default_modulator_settings(ModType::macro);
    s.values[static_cast<std::size_t>(MacroSetting::value)] = value;
    s.values[static_cast<std::size_t>(MacroSetting::smoothing_ms)] = 0.0f;
    s.on = on;
    return s;
}

ModulatorSettings lfo(float hz, float phase_deg = 0.0f)
{
    ModulatorSettings s = pun::engine::default_modulator_settings(ModType::lfo);
    s.values[static_cast<std::size_t>(LfoSetting::rate_mode)] = static_cast<float>(pun::engine::LfoRateMode::free);
    s.values[static_cast<std::size_t>(LfoSetting::free_hz)] = hz;
    s.values[static_cast<std::size_t>(LfoSetting::phase_deg)] = phase_deg;
    return s;
}

ModAssignment assign(std::uint8_t m, ModAddress target, float depth, ModPolarity polarity = ModPolarity::uni,
                     bool sel = false)
{
    ModAssignment a;
    a.modulator = m;
    a.target = target;
    const pun::engine::ModRange range = pun::engine::mod_range_of(depth, polarity);
    a.from = range.from;
    a.to = range.to;
    a.follow_selected = sel;
    return a;
}

struct Block {
    std::vector<float> left;
    std::vector<float> right;
};

Block render(Engine& engine, std::uint32_t frames)
{
    Block b{std::vector<float>(frames, 0.0f), std::vector<float>(frames, 0.0f)};
    float* outputs[] = {b.left.data(), b.right.data()};
    engine.render(nullptr, 0, outputs, 2, frames);
    Event e{};
    while (engine.pop_event(e)) {
    }
    return b;
}

const ModAssignmentReadout* find(const ModReadout& r, std::uint8_t m, const ModAddress& target)
{
    for (const ModAssignmentReadout& e : r.list()) {
        if (e.modulator == m && e.target == target) {
            return &e;
        }
    }
    return nullptr;
}

float source_of(const ModReadout& r, const ModAssignmentReadout& e)
{
    const float out = r.modulators[e.modulator].output;
    return out;
}

// Every entry of `r` against the others: the contribution is FROM + v x
// (TO - FROM) (0 when its modulator does not sound), and the value is the base
// plus every contribution on the same resolved target, clamped.
bool consistent(const ModReadout& r)
{
    const auto list = r.list();
    for (const ModAssignmentReadout& e : list) {
        const float c = r.modulators[e.modulator].sounding ? e.from + source_of(r, e) * (e.to - e.from) : 0.0f;
        if (std::abs(c - e.contribution) > 1e-6f) {
            return false;
        }
        if (!e.active) {
            continue;
        }
        float sum = 0.0f;
        for (const ModAssignmentReadout& o : list) {
            if (o.active && o.resolved == e.resolved) {
                sum += o.contribution;
            }
        }
        const float expected = sum == 0.0f ? e.base : std::clamp(e.base + sum, 0.0f, 1.0f);
        if (std::abs(expected - e.value) > 1e-5f || e.lo > e.hi) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST_CASE("modulation readout: a 0..1 value in its units for every domain, with the slot's type",
          "[modulation][readout]")
{
    // The registry's own specs.
    CHECK(mod_display_value(channel_address(0, ChannelParam::level), 0, 1.0f) == 6.0f);
    CHECK(std::isinf(mod_display_value(channel_address(0, ChannelParam::level), 0, 0.0f)));
    CHECK(mod_display_value(channel_address(0, ChannelParam::level), 0, 60.0f / 66.0f) == Approx(0.0f).margin(1e-4));
    CHECK(mod_display_value(channel_address(0, ChannelParam::pan), 0, 0.5f) == Approx(0.0f).margin(1e-6));
    CHECK(mod_display_value(sound_address(0, SoundParam::cutoff), 0, 0.5f) ==
          Approx(std::sqrt(20.0 * 20000.0)).epsilon(1e-5));
    CHECK(mod_display_value(sound_address(0, SoundParam::attack), 0, 1.0f) == Approx(30.0f));
    CHECK(mod_display_value(sound_address(0, SoundParam::b_offset), 0, 0.0f) == -24.0f);
    CHECK(mod_display_value(track_comp_address(0, static_cast<std::size_t>(CompParam::ratio)), 0, 0.5f) ==
          Approx(std::sqrt(20.0)).epsilon(1e-5));
    CHECK(mod_display_value(track_comp_address(0, static_cast<std::size_t>(CompParam::threshold)), 0, 0.5f) ==
          Approx(-30.0f));
    // Issue #221: the returns' targets went; a slot REVERB's (ReverbParam's indices).
    const auto reverb = static_cast<std::uint8_t>(EffectType::reverb);
    CHECK(mod_display_value(track_fx_address(0, 4, pun::engine::ReverbEffect::size), reverb, 0.25f) == Approx(0.25f));
    CHECK(mod_display_value(track_fx_address(0, 4, pun::engine::ReverbEffect::decay), reverb, 1.0f) == Approx(20.0f));
    CHECK(std::isnan(mod_display_value(track_fx_address(0, 4, pun::engine::ReverbEffect::freeze), reverb, 0.5f)));
    CHECK(mod_display_value(master_address(pun::engine::master_limit_slot, static_cast<std::size_t>(LimitParam::ceiling)),
                            0, 0.0f) == -12.0f);
    CHECK(std::isnan(mod_display_value(
        master_address(pun::engine::master_limit_slot, static_cast<std::size_t>(LimitParam::lookahead)), 0, 0.5f)));
    CHECK(mod_display_value(master_address(pun::engine::master_level_slot, 0), 0, 1.0f) == 6.0f);

    // TRACK FX: the effect type in the slot; the Mix for any type; an empty slot or a choice has none.
    const auto distortion = static_cast<std::uint8_t>(EffectType::distortion);
    CHECK(mod_display_value(track_fx_address(0, 0, DistortionEffect::drive), distortion, 0.5f) == Approx(24.0f));
    CHECK(mod_display_value(track_fx_address(0, 2, DistortionEffect::output), distortion, 0.0f) == -24.0f);
    CHECK(std::isnan(mod_display_value(track_fx_address(0, 0, DistortionEffect::type), distortion, 0.5f)));
    CHECK(mod_display_value(track_fx_address(0, 1, track_fx_mix_param), distortion, 0.25f) == 0.25f);
    CHECK(std::isnan(mod_display_value(track_fx_address(0, 1, track_fx_mix_param), 0, 0.25f)));
    CHECK(mod_display_value(track_fx_address(0, 3, pun::engine::FilterEffect::cutoff),
                            static_cast<std::uint8_t>(EffectType::filter), 0.5f) ==
          Approx(std::sqrt(20.0 * 20000.0)).epsilon(1e-5));
    // MIDI FX.
    const auto arp = static_cast<std::uint8_t>(MidiFxType::arp);
    CHECK(mod_display_value(midi_fx_address(0, 0, pun::engine::ArpMidiEffect::gate), arp, 1.0f) == 1.0f);
    CHECK(mod_display_value(midi_fx_address(0, 0, pun::engine::ArpMidiEffect::gate), arp, 0.0f) ==
          pun::engine::ArpMidiEffect::min_gate);
    CHECK(mod_display_value(midi_fx_address(0, 0, pun::engine::ArpMidiEffect::division), arp, 0.8f) ==
          Approx(2.0f)); // issue #437: the Rate, 1 BAR (-2) .. 1/32 (3)
    CHECK(std::isnan(mod_display_value(midi_fx_address(0, 0, pun::engine::ArpMidiEffect::octaves), arp, 0.5f)));
    CHECK(std::isnan(mod_display_value(midi_fx_address(0, 0, pun::engine::ArpMidiEffect::gate), 0, 0.5f)));
    // Modulator settings: the target modulator's type.
    const auto lfo_kind = static_cast<std::uint8_t>(ModType::lfo);
    CHECK(mod_display_value(modulator_setting_address(2, static_cast<std::size_t>(LfoSetting::free_hz)), lfo_kind,
                            0.5f) == Approx(std::sqrt(0.01 * 40.0)).epsilon(1e-5));
    CHECK(std::isnan(
        mod_display_value(modulator_setting_address(2, static_cast<std::size_t>(LfoSetting::shape)), lfo_kind, 0.5f)));
    CHECK(mod_target_spec(modulator_setting_address(2, 0), static_cast<std::uint8_t>(ModType::macro)) != nullptr);
    CHECK(mod_target_spec(modulator_setting_address(2, 0), 0) == nullptr);

    // The Engine's control-side helper looks the type up itself.
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    REQUIRE(engine.set_track_fx(2, 1, EffectType::distortion));
    REQUIRE(engine.set_track_midi_fx(2, 0, MidiFxType::arp));
    REQUIRE(engine.set_modulator(3, lfo(1.0f)) == ModResult::ok);
    CHECK(engine.mod_target_kind(track_fx_address(2, 1, 0)) == distortion);
    CHECK(engine.mod_display_value(track_fx_address(2, 1, DistortionEffect::drive), 0.5f) == Approx(24.0f));
    CHECK(std::isnan(engine.mod_display_value(track_fx_address(2, 0, DistortionEffect::drive), 0.5f))); // empty
    CHECK(engine.mod_display_value(midi_fx_address(2, 0, pun::engine::ArpMidiEffect::gate), 1.0f) == 1.0f);
    CHECK(engine.mod_display_value(modulator_setting_address(3, static_cast<std::size_t>(LfoSetting::free_hz)), 1.0f) ==
          Approx(40.0f));
    CHECK(std::isnan(engine.mod_display_value(modulator_setting_address(4, 0), 1.0f))); // M5 has no type
    CHECK(engine.mod_display_value(channel_address(5, ChannelParam::level), 1.0f) == 6.0f);
    CHECK(std::isnan(engine.mod_display_value(channel_address(engine.track_count(), ChannelParam::level), 1.0f)));
}

TEST_CASE("modulation readout: an LFO's readout is the TRACK FX value rendered in the block's last sub-block",
          "[modulation][readout][engine]")
{
    // A test effect at gain 0 puts out its offset alone (a DC); a held note
    // keeps the chain awake. The LFO swings the offset; each block's last
    // sample is the readout's value, in units, through the channel.
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, 512);
    pun::test::publish_a440(engine);
    REQUIRE(engine.set_track_fx(0, 0, EffectType::pass_through));
    REQUIRE(engine.set_track_fx_param(0, 0, PassThroughEffect::gain, 0.0f));
    REQUIRE(engine.set_track_fx_param(0, 0, PassThroughEffect::offset, 0.1f));
    REQUIRE(engine.push_command(Command::make_note_on(69, 1.0f, 0, 0)));
    constexpr std::uint32_t frames = 256; // over 4 ms: every block publishes
    Block b;
    for (int i = 0; i < 8; ++i) {
        b = render(engine, frames);
    }
    const float g = b.left.back() / 0.1f; // the channel's gain on the left
    REQUIRE(g > 0.1f);

    const ModAddress target = track_fx_address(0, 0, PassThroughEffect::offset);
    REQUIRE(engine.set_modulator(0, lfo(3.0f)) == ModResult::ok);
    REQUIRE(engine.assign_modulation(assign(0, target, 0.3f, ModPolarity::bi)) == ModResult::ok);
    std::uint64_t serial = engine.mod_readout().serial;
    float lowest = 1.0f;
    float highest = 0.0f;
    for (int i = 0; i < 60; ++i) {
        b = render(engine, frames);
        const ModReadout& r = engine.mod_readout();
        REQUIRE(r.serial == serial + 1);
        serial = r.serial;
        REQUIRE(r.count == 1);
        const ModAssignmentReadout& e = r.assignments[0];
        REQUIRE(e.target == target);
        CHECK(e.resolved == target);
        CHECK(e.active);
        CHECK(e.kind == static_cast<std::uint8_t>(EffectType::pass_through));
        CHECK(e.base == Approx(0.55f)); // offset -1..+1
        CHECK(e.lo == Approx(0.25f));
        CHECK(e.hi == Approx(0.85f));
        CHECK(r.modulators[0].type == ModType::lfo);
        CHECK(r.modulators[0].sounding);
        CHECK(r.modulators[0].output == engine.modulator_output(0));
        CHECK(e.contribution == Approx(0.3f * (2.0f * r.modulators[0].output - 1.0f)));
        CHECK(e.value == Approx(std::clamp(e.base + e.contribution, 0.0f, 1.0f)).margin(1e-6));
        // What was rendered.
        const float units = mod_display_value(e.resolved, e.kind, e.value);
        CHECK(units == Approx(engine.mod_display_value(target, e.value)));
        CHECK(b.left.back() == Approx(g * units).margin(1e-5));
        lowest = std::min(lowest, e.value);
        highest = std::max(highest, e.value);
    }
    CHECK(highest - lowest > 0.4f); // it swung (3 Hz over 320 ms)
}

TEST_CASE("modulation readout: base, swing range and clipping by polarity and depth; sums, SEL, ignored targets",
          "[modulation][readout][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    pun::test::publish_a440(engine);
    REQUIRE(engine.set_track_level(0, -12.0f));
    REQUIRE(engine.set_track_fx(0, 0, EffectType::distortion));
    REQUIRE(engine.set_track_comp_param(3, CompParam::threshold, -30.0f));
    REQUIRE(engine.set_track_comp_param(5, CompParam::threshold, -45.0f));
    REQUIRE(engine.select_track(3));
    REQUIRE(engine.set_modulator(0, macro(0.5f)) == ModResult::ok);
    REQUIRE(engine.set_modulator(1, macro(0.25f)) == ModResult::ok);
    REQUIRE(engine.set_modulator(2, macro(1.0f, false)) == ModResult::ok); // switched off
    REQUIRE(engine.set_modulator(4, lfo(1.0f)) == ModResult::ok);
    const ModAddress level = channel_address(0, ChannelParam::level);
    const ModAddress pan = channel_address(0, ChannelParam::pan);
    const ModAddress cutoff = sound_address(0, SoundParam::cutoff);
    const ModAddress empty = track_fx_address(0, 3, 0);
    const ModAddress choice = track_fx_address(0, 0, DistortionEffect::type);
    const ModAddress sel = track_comp_address(0, static_cast<std::size_t>(CompParam::threshold));
    const ModAddress master = master_address(pun::engine::master_level_slot, 0);
    const ModAddress rate_setting = modulator_setting_address(4, static_cast<std::size_t>(LfoSetting::free_hz));
    REQUIRE(engine.assign_modulation(assign(0, level, 0.25f)) == ModResult::ok);
    REQUIRE(engine.assign_modulation(assign(0, pan, 0.6f, ModPolarity::bi)) == ModResult::ok);
    REQUIRE(engine.assign_modulation(assign(0, cutoff, -0.4f)) == ModResult::ok);
    REQUIRE(engine.assign_modulation(assign(1, level, 0.4f)) == ModResult::ok);
    REQUIRE(engine.assign_modulation(assign(0, empty, 0.5f)) == ModResult::ok);
    REQUIRE(engine.assign_modulation(assign(0, choice, 0.5f)) == ModResult::ok);
    REQUIRE(engine.assign_modulation(assign(0, sel, -0.3f, ModPolarity::bi, true)) == ModResult::ok);
    REQUIRE(engine.assign_modulation(assign(2, master, -0.5f)) == ModResult::ok);
    REQUIRE(engine.assign_modulation(assign(0, rate_setting, 0.1f)) == ModResult::ok);
    (void)render(engine, 256);
    (void)render(engine, 256);
    const ModReadout& r = engine.mod_readout();
    REQUIRE(r.count == 9);
    CHECK(r.serial >= 2);
    CHECK(r.selected == 3);
    CHECK(r.block_frames == 256);
    CHECK(r.sample_time == engine.sample_time());
    CHECK(consistent(r));
    // Bank order.
    CHECK(r.assignments[0].target == level);
    CHECK(r.assignments[8].target == rate_setting);

    // Level: -12 dB, UNI +0.25 at 0.5, plus M2 UNI +0.4 at 0.25.
    const ModAssignmentReadout* l0 = find(r, 0, level);
    const ModAssignmentReadout* l1 = find(r, 1, level);
    REQUIRE(l0 != nullptr);
    REQUIRE(l1 != nullptr);
    CHECK(l0->active);
    CHECK(l0->base == Approx(48.0f / 66.0f));
    CHECK(l0->lo == Approx(l0->base));
    CHECK(l0->hi == Approx(l0->base + 0.25f));
    CHECK_FALSE(l0->hi_clipped);
    CHECK(l0->contribution == Approx(0.125f));
    CHECK(l1->contribution == Approx(0.1f));
    CHECK(l1->hi == 1.0f);
    CHECK(l1->hi_clipped);
    CHECK(l0->value == Approx(48.0f / 66.0f + 0.225f));
    CHECK(l1->value == l0->value);
    CHECK(engine.mod_display_value(level, l0->value) == Approx(-12.0f + 0.225f * 66.0f).margin(1e-3));
    // Pan: BI 0.6 around the centre passes both ends; the macro at 0.5 adds 0.
    const ModAssignmentReadout* p = find(r, 0, pan);
    REQUIRE(p != nullptr);
    CHECK(p->base == 0.5f);
    CHECK(p->lo == 0.0f);
    CHECK(p->hi == 1.0f);
    CHECK(p->lo_clipped);
    CHECK(p->hi_clipped);
    CHECK(p->contribution == 0.0f);
    CHECK(p->value == 0.5f);
    // Cutoff: a negative depth pulls down from the base.
    const ModAssignmentReadout* c = find(r, 0, cutoff);
    REQUIRE(c != nullptr);
    CHECK(c->active);
    CHECK(c->hi == Approx(c->base));
    CHECK(c->lo == Approx(std::max(0.0f, c->base - 0.4f)));
    CHECK(c->value == Approx(c->base - 0.2f));
    // Ignored: an empty slot, a choice of the type in the slot.
    const ModAssignmentReadout* e = find(r, 0, empty);
    REQUIRE(e != nullptr);
    CHECK_FALSE(e->active);
    CHECK(e->kind == 0);
    CHECK(e->value == 0.0f);
    const ModAssignmentReadout* ch = find(r, 0, choice);
    REQUIRE(ch != nullptr);
    CHECK_FALSE(ch->active);
    CHECK(ch->kind == static_cast<std::uint8_t>(EffectType::distortion));
    // SEL: resolved to track 3, whose threshold (-30 dB) is the base.
    const ModAssignmentReadout* s = find(r, 0, sel);
    REQUIRE(s != nullptr);
    CHECK(s->follow_selected);
    CHECK(s->resolved == track_comp_address(3, static_cast<std::size_t>(CompParam::threshold)));
    CHECK(s->base == Approx(0.5f));
    CHECK(s->lo == Approx(0.2f));
    CHECK(s->hi == Approx(0.8f));
    CHECK(s->value == 0.5f);
    // A switched-off modulator: its range stays, it adds nothing.
    const ModAssignmentReadout* m = find(r, 2, master);
    REQUIRE(m != nullptr);
    CHECK_FALSE(r.modulators[2].sounding);
    CHECK_FALSE(r.modulators[2].on);
    CHECK(m->active);
    CHECK(m->base == Approx(60.0f / 66.0f)); // master at 0 dB of -60..+6 (ADR 0372)
    CHECK(m->lo == Approx(60.0f / 66.0f - 0.5f));
    CHECK(m->contribution == 0.0f);
    CHECK(m->value == Approx(60.0f / 66.0f));
    // A modulator's setting: the target's type, its own spec.
    const ModAssignmentReadout* rs = find(r, 0, rate_setting);
    REQUIRE(rs != nullptr);
    CHECK(rs->active);
    CHECK(rs->kind == static_cast<std::uint8_t>(ModType::lfo));
    CHECK(rs->base == Approx(mod_to_unit(*mod_target_spec(rate_setting, rs->kind), 1.0f)));
    CHECK(mod_display_value(rate_setting, rs->kind, rs->base) == Approx(1.0f));

    // Selection moves: the SEL entry follows from the next block.
    REQUIRE(engine.select_track(5));
    (void)render(engine, 256);
    const ModReadout& r2 = engine.mod_readout();
    CHECK(find(r2, 0, sel)->resolved.track == 5);
    CHECK(find(r2, 0, sel)->base == Approx(0.25f)); // track 6's -45 dB
    // Removed: gone from the list.
    REQUIRE(engine.remove_modulation(0, pan) == ModResult::ok);
    (void)render(engine, 256);
    CHECK(engine.mod_readout().count == 8);
    CHECK(find(engine.mod_readout(), 0, pan) == nullptr);
}

TEST_CASE("modulation readout: at 128 frames a snapshot comes every second block", "[modulation][readout][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    std::vector<std::uint64_t> serials;
    for (int i = 0; i < 8; ++i) {
        (void)render(engine, 128);
        serials.push_back(engine.mod_readout().serial);
    }
    CHECK(serials == std::vector<std::uint64_t>{1, 1, 2, 2, 3, 3, 4, 4});
    engine.prepare(rate, 512); // the first block after prepare publishes
    (void)render(engine, 64);
    CHECK(engine.mod_readout().serial == 5);
}

namespace {

// Issue #156: under load the other thread may not have run at all by the
// time this one is done. Waits until `progressed` holds (returns as soon as
// it does; false after 30 s).
template <typename F>
bool wait_until(F progressed)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!progressed()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::yield();
    }
    return true;
}

} // namespace

TEST_CASE("modulation readout: the triple buffer never hands the reader a torn snapshot", "[modulation][readout]")
{
    ModReadoutBuffer buffer;
    constexpr std::uint64_t writes = 200000;
    std::atomic<bool> done{false};
    std::atomic<std::uint64_t> seen{0}; // the reader's last serial
    bool reader_kept_up = true;
    std::thread writer([&] {
        for (std::uint64_t n = 1; n <= writes; ++n) {
            // Every 10000 writes, until the reader has read the latest:
            // it reads while the writes go on, not only the last one.
            if (n % 10000 == 1 && n > 1 && reader_kept_up) {
                reader_kept_up = wait_until([&] { return seen.load(std::memory_order_acquire) == n - 1; });
            }
            ModReadout& r = buffer.back();
            r.serial = n;
            r.sample_time = static_cast<std::int64_t>(n);
            r.count = static_cast<std::uint32_t>(n % 64);
            for (std::size_t i = 0; i < 64; ++i) {
                r.assignments[i].value = static_cast<float>(n);
                r.assignments[i].base = static_cast<float>(n);
            }
            for (auto& m : r.modulators) {
                m.output = static_cast<float>(n);
            }
            buffer.publish();
        }
        done.store(true, std::memory_order_release);
    });
    std::uint64_t last = 0;
    std::uint64_t fresh = 0;
    bool torn = false;
    bool backwards = false;
    while (!done.load(std::memory_order_acquire) || last < writes) {
        const ModReadout& r = buffer.read();
        if (r.serial == last) {
            continue;
        }
        backwards = backwards || r.serial < last;
        last = r.serial;
        ++fresh;
        seen.store(last, std::memory_order_release);
        const auto n = static_cast<float>(r.serial);
        torn = torn || r.sample_time != static_cast<std::int64_t>(r.serial) || r.count != r.serial % 64;
        for (std::size_t i = 0; i < 64; ++i) {
            torn = torn || r.assignments[i].value != n || r.assignments[i].base != n;
        }
        for (const auto& m : r.modulators) {
            torn = torn || m.output != n;
        }
    }
    writer.join();
    CHECK(reader_kept_up);
    CHECK_FALSE(torn);
    CHECK_FALSE(backwards);
    CHECK(last == writes);
    CHECK(fresh >= writes / 10000); // one at each of the 19 waits, and the last
}

TEST_CASE("modulation readout: snapshots stay consistent while the engine renders and the UI polls",
          "[modulation][readout][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    pun::test::publish_a440(engine);
    for (std::uint8_t m = 0; m < 8; ++m) {
        REQUIRE(engine.set_modulator(m, lfo(0.7f + static_cast<float>(m), 45.0f * m)) == ModResult::ok);
        for (std::size_t t = 0; t < 8; ++t) {
            const auto param = static_cast<ChannelParam>((m + t) % pun::engine::channel_param_count);
            REQUIRE(engine.assign_modulation(assign(m, channel_address(t, param), 0.15f + 0.05f * m,
                                                    m % 2 == 0 ? ModPolarity::bi : ModPolarity::uni)) ==
                    ModResult::ok);
        }
    }
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> snapshots{0};
    bool ok = true;
    bool backwards = false;
    std::thread ui([&] {
        std::uint64_t last = 0;
        while (!stop.load(std::memory_order_acquire)) {
            const ModReadout& r = engine.mod_readout();
            if (r.serial == last) {
                std::this_thread::yield();
                continue;
            }
            backwards = backwards || r.serial < last;
            last = r.serial;
            ok = ok && r.count == 64 && consistent(r);
            snapshots.fetch_add(1, std::memory_order_release);
        }
    });
    // Every 300 blocks, until the UI has read another snapshot (it polls
    // while the blocks render): under load it could otherwise start only
    // after the last block.
    bool ui_kept_up = true;
    std::uint64_t polled = 0;
    for (int i = 0; i < 3000; ++i) {
        if (i % 300 == 0 && i > 0 && ui_kept_up) {
            ui_kept_up = wait_until([&] { return snapshots.load(std::memory_order_acquire) > polled; });
            polled = snapshots.load(std::memory_order_acquire);
        }
        (void)render(engine, i % 3 == 0 ? 77u : 256u);
    }
    stop.store(true, std::memory_order_release);
    ui.join();
    CHECK(ui_kept_up);
    CHECK(ok);
    CHECK_FALSE(backwards);
    CHECK(snapshots.load() >= 9); // a new one at each of the 9 waits
}

TEST_CASE("modulation readout: publishing allocates nothing and takes no lock on the audio thread",
          "[modulation][readout][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        pun::test::publish_a440(engine);
        REQUIRE(engine.set_track_fx(0, 0, EffectType::distortion));
        REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::arp));
        REQUIRE(engine.set_modulator(0, lfo(2.0f)) == ModResult::ok);
        REQUIRE(engine.set_modulator(1, macro(0.4f)) == ModResult::ok);
        const ModAddress targets[] = {
            channel_address(0, ChannelParam::level),
            sound_address(0, SoundParam::cutoff),
            track_fx_address(0, 0, DistortionEffect::drive),
            track_fx_address(0, 0, track_fx_mix_param),
            track_fx_address(0, 2, 0),
            midi_fx_address(0, 0, pun::engine::ArpMidiEffect::gate),
            track_comp_address(1, static_cast<std::size_t>(CompParam::ratio)),
            master_address(pun::engine::master_comp_slot, static_cast<std::size_t>(CompParam::threshold)),
            master_address(pun::engine::master_comp_slot, static_cast<std::size_t>(CompParam::ratio)),
            master_address(pun::engine::master_comp_slot, static_cast<std::size_t>(CompParam::makeup)),
            master_address(pun::engine::master_limit_slot, static_cast<std::size_t>(LimitParam::ceiling)),
            master_address(pun::engine::master_level_slot, 0),
            modulator_setting_address(1, static_cast<std::size_t>(MacroSetting::value)),
        };
        std::uint64_t reads = 0;
        for (int round = 0; round < 26; ++round) {
            const ModAddress& target = targets[static_cast<std::size_t>(round) % std::size(targets)];
            if (round % 3 == 2) {
                (void)engine.remove_modulation(0, target, false);
            } else {
                REQUIRE(engine.assign_modulation(assign(static_cast<std::uint8_t>(round % 2 == 0 ? 0 : 2), target,
                                                        -0.3f, ModPolarity::bi, round % 4 == 1)) == ModResult::ok);
            }
            if (round == 5) {
                REQUIRE(engine.select_track(1));
            }
            REQUIRE(engine.push_command(round % 3 == 2 ? Command::make_note_off(69, 0, 0)
                                                       : Command::make_note_on(69, 1.0f, 0, 0)));
            for (int b = 0; b < 3; ++b) {
                (void)render(engine, round % 3 == 0 ? 512u : 77u);
                reads += engine.mod_readout().count > 0 ? 1u : 0u;
            }
        }
        CHECK(log.total() == 0);
        CHECK(reads > 0);
    }
}

TEST_CASE("modulation readout: a FROM / TO range's brackets are base + min .. base + max, clipped", "[modulation][readout][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    pun::test::publish_a440(engine);
    REQUIRE(engine.set_track_level(0, -12.0f)); // 48 / 66 of Level's 0..1
    REQUIRE(engine.set_modulator(0, macro(0.5f)) == ModResult::ok);
    REQUIRE(engine.set_modulator(1, macro(0.25f)) == ModResult::ok);
    const ModAddress level = channel_address(0, ChannelParam::level);
    const ModAddress pan = channel_address(0, ChannelParam::pan);
    const auto ranged = [](std::uint8_t m, const ModAddress& target, float from, float to) {
        ModAssignment a;
        a.modulator = m;
        a.target = target;
        a.from = from;
        a.to = to;
        return a;
    };
    REQUIRE(engine.assign_modulation(ranged(0, level, -0.1f, 0.2f)) == ModResult::ok);
    REQUIRE(engine.assign_modulation(ranged(1, level, 0.2f, -0.1f)) == ModResult::ok); // inverted: the same bracket
    REQUIRE(engine.assign_modulation(ranged(0, pan, -0.7f, 0.2f)) == ModResult::ok);
    (void)render(engine, 256);
    (void)render(engine, 256);
    const ModReadout& r = engine.mod_readout();
    REQUIRE(r.count == 3);
    CHECK(consistent(r));

    const float base = 48.0f / 66.0f;
    const ModAssignmentReadout* a = find(r, 0, level);
    const ModAssignmentReadout* b = find(r, 1, level);
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    CHECK(a->from == -0.1f);
    CHECK(a->to == 0.2f);
    CHECK(b->from == 0.2f);
    CHECK(b->to == -0.1f);
    for (const auto* e : {a, b}) {
        CHECK(e->base == Approx(base));
        CHECK(e->lo == Approx(base - 0.1f));
        CHECK(e->hi == Approx(base + 0.2f));
        CHECK_FALSE(e->lo_clipped);
        CHECK_FALSE(e->hi_clipped);
    }
    CHECK(a->contribution == Approx(-0.1f + 0.5f * 0.3f));  // at 0.5: +0.05
    CHECK(b->contribution == Approx(0.2f - 0.25f * 0.3f)); // at 0.25: +0.125
    CHECK(a->value == Approx(base + 0.175f));
    // Pan from the centre: -0.7 passes 0 (clipped), +0.2 doesn't.
    const ModAssignmentReadout* p = find(r, 0, pan);
    REQUIRE(p != nullptr);
    CHECK(p->base == 0.5f);
    CHECK(p->lo == 0.0f);
    CHECK(p->lo_clipped);
    CHECK(p->hi == Approx(0.7f));
    CHECK_FALSE(p->hi_clipped);
    CHECK(p->value == Approx(0.5f - 0.25f));
}
