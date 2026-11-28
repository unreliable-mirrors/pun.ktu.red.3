// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The MODULATORS tab (issue #120) through a real window's peer: an empty
// slot's tap adds an LFO and selects it, a tile's ON square switches the
// modulator off and on in the engine, its body selects, PAGE turns to
// M9-16, HEIGHT; MIDI learn picks a tile's ON and a learned press toggles
// it; at 64 a mini tile's tap selects and unfolds; nothing takes the
// keyboard focus.

#include "Modulators.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

using pun::app::ModPart;
using pun::app::ModulatorsComponent;
using pun::engine::ModType;

TEST_CASE("modulators ui: tiles, ON, PAGE, HEIGHT and learn drive the engine through a real window; no focus",
          "[ui][modulators][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    {
        const auto bank = pun::ui::parse_modulators_demo("bank");
        REQUIRE(bank);
        pun::ui::demo_modulators_setup(model, *bank);
    }

    // The 1280 bottom row at 220 (a window at most 220 px tall: see the
    // MASTER tab's test).
    juce::Component window;
    ModulatorsComponent tab(model);
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    window.setBounds(area.getX(), area.getY(), 1096, 220);
    tab.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(tab);
    int heights = 0;
    int unfolds = 0;
    tab.on_height = [&] { ++heights; };
    tab.on_unfold = [&] { ++unfolds; };
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        tab.tick(model.update(now), now);
    };
    frame();

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, juce::ModifierKeys mods) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto click = [&](juce::Component& c, juce::Point<int> at) {
        REQUIRE(c.isShowing());
        CHECK_FALSE(c.getWantsKeyboardFocus());
        const auto p = window.getLocalPoint(&c, at);
        time += 1000; // apart: never a double-click with the tap before
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };

    // Page 1: M1-M8 shown, M9 not.
    CHECK(tab.tile(0).isShowing());
    CHECK(tab.tile(7).isShowing());
    CHECK_FALSE(tab.tile(8).isVisible());
    CHECK(tab.tile(0).getWidth() == 128);
    CHECK(tab.tile(0).getHeight() == 99);

    // M3's ON square (its top left 44 px): off, then on, in the engine.
    click(tab.tile(2), {22, 22});
    CHECK_FALSE(engine.modulation().modulator(2).on);
    CHECK(tab.tab_ui().selected() == 2);
    click(tab.tile(2), {22, 22});
    CHECK(engine.modulation().modulator(2).on);
    // The body selects; ASN (assign mode is #125) selects too.
    click(tab.tile(5), {64, 70});
    CHECK(tab.tab_ui().selected() == 5);
    CHECK(engine.modulation().modulator(5).type == ModType::note);
    click(tab.tile(6), {110, 20});
    CHECK(tab.tab_ui().selected() == 6);

    // PAGE: M9-M16; M13 is empty: a tap adds an LFO there.
    click(tab.part(ModPart::Kind::page), {28, 32});
    CHECK(tab.tab_ui().page() == 1);
    CHECK(tab.tile(12).isShowing());
    CHECK_FALSE(tab.tile(0).isVisible());
    CHECK(engine.modulation().modulator(12).type == ModType::none);
    click(tab.tile(12), {64, 50});
    CHECK(engine.modulation().modulator(12).type == ModType::lfo);
    CHECK(engine.modulation().modulator(12).on);
    CHECK(tab.tab_ui().selected() == 12);

    // HEIGHT.
    click(tab.part(ModPart::Kind::height), {28, 22});
    CHECK(heights == 1);

    // MIDI learn: a tap picks a tile's ON (and changes nothing); a learned
    // press toggles it.
    pun::ui::LearnSession learn;
    tab.set_learn(&learn);
    learn.start();
    frame();
    const bool on = engine.modulation().modulator(9).on;
    click(tab.tile(9), {22, 22});
    CHECK(learn.target() == "mod_m10_on");
    CHECK(engine.modulation().modulator(9).on == on);
    click(tab.tile(9), {64, 70});
    CHECK(learn.target() == "mod_m10_select");
    click(tab.tile(9), {110, 20});
    CHECK(learn.target() == "mod_m10_asn");
    click(tab.part(ModPart::Kind::page), {28, 32});
    CHECK(learn.target() == "mod_page");
    CHECK(tab.tab_ui().page() == 1);
    pun::engine::AppAction press;
    press.name = "mod_m10_on";
    press.pressed = true;
    tab.perform(*pun::ui::parse_mod_action(press.name), press);
    CHECK(engine.modulation().modulator(9).on != on);
    learn.stop();
    frame();

    // Folded: 16 mini tiles; a tap on one selects it and unfolds.
    tab.setBounds(0, 0, 1096, 64);
    tab.set_height(pun::ui::BottomHeight::folded);
    frame();
    for (std::size_t m = 0; m < 16; ++m) {
        CHECK(tab.tile(m).isShowing());
    }
    CHECK(tab.tile(0).getWidth() == 60);
    click(tab.tile(1), {30, 15});
    CHECK(unfolds == 1);
    CHECK(tab.tab_ui().selected() == 1);
    // Its ASN strip selects without unfolding.
    click(tab.tile(3), {30, 50});
    CHECK(unfolds == 1);
    CHECK(tab.tab_ui().selected() == 3);

    CHECK_FALSE(tab.hasKeyboardFocus(true));
    window.removeFromDesktop();
}
