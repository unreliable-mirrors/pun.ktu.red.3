// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// CHANNELS in SHAPE as a JUCE component (issue #295, ADR 0337): a tap on
// the tile and a press of its learned control step STEREO, L, R, MONO on
// the engine's zone; the wave is drawn again from the channels played; a
// mono sample shows no tile and its learned control does nothing.

#include "Shape.h"
#include "ShapeControls.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <chrono>
#include <vector>

using pun::app::ShapeComponent;
using pun::engine::SoundChannels;
using pun::engine::SoundSlot;
using pun::ui::ShapeCtl;

TEST_CASE("channels ui: the tile and its learned control step the engine's CHANNELS; the wave follows",
          "[ui][shape][channels][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    constexpr double rate = 48000.0;
    pun::engine::Engine engine;
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // Track 1: a stereo take (L silent). Track 2: a mono sample.
    std::vector<float> l(96000, 0.0f);
    std::vector<float> r(96000, 0.5f);
    pun::engine::SamplerZone z;
    z.source = pun::engine::Sample::make_stereo(rate, l, r);
    z.sample = z.source;
    REQUIRE(model.publish_zone(0, z));
    pun::engine::SamplerZone m;
    m.source = pun::engine::Sample::make_mono(rate, r);
    m.sample = m.source;
    REQUIRE(model.publish_zone(1, m));

    // As wide as at 1920: every row on one page.
    juce::Component window;
    ShapeComponent shape(model);
    window.setSize(1440, 652);
    shape.setBounds(0, 0, 1440, 652);
    window.addAndMakeVisible(shape);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        shape.tick(model.update(now), now);
    };
    const auto wait_wave = [&](SoundChannels ch) {
        return pun::test::pump_messages_until(
            [&] {
                frame();
                return shape.wave_ready(0) && shape.sounds()[0].channels == ch && shape.wave_channels(0) == ch;
            },
            std::chrono::seconds(10));
    };
    frame();
    auto& controls = shape.controls();
    REQUIRE(controls.control(ShapeCtl::channels) != nullptr);
    REQUIRE(controls.control(ShapeCtl::channels)->isShowing());
    CHECK_FALSE(controls.control(ShapeCtl::channels)->getWantsKeyboardFocus());
    CHECK(wait_wave(SoundChannels::stereo));

    // A tap on the tile: L.
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto at = window.getLocalPoint(controls.control(ShapeCtl::channels),
                                         controls.control(ShapeCtl::channels)->getLocalBounds().getCentre());
    for (const bool down : {true, false}) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(),
                              down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    }
    frame();
    CHECK(engine.track_zone(0)->shape.channels == SoundChannels::left);
    CHECK(wait_wave(SoundChannels::left));

    // Its learned control: a press steps on, R then MONO then STEREO.
    pun::engine::AppAction press;
    press.name = "shape_channels";
    press.pressed = true;
    for (const auto want : {SoundChannels::right, SoundChannels::mono, SoundChannels::stereo}) {
        shape.perform(press);
        frame();
        CHECK(engine.track_zone(0)->shape.channels == want);
        CHECK(wait_wave(want));
    }
    // A release does nothing.
    press.pressed = false;
    shape.perform(press);
    frame();
    CHECK(engine.track_zone(0)->shape.channels == SoundChannels::stereo);

    // The mono sample: no tile, and the learned control does nothing.
    REQUIRE(model.select_track(1));
    frame();
    frame();
    CHECK_FALSE(controls.control(ShapeCtl::channels)->isShowing());
    press.pressed = true;
    shape.perform(press);
    frame();
    CHECK(engine.track_zone(1)->shape.channels == SoundChannels::stereo);

    window.removeFromDesktop();
}
