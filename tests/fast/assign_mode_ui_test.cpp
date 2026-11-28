// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Assign mode's overlay (issue #125, ADR 0064, 0162). Without a window: ASN
// on a MODULATORS tile latches it through the tab's callback; the overlay
// outlines TRACK FX's knobs and the editor's knobs of other modulators (not
// the assigning one's), lets the tiles and the switcher's place through,
// assigns on a tap, scales the range on a drag, shows ranges, and DONE ends it;
// the controls never change their own value. Through a real window at
// 1096 x 220 (TRACK FX): a tap on Drive assigns ENV's 0..+25%, a drag on Level
// sets its range, a drag back to 0 removes Drive, checked in the engine's
// bank.

#include "AssignMode.h"
#include "FreeKnob.h"
#include "Modulators.h"
#include "TrackFx.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"
#include "support/ui_clock.hpp"

#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/ui/assign_mode.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/track_fx.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>

using Catch::Approx;
using pun::app::AssignOverlay;
using pun::app::ModulatorsComponent;
using pun::app::TfxPart;
using pun::app::TrackFxComponent;
using pun::engine::DistortionEffect;
using pun::engine::EffectType;
using pun::engine::ModType;

namespace {

namespace e = pun::engine;
namespace u = pun::ui;

const e::ModAssignment* bank(const e::Engine& engine, std::size_t m, const e::ModAddress& t)
{
    const auto& b = engine.modulation();
    const auto i = b.find(m, t, false);
    return i < b.assignment_count() ? &b.assignments()[i] : nullptr;
}

// An assignment's range, "FROM..TO" ("-0.250..0.250"); "none" (ADR 0188).
std::string rs(const e::ModAssignment* a)
{
    if (a == nullptr) {
        return "none";
    }
    char b[48];
    const auto z = [](float v) { return std::abs(v) < 5e-4f ? 0.0f : v; };
    std::snprintf(b, sizeof b, "%.3f..%.3f", static_cast<double>(z(a->from)), static_cast<double>(z(a->to)));
    return b;
}

const AssignOverlay::Item* item(const AssignOverlay& o, const std::string& action)
{
    const auto& items = o.items();
    const auto it = std::find_if(items.begin(), items.end(), [&](const auto& i) { return i.action == action; });
    return it == items.end() ? nullptr : &*it;
}

} // namespace

