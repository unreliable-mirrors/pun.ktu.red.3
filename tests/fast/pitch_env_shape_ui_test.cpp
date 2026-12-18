// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The pitch envelope in SHAPE through a real window (issues #334, #358, ADR
// 0367, 0377, 0378): taps on the envelope switch reach its PITCH view, its
// words fit its tile, and it is marked while a pitch envelope is on out of
// view; the wave's handle drags P.DECAY and PITCH; learning and assigning in
// the PITCH view. PITCH reads OFF, drags up in whole semitones to +24 ST and lights
// P.DECAY; P.DECAY drags; a double-click puts PITCH back to OFF and P.DECAY
// to 100 ms; a learned CC sets PITCH; all live in the engine.

#include "AssignMode.h"
#include "Shape.h"
#include "ShapeControls.h"
#include "SoundIn.h"
#include "TextCache.h"
#include "Theme.h"

#include "support/desktop_window.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cmath>
#include <vector>

using Catch::Approx;
using pun::app::SoundInComponent;
using pun::ui::ShapeCtl;

TEST_CASE("pitch env shape ui: the PITCH view at 1280: knobs, the wave's handle, the mark, learn and assign",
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

    // TRACK's page (ADR 0466: three at 1280); AMP -> FILTER -> FM -> PITCH: the
    // two knobs in Attack's and Decay's places, the rest of them empty.
    CHECK(controls.pages() == 3);
    controls.set_page(2);
    frame();
    CHECK_FALSE(control(ShapeCtl::pitch_env).isShowing());
    const auto attack_bounds = control(ShapeCtl::attack).getBounds();
    const auto decay_bounds = control(ShapeCtl::decay).getBounds();
    auto& tile = dynamic_cast<pun::app::ChoiceTile&>(control(ShapeCtl::envelope));
    const int word_w = tile.getWidth() - 8; // the tile's text area
    for (const auto* word : {"AMP", "FILTER", "FM", "PITCH"}) {
        INFO(word);
        CHECK(tile.shown_text() == word);
        CHECK(pun::app::text_cache::width(pun::app::theme::font(15.0f), word) <= static_cast<float>(word_w));
        if (juce::String(word) != "PITCH") {
            click(tile);
        }
    }
    CHECK(controls.env_view() == pun::ui::EnvView::pitch);
    CHECK(zone().pitch_env == pun::engine::PitchEnvSettings{}); // choosing edits nothing
    REQUIRE(control(ShapeCtl::pitch_env).isShowing());
    REQUIRE(control(ShapeCtl::pitch_decay).isShowing());
    CHECK(control(ShapeCtl::pitch_env).getBounds() == attack_bounds);
    CHECK(control(ShapeCtl::pitch_decay).getBounds() == decay_bounds);
    for (const auto c : {ShapeCtl::attack, ShapeCtl::sustain, ShapeCtl::release, ShapeCtl::fm_vel}) {
        CHECK_FALSE(control(c).isShowing());
    }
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

    // The wave's handle: at P.DECAY and PITCH's level; sideways and down.
    auto& shape = block.shape();
    {
        pun::engine::SamplerZone z = zone();
        z.pitch_env = {12.0, 0.2};
        REQUIRE(model.publish_zone(0, z));
        frame();
        frame();
        const auto& wave = shape.shape_layout().strips[0].wave;
        const auto handle_at = [&] {
            const auto& s = shape.sounds()[0];
            const auto g = pun::ui::pitch_env_geometry(zone().pitch_env, s);
            const auto c = pun::ui::envelope_handle_centre(wave, pun::ui::view_of(s), g.d,
                                                           {0, 0, shape.getWidth(), shape.getHeight()});
            return window.getLocalPoint(&shape, juce::Point<int>(c[0], c[1]));
        };
        const auto from = handle_at();
        const juce::Point<int> by(100, wave.h / 2); // below the middle: negative
        time += 1000;
        mouse(from, true);
        frame();
        CHECK(shape.dragging().handle == pun::ui::Handle::pitch);
        for (int k = 1; k <= 10; ++k) {
            mouse(from + by * k / 10, true);
            frame();
        }
        mouse(from + by, false);
        frame();
        CHECK(shape.dragging().handle == pun::ui::Handle::none);
        CHECK(zone().pitch_env.decay_seconds > 0.25);
        CHECK(zone().pitch_env.semitones < -12.0);
        CHECK(zone().pitch_env.semitones == std::round(zone().pitch_env.semitones));
        CHECK(zone().amp == z.amp);
        CHECK(handle_at().getDistanceFrom(from + by) <= 3); // under the pointer
        CHECK(value_control(ShapeCtl::pitch_env).shown_text().startsWith("-"));
    }

    // MIDI learn in the PITCH view: the knobs and the handle pick their names.
    {
        pun::ui::LearnSession learn;
        shape.set_learn(&learn);
        learn.start();
        frame();
        click(control(ShapeCtl::pitch_env));
        CHECK(learn.target() == "shape_pitch_env");
        click(control(ShapeCtl::pitch_decay));
        CHECK(learn.target() == "shape_pitch_decay");
        click(tile);
        CHECK(learn.target() == "shape_envelope"); // picked, not flipped
        CHECK(controls.env_view() == pun::ui::EnvView::pitch);
        const auto& s = shape.sounds()[0];
        const auto g = pun::ui::pitch_env_geometry(zone().pitch_env, s);
        const auto c = pun::ui::envelope_handle_centre(shape.shape_layout().strips[0].wave, pun::ui::view_of(s), g.d,
                                                       {0, 0, shape.getWidth(), shape.getHeight()});
        const auto at = window.getLocalPoint(&shape, juce::Point<int>(c[0], c[1]));
        time += 1000;
        mouse(at, true);
        mouse(at, false);
        frame();
        CHECK(learn.target() == "shape_pitch_decay");
        learn.stop();
        shape.set_learn(nullptr);
        frame();
    }

    // Assigning in the PITCH view: both knobs are targets there, not in AMP.
    {
        namespace e = pun::engine;
        REQUIRE(model.set_modulator(0, e::default_modulator_settings(e::ModType::lfo)));
        frame();
        pun::app::AssignOverlay overlay(model, window);
        overlay.latch(0);
        overlay.tick();
        const auto has = [&](const char* action) {
            return std::any_of(overlay.items().begin(), overlay.items().end(),
                               [&](const auto& item) { return item.action == action; });
        };
        CHECK(has("shape_pitch_env"));
        CHECK(has("shape_pitch_decay"));
        CHECK_FALSE(has("shape_attack"));
        const auto at = centre(control(ShapeCtl::pitch_env));
        overlay.press_at(at);
        overlay.release_at(at);
        frame();
        CHECK(engine.modulation().find(0, e::sound_address(0, e::SoundParam::pitch_env), false) <
              engine.modulation().assignment_count());
        controls.set_env_view(pun::ui::EnvView::amp);
        overlay.tick();
        CHECK_FALSE(has("shape_pitch_env"));
        CHECK(has("shape_attack"));
        overlay.end();
        controls.set_env_view(pun::ui::EnvView::pitch);
        frame();
    }

    // The mark: on the switch in the other views while PITCH isn't OFF.
    CHECK(zone().pitch_env.on());
    CHECK_FALSE(tile.marked());
    click(tile);
    CHECK(controls.env_view() == pun::ui::EnvView::amp);
    CHECK(tile.marked());
    const auto mark_pixel = [&] {
        juce::Image img(juce::Image::ARGB, tile.getWidth(), tile.getHeight(), true, juce::SoftwareImageType());
        juce::Graphics g(img);
        tile.paintEntireComponent(g, false);
        return img.getPixelAt(tile.getWidth() - 4 - pun::app::ChoiceTile::mark_size / 2 - 1,
                              pun::ui::shape_ctl::label_h + 4 + pun::app::ChoiceTile::mark_size / 2);
    };
    CHECK(mark_pixel() == pun::app::theme::lavender);
    click(tile);
    CHECK(tile.marked());
    cc.value = 64.0f / 127.0f; // rounds to 0 semitones
    controls.perform(*pun::ui::parse_shape_action(cc.name), cc); // learned: works in any view
    frame();
    frame();
    CHECK(zone().pitch_env.semitones == 0.0);
    CHECK_FALSE(tile.marked());
    CHECK(mark_pixel() != pun::app::theme::lavender);

    CHECK_FALSE(block.hasKeyboardFocus(true));
    window.removeFromDesktop();
}
