// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// KEEP PITCH through a real window (issue #189, ADR 0209, 0216): at 1280 an
// old set's BARS sound (KEEP PITCH off, tape-style) shows KEEP PITCH in
// TEMPO's place, unlit; a tap turns it on in the engine's zone, the readouts
// say STRETCHING until the copy lands and then PITCH KEPT; a second tap turns
// it off. TIME to SPEED: KEEP PITCH goes, TEMPO comes back.

#include "Shape.h"
#include "ShapeControls.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <chrono>
#include <cmath>
#include <string>
#include <vector>

using pun::app::ShapeComponent;
using pun::ui::ShapeCtl;

TEST_CASE("keep pitch ui: BARS, a tap on KEEP PITCH writes the zone, STRETCHING then PITCH KEPT",
          "[ui][shape][stretch][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    constexpr double rate = 48000.0;
    pun::engine::Engine engine;
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // 4 s of a tone (2 bars at 120 BPM) in 1.6 BARS, tape-style: an old set.
    std::vector<float> v(192000);
    for (std::size_t k = 0; k < v.size(); ++k) {
        v[k] = static_cast<float>(0.5 * std::sin(2.0 * 3.14159265358979 * 220.0 * static_cast<double>(k) / rate));
    }
    pun::engine::SamplerZone z;
    z.source = pun::engine::Sample::make_mono(rate, v);
    z.sample = z.source;
    z.shape.mode = pun::engine::TimeMode::bars;
    z.shape.bars = 1.6;
    z.shape.tempo_bpm = 120.0;
    z.shape.keep_pitch = false;
    REQUIRE(model.publish_zone(0, z));

    // 1280's SHAPE block.
    juce::Component window;
    ShapeComponent shape(model);
    window.setSize(960, 372);
    shape.setBounds(0, 0, 960, 372);
    window.addAndMakeVisible(shape);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        const auto dirty = model.update(now);
        shape.tick(dirty, now);
    };
    frame();
    REQUIRE(pun::test::pump_messages_until(
        [&] {
            frame();
            return shape.wave_ready(0);
        },
        std::chrono::seconds(10)));
    auto& controls = shape.controls();
    const auto zone = [&] { return engine.track_zone(0).value(); };
    const auto readout = [&] { return controls.states()[static_cast<std::size_t>(ShapeCtl::time_readout)].text; };

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, bool down) {
        time += 20;
        const auto mods = down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys();
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                              time);
    };
    const auto control = [&](ShapeCtl c) -> pun::app::Control& {
        auto* p = controls.control(c);
        REQUIRE(p != nullptr);
        return *p;
    };
    const auto click = [&](juce::Component& c) {
        REQUIRE(c.isShowing());
        CHECK_FALSE(c.getWantsKeyboardFocus());
        const auto at = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        time += 1000;
        mouse(at, true);
        mouse(at, false);
        frame();
        frame();
    };

    // BARS: KEEP PITCH in TEMPO's place, unlit; tape-style readouts.
    // SOURCE's page (ADR 0466: A·B, SOURCE, TRACK at 1280).
    controls.set_page(1);
    frame();
    REQUIRE(controls.page() == 1);
    REQUIRE(control(ShapeCtl::keep_pitch).isShowing());
    CHECK_FALSE(control(ShapeCtl::tempo).isShowing());
    const auto tempo_rect =
        pun::ui::layout_shape_controls({0, 0, controls.getWidth(), controls.getHeight()}, 1).rects[static_cast<std::size_t>(
            ShapeCtl::tempo)];
    CHECK(control(ShapeCtl::keep_pitch).getX() == tempo_rect.x);
    CHECK(controls.pages() == 3);
    CHECK_FALSE(controls.states()[static_cast<std::size_t>(ShapeCtl::keep_pitch)].active);
    CHECK(readout() == "SPEED 1.250 X\n3.20 S  1.60 BARS\nPITCH +3.86 ST");

    // A tap: KEEP PITCH on in the engine's zone; STRETCHING (or done already),
    // then PITCH KEPT once the copy lands.
    click(control(ShapeCtl::keep_pitch));
    REQUIRE(pun::test::pump_messages_until(
        [&] {
            frame();
            return zone().shape.keep_pitch;
        },
        std::chrono::seconds(5)));
    CHECK(zone().shape.mode == pun::engine::TimeMode::bars);
    CHECK(zone().shape.bars == 1.6);
    CHECK(controls.states()[static_cast<std::size_t>(ShapeCtl::keep_pitch)].active);
    const std::string first = readout();
    INFO(first);
    CHECK((first.starts_with("STRETCHING\xe2\x80\xa6") || first.starts_with("STRETCH \xc3\x97")));
    REQUIRE(pun::test::pump_messages_until(
        [&] {
            frame();
            return !engine.shape_status(0, pun::engine::SoundSlot::a).stretching &&
                   !model.shape().stretch[0].stretching;
        },
        std::chrono::seconds(20)));
    frame();
    CHECK(readout() == "STRETCH \xc3\x97" "0.800\n3.20 S  1.60 BARS\nPITCH KEPT");

    // A second tap: tape-style again.
    click(control(ShapeCtl::keep_pitch));
    REQUIRE(pun::test::pump_messages_until(
        [&] {
            frame();
            return !zone().shape.keep_pitch;
        },
        std::chrono::seconds(5)));
    CHECK_FALSE(controls.states()[static_cast<std::size_t>(ShapeCtl::keep_pitch)].active);
    CHECK(readout() == "SPEED 1.250 X\n3.20 S  1.60 BARS\nPITCH +3.86 ST");

    // TIME to SPEED (the choice cycles SPEED, BARS, S: two taps from BARS).
    click(control(ShapeCtl::time_mode));
    click(control(ShapeCtl::time_mode));
    REQUIRE(zone().shape.mode == pun::engine::TimeMode::speed);
    CHECK_FALSE(control(ShapeCtl::keep_pitch).isShowing());
    CHECK(control(ShapeCtl::tempo).isShowing());

    CHECK_FALSE(shape.hasKeyboardFocus(true));
    window.removeFromDesktop();
}
