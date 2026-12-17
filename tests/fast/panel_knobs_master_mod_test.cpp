// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Panel knobs (issue #238, ADR 0275): MASTER's three panels (COMP, LIMIT,
// the fader with CUE MIX and the CUE level) in reading order at 220, 400 and
// 64, their areas and control rects, VIEW: SPECTRUM and the output picker;
// the modulator editor's panel id and its settings per type, in reading
// order. Issue #242 (ADR 0279): with their choices and switches (MASTER's
// ON squares, AUTO and TP; the editor's type, its choices, MACRO's Knob).

#include <pun/ui/master_tab.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/panel_knobs.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

namespace e = pun::engine;
namespace u = pun::ui;
using u::BottomHeight;
using u::KnobControlKind;
using u::MasterCtl;
using u::MasterSwitch;

namespace {
u::Rect grown(const u::Rect& r)
{
    return {r.x - 2, r.y - 2, r.w + 4, r.h + 4};
}

u::Rect ctl_rect(const u::MasterLayout& l, MasterCtl c)
{
    return l.ctl[static_cast<std::size_t>(c)];
}

u::Rect sw_rect(const u::MasterLayout& l, MasterSwitch s)
{
    return l.sw[static_cast<std::size_t>(s)];
}

// An ON square: its head's left 44 px.
u::Rect on_square(const u::Rect& head)
{
    return {head.x, head.y, 44, head.h};
}

std::vector<std::string> mod_names(std::size_t m, e::ModType type)
{
    return u::mod_knob_panel(m, u::mod_type_settings(type, true)).controls;
}

std::vector<KnobControlKind> kinds_of(const u::KnobPanel& p)
{
    std::vector<KnobControlKind> out;
    for (std::size_t i = 0; i < p.controls.size(); ++i) {
        out.push_back(p.kind_of(i));
    }
    return out;
}
} // namespace

TEST_CASE("panel knobs master: COMP, LIMIT and the fader group in reading order at 220; areas round the sections",
          "[ui][panel_knobs][master]")
{
    const auto panels = u::master_knob_panels(1920 - 184, BottomHeight::normal, false, true);
    REQUIRE(panels.size() == 3);
    const auto l = u::layout_master(1920 - 184, BottomHeight::normal);
    const auto sw = KnobControlKind::toggle();
    const KnobControlKind knob{};

    // Issue #242: the head's ON first, AUTO after Release (its row's right).
    const auto* comp = u::panel_by_id(panels, "master_comp");
    REQUIRE(comp != nullptr);
    CHECK_FALSE(comp->follows_track);
    CHECK(comp->controls == std::vector<std::string>{"master_comp_on", "master_comp_thresh", "master_comp_ratio",
                                                     "master_comp_makeup", "master_comp_attack", "master_comp_release",
                                                     "master_comp_auto"});
    CHECK(kinds_of(*comp) == std::vector<KnobControlKind>{sw, knob, knob, knob, knob, knob, sw});
    REQUIRE(comp->areas.size() == 1);
    CHECK(comp->areas[0] == grown(l.section[static_cast<std::size_t>(u::MasterSection::comp)]));
    REQUIRE(comp->control_rects.size() == 7);
    CHECK(comp->control_rects[0] == on_square(l.comp_head));
    CHECK(comp->control_rects[1] == ctl_rect(l, MasterCtl::comp_thresh));
    CHECK(comp->control_rects[4] == ctl_rect(l, MasterCtl::comp_attack));
    CHECK(comp->control_rects[6] == sw_rect(l, MasterSwitch::comp_auto));

    const auto* limit = u::panel_by_id(panels, "master_limit");
    REQUIRE(limit != nullptr);
    CHECK(limit->controls ==
          std::vector<std::string>{"master_limit_on", "master_limit_ceiling", "master_limit_release"});
    CHECK(kinds_of(*limit) == std::vector<KnobControlKind>{sw, knob, knob});
    CHECK(limit->areas == std::vector<u::Rect>{grown(l.section[static_cast<std::size_t>(u::MasterSection::limit)])});
    REQUIRE(limit->control_rects.size() == 3);
    CHECK(limit->control_rects[0] == on_square(l.limit_head));

    // The fader group has no choices of its own.
    const auto* out = u::panel_by_id(panels, "master_out");
    REQUIRE(out != nullptr);
    CHECK_FALSE(out->follows_track);
    CHECK(out->controls == std::vector<std::string>{"master_level", "master_cue_mix", "master_cue_level"});
    CHECK(kinds_of(*out) == std::vector<KnobControlKind>{knob, knob, knob});
    REQUIRE(out->areas.size() == 2); // the fader's section; CUE MIX and the CUE level
    CHECK(out->areas[0] == grown(l.section[static_cast<std::size_t>(u::MasterSection::out)]));
    const auto mix = ctl_rect(l, MasterCtl::cue_mix);
    const auto lvl = ctl_rect(l, MasterCtl::cue_level);
    CHECK(out->areas[1] == grown(u::Rect{mix.x, mix.y, lvl.right() - mix.x, mix.h}));
    CHECK(out->control_rects ==
          std::vector<u::Rect>{ctl_rect(l, MasterCtl::level), mix, lvl}); // the click's level isn't one

    // A tap point in each panel finds it; the outputs between are no panel's.
    CHECK(u::panel_at(panels, comp->areas[0].x + 50, comp->areas[0].y + 10)->id == "master_comp");
    CHECK(u::panel_at(panels, l.main_out.x + 10, l.main_out.y + 10) == nullptr);
    CHECK(u::panel_at(panels, mix.x + 5, mix.y + 100)->id == "master_out");

    // No panel lists the click's switches, VIEW, CLIP or ALL TO MAIN.
    for (const auto& p : panels) {
        for (const auto& c : p.controls) {
            CHECK(c != "master_click_on");
            CHECK(c != "master_click_route");
            CHECK(c != "master_count_in");
            CHECK(c != "master_view");
            CHECK(c != "master_clip");
            CHECK(c != "master_cue_clear");
        }
    }
}

