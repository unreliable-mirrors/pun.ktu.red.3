// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The TRACKS row as JUCE components (issue #80): no part takes keyboard
// focus; a tap selects the engine's track; + ADD enables the next engine
// track listening on IN 1-2; MUTE MODE taps mute; the edit strip sets the
// engine's monitor, MUTE and source, moves and deletes; the row's keys; a
// typed name takes the keys only while typing and hands them back; MIDI
// learn picks a cell. Driven through a window's peer, like the top bar's
// test: a headless one (issue #173), so the focus is JUCE's and the OS can't
// withhold it; the SOLO case uses a real one.

#include "TracksRow.h"

#include "support/desktop_window.hpp"
#include "support/headless_window.hpp"
#include "support/pump_messages.hpp"
#include "support/test_samples.hpp"
#include "support/ui_clock.hpp"

#include <pun/engine/engine.hpp>
#include <pun/platform/computer_keyboard_source.hpp>
#include <pun/platform/input_manager.hpp>
#include <pun/ui/shortcut.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <chrono>
#include <set>
#include <vector>

using pun::app::RowTile;
using pun::app::TracksRowComponent;
using pun::engine::Command;
using pun::engine::CommandType;
using pun::engine::TrackSource;
using pun::platform::ComputerKeyboardSource;
using pun::platform::InputManager;
using Kind = RowTile::Kind;

namespace {

// Stands in for the frame: holds the focus and passes the row its keys.
struct Host final : juce::Component {
    explicit Host(pun::ui::ViewModel& model) : row(model)
    {
        setWantsKeyboardFocus(true);
        addAndMakeVisible(row);
        row.return_focus = [this] { grabKeyboardFocus(); };
        setSize(1440, 88);
    }
    void resized() override { row.setBounds(getLocalBounds()); }
    bool keyPressed(const juce::KeyPress& key) override { return row.key_pressed(key); }
    TracksRowComponent row;
};

} // namespace

