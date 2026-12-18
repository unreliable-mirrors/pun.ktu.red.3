// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Oscillator sounds through a real window (issue #169, ADR 0191): OSC in
// SOUND IN makes the empty track's A a SINE at once and SHAPE opens; the
// wave picker taps to SAW and OCT drags to +1, live in the engine; the
// sample's TIME and ROOT are hidden and the wave display draws a cycle.

#include "Shape.h"
#include "ShapeControls.h"
#include "SoundIn.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

using pun::app::SoundInComponent;
using pun::engine::OscWave;
using pun::ui::ShapeCtl;

TEST_CASE("osc sound ui: OSC from SOUND IN, SAW picked, OCT dragged to +1 through a real window",
          "[ui][osc][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    REQUIRE(model.set_track_source(0, pun::engine::TrackSource::stereo(0)));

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
    frame();
    REQUIRE(block.showing_sound_in());

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, bool down) {
        time += 30;
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at.toFloat(),
                               down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys(),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                               time);
    };
    const auto click = [&](juce::Component& c) {
        REQUIRE(c.isShowing());
        const auto at = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        time += 1000;
        mouse(at, true);
        mouse(at, false);
        frame();
        frame();
    };

    // OSC: A is a SINE at once, no recording; SHAPE shows.
    auto& osc = block.part(SoundInComponent::osc);
    CHECK(osc.getRight() < block.part(SoundInComponent::load).getX());
    click(osc);
    REQUIRE(engine.track_zone(0).has_value());
    CHECK(engine.track_zone(0)->osc.wave == OscWave::sine);
    CHECK(model.state().tracks[0].has_sound);
    REQUIRE_FALSE(block.showing_sound_in());
    auto& shape = block.shape();
    REQUIRE(shape.isShowing());
    auto& controls = shape.controls();
    CHECK(controls.sound_view().osc);
    controls.show_page(pun::ui::ShapePage::source); // 1280: SOURCE's page (ADR 0466)
    frame();

    // The sample's TIME and ROOT hidden, the oscillator's in their places.
    const auto shown = [&](ShapeCtl c) {
        const auto* control = controls.control(c);
        return control != nullptr && control->isShowing();
    };
    CHECK(shown(ShapeCtl::osc_wave));
    CHECK_FALSE(shown(ShapeCtl::time_mode));
    CHECK_FALSE(shown(ShapeCtl::root_down));

    // The display: one cycle, drawn.
    REQUIRE(pun::test::pump_messages_until(
        [&] {
            frame();
            return shape.wave_ready(0);
        },
        std::chrono::seconds(5)));

    // The picker: SINE -> TRI -> SAW.
    auto* wave = controls.control(ShapeCtl::osc_wave);
    REQUIRE(wave != nullptr);
    click(*wave);
    click(*wave);
    CHECK(engine.track_zone(0)->osc.wave == OscWave::saw);
    CHECK(model.state().tracks[0].osc_wave == OscWave::saw);

    // OCT: dragged up until +1 (a whole octave a step, -3..+3).
    auto* oct = controls.control(ShapeCtl::a_oct);
    REQUIRE(oct != nullptr);
    REQUIRE(oct->isShowing());
    const auto from = window.getLocalPoint(oct, oct->getLocalBounds().getCentre());
    mouse(from, true);
    int moved = 0;
    for (int k = 1; k <= 200 && engine.track_zone(0)->osc.oct < 1; ++k) {
        moved = k;
        mouse(from - juce::Point<int>(0, k), true);
        frame();
    }
    mouse(from - juce::Point<int>(0, moved), false);
    frame();
    CHECK(engine.track_zone(0)->osc.oct == 1);
    CHECK(engine.track_zone(0)->osc.wave == OscWave::saw);
    CHECK(engine.track_zone(0)->sample == nullptr);
    CHECK_FALSE(shape.hasKeyboardFocus(true));
    window.removeFromDesktop();
}
