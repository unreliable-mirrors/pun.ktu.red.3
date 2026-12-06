// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// A modulator's GATE in the editor (issue #299, ADR 0343): its controls and
// readouts, LOW and HIGH pushing each other, the floats a STEP or MACRO on
// the threshold needs, the panel knobs and learn names, the layout, the
// demo's gated output, and the GATE tile and page in the component.

#include "Modulators.h"

#include "support/offline_render.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using Catch::Approx;
using pun::app::ModPart;
using pun::engine::GateSetting;
using pun::engine::ModType;
using pun::ui::BottomHeight;
using pun::ui::ModAction;
using pun::ui::ModCtl;
using pun::ui::Rect;
namespace e = pun::engine;
namespace u = pun::ui;

namespace {

constexpr std::size_t idx(GateSetting s) { return static_cast<std::size_t>(s); }

struct Rig {
    e::Engine engine;
    u::ViewModel model{engine, [this](const e::Command& c) { return engine.push_command(c); }};
    double now = 0.0;
    Rig() { engine.prepare(48000.0, 512); }
    void drain() { (void)pun::test::render_offline(engine, 512, {}); } // the command queue
    float gate(std::size_t m, GateSetting s) { return engine.modulation().modulator(m).values[idx(s)]; }
};

bool overlaps(const Rect& a, const Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

} // namespace

TEST_CASE("modulator gate: its controls for every type, readouts and dimming", "[ui][modulators]")
{
    Rig r;
    for (const auto t : u::mod_editor_types) {
        INFO(u::mod_type_name(t));
        REQUIRE(r.model.set_modulator(0, u::mod_type_settings(t, true)));
        const auto& s = r.model.modulators().settings[0];
        CHECK_FALSE(u::mod_gate_on(s));
        CHECK_FALSE(u::mod_gate_lines(s));
        CHECK(u::mod_ctl_dim(ModCtl::gate_low, s)); // OFF: not heard
        CHECK_FALSE(u::mod_ctl_dim(ModCtl::gate_on, s));
        // ON the first time: an on / off switch at 50%.
        REQUIRE(u::press_mod_choice(r.model, 0, ModCtl::gate_on));
        CHECK(u::mod_gate_on(s));
        CHECK(u::mod_ctl_index(ModCtl::gate_on, s) == 1);
        CHECK(u::mod_gate_lines(s) == u::ModGateLines{0.5f, 0.5f});
        CHECK_FALSE(u::mod_ctl_dim(ModCtl::gate_low, s));
        const auto text = [&](ModCtl c) { return u::mod_ctl_text(c, s, u::mod_ctl_value(c, s)); };
        CHECK(text(ModCtl::gate_low) == "50%");
        CHECK(text(ModCtl::gate_low_to) == "0%");
        CHECK(text(ModCtl::gate_high) == "50%");
        CHECK(text(ModCtl::gate_high_to) == "100%");
        CHECK(text(ModCtl::gate_smooth) == "0 MS");
        CHECK(u::mod_ctl_spec(ModCtl::gate_high_to, s).def == 100.0f); // a double-click's reset
        REQUIRE(u::set_mod_ctl(r.model, 0, ModCtl::gate_smooth, 1.0f));
        CHECK(r.gate(0, GateSetting::smooth_ms) == Approx(2000.0f));
        CHECK(text(ModCtl::gate_smooth) == "2.0 S");
        REQUIRE(u::set_mod_ctl(r.model, 0, ModCtl::gate_smooth, 0.0f));
        CHECK(r.gate(0, GateSetting::smooth_ms) == 0.0f);
        REQUIRE(u::press_mod_choice(r.model, 0, ModCtl::gate_on));
        CHECK_FALSE(u::mod_gate_on(s));
    }
    // An empty slot has no gate.
    CHECK_FALSE(u::set_mod_ctl(r.model, 5, ModCtl::gate_low, 20.0f));
    CHECK_FALSE(u::press_mod_choice(r.model, 5, ModCtl::gate_on));
    CHECK_FALSE(u::mod_knob_normal(r.model, {ModAction::Kind::ctl, 5, ModCtl::gate_low}));
}

TEST_CASE("modulator gate: LOW and HIGH push each other along, by a drag or a learned value", "[ui][modulators]")
{
    Rig r;
    REQUIRE(r.model.set_modulator(0, u::mod_type_settings(ModType::lfo, true)));
    REQUIRE(u::set_mod_ctl(r.model, 0, ModCtl::gate_low, 70.0f)); // past HIGH
    CHECK(r.gate(0, GateSetting::low) == 0.7f);
    CHECK(r.gate(0, GateSetting::high) == 0.7f);
    REQUIRE(u::set_mod_ctl(r.model, 0, ModCtl::gate_low, 30.0f)); // back: HIGH stays
    CHECK(r.gate(0, GateSetting::low) == 0.3f);
    CHECK(r.gate(0, GateSetting::high) == 0.7f);
    REQUIRE(u::set_mod_ctl(r.model, 0, ModCtl::gate_high, 10.0f)); // past LOW
    CHECK(r.gate(0, GateSetting::low) == 0.1f);
    CHECK(r.gate(0, GateSetting::high) == 0.1f);
    // A learned CC, a free or a panel knob.
    REQUIRE(u::perform_mod_value(r.model, {ModAction::Kind::ctl, 0, ModCtl::gate_low}, 1.0f));
    CHECK(r.gate(0, GateSetting::low) == 1.0f);
    CHECK(r.gate(0, GateSetting::high) == 1.0f);
    REQUIRE(u::perform_mod_value(r.model, {ModAction::Kind::ctl, 0, ModCtl::gate_high}, 0.0f));
    CHECK(r.gate(0, GateSetting::low) == 0.0f);
    CHECK(r.gate(0, GateSetting::high) == 0.0f);
    // LOW TO and HIGH TO are free of each other.
    REQUIRE(u::set_mod_ctl(r.model, 0, ModCtl::gate_low_to, 100.0f));
    REQUIRE(u::set_mod_ctl(r.model, 0, ModCtl::gate_high_to, 0.0f));
    CHECK(r.gate(0, GateSetting::low_to) == 1.0f);
    CHECK(r.gate(0, GateSetting::high_to) == 0.0f);
}

TEST_CASE("modulator gate: a STEP and a MACRO at the threshold's percent switch, at every percent", "[ui][modulators]")
{
    Rig r;
    REQUIRE(r.model.set_modulator(0, u::mod_type_settings(ModType::macro, true)));
    REQUIRE(r.model.set_modulator(1, u::mod_type_settings(ModType::step, true)));
    for (int p = 0; p <= 100; ++p) {
        INFO(p);
        r.drain();
        const auto pct = static_cast<float>(p);
        for (std::size_t m = 0; m < 2; ++m) {
            REQUIRE(u::set_mod_ctl(r.model, m, ModCtl::gate_low, pct));
            REQUIRE(u::set_mod_ctl(r.model, m, ModCtl::gate_high, pct));
        }
        REQUIRE(u::set_mod_ctl(r.model, 0, ModCtl::macro_value, pct));
        REQUIRE(u::perform_mod_value(r.model, {ModAction::Kind::step, 1, ModCtl::count, 0}, pct / 100.0f));
        const float low = r.gate(0, GateSetting::low);
        CHECK(r.engine.modulation().modulator(0).values[static_cast<std::size_t>(e::MacroSetting::value)] == low);
        CHECK(u::mod_step_value(r.model, 1, 0) == low);
        CHECK(e::gate_zone(low, low, r.gate(0, GateSetting::high)) == e::GateZone::high);
    }
    // A value between two percent lands on the one it reads.
    REQUIRE(u::set_mod_ctl(r.model, 0, ModCtl::gate_low, 62.4f));
    CHECK(r.gate(0, GateSetting::low) == 0.62f);
}

TEST_CASE("modulator gate: learn names and the panel knobs", "[ui][modulators][panel_knobs]")
{
    CHECK(u::mod_action_name({ModAction::Kind::ctl, 2, ModCtl::gate_low_to}) == "mod_m03_gate_low_to");
    CHECK(u::mod_action_name({ModAction::Kind::gate_page, 0}) == "mod_gate_page");
    CHECK(u::parse_mod_action("mod_gate_page") == ModAction{ModAction::Kind::gate_page, 0});
    CHECK(u::is_mod_value_action("mod_m03_gate_smooth"));
    CHECK_FALSE(u::is_mod_value_action("mod_m03_gate_on")); // a press: ON / OFF
    CHECK_FALSE(u::is_mod_value_action("mod_gate_page"));
    for (const auto t : u::mod_editor_types) {
        const auto p = u::mod_knob_panel(2, u::mod_type_settings(t, true), 0, 4, true);
        CHECK(p.id == "mod_m03");
        CHECK(p.controls == std::vector<std::string>{"mod_m03_type", "mod_m03_gate_on", "mod_m03_gate_low",
                                                     "mod_m03_gate_low_to", "mod_m03_gate_high", "mod_m03_gate_high_to",
                                                     "mod_m03_gate_smooth"});
        CHECK(p.kind_of(1) == u::KnobControlKind::choice(2));
        CHECK_FALSE(p.kind_of(2).stepped());
    }
    CHECK(u::mod_knob_panel(2, e::ModulatorSettings{}, 0, 0, true).controls.empty());
}

TEST_CASE("modulator gate: the tile and the page at 1280 / 1920, nothing under 44 px", "[ui][modulators]")
{
    for (const int width : {1096, 1736}) { // the tab at 1280 and 1920
        for (const auto h : {BottomHeight::normal, BottomHeight::grown}) {
            INFO("width " << width << " height " << static_cast<int>(h));
            const auto L = u::layout_modulators(width, h, 0);
            const auto G = u::layout_mod_gate_page(L.editor, h);
            CHECK(G.gate.w >= 44);
            CHECK(G.gate.h >= 44);
            CHECK(G.gate.right() <= G.area.right());
            for (const auto& t : G.types) {
                CHECK_FALSE(overlaps(G.gate, t));
                CHECK(t.w >= 44);
            }
            CHECK_FALSE(overlaps(G.gate, G.name));
            if (width == 1096) { // CLEAR's right half; its bin (the left) stays free
                CHECK(G.gate == Rect{G.clear.x + 44, G.clear.y, 44, 44});
            } else {
                CHECK_FALSE(overlaps(G.gate, G.clear));
                CHECK_FALSE(G.summary.empty());
                CHECK_FALSE(overlaps(G.gate, G.summary));
            }
            // The page: a scope, On and the five knobs.
            CHECK(G.grid.empty());
            CHECK(G.scope.w >= 100);
            const auto rows = u::mod_gate_rows();
            REQUIRE(rows.top.size() == 1);
            REQUIRE(rows.bottom.size() == G.knob.size());
            CHECK(G.choice[0].w >= 44);
            CHECK(G.choice[0].h >= 62); // its label and a 44 px tile
            for (const auto& k : G.knob) {
                CHECK(k.w >= 44);
                CHECK(k.h >= 44);
                CHECK(k.right() <= G.area.right());
                CHECK(k.bottom() <= G.area.bottom());
                CHECK_FALSE(overlaps(k, G.scope));
            }
            // The tile keeps its place for every type.
            for (const auto t : u::mod_editor_types) {
                CHECK(u::layout_mod_editor(L.editor, h, t).gate == G.gate);
            }
        }
    }
}

TEST_CASE("modulator gate: the demo's outputs are gated", "[ui][modulators]")
{
    auto s = u::mod_type_settings(ModType::macro, true);
    const auto put = [&](GateSetting g, float v) { s.values[idx(g)] = v; };
    const auto out = [&](float v) {
        s.values[static_cast<std::size_t>(e::MacroSetting::value)] = v;
        return u::demo_modulator_output(s, 0, 0.0, 120.0);
    };
    CHECK(out(0.4f) == 0.4f); // OFF
    put(GateSetting::on, 1.0f);
    CHECK(out(0.4f) == 0.0f);
    CHECK(out(0.5f) == 1.0f);
    put(GateSetting::low, 0.2f);
    put(GateSetting::high, 0.8f);
    put(GateSetting::low_to, 0.6f);
    put(GateSetting::high_to, 0.1f);
    CHECK(out(0.1f) == 0.6f);
    CHECK(out(0.4f) == 0.4f);
    CHECK(out(0.9f) == 0.1f);
    const auto d = u::parse_modulators_demo("gate");
    REQUIRE(d);
    CHECK(d->gate);
    CHECK(u::mod_gate_lines(d->bank[0]) == u::ModGateLines{0.3f, 0.7f});
    REQUIRE(u::parse_modulators_demo("gate-step"));
}

TEST_CASE("modulator gate ui: the tile opens the page and goes back for every type; taps, CLEAR, learn and assign",
          "[ui][modulators]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Rig r;
    pun::app::ModulatorsComponent tab(r.model);
    const auto frame = [&] {
        r.now += 20.0;
        tab.tick(r.model.update(r.now), r.now);
    };
    const auto tap_gate = [&] {
        tab.part_released(tab.part(ModPart::Kind::ed_gate), u::PressGesture::Release::tap, {20, 20});
        frame();
    };
    auto& tile = tab.part(ModPart::Kind::ed_gate);
    tab.setVisible(true);
    for (const int width : {1096, 1736}) {
        INFO(width);
        tab.setBounds(0, 0, width, 220);
        REQUIRE(r.model.clear_modulator(0));
        frame();
        CHECK_FALSE(tile.isVisible()); // an empty slot has no gate
        for (const auto t : u::mod_editor_types) {
            INFO(u::mod_type_name(t));
            r.drain();
            REQUIRE(u::set_mod_type(r.model, 0, t));
            frame();
            CHECK(tile.isVisible());
            CHECK_FALSE(tab.knob(ModCtl::gate_low)->isVisible());
            const auto knobs = u::mod_type_rows(t).bottom;
            const auto own = [&] {
                const auto c = knobs.front();
                return tab.knob(c) != nullptr ? tab.knob(c)->isVisible() : tab.choice(c)->isVisible();
            };
            CHECK(own());
            const auto before = tab.tab_layout().ed.knob[0];
            tap_gate();
            CHECK(tab.tab_ui().gate_open());
            CHECK_FALSE(own());
            CHECK_FALSE(tab.step_grid().isVisible());
            CHECK_FALSE(tab.scene_grid().isVisible());
            CHECK_FALSE(tab.scene_pager().isVisible());
            CHECK_FALSE(tab.knob_mode().isVisible());
            CHECK(tab.part(ModPart::Kind::scope).isVisible());
            for (const auto c : u::mod_gate_rows().bottom) {
                REQUIRE(tab.knob(c)->isVisible());
                CHECK(tab.knob(c)->getWidth() >= 44);
                CHECK(tab.knob(c)->knob_action() == u::mod_action_name({ModAction::Kind::ctl, 0, c})); // a knob's, an assign target
            }
            CHECK(tab.choice(ModCtl::gate_on)->isVisible());
            REQUIRE(tab.knob_panels().size() == 1);
            const auto panel = tab.knob_panels().front();
            REQUIRE(panel.controls.size() == 7);
            REQUIRE(panel.control_rects.size() == 7);
            for (const auto& rect : panel.control_rects) {
                CHECK_FALSE(rect.empty());
            }
            tap_gate(); // back: the type's settings in their old places
            CHECK_FALSE(tab.tab_ui().gate_open());
            CHECK(own());
            CHECK_FALSE(tab.knob(ModCtl::gate_low)->isVisible());
            CHECK(tab.tab_layout().ed.knob[0] == before);
        }
    }

    // 1280: the page's controls; a drag of Low past High moves High's knob.
    tab.setBounds(0, 0, 1096, 220);
    frame();
    tap_gate();
    tab.choice(ModCtl::gate_on)->on_change(1);
    tab.knob(ModCtl::gate_low)->on_change(80.0f);
    frame();
    CHECK(r.gate(0, GateSetting::on) == 1.0f);
    CHECK(r.gate(0, GateSetting::high) == 0.8f);
    CHECK(tab.knob(ModCtl::gate_high)->value() == Approx(80.0f));
    CHECK(tab.choice_index({ModAction::Kind::ctl, 0, ModCtl::gate_on}) == 1);
    tab.set_choice({ModAction::Kind::ctl, 0, ModCtl::gate_on}, 0); // a panel knob
    CHECK(r.gate(0, GateSetting::on) == 0.0f);

    // The TARGETS list and the page: one at a time.
    tab.part_released(tab.part(ModPart::Kind::ed_name), u::PressGesture::Release::tap, {10, 10});
    frame();
    CHECK(tab.tab_ui().targets_open());
    CHECK_FALSE(tab.knob(ModCtl::gate_low)->isVisible());
    tap_gate();
    CHECK_FALSE(tab.tab_ui().targets_open());
    CHECK(tab.knob(ModCtl::gate_low)->isVisible());

    // CLEAR armed: its check takes the tile's place, and taps while
    // assigning don't reach it.
    const auto passes = [&] {
        const auto& g = tab.tab_layout().ed.gate;
        for (const auto& p : tab.assign_pass_rects()) {
            if (p == juce::Rectangle<int>(g.x, g.y, g.w, g.h)) {
                return true;
            }
        }
        return false;
    };
    CHECK(passes());
    tab.clear_button().arm();
    frame();
    CHECK_FALSE(tile.isVisible());
    CHECK_FALSE(passes());
    tab.clear_button().reset();
    frame();
    CHECK(tile.isVisible());

    // A learned press opens and closes the page.
    e::AppAction press;
    press.name = "mod_gate_page";
    press.pressed = true;
    tab.perform({ModAction::Kind::gate_page, 0}, press);
    CHECK_FALSE(tab.tab_ui().gate_open());
    CHECK_FALSE(tab.knob(ModCtl::gate_low)->isVisible());

    // The mark: the modulator's tile draws differently with its gate ON.
    const auto look = [&] {
        frame();
        return tab.tile(0).createComponentSnapshot(tab.tile(0).getLocalBounds());
    };
    const auto off = look();
    REQUIRE(u::press_mod_choice(r.model, 0, ModCtl::gate_on));
    const auto on = look();
    int differing = 0;
    for (int y = 46; y < 60; ++y) { // the settings line
        for (int x = off.getWidth() - 38; x < off.getWidth() - 6; ++x) {
            differing += off.getPixelAt(x, y) != on.getPixelAt(x, y) ? 1 : 0;
        }
    }
    CHECK(differing > 200);
}