TEST_CASE("assign mode ui: ASN latches; outlines, pass-through, tap, drag and DONE without a window",
          "[ui][assign]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    REQUIRE(model.set_modulator(0, e::default_modulator_settings(ModType::lfo)));
    REQUIRE(model.set_modulator(1, e::default_modulator_settings(ModType::macro)));
    REQUIRE(model.set_track_fx(0, 1, EffectType::distortion));

    // The frame's stand-in: a 48 px bar, MODULATORS (1096 x 220), TRACK FX
    // (1096 x 220) under it.
    juce::Component root;
    root.setBounds(0, 0, 1096, 488);
    ModulatorsComponent mods(model);
    TrackFxComponent fx(model);
    root.addAndMakeVisible(mods);
    root.addAndMakeVisible(fx);
    mods.setBounds(0, 48, 1096, 220);
    fx.setBounds(0, 268, 1096, 220);
    AssignOverlay overlay(model, root);
    overlay.banner_area = [] { return std::optional<juce::Rectangle<int>>(juce::Rectangle<int>(0, 0, 1096, 48)); };
    overlay.pass_through = [&] {
        std::vector<juce::Rectangle<int>> out{{1000, 0, 96, 48}}; // PANIC's place
        for (const auto& r : mods.assign_pass_rects()) {
            out.push_back(r + mods.getPosition());
        }
        return out;
    };
    overlay.asn_area = [&](std::size_t m) -> std::optional<juce::Rectangle<int>> {
        const auto r = mods.asn_rect(m);
        return r ? std::optional<juce::Rectangle<int>>(*r + mods.getPosition()) : std::nullopt;
    };
    int changes = 0;
    overlay.on_active = [&](bool) { ++changes; };
    mods.on_asn = [&](std::size_t m) { overlay.latch(m); };

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        const auto dirty = model.update(now);
        mods.tick(dirty, now);
        fx.tick(dirty, now);
        overlay.tick();
    };
    frame();
    CHECK_FALSE(overlay.isVisible());
    CHECK_FALSE(overlay.hitTest(500, 300));

    // ASN on M1's tile: selects it and latches assign mode.
    auto& tile = mods.tile(0);
    const auto asn = u::mod_tile_zones(tile.getWidth(), tile.getHeight(), false).asn;
    mods.part_released(tile, u::PressGesture::Release::tap, {asn.x + asn.w / 2, asn.y + asn.h / 2});
    frame();
    REQUIRE(overlay.active());
    CHECK(overlay.mode().modulator() == 0);
    CHECK(changes == 1);
    CHECK(overlay.isVisible());
    CHECK(overlay.getBounds() == root.getLocalBounds());
    CHECK(overlay.banner_text().startsWith("ASSIGN M01 LFO"));
    CHECK(overlay.done_rect().getRight() <= 1000 - 8); // left of PANIC
    CHECK(overlay.done_rect().getY() >= 0);

    // The outlines: TRACK FX's Drive, Tone, Out, Mix, the channel's knobs; not
    // Type (a choice); not M1's own editor knobs (M1 selected).
    const auto drive_ctl = *u::track_fx_control_index(EffectType::distortion, "drive");
    const auto type_ctl = *u::track_fx_control_index(EffectType::distortion, "type");
    const auto* drive = item(overlay, "trackfx_fx2_drive");
    REQUIRE(drive != nullptr);
    CHECK(drive->address == e::track_fx_address(0, 1, DistortionEffect::drive));
    auto* drive_knob = fx.slot_control(1, drive_ctl);
    REQUIRE(drive_knob != nullptr);
    CHECK(drive->rect == root.getLocalArea(drive_knob, drive_knob->getLocalBounds()));
    CHECK(item(overlay, "trackfx_fx2_mix") != nullptr);
    CHECK(item(overlay, "trackfx_level") != nullptr);
    CHECK(std::none_of(overlay.items().begin(), overlay.items().end(),
                       [](const auto& i) { return i.action.find("type") != std::string::npos; }));
    CHECK(std::none_of(overlay.items().begin(), overlay.items().end(),
                       [](const auto& i) { return i.action.starts_with("mod_m01"); }));
    (void)type_ctl;

    // Pass-through: the tiles and PANIC; the rest is the overlay's.
    const auto tile1 = root.getLocalArea(&mods.tile(1), mods.tile(1).getLocalBounds()).getCentre();
    CHECK_FALSE(overlay.hitTest(tile1.x, tile1.y));
    CHECK_FALSE(overlay.hitTest(1040, 20));
    CHECK(overlay.hitTest(drive->rect.getCentreX(), drive->rect.getCentreY()));
    CHECK(overlay.hitTest(500, 20)); // the banner

    // M2 selected (a tap on its tile, which passes through): its editor's
    // knobs are M1's targets.
    mods.part_released(mods.tile(1), u::PressGesture::Release::tap, {64, 70});
    frame();
    REQUIRE(mods.tab_ui().selected() == 1);
    REQUIRE(overlay.active()); // a select doesn't end it
    const auto value_action = u::mod_action_name({u::ModAction::Kind::ctl, 1, u::ModCtl::macro_value});
    const auto* value = item(overlay, value_action);
    REQUIRE(value != nullptr);
    CHECK(value->address == e::modulator_setting_address(1, static_cast<std::size_t>(e::MacroSetting::value)));

    // A tap on Drive: LFO's -25..+25% (ADR 0188); the Drive itself doesn't move.
    const float drive0 = engine.track_fx(0).slots[1].params.values[DistortionEffect::drive];
    REQUIRE(item(overlay, "trackfx_fx2_drive") != nullptr);
    const auto at = item(overlay, "trackfx_fx2_drive")->rect.getCentre();
    overlay.press_at(at);
    overlay.release_at(at);
    frame();
    const auto drive_target = e::track_fx_address(0, 1, DistortionEffect::drive);
    REQUIRE(bank(engine, 0, drive_target) != nullptr);
    CHECK(rs(bank(engine, 0, drive_target)) == "-0.250..0.250"); // LFO's default range
    CHECK(engine.track_fx(0).slots[1].params.values[DistortionEffect::drive] == Approx(drive0));
    REQUIRE(item(overlay, "trackfx_fx2_drive")->range);
    CHECK(*item(overlay, "trackfx_fx2_drive")->range == e::ModRange{-0.25f, 0.25f});

    // A drag on M2's Value: 40 px up, a span of 40% (-20..+20%), shown while pressed.
    const auto v = item(overlay, value_action)->rect.getCentre();
    const auto value_target = e::modulator_setting_address(1, static_cast<std::size_t>(e::MacroSetting::value));
    const float value0 = model.modulators().settings[1].values[static_cast<std::size_t>(e::MacroSetting::value)];
    overlay.press_at(v);
    overlay.drag_to(v.translated(0, -20));
    CHECK(item(overlay, value_action)->pressed);
    overlay.drag_to(v.translated(0, -40));
    overlay.release_at(v.translated(0, -40));
    frame();
    REQUIRE(bank(engine, 0, value_target) != nullptr);
    CHECK(rs(bank(engine, 0, value_target)) == "-0.200..0.200"); // a span of 40%
    CHECK(model.modulators().settings[1].values[static_cast<std::size_t>(e::MacroSetting::value)] == Approx(value0));
    CHECK_FALSE(item(overlay, value_action)->pressed);

    // A press outside any target does nothing.
    overlay.press_at({500, 200});
    overlay.release_at({500, 200});
    CHECK(model.modulators().targets[0] == 2);

    // ASN of M2 switches to it: M2's own editor knobs drop out.
    mods.part_released(mods.tile(1), u::PressGesture::Release::tap, {asn.x + asn.w / 2, asn.y + asn.h / 2});
    frame();
    CHECK(overlay.mode().modulator() == 1);
    CHECK(item(overlay, value_action) == nullptr);
    CHECK(overlay.banner_text().startsWith("ASSIGN M02 MACRO"));

    // DONE ends it.
    const auto done = overlay.done_rect().getCentre();
    overlay.press_at(done);
    overlay.release_at(done);
    frame();
    CHECK_FALSE(overlay.active());
    CHECK_FALSE(overlay.isVisible());
    CHECK(overlay.items().empty());

    // ASN again latches, ASN of the same ends; a cleared modulator ends it too.
    mods.on_asn(0);
    CHECK(overlay.active());
    mods.on_asn(0);
    CHECK_FALSE(overlay.active());
    mods.on_asn(1);
    REQUIRE(model.clear_modulator(1));
    frame();
    CHECK_FALSE(overlay.active());
    // An empty slot doesn't latch.
    mods.on_asn(5);
    CHECK_FALSE(overlay.active());
}

