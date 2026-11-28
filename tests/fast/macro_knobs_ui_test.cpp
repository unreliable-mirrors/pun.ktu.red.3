// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The macro knobs K1-K8 (issue #128; ADR 0064, 0165). Without a window,
// through the frame's routing of the mapper's app actions
// (FrameComponent::attach_inputs: free_knob to the free knob, a macro knob to
// MacroKnobController, a value action to the overlay's hold first, else to
// its block), the default mapping's CC 70-72: K1 and K2 pick their MACROs up,
// K3 (no third MACRO) is a free knob; MACRO's Knob choice and its learned
// press switch PICKUP / JUMP in the mapping; a held ASN pad and K1 assign
// the MACRO's Value. Through a real window 220 px tall: the hollow PICKUP
// marker on the tile until the knob passes the value, and a real tap on the
// Knob choice.

#include "AssignMode.h"
#include "FreeKnob.h"
#include "MacroKnobs.h"
#include "Modulators.h"
#include "Theme.h"

#include "support/desktop_window.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/ui/macro_knobs.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <string>

using Catch::Approx;
using pun::app::AssignOverlay;
using pun::app::FreeKnobController;
using pun::app::MacroKnobController;
using pun::app::ModulatorsComponent;
using pun::engine::ModType;

namespace {

namespace e = pun::engine;
namespace u = pun::ui;

float macro(const u::ViewModel& model, std::size_t m)
{
    return model.modulators().settings[m].values[static_cast<std::size_t>(e::MacroSetting::value)];
}

e::ModAddress macro_value_address(std::size_t m)
{
    return e::modulator_setting_address(m, static_cast<std::size_t>(e::MacroSetting::value));
}

} // namespace