TEST_CASE("panel knobs master: at 400 Knee, Lookahead and TP come last; at 64 as 220, the heads and folded sliders",
          "[ui][panel_knobs][master]")
{
    const int w = 1096;
    const auto sw = KnobControlKind::toggle();
    const KnobControlKind knob{};
    {
        const auto panels = u::master_knob_panels(w, BottomHeight::grown, false, true);
        const auto l = u::layout_master(w, BottomHeight::grown);
        const auto* comp = u::panel_by_id(panels, "master_comp");
        REQUIRE(comp != nullptr);
        REQUIRE(comp->controls.size() == 8);
        CHECK(comp->controls[0] == "master_comp_on");
        CHECK(comp->controls[6] == "master_comp_auto");
        CHECK(comp->controls[7] == "master_comp_knee");
        const auto* limit = u::panel_by_id(panels, "master_limit");
        REQUIRE(limit != nullptr);
        CHECK(limit->controls == std::vector<std::string>{"master_limit_on", "master_limit_ceiling",
                                                          "master_limit_release", "master_limit_lookahead",
                                                          "master_limit_tp"});
        CHECK(kinds_of(*limit) == std::vector<KnobControlKind>{sw, knob, knob, knob, sw});
        REQUIRE(limit->control_rects.size() == 5);
        CHECK(limit->control_rects[4] == sw_rect(l, MasterSwitch::limit_tp));
    }
    {
        const auto panels = u::master_knob_panels(w, BottomHeight::folded, false, true);
        const auto l = u::layout_master(w, BottomHeight::folded);
        const auto* comp = u::panel_by_id(panels, "master_comp");
        REQUIRE(comp != nullptr);
        CHECK(comp->controls.size() == 7); // as at 220: the knobs still drive them
        CHECK(comp->areas == std::vector<u::Rect>{grown(l.comp_head)});
        REQUIRE(comp->control_rects.size() == 7);
        // The folded head shows its ON square (a tag there); the rest don't show.
        CHECK(comp->control_rects[0] == on_square(l.comp_head));
        for (std::size_t i = 1; i < comp->control_rects.size(); ++i) {
            CHECK(comp->control_rects[i].empty());
        }
        const auto* limit = u::panel_by_id(panels, "master_limit");
        REQUIRE(limit != nullptr);
        CHECK(limit->controls.size() == 3);
        CHECK(limit->control_rects[0] == on_square(l.limit_head));
        const auto* out = u::panel_by_id(panels, "master_out");
        REQUIRE(out != nullptr);
        CHECK(out->controls.size() == 3);
        REQUIRE(out->areas.size() == 2);
        CHECK(out->areas[1] == grown(ctl_rect(l, MasterCtl::cue_mix)));
        REQUIRE(out->control_rects.size() == 3);
        CHECK(out->control_rects[0] == ctl_rect(l, MasterCtl::level));
        CHECK(out->control_rects[1] == ctl_rect(l, MasterCtl::cue_mix));
        CHECK(out->control_rects[2].empty());
    }
}

