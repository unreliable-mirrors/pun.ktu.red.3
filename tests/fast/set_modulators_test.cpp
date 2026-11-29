// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SETS (issue #139, ADR 0166): the modulators in a set: every setting and
// assignment captured from the control thread's bank and restored through
// the side queue, clamped, rendered alike, and edits bumping the set
// revision while a modulator running doesn't.

#include "support/set_modulators.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

using pun::engine::ChannelParam;
using pun::engine::Command;
using pun::engine::EffectType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::LfoSetting;
using pun::engine::MacroSetting;
using pun::engine::MidiFxType;
using pun::engine::ModAddress;
using pun::engine::ModAssignment;
using pun::engine::ModResult;
using pun::engine::ModType;
using pun::engine::ModulatorSettings;
using pun::engine::SamplerZone;
using pun::engine::SetModulators;
using pun::engine::SetState;
using pun::engine::channel_address;
using pun::engine::default_modulator_settings;
using pun::engine::modulator_count;

namespace {

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

void settle(Engine& engine)
{
    while (engine.render_shape_next() || engine.analyze_key_next()) {
    }
}

// The bank as a set holds it.
SetModulators bank_of(const Engine& engine) { return engine.capture_set().modulators; }

void publish_zone(Engine& engine, std::size_t track, const SamplerZone& zone)
{
    auto s = std::make_unique<pun::engine::ProjectSnapshot>();
    s->zone = zone;
    engine.publish(track, std::move(s));
}

// Sounds on tracks 1 and 3, an effect and a MIDI effect for the TRACK FX
// and MIDI FX targets, and track 4 selected for the SEL ones.
void prepare(Engine& engine)
{
    engine.prepare(48000.0, 64);
    SamplerZone zone;
    zone.sample = pun::test::sine_sample(220.0, 48000.0, 1.0, 0.4);
    zone.root_key = 57;
    zone.amp = pun::test::instant_envelope();
    zone.amp.release_seconds = 0.05;
    zone.filter.type = pun::engine::FilterType::low_pass;
    zone.filter.cutoff_hz = 3000.0;
    publish_zone(engine, 0, zone);
    publish_zone(engine, 2, zone);
    settle(engine);
    REQUIRE(engine.select_track(3));
}

void add_effects(Engine& engine)
{
    REQUIRE(engine.set_track_fx(0, 1, EffectType::tremolo));
    REQUIRE(engine.set_track_midi_fx(2, 0, MidiFxType::offset));
    REQUIRE(engine.set_track_fx(0, 2, EffectType::delay)); // the sends until issue #221
    REQUIRE(engine.set_track_fx(3, 0, EffectType::reverb));
}

// Transport running, notes on tracks 1 and 3: 4 s of stereo output.
std::vector<float> play(Engine& engine)
{
    constexpr std::uint32_t block = 64;
    std::vector<float> out;
    std::vector<float> l(block), r(block);
    float* outputs[] = {l.data(), r.data()};
    const auto blocks = [&](int n) {
        for (int i = 0; i < n; ++i) {
            engine.render(outputs, 2, block);
            out.insert(out.end(), l.begin(), l.end());
            out.insert(out.end(), r.begin(), r.end());
        }
    };
    REQUIRE(engine.push_command(Command::make_transport(pun::engine::TransportAction::start)));
    for (int n = 0; n < 4; ++n) {
        REQUIRE(engine.push_command(Command::make_note_on(static_cast<std::uint8_t>(57 + n), 0.5f + 0.1f * static_cast<float>(n), 0, 0)));
        REQUIRE(engine.push_command(Command::make_note_on(60, 0.8f, 0, 2)));
        blocks(500);
        REQUIRE(engine.push_command(Command::make_note_off(static_cast<std::uint8_t>(57 + n), 0, 0)));
        REQUIRE(engine.push_command(Command::make_note_off(60, 0, 2)));
        blocks(250);
    }
    return out;
}

} // namespace

