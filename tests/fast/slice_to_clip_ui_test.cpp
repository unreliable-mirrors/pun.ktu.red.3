// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SLICE TO CLIP through a real window (issue #186, ADR 0209): at 1280 PLAY
// taps on to SLICES, MODE to EQUAL, PARTS to 8, SLICE, then TO CLIP: the
// CLIP BAR beside SHAPE shows the new clip's 8 notes, on C3 - G3, and the
// message says so; the CLIP BAR's undo takes them out.

#include "ClipBar.h"
#include "Shape.h"
#include "ShapeControls.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/slice_edit.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <chrono>
#include <cmath>
#include <vector>

using pun::app::ShapeComponent;
using pun::ui::ShapeCtl;

TEST_CASE("slice to clip ui: SLICES, EQUAL 8, SLICE, SLICE TO CLIP; the CLIP BAR shows 8 notes",
          "[ui][shape][slices][clip][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    constexpr double rate = 48000.0;
    pun::engine::Engine engine;
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // 8 s of a tone, S = 0.5 s, E = 7.5 s, at SPEED 1 (120 BPM: 3.5 bars).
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

    // 1280's SHAPE block, and the CLIP BAR under it.
    juce::Component window;
    ShapeComponent shape(model);
    pun::app::ClipBarComponent bar(model);
    window.setSize(1096, 372 + 220);
    shape.setBounds(0, 0, 960, 372);
    bar.setBounds(0, 372, 1096, 220);
    window.addAndMakeVisible(shape);
    window.addAndMakeVisible(bar);
    std::vector<juce::String> messages;
    shape.post_message = [&](const juce::String& text, pun::ui::MessageKind) { messages.push_back(text); };
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        const auto dirty = model.update(now);
        shape.tick(dirty, now);
        bar.tick(dirty, now);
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

    // KEYS: no TO CLIP. SOURCE's page at 1280 (ADR 0466).
    controls.set_page(1);
    frame();
    CHECK_FALSE(control(ShapeCtl::slice_to_clip).isShowing());
    const auto& cl = controls.controls_layout();
    const auto to_clip_cell = pun::ui::grid_cell(cl.shape, cl.shape.source, 6, 2, 2);

    // SLICES, EQUAL, PARTS 8, SLICE: 8 slices.
    click(control(ShapeCtl::play));
    settle();
    click(control(ShapeCtl::slice_mode));
    REQUIRE(controls.slice_settings().mode == pun::engine::SliceMode::equal);
    while (controls.slice_settings().equal_parts != 8) {
        click(control(ShapeCtl::slice_parts));
    }
    click(control(ShapeCtl::slice_run));
    settle();
    REQUIRE(zone().slices.count == 8);
    REQUIRE(control(ShapeCtl::slice_to_clip).isShowing());
    CHECK(control(ShapeCtl::slice_to_clip).getX() == to_clip_cell.x); // SLICES' row, columns 7-8
    CHECK_FALSE(control(ShapeCtl::slice_to_clip).unavailable());
    CHECK(model.clip_bar().clip == pun::engine::no_clip);

    // SLICE TO CLIP: the CLIP BAR's clip, 8 notes on C3 - G3, 4 bars at 1/16.
    click(control(ShapeCtl::slice_to_clip));
    frame();
    const auto id = model.clip_bar().clip;
    REQUIRE(id != pun::engine::no_clip);
    // What the bar draws: the view model's CLIP BAR view.
    const auto shown = [&]() -> const pun::engine::ClipContents* {
        const auto& s = model.clip_bar().shown;
        return s ? &s->contents() : nullptr;
    };
    const auto* contents = shown();
    REQUIRE(contents != nullptr);
    REQUIRE(contents->notes.size() == 8);
    for (std::size_t k = 0; k < 8; ++k) {
        CHECK(contents->notes[k].pitch == static_cast<std::uint8_t>(60 + k));
        CHECK(contents->notes[k].start == static_cast<pun::engine::ClipTick>(k * 1680));
    }
    CHECK(contents->beats == 16);
    CHECK(contents->step == pun::engine::StepLength::sixteenth);
    std::size_t note_rows = 0;
    for (const auto& r : bar.rows()) {
        if (!r.plus) {
            ++note_rows;
            CHECK(r.pitch >= 60);
            CHECK(r.pitch <= 67);
        }
    }
    CHECK(note_rows == 8);
    REQUIRE(messages.size() == 1);
    CHECK(messages[0] == juce::String::fromUTF8("SLICE TO CLIP: 8 NOTES \xc2\xb7 4 BARS"));

    // One step of the set's UNDO (issue #459): its undo takes the clip back
    // once nothing plays it, its redo brings it back under its id.
    CHECK(model.history().undo_label() == "SLICE TO CLIP 01");
    CHECK(model.history().undo() == pun::ui::SetHistory::Outcome::done);
    frame();
    CHECK(model.history().redo() == pun::ui::SetHistory::Outcome::done);
    frame();
    CHECK(model.clip_bar().clip == id);
    REQUIRE(shown() != nullptr);
    CHECK(shown()->notes.size() == 8);

    CHECK_FALSE(shape.hasKeyboardFocus(true));
    window.removeFromDesktop();
}
