// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The MODULATORS tab's editor (issues #121-#123), the plain part: each
// type's controls (LFO, ENV, NOTE, RANDOM, STEP, MACRO) and STEP's tap grid,
// their rows (ENV in 5 columns), their values and the settings they write,
// their readouts (NOTE's note names) and dimming, the learn names (knobs
// value actions, choices presses), the editor's layout at 1280 / 1920 for
// 220 / 400, the demo states; and with an engine: knobs, choices, a type
// change (defaults, ON and assignments kept), learned values and the free
// knob's reading.

#include <pun/engine/engine.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using Catch::Approx;
using pun::engine::LfoSetting;
using pun::engine::MacroSetting;
using pun::engine::ModType;
using pun::engine::ModulatorSettings;
using pun::engine::RandomSetting;
using pun::ui::BottomHeight;
using pun::ui::ModAction;
using pun::ui::ModCtl;
using pun::ui::Rect;

namespace {

bool overlaps(const Rect& a, const Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

bool inside(const Rect& inner, const Rect& outer)
{
    return inner.x >= outer.x && inner.y >= outer.y && inner.right() <= outer.right() && inner.bottom() <= outer.bottom();
}

template <typename E>
std::size_t at(E e)
{
    return static_cast<std::size_t>(e);
}

ModulatorSettings defaults(ModType type)
{
    return pun::engine::default_modulator_settings(type);
}

} // namespace

TEST_CASE("modulator editor: each type's controls", "[ui][modulators]")
{
    using pun::ui::mod_type_choices;
    using pun::ui::mod_type_knobs;
    CHECK(std::vector<ModCtl>(mod_type_choices(ModType::lfo).begin(), mod_type_choices(ModType::lfo).end()) ==
          std::vector<ModCtl>{ModCtl::lfo_shape, ModCtl::lfo_rate_mode, ModCtl::lfo_feel, ModCtl::lfo_retrigger});
    CHECK(std::vector<ModCtl>(mod_type_knobs(ModType::lfo).begin(), mod_type_knobs(ModType::lfo).end()) ==
          std::vector<ModCtl>{ModCtl::lfo_rate, ModCtl::lfo_phase, ModCtl::lfo_track});
    CHECK(mod_type_choices(ModType::random).size() == 1);
    CHECK(mod_type_knobs(ModType::random).size() == 4);
    CHECK(mod_type_choices(ModType::macro).size() == 3); // A Inv, Op, B Inv (issue #441)
    CHECK(mod_type_knobs(ModType::macro).size() == 4);   // Value, Smooth, A, B
    // ENV and NOTE (issue #122).
    CHECK(std::vector<ModCtl>(mod_type_choices(ModType::env).begin(), mod_type_choices(ModType::env).end()) ==
          std::vector<ModCtl>{ModCtl::env_mode, ModCtl::env_trigger, ModCtl::env_every});
    CHECK(std::vector<ModCtl>(mod_type_knobs(ModType::env).begin(), mod_type_knobs(ModType::env).end()) ==
          std::vector<ModCtl>{ModCtl::env_track, ModCtl::env_attack, ModCtl::env_decay, ModCtl::env_sustain,
                              ModCtl::env_release, ModCtl::env_velocity});
    CHECK(std::vector<ModCtl>(mod_type_choices(ModType::note).begin(), mod_type_choices(ModType::note).end()) ==
          std::vector<ModCtl>{ModCtl::note_source, ModCtl::note_release});
    CHECK(std::vector<ModCtl>(mod_type_knobs(ModType::note).begin(), mod_type_knobs(ModType::note).end()) ==
          std::vector<ModCtl>{ModCtl::note_low, ModCtl::note_high, ModCtl::note_glide, ModCtl::note_track});
    // ENV's rows: Mode, Trigger, Every and Track on top; A D S R and Velocity
    // below, in 5 columns. The others: choices on top, knobs below, 4.
    {
        const auto rows = pun::ui::mod_type_rows(ModType::env);
        CHECK(std::vector<ModCtl>(rows.top.begin(), rows.top.end()) ==
              std::vector<ModCtl>{ModCtl::env_mode, ModCtl::env_trigger, ModCtl::env_every, ModCtl::env_track});
        CHECK(std::vector<ModCtl>(rows.bottom.begin(), rows.bottom.end()) ==
              std::vector<ModCtl>{ModCtl::env_attack, ModCtl::env_decay, ModCtl::env_sustain, ModCtl::env_release,
                                  ModCtl::env_velocity});
        CHECK(pun::ui::mod_type_columns(ModType::env) == 5);
        CHECK(pun::ui::mod_type_columns(ModType::note) == 4);
        CHECK(pun::ui::mod_type_columns(ModType::lfo) == 4);
    }
    // STEP (issue #123): Count and Length on top, Glide and Retrig below, in
    // 2 columns (its grid beside them).
    {
        CHECK(std::vector<ModCtl>(mod_type_choices(ModType::step).begin(), mod_type_choices(ModType::step).end()) ==
              std::vector<ModCtl>{ModCtl::step_count, ModCtl::step_length, ModCtl::step_feel,
                                  ModCtl::step_retrigger});
        CHECK(std::vector<ModCtl>(mod_type_knobs(ModType::step).begin(), mod_type_knobs(ModType::step).end()) ==
              std::vector<ModCtl>{ModCtl::step_glide});
        const auto rows = pun::ui::mod_type_rows(ModType::step);
        CHECK(std::vector<ModCtl>(rows.top.begin(), rows.top.end()) ==
              std::vector<ModCtl>{ModCtl::step_count, ModCtl::step_length, ModCtl::step_feel});
        CHECK(std::vector<ModCtl>(rows.bottom.begin(), rows.bottom.end()) ==
              std::vector<ModCtl>{ModCtl::step_glide, ModCtl::step_retrigger});
        CHECK(pun::ui::mod_type_columns(ModType::step) == 3);
        CHECK(pun::ui::mod_ctl_label(ModCtl::step_retrigger) == "Retrig");
        CHECK(pun::ui::mod_ctl_choices(ModCtl::step_count).size() == 6); // 3 4 6 8 12 16 (ADR 0324)
        CHECK(pun::ui::mod_ctl_choices(ModCtl::step_length).size() == 5);
        // FEEL as the LFO's: its label and choices, after LENGTH (issue #285).
        CHECK(pun::ui::mod_ctl_label(ModCtl::step_feel) == "Feel");
        CHECK(pun::ui::mod_ctl_key(ModCtl::step_feel) == "step_feel");
        CHECK(pun::ui::mod_ctl_is_choice(ModCtl::step_feel));
        CHECK(pun::ui::mod_ctl_type(ModCtl::step_feel) == ModType::step);
        const auto feels = pun::ui::mod_ctl_choices(ModCtl::step_feel);
        CHECK(std::vector<std::string_view>(feels.begin(), feels.end()) ==
              std::vector<std::string_view>{"STRAIGHT", "TRIPLET", "DOTTED"});
        const auto lfo_feels = pun::ui::mod_ctl_choices(ModCtl::lfo_feel);
        CHECK(std::vector<std::string_view>(feels.begin(), feels.end()) ==
              std::vector<std::string_view>(lfo_feels.begin(), lfo_feels.end()));
    }
    CHECK(mod_type_choices(ModType::none).empty());
    CHECK(mod_type_knobs(ModType::none).empty());
    CHECK_FALSE(pun::ui::mod_type_has_controls(ModType::none));
    for (const auto t : {ModType::lfo, ModType::env, ModType::note, ModType::random, ModType::step, ModType::macro}) {
        INFO(static_cast<int>(t));
        CHECK(pun::ui::mod_type_has_controls(t));
        // Each its type's; the rows hold every control once, each row within
        // the type's columns.
        for (const auto c : mod_type_choices(t)) {
            CHECK(pun::ui::mod_ctl_type(c) == t);
            CHECK(pun::ui::mod_ctl_is_choice(c));
            CHECK_FALSE(pun::ui::mod_ctl_choices(c).empty());
        }
        for (const auto c : mod_type_knobs(t)) {
            CHECK(pun::ui::mod_ctl_type(c) == t);
            CHECK_FALSE(pun::ui::mod_ctl_is_choice(c));
        }
        const auto rows = pun::ui::mod_type_rows(t);
        const auto cols = static_cast<std::size_t>(pun::ui::mod_type_columns(t));
        CHECK(rows.top.size() <= cols);
        CHECK(rows.bottom.size() <= cols);
        CHECK(rows.top.size() + rows.bottom.size() == mod_type_choices(t).size() + mod_type_knobs(t).size());
        for (const auto c : rows.bottom) {
            // Choices only on top (their 62 px tiles), but STEP's Retrig.
            CHECK((!pun::ui::mod_ctl_is_choice(c) || c == ModCtl::step_retrigger));
        }
    }
    // Every control is in its type's list once; keys and labels are set.
    std::set<std::string> keys;
    for (std::size_t i = 0; i < pun::ui::mod_ctl_count; ++i) {
        const auto c = static_cast<ModCtl>(i);
        const auto t = pun::ui::mod_ctl_type(c);
        const bool gate = pun::ui::mod_ctl_is_gate(c); // issue #299: on the GATE's page, every type's
        CHECK(gate == (t == ModType::none));
        const auto ch = gate ? pun::ui::mod_gate_rows().top : mod_type_choices(t);
        const auto kn = gate ? pun::ui::mod_gate_rows().bottom : mod_type_knobs(t);
        const auto n = std::count(ch.begin(), ch.end(), c) + std::count(kn.begin(), kn.end(), c);
        CHECK(n == 1);
        CHECK_FALSE(pun::ui::mod_ctl_label(c).empty());
        CHECK(keys.insert(std::string(pun::ui::mod_ctl_key(c))).second);
    }
    CHECK(pun::ui::mod_editor_types.size() == 7);
    CHECK(pun::ui::mod_editor_types[0] == ModType::lfo);
    CHECK(pun::ui::mod_editor_types[5] == ModType::macro);
    CHECK(pun::ui::mod_editor_types[6] == ModType::scene); // issue #259: the seventh
    // SCENE (issue #259, ADR 0303): Default and Smooth, both knobs; one
    // column: nothing on top (PAGE's place), Smooth below; Default is the
    // grid's DEFAULT bar.
    {
        CHECK(mod_type_choices(ModType::scene).empty());
        CHECK(std::vector<ModCtl>(mod_type_knobs(ModType::scene).begin(), mod_type_knobs(ModType::scene).end()) ==
              std::vector<ModCtl>{ModCtl::scene_default, ModCtl::scene_smooth});
        const auto rows = pun::ui::mod_type_rows(ModType::scene);
        CHECK(rows.top.empty());
        CHECK(std::vector<ModCtl>(rows.bottom.begin(), rows.bottom.end()) == std::vector<ModCtl>{ModCtl::scene_smooth});
        CHECK(pun::ui::mod_type_columns(ModType::scene) == 1);
        CHECK(pun::ui::mod_type_has_controls(ModType::scene));
        CHECK(pun::ui::mod_ctl_type(ModCtl::scene_default) == ModType::scene);
        CHECK(pun::ui::mod_ctl_type(ModCtl::scene_smooth) == ModType::scene);
        CHECK(pun::ui::mod_ctl_type(ModCtl::step_retrigger) == ModType::step);
        CHECK(pun::ui::mod_ctl_label(ModCtl::scene_default) == "Default");
        CHECK(pun::ui::mod_ctl_label(ModCtl::scene_smooth) == "Smooth");
        CHECK(pun::ui::mod_type_name(ModType::scene) == "SCENE");
    }
}

TEST_CASE("modulator editor: values to settings and back, readouts, dimming", "[ui][modulators]")
{
    using namespace pun::ui;
    // LFO Rate: synced, the 9 divisions (1 BAR the default) with its feel.
    auto lfo = defaults(ModType::lfo);
    {
        const auto spec = mod_ctl_spec(ModCtl::lfo_rate, lfo);
        CHECK(spec.min == 0.0f);
        CHECK(spec.max == 8.0f);
        CHECK(spec.def == 5.0f);
        CHECK(spec.decimals == 0);
        CHECK(mod_ctl_setting(ModCtl::lfo_rate, lfo) == at(LfoSetting::division));
        CHECK(mod_ctl_value(ModCtl::lfo_rate, lfo) == 5.0f);
        CHECK(mod_ctl_text(ModCtl::lfo_rate, lfo, 5.0f) == "1 BAR");
        CHECK(mod_ctl_setting_value(ModCtl::lfo_rate, lfo, 2.4f) == 2.0f);
        CHECK(mod_ctl_setting_value(ModCtl::lfo_rate, lfo, 11.0f) == 8.0f);
        auto t = lfo;
        t.values[at(LfoSetting::feel)] = 1.0f; // triplet
        CHECK(mod_ctl_text(ModCtl::lfo_rate, t, 2.0f) == "1/8T");
    }
    // FREE: 0..1 of the engine's log scale (0.01..40 Hz); 1 Hz the default.
    auto free = lfo;
    free.values[at(LfoSetting::rate_mode)] = 1.0f;
    free.values[at(LfoSetting::free_hz)] = 1.0f;
    {
        const auto spec = mod_ctl_spec(ModCtl::lfo_rate, free);
        CHECK(spec.max == 1.0f);
        CHECK(mod_ctl_setting(ModCtl::lfo_rate, free) == at(LfoSetting::free_hz));
        const float u = mod_ctl_value(ModCtl::lfo_rate, free);
        CHECK(u > 0.0f);
        CHECK(u < 1.0f);
        CHECK(spec.def == Approx(u));
        CHECK(mod_ctl_setting_value(ModCtl::lfo_rate, free, u) == Approx(1.0f).epsilon(1e-4));
        CHECK(mod_ctl_setting_value(ModCtl::lfo_rate, free, 0.0f) == Approx(0.01f));
        CHECK(mod_ctl_setting_value(ModCtl::lfo_rate, free, 1.0f) == Approx(40.0f));
        CHECK(mod_ctl_text(ModCtl::lfo_rate, free, u) == "1.00 HZ");
        CHECK(mod_ctl_text(ModCtl::lfo_rate, free, 1.0f) == "40.0 HZ");
    }
    // Phase in degrees; Track T01..T16, then SEL.
    CHECK(mod_ctl_spec(ModCtl::lfo_phase, lfo).max == 360.0f);
    CHECK(mod_ctl_text(ModCtl::lfo_phase, lfo, 90.0f) == "90 DEG");
    CHECK(mod_ctl_spec(ModCtl::lfo_track, lfo).max == 16.0f);
    CHECK(mod_ctl_text(ModCtl::lfo_track, lfo, 1.0f) == "T02");
    CHECK(mod_ctl_text(ModCtl::lfo_track, lfo, 16.0f) == "SEL");
    CHECK(mod_ctl_setting_value(ModCtl::lfo_track, lfo, 16.0f) == 255.0f);
    CHECK(mod_ctl_setting_value(ModCtl::lfo_track, lfo, 2.4f) == 2.0f);
    {
        auto t = lfo;
        t.values[at(LfoSetting::note_track)] = 255.0f;
        CHECK(mod_ctl_value(ModCtl::lfo_track, t) == 16.0f);
    }
    // Choices.
    CHECK(mod_ctl_index(ModCtl::lfo_shape, lfo) == 0);
    CHECK(mod_ctl_choices(ModCtl::lfo_shape)[4] == "S&H");
    CHECK(mod_ctl_choices(ModCtl::lfo_retrigger).size() == 3);
    CHECK(mod_ctl_index(ModCtl::lfo_rate_mode, free) == 1);
    // Dimmed where not heard: Feel in FREE, Track unless NOTE retriggers.
    CHECK_FALSE(mod_ctl_dim(ModCtl::lfo_feel, lfo));
    CHECK(mod_ctl_dim(ModCtl::lfo_feel, free));
    CHECK(mod_ctl_dim(ModCtl::lfo_track, lfo));
    {
        auto t = lfo;
        t.values[at(LfoSetting::retrigger)] = 1.0f; // NOTE
        CHECK_FALSE(mod_ctl_dim(ModCtl::lfo_track, t));
    }

    // RANDOM: GRID by default (Track dimmed), every 1/4, seed 0, no smoothing.
    auto rnd = defaults(ModType::random);
    CHECK(mod_ctl_index(ModCtl::random_trigger, rnd) == 1);
    CHECK(mod_ctl_dim(ModCtl::random_track, rnd));
    CHECK_FALSE(mod_ctl_dim(ModCtl::random_division, rnd));
    CHECK(mod_ctl_text(ModCtl::random_division, rnd, mod_ctl_value(ModCtl::random_division, rnd)) == "1/4");
    CHECK(mod_ctl_spec(ModCtl::random_division, rnd).max == 4.0f);
    CHECK(mod_ctl_spec(ModCtl::random_seed, rnd).max == 9999.0f);
    CHECK(mod_ctl_setting_value(ModCtl::random_seed, rnd, 41.6f) == 42.0f);
    CHECK(mod_ctl_text(ModCtl::random_seed, rnd, 42.0f) == "42");
    CHECK(mod_ctl_value(ModCtl::random_smoothing, rnd) == 0.0f);
    CHECK(mod_ctl_setting_value(ModCtl::random_smoothing, rnd, 0.0f) == 0.0f); // the bottom is 0 ms
    CHECK(mod_ctl_setting_value(ModCtl::random_smoothing, rnd, 1.0f) == Approx(5000.0f));
    CHECK(mod_ctl_text(ModCtl::random_smoothing, rnd, 1.0f) == "5.0 S");
    {
        auto t = rnd;
        t.values[at(RandomSetting::smoothing_ms)] = 30.0f;
        const float u = mod_ctl_value(ModCtl::random_smoothing, t);
        CHECK(mod_ctl_setting_value(ModCtl::random_smoothing, t, u) == Approx(30.0f).epsilon(1e-3));
        CHECK(mod_ctl_text(ModCtl::random_smoothing, t, u) == "30 MS");
        t.values[at(RandomSetting::trigger)] = 0.0f; // NOTE
        CHECK(mod_ctl_dim(ModCtl::random_division, t));
        CHECK_FALSE(mod_ctl_dim(ModCtl::random_track, t));
    }

    // MACRO: its value in %, smoothing on the log scale (20 ms default).
    auto mac = defaults(ModType::macro);
    mac.values[at(MacroSetting::value)] = 0.62f;
    CHECK(mod_ctl_value(ModCtl::macro_value, mac) == Approx(62.0f));
    CHECK(mod_ctl_text(ModCtl::macro_value, mac, 62.0f) == "62%");
    CHECK(mod_ctl_setting_value(ModCtl::macro_value, mac, 25.0f) == Approx(0.25f));
    CHECK(mod_ctl_setting_value(ModCtl::macro_value, mac, 140.0f) == 1.0f);
    const float su = mod_ctl_value(ModCtl::macro_smoothing, mac);
    CHECK(mod_ctl_spec(ModCtl::macro_smoothing, mac).def == Approx(su));
    CHECK(mod_ctl_text(ModCtl::macro_smoothing, mac, su) == "20 MS");
    CHECK(mod_ctl_setting_value(ModCtl::macro_smoothing, mac, 1.0f) == Approx(10000.0f));

    // Every knob's value maps back to its own setting (within the rounding).
    for (const auto t : {ModType::lfo, ModType::random, ModType::macro, ModType::env, ModType::note}) {
        const auto s = defaults(t);
        for (const auto c : mod_type_knobs(t)) {
            const float v = mod_ctl_value(c, s);
            CHECK(mod_ctl_setting_value(c, s, v) == Approx(s.values[mod_ctl_setting(c, s)]).margin(1e-3));
            const auto spec = mod_ctl_spec(c, s);
            CHECK(v >= spec.min);
            CHECK(v <= spec.max);
        }
    }
}

TEST_CASE("modulator editor: ENV and NOTE values, readouts, note names and dimming", "[ui][modulators]")
{
    using namespace pun::ui;
    using pun::engine::EnvSetting;
    using pun::engine::NoteSetting;

    // ENV: ADSR on NOTE T01 by default, every 1/4 (dimmed on NOTE).
    auto env = defaults(ModType::env);
    CHECK(mod_ctl_index(ModCtl::env_mode, env) == 0);
    CHECK(mod_ctl_choices(ModCtl::env_mode)[1] == "AD");
    CHECK(mod_ctl_index(ModCtl::env_trigger, env) == 0);
    CHECK(mod_ctl_choices(ModCtl::env_every).size() == 3);
    CHECK(mod_ctl_choices(ModCtl::env_every)[2] == "1 BAR");
    CHECK(mod_ctl_setting(ModCtl::env_every, env) == at(EnvSetting::grid_division));
    CHECK(mod_ctl_dim(ModCtl::env_every, env));
    CHECK_FALSE(mod_ctl_dim(ModCtl::env_track, env));
    CHECK_FALSE(mod_ctl_dim(ModCtl::env_velocity, env));
    CHECK_FALSE(mod_ctl_dim(ModCtl::env_sustain, env));
    CHECK_FALSE(mod_ctl_dim(ModCtl::env_release, env));
    CHECK(mod_ctl_text(ModCtl::env_track, env, mod_ctl_value(ModCtl::env_track, env)) == "T01");
    CHECK(mod_ctl_setting_value(ModCtl::env_track, env, 16.0f) == 255.0f); // SEL (0146)
    // Times: 0..1 of the engine's log scale (1 ms .. 30 s), the bottom 0 ms.
    for (const auto& [ctl, ms, text] : std::vector<std::tuple<ModCtl, float, std::string>>{
             {ModCtl::env_attack, 10.0f, "10 MS"}, {ModCtl::env_decay, 300.0f, "300 MS"}, {ModCtl::env_release, 300.0f, "300 MS"}}) {
        INFO(text);
        const float u = mod_ctl_value(ctl, env);
        CHECK(u > 0.0f);
        CHECK(u < 1.0f);
        CHECK(mod_ctl_spec(ctl, env).max == 1.0f);
        CHECK(mod_ctl_spec(ctl, env).def == Approx(u));
        CHECK(mod_ctl_setting_value(ctl, env, u) == Approx(ms).epsilon(1e-3));
        CHECK(mod_ctl_text(ctl, env, u) == text);
        CHECK(mod_ctl_setting_value(ctl, env, 0.0f) == 0.0f);
        CHECK(mod_ctl_setting_value(ctl, env, 1.0f) == Approx(30000.0f));
        CHECK(mod_ctl_text(ctl, env, 1.0f) == "30.0 S");
        // The same scale as a modulation of the setting (0145).
        const auto* spec = pun::engine::modulator_setting_mod_spec(ModType::env, mod_ctl_setting(ctl, env));
        REQUIRE(spec != nullptr);
        CHECK(pun::engine::mod_to_unit(*spec, ms) == Approx(u));
    }
    CHECK(mod_ctl_value(ModCtl::env_sustain, env) == Approx(50.0f));
    CHECK(mod_ctl_text(ModCtl::env_sustain, env, 50.0f) == "50%");
    CHECK(mod_ctl_setting_value(ModCtl::env_sustain, env, 25.0f) == Approx(0.25f));
    CHECK(mod_ctl_value(ModCtl::env_velocity, env) == 0.0f);
    CHECK(mod_ctl_setting_value(ModCtl::env_velocity, env, 100.0f) == 1.0f);
    {
        auto t = env;
        t.values[at(EnvSetting::mode)] = 1.0f;    // AD: no sustain or release
        t.values[at(EnvSetting::trigger)] = 1.0f; // GRID: Every; no track or velocity
        CHECK(mod_ctl_dim(ModCtl::env_sustain, t));
        CHECK(mod_ctl_dim(ModCtl::env_release, t));
        CHECK_FALSE(mod_ctl_dim(ModCtl::env_every, t));
        CHECK(mod_ctl_dim(ModCtl::env_track, t));
        CHECK(mod_ctl_dim(ModCtl::env_velocity, t));
        CHECK_FALSE(mod_ctl_dim(ModCtl::env_attack, t));
        CHECK_FALSE(mod_ctl_dim(ModCtl::env_decay, t));
    }

    // NOTE: VELOCITY 0..127 by default, HOLD, T01.
    auto note = defaults(ModType::note);
    CHECK(mod_ctl_choices(ModCtl::note_source).size() == 4);
    CHECK(mod_ctl_choices(ModCtl::note_source)[2] == "NOTE NUMBER");
    CHECK(mod_ctl_choices(ModCtl::note_release)[1] == "FALL");
    CHECK(mod_ctl_spec(ModCtl::note_low, note).max == 127.0f);
    CHECK(mod_ctl_value(ModCtl::note_high, note) == 127.0f);
    CHECK(mod_ctl_spec(ModCtl::note_high, note).def == 127.0f);
    CHECK(mod_ctl_text(ModCtl::note_low, note, 0.0f) == "0");     // a velocity: a number
    CHECK(mod_ctl_text(ModCtl::note_high, note, 127.0f) == "127");
    CHECK(mod_ctl_setting_value(ModCtl::note_low, note, 59.6f) == 60.0f); // whole values
    CHECK(mod_ctl_setting_value(ModCtl::note_high, note, 200.0f) == 127.0f);
    CHECK_FALSE(mod_ctl_dim(ModCtl::note_release, note));
    CHECK(mod_ctl_value(ModCtl::note_glide, note) == 0.0f);
    CHECK(mod_ctl_setting_value(ModCtl::note_glide, note, 1.0f) == Approx(5000.0f));
    CHECK(mod_ctl_text(ModCtl::note_glide, note, 1.0f) == "5.0 S");
    CHECK(mod_ctl_text(ModCtl::note_track, note, 16.0f) == "SEL");
    for (const float src : {1.0f, 2.0f}) { // PITCH, NOTE NUMBER: note names, C3 = 60
        auto t = note;
        t.values[at(NoteSetting::source)] = src;
        CHECK(mod_ctl_text(ModCtl::note_low, t, 60.0f) == "C3");
        CHECK(mod_ctl_text(ModCtl::note_low, t, 36.0f) == "C1");
        CHECK(mod_ctl_text(ModCtl::note_high, t, 61.0f) == "C#3");
        CHECK(mod_ctl_text(ModCtl::note_high, t, 127.0f) == "G8");
        CHECK_FALSE(mod_ctl_dim(ModCtl::note_release, t));
    }
    {
        auto t = note;
        t.values[at(NoteSetting::source)] = 3.0f; // AFTERTOUCH: a number; HOLD / FALL don't apply
        CHECK(mod_ctl_text(ModCtl::note_low, t, 60.0f) == "60");
        CHECK(mod_ctl_dim(ModCtl::note_release, t));
    }
}

TEST_CASE("modulator editor: learn names, value actions and presses", "[ui][modulators]")
{
    using namespace pun::ui;
    CHECK(mod_action_name({ModAction::Kind::ctl, 2, ModCtl::lfo_rate}) == "mod_m03_lfo_rate");
    CHECK(mod_action_name({ModAction::Kind::ctl, 15, ModCtl::macro_value}) == "mod_m16_macro_value");
    CHECK(mod_action_name({ModAction::Kind::ctl, 2, ModCtl::env_attack}) == "mod_m03_env_attack");
    CHECK(mod_action_name({ModAction::Kind::ctl, 5, ModCtl::note_low}) == "mod_m06_note_low");
    CHECK(is_mod_value_action("mod_m03_env_sustain"));
    CHECK(is_mod_value_action("mod_m03_env_track"));
    CHECK_FALSE(is_mod_value_action("mod_m03_env_every")); // a choice: a press
    CHECK_FALSE(is_mod_value_action("mod_m06_note_source"));
    for (std::size_t m = 0; m < 16; ++m) {
        for (std::size_t c = 0; c < mod_ctl_count; ++c) {
            const ModAction a{ModAction::Kind::ctl, m, static_cast<ModCtl>(c)};
            const auto name = mod_action_name(a);
            CHECK(parse_mod_action(name) == a);
            CHECK(is_mod_value_action(name) == !mod_ctl_is_choice(a.ctl));
        }
    }
    // STEP (issue #123): its controls, and a value action per step.
    CHECK(mod_action_name({ModAction::Kind::ctl, 8, ModCtl::step_glide}) == "mod_m09_step_glide");
    CHECK(is_mod_value_action("mod_m09_step_glide"));
    CHECK_FALSE(is_mod_value_action("mod_m09_step_count"));
    CHECK(mod_action_name({ModAction::Kind::step, 8, ModCtl::count, 0}) == "mod_m09_step_v01");
    CHECK(mod_action_name({ModAction::Kind::step, 15, ModCtl::count, 15}) == "mod_m16_step_v16");
    for (std::size_t m = 0; m < 16; ++m) {
        for (std::size_t i = 0; i < 16; ++i) {
            const ModAction a{ModAction::Kind::step, m, ModCtl::count, i};
            const auto name = mod_action_name(a);
            CHECK(parse_mod_action(name) == a);
            CHECK(is_mod_value_action(name));
        }
    }
    CHECK_FALSE(parse_mod_action("mod_m09_step_v00"));
    CHECK_FALSE(parse_mod_action("mod_m09_step_v17"));
    CHECK_FALSE(parse_mod_action("mod_m09_step_v1"));
    CHECK_FALSE(is_mod_value_action("mod_m01_on"));
    CHECK_FALSE(is_mod_value_action("mod_page"));
    CHECK_FALSE(is_mod_value_action("master_level"));
    CHECK_FALSE(parse_mod_action("mod_m01_lfo_nope"));
    CHECK_FALSE(parse_mod_action("mod_m17_lfo_rate"));
    CHECK(parse_mod_action("mod_m01_on")->kind == ModAction::Kind::on); // the tiles' names stay
}

TEST_CASE("modulator editor: layout at 1280 / 1920 for 220 / 400", "[ui][modulators]")
{
    using namespace pun::ui;
    for (const int width : {1096, 1736}) {
        for (const auto h : {BottomHeight::normal, BottomHeight::grown}) {
            INFO("width " << width << " height " << static_cast<int>(h));
            const auto L = layout_modulators(width, h, 0);
            const auto& E = L.ed;
            REQUIRE_FALSE(L.editor.empty());
            CHECK(E.area == L.editor);
            CHECK(L.editor.x == 600);
            // The header: number, six type squares, CLEAR (each >= 44 px
            // tall, the squares >= 40 wide), in a row, inside.
            std::vector<Rect> parts{E.name, E.clear, E.scope, E.controls};
            for (const auto& t : E.types) {
                parts.push_back(t);
                CHECK(t.h == 44);
                CHECK(t.w >= mods::ed_type_min);
                CHECK(t.y == E.area.y);
            }
            CHECK(E.clear.w == 88);
            CHECK(E.clear.right() == E.area.right());
            if (!E.summary.empty()) {
                parts.push_back(E.summary);
            }
            if (!E.targets.empty()) {
                parts.push_back(E.targets);
            }
            for (std::size_t i = 0; i < parts.size(); ++i) {
                CHECK(inside(parts[i], E.area));
                for (std::size_t j = i + 1; j < parts.size(); ++j) {
                    CHECK_FALSE(overlaps(parts[i], parts[j]));
                }
            }
            // The scope beside the controls, larger than a tile's trace.
            CHECK(E.scope.y == E.area.y + mods::ed_head_h + mods::ed_gap);
            CHECK(E.scope.w >= mods::scope_min_w);
            CHECK(E.scope.h >= 150);
            CHECK(E.controls.x > E.scope.right());
            // Choices on top, knobs below, 4 columns, each a 44 px target
            // under its label line.
            for (std::size_t i = 0; i < mods::ctl_cols; ++i) {
                CHECK(inside(E.choice[i], E.controls));
                CHECK(inside(E.knob[i], E.controls));
                CHECK(E.choice[i].h - 18 >= 44);
                CHECK(E.knob[i].h - 18 >= 44);
                CHECK(E.choice[i].w >= 44);
                CHECK(E.knob[i].y > E.choice[i].bottom());
                if (i > 0) {
                    CHECK(E.choice[i].x > E.choice[i - 1].right());
                }
            }
        }
    }
    // The target list's place (#124): right of the controls at 1920; below
    // at 1280 x 400; none at 1280 x 220.
    {
        const auto n = layout_modulators(1096, BottomHeight::normal, 0).ed;
        CHECK(n.targets.empty());
        CHECK(n.summary.empty());
        CHECK(n.scope.w == 1096 - 4 - 600 - 8 - 338);
        const auto g = layout_modulators(1096, BottomHeight::grown, 0).ed;
        CHECK(g.targets.y > g.controls.bottom());
        CHECK(g.targets.w == g.area.w);
        const auto w = layout_modulators(1736, BottomHeight::normal, 0).ed;
        CHECK(w.targets.x > w.controls.right());
        CHECK(w.targets.w >= mods::targets_min_w);
        CHECK(w.scope.w == mods::scope_max_w);
        CHECK_FALSE(w.summary.empty());
        CHECK(w.types[0].w == mods::ed_type_max);
        const auto wg = layout_modulators(1736, BottomHeight::grown, 0).ed;
        CHECK(wg.targets.x > wg.controls.right());
        CHECK(wg.scope.bottom() == wg.area.bottom()); // the scope takes the height
    }
    // ENV's 5 columns (issue #122): 80 px at 1920; at 1280 narrower (72 px),
    // the scope at its 100 px least; each still a 44 px target under its
    // label line, inside the editor, nothing overlapping.
    for (const int width : {1096, 1736}) {
        for (const auto h : {BottomHeight::normal, BottomHeight::grown}) {
            INFO("ENV width " << width << " height " << static_cast<int>(h));
            const auto L = layout_modulators(width, h, 0);
            const auto E = layout_mod_editor(L.editor, h, mod_type_columns(ModType::env));
            CHECK(E.columns == 5);
            CHECK(E.name == L.ed.name);
            CHECK(E.types == L.ed.types);
            CHECK(E.clear == L.ed.clear);
            CHECK(E.scope.w >= mods::scope_min_w);
            CHECK(E.controls.x > E.scope.right());
            CHECK(inside(E.controls, E.area));
            for (std::size_t i = 0; i < 5; ++i) {
                CHECK(inside(E.choice[i], E.controls));
                CHECK(inside(E.knob[i], E.controls));
                CHECK(E.choice[i].h - 18 >= 44);
                CHECK(E.knob[i].h - 18 >= 44);
                CHECK(E.choice[i].w >= (width == 1096 ? 72 : 80));
                if (i > 0) {
                    CHECK(E.knob[i].x > E.knob[i - 1].right());
                }
            }
            if (!E.targets.empty()) {
                CHECK_FALSE(overlaps(E.targets, E.controls));
                CHECK_FALSE(overlaps(E.targets, E.scope));
                CHECK(inside(E.targets, E.area));
                CHECK((E.targets.w >= mods::targets_min_w || E.targets.y > E.controls.bottom()));
            }
        }
    }
    {
        const auto n = layout_mod_editor(layout_modulators(1096, BottomHeight::normal, 0).editor, BottomHeight::normal, 5);
        CHECK(n.choice[0].w == 72);
        CHECK(n.scope.w == 100);
        CHECK(n.controls.right() == n.area.right());
        CHECK(n.targets.empty());
        const auto w = layout_mod_editor(layout_modulators(1736, BottomHeight::normal, 0).editor, BottomHeight::normal, 5);
        CHECK(w.scope.w == mods::scope_max_w);
        CHECK(w.targets.x > w.controls.right()); // the list stays beside them at 1920
        CHECK(layout_modulators(1736, BottomHeight::normal, 0).ed.choice[4].empty()); // 4 columns: no fifth
    }
    // STEP (issue #123): 3 columns (2 until #285) and the grid beside them; 16
    // steps of at least 18 px at 1280 x 220 (20 px until #285).
    for (const int width : {1096, 1736}) {
        for (const auto h : {BottomHeight::normal, BottomHeight::grown}) {
            INFO("STEP width " << width << " height " << static_cast<int>(h));
            const auto L = layout_modulators(width, h, 0);
            const auto E = layout_mod_editor(L.editor, h, ModType::step);
            CHECK(E.columns == 3);
            CHECK(E.types == L.ed.types);
            CHECK(E.clear == L.ed.clear);
            REQUIRE_FALSE(E.grid.empty());
            CHECK(E.grid.x > E.controls.right());
            CHECK(E.grid.y == E.controls.y);
            CHECK(inside(E.grid, E.area));
            CHECK(E.grid.w >= mods::step_grid_min_w);
            CHECK(E.grid.w <= mods::step_grid_max_w);
            for (std::size_t i = 0; i < 3; ++i) {
                CHECK(inside(E.choice[i], E.controls));
                CHECK(inside(E.knob[i], E.controls));
                CHECK(E.choice[i].w >= 48);
                CHECK(E.knob[i].h - 18 >= 44);
            }
            CHECK(E.choice[3].empty());
            CHECK(E.knob[3].empty());
            std::vector<Rect> parts{E.controls, E.grid};
            if (!E.scope.empty()) {
                parts.push_back(E.scope);
            }
            if (!E.targets.empty()) {
                parts.push_back(E.targets);
            }
            for (std::size_t i = 0; i < parts.size(); ++i) {
                CHECK(inside(parts[i], E.area));
                for (std::size_t j = i + 1; j < parts.size(); ++j) {
                    CHECK_FALSE(overlaps(parts[i], parts[j]));
                }
            }
            const auto G = layout_step_grid(E.grid, 16);
            CHECK(G.count == 16);
            for (std::size_t i = 0; i < 16; ++i) {
                CHECK(G.step[i].w >= mods::step_min_w);
                CHECK(inside(G.step[i], G.bars));
                CHECK(G.step[i].h >= 120);
            }
        }
    }
    {
        // 1280: no scope, 51 px columns, 319 px (18 px steps; issue #285); at 400
        // the list below. 1920: scope 120, 80 px columns, 456 (26 px), list 280
        // beside; at 400 the grid takes the body's height.
        const auto n = layout_mod_editor(layout_modulators(1096, BottomHeight::normal, 0).editor, BottomHeight::normal,
                                         ModType::step);
        CHECK(n.scope.empty());
        CHECK(n.choice[0].w == 51);
        CHECK(n.grid.w == 319);
        CHECK(n.grid.h == mods::controls_h);
        CHECK(n.grid.right() == n.area.right());
        CHECK(n.targets.empty());
        CHECK(layout_step_grid(n.grid, 16).step[0].w == 18);
        const auto ng = layout_mod_editor(layout_modulators(1096, BottomHeight::grown, 0).editor, BottomHeight::grown,
                                          ModType::step);
        CHECK(ng.targets.y > ng.grid.bottom());
        CHECK(ng.targets.w == ng.area.w);
        const auto w = layout_mod_editor(layout_modulators(1736, BottomHeight::normal, 0).editor, BottomHeight::normal,
                                         ModType::step);
        CHECK(w.scope.w == 120); // the list keeps 280 px (issue #124)
        CHECK(w.choice[0].w == 80);
        CHECK(w.grid.w == 456);
        CHECK(w.targets.x > w.grid.right());
        CHECK(w.targets.w == mods::targets_step_w);
        CHECK(layout_step_grid(w.grid, 16).step[0].w == 26);
        const auto wg = layout_mod_editor(layout_modulators(1736, BottomHeight::grown, 0).editor, BottomHeight::grown,
                                          ModType::step);
        CHECK(wg.grid.bottom() == wg.area.bottom());
        CHECK(wg.scope.bottom() == wg.area.bottom());
        CHECK(wg.targets.x > wg.grid.right());
        // The other types are laid as before (and get no grid).
        CHECK(layout_mod_editor(w.area, BottomHeight::normal, ModType::lfo).grid.empty());
        CHECK(layout_mod_editor(w.area, BottomHeight::normal, ModType::env).columns == 5);
        CHECK(layout_mod_editor(w.area, BottomHeight::normal, ModType::lfo).controls ==
              layout_modulators(1736, BottomHeight::normal, 0).ed.controls);
    }
    // Folded: no editor.
    CHECK(layout_modulators(1736, BottomHeight::folded, 0).ed.scope.empty());
    CHECK(layout_mod_editor(layout_modulators(1736, BottomHeight::folded, 0).editor, BottomHeight::folded, ModType::step)
              .grid.empty());
    // The demo states that select a type for the editor.
    for (const auto& [name, m] : std::vector<std::pair<std::string, std::size_t>>{
             {"lfo", 1}, {"random", 6}, {"macro", 10}, {"env", 2}, {"note", 5}, {"step", 8}}) {
        const auto d = parse_modulators_demo(name);
        REQUIRE(d);
        CHECK(d->selected == m);
        CHECK(d->page == m / 8);
        CHECK(d->bank[m].type != ModType::none);
        CHECK(d->outputs);
    }
    CHECK(parse_modulators_demo("lfo")->bank[1].type == ModType::lfo);
    CHECK(parse_modulators_demo("random")->bank[6].type == ModType::random);
    CHECK(parse_modulators_demo("macro")->bank[10].type == ModType::macro);
    CHECK(parse_modulators_demo("env")->bank[2].type == ModType::env);
    CHECK(parse_modulators_demo("step")->bank[8].type == ModType::step);
    {
        const auto note = parse_modulators_demo("note");
        const auto& s = note->bank[5];
        CHECK(s.type == ModType::note);
        CHECK(mod_ctl_text(ModCtl::note_low, s, mod_ctl_value(ModCtl::note_low, s)) == "C1"); // PITCH 36..84
        CHECK(mod_ctl_text(ModCtl::note_high, s, mod_ctl_value(ModCtl::note_high, s)) == "C5");
        CHECK(mod_ctl_text(ModCtl::note_track, s, mod_ctl_value(ModCtl::note_track, s)) == "SEL");
    }
}

TEST_CASE("modulator editor: controls and the type square drive the engine", "[ui][modulators]")
{
    using namespace pun::ui;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 256);
    ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    const auto bank = [&](std::size_t m) { return engine.modulation().modulator(m); };