TEST_CASE("a set holds every modulator setting and assignment, and restores them", "[sets][modulation]")
{
    Engine original(manual_config());
    prepare(original);
    REQUIRE(pun::test::set_rich_modulators(original));
    const SetState s = original.capture_set();

    // Every slot as set, the empty ones empty, the assignments in order.
    const auto mods = pun::test::rich_modulators();
    for (std::size_t m = 0; m < modulator_count; ++m) {
        CHECK(s.modulators.slots[m] == (m < mods.size() ? mods[m] : ModulatorSettings{}));
    }
    CHECK(s.modulators.assignments == pun::test::rich_assignments());
    CHECK(s.modulators.slots[1].values[static_cast<std::size_t>(pun::engine::EnvSetting::note_track)] ==
          static_cast<float>(pun::engine::mod_note_track_selected)); // SEL stays SEL
    CHECK(s.modulators.slots[5].values[static_cast<std::size_t>(MacroSetting::value)] == 0.3f);

    // Into a fresh engine.
    Engine fresh(manual_config());
    prepare(fresh);
    REQUIRE(fresh.restore_set(s));
    CHECK(fresh.capture_set() == s);
    CHECK(bank_of(fresh) == s.modulators);

    // Into one with other modulators and assignments: the table ends up as
    // the set's, in its order.
    Engine busy(manual_config());
    prepare(busy);
    const auto assignments = pun::test::rich_assignments();
    for (std::size_t m = 0; m < modulator_count; ++m) {
        REQUIRE(busy.set_modulator(m, default_modulator_settings(ModType::random)) == ModResult::ok);
    }
    for (std::size_t i = 0; i < 3; ++i) { // the set's first three
        REQUIRE(busy.assign_modulation(assignments[i]) == ModResult::ok);
    }
    ModAssignment other = assignments[5];
    other.to = 0.9f; // the set's sixth, at another range, fourth
    REQUIRE(busy.assign_modulation(other) == ModResult::ok);
    REQUIRE(busy.assign_modulation(assignments[1]) == ModResult::ok); // already there
    ModAssignment extra;
    extra.modulator = 9;
    extra.target = channel_address(9, ChannelParam::pan);
    REQUIRE(busy.assign_modulation(extra) == ModResult::ok);
    REQUIRE(busy.restore_set(s));
    CHECK(bank_of(busy) == s.modulators);
    REQUIRE(busy.modulation().assignment_count() == assignments.size());
    for (std::size_t i = 0; i < assignments.size(); ++i) {
        CHECK(busy.modulation().assignments()[i] == assignments[i]);
    }

    // And back to an empty set: no modulators, no assignments.
    REQUIRE(busy.restore_set(SetState{}));
    CHECK(bank_of(busy) == SetModulators{});
    CHECK(busy.modulation().assignment_count() == 0);
    for (std::size_t m = 0; m < modulator_count; ++m) {
        CHECK(busy.modulation().modulator(m).type == ModType::none);
    }
}

TEST_CASE("an assignment the engine can't take is left out on restore, the rest kept", "[sets][modulation]")
{
    pun::engine::EngineConfig config = manual_config();
    config.tracks = 4;
    Engine engine(config);
    engine.prepare(48000.0, 64);
    SetState s;
    s.modulators.slots[0] = default_modulator_settings(ModType::macro);
    ModAssignment near;
    near.target = channel_address(3, ChannelParam::level);
    ModAssignment far = near;
    far.target = channel_address(9, ChannelParam::level); // track 10: not in this engine
    ModAssignment last = near;
    last.target = channel_address(1, ChannelParam::pan);
    s.modulators.assignments = {near, far, last};
    REQUIRE(engine.restore_set(s));
    REQUIRE(engine.modulation().assignment_count() == 2);
    CHECK(engine.modulation().assignments()[0] == near);
    CHECK(engine.modulation().assignments()[1] == last);
}

