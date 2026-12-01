// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SCENE in the modulator editor (issue #259, ADR 0303) through a real
// window's peer at 1280 x 220, on the "scene" demo (M13 a SCENE over 10
// scenes): the seventh type square; the grid (DEFAULT, then 7 scenes a
// page); a tap sets a bar, a drag paints, a double-click unsets; PAGE
// turns; the page follows the current scene; learn picks the bars, Default
// and PAGE; the panel knobs' list and rects; a type change drops the
// values; nothing takes the keyboard focus. And the same wiring without a
// desktop window.

#include "Modulators.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using Catch::Approx;
using pun::app::ModulatorsComponent;
using pun::engine::ModType;
using pun::engine::SceneModSetting;
using pun::ui::ModCtl;

namespace {

constexpr std::size_t m13 = 12;

} // namespace

TEST_CASE("scene modulator editor ui: the grid tapped, dragged, double-clicked and paged through a real window; no focus",
          "[ui][modulators][scene][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 256);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    auto demo = pun::ui::parse_modulators_demo("scene");
    REQUIRE(demo);
    pun::ui::demo_modulators_setup(model, *demo);
    demo->scene_now.reset(); // no current scene until the overlay below sets one
    model.set_modulators_overlay(
        [&](pun::ui::ViewModel::ModulatorsView& v, double) { pun::ui::demo_scene_overlay(v, model.scenes(), *demo); });

    juce::Component window; // at most 220 px tall (see the MASTER tab's test)
    ModulatorsComponent tab(model);
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    window.setBounds(area.getX(), area.getY(), 1096, 220);
    tab.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(tab);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    std::string touched;
    tab.on_knob_touch = [&](const std::string& a) { touched = a; };

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        tab.tick(model.update(now), now);
    };
    frame();
    tab.show_demo(*demo);
    frame();

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, juce::ModifierKeys mods) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto down = juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier);
    auto& grid = tab.scene_grid();
    auto& pager = tab.scene_pager();
    const auto in_window = [&](juce::Component& c, int x, int y) { return window.getLocalPoint(&c, juce::Point<int>(x, y)); };
    const auto click = [&](juce::Component& c, int x, int y) {
        time += 1000; // apart: never a double-click with the click before
        mouse(in_window(c, x, y), down);
        mouse(in_window(c, x, y), juce::ModifierKeys());
        frame();
    };
    const auto scene_id = [&](std::size_t pos) { return model.scenes().scenes[pos].id; };
    const auto value = [&](std::size_t pos) { return engine.modulator_scene_value(m13, scene_id(pos)); };

    // M13: SCENE; its square lit, the seventh; the grid and PAGE over
    // Smooth; Default has no tile (it is the grid's DEFAULT bar).
    REQUIRE(tab.tab_ui().selected() == m13);
    auto& square = tab.type_button(6);
    REQUIRE(square.isShowing());
    CHECK(square.text() == "SCENE");
    CHECK(square.getWidth() >= 44);
    CHECK(square.getRight() <= tab.clear_button().getX());
    REQUIRE(grid.isShowing());
    CHECK_FALSE(grid.getWantsKeyboardFocus());
    CHECK(grid.getBottom() <= 220);
    CHECK(pager.isShowing());
    CHECK(tab.knob(ModCtl::scene_smooth)->isShowing());
    CHECK_FALSE(tab.knob(ModCtl::scene_default)->isVisible());
    CHECK_FALSE(tab.step_grid().isVisible());
    // DEFAULT and 7 scenes a page; no current scene: DEFAULT lit.
    const auto& g = grid.grid();
    REQUIRE(g.fit == 8);
    REQUIRE(grid.scenes_shown() == 7);
    CHECK(g.bar[1].w >= 44);
    CHECK(grid.shown(0).number == "01");
    CHECK(grid.shown(0).name == "INTRO");
    CHECK(grid.shown(2).value.value_or(-1.0f) == Approx(0.9f));
    CHECK_FALSE(grid.shown(3).value); // 04 BREAK: unset
    CHECK(grid.default_value() == Approx(0.3f));
    CHECK(grid.lit() == 0);
    CHECK(pager.pages() == 2);
    CHECK(pager.page() == 0);

    // A tap on 04 BREAK's bar near the bottom: about 10%; the free knob's
    // target its value action.
    const int y10 = g.bars.bottom() - 1 - (g.bars.h - 1) / 10;
    click(grid, g.bar[4].x + 10, y10);
    REQUIRE(value(3));
    CHECK(*value(3) == Approx(0.1f).margin(0.011f));
    CHECK(grid.shown(3).value == value(3));
    CHECK(touched == "mod_m13_scene_v04");
    // A double-click on it: unset again (DEFAULT's height, dotted).
    time += 1000;
    mouse(in_window(grid, g.bar[4].x + 10, y10), down);
    mouse(in_window(grid, g.bar[4].x + 10, y10), juce::ModifierKeys());
    mouse(in_window(grid, g.bar[4].x + 10, y10), down);
    mouse(in_window(grid, g.bar[4].x + 10, y10), juce::ModifierKeys());
    frame();
    CHECK_FALSE(value(3));
    CHECK_FALSE(grid.shown(3).value);
    // DEFAULT's bar tapped at the top: 100%; its target Default's knob.
    click(grid, g.bar[0].x + 10, g.bars.y + 1);
    CHECK(engine.modulation().modulator(m13).values[static_cast<std::size_t>(SceneModSetting::default_value)] ==
          Approx(0.99f).margin(0.011f));
    CHECK(touched == "mod_m13_scene_default");
    // A drag from 05 DROP at the top to 07 CHORUS 2: each bar it passes.
    time += 1000;
    mouse(in_window(grid, g.bar[5].x + 10, g.bars.y + 1), down);
    for (int k = 1; k <= 2; ++k) {
        mouse(in_window(grid, g.bar[5 + k].x + 10, g.bars.y + 1), down);
        frame();
    }
    mouse(in_window(grid, g.bar[7].x + 10, g.bars.y + 1), juce::ModifierKeys());
    frame();
    for (const std::size_t pos : {4u, 5u, 6u}) {
        INFO("scene " << pos + 1);
        REQUIRE(value(pos));
        CHECK(*value(pos) == Approx(0.99f).margin(0.011f));
    }
    CHECK(touched == "mod_m13_scene_v07");

    // PAGE ▸: scenes 8-10; ▸ again does nothing; the bars there.
    click(pager, pager.half(1).getCentreX(), pager.half(1).getCentreY());
    CHECK(tab.tab_ui().scene_first() == 7);
    CHECK(pager.page() == 1);
    REQUIRE(grid.scenes_shown() == 3);
    CHECK(grid.shown(0).number == "08");
    CHECK(grid.lit() == 0);
    click(pager, pager.half(1).getCentreX(), pager.half(1).getCentreY());
    CHECK(tab.tab_ui().scene_first() == 7);
    click(grid, g.bar[3].x + 10, g.bars.y + 1); // 10 END
    REQUIRE(value(9));
    CHECK(touched == "mod_m13_scene_v10");
    click(pager, pager.half(-1).getCentreX(), pager.half(-1).getCentreY());
    CHECK(tab.tab_ui().scene_first() == 0);

    // The current scene: 09 BRIDGE; the page follows it; its bar lit, the
    // tile says it.
    demo->scene_now = 8;
    frame();
    frame();
    CHECK(tab.tab_ui().scene_first() == 7);
    CHECK(grid.lit() == 2);
    CHECK(pun::ui::mod_tile_line(model, m13) == "09 BRIDGE \xc2\xb7 60%");
    // Paged away by hand, it stays; another current scene turns it back.
    click(pager, pager.half(-1).getCentreX(), pager.half(-1).getCentreY());
    CHECK(tab.tab_ui().scene_first() == 0);
    CHECK(grid.lit() == -1);
    frame();
    CHECK(tab.tab_ui().scene_first() == 0);
    demo->scene_now = 2;
    frame();
    CHECK(tab.tab_ui().scene_first() == 0);
    CHECK(grid.lit() == 3);

    // The panel knobs: the type, Default, Smooth, the 7 bars in view, each
    // with its place.
    {
        const auto panels = tab.knob_panels();
        REQUIRE(panels.size() == 1);
        const auto& p = panels[0];
        REQUIRE(p.controls.size() == 3 + 7);
        CHECK(p.controls[1] == "mod_m13_scene_default");
        CHECK(p.controls[2] == "mod_m13_scene_smooth");
        CHECK(p.controls[3] == "mod_m13_scene_v01");
        CHECK(p.controls[9] == "mod_m13_scene_v07");
        REQUIRE(p.control_rects.size() == p.controls.size());
        for (std::size_t i = 0; i < p.controls.size(); ++i) {
            INFO(p.controls[i]);
            CHECK_FALSE(p.control_rects[i].empty());
        }
        const auto bar = tab.getLocalArea(&grid, juce::Rectangle<int>(g.bar[1].x, g.bar[1].y, g.bar[1].w, g.bar[1].h));
        CHECK(p.control_rects[3].x == bar.getX());
        CHECK(p.control_rects[3].y < bar.getY()); // from the label line down: its tag there
        CHECK(tab.knob_rect("mod_m13_scene_v01") == bar.withHeight(g.name[1].bottom() - g.bar[1].y));
        CHECK_FALSE(tab.knob_rect("mod_m13_scene_v09")); // not in view
    }
    // A learned value moves a bar; the free knob reads it.
    {
        pun::engine::AppAction a;
        a.name = "mod_m13_scene_v02";
        a.continuous = true;
        a.value = 0.25f;
        tab.perform(*pun::ui::parse_mod_action(a.name), a);
        CHECK(value(1).value_or(-1.0f) == Approx(0.25f));
        CHECK(tab.knob_normal(*pun::ui::parse_mod_action(a.name)).value_or(-1.0f) == Approx(0.25f));
        frame();
        CHECK(grid.shown(1).value.value_or(-1.0f) == Approx(0.25f));
    }

    // MIDI learn: a bar, DEFAULT and PAGE ▸ picked (nothing changes).
    pun::ui::LearnSession learn;
    tab.set_learn(&learn);
    learn.start();
    frame();
    const auto before = model.modulators().scene_values[m13];
    click(grid, g.bar[2].x + 10, g.bars.y + 5);
    CHECK(learn.target() == "mod_m13_scene_v02");
    click(grid, g.bar[0].x + 10, g.bars.y + 5);
    CHECK(learn.target() == "mod_m13_scene_default");
    click(pager, pager.half(1).getCentreX(), pager.half(1).getCentreY());
    CHECK(learn.target() == "mod_scene_next");
    CHECK(tab.tab_ui().scene_first() == 0);
    CHECK(model.modulators().scene_values[m13] == before);
    learn.stop();
    frame();

    // The LFO square: the values go (ADR 0303); SCENE again: all unset.
    auto& lfo = tab.type_button(0);
    click(lfo, lfo.getWidth() / 2, lfo.getHeight() / 2);
    CHECK(engine.modulation().modulator(m13).type == ModType::lfo);
    CHECK(engine.modulator_scene_values(m13).empty());
    CHECK_FALSE(grid.isVisible());
    click(square, square.getWidth() / 2, square.getHeight() / 2);
    CHECK(engine.modulation().modulator(m13).type == ModType::scene);
    REQUIRE(grid.isShowing());
    for (std::size_t i = 0; i < grid.scenes_shown(); ++i) {
        CHECK_FALSE(grid.shown(i).value);
    }

    CHECK_FALSE(tab.hasKeyboardFocus(true));
    window.removeFromDesktop();
}