    // An empty slot: no control takes; a type square adds that type, on.
    CHECK_FALSE(set_mod_ctl(model, 0, ModCtl::lfo_phase, 90.0f));
    CHECK(set_mod_type(model, 0, ModType::lfo));
    CHECK(bank(0).type == ModType::lfo);
    CHECK(bank(0).on);
    CHECK_FALSE(set_mod_type(model, 0, ModType::lfo)); // the same type: nothing

    // Knobs and choices write their settings (and show at once).
    CHECK(set_mod_ctl(model, 0, ModCtl::lfo_phase, 90.0f));
    CHECK(bank(0).values[at(LfoSetting::phase_deg)] == 90.0f);
    CHECK(model.modulators().settings[0].values[at(LfoSetting::phase_deg)] == 90.0f);
    CHECK(set_mod_ctl(model, 0, ModCtl::lfo_rate, 2.0f));
    CHECK(bank(0).values[at(LfoSetting::division)] == 2.0f);
    CHECK(set_mod_choice(model, 0, ModCtl::lfo_shape, 4));
    CHECK(bank(0).values[at(LfoSetting::shape)] == 4.0f);
    CHECK(press_mod_choice(model, 0, ModCtl::lfo_shape)); // wraps to SINE
    CHECK(bank(0).values[at(LfoSetting::shape)] == 0.0f);
    CHECK_FALSE(set_mod_choice(model, 0, ModCtl::lfo_shape, 5));
    CHECK_FALSE(set_mod_ctl(model, 0, ModCtl::macro_value, 50.0f)); // not its type
    // FREE: the Rate knob is now Hz (the log scale).
    CHECK(set_mod_choice(model, 0, ModCtl::lfo_rate_mode, 1));
    CHECK(set_mod_ctl(model, 0, ModCtl::lfo_rate, 1.0f));
    CHECK(bank(0).values[at(LfoSetting::free_hz)] == Approx(40.0f));
    CHECK(bank(0).values[at(LfoSetting::division)] == 2.0f); // the synced rate kept
    CHECK(set_mod_ctl(model, 0, ModCtl::lfo_track, 16.0f));
    CHECK(bank(0).values[at(LfoSetting::note_track)] == 255.0f); // SEL