TEST_CASE("assign mode ui: a tap and drags on TRACK FX in a 220 px window write the bank", "[ui][assign][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    REQUIRE(model.set_modulator(2, e::default_modulator_settings(ModType::env))); // M3: 0..+25%
    REQUIRE(model.set_track_fx(0, 1, EffectType::distortion));

    juce::Component window;
    TrackFxComponent tab(model);
    window.setSize(1096, 220);
    tab.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(tab);
    AssignOverlay overlay(model, window);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        tab.tick(model.update(now), now);
        overlay.tick();
    };
    frame();
    overlay.latch(2);
    frame();
    REQUIRE(overlay.active());

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> p, bool down) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p.toFloat(),
                              down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto drag = [&](juce::Point<int> from, int dy) {
        mouse(from, true);
        for (int s = 1; s <= 4; ++s) {
            mouse(from.translated(0, dy * s / 4), true);
        }
        mouse(from.translated(0, dy), false);
        frame();
    };

    auto* drive = tab.slot_control(1, *u::track_fx_control_index(EffectType::distortion, "drive"));
    auto* level = tab.end_control(u::EndCtl::level);
    REQUIRE(drive != nullptr);
    REQUIRE(level != nullptr);
    REQUIRE(drive->isShowing());
    REQUIRE(level->isShowing());
    const auto drive_at = window.getLocalPoint(drive, drive->getLocalBounds().getCentre());
    const auto level_at = window.getLocalPoint(level, level->getLocalBounds().getCentre());
    const float drive0 = engine.track_fx(0).slots[1].params.values[DistortionEffect::drive];
    const float level0 = engine.track_channel(0).level_db;
    const auto drive_target = e::track_fx_address(0, 1, DistortionEffect::drive);
    const auto level_target = e::channel_address(0, e::ChannelParam::level);

    // A tap on Drive: ENV's 0..+25%.
    mouse(drive_at, true);
    mouse(drive_at, false);
    frame();
    REQUIRE(bank(engine, 2, drive_target) != nullptr);
    CHECK(rs(bank(engine, 2, drive_target)) == "0.000..0.250"); // ENV's default range

    // A drag up on Level: 0..+36%.
    drag(level_at, -36);
    REQUIRE(bank(engine, 2, level_target) != nullptr);
    CHECK(rs(bank(engine, 2, level_target)) == "0.000..0.360");

    // Drive picked up and dragged down 25 px: 0, removed.
    drag(drive_at, 25);
    CHECK(bank(engine, 2, drive_target) == nullptr);
    CHECK(engine.modulation().targets_of(2) == 1);

    // The controls kept their values.
    CHECK(engine.track_fx(0).slots[1].params.values[DistortionEffect::drive] == Approx(drive0));
    CHECK(engine.track_channel(0).level_db == Approx(level0));

    overlay.end();
    frame();
    CHECK_FALSE(overlay.isVisible());
    window.removeFromDesktop();
}

