// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// FM in SHAPE through a real window (issue #171, ADR 0192): at 1280 the
// envelope switch taps on to FM (its tiles in the amp's places, dim while
// AMOUNT is 0), the page button shows the FM row, AMOUNT drags up from OFF
// and RATIO drags to 3.5 in steps of 0.5, continuous with SHIFT; a CC on
// RATIO lands on a step; all live in the engine.

#include "Shape.h"
#include "ShapeControls.h"
#include "SoundIn.h"

#include "support/desktop_window.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <cmath>

using Catch::Approx;
using pun::app::SoundInComponent;
using pun::ui::EnvView;
using pun::ui::ShapeCtl;

TEST_CASE("fm shape ui: FM chosen, AMOUNT dragged up from OFF, RATIO set in steps and with SHIFT through a real window",
          "[ui][shape][fm][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    REQUIRE(model.set_track_source(0, pun::engine::TrackSource::stereo(0)));

    // 1280's SOUND block.
    juce::Component window;
    SoundInComponent block(model);
    window.setSize(960, 372);
    block.setBounds(0, 0, 960, 372);
    window.addAndMakeVisible(block);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        const auto dirty = model.update(now);
        block.tick(dirty, now);
    };
    REQUIRE(model.make_osc(0));
    frame();
    frame();
    REQUIRE_FALSE(block.showing_sound_in());
    auto& controls = block.shape().controls();
    const auto zone = [&] { return engine.track_zone(0).value(); };
    REQUIRE(zone().fm.amount == 0.0);

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, bool down, juce::ModifierKeys extra = {}) {
        time += 30;
        const auto mods = down ? extra.withFlags(juce::ModifierKeys::leftButtonModifier) : extra;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                              time);
    };
    const auto centre = [&](juce::Component& c) {
        REQUIRE(c.isShowing());
        CHECK_FALSE(c.getWantsKeyboardFocus());
        return window.getLocalPoint(&c, c.getLocalBounds().getCentre());
    };
    const auto click = [&](juce::Component& c) {
        const auto at = centre(c);
        time += 1000;
        mouse(at, true);
        mouse(at, false);
        frame();
        frame();
    };
    const auto control = [&](ShapeCtl c) -> pun::app::Control& {
        auto* p = controls.control(c);
        REQUIRE(p != nullptr);
        return *p;
    };
    // Drags a tile up a px at a time until `done` (at most 300 px).
    const auto drag_until = [&](ShapeCtl c, auto done, juce::ModifierKeys extra = {}) {
        juce::ModifierKeys::currentModifiers = extra;
        const auto from = centre(control(c));
        time += 1000;
        mouse(from, true, extra);
        int moved = 0;
        for (int k = 1; k <= 300 && !done(); ++k) {
            moved = k;
            mouse(from - juce::Point<int>(0, k), true, extra);
            frame();
        }
        mouse(from - juce::Point<int>(0, moved), false, extra);
        juce::ModifierKeys::currentModifiers = juce::ModifierKeys();
        frame();
        return moved;
    };

    // AMP -> FILTER -> FM: the FM envelope's tiles in the amp's places, VEL
    // beside; dim while AMOUNT is 0. Nothing in the zone changes.
    const auto attack_bounds = control(ShapeCtl::attack).getBounds();
    click(control(ShapeCtl::envelope));
    click(control(ShapeCtl::envelope));
    CHECK(controls.env_view() == EnvView::fm);
    CHECK_FALSE(control(ShapeCtl::attack).isShowing());
    CHECK(control(ShapeCtl::fm_attack).isShowing());
    CHECK(control(ShapeCtl::fm_vel).isShowing());
    CHECK(control(ShapeCtl::fm_attack).getBounds() == attack_bounds);
    CHECK(control(ShapeCtl::fm_attack).dim());
    CHECK(zone().fm == pun::engine::FmSettings{});

    // 1280: the FM row is on page 2 (of 3: the pitch envelope's, issue #334).
    CHECK(controls.pages() == 3);
    CHECK_FALSE(control(ShapeCtl::fm_amount).isShowing());
    click(controls.page_button());
    CHECK(controls.page() == 1);
    REQUIRE(control(ShapeCtl::fm_amount).isShowing());
    CHECK(control(ShapeCtl::fm_ratio).dim());
    CHECK_FALSE(control(ShapeCtl::fm_amount).dim());

    // AMOUNT up from OFF: FM on, the row lit.
    drag_until(ShapeCtl::fm_amount, [&] { return zone().fm.amount >= 2.0; });
    CHECK(zone().fm.amount >= 2.0);
    CHECK(zone().fm.amount < 2.5);
    CHECK_FALSE(control(ShapeCtl::fm_ratio).dim());

    // RATIO dragged up to 3.5: every value on the way a step of 0.5.
    bool on_steps = true;
    drag_until(ShapeCtl::fm_ratio, [&] {
        const double r = zone().fm.ratio;
        on_steps = on_steps && std::fmod(r, 0.5) == 0.0;
        return r >= 3.5;
    });
    CHECK(on_steps);
    CHECK(zone().fm.ratio == 3.5);
    auto* ratio = dynamic_cast<pun::app::ValueControl*>(&control(ShapeCtl::fm_ratio));
    REQUIRE(ratio != nullptr);
    CHECK(ratio->value() == 3.5f);
    CHECK(ratio->knob_action() == "shape_fm_ratio"); // a free-knob, assign and bracket target

    // With SHIFT (a fine drag) it moves off the steps.
    drag_until(ShapeCtl::fm_ratio, [&] { return zone().fm.ratio > 3.5; }, juce::ModifierKeys(juce::ModifierKeys::shiftModifier));
    const double fine = zone().fm.ratio;
    CHECK(fine > 3.5);
    CHECK(fine < 3.75);
    CHECK(std::fmod(fine, 0.5) != 0.0);

    // A learned CC on RATIO lands on a step.
    pun::engine::AppAction cc;
    cc.name = "shape_fm_ratio";
    cc.continuous = true;
    cc.value = 0.5f;
    controls.perform(*pun::ui::parse_shape_action(cc.name), cc);
    frame();
    frame();
    CHECK(std::fmod(zone().fm.ratio, 0.5) == 0.0);
    CHECK(zone().fm.ratio == Approx(3.0).margin(0.5));
    CHECK(zone().fm.amount >= 2.0); // the rest as it was

    CHECK_FALSE(block.hasKeyboardFocus(true));
    window.removeFromDesktop();
}