    // A learned knob (0..1 along the tile) and the free knob's reading.
    const ModAction phase{ModAction::Kind::ctl, 0, ModCtl::lfo_phase};
    CHECK(perform_mod_value(model, phase, 0.5f));
    CHECK(bank(0).values[at(LfoSetting::phase_deg)] == Approx(180.0f));
    CHECK(mod_knob_normal(model, phase) == Approx(0.5f));
    CHECK_FALSE(mod_knob_normal(model, {ModAction::Kind::ctl, 0, ModCtl::macro_value}));
    CHECK_FALSE(perform_mod_value(model, {ModAction::Kind::ctl, 0, ModCtl::lfo_shape}, 1.0f)); // a choice
    // A learned press on a choice: the next choice.
    ModulatorsUi ui;
    CHECK(perform_mod_action(model, ui, {ModAction::Kind::ctl, 0, ModCtl::lfo_retrigger}));
    CHECK(bank(0).values[at(LfoSetting::retrigger)] == 1.0f);
    CHECK_FALSE(perform_mod_action(model, ui, {ModAction::Kind::ctl, 0, ModCtl::lfo_phase})); // a knob: no press

    // A type change: that type's defaults, ON and the assignments kept.
    pun::engine::ModAssignment a;
    a.modulator = 0;
    a.target = pun::engine::channel_address(0, pun::engine::ChannelParam::pan);
    REQUIRE(model.assign_modulation(a));
    REQUIRE(model.set_modulator_on(0, false));
    REQUIRE(engine.set_modulator_setting(0, static_cast<std::size_t>(pun::engine::GateSetting::on), 1.0f) ==
            pun::engine::ModResult::ok);
    (void)model.update(0.0);
    CHECK(set_mod_type(model, 0, ModType::random));
    CHECK(bank(0).values[static_cast<std::size_t>(pun::engine::GateSetting::on)] == 1.0f); // kept (issue #298)
    REQUIRE(engine.set_modulator_setting(0, static_cast<std::size_t>(pun::engine::GateSetting::on), 0.0f) ==
            pun::engine::ModResult::ok);
    (void)model.update(0.0);
    CHECK(bank(0).type == ModType::random);
    CHECK_FALSE(bank(0).on);
    CHECK(bank(0).values == defaults(ModType::random).values);
    CHECK(model.modulators().targets[0] == 1);
    CHECK(set_mod_ctl(model, 0, ModCtl::random_seed, 1234.4f));
    CHECK(bank(0).values[at(RandomSetting::seed)] == 1234.0f);
    CHECK(set_mod_choice(model, 0, ModCtl::random_trigger, 0));
    CHECK(set_mod_ctl(model, 0, ModCtl::random_smoothing, 0.0f));
    CHECK(bank(0).values[at(RandomSetting::smoothing_ms)] == 0.0f);

