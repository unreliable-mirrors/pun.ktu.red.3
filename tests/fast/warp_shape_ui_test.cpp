// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// WARP's edit view through a real window (issue #191, ADR 0209, 0218): at
// 1280 a loosely played loop in BARS with KEEP PITCH; WARP (the controls'
// second page, at the start of the tape's row) opens the view and its strip
// over the tape and the filter; AUTO WARP runs off the message thread and the
// engine's zone gets its markers; a marker's beat tab dragged right lands a
// 1/16 later in the engine (its source frame the same); UNDO (the set's,
// issue #455) puts the markers
// back; WARP again closes the view.

#include "Shape.h"
#include "ShapeControls.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/warp.hpp>
#include <pun/ui/view_model.hpp>
#include <pun/ui/warp_edit.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <vector>

using pun::app::ShapeComponent;
using pun::engine::SoundSlot;
using pun::engine::WarpMarker;
using pun::ui::ShapeCtl;

TEST_CASE("warp shape ui: BARS with KEEP PITCH, WARP, AUTO WARP, a marker dragged a 1/16 later, UNDO, in the engine",
          "[ui][shape][warp][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    constexpr double rate = 48000.0;
    pun::engine::Engine engine;
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // 2 bars of eighths at 120 BPM played 2 % slow (4.08 s), every hit after
    // the first 10-30 ms off its line, in BARS (2) with KEEP PITCH.
    constexpr double offsets_ms[16] = {0.0,   12.0, -18.0, 25.0, -10.0, 30.0, -22.0, 15.0,
                                       -28.0, 20.0, -14.0, 27.0, -11.0, 16.0, -24.0, 19.0};
    std::vector<float> v(195840);
    for (std::size_t k = 0; k < v.size(); ++k) {
        v[k] = static_cast<float>(0.05 * std::sin(2.0 * 3.14159265358979 * 110.0 * static_cast<double>(k) / rate));
    }
    std::uint32_t seed = 7;
    for (int h = 0; h < 16; ++h) {
        const auto at = static_cast<std::size_t>(std::llround(h * 12000.0 * 1.02 + offsets_ms[h] * 48.0));
        for (std::size_t i = 0; i < 1920 && at + i < v.size(); ++i) {
            seed = seed * 1664525u + 1013904223u;
            const float noise = static_cast<float>(seed >> 8) / 8388608.0f - 1.0f;
            v[at + i] += i == 0 ? 0.8f : 0.8f * static_cast<float>(std::exp(-static_cast<double>(i) / 480.0)) * noise;
        }
    }
    pun::engine::SamplerZone z;
    z.source = pun::engine::Sample::make_mono(rate, v);
    z.sample = z.source;
    z.shape.mode = pun::engine::TimeMode::bars;
    z.shape.bars = 2.0;
    z.shape.tempo_bpm = 120.0;
    z.shape.beats_per_bar = 4;
    z.shape.keep_pitch = true;
    REQUIRE(model.publish_zone(0, z));
    model.history().opened(); // issue #455: the set as opened: UNDO starts empty
    const auto expected = pun::engine::auto_warp(*z.source, z.shape, {});
    REQUIRE(expected.markers.size() == 15);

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
    const auto markers = [&] {
        const auto m = engine.track_zone(0).value().shape.warp.markers();
        return std::vector<WarpMarker>(m.begin(), m.end());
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

    // WARP: SOURCE's page (ADR 0466: A·B, SOURCE, TRACK at 1280), its second row; available.
    REQUIRE(controls.pages() == 3);
    controls.set_page(1);
    frame();
    REQUIRE(control(ShapeCtl::warp).isShowing());
    CHECK_FALSE(control(ShapeCtl::warp).unavailable());
    CHECK(control(ShapeCtl::tape_on).isShowing());
    CHECK_FALSE(control(ShapeCtl::warp_auto).isShowing());

    // On: the strip in SOURCE's third row (the tape stays); the wave's markers are
    // the warp ones (the loop and slices locked).
    click(control(ShapeCtl::warp));
    CHECK(controls.warp_edit());
    CHECK(shape.sounds()[0].warp_edit);
    CHECK(control(ShapeCtl::warp_auto).isShowing());
    CHECK(control(ShapeCtl::tape_on).isShowing());
    CHECK(control(ShapeCtl::warp_clear).unavailable()); // NO MARKERS
    CHECK_FALSE(model.history().can_undo());

    // AUTO WARP: off the message thread; the engine gets its 15 markers.
    click(control(ShapeCtl::warp_auto));
    REQUIRE(pun::test::pump_messages_until(
        [&] {
            frame();
            return !controls.warp_detector().busy();
        },
        std::chrono::seconds(20)));
    frame();
    frame();
    REQUIRE(markers() == expected.markers);
    CHECK(controls.last_warp_ms() >= 0.0);
    CHECK(model.history().can_undo()); // issue #455: AUTO WARP is a step of the set's UNDO
    CHECK_FALSE(control(ShapeCtl::warp_clear).unavailable());
    REQUIRE(shape.sounds()[0].warp.size() == 15);

    // Marker 8's beat tab dragged 30 px right (about a quarter of a beat on
    // the map of its neighbours): it lands a 1/16 later; its source stays.
    const auto& strip = shape.shape_layout().strips[0];
    const auto view = shape.view(0);
    const auto before = markers();
    const auto m = before[7];
    // Its tab (two rows of half tabs when the hits crowd).
    const int rows = pun::ui::warp_tab_rows(strip, view, shape.sounds()[0].warp);
    const pun::ui::Rect bounds{pun::ui::shape::pad, 0, 960 - 2 * pun::ui::shape::pad, 372};
    const auto tab = pun::ui::warp_tab_rect(strip, view, static_cast<double>(m.source), 7, rows, bounds);
    const int x = tab.x + tab.w / 2;
    const int tab_y = tab.y + tab.h / 2;
    drag({x, tab_y}, {x + 30, tab_y});
    CHECK_FALSE(shape.dragging_warp());
    auto after = markers();
    REQUIRE(after.size() == 15);
    CHECK(after[7].source == m.source);
    CHECK(after[7].beat == m.beat + 0.25);
    for (std::size_t k = 0; k < after.size(); ++k) {
        if (k != 7) {
            CHECK(after[k] == before[k]);
        }
    }

    // The set's UNDO (Ctrl+Z; WARP has no button of its own, ADR 0481): the
    // drag, then AUTO WARP.
    undo();
    CHECK(markers() == before);
    undo();
    CHECK(markers().empty());
    CHECK_FALSE(model.history().can_undo());

    // WARP again: the view closes, the tape's row is back.
    click(control(ShapeCtl::warp));
    CHECK_FALSE(controls.warp_edit());
    CHECK_FALSE(shape.sounds()[0].warp_edit);
    CHECK(control(ShapeCtl::tape_on).isShowing());

    CHECK_FALSE(shape.hasKeyboardFocus(true));
    window.removeFromDesktop();
}
