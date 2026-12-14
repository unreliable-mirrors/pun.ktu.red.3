// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The pitch envelope in SHAPE through a real window (issue #334, ADR 0367,
// 0377): at 1280 the page button reaches the third page with PITCH and
// P.DECAY; PITCH reads OFF, drags up in whole semitones to +24 ST and lights
// P.DECAY; P.DECAY drags; a double-click puts PITCH back to OFF and P.DECAY
// to 100 ms; a learned CC sets PITCH; all live in the engine.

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
#include <vector>

using Catch::Approx;
using pun::app::SoundInComponent;
using pun::ui::ShapeCtl;

TEST_CASE("pitch env shape ui: PITCH and P.DECAY on 1280's third page, dragged, double-clicked and learned",
          "[ui][shape][pitch_env][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    constexpr double rate = 48000.0;
    pun::engine::Engine engine;
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    REQUIRE(model.set_track_source(0, pun::engine::TrackSource::stereo(0)));

    // 1280's SOUND block, a sample on track 1.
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
    {
        std::vector<float> v(96000, 0.25f);
        pun::engine::SamplerZone z;
        z.source = pun::engine::Sample::make_mono(rate, v);
        z.sample = z.source;
        REQUIRE(model.publish_zone(0, z));
    }
    frame();
    frame();
    REQUIRE_FALSE(block.showing_sound_in());
    auto& controls = block.shape().controls();
    const auto zone = [&] { return engine.track_zone(0).value(); };
    REQUIRE(zone().pitch_env == pun::engine::PitchEnvSettings{});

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
        time += 1000; // apart: never a double-click with the click before
        mouse(at, true);
        mouse(at, false);
        frame();
        frame();
    };
    const auto double_click = [&](juce::Component& c) {
        const auto at = centre(c);
        time += 1000;
        mouse(at, true);
        mouse(at, false);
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
    const auto value_control = [&](ShapeCtl c) -> pun::app::TileKnob& {
        auto* v = dynamic_cast<pun::app::TileKnob*>(&control(c));
        REQUIRE(v != nullptr);
        return *v;
    };
    // Drags a tile up a px at a time until `done` (at most 300 px).
    const auto drag_until = [&](ShapeCtl c, auto done) {
        const auto from = centre(control(c));
        time += 1000;
        mouse(from, true);
        int moved = 0;
        for (int k = 1; k <= 300 && !done(); ++k) {
            moved = k;
            mouse(from - juce::Point<int>(0, k), true);
            frame();
        }
        mouse(from - juce::Point<int>(0, moved), false);
        frame();
        return moved;
    };

    // 1280: three pages; PITCH and P.DECAY alone on the third.
    CHECK(controls.pages() == 3);
    CHECK_FALSE(control(ShapeCtl::pitch_env).isShowing());
    click(controls.page_button());
    CHECK_FALSE(control(ShapeCtl::pitch_env).isShowing());
    click(controls.page_button());
    CHECK(controls.page() == 2);
    REQUIRE(control(ShapeCtl::pitch_env).isShowing());
    REQUIRE(control(ShapeCtl::pitch_decay).isShowing());
    CHECK(control(ShapeCtl::pitch_env).getWidth() >= 44);
    CHECK_FALSE(control(ShapeCtl::pitch_env).getBounds().intersects(control(ShapeCtl::pitch_decay).getBounds()));
    CHECK(value_control(ShapeCtl::pitch_env).shown_text() == "   OFF");
    CHECK(value_control(ShapeCtl::pitch_decay).shown_text() == "100 MS");
    CHECK(control(ShapeCtl::pitch_decay).dim());
    CHECK(value_control(ShapeCtl::pitch_env).knob_action() == "shape_pitch_env"); // a free-knob, assign and bracket target

    // PITCH dragged up to +24: every value on the way whole semitones; the
    // engine's zone has it, P.DECAY lit.
    bool whole = true;
    drag_until(ShapeCtl::pitch_env, [&] {
        const double st = zone().pitch_env.semitones;
        whole = whole && st == std::round(st);
        return st >= 24.0;
    });
    CHECK(whole);
    CHECK(zone().pitch_env.semitones >= 24.0);
    CHECK(zone().pitch_env.semitones <= 26.0);
    CHECK_FALSE(control(ShapeCtl::pitch_decay).dim());
    CHECK(value_control(ShapeCtl::pitch_env).shown_text().startsWith("+2"));
    CHECK(value_control(ShapeCtl::pitch_env).shown_text().endsWith(" ST"));

    // P.DECAY dragged up past 200 ms.
    drag_until(ShapeCtl::pitch_decay, [&] { return zone().pitch_env.decay_seconds > 0.2; });
    CHECK(zone().pitch_env.decay_seconds > 0.2);
    CHECK(zone().pitch_env.decay_seconds < 0.5);
    CHECK(value_control(ShapeCtl::pitch_decay).shown_text().endsWith(" MS"));

    // A double-click: back to the defaults, OFF and 100 ms.
    double_click(control(ShapeCtl::pitch_decay));
    CHECK(zone().pitch_env.decay_seconds == Approx(0.1));
    double_click(control(ShapeCtl::pitch_env));
    CHECK(zone().pitch_env.semitones == 0.0);
    CHECK(value_control(ShapeCtl::pitch_env).shown_text() == "   OFF");

    // A learned CC on PITCH: the top is +48 ST, the middle about 0.
    pun::engine::AppAction cc;
    cc.name = "shape_pitch_env";
    cc.continuous = true;
    cc.value = 1.0f;
    controls.perform(*pun::ui::parse_shape_action(cc.name), cc);
    frame();
    frame();
    CHECK(zone().pitch_env.semitones == 48.0);
    CHECK(zone().pitch_env.decay_seconds == Approx(0.1)); // the rest as it was

    CHECK_FALSE(block.hasKeyboardFocus(true));
    window.removeFromDesktop();
}