TEST_CASE("macro knobs ui: K1-K8 through the frame's routing; PICKUP / JUMP; a held ASN pad", "[ui][macro]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    REQUIRE(model.set_modulator(0, e::default_modulator_settings(ModType::lfo)));
    REQUIRE(model.set_modulator(1, e::default_modulator_settings(ModType::macro)));
    REQUIRE(model.set_modulator(2, e::default_modulator_settings(ModType::macro)));
    REQUIRE(u::set_mod_ctl(model, 1, u::ModCtl::macro_value, 50.0f));
    REQUIRE(u::set_mod_ctl(model, 2, u::ModCtl::macro_value, 30.0f));

    juce::Component root;
    root.setBounds(0, 0, 1096, 268);
    ModulatorsComponent mods(model);
    root.addAndMakeVisible(mods);
    mods.setBounds(0, 48, 1096, 220);
    AssignOverlay overlay(model, root);
    FreeKnobController knob(root);
    MacroKnobController macros(model, knob, overlay);
    double now = 0.0;

    // The mapping: the default (K1-K8 on CC 70-77), a pad learned as M1's
    // ASN and a pad learned as M2's Knob choice.
    auto mapping = e::default_mapping();
    mapping.bindings.insert(mapping.bindings.begin(), {"midi:ch1:note:36", e::app_action("mod_m01_asn")});
    mapping.bindings.insert(mapping.bindings.begin(), {"midi:ch1:note:40", e::app_action("mod_m02_macro_pickup")});
    e::InputMapper mapper(mapping);

    // The frame's wiring.
    int jumps = 0;
    mods.set_mapping(&mapper.mapping());
    macros.mapping = [&] { return &mapper.mapping(); };
    mods.pickup_hint = [&](std::size_t m) { return macros.hint(m); };
    mods.on_macro_jump = [&](std::size_t m, bool jump) {
        mapper.set_mapping(u::with_macro_jump(mapper.mapping(), m, jump));
        mods.set_mapping(&mapper.mapping());
        ++jumps;
    };
    mods.on_asn = [&](std::size_t m) { overlay.latch(m); };
    mods.on_asn_pad = [&](std::size_t m, bool pressed) { overlay.pad(m, pressed, now); };
    const auto perform = [&](const e::AppAction& a) {
        if (const auto mod = u::parse_mod_action(a.name)) {
            mods.perform(*mod, a);
        }
    };
    knob.read = [&](const std::string& action) -> std::optional<float> {
        const auto a = u::parse_mod_action(action);
        return a ? mods.knob_normal(*a) : std::nullopt;
    };
    knob.perform = perform;
    knob.intercept = [&](const e::AppAction& k, const std::string& target, float delta) {
        return overlay.free_turn(k, target, delta);
    };
    const auto route = [&](const e::AppAction& a) {
        if (a.name == e::free_knob_action) {
            knob.turn(a, now);
            return;
        }
        if (macros.route(a, now)) {
            return;
        }
        if (a.continuous && overlay.learned_turn(a)) {
            return;
        }
        perform(a);
    };
    const auto send = [&](const e::ControlEvent& ev) {
        std::vector<e::Command> out;
        std::vector<e::AppAction> app;
        mapper.handle(ev, out, &app);
        for (const auto& a : app) {
            route(a);
        }
    };
    const auto cc = [&](int number, int value) {
        send(e::ControlEvent::axis("midi:ch1:cc:" + std::to_string(number), static_cast<float>(value) / 127.0f));
    };
    const auto note = [&](int n, bool down) {
        send(down ? e::ControlEvent::press("midi:ch1:note:" + std::to_string(n), 1.0f)
                  : e::ControlEvent::release("midi:ch1:note:" + std::to_string(n)));
    };
    const auto frame = [&] {
        now += 20.0;
        const auto dirty = model.update(now);
        mods.tick(dirty, now);
        knob.tick(now);
        overlay.tick();
    };
    frame();

    // K1 (CC 70) is M2's: below 50% it waits, the marker at the knob.
    cc(70, 20);
    frame();
    CHECK(macro(model, 1) == Approx(0.5f));
    REQUIRE(mods.pickup_hint(1));
    CHECK(*mods.pickup_hint(1) == Approx(20.0f / 127.0f));
    CHECK_FALSE(mods.pickup_hint(2));
    cc(70, 90); // passes 50%: picked up
    frame();
    CHECK(macro(model, 1) == Approx(90.0f / 127.0f));
    CHECK_FALSE(mods.pickup_hint(1));
    cc(70, 100);
    frame();
    CHECK(macro(model, 1) == Approx(100.0f / 127.0f));
    // K2 (CC 71) is M3's.
    cc(71, 10);
    cc(71, 60);
    frame();
    CHECK(macro(model, 2) == Approx(60.0f / 127.0f));
    CHECK(macro(model, 1) == Approx(100.0f / 127.0f));

    // K3 (CC 72): no third MACRO, so a free knob on the control touched last.
    const std::string phase = u::mod_action_name({u::ModAction::Kind::ctl, 0, u::ModCtl::lfo_phase});
    knob.touch(phase);
    const float phase0 = *mods.knob_normal(*u::parse_mod_action(phase));
    cc(72, 50); // its first message: where it is
    frame();
    CHECK(*mods.knob_normal(*u::parse_mod_action(phase)) == Approx(phase0));
    cc(72, 60);
    frame();
    CHECK(*mods.knob_normal(*u::parse_mod_action(phase)) == Approx(phase0 + 10.0f / 127.0f).margin(0.01f));

    // MACRO's Knob choice: in M2's editor, PICKUP; a tap writes JUMP into
    // the mapping, which the choice shows.
    mods.part_released(mods.tile(1), u::PressGesture::Release::tap, {64, 70});
    frame();
    REQUIRE(mods.tab_ui().selected() == 1);
    REQUIRE(mods.knob_mode().isVisible());
    CHECK(mods.knob_mode().index() == 0);
    REQUIRE(mods.knob_mode().on_change);
    mods.knob_mode().on_change(1);
    frame();
    CHECK(jumps == 1);
    CHECK(u::macro_jumps(mapper.mapping(), 1));
    CHECK(mods.knob_mode().index() == 1);
    // JUMP: set elsewhere, K1 moves it at once.
    REQUIRE(u::set_mod_ctl(model, 1, u::ModCtl::macro_value, 10.0f));
    cc(70, 101);
    frame();
    CHECK(macro(model, 1) == Approx(101.0f / 127.0f));
    // The learned press (a pad): back to PICKUP.
    note(40, true);
    note(40, false);
    frame();
    CHECK(jumps == 2);
    CHECK_FALSE(u::macro_jumps(mapper.mapping(), 1));
    CHECK(mods.knob_mode().index() == 0);
    // Another type has no Knob choice.
    mods.part_released(mods.tile(0), u::PressGesture::Release::tap, {64, 70});
    frame();
    CHECK_FALSE(mods.knob_mode().isVisible());

    // M1's ASN pad held: K1 assigns M2's Value (+10 steps: a span of 10%, an
    // LFO's -5..+5%; ADR 0188), the value kept.
    note(36, true);
    frame();
    REQUIRE(overlay.active());
    CHECK(overlay.mode().holding());
    cc(70, 111);
    frame();
    const auto& bank = engine.modulation();
    const auto i = bank.find(0, macro_value_address(1), false);
    REQUIRE(i < bank.assignment_count());
    CHECK(bank.assignments()[i].from == Approx(-0.05f));
    CHECK(bank.assignments()[i].to == Approx(0.05f));
    CHECK(macro(model, 1) == Approx(101.0f / 127.0f));
    CHECK(overlay.hold_action() == u::mod_action_name({u::ModAction::Kind::ctl, 1, u::ModCtl::macro_value}));
    note(36, false);
    frame();
    CHECK_FALSE(overlay.active());
    // Released: K1 moves M2 again (picked up: it was following).
    cc(70, 115);
    frame();
    CHECK(macro(model, 1) == Approx(115.0f / 127.0f));
}