TEST_CASE("tracks row: taps select the engine's track, + ADD, MUTE MODE, the edit strip, keys and learn; no focus",
          "[ui][tracks][focus]")
{
    // Ctrl, as on Windows and Linux, on any machine (shortcut_ui_test has the Mac's Cmd).
    const pun::ui::ScopedKeyPlatform keys(pun::ui::KeyPlatform::other);
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    std::vector<Command> sent;
    pun::ui::ViewModel model(engine, [&](const Command& c) {
        sent.push_back(c);
        return engine.push_command(c);
    });

    pun::test::HeadlessWindow window;
    Host host(model);
    window.setSize(host.getWidth(), host.getHeight());
    window.addAndMakeVisible(host);
    window.show();
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    auto& row = host.row;

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        (void)model.update(now);
        row.tick(0, now);
    };
    frame();

    std::vector<Command> played;
    std::set<int> down;
    InputManager manager{[&played](const Command& c) {
        played.push_back(c);
        return true;
    }};
    ComputerKeyboardSource::Hooks hooks;
    hooks.is_key_down = [&down](int code) { return down.count(code) > 0; };
    hooks.app_in_foreground = [] { return true; };
    manager.register_factory(
        "keyboard", [&window, hooks] { return std::make_unique<ComputerKeyboardSource>(&window, hooks); });
    REQUIRE(manager.add_source("keyboard") != nullptr);

    // The host holds the focus, as the frame does (the headless peer is the
    // focused window: no OS focus to wait for, issue #173).
    host.grabKeyboardFocus();
    REQUIRE(host.hasKeyboardFocus(false));
    juce::Component* const before = juce::Component::getCurrentlyFocusedComponent();

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto press = [&](juce::Component& c, juce::Point<int> local, juce::ModifierKeys button) {
        REQUIRE(c.isShowing());
        const auto at = window.getLocalPoint(&c, local).toFloat();
        time += 1000;
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at, button,
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                               time);
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at, juce::ModifierKeys(),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                               time + 30);
        frame();
    };
    const auto click = [&](juce::Component& c) {
        press(c, c.getLocalBounds().getCentre(), juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
    };
    const auto right_click = [&](juce::Component& c) {
        press(c, c.getLocalBounds().getCentre(), juce::ModifierKeys(juce::ModifierKeys::rightButtonModifier));
    };
    const auto focus_kept = [&] { return juce::Component::getCurrentlyFocusedComponent() == before; };
    // A key as the frame gets it: through the peer, to the focused component.
    const auto key = [&](const juce::KeyPress& k) { return peer->handleKeyPress(k); };
    const juce::ModifierKeys ctrl(juce::ModifierKeys::ctrlModifier);

    // No part of the row wants the keys.
    for (int i = 0; i < static_cast<int>(pun::ui::max_tracks); ++i) {
        CHECK_FALSE(row.cell(i).getWantsKeyboardFocus());
    }
    for (const Kind k : {Kind::add, Kind::mute_mode, Kind::pin, Kind::bar, Kind::done, Kind::name, Kind::colour,
                         Kind::source, Kind::monitor, Kind::mute, Kind::move_left, Kind::move_right}) {
        CHECK_FALSE(row.part(k).getWantsKeyboardFocus());
    }
    CHECK_FALSE(row.delete_button().getWantsKeyboardFocus());
    REQUIRE(row.track_list().count() == 1);

    // + ADD: engine track 1 joins the row, listening on IN 1-2, selected.
    click(row.part(Kind::add));
    REQUIRE(row.track_list().count() == 2);
    CHECK(engine.track_status(1).source == TrackSource::stereo(0));
    CHECK_FALSE(engine.track_status(1).monitor);
    CHECK(engine.selected_track() == 1);
    frame();

    // A tap selects (the engine's selected track), nothing else.
    click(row.cell(0));
    CHECK(engine.selected_track() == 0);
    CHECK_FALSE(row.strip_open());
    CHECK(focus_kept());

    // MUTE MODE (the tile latches): a tap mutes instead of selecting;
    // + ADD is its exit.
    click(row.part(Kind::mute_mode));
    CHECK(row.mute_mode().latched());
    click(row.cell(1));
    CHECK(engine.track_channel(1).mute);
    CHECK(engine.selected_track() == 0);
    click(row.cell(1));
    CHECK_FALSE(engine.track_channel(1).mute);
    click(row.part(Kind::add));
    CHECK_FALSE(row.mute_mode().active());
    CHECK(row.track_list().count() == 2); // EXIT, not + ADD

    // Right-click (or a long press): the edit strip for that track.
    right_click(row.cell(1));
    REQUIRE(row.strip_open());
    CHECK(engine.selected_track() == 1);
    CHECK_FALSE(row.cell(0).isVisible()); // the row turned into the strip
    click(row.part(Kind::monitor));
    CHECK(engine.track_status(1).monitor);
    click(row.part(Kind::mute));
    CHECK(engine.track_channel(1).mute);
    click(row.part(Kind::mute));
    CHECK_FALSE(engine.track_channel(1).mute);
    click(row.part(Kind::source)); // IN 1-2 -> MST (2 inputs assumed)
    CHECK(engine.track_status(1).source == TrackSource::master());
    CHECK_FALSE(engine.track_status(1).monitor); // MST never monitors
    // A swatch (they fit at 1440).
    click(row.part(Kind::swatch, 5));
    CHECK(row.track_list().colour(1) == 5);
    // MOVE ◀: track 1 goes first; the strip stays on it.
    click(row.part(Kind::move_left));
    CHECK(row.track_list().engine_track(0) == 1);
    CHECK(row.strip_open());
    click(row.part(Kind::done));
    CHECK_FALSE(row.strip_open());
    CHECK(focus_kept());

    // Keys: 1-8 the cells on screen, [ ], Ctrl+T, Ctrl+M, Esc.
    CHECK(key(juce::KeyPress('2', {}, '2')));
    frame();
    CHECK(engine.selected_track() == 0); // slot 2 is engine track 0 now
    CHECK(key(juce::KeyPress('[', {}, '[')));
    frame();
    CHECK(engine.selected_track() == 1);
    host.row.key_state_changed();
    CHECK(key(juce::KeyPress('T', ctrl, 0)));
    frame();
    CHECK(row.track_list().count() == 3);
    CHECK(engine.selected_track() == 2);
    CHECK(key(juce::KeyPress('M', ctrl, 0)));
    CHECK(engine.track_channel(2).mute);

    // A track selected elsewhere joins the row and comes into view.
    REQUIRE(engine.select_track(9));
    frame();
    CHECK(row.track_list().count() == 4);
    CHECK(row.track_list().position_of(9) == 3u);
    CHECK(row.selected_position() == 3u);

    {
        // Ctrl+R types a name: the capture holds the keys meanwhile, so the
        // instrument keys don't play; Enter keeps it and hands them back.
        CHECK(peer->handleKeyPress(juce::KeyPress('R', ctrl, 0)));
        CHECK(row.typing());
        CHECK(juce::Component::getCurrentlyFocusedComponent() != &host);
        const auto played_before = played.size();
        down.insert('B');
        for (const char c : std::string("bass")) {
            CHECK(peer->handleKeyPress(juce::KeyPress(c - 'a' + 'A', {}, static_cast<juce::juce_wchar>(c))));
        }
        CHECK(played.size() == played_before);
        CHECK(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::returnKey)));
        CHECK_FALSE(row.typing());
        CHECK_FALSE(row.strip_open()); // Enter in Name closes the strip
        CHECK(row.track_list().name(3) == "BASS");
        CHECK(juce::Component::getCurrentlyFocusedComponent() == &host);
        // The instrument keys play again at once: A is C3 (60).
        down.clear();
        down.insert('A');
        CHECK(peer->handleKeyPress(juce::KeyPress('A')));
        bool c4 = false;
        for (const auto& c : played) {
            c4 = c4 || (c.type == CommandType::note_on && c.payload.note_on.note == 60);
        }
        CHECK(c4);
        down.clear();
    }

    // The two-step delete: the bin, then the check. The row closes up and
    // the neighbour is selected; the engine track goes quiet.
    right_click(row.cell(3));
    REQUIRE(row.strip_open());
    auto& del = row.delete_button();
    press(del, {10, del.getHeight() / 2}, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier)); // the bin
    CHECK(del.state() == pun::ui::TwoStepDelete::State::armed);
    press(del, {del.getWidth() - 10, del.getHeight() / 2},
          juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier)); // the check
    CHECK_FALSE(row.strip_open());
    CHECK(row.track_list().count() == 3);
    CHECK_FALSE(row.track_list().position_of(9));
    CHECK(engine.track_status(9).source == TrackSource::none());
    CHECK(engine.selected_track() == row.track_list().engine_track(2));
    CHECK(sent.back().type == CommandType::play_clip); // its clip stopped

    // MIDI learn: a tap picks the cell's SELECT instead of selecting.
    pun::ui::LearnSession learn;
    row.set_learn(&learn);
    learn.start();
    const auto selected = engine.selected_track();
    click(row.cell(0));
    CHECK(learn.target() == "track_select_1");
    CHECK(engine.selected_track() == selected);
    click(row.part(Kind::add));
    CHECK(learn.target() == "track_add");
    CHECK(row.track_list().count() == 3);
    learn.stop();

    // A learned control's action.
    row.perform({pun::ui::RowActionKind::select, 1}, true);
    frame();
    CHECK(engine.selected_track() == row.track_list().engine_track(0));
    row.perform({pun::ui::RowActionKind::add, 0}, true);
    CHECK(row.track_list().count() == 4);
    CHECK(focus_kept());

    window.removeFromDesktop();
}

