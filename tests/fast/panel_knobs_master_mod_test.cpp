// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Panel knobs (issue #238, ADR 0275): MASTER's three panels (COMP, LIMIT,
// the fader with CUE MIX and the CUE level) in reading order at 220, 400 and
// 64, their areas and control rects, VIEW: SPECTRUM and the output picker;
// the modulator editor's panel id and its continuous settings per type, in
// reading order.

#include <pun/ui/master_tab.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/panel_knobs.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

namespace e = pun::engine;
namespace u = pun::ui;
using u::BottomHeight;
using u::MasterCtl;

namespace {
u::Rect grown(const u::Rect& r)
{
    return {r.x - 2, r.y - 2, r.w + 4, r.h + 4};
}

u::Rect ctl_rect(const u::MasterLayout& l, MasterCtl c)
{
    return l.ctl[static_cast<std::size_t>(c)];
}

std::vector<std::string> mod_names(std::size_t m, e::ModType type)
{
    return u::mod_knob_controls(m, u::mod_type_settings(type, true));
}
} // namespace

TEST_CASE("panel knobs master: COMP, LIMIT and the fader group in reading order at 220; areas round the sections",
          "[ui][panel_knobs][master]")
{
    const auto panels = u::master_knob_panels(1920 - 184, BottomHeight::normal, false, true);
    REQUIRE(panels.size() == 3);
    const auto l = u::layout_master(1920 - 184, BottomHeight::normal);

    const auto* comp = u::panel_by_id(panels, "master_comp");
    REQUIRE(comp != nullptr);
    CHECK_FALSE(comp->follows_track);
    CHECK(comp->controls == std::vector<std::string>{"master_comp_thresh", "master_comp_ratio", "master_comp_makeup",
                                                     "master_comp_attack", "master_comp_release"});
    REQUIRE(comp->areas.size() == 1);
    CHECK(comp->areas[0] == grown(l.section[static_cast<std::size_t>(u::MasterSection::comp)]));
    REQUIRE(comp->control_rects.size() == 5);
    CHECK(comp->control_rects[0] == ctl_rect(l, MasterCtl::comp_thresh));
    CHECK(comp->control_rects[3] == ctl_rect(l, MasterCtl::comp_attack));

    const auto* limit = u::panel_by_id(panels, "master_limit");
    REQUIRE(limit != nullptr);
    CHECK(limit->controls == std::vector<std::string>{"master_limit_ceiling", "master_limit_release"});
    CHECK(limit->areas == std::vector<u::Rect>{grown(l.section[static_cast<std::size_t>(u::MasterSection::limit)])});

    const auto* out = u::panel_by_id(panels, "master_out");
    REQUIRE(out != nullptr);
    CHECK_FALSE(out->follows_track);
    CHECK(out->controls == std::vector<std::string>{"master_level", "master_cue_mix", "master_cue_level"});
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
}

TEST_CASE("panel knobs master: at 400 Knee and Lookahead come last; at 64 as 220, the heads and folded sliders",
          "[ui][panel_knobs][master]")
{
    const int w = 1096;
    {
        const auto panels = u::master_knob_panels(w, BottomHeight::grown, false, true);
        const auto* comp = u::panel_by_id(panels, "master_comp");
        REQUIRE(comp != nullptr);
        REQUIRE(comp->controls.size() == 6);
        CHECK(comp->controls[5] == "master_comp_knee");
        const auto* limit = u::panel_by_id(panels, "master_limit");
        REQUIRE(limit != nullptr);
        CHECK(limit->controls ==
              std::vector<std::string>{"master_limit_ceiling", "master_limit_release", "master_limit_lookahead"});
    }
    {
        const auto panels = u::master_knob_panels(w, BottomHeight::folded, false, true);
        const auto l = u::layout_master(w, BottomHeight::folded);
        const auto* comp = u::panel_by_id(panels, "master_comp");
        REQUIRE(comp != nullptr);
        CHECK(comp->controls.size() == 5); // as at 220: the knobs still drive them
        CHECK(comp->areas == std::vector<u::Rect>{grown(l.comp_head)});
        for (const auto& r : comp->control_rects) {
            CHECK(r.empty()); // not shown: no tags
        }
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

TEST_CASE("panel knobs modulators: the editor's panel id and each type's continuous settings in reading order",
          "[ui][panel_knobs][modulators]")
{
    CHECK(u::mod_panel_id(0) == "mod_m01");
    CHECK(u::mod_panel_id(15) == "mod_m16");

    CHECK(mod_names(2, e::ModType::lfo) ==
          std::vector<std::string>{"mod_m03_lfo_rate", "mod_m03_lfo_phase", "mod_m03_lfo_track"});
    CHECK(mod_names(2, e::ModType::env) ==
          std::vector<std::string>{"mod_m03_env_track", "mod_m03_env_attack", "mod_m03_env_decay",
                                   "mod_m03_env_sustain", "mod_m03_env_release", "mod_m03_env_velocity"});
    CHECK(mod_names(5, e::ModType::note) ==
          std::vector<std::string>{"mod_m06_note_low", "mod_m06_note_high", "mod_m06_note_glide", "mod_m06_note_track"});
    CHECK(mod_names(6, e::ModType::random) ==
          std::vector<std::string>{"mod_m07_random_division", "mod_m07_random_seed", "mod_m07_random_smoothing",
                                   "mod_m07_random_track"});
    CHECK(mod_names(10, e::ModType::macro) ==
          std::vector<std::string>{"mod_m11_macro_value", "mod_m11_macro_smoothing"});

    // STEP: the steps up to its count (the grid, from the top row), then Glide.
    {
        auto s = u::mod_type_settings(e::ModType::step, true);
        const auto n = u::step_count_of(s);
        const auto names = u::mod_knob_controls(8, s);
        REQUIRE(names.size() == n + 1);
        CHECK(names.front() == "mod_m09_step_v01");
        CHECK(names[n - 1] == (n == 16 ? "mod_m09_step_v16" : (n == 8 ? "mod_m09_step_v08" : "mod_m09_step_v04")));
        CHECK(names.back() == "mod_m09_step_glide");
    }

    // Every name is a value action; an empty slot has none.
    for (const auto t : u::mod_editor_types) {
        for (const auto& n : u::mod_knob_controls(0, u::mod_type_settings(t, true))) {
            CHECK(u::is_mod_value_action(n));
        }
    }
    CHECK(u::mod_knob_controls(0, e::ModulatorSettings{}).empty());
    CHECK(u::mod_knob_controls(e::modulator_count, u::mod_type_settings(e::ModType::lfo, true)).empty());
}
