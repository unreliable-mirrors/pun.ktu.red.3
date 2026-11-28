// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Modulation brackets on the target controls (issue #126, ADR 0064, 0147,
// 0163): the driver. Without a window: it finds TRACK FX's knobs on screen
// by their value actions, sets the readout's brackets on the assigned ones
// only (bank order, tags, dashed when off), follows the selected track,
// leaves the fill at the player's value, updates at ~30 Hz (at once when the
// bank changes), repaints nothing when nothing changed, clears a removed
// assignment and a hidden block, and stays visible under assign mode.
// Through a real window at 1096 x 220: a bracket appears on TRACK FX's Drive
// after assigning through the engine (lavender pixels on the tile's right
// edge).

#include "AssignMode.h"
#include "Controls.h"
#include "ModBrackets.h"
#include "Theme.h"
#include "TrackFx.h"

#include "support/desktop_window.hpp"

#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/ui/mod_brackets.hpp>
#include <pun/ui/track_fx.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <vector>

using Catch::Approx;
using pun::app::AssignOverlay;
using pun::app::ModBracketsDriver;
using pun::app::TrackFxComponent;
using pun::app::ValueControl;
using pun::engine::DistortionEffect;
using pun::engine::EffectType;
using pun::engine::ModType;

namespace {

namespace e = pun::engine;
namespace u = pun::ui;

void render(e::Engine& engine)
{
    std::vector<float> l(64);
    std::vector<float> r(64);
    float* out[] = {l.data(), r.data()};
    for (int i = 0; i < 8; ++i) {
        engine.render(nullptr, 0, out, 2, 64);
    }
    e::Event ev{};
    while (engine.pop_event(ev)) {
    }
}

bool assign(u::ViewModel& model, std::size_t m, const e::ModAddress& t, float depth, bool sel = false)
{
    e::ModAssignment a;
    a.modulator = static_cast<std::uint8_t>(m);
    a.target = t;
    a.from = -depth;
    a.to = depth;
    a.follow_selected = sel;
    return model.assign_modulation(a);
}

ValueControl* knob(TrackFxComponent& fx, std::size_t slot, const char* key)
{
    return dynamic_cast<ValueControl*>(fx.slot_control(slot, *u::track_fx_control_index(EffectType::distortion, key)));
}

int lavender_pixels(juce::Component& c)
{
    const auto img = c.createComponentSnapshot(c.getLocalBounds(), false, 1.0f);
    int n = 0;
    for (int y = 0; y < img.getHeight(); ++y) {
        for (int x = 0; x < img.getWidth(); ++x) {
            if (img.getPixelAt(x, y) == pun::app::theme::lavender) {
                ++n;
            }
        }
    }
    return n;
}

} // namespace

