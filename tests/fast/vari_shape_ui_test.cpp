// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// VARI in SHAPE as a JUCE component (issue #297, ADR 0340): a drag, a
// learned CC and a double tap set the engine's VARI on a sample, an
// oscillator and a keymap track, the zone left alone (nothing rendered); a
// set opened, DUPLICATE and a reset track show theirs; assigned, the tile
// shows the modulators' brackets.

#include "Controls.h"
#include "ModBrackets.h"
#include "Shape.h"
#include "ShapeControls.h"

#include "support/desktop_window.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/engine/keymap.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/ui/assign_mode.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

using Catch::Approx;
using pun::app::ShapeComponent;
using pun::app::ValueControl;
using pun::ui::ShapeCtl;

TEST_CASE("vari ui: drag, CC and double tap set the track's VARI; a set, DUPLICATE and modulation show on it",
          "[ui][shape][vari][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    constexpr double rate = 48000.0;
    pun::engine::Engine engine;
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // Track 1 a sample, 2 an oscillator, 3 a keymap.
    const auto wave = pun::engine::Sample::make_mono(rate, std::vector<float>(96000, 0.3f));
    pun::engine::SamplerZone z;
    z.source = wave;
    z.sample = wave;
    REQUIRE(model.publish_zone(0, z));
    pun::engine::SamplerZone osc;
    osc.osc.wave = pun::engine::OscWave::saw;
    REQUIRE(model.publish_zone(1, osc));
    std::vector<pun::engine::KeymapZone> zones(1);
    zones[0].sample = wave;
    zones[0].key_lo = 36;
    zones[0].key_hi = 72;
    zones[0].root_key = 60;
    pun::engine::SamplerZone km;
    km.keymap = pun::engine::Keymap::make(std::move(zones));
    REQUIRE(model.publish_zone(2, km));

    juce::Component window;
    ShapeComponent shape(model);
    window.setSize(960, 372); // SHAPE at 1280
    shape.setBounds(0, 0, 960, 372);
    window.addAndMakeVisible(shape);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    pun::app::ModBracketsDriver brackets(model, window);

    double now = 0.0;
    const auto frame = [&] {
        std::vector<float> l(512);
        std::vector<float> r(512);
        float* out[] = {l.data(), r.data()};
        engine.render(nullptr, 0, out, 2, 512);
        now += 40.0;
        const auto dirty = model.update(now);
        shape.tick(dirty, now);
        brackets.tick(now, (dirty & pun::ui::dirty_modulators) != 0);
    };
    auto* tile = dynamic_cast<ValueControl*>(shape.controls().control(ShapeCtl::vari));
    REQUIRE(tile != nullptr);

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<float> at, bool down) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at,
                              down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto cc = [&](int value) {
        pun::engine::AppAction a;
        a.name = "shape_vari";
        a.pressed = true;
        a.continuous = true;
        a.value = static_cast<float>(value) / 127.0f;
        shape.perform(a);
    };

    for (std::size_t track = 0; track < 3; ++track) {
        INFO("track " << track);
        REQUIRE(model.select_track(track));
        frame();
        frame();
        shape.controls().show_page(pun::ui::ShapePage::track); // ADR 0466: VARI in TRACK, after FM
        frame();
        REQUIRE(tile->isShowing());
        CHECK_FALSE(tile->unavailable());
        CHECK_FALSE(tile->getWantsKeyboardFocus());
        CHECK(tile->value() == Approx(1.0f));
        const auto serial = engine.track_zone_serial(track);

        // A drag up.
        const auto c = window.getLocalPoint(tile, tile->getLocalBounds().getCentre()).toFloat();
        mouse(c, true);
        for (int dy = 10; dy <= 40; dy += 10) {
            mouse(c.translated(0.0f, static_cast<float>(-dy)), true);
        }
        mouse(c.translated(0.0f, -40.0f), false);
        const float dragged = engine.track_vari(track);
        CHECK(dragged > 1.05f);
        frame();
        CHECK(tile->value() == Approx(dragged));

        // A learned CC: the ends and the middle.
        cc(127);
        CHECK(engine.track_vari(track) == Approx(4.0f));
        cc(0);
        CHECK(engine.track_vari(track) == Approx(0.25f));
        cc(64);
        CHECK(engine.track_vari(track) == 1.0f);
        cc(90);
        frame();
        CHECK(engine.track_vari(track) > 1.5f);

        // A double tap: x1 exactly.
        time += 2000;
        for (int i = 0; i < 2; ++i) {
            mouse(c, true);
            mouse(c, false);
        }
        CHECK(engine.track_vari(track) == 1.0f);
        frame();
        CHECK(tile->value() == Approx(1.0f));

        // Nothing published: no render, the notes playing go on.
        CHECK(engine.track_zone_serial(track) == serial);
        cc(80 + static_cast<int>(track)); // each track its own from here
        time += 2000;
    }
    CHECK(engine.track_vari(0) < engine.track_vari(1));
    CHECK(engine.track_vari(1) < engine.track_vari(2));

    // DUPLICATE: the copy has its VARI.
    const float v0 = engine.track_vari(0);
    REQUIRE(model.duplicate_track(0, 3).ok);
    REQUIRE(model.select_track(3));
    frame();
    frame();
    CHECK(engine.track_vari(3) == v0);
    CHECK(tile->value() == Approx(v0));

    // A set opened with a VARI shows it, over what the tile showed.
    auto set = engine.capture_set();
    REQUIRE(set.channels.size() > 3);
    set.channels[3].vari = 0.5f;
    REQUIRE(engine.restore_set(set));
    frame();
    frame();
    CHECK(tile->value() == Approx(0.5f));

    // Assigned through its action, as assign mode does: a bracket around the
    // tile's own value.
    const auto target = pun::ui::mod_target_of(model, "shape_vari");
    REQUIRE(target);
    CHECK(*target == pun::engine::sound_address(model.state().selected, pun::engine::SoundParam::vari));
    REQUIRE(model.set_modulator(0, pun::engine::default_modulator_settings(pun::engine::ModType::macro)));
    pun::engine::ModAssignment a;
    a.target = *target;
    a.from = -0.1f;
    a.to = 0.2f;
    REQUIRE(model.assign_modulation(a));
    frame();
    frame();
    frame();
    const auto& b = tile->mod_brackets();
    REQUIRE(b.total == 1);
    CHECK(b.tag == "M1");
    CHECK(b.value.has_value());
    CHECK(b.shown[0].span.lo == Approx(0.15f).margin(0.002));
    CHECK(b.shown[0].span.hi == Approx(0.45f).margin(0.002));
    CHECK(tile->value() == Approx(0.5f)); // the fill stays the player's

    window.removeFromDesktop();
}