    CHECK(set_mod_type(model, 0, ModType::macro));
    CHECK(set_mod_ctl(model, 0, ModCtl::macro_value, 62.0f));
    CHECK(bank(0).values[at(MacroSetting::value)] == Approx(0.62f));
    CHECK(perform_mod_value(model, {ModAction::Kind::ctl, 0, ModCtl::macro_value}, 1.0f));
    CHECK(bank(0).values[at(MacroSetting::value)] == 1.0f);

    // ENV (issue #122): choices, times on the log scale, sustain, track, a
    // learned attack and a learned press.
    using pun::engine::EnvSetting;
    using pun::engine::NoteSetting;
    CHECK(set_mod_type(model, 0, ModType::env));
    CHECK(bank(0).type == ModType::env);
    CHECK(set_mod_choice(model, 0, ModCtl::env_mode, 1));
    CHECK(bank(0).values[at(EnvSetting::mode)] == 1.0f);
    CHECK(set_mod_choice(model, 0, ModCtl::env_trigger, 1));
    CHECK(set_mod_choice(model, 0, ModCtl::env_every, 2));
    CHECK(bank(0).values[at(EnvSetting::grid_division)] == 2.0f);
    CHECK_FALSE(set_mod_choice(model, 0, ModCtl::env_every, 3));
    CHECK(set_mod_ctl(model, 0, ModCtl::env_attack, 1.0f));
    CHECK(bank(0).values[at(EnvSetting::attack_ms)] == Approx(30000.0f));
    CHECK(set_mod_ctl(model, 0, ModCtl::env_release, 0.0f));
    CHECK(bank(0).values[at(EnvSetting::release_ms)] == 0.0f);
    CHECK(set_mod_ctl(model, 0, ModCtl::env_sustain, 80.0f));
    CHECK(bank(0).values[at(EnvSetting::sustain)] == Approx(0.8f));
    CHECK(set_mod_ctl(model, 0, ModCtl::env_track, 16.0f));
    CHECK(bank(0).values[at(EnvSetting::note_track)] == 255.0f);
    const ModAction decay{ModAction::Kind::ctl, 0, ModCtl::env_decay};
    CHECK(perform_mod_value(model, decay, 0.5f));
    CHECK(mod_knob_normal(model, decay) == Approx(0.5f));
    CHECK(perform_mod_action(model, ui, {ModAction::Kind::ctl, 0, ModCtl::env_every})); // 1 BAR -> 1/4
    CHECK(bank(0).values[at(EnvSetting::grid_division)] == 0.0f);
    CHECK_FALSE(set_mod_ctl(model, 0, ModCtl::note_low, 10.0f)); // not its type

