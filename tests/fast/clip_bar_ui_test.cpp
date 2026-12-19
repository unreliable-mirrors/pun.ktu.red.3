// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The CLIP BAR (issue #85) through a real window's peer: a tap on a step
// toggles it in the engine's clip, a sideways drag sets a note's length and
// a vertical one its velocity (one undo step each), UNDO, the two-step CLEAR
// ALL, + ROW taking a held key, ×2; MIDI learn picks a tile; nothing takes
// the keyboard focus.

#include "ClipBar.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

using pun::app::ClipBarComponent;
using pun::app::ClipPart;
using pun::engine::ClipContents;
using pun::engine::ClipNote;

TEST_CASE("clip bar ui: steps, drags, undo, clear and learn drive the engine through a real window; no focus",
          "[ui][clip_bar][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // The 1280 bottom row (less the switcher).
    juce::Component window;
    ClipBarComponent bar(model);
    window.setSize(1096, 220);
    bar.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(bar);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        bar.tick(model.update(now), now);
    };
    ClipContents c;
    c.beats = 4;
    c.notes = {ClipNote{67, 4 * 240, 240, 100, false}, ClipNote{60, 0, 240, 100, false}};
    const auto id = model.add_clip(c);
    REQUIRE(id != pun::engine::no_clip);
    frame();
    REQUIRE(bar.rows().size() == 3); // G3, C3, + ROW
    CHECK(bar.rows()[0].pitch == 67);
    CHECK(bar.rows()[2].plus);
    const auto notes = [&] { return engine.clip_store().get(model.clip_bar().clip)->notes(); };

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, juce::ModifierKeys mods) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto tap = [&](juce::Component& p) {
        REQUIRE(p.isShowing());
        CHECK_FALSE(p.getWantsKeyboardFocus());
        const auto at = window.getLocalPoint(&p, p.getLocalBounds().getCentre());
        mouse(at, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(at, juce::ModifierKeys());
        frame();
    };
    const auto drag = [&](juce::Point<int> from, juce::Point<int> by) {
        const juce::ModifierKeys held(juce::ModifierKeys::leftButtonModifier);
        mouse(from, held);
        for (int i = 1; i <= 10; ++i) {
            mouse(from + by * i / 10, held);
        }
        mouse(from + by, juce::ModifierKeys());
        frame();
    };
    // The grid is one part: its cells and labels by where they are.
    const auto at = [&](const pun::ui::Rect& r) { return window.getLocalPoint(&bar, juce::Point<int>(r.x + r.w / 2, r.y + r.h / 2)); };
    const auto cell = [&](int row, int i) { return at(bar.bar_layout().cell(static_cast<std::size_t>(row), static_cast<std::size_t>(i))); };
    const auto tap_at = [&](juce::Point<int> p) {
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };

    // A tap on G3's step 3 adds a one-step note there: a step of the set's
    // UNDO (issue #459; Ctrl+Z, no UNDO tile).
    auto& history = model.history();
    const auto steps = history.size();
    const auto undo_last = [&] {
        CHECK(history.undo() == pun::ui::SetHistory::Outcome::done);
        frame();
    };
    tap_at(cell(0, 2));
    CHECK(notes().size() == 3);
    CHECK(history.size() == steps + 1);
    // A sideways drag from G3 at step 5: three steps long (one undo step).
    const int step_w = bar.bar_layout().cell_x(1) - bar.bar_layout().cell_x(0);
    drag(cell(0, 4), {step_w * 2, 0});
    {
        const auto n = notes();
        const auto g = std::find_if(n.begin(), n.end(), [](const ClipNote& x) { return x.pitch == 67 && x.start == 960; });
        REQUIRE(g != n.end());
        CHECK(g->length == 3 * 240);
    }
    CHECK(history.size() == steps + 2);
    // A vertical drag up on C3: louder.
    drag(cell(1, 0), {0, -60});
    {
        const auto n = notes();
        const auto c3 = std::find_if(n.begin(), n.end(), [](const ClipNote& x) { return x.pitch == 60; });
        REQUIRE(c3 != n.end());
        CHECK(c3->velocity == 127); // 100 + 60 px of 150 for the range, clamped
    }
    CHECK(history.size() == steps + 3);
    // UNDO takes the velocity back.
    undo_last();
    CHECK(history.size() == steps + 2);
    CHECK(std::find_if(notes().begin(), notes().end(), [](const ClipNote& x) { return x.pitch == 60; })->velocity == 100);

    // ADR 0365: while a velocity drag lasts, a VEL tag over the cell shows
    // the value written, live; it goes at the drag's end. A length drag
    // shows none.
    {
        const juce::ModifierKeys held(juce::ModifierKeys::leftButtonModifier);
        const auto c3_velocity = [&] {
            return std::find_if(notes().begin(), notes().end(), [](const ClipNote& x) { return x.pitch == 60; })->velocity;
        };
        const auto g3_velocity = [&] {
            return std::find_if(notes().begin(), notes().end(), [](const ClipNote& x) { return x.pitch == 67 && x.start == 960; })->velocity;
        };
        const auto from = cell(1, 0);
        mouse(from, held);
        CHECK_FALSE(bar.velocity_tag());
        mouse(from + juce::Point<int>(0, 15), held);
        mouse(from + juce::Point<int>(0, 30), held); // down 30 px: 100 - 25.4
        frame();
        REQUIRE(bar.velocity_tag());
        CHECK(bar.velocity_tag()->text == "VEL 75");
        CHECK(c3_velocity() == 75);
        const auto c3_cell = bar.bar_layout().cell(1, 0);
        CHECK(bar.velocity_tag()->box.bottom() < c3_cell.y); // above (C3 isn't the top row)
        mouse(from + juce::Point<int>(0, -400), held);
        frame();
        CHECK(bar.velocity_tag()->text == "VEL 127");
        mouse(from + juce::Point<int>(0, 400), held);
        frame();
        CHECK(bar.velocity_tag()->text == "VEL 1");
        CHECK(c3_velocity() == 1);
        mouse(from + juce::Point<int>(0, 400), juce::ModifierKeys());
        frame();
        CHECK_FALSE(bar.velocity_tag());
        undo_last(); // one undo step
        CHECK(c3_velocity() == 100);

        // The top row (G3): below its cell.
        const auto g3 = cell(0, 4);
        mouse(g3, held);
        mouse(g3 + juce::Point<int>(0, -20), held);
        frame();
        REQUIRE(bar.velocity_tag());
        CHECK(bar.velocity_tag()->box.y > bar.bar_layout().cell(0, 4).bottom());
        mouse(g3 + juce::Point<int>(0, -20), juce::ModifierKeys());
        frame();
        CHECK_FALSE(bar.velocity_tag());
        undo_last();

        // A length drag: no tag.
        mouse(g3, held);
        mouse(g3 + juce::Point<int>(20, 0), held);
        frame();
        CHECK_FALSE(bar.velocity_tag());
        mouse(g3 + juce::Point<int>(20, 0), juce::ModifierKeys());
        frame();

        // The lane at 400: the tag above the lane's cell (G3, the row last touched; its note at step 5).
        window.setSize(1096, 400);
        bar.setBounds(0, 0, 1096, 400);
        bar.set_height(pun::ui::BottomHeight::grown);
        frame();
        REQUIRE_FALSE(bar.bar_layout().lane.empty());
        const auto lane_cell = bar.bar_layout().lane_cell(4);
        const auto lane_at = at(lane_cell);
        mouse(lane_at, held);
        mouse(lane_at + juce::Point<int>(0, -12), held); // up 12 px: 100 + 10.2
        frame();
        REQUIRE(bar.velocity_tag());
        CHECK(bar.velocity_tag()->text == "VEL 110");
        CHECK(bar.velocity_tag()->box.bottom() < lane_cell.y);
        CHECK(g3_velocity() == 110);
        mouse(lane_at + juce::Point<int>(0, -12), juce::ModifierKeys());
        frame();
        CHECK_FALSE(bar.velocity_tag());
        undo_last();
        CHECK(g3_velocity() == 100);
        window.setSize(1096, 220);
        bar.setBounds(0, 0, 1096, 220);
        bar.set_height(pun::ui::BottomHeight::normal);
        frame();
    }
    // ×2 (a header tile): 2 bars.
    tap(*bar.part(ClipPart::Kind::header, static_cast<int>(pun::ui::ClipHeaderTile::double_len)));
    CHECK(model.clip_bar().shown->beats() == 8);
    // + ROW takes the next key held.
    tap_at(at(bar.bar_layout().label(2)));
    CHECK(bar.bar_ui().plus_row_armed());
    bar.set_keys({72});
    frame();
    CHECK_FALSE(bar.bar_ui().plus_row_armed());
    CHECK(model.clip_bar().shown->contents().rows == std::vector<std::uint8_t>{72});
    // CLEAR ALL: the first tap arms, the second clears.
    auto& clear = *bar.part(ClipPart::Kind::header, static_cast<int>(pun::ui::ClipHeaderTile::clear_all));
    tap(clear);
    CHECK(bar.bar_ui().clear_armed());
    CHECK_FALSE(notes().empty());
    tap(clear);
    CHECK(notes().empty());

    // MIDI learn: a tap picks a tile; the cells are not targets.
    pun::ui::LearnSession learn;
    bar.set_learn(&learn);
    const auto undo_before = history.size();
    learn.start();
    frame();
    tap(*bar.part(ClipPart::Kind::rec));
    CHECK(learn.target() == "clip_rec");
    tap(*bar.part(ClipPart::Kind::header, static_cast<int>(pun::ui::ClipHeaderTile::trans_up)));
    CHECK(learn.target() == "clip_trans_up");
    CHECK(history.size() == undo_before); // nothing acted
    // A learned press acts.
    learn.stop();
    frame();
    bar.perform(pun::ui::ClipBarAction::rows, true);
    CHECK(bar.bar_ui().rows_mode() == pun::ui::RowsMode::scale);

    // Nothing took the keyboard focus.
    for (auto* child : bar.getChildren()) {
        CHECK_FALSE(child->getWantsKeyboardFocus());
    }
    CHECK(juce::Component::getCurrentlyFocusedComponent() == nullptr);
}