// Issue #127 without a window, through the frame's routing of learned
// actions (FrameComponent::attach_inputs: free_knob to the free knob, a
// value action to the overlay's hold first, else to its block): a long press
// on ASN is one-shot; a held learned ASN pad lets a learned knob and a free
// knob assign with the turn's span, the controls kept; its release ends it;
// a short tap of the pad latches.
TEST_CASE("assign mode ui: a long press on ASN is one-shot; a held ASN pad and turned knobs assign", "[ui][assign]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    REQUIRE(model.set_modulator(0, e::default_modulator_settings(ModType::lfo)));
    REQUIRE(model.set_modulator(2, e::default_modulator_settings(ModType::env)));
    REQUIRE(model.set_track_fx(0, 1, EffectType::distortion));

    juce::Component root;
    root.setBounds(0, 0, 1096, 488);
    ModulatorsComponent mods(model);
    TrackFxComponent fx(model);
    root.addAndMakeVisible(mods);
    root.addAndMakeVisible(fx);
    mods.setBounds(0, 48, 1096, 220);
    fx.setBounds(0, 268, 1096, 220);
    AssignOverlay overlay(model, root);
    pun::app::FreeKnobController knob(root);
    double now = 0.0;
    int changes = 0;
    overlay.on_active = [&](bool) { ++changes; };

    // The frame's wiring.
    mods.on_asn = [&](std::size_t m) { overlay.latch(m); };
    mods.on_asn_hold = [&](std::size_t m) { overlay.latch_one_shot(m); };
    mods.on_asn_pad = [&](std::size_t m, bool pressed) { overlay.pad(m, pressed, now); };
    const auto perform = [&](const e::AppAction& a) {
        if (const auto mod = u::parse_mod_action(a.name)) {
            mods.perform(*mod, a);
        } else if (const auto t = u::parse_track_fx_action(a.name)) {
            fx.perform(*t, a);
        }
    };
    knob.read = [&](const std::string& action) -> std::optional<float> {
        const auto a = u::parse_track_fx_action(action);
        return a ? fx.knob_normal(*a) : std::nullopt;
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
        if (a.continuous && overlay.learned_turn(a)) {
            return;
        }
        perform(a);
    };
    // The mapping: a pad learned as M1's ASN, CC 74 as Drive; CC 20 is free.
    auto mapping = e::default_mapping();
    const auto asn1 = u::mod_action_name({u::ModAction::Kind::asn, 0});
    mapping.bindings.insert(mapping.bindings.begin(), {"midi:ch1:note:36", e::app_action(asn1)});
    mapping.bindings.insert(mapping.bindings.begin(), {"midi:ch1:cc:74", e::app_value_action("trackfx_fx2_drive")});
    e::InputMapper mapper(mapping);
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
    const auto pad = [&](bool down) {
        send(down ? e::ControlEvent::press("midi:ch1:note:36", 1.0f) : e::ControlEvent::release("midi:ch1:note:36"));
    };
    const auto frame = [&] {
        now += 20.0;
        const auto dirty = model.update(now);
        mods.tick(dirty, now);
        fx.tick(dirty, now);
        knob.tick(now);
        overlay.tick();
    };
    frame();
    const auto drive_target = e::track_fx_address(0, 1, DistortionEffect::drive);
    const auto level_target = e::channel_address(0, e::ChannelParam::level);
    const auto drive_value = [&] { return engine.track_fx(0).slots[1].params.values[DistortionEffect::drive]; };

    // A long press on a tile's body does nothing; its release is a slow tap.
    mods.part_long_pressed(mods.tile(2), {64, 70});
    CHECK_FALSE(overlay.active());
    mods.part_released(mods.tile(2), u::PressGesture::Release::long_press, {64, 70});
    CHECK(mods.tab_ui().selected() == 2);
    CHECK_FALSE(overlay.active());

    // A long press on M1's ASN: selects it, one-shot.
    auto& tile = mods.tile(0);
    const auto z = u::mod_tile_zones(tile.getWidth(), tile.getHeight(), false).asn;
    const juce::Point<int> asn(z.x + z.w / 2, z.y + z.h / 2);
    mods.part_long_pressed(tile, asn);
    frame();
    REQUIRE(overlay.active());
    CHECK(overlay.mode().one_shot());
    CHECK(overlay.isVisible());
    CHECK(mods.tab_ui().selected() == 0);
    CHECK(overlay.banner_text().startsWith("ASSIGN M01 LFO ONCE"));
    // Releasing ASN doesn't end it.
    mods.part_released(tile, u::PressGesture::Release::long_press, asn);
    frame();
    REQUIRE(overlay.active());
    // A tap on Drive: -25..+25%, and one-shot ends.
    REQUIRE(item(overlay, "trackfx_fx2_drive") != nullptr);
    const auto at = item(overlay, "trackfx_fx2_drive")->rect.getCentre();
    overlay.press_at(at);
    overlay.release_at(at);
    frame();
    REQUIRE(bank(engine, 0, drive_target) != nullptr);
    CHECK(rs(bank(engine, 0, drive_target)) == "-0.250..0.250"); // LFO's default range
    CHECK_FALSE(overlay.active());
    CHECK_FALSE(overlay.isVisible());
    CHECK(changes == 2);

    // CC 74 before the hold moves Drive (and says where the knob is).
    const float drive_start = drive_value();
    cc(74, 64);
    frame();
    const float drive0 = drive_value();
    CHECK(drive0 != Approx(drive_start));
    knob.touch("trackfx_level"); // the free knob's target: the track's Level
    cc(20, 50);                  // CC 20's first message: where it is
    frame();
    const float level0 = engine.track_channel(0).level_db;

    // The pad held: assign mode shows, for turning.
    pad(true);
    frame();
    REQUIRE(overlay.active());
    CHECK(overlay.mode().holding());
    CHECK(overlay.isVisible());
    CHECK(overlay.banner_text() == juce::String::fromUTF8("ASSIGN M01 LFO \xc2\xb7 TURN A KNOB FOR RANGE"));
    // The learned knob +32: Drive's span of 50% picked up, 32% more; Drive itself stays.
    cc(74, 96);
    frame();
    CHECK(rs(bank(engine, 0, drive_target)) == "-0.410..0.410");
    CHECK(drive_value() == Approx(drive0));
    CHECK(overlay.hold_action() == "trackfx_fx2_drive");
    REQUIRE(item(overlay, "trackfx_fx2_drive") != nullptr);
    CHECK(item(overlay, "trackfx_fx2_drive")->pressed);
    REQUIRE(item(overlay, "trackfx_fx2_drive")->range);
    CHECK(rs(bank(engine, 0, drive_target)) == "-0.410..0.410");
    CHECK(item(overlay, "trackfx_fx2_drive")->range->to == Approx(0.41f));
    // The free knob -20 on Level: a span of -20% (+10..-10%), the Level kept.
    cc(20, 30);
    frame();
    REQUIRE(bank(engine, 0, level_target) != nullptr);
    CHECK(rs(bank(engine, 0, level_target)) == "0.100..-0.100");
    CHECK(engine.track_channel(0).level_db == Approx(level0));
    CHECK(overlay.hold_action() == "trackfx_level");
    CHECK_FALSE(item(overlay, "trackfx_fx2_drive")->pressed);

    // Released: it ends; the knobs move their controls again, from where they are.
    pad(false);
    frame();
    CHECK_FALSE(overlay.active());
    CHECK_FALSE(overlay.isVisible());
    cc(74, 100);
    frame();
    CHECK(drive_value() != Approx(drive0));
    cc(20, 40); // +10 steps from 30 (not from 50): the Level moves up
    frame();
    CHECK(engine.track_channel(0).level_db > level0);
    CHECK(rs(bank(engine, 0, drive_target)) == "-0.410..0.410");
    CHECK(rs(bank(engine, 0, level_target)) == "0.100..-0.100");

    // A short tap of the pad latches (0162); the pad again ends it.
    pad(true);
    now += 10.0;
    pad(false);
    frame();
    CHECK(overlay.active());
    CHECK_FALSE(overlay.mode().holding());
    CHECK(overlay.banner_text().startsWith(juce::String::fromUTF8("ASSIGN M01 LFO \xc2\xb7 TAP A CONTROL")));
    pad(true);
    pad(false);
    frame();
    CHECK_FALSE(overlay.active());
}