TEST_CASE("panel knobs master: VIEW SPECTRUM keeps the fader's area, CUE MIX and level on knobs without rects; "
          "the picker hides all areas",
          "[ui][panel_knobs][master]")
{
    const int w = 1920 - 184;
    const auto l = u::layout_master(w, BottomHeight::normal);
    {
        const auto panels = u::master_knob_panels(w, BottomHeight::normal, true, true);
        const auto* out = u::panel_by_id(panels, "master_out");
        REQUIRE(out != nullptr);
        CHECK(out->controls.size() == 3);
        CHECK(out->areas == std::vector<u::Rect>{grown(l.section[static_cast<std::size_t>(u::MasterSection::out)])});
        REQUIRE(out->control_rects.size() == 3);
        CHECK_FALSE(out->control_rects[0].empty());
        CHECK(out->control_rects[1].empty());
        CHECK(out->control_rects[2].empty());
        // COMP's switches stay shown.
        const auto* comp = u::panel_by_id(panels, "master_comp");
        REQUIRE(comp != nullptr);
        CHECK(comp->control_rects.front() == on_square(l.comp_head));
        CHECK(comp->control_rects.back() == sw_rect(l, MasterSwitch::comp_auto));
    }
    {
        const auto panels = u::master_knob_panels(w, BottomHeight::normal, false, false);
        REQUIRE(panels.size() == 3);
        for (const auto& p : panels) {
            CHECK_FALSE(p.controls.empty());
            CHECK(p.areas.empty());
            CHECK(p.control_rects.empty());
        }
    }
}

