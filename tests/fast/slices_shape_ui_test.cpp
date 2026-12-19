// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SLICES in SHAPE through a real window (issue #185, ADR 0209): at 1280 PLAY
// taps on to SLICES (SLICES' controls in the places of the root's and the
// loop's), MODE to EQUAL, PARTS to 8, SLICE detects off the message thread
// and the engine's zone gets 8 equal slices; a marker's key tab dragged moves
// it, one dragged down off the wave is deleted, a double-click on the wave
// adds one, and UNDO (the set's, issue #455) puts the markers back, each in
// the engine.

#include "Shape.h"
#include "ShapeControls.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/slice_edit.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <vector>

using Catch::Approx;
using pun::app::ShapeComponent;
using pun::engine::SoundSlot;
using pun::ui::ShapeCtl;

TEST_CASE("slices shape ui: SLICES, EQUAL 8, SLICE, a marker dragged, one deleted, one added, UNDO, in the engine",
          "[ui][shape][slices][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    constexpr double rate = 48000.0;
    pun::engine::Engine engine;
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // 8 s of a tone (no hits), S = 0.5 s, E = 7.5 s, at SPEED 1.
    std::vector<float> v(384000);
    for (std::size_t k = 0; k < v.size(); ++k) {
        v[k] = static_cast<float>(0.5 * std::sin(2.0 * 3.14159265358979 * 110.0 * static_cast<double>(k) / rate));
    }
    pun::engine::SamplerZone z;
    z.source = pun::engine::Sample::make_mono(rate, v);
    z.sample = z.source;
    z.shape.start = 24000;
    z.shape.end = 360000;
    REQUIRE(model.publish_zone(0, z));
    model.history().opened(); // issue #455: the set as opened: UNDO starts empty

    // 1280's SHAPE block.
    juce::Component window;
    ShapeComponent shape(model);
    shape.setSize(960, 372);
    window.setSize(960, 372);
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
    // Ctrl+Z: the set's UNDO (issue #455), then the frames that show it.
    const auto undo = [&] {
        REQUIRE(model.history().undo() == pun::ui::SetHistory::Outcome::done);
        frame();
        frame();
    };
    frame();
    REQUIRE(shape.sounds()[0].present);
    REQUIRE(pun::test::pump_messages_until(
        [&] {
            frame();
            return shape.wave_ready(0);
        },
        std::chrono::seconds(10)));
    auto& controls = shape.controls();
    const auto zone = [&] { return engine.track_zone(0).value(); };
    const auto markers = [&] {
        const auto m = zone().slices.markers();
        return std::vector<std::int64_t>(m.begin(), m.end());
    };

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
    const auto drag = [&](juce::Point<int> from, juce::Point<int> to) {
        time += 1000;
        mouse(from, true);
        frame();
        for (int k = 1; k <= 8; ++k) {
            mouse(from + (to - from) * k / 8, true);
            frame();
        }
        mouse(to, false);
        frame();
        frame();
    };
    const auto settle = [&] {
        REQUIRE(pun::test::pump_messages_until(
            [&] {
                frame();
                return !controls.slice_detector().busy();
            },
            std::chrono::seconds(10)));
        frame();
        frame();
    };

    // KEYS: the root's and the loop's controls; PLAY first in SOURCE (its page
    // at 1280, ADR 0466).
    controls.set_page(1);
    frame();
    CHECK(control(ShapeCtl::play).isShowing());
    CHECK(control(ShapeCtl::root_fine).isShowing());
    CHECK_FALSE(control(ShapeCtl::slice_run).isShowing());
    const auto fine_bounds = control(ShapeCtl::root_fine).getBounds();
    const auto loop_bounds = control(ShapeCtl::loop_on).getBounds();

    // PLAY -> SLICES: SLICES' controls in their places; the first SLICE runs
    // at once (TRANSIENTS on a tone: S alone).
    click(control(ShapeCtl::play));
    settle();
    CHECK(zone().slices.play == pun::engine::PlayMode::slices);
    CHECK(markers() == std::vector<std::int64_t>{24000});
    CHECK_FALSE(control(ShapeCtl::root_fine).isShowing());
    CHECK_FALSE(control(ShapeCtl::loop_on).isShowing());
    CHECK(control(ShapeCtl::slice_sens).isShowing());
    // SLICES' own row, SOURCE's third (ADR 0466); the root and the loop ghosts.
    CHECK(control(ShapeCtl::slice_sens).getY() > fine_bounds.getBottom());
    CHECK(control(ShapeCtl::slice_choke).getY() > loop_bounds.getBottom());
    // The same row: CHOKE's square sits inside SENS's tile's height.
    CHECK(control(ShapeCtl::slice_choke).getY() >= control(ShapeCtl::slice_sens).getY());
    CHECK(control(ShapeCtl::slice_choke).getBottom() <= control(ShapeCtl::slice_sens).getBottom());
    CHECK(control(ShapeCtl::slice_one_shot).isShowing());
    CHECK(controls.pages() == 3);

    // MODE -> EQUAL: PARTS in SENS's place; 16 -> 32 -> 4 -> 8.
    click(control(ShapeCtl::slice_mode));
    CHECK(controls.slice_settings().mode == pun::engine::SliceMode::equal);
    CHECK_FALSE(control(ShapeCtl::slice_sens).isShowing());
    REQUIRE(control(ShapeCtl::slice_parts).isShowing());
    while (controls.slice_settings().equal_parts != 8) {
        click(control(ShapeCtl::slice_parts));
    }
    CHECK(zone().slices.count == 1); // settings alone change nothing

    // SLICE: 8 equal slices in the engine.
    click(control(ShapeCtl::slice_run));
    settle();
    REQUIRE(zone().slices.count == 8);
    for (std::size_t k = 0; k < 8; ++k) {
        CHECK(markers()[k] == 24000 + static_cast<std::int64_t>(k) * 42000);
    }
    CHECK(controls.last_slice_ms() >= 0.0);
    CHECK(model.history().can_undo()); // issue #455: SLICE is a step of the set's UNDO

    // A marker's key tab dragged right by 40 px: marker 3 (D#3) moves there.
    const auto& strip = shape.shape_layout().strips[0];
    const auto view = shape.view(0);
    const auto x_of = [&](double f) { return static_cast<int>(std::lround(pun::ui::frame_x(strip.wave, view, f))); };
    const int tab_y = strip.bottom_tabs.y + strip.bottom_tabs.h / 2;
    const auto before_drag = markers();
    REQUIRE(pun::ui::slice_tab_rows(strip, view, before_drag) == 1);
    const auto m3 = static_cast<double>(before_drag[3]);
    drag({x_of(m3), tab_y}, {x_of(m3) + 40, tab_y});
    CHECK_FALSE(shape.dragging_slice());
    REQUIRE(zone().slices.count == 8);
    const double per_px = view.span() / static_cast<double>(strip.wave.w);
    CHECK(static_cast<double>(markers()[3]) == Approx(m3 + 40.0 * per_px).margin(2.0 * per_px));
    CHECK(markers()[2] == before_drag[2]);
    CHECK(markers()[4] == before_drag[4]);

    // Marker 5 dragged down off the wave: deleted.
    const auto m5 = static_cast<double>(markers()[5]);
    drag({x_of(m5), tab_y}, {x_of(m5), strip.bottom_tabs.bottom() + 60});
    REQUIRE(zone().slices.count == 7);
    const auto with_7 = markers();
    CHECK(std::find(with_7.begin(), with_7.end(), static_cast<std::int64_t>(m5)) == with_7.end());

    // A double-click on the wave between markers 1 and 2: one added there.
    const double mid = static_cast<double>(with_7[1] + with_7[2]) / 2.0;
    const juce::Point<int> at{x_of(mid), strip.wave.y + strip.wave.h / 2};
    time += 1000;
    mouse(at, true);
    mouse(at, false);
    mouse(at, true);
    mouse(at, false);
    frame();
    frame();
    REQUIRE(zone().slices.count == 8);
    CHECK(static_cast<double>(markers()[2]) == Approx(mid).margin(2.0 * per_px));

    // The set's UNDO (Ctrl+Z; SLICES has no button of its own, ADR 0481),
    // three times: added, deleted, moved, each put back.
    undo();
    CHECK(markers() == with_7);
    undo();
    REQUIRE(zone().slices.count == 8);
    CHECK(markers()[5] == static_cast<std::int64_t>(m5));
    undo();
    CHECK(markers() == before_drag);
    // Once more: before SLICE (S alone).
    undo();
    CHECK(markers() == std::vector<std::int64_t>{24000});

    // ONE-SHOT and CHOKE.
    click(control(ShapeCtl::slice_one_shot));
    click(control(ShapeCtl::slice_choke));
    CHECK(zone().slices.one_shot);
    CHECK(zone().slices.choke);

    CHECK_FALSE(shape.hasKeyboardFocus(true));
    window.removeFromDesktop();
}
