// The MODULATORS tab's editor (issue #121) through a real window's peer, at
// 1280 x 220: an LFO's Shape tapped and its Rate dragged change the engine;
// the RANDOM type square sets that type's defaults; its Seed dragged; the
// two-step CLEAR empties the slot; MIDI learn picks the Rate knob and a
// learned value sets it; nothing takes the keyboard focus.

#include "Modulators.h"

#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

using pun::app::ModulatorsComponent;
using pun::engine::LfoSetting;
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
    window.addToDesktop(0);
    window.setVisible(true);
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
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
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
    CHECK_FALSE(tab.part(pun::app::ModPart::Kind::targets).getBounds().isEmpty());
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
    tab.mouseDown(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), juce::Point<float>(c.x + 20.0f, c.y + 40.0f),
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
    // ENV: the placeholder where its controls come (#122).
    tab.type_button(1).on_tap();
    frame();
    CHECK(tab.part(pun::app::ModPart::Kind::ed_note).isVisible());
    CHECK_FALSE(tab.knob(ModCtl::macro_value)->isVisible());

    // Folded: the editor hides.
    tab.set_height(pun::ui::BottomHeight::folded);
    tab.setBounds(0, 0, 1736, 64);
    frame();
    CHECK_FALSE(tab.type_button(0).isVisible());
    CHECK_FALSE(tab.part(pun::app::ModPart::Kind::scope).isVisible());
}
