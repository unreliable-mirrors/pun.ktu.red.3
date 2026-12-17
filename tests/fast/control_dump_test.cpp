// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The controls' dump (issue #377, ADR 0407): every control the UI models
// show is in it, with the models' ranges, defaults and readouts.

#include <pun/engine/midi_fx.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/ui/control_dump.hpp>
#include <pun/ui/master_tab.hpp>
#include <pun/ui/midi_fx_row.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/track_fx.hpp>
#include <pun/ui/visuals.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace {

using pun::ui::DumpedControl;

const std::vector<DumpedControl>& dump()
{
    static const auto controls = pun::ui::dump_controls();
    return controls;
}

// The control as a new one has it (no `when`).
const DumpedControl* find(std::string_view area, std::string_view name)
{
    const auto& all = dump();
    const auto it = std::find_if(all.begin(), all.end(), [&](const DumpedControl& c) {
        return c.area() == area && c.name == name && c.when.empty();
    });
    return it == all.end() ? nullptr : &*it;
}

const DumpedControl* find_when(std::string_view area, std::string_view name, std::string_view control,
                               std::string_view choice)
{
    const auto& all = dump();
    const auto it = std::find_if(all.begin(), all.end(), [&](const DumpedControl& c) {
        return c.area() == area && c.name == name && c.when.size() == 1 && c.when[0].first == control &&
               c.when[0].second == choice;
    });
    return it == all.end() ? nullptr : &*it;
}

bool has(std::string_view area, std::string_view name)
{
    return find(area, name) != nullptr;
}

} // namespace

TEST_CASE("control dump: every TRACK FX, MIDI FX and modulator control is in it", "[ui][control_dump]")
{
    for (const auto type : pun::ui::track_fx_addable) {
        const std::string area = "TRACK FX/" + pun::ui::track_fx_name(type);
        for (const auto& spec : pun::ui::track_fx_controls(type)) {
            INFO(area << " " << spec.label);
            const auto* c = find(area, spec.label);
            REQUIRE(c != nullptr);
            CHECK(c->key == spec.key);
            CHECK(c->level == (spec.second && !spec.also_220 ? "400" : ""));
        }
    }
    for (std::size_t i = 0; i < pun::ui::end_ctl_count; ++i) {
        const auto ctl = static_cast<pun::ui::EndCtl>(i);
        const auto label = pun::ui::end_ctl_label(ctl);
        INFO(label);
        CHECK(has(ctl < pun::ui::EndCtl::level ? "TRACK FX/CHANNEL/COMP" : "TRACK FX/CHANNEL", label));
    }
    for (const auto type : pun::ui::midi_fx_addable) {
        const std::string area = "MIDI FX/" + pun::ui::midi_fx_name(type);
        for (const auto& spec : pun::ui::midi_fx_controls(type)) {
            INFO(area << " " << spec.label);
            CHECK(has(area, spec.label));
        }
    }
    const auto check_rows = [](const std::string& area, pun::ui::ModCtlRows rows) {
        for (const auto row : {rows.top, rows.bottom}) {
            for (const auto ctl : row) {
                INFO(area << " " << pun::ui::mod_ctl_label(ctl));
                CHECK(has(area, pun::ui::mod_ctl_label(ctl)));
            }
        }
    };
    for (const auto type : pun::ui::mod_editor_types) {
        check_rows("MODULATORS/" + std::string(pun::ui::mod_type_name(type)), pun::ui::mod_type_rows(type));
    }
    check_rows("MODULATORS/GATE", pun::ui::mod_gate_rows());
}