    // NOTE: source, window, glide, release, track.
    CHECK(set_mod_type(model, 0, ModType::note));
    CHECK(set_mod_choice(model, 0, ModCtl::note_source, 1)); // PITCH
    CHECK(set_mod_ctl(model, 0, ModCtl::note_low, 36.0f));
    CHECK(set_mod_ctl(model, 0, ModCtl::note_high, 84.4f));
    CHECK(bank(0).values[at(NoteSetting::low)] == 36.0f);
    CHECK(bank(0).values[at(NoteSetting::high)] == 84.0f);
    CHECK(set_mod_ctl(model, 0, ModCtl::note_glide, 1.0f));
    CHECK(bank(0).values[at(NoteSetting::glide_ms)] == Approx(5000.0f));
    CHECK(perform_mod_action(model, ui, {ModAction::Kind::ctl, 0, ModCtl::note_release})); // HOLD -> FALL
    CHECK(bank(0).values[at(NoteSetting::release)] == 1.0f);
    CHECK(perform_mod_value(model, {ModAction::Kind::ctl, 0, ModCtl::note_high}, 1.0f));
    CHECK(bank(0).values[at(NoteSetting::high)] == 127.0f);
    CHECK(set_mod_ctl(model, 0, ModCtl::note_track, 3.0f));
    CHECK(bank(0).values[at(NoteSetting::note_track)] == 3.0f);
    CHECK_FALSE(model.set_modulator_setting(16, 0, 0.0f));
}