// Issue #127 through a real window 220 px tall: a press held on M1's ASN
// latches one-shot assign mode while it is still down; after the release a
// tap on another modulator's Value assigns it and ends the mode.
TEST_CASE("assign mode ui: a long press on ASN in a 220 px window is one-shot", "[ui][assign][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    REQUIRE(model.set_modulator(0, e::default_modulator_settings(ModType::lfo)));
    REQUIRE(model.set_modulator(1, e::default_modulator_settings(ModType::macro)));

    juce::Component window;
    ModulatorsComponent mods(model);
    window.setSize(1096, 220);
    mods.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(mods);
    AssignOverlay overlay(model, window);
    overlay.pass_through = [&] { return mods.assign_pass_rects(); };
    mods.on_asn = [&](std::size_t m) { overlay.latch(m); };
    mods.on_asn_hold = [&](std::size_t m) { overlay.latch_one_shot(m); };
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        mods.tick(model.update(now), now);
        overlay.tick();
    };
    frame();
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> p, bool down) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p.toFloat(),
                              down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto tile2 = window.getLocalArea(&mods.tile(1), mods.tile(1).getLocalBounds());
    const auto body2 = juce::Point<int>(tile2.getCentreX(), tile2.getBottom() - 6);

    // M2 selected (a tap on its tile's body).
    mouse(body2, true);
    mouse(body2, false);
    frame();
    REQUIRE(mods.tab_ui().selected() == 1);

    // Held on M1's ASN: after the long press, one-shot while still down.
    auto& tile = mods.tile(0);
    const auto z = u::mod_tile_zones(tile.getWidth(), tile.getHeight(), false).asn;
    const auto asn = window.getLocalPoint(&tile, juce::Point<int>(z.x + z.w / 2, z.y + z.h / 2));
    mouse(asn, true);
    // Still a press until the UI clock passes 500 ms (issue #166: the test's
    // clock, so the machine's load doesn't decide), then the long-press
    // timer latches it.
    CHECK_FALSE(pun::test::pump_messages_until([&] { return overlay.active(); }, std::chrono::milliseconds(100)));
    pun::test::advance_ui_clock(600.0);
    CHECK(pun::test::pump_messages_until([&] { return overlay.active(); }, std::chrono::seconds(10)));
    frame();
    REQUIRE(overlay.active());
    CHECK(overlay.mode().one_shot());
    CHECK(mods.tab_ui().selected() == 0);
    mouse(asn, false);
    frame();
    REQUIRE(overlay.active()); // the release doesn't end it
    CHECK(overlay.isVisible());
    // M2 selected again (its tile passes through), then a tap on its Value.
    mouse(body2, true);
    mouse(body2, false);
    frame();
    REQUIRE(mods.tab_ui().selected() == 1);
    REQUIRE(overlay.active());
    const auto value_action = u::mod_action_name({u::ModAction::Kind::ctl, 1, u::ModCtl::macro_value});
    const auto* value = item(overlay, value_action);
    REQUIRE(value != nullptr);
    const auto v = value->rect.getCentre();
    mouse(v, true);
    mouse(v, false);
    frame();
    const auto target = e::modulator_setting_address(1, static_cast<std::size_t>(e::MacroSetting::value));
    REQUIRE(bank(engine, 0, target) != nullptr);
    CHECK(rs(bank(engine, 0, target)) == "-0.250..0.250");
    CHECK_FALSE(overlay.active());
    CHECK_FALSE(overlay.isVisible());
    window.removeFromDesktop();
}
