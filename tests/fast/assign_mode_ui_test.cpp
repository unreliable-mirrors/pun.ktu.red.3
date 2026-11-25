// Assign mode's overlay (issue #125, ADR 0064, 0162). Without a window: ASN
// on a MODULATORS tile latches it through the tab's callback; the overlay
// outlines TRACK FX's knobs and the editor's knobs of other modulators (not
// the assigning one's), lets the tiles and the switcher's place through,
// assigns on a tap, sets the depth on a drag, shows depths, and DONE ends it;
// the controls never change their own value. Through a real window at
// 1096 x 220 (TRACK FX): a tap on Drive assigns it at +25%, a drag on Level
// sets its depth, a drag back to 0 removes Drive, checked in the engine's
// bank.

#include "AssignMode.h"
#include "Modulators.h"
#include "TrackFx.h"

#include "support/pump_messages.hpp"

#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/ui/assign_mode.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/track_fx.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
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

    // A tap on Drive: +25% (LFO: BI); the Drive itself doesn't move.
    const float drive0 = engine.track_fx(0).slots[1].params.values[DistortionEffect::drive];
    REQUIRE(item(overlay, "trackfx_fx2_drive") != nullptr);
    const auto at = item(overlay, "trackfx_fx2_drive")->rect.getCentre();
    overlay.press_at(at);
    overlay.release_at(at);
    frame();
    const auto drive_target = e::track_fx_address(0, 1, DistortionEffect::drive);
    REQUIRE(bank(engine, 0, drive_target) != nullptr);
    CHECK(bank(engine, 0, drive_target)->depth == Approx(0.25f));
    CHECK(bank(engine, 0, drive_target)->polarity == e::ModPolarity::bi);
    CHECK(engine.track_fx(0).slots[1].params.values[DistortionEffect::drive] == Approx(drive0));
    REQUIRE(item(overlay, "trackfx_fx2_drive")->depth);
    CHECK(*item(overlay, "trackfx_fx2_drive")->depth == Approx(0.25f));

    // A drag on M2's Value: 40 px up, +40%, shown while pressed.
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
    CHECK(bank(engine, 0, value_target)->depth == Approx(0.40f));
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
    REQUIRE(model.set_modulator(2, e::default_modulator_settings(ModType::env))); // M3: UNI
    REQUIRE(model.set_track_fx(0, 1, EffectType::distortion));

    juce::Component window;
    TrackFxComponent tab(model);
    window.setSize(1096, 220);
    tab.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(tab);
    AssignOverlay overlay(model, window);
    window.addToDesktop(0);
    window.setVisible(true);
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
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, p.toFloat(),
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

    // A tap on Drive: +25%, ENV's UNI.
    mouse(drive_at, true);
    mouse(drive_at, false);
    frame();
    REQUIRE(bank(engine, 2, drive_target) != nullptr);
    CHECK(bank(engine, 2, drive_target)->depth == Approx(0.25f));
    CHECK(bank(engine, 2, drive_target)->polarity == e::ModPolarity::uni);

    // A drag up on Level: +36%.
    drag(level_at, -36);
    REQUIRE(bank(engine, 2, level_target) != nullptr);
    CHECK(bank(engine, 2, level_target)->depth == Approx(0.36f));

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
