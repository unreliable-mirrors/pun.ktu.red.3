// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// TEMPO FROM LOOP through a real window (issue #174, ADR 0200, 0202): at
// 1280, TEMPO (row 2, under TIME) opens the strip over its row with the
// guess for the loop; x2 doubles it, SET sets the engine's tempo exactly and
// closes the strip, the sound as it was; a learned SET press with the strip
// closed sets the guess; CANCEL closes without a change.

#include "Shape.h"
#include "ShapeControls.h"

#include "support/desktop_window.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <vector>

using Catch::Approx;
using pun::app::ShapeComponent;
using pun::ui::ShapeCtl;

TEST_CASE("tempo from loop ui: TEMPO opens the strip, x2 then SET sets the engine's tempo, the sound unchanged",
          "[ui][shape][tempo][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    constexpr double rate = 48000.0;
    pun::engine::Engine engine;
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // 8 s, the loop on over 100000 frames (2.083 s): 1 bar at 115.20 BPM.
    std::vector<float> v(384000, 0.25f);
    pun::engine::SamplerZone z;
    z.source = pun::engine::Sample::make_mono(rate, v);
    z.sample = z.source;
    z.loop.on = true;
    z.loop.start = 48000;
    z.loop.end = 148000;
    REQUIRE(model.publish_zone(0, z));

    juce::Component window;
    ShapeComponent shape(model);
    shape.setSize(960, 372);
    window.setSize(960, 372);
    window.addAndMakeVisible(shape);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    std::vector<float> buffer(512);
    double now = 0.0;
    const auto frame = [&] {
        float* out = buffer.data();
        engine.render(&out, 1, 512);
        now += 20.0;
        shape.tick(model.update(now), now);
    };
    frame();
    frame();
    auto& controls = shape.controls();
    const auto zone = [&] { return engine.track_zone(0).value(); };
    const auto before = zone();
    REQUIRE(engine.tempo_bpm() == 120.0);

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, bool down) {
        time += 30;
        const auto mods = down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys();
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                              time);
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
    const auto control = [&](ShapeCtl c) -> pun::app::Control& {
        auto* p = controls.control(c);
        REQUIRE(p != nullptr);
        return *p;
    };

    // 1280: TEMPO on page 1, under TIME.
    REQUIRE(controls.page() == 0);
    REQUIRE(control(ShapeCtl::tempo).isShowing());
    CHECK(control(ShapeCtl::envelope).isShowing());
    CHECK_FALSE(controls.tempo_open());

    // TEMPO: the strip over its row (the envelope under it), the guess.
    click(control(ShapeCtl::tempo));
    REQUIRE(controls.tempo_open());
    CHECK(controls.tempo()->loop);
    CHECK(controls.tempo()->text() == "1 BAR = 115.20 BPM");
    CHECK_FALSE(control(ShapeCtl::envelope).isShowing());
    CHECK_FALSE(control(ShapeCtl::tempo).isShowing());
    CHECK(control(ShapeCtl::time_mode).isShowing());
    CHECK(controls.tempo_set_button().isShowing());
    CHECK_FALSE(controls.tempo_set_button().unavailable());

    // x2, then x2 again: 4 bars at 460.80 is past 300 and SET greys; /2
    // back to 2 bars.
    click(controls.tempo_double_button());
    CHECK(controls.tempo()->text() == "2 BARS = 230.40 BPM");
    click(controls.tempo_double_button());
    CHECK(controls.tempo()->text() == "4 BARS = 460.80 BPM");
    CHECK(controls.tempo_set_button().unavailable());
    click(controls.tempo_set_button()); // greyed: nothing
    CHECK(controls.tempo_open());
    CHECK(engine.tempo_bpm() == 120.0);
    click(controls.tempo_halve_button());
    CHECK(controls.tempo()->text() == "2 BARS = 230.40 BPM");
    CHECK_FALSE(controls.tempo_set_button().unavailable());

    // SET: the song's tempo exactly, the strip closed, the sound unchanged.
    click(controls.tempo_set_button());
    CHECK_FALSE(controls.tempo_open());
    CHECK(control(ShapeCtl::envelope).isShowing());
    CHECK(control(ShapeCtl::tempo).isShowing());
    CHECK(engine.tempo_bpm() == Approx(230.4).epsilon(1e-12));
    CHECK(model.state().transport.tempo_bpm == Approx(230.4).epsilon(1e-12));
    CHECK(zone().shape == before.shape);
    CHECK(zone().loop == before.loop);

    // CANCEL closes and changes nothing.
    click(control(ShapeCtl::tempo));
    REQUIRE(controls.tempo_open());
    click(controls.tempo_cancel_button());
    CHECK_FALSE(controls.tempo_open());
    CHECK(engine.tempo_bpm() == Approx(230.4).epsilon(1e-12));

    // A learned SET press with the strip closed sets the guess.
    pun::engine::AppAction press;
    press.name = "shape_tempo_set";
    press.pressed = true;
    shape.perform(press);
    frame();
    frame();
    CHECK(engine.tempo_bpm() == Approx(115.2).epsilon(1e-12));
    // A learned TEMPO press opens the strip.
    press.name = "shape_tempo";
    shape.perform(press);
    frame();
    CHECK(controls.tempo_open());
    CHECK(zone().shape == before.shape);

    CHECK_FALSE(shape.hasKeyboardFocus(true));
    window.removeFromDesktop();
}
