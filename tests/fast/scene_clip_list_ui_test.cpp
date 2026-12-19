// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// A scene cell's clip list (issue #328, ADR 0362) through a real window's
// peer: the empty cells' looks, a tap on an empty cell opens the list over
// its host (the cell PICKING, the rest dimmed), a tap on a row puts that
// clip in the cell (shared; Ctrl+Z undoes it), the mapped cell opens it, the
// arrow keys and the controller's actions move the cursor and jump sections,
// Enter and PUSH pick (NEW: a new empty clip), the chips jump, CLOSE, a tap
// outside and Esc close it, MIDI learn names its parts; nothing takes the
// keyboard focus. HEAR on a row (issue #330): one at a time, a pick,
// closing, STOP ALL and PANIC end it, scene_list_hear, learn.

#include "Scenes.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/shortcut.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

using pun::app::ScenesComponent;
using pun::engine::ClipContents;
using pun::engine::ClipId;
using pun::engine::Command;
using pun::engine::no_clip;
using pun::engine::SceneContents;
using pun::ui::ClipListAction;
using pun::ui::ClipListSection;

TEST_CASE("scene clip list ui: an empty cell opens the list; picks, keys, the controller, closing and learn",
          "[ui][scenes][clip_list][desktop]")
{
    const pun::ui::ScopedKeyPlatform keys(pun::ui::KeyPlatform::other);
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    std::vector<float> buffer(512);
    double now = 0.0;

    // Three tracks; KICK and BASS_A in VERSE, KICK in DROP (the newest),
    // BASS_B in no scene.
    pun::ui::TrackList list(16, 3);
    pun::ui::RowScroll row_scroll;
    ClipContents c;
    c.name = "KICK";
    const ClipId kick = model.create_clip(c);
    c.name = "BASS_A";
    c.beats = 8;
    const ClipId bass_a = model.create_clip(c);
    c.name = "BASS_B";
    const ClipId bass_b = model.create_clip(c);
    SceneContents a;
    a.name = "VERSE";
    a.slots = {kick, bass_a};
    a.beats = 8;
    const auto verse = model.create_scene(a);
    a.name = "DROP";
    a.slots = {kick};
    (void)model.create_scene(a);

    // A 1280 x 800 window hosts the grid and, over all of it, the list.
    juce::Component window;
    ScenesComponent grid(model);
    grid.set_row(&list, &row_scroll);
    std::vector<juce::String> messages;
    grid.post_message = [&](const juce::String& text, pun::ui::MessageKind) { messages.push_back(text); };
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    window.setBounds(area.getX(), area.getY(), 1280, 800);
    grid.setBounds(0, 140, 1280, 440);
    window.addAndMakeVisible(grid);
    window.addChildComponent(grid.clip_list());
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
    REQUIRE(grid.scenes_layout().rows >= 3);

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto click_at = [&](juce::Component& comp, juce::Point<int> at) {
        REQUIRE(comp.isShowing());
        CHECK_FALSE(comp.getWantsKeyboardFocus());
        const auto p = window.getLocalPoint(&comp, at);
        time += 1000;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p.toFloat(),
                              juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p.toFloat(), juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        frame();
    };
    const auto tap = [&](juce::Component& comp) { click_at(comp, comp.getLocalBounds().getCentre()); };
    auto& pick = grid.clip_list();
    const auto tap_in_list = [&](juce::Rectangle<int> r) { click_at(pick, r.getCentre()); };
    const auto slot = [&] { return model.scenes().find(verse)->contents.slots[2]; };
    const auto row_named = [&](const std::string& name) {
        const auto& rows = pick.list().rows;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (rows[i].name == name) {
                return i;
            }
        }
        CHECK(name == "a row of the list");
        return rows.size();
    };

    // The looks: VERSE's empty T03 a dim +; the newest scene's (DROP) T02 + CLIP.
    CHECK(grid.cell(0, 2).look().contains("|+|"));
    CHECK(grid.cell(1, 1).look().contains("|+ CLIP|"));

    // A tap on VERSE's empty T03 opens the list over the window, below the cell.
    tap(grid.cell(0, 2));
    REQUIRE(grid.clip_list_open());
    CHECK(grid.clip_list_scene() == verse);
    CHECK(grid.clip_list_track() == 2);
    CHECK(pick.getBounds() == window.getLocalBounds());
    CHECK(pick.placement().down);
    CHECK(pick.placement().list.w == 480);
    CHECK(pick.placement().list.y == window.getLocalArea(&grid.cell(0, 2), grid.cell(0, 2).getLocalBounds()).getBottom() + 4);
    CHECK(pick.cursor() == 0);
    REQUIRE(pick.list().rows.size() == 4); // NEW, KICK (T01), BASS_A (T02), BASS_B (on no track)
    CHECK(pick.list().rows[0].name == "+ NEW CLIP");

    // A tap on BASS_B (the cursor brings it into view): the cell shares it;
    // the list closes; Ctrl+Z undoes it.
    CHECK(pick.row_bounds(row_named("BASS_B")).isEmpty()); // below the body
    for (int k = 0; k < 3; ++k) {
        CHECK(grid.key_pressed(juce::KeyPress(juce::KeyPress::downKey)));
    }
    CHECK(pick.scroll() > 0);
    CHECK(pick.row_bounds(row_named("BASS_B")).getHeight() == 56);
    tap_in_list(pick.row_bounds(row_named("BASS_B")));
    CHECK_FALSE(grid.clip_list_open());
    CHECK(slot() == bass_b);
    REQUIRE_FALSE(messages.empty());
    CHECK(messages.back().contains("BASS_B INTO 01 VERSE"));
    grid.key_state_changed(); // no key is down: the next Ctrl+Z is a new press
    CHECK(model.history().undo() == pun::ui::SetHistory::Outcome::done); // Ctrl+Z, the frame's (issue #460)
    CHECK(slot() == no_clip);

    // The mapped cell opens it; keys move the cursor (Shift: by sections),
    // the controller's NEXT and PUSH pick BASS_A.
    grid.perform({pun::ui::SceneActionKind::cell, 1, 3}, true);
    REQUIRE(grid.clip_list_open());
    CHECK(grid.key_pressed(juce::KeyPress(juce::KeyPress::downKey)));
    CHECK(pick.cursor() == 1);
    CHECK(grid.key_pressed(juce::KeyPress(juce::KeyPress::upKey, juce::ModifierKeys::shiftModifier, 0)));
    CHECK(pick.cursor() == 0);
    CHECK(grid.key_pressed(juce::KeyPress(juce::KeyPress::downKey, juce::ModifierKeys::shiftModifier, 0)));
    CHECK(pick.cursor() == 1); // OTHER TRACKS
    grid.perform_list(ClipListAction::next, true);
    CHECK(pick.cursor() == row_named("BASS_A"));
    // SHIFT held: a turn jumps sections (back to NEW).
    grid.perform_list(ClipListAction::shift, true);
    grid.perform_list(ClipListAction::prev, true);
    grid.perform_list(ClipListAction::prev, true);
    CHECK(pick.cursor() == 0);
    grid.perform_list(ClipListAction::shift, false);
    // The encoder as a knob: the first message sets where it is.
    grid.perform_list(ClipListAction::turn, true, 64.0f / 127.0f, true);
    CHECK(pick.cursor() == 0);
    grid.perform_list(ClipListAction::turn, true, 66.0f / 127.0f, true);
    CHECK(pick.cursor() == row_named("BASS_A"));
    grid.perform_list(ClipListAction::pick, true);
    CHECK_FALSE(grid.clip_list_open());
    CHECK(slot() == bass_a);
    grid.key_state_changed(); // no key is down: the next Ctrl+Z is a new press
    CHECK(model.history().undo() == pun::ui::SetHistory::Outcome::done); // Ctrl+Z, the frame's (issue #460)
    CHECK(slot() == no_clip);

    // Closing: a tap outside the list, CLOSE, Esc, the controller's CLOSE.
    tap(grid.cell(0, 2));
    REQUIRE(grid.clip_list_open());
    click_at(pick, {1270, 790});
    CHECK_FALSE(grid.clip_list_open());
    tap(grid.cell(0, 2));
    tap_in_list(pick.close_bounds());
    CHECK_FALSE(grid.clip_list_open());
    tap(grid.cell(0, 2));
    CHECK(grid.key_pressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    CHECK_FALSE(grid.clip_list_open());
    tap(grid.cell(0, 2));
    grid.perform_list(ClipListAction::close, true);
    CHECK_FALSE(grid.clip_list_open());
    CHECK(slot() == no_clip);

    // The chips jump; Enter picks NEW: a new empty clip, 1 bar.
    tap(grid.cell(0, 2));
    tap_in_list(pick.chip_bounds(ClipListSection::other_tracks));
    CHECK(pick.cursor() == 1);
    CHECK(grid.clip_list_open());
    tap_in_list(pick.chip_bounds(ClipListSection::new_clip));
    CHECK(pick.cursor() == 0);
    CHECK(grid.key_pressed(juce::KeyPress(juce::KeyPress::returnKey)));
    CHECK_FALSE(grid.clip_list_open());
    REQUIRE(slot() != no_clip);
    const auto made = model.clip(slot());
    REQUIRE(made);
    CHECK(made->name().starts_with("CLIP_"));
    CHECK(made->beats() == 4);
    CHECK(made->notes().empty());
    CHECK(engine.track_clip(2).pending == no_clip); // nothing launched

    // MIDI learn: a tap on a part names it; the list stays open.
    grid.key_state_changed(); // no key is down: the next Ctrl+Z is a new press
    CHECK(model.history().undo() == pun::ui::SetHistory::Outcome::done); // Ctrl+Z, the frame's (issue #460)
    tap(grid.cell(0, 2));
    REQUIRE(grid.clip_list_open());
    pun::ui::LearnSession learn;
    grid.set_learn(&learn);
    learn.start();
    frame();
    tap_in_list(pick.close_bounds());
    CHECK(learn.target() == "scene_list_close");
    CHECK(grid.clip_list_open());
    tap_in_list(pick.chip_bounds(ClipListSection::recent));
    CHECK(learn.target() == "scene_list_recent");
    const auto foot = juce::Rectangle<int>(pick.placement().list.x, pick.placement().list.y, pick.placement().list.w,
                                           pick.placement().list.h)
                          .removeFromBottom(30)
                          .removeFromLeft(40);
    tap_in_list(foot);
    CHECK(learn.target() == "scene_list_turn");
    learn.stop();
    frame();
    CHECK(grid.key_pressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    CHECK_FALSE(grid.clip_list_open());
    CHECK(slot() == no_clip);

    CHECK_FALSE(grid.hasKeyboardFocus(true));
    CHECK_FALSE(pick.hasKeyboardFocus(true));
    window.removeFromDesktop();
}

TEST_CASE("scene clip list ui: HEAR on a row, one at a time; a pick, closing, STOP ALL and PANIC end it; learn",
          "[ui][scenes][clip_list][hear][desktop]")
{
    const pun::ui::ScopedKeyPlatform keys(pun::ui::KeyPlatform::other);
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    // T03's sound (the list's track): a DC sample, so HEAR sounds.
    engine.publish(2, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 96000), 60,
                                                  pun::test::instant_envelope()));
    pun::ui::ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    std::vector<float> buffer(512);
    double now = 0.0;

    pun::ui::TrackList list(16, 3);
    pun::ui::RowScroll row_scroll;
    ClipContents c;
    c.name = "KICK";
    c.notes.push_back({});
    c.notes.back().pitch = 60;
    c.notes.back().length = 480;
    const ClipId kick = model.create_clip(c);
    c.name = "BASS_A";
    c.beats = 8;
    const ClipId bass_a = model.create_clip(c);
    SceneContents a;
    a.name = "VERSE";
    a.slots = {kick, bass_a};
    a.beats = 8;
    const auto verse = model.create_scene(a);

    juce::Component window;
    ScenesComponent grid(model);
    grid.set_row(&list, &row_scroll);
    grid.post_message = [](const juce::String&, pun::ui::MessageKind) {};
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    window.setBounds(area.getX(), area.getY(), 1280, 800);
    grid.setBounds(0, 140, 1280, 440);
    window.addAndMakeVisible(grid);
    window.addChildComponent(grid.clip_list());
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

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto click_at = [&](juce::Component& comp, juce::Point<int> at) {
        REQUIRE(comp.isShowing());
        const auto p = window.getLocalPoint(&comp, at);
        time += 1000;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p.toFloat(),
                              juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p.toFloat(), juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        frame();
    };
    auto& pick = grid.clip_list();
    const auto& hear = grid.clip_list_hear();
    const auto tap_in_list = [&](juce::Rectangle<int> r) { click_at(pick, r.getCentre()); };
    const auto open = [&] {
        click_at(grid.cell(0, 2), grid.cell(0, 2).getLocalBounds().getCentre());
        REQUIRE(grid.clip_list_open());
    };
    const auto slot = [&] { return model.scenes().find(verse)->contents.slots[2]; };
    const auto heard = [&] { return engine.hear_status(); };

    // NEW has no HEAR; KICK and BASS_A have one at the row's right end, 80 x 56.
    open();
    REQUIRE(pick.list().rows.size() == 3); // NEW, KICK (T01), BASS_A (T02)
    CHECK(pick.hear_bounds(0).isEmpty());
    const auto kick_hear = pick.hear_bounds(1);
    REQUIRE_FALSE(kick_hear.isEmpty());
    CHECK(kick_hear.getWidth() == 80);
    CHECK(kick_hear.getHeight() == 56);
    CHECK(kick_hear.getRight() == pick.row_bounds(1).getRight());

    // A tap on KICK's HEAR: it plays (no CUE: on MAIN); the list stays, nothing picked.
    tap_in_list(kick_hear);
    CHECK(grid.clip_list_open());
    CHECK(slot() == no_clip);
    CHECK(hear.active());
    frame();
    CHECK(heard().state == pun::engine::HearState::playing);
    CHECK(heard().clip == kick);
    CHECK(heard().track == 2);
    CHECK(hear.playing());
    CHECK(hear.warns());
    CHECK(hear.look(pick.list().rows[1]) == pun::ui::ClipHearLook::playing);

    // BASS_A's HEAR replaces it; a second tap stops it.
    tap_in_list(pick.hear_bounds(2));
    frame();
    CHECK(heard().clip == bass_a);
    CHECK(hear.look(pick.list().rows[1]) == pun::ui::ClipHearLook::idle);
    CHECK(hear.look(pick.list().rows[2]) == pun::ui::ClipHearLook::playing);
    tap_in_list(pick.hear_bounds(2));
    frame();
    CHECK_FALSE(hear.active());
    CHECK(heard().state == pun::engine::HearState::off);

    // scene_list_hear: on the cursor's row (a HEAR tap moved it there; NEW:
    // nothing to hear), then KICK.
    CHECK(pick.cursor() == 2);
    grid.perform_list(ClipListAction::jump_new, true);
    grid.perform_list(ClipListAction::hear, true);
    CHECK_FALSE(hear.active());
    CHECK(pick.status().contains("NOTHING TO HEAR"));
    grid.perform_list(ClipListAction::next, true);
    grid.perform_list(ClipListAction::hear, true);
    frame();
    CHECK(heard().clip == kick);
    grid.perform_list(ClipListAction::hear, true); // again: stops
    frame();
    CHECK(heard().state == pun::engine::HearState::off);

    // A pick (the row outside its HEAR) ends it.
    tap_in_list(kick_hear);
    frame();
    REQUIRE(heard().state == pun::engine::HearState::playing);
    tap_in_list(pick.row_bounds(1).withTrimmedRight(80));
    CHECK_FALSE(grid.clip_list_open());
    CHECK(slot() == kick);
    frame();
    CHECK(heard().state == pun::engine::HearState::off);
    CHECK_FALSE(hear.active());
    grid.key_state_changed();
    CHECK(model.history().undo() == pun::ui::SetHistory::Outcome::done); // Ctrl+Z, the frame's (issue #460)
    CHECK(slot() == no_clip);

    // Closing the list ends it (Esc, CLOSE).
    open();
    tap_in_list(pick.hear_bounds(1));
    frame();
    REQUIRE(heard().state == pun::engine::HearState::playing);
    CHECK(grid.key_pressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    frame();
    CHECK(heard().state == pun::engine::HearState::off);
    open();
    tap_in_list(pick.hear_bounds(1));
    frame();
    tap_in_list(pick.close_bounds());
    frame();
    CHECK(heard().state == pun::engine::HearState::off);

    // STOP ALL and PANIC end it in the engine: the row and the foot follow, the list stays.
    for (const bool panic : {false, true}) {
        INFO(panic);
        open();
        tap_in_list(pick.hear_bounds(1));
        frame();
        REQUIRE(hear.playing());
        CHECK((panic ? model.panic() : model.stop_all()));
        frame();
        frame();
        CHECK_FALSE(hear.active());
        CHECK(grid.clip_list_open());
        grid.close_clip_list();
    }

    // MIDI learn: a tap on a HEAR button names scene_list_hear; nothing plays.
    open();
    pun::ui::LearnSession learn;
    grid.set_learn(&learn);
    learn.start();
    frame();
    tap_in_list(pick.hear_bounds(1));
    CHECK(learn.target() == "scene_list_hear");
    CHECK_FALSE(hear.active());
    learn.stop();
    frame();
    grid.close_clip_list();
    window.removeFromDesktop();
}
