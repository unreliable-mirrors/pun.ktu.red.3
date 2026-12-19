// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The SCENES grid (issue #88) through a real window's peer: ▶ launches a
// scene, a tap on a cell launches it alone and on an empty cell does
// nothing, ■ STOP and STOP ALL, PUT (the tile, then a tap puts the CLIP BAR's
// clip; the P key held), the wheel and a swipe scroll by whole rows, the
// pinned tab, + SCENE and CAPTURE, the scene strip (right-click: length,
// quantize, DUP, the two-step delete, DONE) and the cell strip
// (CHANGE CLIP / PICK CLIP, COPY, PASTE, REMOVE: issue #329), Shift+1 / Ctrl+. / Ctrl+Z, MIDI learn picks; nothing
// takes the keyboard focus. The window is 220 px tall (0118: a covered point
// gets no mouse events), so one row shows.

#include "Scenes.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/shortcut.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>

using pun::app::ScenePart;
using pun::app::ScenesComponent;
using pun::engine::ClipContents;
using pun::engine::ClipId;
using pun::engine::Command;
using pun::engine::no_clip;
using pun::engine::no_scene;
using pun::engine::SceneContents;

TEST_CASE("scenes ui: launches, stops, PUT, scrolling, the strips, keys and learn through a real window; no focus",
          "[ui][scenes][desktop]")
{
    // Ctrl, as on Windows and Linux, on any machine (shortcut_ui_test has the Mac's Cmd).
    const pun::ui::ScopedKeyPlatform keys(pun::ui::KeyPlatform::other);
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    std::vector<float> buffer(512);
    double now = 0.0;

    // Three tracks on the row; two clips, two scenes.
    pun::ui::TrackList list(16, 3);
    pun::ui::RowScroll row_scroll;
    ClipContents kc;
    kc.name = "KICK_4F";
    const ClipId kick = model.create_clip(kc);
    ClipContents bc;
    bc.name = "BASS_A";
    bc.beats = 8;
    const ClipId bass = model.create_clip(bc);
    SceneContents a;
    a.name = "VERSE";
    a.slots = {kick, bass};
    a.beats = 8;
    const auto verse = model.create_scene(a);
    SceneContents b;
    b.name = "DROP";
    b.slots = {kick};
    const auto drop = model.create_scene(b);

    // The 1280 column, 220 px: the ■ row and one row of the grid.
    juce::Component window;
    ScenesComponent grid(model);
    grid.set_row(&list, &row_scroll);
    int scrolled_cells = 0;
    grid.scroll_tracks = [&](int cells) { scrolled_cells += cells; };
    std::vector<juce::String> messages;
    grid.post_message = [&](const juce::String& text, pun::ui::MessageKind) { messages.push_back(text); };
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    window.setBounds(area.getX(), area.getY(), 960, 220);
    grid.setBounds(0, 0, 960, 220);
    window.addAndMakeVisible(grid);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    const auto frame = [&] {
        float* out = buffer.data();
        engine.render(&out, 1, 512);
        now += 512 / 48.0;
        grid.tick(model.update(now), now);
    };
    const auto run = [&](int blocks) {
        for (int k = 0; k < blocks; ++k) {
            frame();
        }
    };
    frame();
    REQUIRE(grid.scenes_layout().rows == 1);
    REQUIRE(grid.scenes_layout().columns == 4);

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, juce::ModifierKeys mods) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto click_at = [&](juce::Component& c, juce::Point<int> at, juce::ModifierKeys button) {
        INFO("a click on " << c.getBounds().toString() << " visible " << (c.isVisible() ? 1 : 0) << " offset " << grid.scene_scroll().offset());
        REQUIRE(c.isShowing());
        CHECK_FALSE(c.getWantsKeyboardFocus());
        const auto p = window.getLocalPoint(&c, at);
        time += 1000; // apart: never a double-click with the tap before
        mouse(p, button);
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto tap = [&](juce::Component& c) {
        click_at(c, c.getLocalBounds().getCentre(), juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
    };
    const auto right_click = [&](juce::Component& c) {
        click_at(c, c.getLocalBounds().getCentre(), juce::ModifierKeys(juce::ModifierKeys::rightButtonModifier));
    };
    const auto swipe = [&](juce::Component& c, juce::Point<int> by) {
        const auto from = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        time += 1000;
        mouse(from, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        for (int k = 1; k <= 6; ++k) {
            mouse(from + by * k / 6, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        }
        mouse(from + by, juce::ModifierKeys());
        frame();
    };

    // The row shows VERSE: KICK, BASS and an empty cell; ▶ and its name.
    CHECK(grid.cell(0, 0).isShowing());
    CHECK(grid.play(0).isShowing());
    CHECK(grid.stop(2).isShowing());
    CHECK_FALSE(grid.stop(3).isVisible()); // three tracks on the row

    // ▶ launches VERSE at the bar line (the transport rolling).
    REQUIRE(engine.push_command(Command::make_transport(pun::engine::TransportAction::start)));
    run(4);
    tap(grid.play(0));
    run(2);
    CHECK(model.scenes().launch.pending == verse);
    run(200); // past the bar line
    CHECK(model.scenes().launch.playing == verse);
    CHECK(engine.track_clip(1).playing == bass);

    // An empty cell launches nothing (it opens the clip list, issue #328:
    // Esc closes it); a cell with a clip launches alone (tagged).
    tap(grid.cell(0, 2));
    run(2);
    CHECK(engine.track_clip(2).pending == no_clip);
    CHECK(grid.clip_list_open());
    CHECK(grid.key_pressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    CHECK_FALSE(grid.clip_list_open());
    // ■ STOP on track 2 (BASS), then the cell brings it back.
    tap(grid.stop(1));
    run(200);
    CHECK(engine.track_clip(1).playing == no_clip);
    tap(grid.cell(0, 1));
    run(200);
    CHECK(engine.track_clip(1).playing == bass);
    CHECK(engine.track_clip(1).scene == verse);

    // STOP ALL.
    tap(grid.stop_all_part());
    run(200);
    CHECK(model.scenes().launch.playing == no_scene);
    CHECK(engine.track_clip(0).playing == no_clip);

    // The wheel and a swipe scroll by whole rows: DROP, then + SCENE.
    grid.mouseWheelMove(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), {}, {}, 0.0f, 0.0f, 0.0f,
                                         0.0f, 0.0f, &grid, &grid, juce::Time(), {}, juce::Time(), 1, false),
                        juce::MouseWheelDetails{0.0f, -0.3f, false, false, false});
    frame();
    CHECK(grid.scene_scroll().offset() == 1);
    swipe(grid.cell(0, 0), {0, -95});
    CHECK(grid.scene_scroll().offset() == 2);
    CHECK(grid.add_part().isShowing());
    // A sideways swipe scrolls the TRACKS row (the shared scroll).
    // + SCENE adds an empty scene (and keeps the + row in view).
    tap(grid.add_part());
    REQUIRE(model.scenes().scenes.size() == 3);
    CHECK(model.scenes().scenes[2].contents.slots[0] == no_clip);
    // Back to the top: the first row is VERSE.
    swipe(grid.add_part(), {0, 300});
    CHECK(grid.scene_scroll().offset() == 0);
    swipe(grid.cell(0, 0), {-170, 0});
    CHECK(scrolled_cells == 1);

    // PUT: the tile latches; the CLIP BAR's clip (KICK, the selected track's
    // clip) goes into DROP's empty BASS cell; Ctrl+Z undoes it.
    REQUIRE(model.launch_clip_on(0, kick));
    run(200);
    REQUIRE(model.clip_bar().clip == kick);
    swipe(grid.cell(0, 0), {0, -95}); // DROP
    REQUIRE(grid.scene_scroll().offset() == 1);
    tap(grid.put_part());
    CHECK(grid.put_mode().latched());
    tap(grid.cell(0, 1));
    CHECK(model.scenes().find(drop)->contents.slots[1] == kick);
    CHECK_FALSE(grid.key_pressed(juce::KeyPress('z', juce::ModifierKeys::ctrlModifier, 0))); // the frame's (issue #460)
    CHECK(model.history().undo() == pun::ui::SetHistory::Outcome::done); // the set's UNDO, as Ctrl+Z
    CHECK(model.scenes().find(drop)->contents.slots[1] == no_clip);
    tap(grid.put_part());
    CHECK_FALSE(grid.put_mode().active());
    // The P key held is PUT while down.
    CHECK(grid.key_pressed(juce::KeyPress('P')));
    CHECK(grid.put_mode().active());

    // The scene strip (right-click ▶): length +, quantize, DUP, DONE; no THEN,
    // GO TO or repeat (ADR 0170).
    grid.key_state_changed(); // P is not down: PUT ends
    CHECK_FALSE(grid.put_mode().active());
    right_click(grid.play(0));
    REQUIRE(grid.strip_kind() == ScenesComponent::StripKind::scene);
    CHECK(grid.strip_scene() == drop);
    CHECK_FALSE(grid.cell(0, 0).isVisible()); // the row turned into the strip
    tap(*grid.strip_button("len+"));
    CHECK(model.scenes().find(drop)->contents.beats == 8);
    for (const char* gone : {"then", "go-", "goto", "go+", "rep-", "rep", "rep+"}) {
        CHECK(grid.strip_button(gone) == nullptr);
    }
    const auto q = model.scenes().find(drop)->contents.quantize;
    tap(*grid.strip_button("q"));
    CHECK(model.scenes().find(drop)->contents.quantize != q);
    // + CHAIN (issue #147): the scene appended to the SONG CHAIN, the frame
    // told; the delete then says IN CHAIN ×N beside it.
    {
        std::vector<std::size_t> added;
        grid.on_added_to_chain = [&](std::size_t index) { added.push_back(index); };
        CHECK_FALSE(grid.strip_button("in_chain")->isVisible());
        REQUIRE_FALSE(grid.strip_button("chain")->unavailable());
        tap(*grid.strip_button("chain"));
        tap(*grid.strip_button("chain"));
        CHECK(added == std::vector<std::size_t>{0, 1});
        REQUIRE(model.chain().steps.size() == 2);
        CHECK(model.chain().steps[1].step.scene == drop);
        REQUIRE(grid.strip_button("in_chain")->isShowing());
        CHECK(grid.strip_button("in_chain")->text() == juce::String::fromUTF8("IN CHAIN \xc3\x97" "2"));
        CHECK(grid.strip_button("in_chain")->getX() > grid.strip_delete().getRight());
        grid.on_added_to_chain = nullptr;
    }
    CHECK(grid.strip_button("undo") == nullptr); // no UNDO / REDO buttons (ADR 0481)
    for (int i = 0; i < 3; ++i) { // the two chain steps, then the quantize
        CHECK(model.history().undo() == pun::ui::SetHistory::Outcome::done);
    }
    CHECK(model.chain().steps.empty());
    CHECK(model.scenes().find(drop)->contents.quantize == q);
    CHECK(model.scenes().find(drop)->contents.beats == 8);
    tap(*grid.strip_button("dup"));
    REQUIRE(model.scenes().scenes.size() == 4);
    const auto copy = model.scenes().scenes[2].id;
    CHECK(grid.strip_scene() == copy); // the strip follows the copy
    // The two-step delete; Ctrl+Z (the set's UNDO) brings it back.
    click_at(grid.strip_delete(), {22, 21}, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier)); // the bin
    CHECK(grid.strip_delete().state() == pun::ui::TwoStepDelete::State::armed);
    CHECK(grid.key_pressed(juce::KeyPress(juce::KeyPress::returnKey)));
    CHECK(model.scenes().scenes.size() == 3);
    CHECK(grid.strip_kind() == ScenesComponent::StripKind::none);
    CHECK(model.history().undo() == pun::ui::SetHistory::Outcome::done);
    CHECK(model.scenes().scenes.size() == 4);

    // The cell strip (right-click a cell): CHANGE CLIP, COPY, PASTE into
    // another cell, REMOVE (issue #329: was CLEAR); an empty cell's PICK CLIP.
    while (grid.scene_scroll().offset() > 0) {
        swipe(grid.play(0), {0, 95});
    }
    right_click(grid.cell(0, 0)); // VERSE, KICK
    REQUIRE(grid.strip_kind() == ScenesComponent::StripKind::cell);
    REQUIRE(grid.strip_button("change")->isShowing());
    CHECK(grid.strip_button("change")->text() == "CHANGE CLIP");
    CHECK(grid.strip_button("change")->getWidth() >= 44);
    CHECK(grid.strip_button("change")->getHeight() >= 42);
    CHECK(grid.strip_delete().word() == "REMOVE");
    CHECK_FALSE(grid.strip_delete().unavailable());
    tap(*grid.strip_button("copy"));
    CHECK(grid.clipboard() == kick);
    // CHANGE CLIP: the list for this cell (the strip closes), KICK marked IN
    // THIS CELL NOW; BASS_A picked replaces it, one undo step.
    tap(*grid.strip_button("change"));
    CHECK(grid.strip_kind() == ScenesComponent::StripKind::none);
    REQUIRE(grid.clip_list_open());
    {
        const auto& rows = grid.clip_list().list().rows;
        const auto marked = std::find_if(rows.begin(), rows.end(), [](const auto& r) { return r.current; });
        REQUIRE(marked != rows.end());
        CHECK(marked->clip == kick);
        const auto bass_row = std::find_if(rows.begin(), rows.end(), [&](const auto& r) { return r.clip == bass; });
        REQUIRE(bass_row != rows.end());
        grid.clip_list().set_cursor(static_cast<std::size_t>(bass_row - rows.begin()));
    }
    CHECK(grid.key_pressed(juce::KeyPress(juce::KeyPress::returnKey))); // picks
    CHECK_FALSE(grid.clip_list_open());
    CHECK(model.scenes().find(verse)->contents.slots[0] == bass);
    grid.key_state_changed(); // no key held: Ctrl+Z is not a repeat
    CHECK(model.history().undo() == pun::ui::SetHistory::Outcome::done); // Ctrl+Z, the frame's
    CHECK(model.scenes().find(verse)->contents.slots[0] == kick);
    // An empty cell's strip: PICK CLIP opens the list, REMOVE is dimmed
    // (Delete doesn't arm it).
    right_click(grid.cell(0, 2)); // VERSE, the empty third
    REQUIRE(grid.strip_kind() == ScenesComponent::StripKind::cell);
    CHECK(grid.strip_button("change")->text() == "PICK CLIP");
    CHECK(grid.strip_delete().unavailable());
    CHECK(grid.key_pressed(juce::KeyPress(juce::KeyPress::deleteKey, juce::ModifierKeys::ctrlModifier, 0)));
    CHECK(grid.strip_delete().state() == pun::ui::TwoStepDelete::State::bin);
    tap(*grid.strip_button("paste"));
    CHECK(model.scenes().find(verse)->contents.slots[2] == kick);
    CHECK(grid.strip_button("change")->text() == "CHANGE CLIP");
    CHECK_FALSE(grid.strip_delete().unavailable());
    // REMOVE: a tap on the word arms it, the check confirms; Ctrl+Z undoes.
    const int rw = grid.strip_delete().getWidth();
    click_at(grid.strip_delete(), {rw - 20, 21}, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier)); // the word
    CHECK(grid.strip_delete().state() == pun::ui::TwoStepDelete::State::armed);
    click_at(grid.strip_delete(), {rw - 20, 21}, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier)); // the check
    CHECK(model.scenes().find(verse)->contents.slots[2] == no_clip);
    CHECK(messages.back().startsWith("REMOVED KICK_4F FROM "));
    CHECK(grid.strip_button("change")->text() == "PICK CLIP");
    grid.key_state_changed();
    CHECK(model.history().undo() == pun::ui::SetHistory::Outcome::done); // Ctrl+Z, the frame's
    CHECK(model.scenes().find(verse)->contents.slots[2] == kick);
    tap(*grid.strip_button("change")); // now CHANGE CLIP: Esc closes the list
    CHECK(grid.clip_list_open());
    CHECK(grid.key_pressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    CHECK_FALSE(grid.clip_list_open());
    REQUIRE(model.set_scene_slot(verse, 2, no_clip));
    frame();
    right_click(grid.cell(0, 2));
    tap(*grid.strip_button("change")); // PICK CLIP: the list, nothing marked
    REQUIRE(grid.clip_list_open());
    for (const auto& r : grid.clip_list().list().rows) {
        CHECK_FALSE(r.current);
    }
    CHECK(grid.key_pressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    CHECK(grid.strip_kind() == ScenesComponent::StripKind::none);

    // Keys: Shift+1 launches the first row on screen; Ctrl+. STOP ALL.
    CHECK(grid.key_pressed(juce::KeyPress('1', juce::ModifierKeys::shiftModifier, '!')));
    run(2);
    CHECK(model.scenes().launch.pending == verse);
    CHECK(grid.key_pressed(juce::KeyPress('.', juce::ModifierKeys::ctrlModifier, 0)));
    run(2);
    CHECK(model.scenes().launch.stop_pending);
    run(200);

    // The pinned tab: VERSE playing, scrolled off: a tab at the top; a tap
    // scrolls back to it.
    tap(grid.play(0));
    run(200);
    REQUIRE(model.scenes().launch.playing == verse);
    swipe(grid.cell(0, 0), {0, -95});
    REQUIRE(grid.scene_scroll().offset() == 1);
    CHECK(grid.pin(true).isShowing());
    tap(grid.pin(true));
    CHECK(grid.scene_scroll().offset() == 0);
    // CAPTURE: what plays now, as a new scene at the end.
    while (!grid.capture_part().isShowing()) {
        swipe(grid.play(0), {0, -95});
    }
    tap(grid.capture_part());
    REQUIRE(model.scenes().scenes.size() == 5);
    CHECK(model.scenes().scenes.back().contents.slots[0] == kick);

    // MIDI learn: a tap picks a part and changes nothing.
    pun::ui::LearnSession learn;
    grid.set_learn(&learn);
    learn.start();
    frame();
    const auto before = model.scenes().scenes.size();
    click_at(grid, grid.add_part().getBounds().getCentre(), juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
    CHECK(learn.target() == "scene_add");
    CHECK(model.scenes().scenes.size() == before);
    click_at(grid, grid.scenes_layout().stop_all.x > 0 ? juce::Point<int>(grid.scenes_layout().stop_all.x + 10, 10)
                                                       : juce::Point<int>(10, 10),
             juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
    CHECK(learn.target() == "scene_stop_all");
    click_at(grid, {20, 10}, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
    CHECK(learn.target() == "scene_stop_1");
    learn.stop();
    frame();
    // A learned scene action launches.
    grid.perform(*pun::ui::parse_scene_action("scene_launch_2"), true);
    run(2);
    CHECK(model.scenes().launch.pending == drop);

    CHECK_FALSE(grid.hasKeyboardFocus(true));
    window.removeFromDesktop();
}

TEST_CASE("scenes ui: the SONG CHAIN's status lines and the CHAIN NEXT pin through a real window; no focus",
          "[ui][scenes][chain][desktop]")
{
    // Ctrl, as on Windows and Linux, on any machine (shortcut_ui_test has the Mac's Cmd).
    const pun::ui::ScopedKeyPlatform keys(pun::ui::KeyPlatform::other);
    // Issue #148: STEP n on the playing row, the CHAIN NEXT scene scrolled
    // off pins a tab (a tap scrolls to it), its line steady across the beat.
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    std::vector<float> buffer(512);
    double now = 0.0;
    pun::ui::TrackList list(16, 3);
    pun::ui::RowScroll row_scroll;
    ClipContents kc;
    kc.name = "KICK_4F";
    const ClipId kick = model.create_clip(kc);
    SceneContents a;
    a.name = "VERSE";
    a.slots = {kick};
    a.beats = 4;
    const auto verse = model.create_scene(a);
    a.name = "DROP";
    const auto drop = model.create_scene(a);
    REQUIRE(model.append_chain_step(verse));
    REQUIRE(model.append_chain_step(drop));

    juce::Component window;
    ScenesComponent grid(model);
    grid.set_row(&list, &row_scroll);
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    window.setBounds(area.getX(), area.getY(), 960, 220);
    grid.setBounds(0, 0, 960, 220);
    window.addAndMakeVisible(grid);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    const auto frame = [&] {
        float* out = buffer.data();
        engine.render(&out, 1, 512);
        now += 512 / 48.0;
        grid.tick(model.update(now), now);
    };
    frame();
    REQUIRE(grid.scenes_layout().rows == 1);

    // ▶ CHAIN: VERSE (step 1) plays on row 0; DROP, next, is off screen below.
    CHECK(model.play_chain(0));
    for (int k = 0; k < 4 * 96000 / 512 && model.scenes().launch.playing != verse; ++k) {
        frame();
    }
    REQUIRE(model.scenes().launch.playing == verse);
    for (int k = 0; k < 20; ++k) {
        frame();
    }
    CHECK(grid.info(0).look().contains(juce::String::fromUTF8("STEP 1 \xc2\xb7 BAR 1/1")));
    REQUIRE(grid.pin(false).isShowing());
    CHECK(grid.pin(false).look().contains("CHAIN NEXT"));
    CHECK_FALSE(grid.pin(true).isShowing());

    // A tap on the pin scrolls to DROP: its line says CHAIN NEXT, dashed and
    // steady (the same look through the beat's blink); VERSE pins at the top.
    juce::int64 time = juce::Time::currentTimeMillis() + 1000;
    const auto p = window.getLocalPoint(&grid.pin(false), grid.pin(false).getLocalBounds().getCentre());
    CHECK_FALSE(grid.pin(false).getWantsKeyboardFocus());
    pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p.toFloat(),
                          juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                          juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p.toFloat(), juce::ModifierKeys(),
                          juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time + 20);
    frame();
    CHECK(grid.scene_scroll().offset() == 1);
    const auto next_look = grid.info(0).look();
    CHECK(next_look.contains("CHAIN NEXTD|")); // D: dashed
    REQUIRE(grid.pin(true).isShowing());
    CHECK(grid.pin(true).look().contains("PLAYING"));
    for (int k = 0; k < 24; ++k) { // a quarter of a bar: a beat's blink on and off
        frame();
        CHECK(grid.info(0).look() == next_look);
    }
    CHECK_FALSE(grid.hasKeyboardFocus(true));
    window.removeFromDesktop();
}
