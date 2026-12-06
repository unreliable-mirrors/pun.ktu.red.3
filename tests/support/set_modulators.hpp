// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// SETS (issue #139): a bank of modulators with every type, every setting
// away from its default, and assignments to every target domain (BI and
// UNI depths as ranges (ADR 0188), negative ones, SEL targets and a SEL
// note track), for the set round-trip tests of the engine and the file.
// Test code only.

#include <pun/engine/engine.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>

#include <cstddef>
#include <vector>

namespace pun::test {

// The settings of the rich bank, M1 first (the rest empty).
[[nodiscard]] inline std::vector<engine::ModulatorSettings> rich_modulators()
{
    using namespace pun::engine;
    const auto at = [](auto setting) { return static_cast<std::size_t>(setting); };
    std::vector<ModulatorSettings> out;

    ModulatorSettings lfo = default_modulator_settings(ModType::lfo); // M1: synced
    lfo.values[at(LfoSetting::shape)] = static_cast<float>(LfoShape::triangle);
    lfo.values[at(LfoSetting::division)] = 3.0f; // 1/4
    lfo.values[at(LfoSetting::feel)] = static_cast<float>(LfoFeel::triplet);
    lfo.values[at(LfoSetting::free_hz)] = 2.5f;
    lfo.values[at(LfoSetting::phase_deg)] = 90.0f;
    lfo.values[at(LfoSetting::note_track)] = 3.0f;
    out.push_back(lfo);

    ModulatorSettings env = default_modulator_settings(ModType::env); // M2: GRID, SEL track
    env.values[at(EnvSetting::attack_ms)] = 5.0f;
    env.values[at(EnvSetting::decay_ms)] = 120.0f;
    env.values[at(EnvSetting::sustain)] = 0.4f;
    env.values[at(EnvSetting::release_ms)] = 80.0f;
    env.values[at(EnvSetting::trigger)] = static_cast<float>(EnvTrigger::grid);
    env.values[at(EnvSetting::grid_division)] = static_cast<float>(EnvGrid::half);
    env.values[at(EnvSetting::velocity)] = 0.5f;
    env.values[at(EnvSetting::note_track)] = static_cast<float>(mod_note_track_selected);
    out.push_back(env);

    ModulatorSettings note = default_modulator_settings(ModType::note); // M3: velocity on track 1
    note.values[at(NoteSetting::low)] = 10.0f;
    note.values[at(NoteSetting::high)] = 120.0f;
    note.values[at(NoteSetting::glide_ms)] = 15.0f;
    note.values[at(NoteSetting::release)] = static_cast<float>(NoteRelease::fall);
    out.push_back(note);

    ModulatorSettings random = default_modulator_settings(ModType::random); // M4: GRID
    random.values[at(RandomSetting::division)] = 1.0f; // 1/8
    random.values[at(RandomSetting::seed)] = 1234.0f;
    random.values[at(RandomSetting::smoothing_ms)] = 10.0f;
    random.values[at(RandomSetting::note_track)] = 2.0f;
    out.push_back(random);

    ModulatorSettings step = default_modulator_settings(ModType::step); // M5: 8 steps of 1/8 dotted
    step.values[at(StepSetting::count)] = static_cast<float>(StepCount::eight);
    step.values[at(StepSetting::length)] = 1.0f;
    step.values[at(StepSetting::glide_ms)] = 5.0f;
    step.values[at(StepSetting::retrigger)] = static_cast<float>(StepRetrigger::scene);
    step.values[at(StepSetting::feel)] = static_cast<float>(LfoFeel::dotted); // issue #285
    for (std::size_t i = 0; i < step_max_count; ++i) {
        step.values[step_value_setting(i)] = static_cast<float>((i * 7) % 16) / 15.0f;
    }
    out.push_back(step);

    ModulatorSettings macro = default_modulator_settings(ModType::macro); // M6
    macro.values[at(MacroSetting::value)] = 0.3f;
    macro.values[at(MacroSetting::smoothing_ms)] = 50.0f;
    out.push_back(macro);

    ModulatorSettings free = default_modulator_settings(ModType::lfo); // M7: FREE, off
    free.on = false;
    free.values[at(LfoSetting::shape)] = static_cast<float>(LfoShape::square);
    free.values[at(LfoSetting::rate_mode)] = static_cast<float>(LfoRateMode::free);
    free.values[at(LfoSetting::free_hz)] = 3.0f;
    free.values[at(LfoSetting::retrigger)] = static_cast<float>(LfoRetrigger::note);
    out.push_back(free);

    ModulatorSettings sine = default_modulator_settings(ModType::lfo); // M8: FREE, running
    sine.values[at(LfoSetting::rate_mode)] = static_cast<float>(LfoRateMode::free);
    sine.values[at(LfoSetting::free_hz)] = 7.0f;
    out.push_back(sine);
    return out;
}

// The rich bank's assignments, in table order: every domain.
[[nodiscard]] inline std::vector<engine::ModAssignment> rich_assignments()
{
    using namespace pun::engine;
    const auto a = [](std::size_t m, ModAddress target, float depth, ModPolarity polarity, bool sel = false) {
        ModAssignment x;
        x.modulator = static_cast<std::uint8_t>(m);
        x.target = target;
        const ModRange r = mod_range_of(depth, polarity); // the bank before ADR 0188, as ranges
        x.from = r.from;
        x.to = r.to;
        x.follow_selected = sel;
        return x;
    };
    const auto bi = ModPolarity::bi;
    const auto uni = ModPolarity::uni;
    return {
        a(0, channel_address(0, ChannelParam::level), 0.2f, bi),
        a(7, channel_address(0, ChannelParam::pan), -0.5f, bi),
        a(0, channel_address(5, ChannelParam::level), 0.3f, uni, true), // SEL
        a(6, track_comp_address(3, static_cast<std::size_t>(CompParam::ratio)), 0.7f, uni), // a send B until #221
        a(1, sound_address(0, SoundParam::cutoff), -0.6f, uni),
        a(1, sound_address(2, SoundParam::b_offset), 0.1f, uni),
        a(2, track_fx_address(0, 1, 2), 0.3f, uni),
        a(7, track_fx_address(0, 1, track_fx_mix_param), 0.4f, bi),
        a(3, midi_fx_address(2, 0, 4), 0.25f, bi),
        a(3, track_comp_address(1, static_cast<std::size_t>(CompParam::threshold)), -0.3f, bi),
        // The returns until issue #221: the master COMP in their place.
        a(4, master_address(master_comp_slot, static_cast<std::size_t>(CompParam::threshold)), 0.5f, uni),
        a(4, master_address(master_comp_slot, static_cast<std::size_t>(CompParam::ratio)), 0.15f, bi),
        a(4, master_address(master_comp_slot, static_cast<std::size_t>(CompParam::attack)), -0.2f, uni),
        a(5, master_address(master_comp_slot, static_cast<std::size_t>(CompParam::release)), 0.2f, uni),
        a(5, master_address(master_comp_slot, static_cast<std::size_t>(CompParam::knee)), 0.4f, uni),
        a(5, master_address(master_limit_slot, static_cast<std::size_t>(LimitParam::ceiling)), -0.1f, uni),
        a(7, master_address(master_level_slot, 0), -0.05f, bi),
        a(5, modulator_setting_address(0, static_cast<std::size_t>(LfoSetting::phase_deg)), 0.2f, uni),
        a(7, sound_address(0, SoundParam::resonance), 1.0f, uni, true), // SEL
    };
}

// Sets the rich bank on `engine` through its modulation calls.
inline bool set_rich_modulators(engine::Engine& engine)
{
    bool ok = true;
    const auto mods = rich_modulators();
    for (std::size_t m = 0; m < mods.size(); ++m) {
        ok = engine.set_modulator(m, mods[m]) == engine::ModResult::ok && ok;
    }
    for (const auto& a : rich_assignments()) {
        ok = engine.assign_modulation(a) == engine::ModResult::ok && ok;
    }
    return ok;
}

} // namespace pun::test