// Issue #379: the rows above are the tables the dump is read from, so a
// control the editor draws outside them (MACRO's Knob, SCENE's Default) passes
// unseen. The panel knobs' list (mod_knob_panel) is the other record of every
// control the editor shows, kept by its own tests: each of its controls is in
// the dump too. Not checked: the type squares (the header, one per type) and
// the grids' cells (STEP's steps, SCENE's bars), values rather than controls.
TEST_CASE("control dump: every control the modulator panels' knobs reach is in it", "[ui][control_dump]")
{
    using K = pun::ui::ModAction::Kind;
    const auto check_panel = [](const std::string& area, const pun::ui::KnobPanel& panel) {
        REQUIRE(!panel.controls.empty());
        for (const auto& name : panel.controls) {
            INFO(area << " " << name);
            const auto action = pun::ui::parse_mod_action(name);
            REQUIRE(action);
            std::string key;
            switch (action->kind) {
            case K::type:
            case K::step:
            case K::scene: continue;
            case K::ctl: key = pun::ui::mod_ctl_key(action->ctl); break;
            case K::pickup: key = "macro_pickup"; break;
            default: FAIL("a panel control the dump doesn't know how to find"); break;
            }
            const auto it = std::find_if(dump().begin(), dump().end(), [&](const DumpedControl& c) {
                return c.area() == area && c.key == key && c.when.empty();
            });
            CHECK(it != dump().end());
        }
    };
    for (const auto type : pun::ui::mod_editor_types) {
        const auto s = pun::engine::default_modulator_settings(type);
        check_panel("MODULATORS/" + std::string(pun::ui::mod_type_name(type)), pun::ui::mod_knob_panel(0, s, 0, 4));
    }
    check_panel("MODULATORS/GATE",
                pun::ui::mod_knob_panel(0, pun::engine::default_modulator_settings(pun::engine::ModType::lfo), 0, 0,
                                        true));

    const auto* knob = find("MODULATORS/MACRO", "Knob");
    REQUIRE(knob != nullptr);
    CHECK(knob->key == "macro_pickup");
    CHECK(knob->choices == std::vector<std::string>{"PICKUP", "JUMP"});
    CHECK(knob->default_text == "PICKUP");
    const auto* scene_default = find("MODULATORS/SCENE", "Default");
    REQUIRE(scene_default != nullptr);
    CHECK(scene_default->key == "scene_default");
    CHECK(scene_default->kind == "knob");
    CHECK(scene_default->range->unit == "%");
}

// Issue #379: the VIS strip draws its parts from VisPart, not a table of
// controls: every part is named here (a new one fails until it is), and each
// that is a control is in the dump.
TEST_CASE("control dump: every part of the VIS strip is in it", "[ui][control_dump]")
{
    namespace vis = pun::ui::visuals;
    using P = vis::VisPart;
    const std::vector<std::pair<P, std::string_view>> parts{
        {P::label, ""},          {P::gif_prev, "GIF"},       {P::gif, "GIF"},
        {P::gif_next, "GIF"},    {P::look_1bit, "LOOK"},     {P::look_crt, "LOOK"},
        {P::look_block, "LOOK"}, {P::rate_half, "RATE"},     {P::rate_one, "RATE"},
        {P::rate_two, "RATE"},   {P::intensity, "Intensity"}, {P::colour_track, "COLOUR"},
        {P::colour_mono, "COLOUR"}, {P::colour_palette, "COLOUR"}, {P::calm, "CALM"},
        {P::on, "ON"},           {P::done, ""},
    };
    for (std::size_t i = 0; i < vis::vis_part_count; ++i) {
        const auto part = static_cast<P>(i);
        INFO("VisPart " << i);
        const auto it = std::find_if(parts.begin(), parts.end(), [&](const auto& p) { return p.first == part; });
        REQUIRE(it != parts.end());
        if (!it->second.empty()) {
            CHECK(has("VISUALS", it->second));
        }
    }
    const auto* gif = find("VISUALS", "GIF");
    REQUIRE(gif != nullptr);
    CHECK(gif->kind == "choice");
    CHECK(gif->choices.size() == static_cast<std::size_t>(vis::default_slots));
    CHECK(gif->choices.front() == "GIF 01");
    CHECK(gif->default_text == "GIF 01");
    CHECK(has("VISUALS", vis::load_gif_word));
}

