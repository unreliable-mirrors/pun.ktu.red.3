// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The TRACKS row as JUCE components (issue #80): no part takes keyboard
// focus; a tap selects the engine's track; + ADD enables the next engine
// track listening on IN 1-2; a cell's MUTE/SOLO button cycles; the edit strip sets the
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

TEST_CASE("tracks row: taps select the engine's track, + ADD, MUTE/SOLO, the edit strip, keys and learn; no focus",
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
    // A tap on a cell's MUTE/SOLO button (ADR 0332), at its centre.
    const auto button_tap = [&](juce::Component& c) {
        const auto b = pun::ui::cell_button_rect();
        press(c, {b.x + b.w / 2, b.y + b.h / 2}, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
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
    for (const Kind k : {Kind::add, Kind::pin, Kind::bar, Kind::done, Kind::name, Kind::colour,
                         Kind::source, Kind::monitor, Kind::mute_solo, Kind::move_left, Kind::move_right}) {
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

    // The cell's MUTE/SOLO button (ADR 0332): OFF -> MUTE -> SOLO -> OFF,
    // and it doesn't select.
    button_tap(row.cell(1));
    CHECK(engine.track_channel(1).mute);
    CHECK_FALSE(engine.track_solo(1));
    CHECK(engine.selected_track() == 0);
    button_tap(row.cell(1));
    CHECK_FALSE(engine.track_channel(1).mute);
    CHECK(engine.track_solo(1));
    CHECK(engine.selected_track() == 0);
    button_tap(row.cell(1));
    CHECK_FALSE(engine.track_channel(1).mute);
    CHECK_FALSE(engine.track_solo(1));
    CHECK(engine.selected_track() == 0);
    CHECK(row.track_list().count() == 2);
    CHECK(focus_kept());

    // Right-click (or a long press): the edit strip for that track.
    right_click(row.cell(1));
    REQUIRE(row.strip_open());
    CHECK(engine.selected_track() == 1);
    CHECK_FALSE(row.cell(0).isVisible()); // the row turned into the strip
    click(row.part(Kind::monitor));
    CHECK(engine.track_status(1).monitor);
    // One MUTE/SOLO button (ADR 0332) cycles as the cell's.
    click(row.part(Kind::mute_solo));
    CHECK(engine.track_channel(1).mute);
    click(row.part(Kind::mute_solo));
    CHECK_FALSE(engine.track_channel(1).mute);
    CHECK(engine.track_solo(1));
    click(row.part(Kind::mute_solo));
    CHECK_FALSE(engine.track_solo(1));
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
    // ADR 0406: Shift+1-8 (the scenes, through the mapping), 9 and 0 are not the row's.
    CHECK_FALSE(host.row.key_pressed(juce::KeyPress('3', juce::ModifierKeys::shiftModifier, '#')));
    CHECK_FALSE(host.row.key_pressed(juce::KeyPress('9', {}, '9')));
    CHECK_FALSE(host.row.key_pressed(juce::KeyPress('0', {}, '0')));
    frame();
    CHECK(engine.selected_track() == 0);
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

TEST_CASE("tracks row: a cell's MUTE/SOLO button cycles without selecting; MUTE n, SOLO n, MUTE/SOLO n; learn",
          "[ui][tracks][solo]")
{
    // Issue #290 (ADR 0332). A headless window, as the first case.
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });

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
    const auto b = pun::ui::cell_button_rect();
    // Anywhere on the button: its corners too (the stripe is part of it).
    const auto button_tap = [&](juce::Component& c, juce::Point<int> at) { press(c, at, left); };
    const juce::Point<int> centre{b.x + b.w / 2, b.y + b.h / 2};

    // Three tracks on the row; 01 selected.
    click(row.part(Kind::add));
    click(row.part(Kind::add));
    REQUIRE(row.track_list().count() == 3);
    click(row.cell(0));
    REQUIRE(engine.selected_track() == 0);

    // OFF -> MUTE -> SOLO -> OFF; the selection stays on 01.
    button_tap(row.cell(1), {b.x + 1, 1});
    CHECK(engine.track_channel(1).mute);
    CHECK_FALSE(engine.track_solo(1));
    button_tap(row.cell(1), {b.right() - 1, b.bottom() - 1});
    CHECK_FALSE(engine.track_channel(1).mute);
    CHECK(engine.track_solo(1));
    CHECK(model.state().tracks[1].solo);
    // Solos add up: 03 too.
    button_tap(row.cell(2), centre);
    button_tap(row.cell(2), centre);
    CHECK(engine.track_solo(2));
    CHECK(engine.any_track_solo());
    button_tap(row.cell(1), centre);
    CHECK_FALSE(engine.track_solo(1));
    CHECK_FALSE(engine.track_channel(1).mute);
    CHECK(engine.selected_track() == 0);
    // Just outside the button the cell selects.
    press(row.cell(1), {b.x - 2, centre.y}, left);
    CHECK(engine.selected_track() == 1);
    CHECK_FALSE(engine.track_channel(1).mute);

    // MUTE n and SOLO n still toggle; both on shows MUTE and the button
    // goes to SOLO next.
    row.perform({pun::ui::RowActionKind::mute, 1}, true);
    row.perform({pun::ui::RowActionKind::solo, 1}, true);
    CHECK(engine.track_channel(0).mute);
    CHECK(engine.track_solo(0));
    CHECK(pun::ui::mute_solo_of(model.state().tracks[0].mute, model.state().tracks[0].solo) ==
          pun::ui::MuteSolo::mute);
    button_tap(row.cell(0), centre);
    CHECK_FALSE(engine.track_channel(0).mute);
    CHECK(engine.track_solo(0));
    row.perform({pun::ui::RowActionKind::solo, 1}, true);
    CHECK_FALSE(engine.track_solo(0));
    row.perform({pun::ui::RowActionKind::mute, 1}, true);
    CHECK(engine.track_channel(0).mute);
    row.perform({pun::ui::RowActionKind::mute, 1}, true);
    CHECK_FALSE(engine.track_channel(0).mute);
    // MUTE/SOLO n cycles as the button.
    row.perform({pun::ui::RowActionKind::mute_solo, 1}, true);
    CHECK(engine.track_channel(0).mute);
    row.perform({pun::ui::RowActionKind::mute_solo, 1}, false); // the release does nothing
    CHECK(engine.track_channel(0).mute);
    row.perform({pun::ui::RowActionKind::mute_solo, 1}, true);
    CHECK(engine.track_solo(0));
    row.perform({pun::ui::RowActionKind::mute_solo, 1}, true);
    CHECK_FALSE(engine.track_solo(0));
    CHECK_FALSE(engine.track_channel(0).mute);

    // MIDI learn: the button picks MUTE/SOLO n, the rest of the cell SELECT;
    // neither acts.
    pun::ui::LearnSession learn;
    row.set_learn(&learn);
    learn.start();
    button_tap(row.cell(2), centre);
    CHECK(learn.target() == "track_mute_solo_3");
    CHECK(engine.track_solo(2)); // unchanged
    click(row.cell(2));
    CHECK(learn.target() == "track_select_3");
    CHECK(engine.selected_track() == 1);
    learn.stop();
    row.set_learn(nullptr);

    // The edit strip's one MUTE/SOLO, on 03 (soloed): SOLO -> OFF -> MUTE.
    press(row.cell(2), row.cell(2).getLocalBounds().getCentre(),
          juce::ModifierKeys(juce::ModifierKeys::rightButtonModifier));
    REQUIRE(row.strip_open());
    click(row.part(Kind::mute_solo));
    CHECK_FALSE(engine.track_solo(2));
    CHECK_FALSE(engine.track_channel(2).mute);
    click(row.part(Kind::mute_solo));
    CHECK(engine.track_channel(2).mute);
    click(row.part(Kind::done));

    window.removeFromDesktop();
}

TEST_CASE("tracks row: the cell's button is a stage hit target and + ADD takes the fixed column, at 1280, 1920, 3440",
          "[ui][tracks]")
{
    // ADR 0332: the frame's TRACKS row is 960, 1440 and 2580 wide there.
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    Host host(model);
    auto& row = host.row;
    for (const int width : {960, 1440, 2580}) {
        CAPTURE(width);
        host.setSize(width, pun::ui::frame::tracks_row_height);
        const auto& l = row.row_layout();
        CHECK(l.add.w == pun::ui::tracks::fixed_w);
        CHECK(l.add.right() == width);
        CHECK(row.part(Kind::add).getBounds() == juce::Rectangle<int>(l.add.x, l.add.y, l.add.w, l.add.h));
        const auto b = pun::ui::cell_button_rect();
        CHECK(b.h >= pun::ui::min_target_px);
        CHECK(b.w >= pun::ui::min_target_px);
        CHECK(b.right() == pun::ui::tracks::cell_w);
        CHECK(b.y == 0);
        const auto box = pun::ui::cell_button_box();
        CHECK(box.y >= pun::ui::tracks::stripe_h); // drawn under the stripe
        CHECK(box.x >= b.x);
        CHECK(box.right() <= b.right());
        CHECK(box.bottom() <= b.bottom());
        CHECK(box.w >= 36);
        CHECK(box.h >= 36);
    }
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
    model.history().attach(&row.row_for_history(), nullptr); // the set's UNDO holds the row (issue #458)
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

    // Issue #458: the set's UNDO brings the deleted copy back at its place;
    // UNDO again takes the DUPLICATE back: the copy leaves the row and the
    // selection on it goes to its left neighbour (not put back on the row).
    CHECK(model.history().undo_label() == "DELETE TRACK 05");
    REQUIRE(model.history().undo() == pun::ui::SetHistory::Outcome::done);
    frame();
    REQUIRE(list.count() == 5);
    CHECK(list.position_of(4) == 3u);
    CHECK(list.name(3) == "BASS 2 2");
    click(row.cell(3));
    REQUIRE(engine.selected_track() == 4);
    CHECK(model.history().undo_label() == "DUPLICATE TRACK 02");
    REQUIRE(model.history().undo() == pun::ui::SetHistory::Outcome::done);
    frame();
    frame();
    CHECK(list.count() == 4);
    CHECK_FALSE(list.position_of(4));
    CHECK(engine.selected_track() == 1); // BASS 2, its left neighbour
    CHECK(row.selected_position() == 2u);
    CHECK_FALSE(model.state().tracks[4].has_sound);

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