TEST_CASE("tracks row: SOLO MODE latched by its tile, taps solo two tracks, the edit strip's SOLO; unlatched",
          "[ui][tracks][solo][desktop]")
{
    // Issue #177 (ADR 0203).
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });

    juce::Component window;
    Host host(model);
    window.setSize(host.getWidth(), host.getHeight());
    window.addAndMakeVisible(host);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    auto& row = host.row;

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        (void)model.update(now);
        row.tick(0, now);
    };
    frame();
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto press = [&](juce::Component& c, juce::ModifierKeys button, int hold_ms) {
        REQUIRE(c.isShowing());
        CHECK_FALSE(c.getWantsKeyboardFocus());
        const auto at = window.getLocalPoint(&c, c.getLocalBounds().getCentre()).toFloat();
        time += 1000;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at, button,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                              time);
        frame();
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at, juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                              time + hold_ms);
        frame();
    };
    const auto left = juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier);
    const auto click = [&](juce::Component& c) { press(c, left, 30); };

    // Three tracks on the row.
    click(row.part(Kind::add));
    click(row.part(Kind::add));
    REQUIRE(row.track_list().count() == 3);
    click(row.cell(0));
    REQUIRE(engine.selected_track() == 0);

    // The SOLO tile sits under MUTE, beside + ADD.
    auto& solo_tile = row.part(Kind::solo_mode);
    CHECK(solo_tile.getX() == row.part(Kind::mute_mode).getX());
    CHECK(solo_tile.getY() == row.part(Kind::mute_mode).getBottom());

    // A tap latches it (and MUTE MODE ends: one mode at a time).
    click(row.part(Kind::mute_mode));
    REQUIRE(row.mute_mode().latched());
    click(solo_tile);
    REQUIRE(row.solo_mode().latched());
    CHECK_FALSE(row.mute_mode().active());

    // Taps solo two tracks instead of selecting; solos add up.
    click(row.cell(1));
    click(row.cell(2));
    CHECK(engine.track_solo(1));
    CHECK(engine.track_solo(2));
    CHECK_FALSE(engine.track_solo(0));
    CHECK(engine.any_track_solo());
    CHECK(engine.selected_track() == 0);
    CHECK_FALSE(engine.track_channel(1).mute);
    CHECK(model.state().tracks[1].solo);

    // Unlatched by a tap on the tile; taps select again, the solos stay.
    click(solo_tile);
    CHECK_FALSE(row.solo_mode().active());
    click(row.cell(2));
    CHECK(engine.selected_track() == 2);
    CHECK(engine.track_solo(1));
    CHECK(engine.track_solo(2));

    // The tile held (past the long press): SOLO MODE only while it is down.
    {
        const auto at = window.getLocalPoint(&solo_tile, solo_tile.getLocalBounds().getCentre()).toFloat();
        time += 1000;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at, left,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                              time);
        frame();
        CHECK(row.solo_mode().held());
        pun::test::advance_ui_clock(900.0); // past the long press: a hold
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at, juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                              time + 30);
        frame();
        CHECK_FALSE(row.solo_mode().active());
    }

    // + ADD is SOLO MODE's exit while it is on; Esc unlatches too.
    click(solo_tile);
    REQUIRE(row.solo_mode().latched());
    click(row.part(Kind::add));
    CHECK_FALSE(row.solo_mode().active());
    CHECK(row.track_list().count() == 3); // EXIT, not + ADD
    click(solo_tile);
    CHECK(host.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    CHECK_FALSE(row.solo_mode().active());

    // The edit strip's SOLO.
    press(row.cell(1), juce::ModifierKeys(juce::ModifierKeys::rightButtonModifier), 30);
    REQUIRE(row.strip_open());
    click(row.part(Kind::solo));
    CHECK_FALSE(engine.track_solo(1));
    click(row.part(Kind::solo));
    CHECK(engine.track_solo(1));
    click(row.part(Kind::done));

    // Learned: SOLO n and SOLO MODE; in SOLO MODE learn picks a cell's SOLO.
    row.perform({pun::ui::RowActionKind::solo, 3}, true);
    CHECK_FALSE(engine.track_solo(2));
    row.perform({pun::ui::RowActionKind::solo_mode, 0}, true);
    CHECK(row.solo_mode().latched());
    pun::ui::LearnSession learn;
    row.set_learn(&learn);
    learn.start();
    click(row.cell(0));
    CHECK(learn.target() == "track_solo_1");
    CHECK_FALSE(engine.track_solo(0));
    click(solo_tile);
    CHECK(learn.target() == "track_solo_mode");
    learn.stop();
    row.perform({pun::ui::RowActionKind::solo_mode, 0}, true);
    CHECK_FALSE(row.solo_mode().active());

    window.removeFromDesktop();
}