TEST_CASE("control dump: every MASTER and SHAPE control is in it", "[ui][control_dump]")
{
    const auto in_master = [](std::string_view name) {
        return std::any_of(dump().begin(), dump().end(), [&](const DumpedControl& c) {
            return c.path.size() == 2 && c.path[0] == "MASTER" && c.name == name;
        });
    };
    for (std::size_t i = 0; i < pun::ui::master_ctl_count; ++i) {
        const auto label = pun::ui::master_ctl_label(static_cast<pun::ui::MasterCtl>(i));
        INFO(label);
        CHECK(in_master(label));
    }
    for (std::size_t i = 0; i < pun::ui::master_switch_count; ++i) {
        const auto sw = static_cast<pun::ui::MasterSwitch>(i);
        if (!pun::ui::is_master_on_square(sw)) {
            INFO(pun::ui::master_switch_label(sw));
            CHECK(in_master(pun::ui::master_switch_label(sw)));
        }
    }
    CHECK(has("MASTER/COMP", "ON"));
    CHECK(has("MASTER/LIMIT", "ON"));
    // Every SHAPE control (SPEECH's are a SPEECH sound's), by its learn name.
    for (std::size_t i = 0; i < pun::ui::shape_ctl_count; ++i) {
        const auto ctl = static_cast<pun::ui::ShapeCtl>(i);
        const auto key = pun::ui::shape_action_name(ctl);
        INFO(key);
        const auto it = std::find_if(dump().begin(), dump().end(), [&](const DumpedControl& c) {
            return c.key == key && c.when.empty() && (c.path[0] == "SHAPE" || c.path[0] == "SPEECH");
        });
        REQUIRE(it != dump().end());
        CHECK(!it->name.empty());
    }
}