TEST_CASE("modulator editor: a new note-driven modulator starts on the selected track (ADR 0411)", "[ui][modulators]")
{
    using pun::engine::EnvSetting;
    using pun::engine::NoteSetting;
    using namespace pun::ui;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 256);
    ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    const auto bank = [&](std::size_t m) { return engine.modulation().modulator(m); };

    // Track 5 selected: each type with a Track setting starts on T05, fixed.
    REQUIRE(model.select_track(4));
    CHECK(set_mod_type(model, 0, ModType::env));
    CHECK(bank(0).values[at(EnvSetting::note_track)] == 4.0f);
    CHECK(set_mod_type(model, 1, ModType::note));
    CHECK(bank(1).values[at(NoteSetting::note_track)] == 4.0f);
    CHECK(set_mod_type(model, 2, ModType::random));
    CHECK(bank(2).values[at(RandomSetting::note_track)] == 4.0f);
    CHECK(set_mod_type(model, 3, ModType::lfo));
    CHECK(bank(3).values[at(LfoSetting::note_track)] == 4.0f);
    // The + on an empty slot (an LFO) too.
    pun::ui::ModulatorsUi ui;
    CHECK(pun::ui::tap_modulator(model, ui, 4, pun::ui::ModZone::body));
    CHECK(bank(4).type == ModType::lfo);
    CHECK(bank(4).values[at(LfoSetting::note_track)] == 4.0f);
    // A type without one: nothing else changes.
    CHECK(set_mod_type(model, 5, ModType::macro));
    CHECK(bank(5).values == defaults(ModType::macro).values);

    // A later selection change leaves them where they are.
    REQUIRE(model.select_track(9));
    (void)model.update(0.0);
    CHECK(bank(0).values[at(EnvSetting::note_track)] == 4.0f);
    CHECK(bank(1).values[at(NoteSetting::note_track)] == 4.0f);
    CHECK(model.modulators().settings[0].values[at(EnvSetting::note_track)] == 4.0f);

    // A type change applies the rule again: the track selected now.
    CHECK(set_mod_type(model, 0, ModType::note));
    CHECK(bank(0).values[at(NoteSetting::note_track)] == 9.0f);
    CHECK(set_mod_type(model, 0, ModType::env));
    CHECK(bank(0).values[at(EnvSetting::note_track)] == 9.0f);

    // Track stays changeable, SEL included.
    CHECK(pun::ui::set_mod_ctl(model, 1, ModCtl::note_track, 16.0f));
    CHECK(bank(1).values[at(NoteSetting::note_track)] == 255.0f);

    // A loaded set keeps its own Track, whatever is selected when it opens.
    CHECK(pun::ui::set_mod_ctl(model, 0, ModCtl::env_track, 2.0f)); // T03
    (void)model.update(0.0);
    const auto saved = engine.capture_set();
    CHECK(set_mod_type(model, 0, ModType::note)); // changed after saving
    REQUIRE(model.select_track(12));
    REQUIRE(engine.restore_set(saved));
    (void)model.update(0.0);
    CHECK(bank(0).type == ModType::env);
    CHECK(bank(0).values[at(EnvSetting::note_track)] == 2.0f);
    CHECK(bank(1).values[at(NoteSetting::note_track)] == 255.0f);
    CHECK(bank(2).values[at(RandomSetting::note_track)] == 4.0f);
}