TEST_CASE("mod brackets ui: the driver sets the readout's brackets on the targets on screen", "[ui][mod-brackets]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    REQUIRE(model.set_modulator(0, e::default_modulator_settings(ModType::macro)));
    // MACROs: their outputs stand still (an LFO would move the value line).
    REQUIRE(model.set_modulator(2, e::default_modulator_settings(ModType::macro)));
    auto off = e::default_modulator_settings(ModType::macro);
    off.on = false;
    REQUIRE(model.set_modulator(4, off));
    REQUIRE(model.set_track_fx(0, 1, EffectType::distortion));
    REQUIRE(model.set_track_fx(1, 1, EffectType::distortion));

    juce::Component root;
    root.setBounds(0, 0, 1096, 220);
    TrackFxComponent fx(model);
    root.addAndMakeVisible(fx);
    fx.setBounds(0, 0, 1096, 220);
    ModBracketsDriver driver(model, root);

    double now = 0.0;
    const auto frame = [&](double step = 40.0) {
        render(engine);
        now += step;
        const auto dirty = model.update(now);
        fx.tick(dirty, now);
        driver.tick(now, (dirty & u::dirty_modulators) != 0);
    };
    frame();
    // No assignments: nothing walked.
    CHECK(driver.walks() == 0);
    auto* drive = knob(fx, 1, "drive");
    auto* tone = knob(fx, 1, "tone");
    REQUIRE(drive != nullptr);
    REQUIRE(tone != nullptr);
    CHECK(drive->mod_brackets().empty());

    // M3 and M5 (off) on T01 FX2 Drive; M1 on T02's (not on screen).
    const auto drive_t = e::track_fx_address(0, 1, DistortionEffect::drive);
    REQUIRE(assign(model, 2, drive_t, 0.3f));
    REQUIRE(assign(model, 4, drive_t, 0.2f));
    REQUIRE(assign(model, 0, e::track_fx_address(1, 1, DistortionEffect::drive), 0.5f));
    frame();
    frame();
    // The walk found the targets on screen by their value actions.
    const auto& targets = driver.targets();
    const auto found = std::find_if(targets.begin(), targets.end(), [&](const auto& t) { return t.control == drive; });
    REQUIRE(found != targets.end());
    CHECK(found->address == drive_t);
    CHECK(std::any_of(targets.begin(), targets.end(),
                      [](const auto& t) { return t.address == e::channel_address(0, e::ChannelParam::level); }));

    const auto& b = drive->mod_brackets();
    REQUIRE(b.total == 2);
    CHECK(b.tag == "M3 M5");
    CHECK(b.shown[0].on);
    CHECK_FALSE(b.shown[1].on); // dashed
    REQUIRE(b.value);
    // The fill stays the player's value; the bracket is around it.
    CHECK(b.shown[0].span.lo <= drive->normal() + 0.01f);
    CHECK(b.shown[0].span.hi >= drive->normal() - 0.01f);
    CHECK(tone->mod_brackets().empty());

    // Nothing changed: nothing set (no repaint), and the rate is ~30 Hz.
    frame();
    CHECK(driver.changed() == 0);
    const auto walks = driver.walks();
    frame(5.0);
    CHECK(driver.walks() == walks);

    // A new assignment shows at once (the bank changed).
    REQUIRE(assign(model, 0, e::track_fx_address(0, 1, DistortionEffect::tone), 0.4f));
    frame(5.0);
    frame(5.0);
    CHECK(tone->mod_brackets().total == 1);
    CHECK(tone->mod_brackets().tag == "M1");

    // Under assign mode the brackets stay (the overlay's veil leaves its
    // targets clear; the controls draw them).
    AssignOverlay overlay(model, root);
    overlay.latch(0);
    overlay.tick();
    frame();
    CHECK(drive->mod_brackets().total == 2);
    overlay.end();

    // SEL: a following assignment shows on the selected track's control.
    REQUIRE(assign(model, 2, e::track_fx_address(0, 1, DistortionEffect::output), 0.25f, true));
    frame();
    frame();
    auto* out = knob(fx, 1, "out");
    REQUIRE(out != nullptr);
    CHECK(out->mod_brackets().total == 1);

    // Removed: cleared.
    REQUIRE(model.remove_modulation(0, e::track_fx_address(0, 1, DistortionEffect::tone), false));
    frame();
    frame();
    CHECK(tone->mod_brackets().empty());

    // The block hidden: its controls lose theirs.
    fx.setVisible(false);
    frame();
    CHECK(drive->mod_brackets().empty());
    fx.setVisible(true);
    frame();
    CHECK(drive->mod_brackets().total == 2);
}

TEST_CASE("mod brackets ui: a bracket appears on TRACK FX's Drive in a 220 px window", "[ui][mod-brackets][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    REQUIRE(model.set_modulator(2, e::default_modulator_settings(ModType::lfo)));
    REQUIRE(model.set_track_fx(0, 1, EffectType::distortion));

    juce::Component window;
    TrackFxComponent tab(model);
    window.setSize(1096, 220);
    tab.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(tab);
    ModBracketsDriver driver(model, window);
    pun::test::show_on_desktop(window);
    REQUIRE(window.getPeer() != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        render(engine);
        now += 40.0;
        const auto dirty = model.update(now);
        tab.tick(dirty, now);
        driver.tick(now, (dirty & u::dirty_modulators) != 0);
    };
    frame();
    auto* drive = knob(tab, 1, "drive");
    REQUIRE(drive != nullptr);
    REQUIRE(drive->isShowing());
    const int before = lavender_pixels(*drive);

    // Assigned through the engine (as assign mode does): M3 at +40%.
    REQUIRE(assign(model, 2, e::track_fx_address(0, 1, DistortionEffect::drive), 0.4f));
    frame();
    frame();
    REQUIRE(drive->mod_brackets().total == 1);
    CHECK(drive->mod_brackets().tag == "M3");
    const int after = lavender_pixels(*drive);
    CHECK(after > before + 40);
    window.removeFromDesktop();
}
