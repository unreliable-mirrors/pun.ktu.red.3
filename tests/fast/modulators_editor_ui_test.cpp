// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The MODULATORS tab's editor (issues #121-#123) through a real window's
// peer, at 1280 x 220: an LFO's Shape tapped and its Rate dragged change the
// engine; the RANDOM type square sets that type's defaults; its Seed dragged;
// the two-step CLEAR empties the slot; MIDI learn picks the Rate knob and a
// learned value sets it; ENV's and NOTE's controls; STEP's tap grid tapped and dragged; nothing takes the
// keyboard focus.

#include "Modulators.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

using Catch::Approx;
using pun::app::ModulatorsComponent;
using pun::engine::EnvSetting;
using pun::engine::LfoSetting;
using pun::engine::NoteSetting;
using pun::engine::ModType;
using pun::engine::RandomSetting;
using pun::ui::ModCtl;

TEST_CASE("modulator editor ui: an LFO's shape and rate, a type change and CLEAR through a real window; no focus",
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
    const auto tap = [&](juce::Component& c) { click(c, c.getLocalBounds().getCentre()); };
    const auto drag_up = [&](juce::Component& c, int pixels) {
        REQUIRE(c.isShowing());
        const auto from = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        time += 1000;
        mouse(from, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        for (int k = 1; k <= 5; ++k) {
            mouse(from - juce::Point<int>(0, pixels * k / 5), juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
            frame();
        }
        mouse(from - juce::Point<int>(0, pixels), juce::ModifierKeys());
        frame();
    };
    const auto setting = [&](std::size_t m, auto e) { return engine.modulation().modulator(m).values[static_cast<std::size_t>(e)]; };

    // M1 (LFO, SINE over 1 BAR) is selected: its controls show, RANDOM's
    // and MACRO's don't.
    REQUIRE(tab.tab_ui().selected() == 0);
    CHECK(tab.choice(ModCtl::lfo_shape)->isShowing());
    CHECK(tab.knob(ModCtl::lfo_rate)->isShowing());
    CHECK_FALSE(tab.knob(ModCtl::random_seed)->isVisible());
    CHECK_FALSE(tab.knob(ModCtl::macro_value)->isVisible());
    CHECK(tab.type_button(0).isShowing());

    // Shape: SINE -> TRI; Rate dragged up: a slower division than 1 BAR.
    tap(*tab.choice(ModCtl::lfo_shape));
    CHECK(setting(0, LfoSetting::shape) == 1.0f);
    CHECK(tab.choice(ModCtl::lfo_shape)->index() == 1);
    REQUIRE(setting(0, LfoSetting::division) == 5.0f);
    drag_up(*tab.knob(ModCtl::lfo_rate), 60);
    CHECK(setting(0, LfoSetting::division) > 5.0f);
    CHECK(tab.knob(ModCtl::lfo_rate)->knob_action() == "mod_m01_lfo_rate"); // the free knob's target
    // Rate Mode -> FREE: Rate is in Hz now; dragged down, slower.
    tap(*tab.choice(ModCtl::lfo_rate_mode));
    CHECK(setting(0, LfoSetting::rate_mode) == 1.0f);
    CHECK(tab.knob(ModCtl::lfo_rate)->spec().max == 1.0f);
    drag_up(*tab.knob(ModCtl::lfo_rate), -40);
    CHECK(setting(0, LfoSetting::free_hz) < 1.0f);
    CHECK(tab.choice(ModCtl::lfo_feel)->dim()); // Feel isn't heard in FREE

    // The RANDOM square: its defaults, the controls follow; Seed dragged.
    tap(tab.type_button(3));
    CHECK(engine.modulation().modulator(0).type == ModType::random);
    CHECK(engine.modulation().modulator(0).values == pun::engine::default_modulator_settings(ModType::random).values);
    CHECK(tab.type_button(3).getWidth() >= 40);
    CHECK_FALSE(tab.choice(ModCtl::lfo_shape)->isVisible());
    CHECK(tab.knob(ModCtl::random_seed)->isShowing());
    drag_up(*tab.knob(ModCtl::random_seed), 30);
    CHECK(setting(0, RandomSetting::seed) > 0.0f);
    CHECK(engine.modulation().modulator(0).type == ModType::random);

    // MIDI learn: a tap picks the knob (and changes nothing); a learned value
    // sets it.
    pun::ui::LearnSession learn;
    tab.set_learn(&learn);
    learn.start();
    frame();
    const float seed = setting(0, RandomSetting::seed);
    tap(*tab.knob(ModCtl::random_seed));
    CHECK(learn.target() == "mod_m01_random_seed");
    CHECK(setting(0, RandomSetting::seed) == seed);
    tap(*tab.choice(ModCtl::random_trigger));
    CHECK(learn.target() == "mod_m01_random_trigger");
    CHECK(setting(0, RandomSetting::trigger) == 1.0f);
    learn.stop();
    frame();
    pun::engine::AppAction value;
    value.name = "mod_m01_random_seed";
    value.continuous = true;
    value.value = 1.0f;
    tab.perform(*pun::ui::parse_mod_action(value.name), value);
    CHECK(setting(0, RandomSetting::seed) == 9999.0f);
    CHECK(tab.knob_normal(*pun::ui::parse_mod_action(value.name)) == 1.0f);

    // CLEAR: the bin, then the check; the slot is empty, the controls go.
    auto& clear = tab.clear_button();
    REQUIRE(clear.isShowing());
    click(clear, {22, 22});
    CHECK(engine.modulation().modulator(0).type == ModType::random); // armed only
    click(clear, {66, 22});
    CHECK(engine.modulation().modulator(0).type == ModType::none);
    CHECK_FALSE(tab.knob(ModCtl::random_seed)->isVisible());
    CHECK_FALSE(clear.isVisible());
    // A type square on the empty slot adds that type.
    tap(tab.type_button(5));
    CHECK(engine.modulation().modulator(0).type == ModType::macro);
    CHECK(tab.knob(ModCtl::macro_value)->isShowing());

    CHECK_FALSE(tab.hasKeyboardFocus(true));
    window.removeFromDesktop();
}

// ENV and NOTE (issue #122) through a real window at 1280 x 220: ENV's Mode
// tapped, its Attack and Track dragged; the NOTE square, its Source tapped
// and its Low dragged; nothing takes the keyboard focus.
TEST_CASE("modulator editor ui: ENV and NOTE controls through a real window; no focus", "[ui][modulators][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    const auto demo = pun::ui::parse_modulators_demo("env");
    REQUIRE(demo);
    pun::ui::demo_modulators_setup(model, *demo);

    juce::Component window; // at most 220 px tall (see the MASTER tab's test)
    ModulatorsComponent tab(model);
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    window.setBounds(area.getX(), area.getY(), 1096, 220);
    tab.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(tab);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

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
    const auto tap = [&](juce::Component& c) {
        REQUIRE(c.isShowing());
        CHECK_FALSE(c.getWantsKeyboardFocus());
        const auto p = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        time += 1000;
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto drag_up = [&](juce::Component& c, int pixels) {
        REQUIRE(c.isShowing());
        const auto from = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        time += 1000;
        mouse(from, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        for (int k = 1; k <= 5; ++k) {
            mouse(from - juce::Point<int>(0, pixels * k / 5), juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
            frame();
        }
        mouse(from - juce::Point<int>(0, pixels), juce::ModifierKeys());
        frame();
    };
    const auto setting = [&](std::size_t m, auto e) { return engine.modulation().modulator(m).values[static_cast<std::size_t>(e)]; };

    // M3: ENV, ADSR on NOTE T01; its 9 controls show in 5 columns.
    REQUIRE(tab.tab_ui().selected() == 2);
    CHECK(tab.tab_layout().ed.columns == 5);
    CHECK(tab.knob(ModCtl::env_velocity)->isShowing());
    CHECK(tab.knob(ModCtl::env_track)->getHeight() == pun::ui::mods::choice_h); // in the top row
    CHECK(tab.knob(ModCtl::env_attack)->getWidth() >= 44);
    tap(*tab.choice(ModCtl::env_mode));
    CHECK(setting(2, EnvSetting::mode) == 1.0f); // AD
    CHECK(tab.knob(ModCtl::env_sustain)->dim());
    const float attack = setting(2, EnvSetting::attack_ms);
    drag_up(*tab.knob(ModCtl::env_attack), 40);
    CHECK(setting(2, EnvSetting::attack_ms) > attack);
    drag_up(*tab.knob(ModCtl::env_track), 30);
    CHECK(setting(2, EnvSetting::note_track) > 0.0f);

    // The NOTE square: its defaults; Source to PITCH, Low dragged up.
    tap(tab.type_button(2));
    CHECK(engine.modulation().modulator(2).type == ModType::note);
    CHECK_FALSE(tab.knob(ModCtl::env_attack)->isVisible());
    tap(*tab.choice(ModCtl::note_source));
    CHECK(setting(2, NoteSetting::source) == 1.0f);
    drag_up(*tab.knob(ModCtl::note_low), 40);
    CHECK(setting(2, NoteSetting::low) > 0.0f);
    CHECK(setting(2, NoteSetting::low) == std::round(setting(2, NoteSetting::low))); // whole notes

    CHECK_FALSE(tab.hasKeyboardFocus(true));
    window.removeFromDesktop();
}

// STEP (issue #123) through a real window at 1280 x 220 and a real engine:
// a tap on a step sets it to the tapped height, a drag sideways paints the
// steps it passes, the playing step follows the rendered readout, Count
// tapped to 4; nothing takes the keyboard focus.
TEST_CASE("modulator editor ui: STEP's tap grid tapped and dragged through a real window; no focus",
          "[ui][modulators][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 256);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    const auto demo = pun::ui::parse_modulators_demo("step");
    REQUIRE(demo);
    pun::ui::demo_modulators_setup(model, *demo);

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
    auto& grid = tab.step_grid();
    const auto in_window = [&](int x, int y) { return window.getLocalPoint(&grid, juce::Point<int>(x, y)); };
    const auto value = [&](std::size_t i) {
        return engine.modulation().modulator(8).values[pun::engine::step_value_setting(i)];
    };

    // M9: STEP, 16 steps of 1/16; the grid shows at 1280 x 220 with 20 px steps.
    REQUIRE(tab.tab_ui().selected() == 8);
    REQUIRE(grid.isShowing());
    CHECK_FALSE(grid.getWantsKeyboardFocus());
    CHECK(grid.getBottom() <= 220);
    const auto& g = grid.grid();
    REQUIRE(g.count == 16);
    CHECK(g.step[0].w >= 18);
    CHECK(tab.choice(ModCtl::step_count)->isShowing());
    CHECK(tab.knob(ModCtl::step_glide)->isShowing());

    // A tap on step 6 near the bottom: about 10%.
    REQUIRE(value(5) == 0.0f);
    const int y10 = g.bars.bottom() - 1 - (g.bars.h - 1) / 10;
    time += 1000;
    mouse(in_window(g.step[5].x + 10, y10), down);
    mouse(in_window(g.step[5].x + 10, y10), juce::ModifierKeys());
    frame();
    CHECK(value(5) == Approx(0.1f).margin(0.011f));
    CHECK(grid.shown_value(5) == value(5));
    CHECK(touched == "mod_m09_step_v06");

    // A drag from step 2 at the top sideways to step 9 at the top: every
    // step it passes is 100%.
    time += 1000;
    mouse(in_window(g.step[1].x + 10, g.bars.y + 1), down);
    for (int k = 1; k <= 7; ++k) {
        mouse(in_window(g.step[1 + k].x + 10, g.bars.y + 1), down);
        frame();
    }
    mouse(in_window(g.step[8].x + 10, g.bars.y + 1), juce::ModifierKeys());
    frame();
    for (std::size_t i = 1; i <= 8; ++i) {
        INFO("step " << i + 1);
        CHECK(value(i) == Approx(0.99f).margin(0.011f));
    }
    CHECK(value(9) == 0.3f); // the demo's, untouched
    CHECK(touched == "mod_m09_step_v09");

    // The playing step: rendered, the readout's step outlined.
    {
        std::vector<float> l(256), r(256);
        float* outputs[] = {l.data(), r.data()};
        for (int b = 0; b < 20; ++b) {
            engine.render(nullptr, 0, outputs, 2, 256);
            pun::engine::Event e{};
            while (engine.pop_event(e)) {
            }
        }
    }
    frame();
    CHECK(engine.modulator_step(8) >= 0);
    CHECK(grid.playing() == engine.modulator_step(8));

    // Count tapped: 16 -> 3 (wraps to the first of 3 4 6 8 12 16, stored 3);
    // the grid shows 3 wide steps.
    {
        auto& count = *tab.choice(ModCtl::step_count);
        const auto p = window.getLocalPoint(&count, count.getLocalBounds().getCentre());
        time += 1000;
        mouse(p, down);
        mouse(p, juce::ModifierKeys());
        frame();
    }
    CHECK(engine.modulation().modulator(8).values[0] == static_cast<float>(pun::engine::StepCount::three));
    CHECK(grid.count() == 3);
    CHECK(grid.grid().step[0].w > 80);

    CHECK_FALSE(tab.hasKeyboardFocus(true));
    window.removeFromDesktop();
}

// The same wiring without a desktop window (the parts' callbacks called as
// their gestures call them, a learn pick through the tab's mouseDown), so it
// holds where the desktop's mouse events can't be delivered.
TEST_CASE("modulator editor ui: the parts' callbacks, the layout and learn picks drive the engine",
          "[ui][modulators]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    {
        const auto bank = pun::ui::parse_modulators_demo("lfo");
        REQUIRE(bank);
        pun::ui::demo_modulators_setup(model, *bank);
    }
    ModulatorsComponent tab(model);
    tab.setBounds(0, 0, 1736, 220); // 1920
    tab.setVisible(true);
    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        tab.tick(model.update(now), now);
    };
    frame();
    tab.show_demo(*pun::ui::parse_modulators_demo("lfo"));
    frame();
    const auto setting = [&](std::size_t m, auto e) { return engine.modulation().modulator(m).values[static_cast<std::size_t>(e)]; };

    // M2 (S&H over 1/8T, NOTE T02): its controls in the layout's places.
    REQUIRE(tab.tab_ui().selected() == 1);
    const auto& ed = tab.tab_layout().ed;
    auto* shape = tab.choice(ModCtl::lfo_shape);
    auto* rate = tab.knob(ModCtl::lfo_rate);
    REQUIRE(shape->isVisible());
    REQUIRE(rate->isVisible());
    const auto in_tab = [&](juce::Component& c) { return tab.getLocalArea(c.getParentComponent(), c.getBounds()); };
    CHECK(in_tab(*shape) == juce::Rectangle<int>(ed.choice[0].x, ed.choice[0].y, ed.choice[0].w, ed.choice[0].h));
    CHECK(in_tab(*rate) == juce::Rectangle<int>(ed.knob[0].x, ed.knob[0].y, ed.knob[0].w, ed.knob[0].h));
    CHECK(shape->index() == 4);                  // S&H
    CHECK(rate->value() == 2.0f);                // 1/8
    CHECK_FALSE(tab.knob(ModCtl::lfo_track)->dim()); // NOTE retriggers it
    CHECK(tab.type_button(0).getWidth() == 64);
    CHECK_FALSE(tab.target_list().getBounds().isEmpty()); // the target list (issue #124)
    CHECK(rate->knob_action() == "mod_m02_lfo_rate");

    // Shape, Rate, Rate Mode as their gestures set them.
    shape->on_change(1);
    frame();
    CHECK(setting(1, LfoSetting::shape) == 1.0f);
    rate->on_change(7.0f);
    frame();
    CHECK(setting(1, LfoSetting::division) == 7.0f);
    tab.choice(ModCtl::lfo_rate_mode)->on_change(1);
    frame();
    CHECK(rate->spec().max == 1.0f);
    CHECK(tab.choice(ModCtl::lfo_feel)->dim());
    rate->on_change(1.0f);
    frame();
    CHECK(setting(1, LfoSetting::free_hz) == 40.0f);
    CHECK(rate->value() == 1.0f);

    // MIDI learn: a press on the Rate knob picks it.
    pun::ui::LearnSession learn;
    tab.set_learn(&learn);
    learn.start();
    frame();
    const auto c = ed.knob[0];
    tab.mouseDown(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), juce::Point<float>(static_cast<float>(c.x) + 20.0f, static_cast<float>(c.y) + 40.0f),
                                   {}, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, &tab, &tab, juce::Time(), {}, juce::Time(), 1, false));
    CHECK(learn.target() == "mod_m02_lfo_rate");
    learn.stop();
    frame();

    // The RANDOM square, then CLEAR, then MACRO on the empty slot.
    tab.type_button(3).on_tap();
    frame();
    CHECK(engine.modulation().modulator(1).type == ModType::random);
    CHECK_FALSE(shape->isVisible());
    CHECK(tab.knob(ModCtl::random_seed)->isVisible());
    tab.knob(ModCtl::random_seed)->on_change(42.0f);
    frame();
    CHECK(setting(1, RandomSetting::seed) == 42.0f);
    tab.clear_button().on_delete();
    frame();
    CHECK(engine.modulation().modulator(1).type == ModType::none);
    CHECK_FALSE(tab.clear_button().isVisible());
    CHECK(tab.part(pun::app::ModPart::Kind::ed_note).isVisible()); // PICK A TYPE
    tab.type_button(5).on_tap();
    frame();
    CHECK(engine.modulation().modulator(1).type == ModType::macro);
    CHECK(tab.knob(ModCtl::macro_value)->isVisible());
    CHECK_FALSE(tab.part(pun::app::ModPart::Kind::ed_note).isVisible());
    // A knob's readout: the text its format gives for its value.
    const auto readout = [&](ModCtl ctl) {
        return pun::ui::mod_ctl_text(ctl, model.modulators().settings[1], tab.knob(ctl)->value());
    };
    // ENV (issue #122): 5 columns; Mode, Trigger, Every and Track (a knob) on
    // top, A D S R and Velocity below, in the layout's places.
    tab.type_button(1).on_tap();
    frame();
    CHECK(engine.modulation().modulator(1).type == ModType::env);
    CHECK_FALSE(tab.part(pun::app::ModPart::Kind::ed_note).isVisible());
    CHECK_FALSE(tab.knob(ModCtl::macro_value)->isVisible());
    {
        const auto& e = tab.tab_layout().ed;
        CHECK(e.columns == 5);
        const auto at = [&](const pun::ui::Rect& r) { return juce::Rectangle<int>(r.x, r.y, r.w, r.h); };
        CHECK(in_tab(*tab.choice(ModCtl::env_mode)) == at(e.choice[0]));
        CHECK(in_tab(*tab.choice(ModCtl::env_every)) == at(e.choice[2]));
        CHECK(in_tab(*tab.knob(ModCtl::env_track)) == at(e.choice[3]));
        CHECK(in_tab(*tab.knob(ModCtl::env_attack)) == at(e.knob[0]));
        CHECK(in_tab(*tab.knob(ModCtl::env_velocity)) == at(e.knob[4]));
        CHECK_FALSE(e.targets.empty()); // still beside them at 1920
    }
    for (const auto ctl : {ModCtl::env_mode, ModCtl::env_trigger, ModCtl::env_every}) {
        CHECK(tab.choice(ctl)->isVisible());
    }
    for (const auto ctl : {ModCtl::env_track, ModCtl::env_attack, ModCtl::env_decay, ModCtl::env_sustain,
                         ModCtl::env_release, ModCtl::env_velocity}) {
        CHECK(tab.knob(ctl)->isVisible());
    }
    CHECK(tab.choice(ModCtl::env_every)->dim()); // NOTE triggers it
    CHECK(tab.knob(ModCtl::env_attack)->knob_action() == "mod_m02_env_attack");
    tab.choice(ModCtl::env_mode)->on_change(1); // AD: no sustain or release
    frame();
    CHECK(setting(1, EnvSetting::mode) == 1.0f);
    CHECK(tab.knob(ModCtl::env_sustain)->dim());
    CHECK(tab.knob(ModCtl::env_release)->dim());
    tab.choice(ModCtl::env_trigger)->on_change(1); // GRID: Every heard, Track not
    frame();
    CHECK_FALSE(tab.choice(ModCtl::env_every)->dim());
    CHECK(tab.knob(ModCtl::env_track)->dim());
    tab.knob(ModCtl::env_attack)->on_change(1.0f);
    frame();
    CHECK(setting(1, EnvSetting::attack_ms) == 30000.0f);
    CHECK(readout(ModCtl::env_attack) == "30.0 S");
    // A learn pick on the Track knob in the top row.
    learn.start();
    frame();
    {
        const auto t = tab.tab_layout().ed.choice[3];
        tab.mouseDown(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),
                                       juce::Point<float>(static_cast<float>(t.x) + 20.0f, static_cast<float>(t.y) + 30.0f), {}, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                                       &tab, &tab, juce::Time(), {}, juce::Time(), 1, false));
    }
    CHECK(learn.target() == "mod_m02_env_track");
    learn.stop();
    frame();

    // NOTE: back to 4 columns; Low / High as note names on PITCH.
    tab.type_button(2).on_tap();
    frame();
    CHECK(engine.modulation().modulator(1).type == ModType::note);
    CHECK(tab.tab_layout().ed.columns == 4);
    CHECK_FALSE(tab.knob(ModCtl::env_attack)->isVisible());
    CHECK(tab.choice(ModCtl::note_source)->isVisible());
    CHECK(tab.knob(ModCtl::note_track)->isVisible());
    CHECK(in_tab(*tab.knob(ModCtl::note_low)) ==
          juce::Rectangle<int>(tab.tab_layout().ed.knob[0].x, tab.tab_layout().ed.knob[0].y, tab.tab_layout().ed.knob[0].w,
                               tab.tab_layout().ed.knob[0].h));
    CHECK(readout(ModCtl::note_low) == "0");
    tab.choice(ModCtl::note_source)->on_change(1); // PITCH
    frame();
    tab.knob(ModCtl::note_low)->on_change(60.0f);
    frame();
    CHECK(setting(1, NoteSetting::low) == 60.0f);
    CHECK(readout(ModCtl::note_low) == "C3");
    tab.choice(ModCtl::note_source)->on_change(3); // AFTERTOUCH: a number; Release dimmed
    frame();
    CHECK(readout(ModCtl::note_low) == "60");
    CHECK(tab.choice(ModCtl::note_release)->dim());

    // STEP (issue #123): its controls in 2 columns and the tap grid in the
    // layout's places; the grid's callbacks set and paint steps; the playing
    // step from the readout; a learn pick on a step; the count.
    std::string touched;
    tab.on_knob_touch = [&](const std::string& a) { touched = a; };
    tab.type_button(4).on_tap();
    frame();
    CHECK(engine.modulation().modulator(1).type == ModType::step);
    CHECK_FALSE(tab.part(pun::app::ModPart::Kind::ed_note).isVisible());
    CHECK_FALSE(tab.knob(ModCtl::note_low)->isVisible());
    {
        const auto& e = tab.tab_layout().ed;
        CHECK(e.columns == 3);
        const auto at = [&](const pun::ui::Rect& r) { return juce::Rectangle<int>(r.x, r.y, r.w, r.h); };
        CHECK(in_tab(*tab.choice(ModCtl::step_count)) == at(e.choice[0]));
        CHECK(in_tab(*tab.choice(ModCtl::step_length)) == at(e.choice[1]));
        CHECK(in_tab(*tab.choice(ModCtl::step_feel)) == at(e.choice[2])); // issue #285
        CHECK(in_tab(*tab.knob(ModCtl::step_glide)) == at(e.knob[0]));
        CHECK(in_tab(*tab.choice(ModCtl::step_retrigger)) == at(e.knob[1]));
        CHECK(in_tab(tab.step_grid()) == at(e.grid));
        CHECK(tab.step_grid().isVisible());
        CHECK(tab.part(pun::app::ModPart::Kind::scope).isVisible()); // 1920: the scope stays
        CHECK(e.grid.w == 456);
    }
    CHECK(tab.knob(ModCtl::step_glide)->knob_action() == "mod_m02_step_glide");
    auto& grid = tab.step_grid();
    REQUIRE(grid.count() == 16);
    const auto& g = grid.grid();
    grid.on_press(g.step[0].x + 4, g.bars.y); // step 1 to the top
    frame();
    const auto step_value = [&](std::size_t i) {
        return engine.modulation().modulator(1).values[pun::engine::step_value_setting(i)];
    };
    CHECK(step_value(0) == 1.0f);
    CHECK(grid.shown_value(0) == 1.0f);
    CHECK(touched == "mod_m02_step_v01");
    grid.on_drag(g.step[3].x + 4, g.bars.bottom() - 1 - (g.bars.h - 1) / 2); // across to step 4 at half
    frame();
    CHECK(step_value(3) == Approx(0.5f).margin(0.01f));
    CHECK(step_value(1) > 0.5f);
    CHECK(step_value(1) < 1.0f);
    CHECK(touched == "mod_m02_step_v04");
    grid.on_release();
    CHECK(tab.step_painter().touched() == 3);
    CHECK(tab.knob_rect("mod_m02_step_v04") ==
          juce::Rectangle<int>(g.step[3].x, g.step[3].y, g.step[3].w, g.step[3].h) + in_tab(grid).getPosition());
    CHECK_FALSE(tab.knob_rect("mod_m01_step_v04")); // not the selected modulator
    CHECK(tab.knob_normal(*pun::ui::parse_mod_action("mod_m02_step_v04")) == step_value(3));
    // A learned step value.
    {
        pun::engine::AppAction v;
        v.name = "mod_m02_step_v16";
        v.continuous = true;
        v.value = 0.25f;
        tab.perform(*pun::ui::parse_mod_action(v.name), v);
        CHECK(step_value(15) == 0.25f);
        CHECK(grid.shown_value(15) == 0.25f);
    }
    // The playing step: from the view (the readout; here not rendered: -1).
    CHECK(grid.playing() == model.modulators().step[1]);
    // The controls: Count to 4 (the grid follows), Glide, Retrig.
    tab.choice(ModCtl::step_count)->on_change(1);
    frame();
    CHECK(grid.count() == 4);
    CHECK(grid.grid().step[0].w > 100);
    tab.knob(ModCtl::step_glide)->on_change(1.0f);
    frame();
    CHECK(engine.modulation().modulator(1).values[static_cast<std::size_t>(pun::engine::StepSetting::glide_ms)] ==
          Approx(5000.0f));
    tab.choice(ModCtl::step_retrigger)->on_change(1);
    frame();
    CHECK(engine.modulation().modulator(1).values[static_cast<std::size_t>(pun::engine::StepSetting::retrigger)] == 1.0f);
    // MIDI learn: a press on a step picks its value action (4 steps now).
    learn.start();
    frame();
    {
        const auto& s2 = grid.grid().step[2];
        const auto pick = in_tab(grid).getPosition() + juce::Point<int>(s2.x + s2.w / 2, s2.y + s2.h / 2);
        tab.mouseDown(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),
                                       pick.toFloat(), {}, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, &tab, &tab, juce::Time(), {},
                                       juce::Time(), 1, false));
    }
    CHECK(learn.target() == "mod_m02_step_v03");
    learn.stop();
    frame();
    // 1280: the grid still has 20 px steps at 16.
    tab.choice(ModCtl::step_count)->on_change(5);
    tab.setBounds(0, 0, 1096, 220);
    frame();
    CHECK(grid.count() == 16);
    CHECK(grid.grid().step[0].w == 18);
    CHECK(tab.tab_layout().ed.scope.empty());
    CHECK_FALSE(tab.part(pun::app::ModPart::Kind::scope).isVisible());
    tab.setBounds(0, 0, 1736, 220);
    frame();
    // Another type: the grid goes.
    tab.type_button(0).on_tap();
    frame();
    CHECK_FALSE(grid.isVisible());
    CHECK(tab.tab_layout().ed.grid.empty());
    CHECK(tab.part(pun::app::ModPart::Kind::scope).isVisible());

    // Folded: the editor hides.
    tab.set_height(pun::ui::BottomHeight::folded);
    tab.setBounds(0, 0, 1736, 64);
    frame();
    CHECK_FALSE(tab.type_button(0).isVisible());
    CHECK_FALSE(tab.part(pun::app::ModPart::Kind::scope).isVisible());
}