// Through a real window 220 px tall: M2's tile shows a hollow marker at K1's
// place until K1 passes the value, then none; a real tap on M2's Knob choice.
TEST_CASE("macro knobs ui: the PICKUP marker and the Knob choice in a 220 px window", "[ui][macro][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    REQUIRE(model.set_modulator(0, e::default_modulator_settings(ModType::lfo)));
    REQUIRE(model.set_modulator(1, e::default_modulator_settings(ModType::macro)));
    REQUIRE(u::set_mod_ctl(model, 1, u::ModCtl::macro_value, 50.0f));

    juce::Component window;
    ModulatorsComponent tab(model);
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    window.setBounds(area.getX(), area.getY(), 1096, 220);
    tab.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(tab);
    juce::Component root; // the free knob's and the overlay's (not shown)
    AssignOverlay overlay(model, root);
    FreeKnobController knob(root);
    MacroKnobController macros(model, knob, overlay);
    e::Mapping mapping = e::default_mapping();
    tab.set_mapping(&mapping);
    macros.mapping = [&] { return &mapping; };
    tab.pickup_hint = [&](std::size_t m) { return macros.hint(m); };
    std::vector<std::pair<std::size_t, bool>> jumps;
    tab.on_macro_jump = [&](std::size_t m, bool jump) {
        jumps.emplace_back(m, jump);
        mapping = u::with_macro_jump(mapping, m, jump);
        tab.set_mapping(&mapping);
    };
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        tab.tick(model.update(now), now);
    };
    const auto k1 = [&](int value) {
        e::AppAction a{e::macro_knob_action(1), true, 0.0, static_cast<float>(value) / 127.0f, true};
        a.channel = 1;
        a.cc = 70;
        CHECK(macros.route(a, now));
        frame();
    };
    frame();

    // The marker: a hollow box across the output bar at the knob's height;
    // its left edge is left of the bar, where nothing else draws.
    auto& tile = tab.tile(1);
    REQUIRE(tile.isShowing());
    const int top = u::mods::zone + 20;
    const juce::Rectangle<int> bar(tile.getWidth() - 14, top, 8, tile.getHeight() - top - 6);
    const auto marker_at = [&](int value) {
        const int y = bar.getBottom() -
                      static_cast<int>(std::lround(static_cast<float>(value) / 127.0f * static_cast<float>(bar.getHeight())));
        const auto image = tile.createComponentSnapshot(tile.getLocalBounds());
        return image.getPixelAt(bar.getX() - 3, y) != pun::app::theme::background;
    };
    CHECK_FALSE(marker_at(25));
    k1(25);
    CHECK(macro(model, 1) == Approx(0.5f));
    CHECK(marker_at(25));
    k1(40);
    CHECK(marker_at(40));
    CHECK_FALSE(marker_at(25));
    k1(80); // passed 50%: picked up, no marker
    CHECK(macro(model, 1) == Approx(80.0f / 127.0f));
    CHECK_FALSE(marker_at(80));
    CHECK_FALSE(marker_at(40));

    // A real tap on M2's tile, then on its Knob choice: JUMP.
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
        time += 1000;
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };
    click(tile, {64, 70});
    REQUIRE(tab.tab_ui().selected() == 1);
    auto& choice = tab.knob_mode();
    REQUIRE(choice.isShowing());
    CHECK(choice.getHeight() <= 220);
    click(choice, choice.getLocalBounds().getCentre());
    REQUIRE(jumps.size() == 1);
    CHECK(jumps[0] == std::pair<std::size_t, bool>{1, true});
    CHECK(choice.index() == 1);
    // JUMP: no marker, the value at the knob at once.
    REQUIRE(u::set_mod_ctl(model, 1, u::ModCtl::macro_value, 10.0f));
    frame();
    CHECK_FALSE(tab.pickup_hint(1)); // (the selected tile is filled: no pixel check)
    k1(30);
    CHECK(macro(model, 1) == Approx(30.0f / 127.0f));
    window.removeFromDesktop();
}