TEST_CASE("restoring a set clamps its modulators", "[sets][modulation]")
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    SetState s;
    auto& slots = s.modulators.slots;
    slots[0].type = static_cast<ModType>(42); // unknown: emptied
    slots[0].values[0] = 5.0f;
    slots[1] = default_modulator_settings(ModType::macro);
    slots[1].values[static_cast<std::size_t>(MacroSetting::value)] = 7.0f;       // 1
    slots[1].values[static_cast<std::size_t>(MacroSetting::smoothing_ms)] = nan; // default
    slots[1].values[9] = 3.0f;                                                   // unused: 0
    slots[2] = default_modulator_settings(ModType::lfo);
    slots[2].values[static_cast<std::size_t>(LfoSetting::shape)] = 2.6f;        // a whole choice: 3
    slots[2].values[static_cast<std::size_t>(LfoSetting::free_hz)] = 1000.0f;   // 40
    slots[2].values[static_cast<std::size_t>(LfoSetting::note_track)] = 300.0f; // 255: SEL
    slots[3].on = false; // empty: as any empty slot

    const auto a = [](std::size_t m, ModAddress target, float depth) {
        ModAssignment x;
        x.modulator = static_cast<std::uint8_t>(m);
        x.target = target;
        x.from = 0.0f;
        x.to = depth;
        return x;
    };
    const ModAddress level = channel_address(0, ChannelParam::level);
    ModAssignment no_range = a(1, channel_address(2, ChannelParam::pan), 0.0f); // 0 / 0: dropped (ADR 0188)
    ModAssignment nan_from = a(1, channel_address(2, ChannelParam::level), 0.5f);
    nan_from.from = nan;
    ModAssignment master = a(1, pun::engine::master_address(pun::engine::master_level_slot, 0), 0.2f);
    master.target.track = 9; // a global target's track: 0
    auto& list = s.modulators.assignments;
    list = {
        a(1, level, 3.0f),                                                    // TO 1
        a(16, level, 0.5f),                                                   // no modulator
        a(1, level, -0.5f),                                                   // twice: the first kept
        no_range,                                                             //
        nan_from,                                                             // NaN FROM
        a(1, channel_address(0, static_cast<ChannelParam>(9)), 0.5f),         // not a parameter
        a(1, pun::engine::master_address(pun::engine::master_limit_slot, 2), 0.5f), // Lookahead: not a target
        a(1, pun::engine::modulator_setting_address(1, 0), 0.5f),             // its own setting
        a(2, pun::engine::modulator_setting_address(1, 0), nan),              // NaN TO
        a(2, pun::engine::modulator_setting_address(1, 0), -2.0f),            // TO -1
        master,                                                               //
    };
    ModAssignment sel = a(1, level, 0.25f);
    sel.follow_selected = true; // another SEL flag: another assignment
    list.push_back(sel);
    for (std::size_t i = 0; i < 300; ++i) { // past 256: the rest dropped
        const auto param = i < 240 ? ChannelParam::pan : ChannelParam::level;
        list.push_back(a(i % 16, channel_address(1 + (i / 16) % 15, param), 0.1f));
    }

    pun::engine::clamp_set_state(s);
    CHECK(slots[0] == ModulatorSettings{});
    CHECK(slots[1].values[static_cast<std::size_t>(MacroSetting::value)] == 1.0f);
    CHECK(slots[1].values[static_cast<std::size_t>(MacroSetting::smoothing_ms)] ==
          pun::engine::macro_default_smoothing_ms);
    CHECK(slots[1].values[9] == 0.0f);
    CHECK(slots[2].values[static_cast<std::size_t>(LfoSetting::shape)] == 3.0f);
    CHECK(slots[2].values[static_cast<std::size_t>(LfoSetting::free_hz)] == pun::engine::lfo_max_hz);
    CHECK(slots[2].values[static_cast<std::size_t>(LfoSetting::note_track)] == 255.0f);
    CHECK(slots[3] == ModulatorSettings{});
    REQUIRE(list.size() == pun::engine::mod_assignment_capacity);
    CHECK(list[0].to == 1.0f);
    CHECK(list[1].modulator == 2);
    CHECK(list[1].to == -1.0f);
    CHECK(list[2].target.track == 0);
    CHECK(list[2].target.domain == pun::engine::ModDomain::master);
    CHECK(list[3].follow_selected);
    CHECK(list[4].target == channel_address(1, ChannelParam::pan));

    // The clamped set restores whole.
    Engine engine(manual_config());
    engine.prepare(48000.0, 64);
    REQUIRE(engine.restore_set(s));
    CHECK(engine.capture_set().modulators == s.modulators);
}

TEST_CASE("a restored set's modulators render as the original's do", "[sets][modulation]")
{
    // Every type runs here, deterministic from the transport's start: the
    // synced LFO, the GRID ENV and RANDOM and the STEP from the grid, NOTE
    // from the notes, the MACRO from its value, the FREE LFO from its phase
    // at 0 (both engines start it at their first block).
    Engine original(manual_config());
    prepare(original);
    add_effects(original);
    REQUIRE(pun::test::set_rich_modulators(original));

    Engine restored(manual_config());
    prepare(restored);
    REQUIRE(restored.restore_set(original.capture_set()));
    settle(restored);
    CHECK(restored.capture_set() == original.capture_set());

    const auto a = play(original);
    const auto b = play(restored);
    REQUIRE(a.size() == b.size());
    double peak = 0.0;
    for (const float v : a) {
        peak = std::max(peak, static_cast<double>(std::abs(v)));
    }
    CHECK(peak > 0.05); // it plays
    CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);

    // The modulators do something: without them it sounds otherwise.
    Engine plain(manual_config());
    prepare(plain);
    add_effects(plain);
    const auto c = play(plain);
    REQUIRE(c.size() == a.size());
    CHECK(std::memcmp(a.data(), c.data(), a.size() * sizeof(float)) != 0);
}