TEST_CASE("panel knobs modulators: the editor's panel id and each type's controls in reading order",
          "[ui][panel_knobs][modulators]")
{
    CHECK(u::mod_panel_id(0) == "mod_m01");
    CHECK(u::mod_panel_id(15) == "mod_m16");

    // Issue #242: the type squares first (the header), then the top row's
    // choices (and ENV's Track), then the row below.
    CHECK(mod_names(2, e::ModType::lfo) ==
          std::vector<std::string>{"mod_m03_type", "mod_m03_lfo_shape", "mod_m03_lfo_rate_mode", "mod_m03_lfo_feel",
                                   "mod_m03_lfo_retrigger", "mod_m03_lfo_rate", "mod_m03_lfo_phase",
                                   "mod_m03_lfo_track"});
    CHECK(mod_names(2, e::ModType::env) ==
          std::vector<std::string>{"mod_m03_type", "mod_m03_env_mode", "mod_m03_env_trigger", "mod_m03_env_every",
                                   "mod_m03_env_track", "mod_m03_env_attack", "mod_m03_env_decay",
                                   "mod_m03_env_sustain", "mod_m03_env_release", "mod_m03_env_velocity"});
    CHECK(mod_names(5, e::ModType::note) ==
          std::vector<std::string>{"mod_m06_type", "mod_m06_note_source", "mod_m06_note_release", "mod_m06_note_low",
                                   "mod_m06_note_high", "mod_m06_note_glide", "mod_m06_note_track"});
    CHECK(mod_names(6, e::ModType::random) ==
          std::vector<std::string>{"mod_m07_type", "mod_m07_random_trigger", "mod_m07_random_division",
                                   "mod_m07_random_seed", "mod_m07_random_smoothing", "mod_m07_random_track"});
    // MACRO: its inputs and Op on top (issue #441), Value, Smooth, then its
    // Knob choice (PICKUP / JUMP).
    CHECK(mod_names(10, e::ModType::macro) ==
          std::vector<std::string>{"mod_m11_type", "mod_m11_macro_a", "mod_m11_macro_a_inv", "mod_m11_macro_op",
                                   "mod_m11_macro_b", "mod_m11_macro_b_inv", "mod_m11_macro_value",
                                   "mod_m11_macro_smoothing", "mod_m11_macro_pickup"});

    // The kinds: the type a choice of 7 (SCENE the seventh, issue #259); each
    // choice of its options; knobs continuous.
    {
        const auto p = u::mod_knob_panel(2, u::mod_type_settings(e::ModType::lfo, true));
        CHECK(p.id == "mod_m03");
        CHECK_FALSE(p.follows_track);
        CHECK(p.areas.empty());
        CHECK(kinds_of(p) == std::vector<KnobControlKind>{KnobControlKind::choice(7), KnobControlKind::choice(5),
                                                          KnobControlKind::choice(2), KnobControlKind::choice(3),
                                                          KnobControlKind::choice(3), KnobControlKind{},
                                                          KnobControlKind{}, KnobControlKind{}});
        const auto m = u::mod_knob_panel(10, u::mod_type_settings(e::ModType::macro, true));
        CHECK(m.kind_of(1) == KnobControlKind{});           // A: a knob (issue #441)
        CHECK(m.kind_of(3) == KnobControlKind::choice(6)); // Op
        CHECK(m.kind_of(8) == KnobControlKind::choice(2)); // PICKUP / JUMP: a choice, not a switch
    }

    // STEP: Count, Length and Feel (issue #285), the steps up to its count
    // (the grid, from the top row), then Glide and Retrig.
    {
        auto s = u::mod_type_settings(e::ModType::step, true);
        const auto n = u::step_count_of(s);
        const auto p = u::mod_knob_panel(8, s);
        const auto& names = p.controls;
        REQUIRE(names.size() == n + 6);
        CHECK(names[0] == "mod_m09_type");
        CHECK(names[1] == "mod_m09_step_count");
        CHECK(names[2] == "mod_m09_step_length");
        CHECK(names[3] == "mod_m09_step_feel");
        CHECK(names[4] == "mod_m09_step_v01");
        CHECK(names[n + 3] == (n == 16 ? "mod_m09_step_v16" : (n == 8 ? "mod_m09_step_v08" : "mod_m09_step_v04")));
        CHECK(names[n + 4] == "mod_m09_step_glide");
        CHECK(names[n + 5] == "mod_m09_step_retrigger");
        CHECK(p.kind_of(1) == KnobControlKind::choice(6)); // 3 4 6 8 12 16
        CHECK(p.kind_of(2) == KnobControlKind::choice(5));
        CHECK(p.kind_of(3) == KnobControlKind::choice(3)); // STRAIGHT TRIPLET DOTTED
        CHECK_FALSE(p.kind_of(4).stepped());
        CHECK(p.kind_of(n + 5) == KnobControlKind::choice(2));
        // Another count: the list recomputed (Glide and Retrig move with the
        // steps; the type and Count keep their knobs).
        s.values[static_cast<std::size_t>(e::StepSetting::count)] = 0.0f; // 4 steps
        const auto four = u::mod_knob_panel(8, s);
        REQUIRE(four.controls.size() == 4 + 6);
        CHECK(four.controls[8] == "mod_m09_step_glide");
        CHECK(four.controls[0] == names[0]);
        CHECK(four.controls[1] == names[1]);
    }

    // Every name parses; continuous ones are value actions, stepped ones
    // aren't. An empty slot has none.
    for (const auto t : u::mod_editor_types) {
        const auto p = u::mod_knob_panel(0, u::mod_type_settings(t, true));
        for (std::size_t i = 0; i < p.controls.size(); ++i) {
            CHECK(u::parse_mod_action(p.controls[i]).has_value());
            CHECK(u::is_mod_value_action(p.controls[i]) == !p.kind_of(i).stepped());
        }
    }
    CHECK(u::mod_knob_panel(0, e::ModulatorSettings{}).controls.empty());
    CHECK(u::mod_knob_panel(e::modulator_count, u::mod_type_settings(e::ModType::lfo, true)).controls.empty());

    // The type's action round-trips; a learned press does nothing.
    const auto a = u::parse_mod_action("mod_m03_type");
    REQUIRE(a);
    CHECK(a->kind == u::ModAction::Kind::type);
    CHECK(a->modulator == 2);
    CHECK(u::mod_action_name(*a) == "mod_m03_type");
}