TEST_CASE("tracks row: DUPLICATE from the strip, Ctrl+D and a learned control; name, colour, place, selection, notes",
          "[ui][tracks][duplicate]")
{
    // Issue #233 (ADR 0268, 0269). A headless window, as the first case.
    // Ctrl, as on Windows and Linux, on any machine (shortcut_ui_test has the Mac's Cmd).
    const pun::ui::ScopedKeyPlatform keys(pun::ui::KeyPlatform::other);
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 4800), 60, {}, 0.0, 0.5f));

    pun::test::HeadlessWindow window;
    Host host(model);
    window.setSize(host.getWidth(), host.getHeight());
    window.addAndMakeVisible(host);
    window.show();
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    auto& row = host.row;
    struct Note {
        std::string text;
        pun::ui::MessageKind kind;
    };
    std::vector<Note> notes;
    row.post_message = [&](const juce::String& text, pun::ui::MessageKind kind) {
        notes.push_back({text.toStdString(), kind});
    };

    double now = 0.0;
    std::vector<float> l(512), r(512);
    float* out[] = {l.data(), r.data()};
    const auto frame = [&] {
        now += 20.0;
        engine.render(out, 2, 512); // the commands are taken up
        pun::engine::Event e;
        while (engine.pop_event(e)) {
        }
        (void)model.update(now);
        row.tick(0, now);
    };
    frame();
    host.grabKeyboardFocus();
    juce::Component* const before = juce::Component::getCurrentlyFocusedComponent();

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto press = [&](juce::Component& c, juce::Point<int> local, juce::ModifierKeys button) {
        REQUIRE(c.isShowing());
        const auto at = window.getLocalPoint(&c, local).toFloat();
        time += 1000;
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at, button,
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                               time);
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at, juce::ModifierKeys(),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                               time + 30);
        frame();
    };
    const auto left = juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier);
    const auto click = [&](juce::Component& c) { press(c, c.getLocalBounds().getCentre(), left); };
    const auto right_click = [&](juce::Component& c) {
        press(c, c.getLocalBounds().getCentre(), juce::ModifierKeys(juce::ModifierKeys::rightButtonModifier));
    };
    const juce::ModifierKeys ctrl(juce::ModifierKeys::ctrlModifier);
    const auto ctrl_d = [&] {
        const bool used = peer->handleKeyPress(juce::KeyPress('D', ctrl, 0));
        row.key_state_changed(); // released (OS repeat is ignored while held)
        frame();
        return used;
    };
    const auto& list = row.track_list();

    row.rename_track(0, "BASS");
    REQUIRE(list.count() == 1);
    REQUIRE(list.colour(0) == 0);

    // Ctrl+D: engine track 1, right after BASS, "BASS 2", the first unused
    // colour, selected, MUTED; the note.
    CHECK(ctrl_d());
    REQUIRE(list.count() == 2);
    CHECK(list.engine_track(1) == 1);
    CHECK(list.name(1) == "BASS 2");
    CHECK(list.colour(1) == 1);
    CHECK(engine.selected_track() == 1);
    CHECK(row.selected_position() == 1u);
    CHECK(engine.track_channel(1).mute);
    CHECK_FALSE(engine.track_channel(0).mute);
    CHECK(model.state().tracks[1].has_sound);
    CHECK(engine.playing_sound(1, pun::engine::SoundSlot::a) == engine.playing_sound(0, pun::engine::SoundSlot::a));
    REQUIRE_FALSE(notes.empty());
    CHECK(notes.back().text == "BASS DUPLICATED \xc2\xb7 MUTED");
    CHECK(notes.back().kind == pun::ui::MessageKind::info);
    CHECK(juce::Component::getCurrentlyFocusedComponent() == before);

    // + ADD a track at the end (engine track 2), then BASS again: the lowest
    // free engine track (3) goes right after BASS, as "BASS 3".
    click(row.part(Kind::add));
    REQUIRE(list.engine_track(2) == 2);
    click(row.cell(0));
    REQUIRE(engine.selected_track() == 0);
    CHECK(ctrl_d());
    REQUIRE(list.count() == 4);
    CHECK(list.engine_track(0) == 0);
    CHECK(list.engine_track(1) == 3);
    CHECK(list.engine_track(2) == 1);
    CHECK(list.engine_track(3) == 2);
    CHECK(list.name(1) == "BASS 3");
    CHECK(list.colour(3) == 3); // after 0, 1 and 2 (+ ADD's)
    CHECK(engine.selected_track() == 3);

    // The strip's DUPLICATE: shown between MOVE and the delete; the copy of
    // the strip's track; the strip follows onto the copy.
    right_click(row.cell(2)); // BASS 2
    REQUIRE(row.strip_open());
    auto& dup = row.part(Kind::duplicate);
    REQUIRE(dup.isShowing());
    CHECK_FALSE(dup.getWantsKeyboardFocus());
    CHECK(dup.getX() > row.part(Kind::move_right).getRight());
    CHECK(dup.getRight() < row.delete_button().getX());
    click(dup);
    REQUIRE(list.count() == 5);
    CHECK(list.engine_track(3) == 4);
    CHECK(list.name(3) == "BASS 2 2");
    CHECK(engine.selected_track() == 4);
    CHECK(row.strip_open());
    CHECK(row.selected_position() == 3u);
    CHECK(engine.track_channel(4).mute);

    // UNDO is the delete: the strip's two-step delete takes the copy off.
    auto& del = row.delete_button();
    press(del, {10, del.getHeight() / 2}, left);
    press(del, {del.getWidth() - 10, del.getHeight() / 2}, left);
    CHECK_FALSE(row.strip_open());
    CHECK(list.count() == 4);
    CHECK_FALSE(list.position_of(4));
    CHECK(engine.track_status(4).source == TrackSource::none());

    // A learned control acts on the selected track.
    click(row.cell(3)); // engine track 2 (+ ADD's, "TRACK 04")
    REQUIRE(engine.selected_track() == 2);
    row.perform({pun::ui::RowActionKind::duplicate, 0}, true);
    frame();
    REQUIRE(list.count() == 5);
    CHECK(list.engine_track(4) == 4);
    CHECK(list.name(4) == "TRACK 04 2");
    CHECK(engine.selected_track() == 4);
    CHECK(notes.back().text == "TRACK 04 DUPLICATED \xc2\xb7 MUTED");

    // MIDI learn: a tap on the strip's DUPLICATE picks track_duplicate.
    right_click(row.cell(0));
    REQUIRE(row.strip_open());
    pun::ui::LearnSession learn;
    row.set_learn(&learn);
    learn.start();
    click(row.part(Kind::duplicate));
    CHECK(learn.target() == "track_duplicate");
    CHECK(list.count() == 5);
    learn.stop();
    row.set_learn(nullptr);
    click(row.part(Kind::done));

    // Refused while the free track records: nothing changes.
    const auto next_free = *list.free_track();
    REQUIRE(engine.press_rec(next_free));
    frame();
    REQUIRE(engine.rec_status(next_free).phase != pun::engine::RecPhase::idle);
    CHECK(ctrl_d());
    CHECK(list.count() == 5);
    CHECK(notes.back().text == "CAN'T DUPLICATE WHILE RECORDING");
    CHECK(notes.back().kind == pun::ui::MessageKind::failure);

    // All 16 in use: refused with its note; the strip's DUPLICATE dims.
    while (!list.full()) {
        row.perform({pun::ui::RowActionKind::add, 0}, true);
        frame();
    }
    const auto selected = engine.selected_track();
    CHECK(ctrl_d());
    CHECK(list.count() == 16);
    CHECK(notes.back().text == "16 TRACKS IN USE");
    CHECK(notes.back().kind == pun::ui::MessageKind::failure);
    CHECK(engine.selected_track() == selected);
    row.perform({pun::ui::RowActionKind::edit, 0}, true);
    frame();
    REQUIRE(row.strip_open());
    click(row.part(Kind::duplicate)); // still tappable: it says why
    CHECK(list.count() == 16);
    CHECK(notes.back().text == "16 TRACKS IN USE");
    CHECK(juce::Component::getCurrentlyFocusedComponent() == before);

    window.removeFromDesktop();
}