TEST_CASE("clip bar ui: the arrow moves half a page; a length drag held at the edge goes on across views (ADR 0190)",
          "[ui][clip_bar][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    juce::Component window;
    ClipBarComponent bar(model);
    window.setSize(1096, 220);
    bar.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(bar);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0; // the frames' clock: the edge hold is timed by it
    const auto frame = [&] {
        now += 20.0;
        bar.tick(model.update(now), now);
    };
    ClipContents c;
    c.beats = 16; // 64 steps at 1/16: views 8 steps apart
    c.notes = {ClipNote{67, 4 * 240, 240, 100, false}};
    REQUIRE(model.add_clip(c) != pun::engine::no_clip);
    frame();
    REQUIRE(bar.rows().size() == 2); // G3, + ROW
    const auto first = [&] { return bar.bar_ui().first_step(pun::engine::StepLength::sixteenth); };
    const auto g3_length = [&] {
        const auto n = engine.clip_store().get(model.clip_bar().clip)->notes();
        const auto g = std::find_if(n.begin(), n.end(), [](const ClipNote& x) { return x.pitch == 67 && x.start == 960; });
        return g == n.end() ? 0u : g->length / 240;
    };
    REQUIRE(g3_length() == 1);

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, juce::ModifierKeys mods) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto at = [&](const pun::ui::Rect& r) { return window.getLocalPoint(&bar, juce::Point<int>(r.x + r.w / 2, r.y + r.h / 2)); };
    const auto cell = [&](int i) { return at(bar.bar_layout().cell(0, static_cast<std::size_t>(i))); };
    const auto& header = bar.bar_layout().header;
    const auto tap_at = [&](juce::Point<int> p) {
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };

    // ▶ and ◀: half a page; the readout shows the bars in view.
    const auto readout = [&] { return bar.part(ClipPart::Kind::header, static_cast<int>(pun::ui::ClipHeaderTile::page))->look(); };
    CHECK(readout().contains(juce::String(juce::CharPointer_UTF8("BARS 1.1\xe2\x80\x93" "1.4"))));
    tap_at(at(header[static_cast<std::size_t>(pun::ui::ClipHeaderTile::page_next)]));
    CHECK(first() == 8);
    CHECK_FALSE(bar.bar_ui().follow());
    CHECK(readout().contains(juce::String(juce::CharPointer_UTF8("BARS 1.3\xe2\x80\x93" "2.2"))));
    bar.perform(pun::ui::ClipBarAction::page_prev, true); // the learned press: the same half page
    CHECK(first() == 0);

    // Drag G3's length from step 5 to the last column and hold there.
    const auto undo_before = model.history().size();
    const juce::ModifierKeys held(juce::ModifierKeys::leftButtonModifier);
    const auto from = cell(4);
    const auto to = cell(15);
    mouse(from, held);
    for (int i = 1; i <= 10; ++i) {
        mouse(from + (to - from) * i / 10, held);
    }
    frame();
    CHECK(g3_length() == 12); // steps 5-16
    for (int i = 0; i < 18; ++i) { // the edge since the frame before: 380 ms, not yet
        frame();
    }
    CHECK(first() == 0);
    for (int i = 0; i < 2; ++i) {
        frame();
    }
    CHECK(first() == 8); // 400 ms: half a page on
    CHECK(g3_length() == 20);
    for (int i = 0; i < 20; ++i) {
        frame();
    }
    CHECK(first() == 16); // and on: a second view
    CHECK(g3_length() == 28);
    // The pointer moves back a little: the drag carries on in this view.
    mouse(cell(13), held);
    frame();
    CHECK(g3_length() == 26);
    mouse(cell(13), juce::ModifierKeys());
    frame();
    CHECK(g3_length() == 26);
    CHECK(model.history().size() == undo_before + 1); // one gesture, one undo step
    for (int i = 0; i < 40; ++i) { // released: no more moves
        frame();
    }
    CHECK(first() == 16);

    // Held at the edge to the clip's end: the last view, up to step 64.
    const auto from2 = cell(13);
    mouse(from2, held);
    for (int i = 1; i <= 10; ++i) {
        mouse(from2 + (to - from2) * i / 10, held);
    }
    for (int i = 0; i < 200; ++i) {
        frame();
    }
    CHECK(first() == 48);
    CHECK(g3_length() == 60);
    mouse(to, juce::ModifierKeys());
    frame();
}