TEST_CASE("edits to the modulators bump the set revision; running and the same value again don't", "[sets][modulation]")
{
    Engine engine(manual_config());
    prepare(engine);
    auto rev = engine.set_revision();
    const auto bumped = [&] {
        const auto now = engine.set_revision();
        const bool changed = now != rev;
        rev = now;
        return changed;
    };
    const float nan = std::numeric_limits<float>::quiet_NaN();

    ModulatorSettings macro = default_modulator_settings(ModType::macro);
    REQUIRE(engine.set_modulator(0, macro) == ModResult::ok);
    CHECK(bumped());
    REQUIRE(engine.set_modulator(0, macro) == ModResult::ok);
    CHECK_FALSE(bumped());
    // The macro's value (a knob turn): a change bumps, the same value or one
    // that clamps to it doesn't.
    REQUIRE(engine.set_modulator_setting(0, static_cast<std::size_t>(MacroSetting::value), 0.5f) == ModResult::ok);
    CHECK(bumped());
    REQUIRE(engine.set_modulator_setting(0, static_cast<std::size_t>(MacroSetting::value), 0.5f) == ModResult::ok);
    CHECK_FALSE(bumped());
    REQUIRE(engine.set_modulator_setting(0, static_cast<std::size_t>(MacroSetting::value), 1.0f) == ModResult::ok);
    CHECK(bumped());
    REQUIRE(engine.set_modulator_setting(0, static_cast<std::size_t>(MacroSetting::value), 3.0f) == ModResult::ok);
    CHECK_FALSE(bumped());
    CHECK(engine.set_modulator_setting(0, 1, nan) == ModResult::invalid);
    CHECK(engine.set_modulator(16, macro) == ModResult::invalid);
    CHECK_FALSE(bumped());
    macro.on = false;
    REQUIRE(engine.set_modulator(0, macro) == ModResult::ok); // OFF
    CHECK(bumped());

    // Assignments: added, FROM or TO changed, removed, cleared.
    ModAssignment a;
    a.modulator = 0;
    a.target = channel_address(0, ChannelParam::level);
    REQUIRE(engine.assign_modulation(a) == ModResult::ok);
    CHECK(bumped());
    REQUIRE(engine.assign_modulation(a) == ModResult::ok);
    CHECK_FALSE(bumped());
    a.to = -0.4f;
    REQUIRE(engine.assign_modulation(a) == ModResult::ok);
    CHECK(bumped());
    a.from = 0.4f;
    REQUIRE(engine.assign_modulation(a) == ModResult::ok);
    CHECK(bumped());
    ModAssignment own = a;
    own.target = pun::engine::modulator_setting_address(0, 0);
    CHECK(engine.assign_modulation(own) == ModResult::invalid);
    CHECK_FALSE(bumped());
    REQUIRE(engine.remove_modulation(0, a.target) == ModResult::ok);
    CHECK(bumped());
    CHECK(engine.remove_modulation(0, a.target) == ModResult::not_found);
    CHECK_FALSE(bumped());
    REQUIRE(engine.assign_modulation(a) == ModResult::ok);
    CHECK(bumped());
    REQUIRE(engine.clear_modulator(0) == ModResult::ok);
    CHECK(bumped());
    REQUIRE(engine.clear_modulator(0) == ModResult::ok); // empty already
    CHECK_FALSE(bumped());

    // Running (phases, envelopes, glides, outputs) changes nothing.
    REQUIRE(pun::test::set_rich_modulators(engine));
    CHECK(bumped());
    add_effects(engine);
    (void)bumped();
    play(engine);
    CHECK_FALSE(bumped());

    // Restoring what the engine holds changes nothing; another set does.
    REQUIRE(engine.restore_set(engine.capture_set()));
    CHECK_FALSE(bumped());
    SetState other = engine.capture_set();
    other.modulators.slots[5].values[static_cast<std::size_t>(MacroSetting::value)] = 0.9f;
    REQUIRE(engine.restore_set(other));
    CHECK(bumped());
    other.modulators.assignments.pop_back();
    REQUIRE(engine.restore_set(other));
    CHECK(bumped());
    CHECK(engine.capture_set() == other);
}