TEST_CASE("control dump: ranges, defaults and readouts are the models'", "[ui][control_dump]")
{
    using Catch::Matchers::WithinAbs;
    // DELAY's FDBK 0-95 %, 35 % (issue #220).
    const auto* fdbk = find("TRACK FX/DELAY", "Fdbk");
    REQUIRE(fdbk != nullptr);
    CHECK(fdbk->kind == "knob");
    REQUIRE(fdbk->range);
    CHECK(fdbk->range->min == 0.0f);
    CHECK(fdbk->range->max == 95.0f);
    CHECK(fdbk->range->unit == "%");
    CHECK(fdbk->range->min_text == "0%");
    CHECK(fdbk->range->max_text == "95%");
    REQUIRE(fdbk->default_value);
    CHECK(*fdbk->default_value == 35.0f);
    CHECK(fdbk->default_text == "35%");
    // DELAY's Mix: 30 %, without float noise.
    const auto* mix = find("TRACK FX/DELAY", "Mix");
    REQUIRE(mix != nullptr);
    CHECK(*mix->default_value == 30.0f);
    // A choice, second-level.
    const auto* tail = find("TRACK FX/DELAY", "Tail on Stop");
    REQUIRE(tail != nullptr);
    CHECK(tail->kind == "switch");
    CHECK(tail->level == "400");
    CHECK(tail->default_text == "ON");
    // Rate's range changes with Rate Mode: its variants.
    const auto* rate = find("TRACK FX/DELAY", "Rate");
    REQUIRE(rate != nullptr);
    CHECK(rate->default_text == "1/8D");
    const auto* rate_free = find_when("TRACK FX/DELAY", "Rate", "Rate Mode", "FREE");
    REQUIRE(rate_free != nullptr);
    CHECK(rate_free->range->min == 1.0f);
    CHECK(rate_free->range->max == 2000.0f);
    CHECK(rate_free->default_text == "375MS");
    const auto* trem_free = find_when("TRACK FX/TREMOLO", "Rate", "Rate Mode", "FREE");
    REQUIRE(trem_free != nullptr);
    CHECK(trem_free->default_text == "4.00HZ");
    CHECK(find_when("TRACK FX/TREMOLO", "Rate", "Rate Mode", "MOD") != nullptr);
    CHECK(find_when("TRACK FX/DELAY", "Rate", "Rate Mode", "MOD") == nullptr); // DELAY has no MOD
    // The channel end: Knee only at 400.
    const auto* knee = find("TRACK FX/CHANNEL/COMP", "Knee");
    REQUIRE(knee != nullptr);
    CHECK(knee->level == "400");
    CHECK(find("TRACK FX/CHANNEL", "Pan")->default_text == "C");
    // MASTER: a fresh engine's (the limiter ON, 0092).
    CHECK(find("MASTER/LIMIT", "ON")->default_text == "ON");
    CHECK(find("MASTER/COMP", "ON")->default_text == "OFF");
    const auto* ceiling = find("MASTER/LIMIT", "Ceiling");
    REQUIRE(ceiling != nullptr);
    CHECK_THAT(*ceiling->default_value, WithinAbs(-0.3, 1e-6));
    CHECK(ceiling->default_text == "-0.3");
    CHECK(find("MASTER/CUE", "Cue Mix")->default_text == "M30/C70");
    // MODULATORS: the LFO's Rate synced, and in FREE.
    const auto* lfo_rate = find("MODULATORS/LFO", "Rate");
    REQUIRE(lfo_rate != nullptr);
    CHECK(lfo_rate->default_text == "1 BAR");
    const auto* lfo_free = find_when("MODULATORS/LFO", "Rate", "Rate Mode", "FREE");
    REQUIRE(lfo_free != nullptr);
    CHECK(lfo_free->range->min_text == "0.01 HZ");
    // MIDI FX, SHAPE, SPEECH.
    CHECK(find("MIDI FX/ARP", "Mode")->choices.front() == "UP");
    CHECK(find("SHAPE/ENVELOPES/AMP", "Attack") != nullptr);
    CHECK(find("SHAPE/ENVELOPES/FILTER", "Attack") != nullptr);
    const auto* speech_mode = find("SPEECH", "Mode");
    REQUIRE(speech_mode != nullptr);
    CHECK(speech_mode->choices == std::vector<std::string>{"TUNE", "ROBOT", "WORLD"}); // issue #420
    const auto* bars = find_when("SHAPE/TIME", "Bars", "Time", "BARS");
    CHECK(bars != nullptr); // TIME's value is named for its mode
}

TEST_CASE("control dump: the JSON is sorted by area, stable and escaped", "[ui][control_dump]")
{
    const auto& all = dump();
    REQUIRE(all.size() > 200);
    for (std::size_t i = 1; i < all.size(); ++i) {
        CHECK(all[i - 1].area() <= all[i].area());
    }
    const auto json = pun::ui::controls_json(all, "pun.ktu.red/3", "1.2.3");
    CHECK(json.starts_with("{\n  \"app\": \"pun.ktu.red/3\",\n  \"version\": \"1.2.3\",\n  \"format\": 1,"));
    CHECK(json.ends_with("\n  ]\n}\n"));
    CHECK(json.find("\"name\": \"Fdbk\"") != std::string::npos);
    CHECK(json.find("\"display\": {\"min\": \"0%\", \"max\": \"95%\"}") != std::string::npos);
    CHECK(json.find('\r') == std::string::npos);
    // The same twice (a diff between versions shows only what changed).
    CHECK(pun::ui::controls_json(pun::ui::dump_controls(), "pun.ktu.red/3", "1.2.3") == json);

    DumpedControl odd;
    odd.path = {"A"};
    odd.name = "say \"hi\"\\\n";
    odd.kind = "button";
    const auto escaped = pun::ui::controls_json({odd}, "x", "y");
    CHECK(escaped.find(R"("name": "say \"hi\"\\\n")") != std::string::npos);
}