// The same wiring at 1920 x 400 without a desktop window (the parts'
// callbacks called as their gestures call them), so it holds where the
// desktop's mouse events can't be delivered.
TEST_CASE("scene modulator editor ui: the grid's callbacks, the layout at 1920 x 400 and the tile",
          "[ui][modulators][scene]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 256);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    auto demo = pun::ui::parse_modulators_demo("scene");
    REQUIRE(demo);
    pun::ui::demo_modulators_setup(model, *demo);
    model.set_modulators_overlay(
        [&](pun::ui::ViewModel::ModulatorsView& v, double) { pun::ui::demo_scene_overlay(v, model.scenes(), *demo); });
    ModulatorsComponent tab(model);
    tab.set_height(pun::ui::BottomHeight::grown);
    tab.setBounds(0, 0, 1736, 400);
    tab.setVisible(true);
    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        tab.tick(model.update(now), now);
    };
    frame();
    tab.show_demo(*demo);
    frame();
    auto& grid = tab.scene_grid();
    REQUIRE(grid.isVisible());
    const auto& g = grid.grid();
    // 1920: DEFAULT and 11 scenes: all 10 on one page; PAGE dimmed.
    CHECK(g.fit == 12);
    CHECK(grid.scenes_shown() == 10);
    CHECK(tab.scene_pager().pages() == 1);
    CHECK(tab.scene_pager().dim());
    CHECK(grid.getHeight() > 300); // the body's height at 400
    CHECK(grid.lit() == 3);         // 03 CHORUS, current
    CHECK(tab.part(pun::app::ModPart::Kind::scope).isVisible());
    // A press, a drag, a double-click through the callbacks.
    const auto value = [&](std::size_t pos) {
        return engine.modulator_scene_value(m13, model.scenes().scenes[pos].id);
    };
    grid.on_press(g.bar[4].x + 5, g.bars.y);
    grid.on_drag(g.bar[5].x + 5, g.bars.y);
    grid.on_release();
    frame();
    CHECK(value(3) == 1.0f);
    CHECK(value(4) == 1.0f);
    grid.on_double(g.bar[4].x + 5, g.bars.y);
    frame();
    CHECK_FALSE(value(3));
    // The tile: the current scene and the value now.
    CHECK(pun::ui::mod_tile_line(model, m13) == "03 CHORUS \xc2\xb7 90%");
    CHECK(tab.tile(m13).isVisible());
}