TEST_CASE("modulator editor: STEP's controls, its tap grid, painting and the playing step", "[ui][modulators]")
{
    using namespace pun::ui;
    using pun::engine::StepSetting;
    using pun::engine::step_value_setting;

    // The controls' values and readouts.
    auto s = defaults(ModType::step);
    CHECK(step_count_of(s) == 16);
    CHECK(mod_ctl_index(ModCtl::step_count, s) == 5); // 16: the last of 3 4 6 8 12 16
    CHECK(mod_ctl_text(ModCtl::step_count, s, 5.0f) == "16");
    CHECK(mod_ctl_text(ModCtl::step_length, s, 4.0f) == "1 BAR");
    CHECK(mod_ctl_text(ModCtl::step_retrigger, s, 1.0f) == "SCENE");
    CHECK(mod_ctl_value(ModCtl::step_glide, s) == 0.0f);
    CHECK(mod_ctl_setting_value(ModCtl::step_glide, s, 1.0f) == Approx(5000.0f));
    CHECK(mod_ctl_setting_value(ModCtl::step_glide, s, 0.0f) == 0.0f);
    CHECK(mod_ctl_text(ModCtl::step_glide, s, 1.0f) == "5.0 S");
    CHECK(mod_ctl_setting(ModCtl::step_glide, s) == at(StepSetting::glide_ms));
    CHECK(mod_ctl_spec(ModCtl::step_glide, s).max == 1.0f);
    CHECK(mod_ctl_index(ModCtl::step_feel, s) == 0); // STRAIGHT
    CHECK(mod_ctl_setting(ModCtl::step_feel, s) == at(StepSetting::feel));
    CHECK(mod_ctl_text(ModCtl::step_feel, s, 1.0f) == "TRIPLET");
    CHECK(mod_ctl_text(ModCtl::step_feel, s, 2.0f) == "DOTTED");
    for (const auto c : {ModCtl::step_count, ModCtl::step_length, ModCtl::step_feel, ModCtl::step_glide,
                         ModCtl::step_retrigger}) {
        CHECK(mod_ctl_type(c) == ModType::step);
        CHECK_FALSE(mod_ctl_dim(c, s));
    }
    s.values[at(StepSetting::count)] = 0.0f;
    CHECK(step_count_of(s) == 4);
    s.values[at(StepSetting::count)] = 1.0f;
    CHECK(step_count_of(s) == 8);

    // The grid's geometry: the label line, the bars, the steps across the
    // whole width (4 wide ones at 4, none past the count), the beat marks.
    const Rect area{100, 50, 350, 160};
    const auto g16 = layout_step_grid(area, 16);
    CHECK(g16.label == Rect{100, 50, 350, mods::step_label_h});
    CHECK(g16.bars == Rect{100, 50 + mods::step_label_h, 350, 160 - mods::step_label_h - mods::step_tick_h});
    for (std::size_t i = 0; i < 16; ++i) {
        CHECK(g16.step[i].x == 100 + static_cast<int>(i) * 22);
        CHECK(g16.step[i].w == 20);
        CHECK(g16.step[i].h == g16.bars.h);
    }
    CHECK(g16.step[15].right() == area.right());
    const auto g4 = layout_step_grid(area, 4);
    CHECK(g4.count == 4);
    CHECK(g4.step[0].w == 86);
    CHECK(g4.step[3].right() == area.right());
    CHECK(g4.step[4].empty());
    CHECK(layout_step_grid(area, 8).step[8].empty());
    CHECK(step_on_beat(0, 16));
    CHECK_FALSE(step_on_beat(1, 16));
    CHECK(step_on_beat(4, 16));
    CHECK(step_on_beat(2, 8));
    CHECK(step_on_beat(3, 4));
    CHECK(layout_step_grid({0, 0, 0, 0}, 16).count == 0);
    CHECK(step_at(layout_step_grid({0, 0, 0, 0}, 16), 5) == -1);

    // Pointer to step and value: the column, a gap to the left step, clamped
    // at the ends; 1 at the bars' top row, 0 at the bottom, whole percent.
    CHECK(step_at(g16, 100) == 0);
    CHECK(step_at(g16, 119) == 0);
    CHECK(step_at(g16, 121) == 0); // the gap after step 1
    CHECK(step_at(g16, 122) == 1);
    CHECK(step_at(g16, 449) == 15);
    CHECK(step_at(g16, 20) == 0);    // left of the grid
    CHECK(step_at(g16, 2000) == 15); // right of it
    CHECK(step_at(g4, 100 + 88) == 1);
    CHECK(step_value_at(g16, g16.bars.y) == 1.0f);
    CHECK(step_value_at(g16, g16.bars.bottom() - 1) == 0.0f);
    CHECK(step_value_at(g16, g16.label.y) == 1.0f); // the label line: 100%
    CHECK(step_value_at(g16, area.bottom() + 40) == 0.0f);
    const float mid = step_value_at(g16, g16.bars.y + (g16.bars.h - 1) / 2);
    CHECK(mid == Approx(0.5f).margin(0.01f));
    CHECK(mid * 100.0f == Approx(std::round(mid * 100.0f)));
    CHECK(step_bar_fill(1.0f, 136) == 136);
    CHECK(step_bar_fill(0.0f, 136) == 0);
    CHECK(step_bar_fill(0.5f, 136) == 68);

    // Through an engine: a press, a drag, a swipe that skips steps, the
    // learned value, the free knob's reading, the count and the playing step.
    pun::engine::Engine engine;
    engine.prepare(48000.0, 256);
    ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    const auto value = [&](std::size_t m, std::size_t i) { return engine.modulation().modulator(m).values[step_value_setting(i)]; };
    StepPainter painter;
    CHECK_FALSE(painter.press(model, 0, g16, 110, g16.bars.y)); // an empty slot
    CHECK_FALSE(set_mod_step(model, 0, 0, 1.0f));
    REQUIRE(set_mod_type(model, 0, ModType::step));
    CHECK_FALSE(painter.down());
    CHECK(painter.touched() == -1);
    // The press: step 3 to the top.
    CHECK(painter.press(model, 0, g16, g16.step[2].x + 5, g16.bars.y));
    CHECK(painter.down());
    CHECK(painter.touched() == 2);
    CHECK(value(0, 2) == 1.0f);
    CHECK(model.modulators().settings[0].values[step_value_setting(2)] == 1.0f); // shows at once
    // Dragged up and down within the step: its value follows.
    CHECK(painter.drag(model, 0, g16, g16.step[2].x + 8, g16.bars.bottom() - 1));
    CHECK(value(0, 2) == 0.0f);
    // Sideways into the next step: it gets the pointer's height.
    CHECK(painter.drag(model, 0, g16, g16.step[3].x + 2, g16.bars.y));
    CHECK(value(0, 3) == 1.0f);
    CHECK(value(0, 2) == 0.0f);
    CHECK(painter.touched() == 3);
    // A swipe from step 4 (100%) to step 8 (0%): steps 5-7 on the line.
    CHECK(painter.drag(model, 0, g16, g16.step[7].x + 2, g16.bars.bottom() - 1));
    CHECK(value(0, 4) == Approx(0.75f));
    CHECK(value(0, 5) == Approx(0.5f));
    CHECK(value(0, 6) == Approx(0.25f));
    CHECK(value(0, 7) == 0.0f);
    // And back leftwards to step 6 at the top.
    CHECK(painter.drag(model, 0, g16, g16.step[5].x + 2, g16.bars.y));
    CHECK(value(0, 6) == Approx(0.5f));
    CHECK(value(0, 5) == 1.0f);
    CHECK(painter.touched() == 5);
    painter.release();
    CHECK_FALSE(painter.down());
    CHECK_FALSE(painter.drag(model, 0, g16, g16.step[9].x, g16.bars.y)); // not pressed: nothing
    CHECK(value(0, 9) == 0.0f);
    CHECK(painter.touched() == 5);
    // A drag past the right end paints up to the last step.
    CHECK(painter.press(model, 0, g16, g16.step[14].x + 1, g16.bars.y));
    CHECK(painter.drag(model, 0, g16, area.right() + 50, g16.bars.y));
    CHECK(value(0, 15) == 1.0f);
    painter.release();

    // The step values as value actions (a CC, the free knob).
    const ModAction v5{ModAction::Kind::step, 0, ModCtl::count, 4};
    CHECK(perform_mod_value(model, v5, 0.333f));
    CHECK(value(0, 4) == Approx(0.33f));
    CHECK(mod_knob_normal(model, v5) == Approx(0.33f));
    ModulatorsUi ui;
    CHECK_FALSE(perform_mod_action(model, ui, v5)); // not a press
    CHECK(set_mod_step(model, 0, 4, 0.33f)); // the same value: no write, still true
    CHECK_FALSE(set_mod_step(model, 0, 16, 0.5f));
    CHECK(set_mod_step(model, 0, 1, 7.0f)); // clamped
    CHECK(value(0, 1) == 1.0f);

    // The controls write their settings.
    CHECK(set_mod_choice(model, 0, ModCtl::step_count, 1)); // 4: the second of 3 4 6 8 12 16
    CHECK(engine.modulation().modulator(0).values[at(StepSetting::count)] == 0.0f);
    CHECK(step_count_of(model.modulators().settings[0]) == 4);
    CHECK(set_mod_choice(model, 0, ModCtl::step_length, 3));
    CHECK(engine.modulation().modulator(0).values[at(StepSetting::length)] == 3.0f);
    // FEEL (issue #285): a choice like LENGTH; the readout's length with it.
    CHECK(set_mod_choice(model, 0, ModCtl::step_feel, 1)); // TRIPLET
    CHECK(engine.modulation().modulator(0).values[at(StepSetting::feel)] == 1.0f);
    CHECK(modulator_summary(model.modulators().settings[0]) == "4 STEPS \xc2\xb7 1/2T");
    CHECK(press_mod_choice(model, 0, ModCtl::step_feel)); // on to DOTTED
    CHECK(engine.modulation().modulator(0).values[at(StepSetting::feel)] == 2.0f);
    CHECK(mod_ctl_index(ModCtl::step_feel, model.modulators().settings[0]) == 2);
    CHECK(modulator_summary(model.modulators().settings[0]) == "4 STEPS \xc2\xb7 1/2D");
    CHECK(step_length_text(model.modulators().settings[0]) == "1/2D");
    CHECK_FALSE(set_mod_choice(model, 0, ModCtl::step_feel, 3));
    CHECK(set_mod_choice(model, 0, ModCtl::step_feel, 0)); // STRAIGHT again
    CHECK(modulator_summary(model.modulators().settings[0]) == "4 STEPS \xc2\xb7 1/2");
    CHECK(press_mod_choice(model, 0, ModCtl::step_retrigger));
    CHECK(engine.modulation().modulator(0).values[at(StepSetting::retrigger)] == 1.0f);
    CHECK(set_mod_ctl(model, 0, ModCtl::step_glide, 1.0f));
    CHECK(engine.modulation().modulator(0).values[at(StepSetting::glide_ms)] == Approx(5000.0f));
    CHECK(perform_mod_value(model, {ModAction::Kind::ctl, 0, ModCtl::step_glide}, 0.0f));
    CHECK(engine.modulation().modulator(0).values[at(StepSetting::glide_ms)] == 0.0f);
    // 4 steps: the grid shows 4 wide steps; a value past them is kept.
    const auto g = layout_step_grid(area, step_count_of(model.modulators().settings[0]));
    CHECK(g.count == 4);
    CHECK(painter.press(model, 0, g, g.step[3].x + 40, g.bars.y));
    CHECK(painter.touched() == 3);
    CHECK(value(0, 15) == 1.0f);
    painter.release();
    // Back to 16: the values past 4 are still there.
    CHECK(set_mod_choice(model, 0, ModCtl::step_count, 5));
    CHECK(value(0, 7) == 0.0f);
    CHECK(value(0, 5) == 1.0f);

    // The playing step from the readout: 4 steps a beat each (the grid runs
    // from its origin, 0141), as the engine's modulator_step.
    CHECK(set_mod_choice(model, 0, ModCtl::step_count, 1));
    CHECK(set_mod_choice(model, 0, ModCtl::step_length, 2));
    std::vector<float> l(256), r(256);
    float* outputs[] = {l.data(), r.data()};
    std::set<int> seen;
    double now = 0.0;
    for (int k = 0; k < 40; ++k) {
        for (int b = 0; b < 10; ++b) { // 53 ms
            engine.render(nullptr, 0, outputs, 2, 256);
            pun::engine::Event e{};
            while (engine.pop_event(e)) {
            }
        }
        now += 60.0;
        (void)model.update(now);
        CHECK(model.modulators().step[0] == engine.modulator_step(0));
        seen.insert(model.modulators().step[0]);
    }
    CHECK(seen.size() == 4); // 2.1 s at 120 BPM: over 4 beats
    CHECK(*seen.begin() == 0);
    CHECK(*seen.rbegin() == 3);
    CHECK(model.modulators().step[1] == -1); // an empty slot
    // Another type refuses the steps.
    CHECK(set_mod_type(model, 0, ModType::lfo));
    CHECK_FALSE(set_mod_step(model, 0, 0, 1.0f));
    CHECK_FALSE(mod_knob_normal(model, v5));
    CHECK_FALSE(painter.press(model, 0, g16, g16.step[0].x, g16.bars.y));

    // The demo's playing step: 1/16 at 120 BPM is 125 ms a step.
    const auto d = parse_modulators_demo("step");
    REQUIRE(d);
    CHECK(demo_modulator_step(d->bank[8], 0.0, 120.0) == 0);
    CHECK(demo_modulator_step(d->bank[8], 130.0, 120.0) == 1);
    CHECK(demo_modulator_step(d->bank[8], 125.0 * 17 + 1.0, 120.0) == 1);
    CHECK(demo_modulator_step(d->bank[1], 130.0, 120.0) == -1);
}

TEST_CASE("modulator editor: STEP's COUNT offers 3 4 6 8 12 16 in that order; the stored values of 4 8 16 stay",
          "[ui][modulators]")
{
    // Issue #284 (ADR 0324): 3, 6 and 12 are stored after 4, 8 and 16 (so
    // old sets keep their count), but offered in ascending order, and a
    // press (a mapped button, a tap) steps through them in that order.
    using namespace pun::ui;
    using pun::engine::StepCount;
    using pun::engine::StepSetting;
    const auto names = mod_ctl_choices(ModCtl::step_count);
    CHECK(std::vector<std::string>(names.begin(), names.end()) ==
          std::vector<std::string>{"3", "4", "6", "8", "12", "16"});
    const std::vector<std::size_t> counts{3, 4, 6, 8, 12, 16};
    const std::vector<StepCount> stored{StepCount::three, StepCount::four,   StepCount::six,
                                        StepCount::eight, StepCount::twelve, StepCount::sixteen};
    CHECK(static_cast<int>(StepCount::four) == 0); // the old sets' values
    CHECK(static_cast<int>(StepCount::eight) == 1);
    CHECK(static_cast<int>(StepCount::sixteen) == 2);
    auto s = defaults(ModType::step);
    for (std::size_t i = 0; i < counts.size(); ++i) {
        CAPTURE(i);
        s.values[at(StepSetting::count)] = static_cast<float>(stored[i]);
        CHECK(step_count_of(s) == counts[i]);
        CHECK(mod_ctl_index(ModCtl::step_count, s) == static_cast<int>(i));
        CHECK(mod_ctl_value(ModCtl::step_count, s) == static_cast<float>(i));
        CHECK(mod_ctl_setting_value(ModCtl::step_count, s, static_cast<float>(i)) == static_cast<float>(stored[i]));
        CHECK(mod_ctl_text(ModCtl::step_count, s, static_cast<float>(i)) == std::to_string(counts[i]));
        CHECK(modulator_summary(s).rfind(std::to_string(counts[i]) + " STEPS", 0) == 0);
    }
    // Beat marks: a beat of the count's usual length (1/16, 1/8, 1/4).
    for (const auto& [count, every] : std::vector<std::pair<std::size_t, std::size_t>>{
             {16, 4}, {12, 4}, {8, 2}, {6, 2}, {4, 1}, {3, 1}}) {
        for (std::size_t k = 0; k < count; ++k) {
            CAPTURE(count, k);
            CHECK(step_on_beat(k, count) == (k % every == 0));
        }
    }

    // Through an engine: each choice writes its stored value; a press steps
    // 16 -> 3 -> 4 -> 6 -> 8 -> 12 -> 16.
    pun::engine::Engine engine;
    engine.prepare(48000.0, 256);
    ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    REQUIRE(set_mod_type(model, 0, ModType::step));
    const auto count_value = [&] { return engine.modulation().modulator(0).values[at(StepSetting::count)]; };
    for (std::size_t i = 0; i < counts.size(); ++i) {
        CAPTURE(i);
        CHECK(set_mod_choice(model, 0, ModCtl::step_count, static_cast<int>(i)));
        CHECK(count_value() == static_cast<float>(stored[i]));
        CHECK(step_count_of(model.modulators().settings[0]) == counts[i]);
    }
    CHECK_FALSE(set_mod_choice(model, 0, ModCtl::step_count, 6));
    ModulatorsUi ui;
    std::vector<std::size_t> pressed;
    for (int k = 0; k < 6; ++k) {
        CHECK(perform_mod_action(model, ui, {ModAction::Kind::ctl, 0, ModCtl::step_count}));
        pressed.push_back(step_count_of(model.modulators().settings[0]));
    }
    CHECK(pressed == counts); // from 16: wraps to 3, then up
}

TEST_CASE("modulator editor: MACRO's inputs, INV and Op (issue #441)", "[ui][modulators][macro]")
{
    using namespace pun::ui;
    // A, A Inv, Op, B, B Inv on top (A and B knobs, as ENV's Track); Value
    // and Smooth below; 5 columns.
    const auto rows = mod_type_rows(ModType::macro);
    CHECK(std::vector<ModCtl>(rows.top.begin(), rows.top.end()) ==
          std::vector<ModCtl>{ModCtl::macro_a, ModCtl::macro_a_inv, ModCtl::macro_op, ModCtl::macro_b,
                              ModCtl::macro_b_inv});
    CHECK(std::vector<ModCtl>(rows.bottom.begin(), rows.bottom.end()) ==
          std::vector<ModCtl>{ModCtl::macro_value, ModCtl::macro_smoothing});
    CHECK(mod_type_columns(ModType::macro) == 5);
    CHECK_FALSE(mod_ctl_is_choice(ModCtl::macro_a));
    CHECK_FALSE(mod_ctl_is_choice(ModCtl::macro_b));
    CHECK(mod_ctl_is_choice(ModCtl::macro_op));
    const auto ops = mod_ctl_choices(ModCtl::macro_op);
    CHECK(std::vector<std::string_view>(ops.begin(), ops.end()) ==
          std::vector<std::string_view>{"A+B", "A-B", "AxB", "A/B", "MIN", "MAX"});
    const auto inv = mod_ctl_choices(ModCtl::macro_b_inv);
    CHECK(std::vector<std::string_view>(inv.begin(), inv.end()) == std::vector<std::string_view>{"OFF", "INV"});
    CHECK(mod_ctl_label(ModCtl::macro_a) == "A");
    CHECK(mod_ctl_label(ModCtl::macro_b_inv) == "B Inv");

    // Defaults: A KNOB, Op AxB, B NONE; the readouts.
    auto s = defaults(ModType::macro);
    CHECK(mod_ctl_value(ModCtl::macro_a, s) == 0.0f);
    CHECK(mod_ctl_text(ModCtl::macro_a, s, 0.0f) == "KNOB");
    CHECK(mod_ctl_text(ModCtl::macro_a, s, 3.0f) == "M3");
    CHECK(mod_ctl_text(ModCtl::macro_a, s, 16.0f) == "M16");
    CHECK(mod_ctl_text(ModCtl::macro_b, s, 0.0f) == "NONE");
    CHECK(mod_ctl_text(ModCtl::macro_b, s, 1.0f) == "KNOB");
    CHECK(mod_ctl_text(ModCtl::macro_b, s, 2.0f) == "M1");
    CHECK(mod_ctl_text(ModCtl::macro_b, s, 17.0f) == "M16");
    CHECK(mod_ctl_spec(ModCtl::macro_a, s).max == 16.0f);
    CHECK(mod_ctl_spec(ModCtl::macro_b, s).max == 17.0f);
    CHECK(mod_ctl_spec(ModCtl::macro_b, s).def == 0.0f);
    CHECK(mod_ctl_setting_value(ModCtl::macro_b, s, 4.4f) == 4.0f);
    CHECK(mod_ctl_setting_value(ModCtl::macro_a, s, 30.0f) == 16.0f);
    CHECK(mod_ctl_index(ModCtl::macro_op, s) == 2); // AxB
    CHECK(modulator_summary(s) == "0% \xc2\xb7 20 MS");
    // Dimming: Op and B Inv with B NONE; Value when neither input is KNOB.
    CHECK(mod_ctl_dim(ModCtl::macro_op, s));
    CHECK(mod_ctl_dim(ModCtl::macro_b_inv, s));
    CHECK_FALSE(mod_ctl_dim(ModCtl::macro_value, s));
    s.values[at(MacroSetting::a)] = 2.0f; // M2
    CHECK(mod_ctl_dim(ModCtl::macro_value, s));
    s.values[at(MacroSetting::b)] = 4.0f; // M3
    s.values[at(MacroSetting::b_inv)] = 1.0f;
    CHECK_FALSE(mod_ctl_dim(ModCtl::macro_op, s));
    CHECK(mod_ctl_dim(ModCtl::macro_value, s));
    CHECK(modulator_summary(s) == "M2 x INV M3 \xc2\xb7 20 MS");
    s.values[at(MacroSetting::b)] = 1.0f; // KNOB
    CHECK_FALSE(mod_ctl_dim(ModCtl::macro_value, s));

    // Learn names: A and B value actions (as ENV's Track), INV and Op presses.
    CHECK(mod_action_name({ModAction::Kind::ctl, 10, ModCtl::macro_a}) == "mod_m11_macro_a");
    CHECK(is_mod_value_action("mod_m11_macro_a"));
    CHECK(is_mod_value_action("mod_m11_macro_b"));
    CHECK_FALSE(is_mod_value_action("mod_m11_macro_op"));
    CHECK_FALSE(is_mod_value_action("mod_m11_macro_b_inv"));
    // The panel in reading order: Type, the top row, Value, Smooth, Knob.
    const auto p = mod_knob_panel(10, defaults(ModType::macro));
    CHECK(p.controls == std::vector<std::string>{"mod_m11_type", "mod_m11_macro_a", "mod_m11_macro_a_inv",
                                            "mod_m11_macro_op", "mod_m11_macro_b", "mod_m11_macro_b_inv",
                                            "mod_m11_macro_value", "mod_m11_macro_smoothing", "mod_m11_macro_pickup"});

    // The layout: 5 columns, each a target at least as wide as tall (72 px
    // at 1280, 80 at 1920), at 220 and 400.
    for (const int width : {1096, 1736}) {
        for (const auto h : {BottomHeight::normal, BottomHeight::grown}) {
            INFO("width " << width << " height " << static_cast<int>(h));
            const auto L = layout_modulators(width, h, 0);
            const auto E = layout_mod_editor(L.editor, h, ModType::macro);
            CHECK(E.columns == 5);
            for (std::size_t i = 0; i < 5; ++i) {
                CHECK(inside(E.choice[i], E.controls));
                CHECK(inside(E.knob[i], E.controls));
                CHECK(E.choice[i].h - 18 >= 44);
                CHECK(E.knob[i].h - 18 >= 44);
                CHECK(E.choice[i].w >= E.choice[i].h - 18);
                CHECK(E.knob[i].w >= 44);
            }
            CHECK(inside(E.controls, E.area));
        }
    }

    // The demo: M11 = M2 x INV M3.
    const auto d = parse_modulators_demo("macro-op");
    REQUIRE(d);
    CHECK(d->selected == 10);
    CHECK(d->bank[10].values[at(MacroSetting::a)] == pun::engine::macro_a_of(1));
    CHECK(d->bank[10].values[at(MacroSetting::b)] == pun::engine::macro_b_of(2));
    CHECK(d->bank[10].values[at(MacroSetting::b_inv)] == 1.0f);
    // Its demo output: the result, not its Value (62%); in range.
    for (const double t : {0.0, 125.0, 250.0, 400.0}) {
        const float o = demo_modulator_output(d->bank, 10, t, 120.0);
        CHECK(o >= 0.0f);
        CHECK(o <= 1.0f);
        CHECK(o != Approx(0.62f));
    }
}

TEST_CASE("modulator editor: MACRO's A and B drive the engine and skip itself (issue #441)", "[ui][modulators][macro]")
{
    using namespace pun::ui;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 256);
    ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    const auto bank = [&](std::size_t m) { return engine.modulation().modulator(m); };
    REQUIRE(set_mod_type(model, 4, ModType::macro)); // M5
    CHECK(set_mod_ctl(model, 4, ModCtl::macro_a, 2.0f));
    CHECK(bank(4).values[at(MacroSetting::a)] == 2.0f); // M2
    // Turning up onto M5 (itself) goes on to M6; down onto it, to M4.
    CHECK(set_mod_ctl(model, 4, ModCtl::macro_a, 5.0f));
    CHECK(bank(4).values[at(MacroSetting::a)] == 6.0f);
    CHECK(set_mod_ctl(model, 4, ModCtl::macro_a, 5.0f));
    CHECK(bank(4).values[at(MacroSetting::a)] == 4.0f);
    CHECK(set_mod_ctl(model, 4, ModCtl::macro_b, 6.0f)); // B's M5: itself, from NONE: up to M6
    CHECK(bank(4).values[at(MacroSetting::b)] == 7.0f);
    // M16 at the top of A: itself goes back to M15.
    REQUIRE(set_mod_type(model, 15, ModType::macro));
    CHECK(set_mod_ctl(model, 15, ModCtl::macro_a, 16.0f));
    CHECK(bank(15).values[at(MacroSetting::a)] == 15.0f);
    // A learned value: 0..1 over the steps.
    CHECK(perform_mod_value(model, {ModAction::Kind::ctl, 4, ModCtl::macro_b}, 1.0f / 17.0f));
    CHECK(bank(4).values[at(MacroSetting::b)] == 1.0f); // KNOB
    // Op and INV are presses: the next choice, wrapping.
    CHECK(press_mod_choice(model, 4, ModCtl::macro_op));
    CHECK(bank(4).values[at(MacroSetting::op)] == 3.0f); // A/B
    ModulatorsUi ui;
    CHECK(perform_mod_action(model, ui, {ModAction::Kind::ctl, 4, ModCtl::macro_a_inv}));
    CHECK(bank(4).values[at(MacroSetting::a_inv)] == 1.0f);
}
