// The TRACKS row as JUCE components (issue #80): no part takes keyboard
// focus; a tap selects the engine's track; + ADD enables the next engine
// track listening on IN 1-2; MUTE MODE taps mute; the edit strip sets the
// engine's monitor, MUTE and source, moves and deletes; the row's keys; a
// typed name takes the keys only while typing and hands them back; MIDI
// learn picks a cell. Driven through a real window's peer, like the top
// bar's test.

#include "TracksRow.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/platform/computer_keyboard_source.hpp>
#include <pun/platform/input_manager.hpp>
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
          "[ui][tracks][focus][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    std::vector<Command> sent;
    pun::ui::ViewModel model(engine, [&](const Command& c) {
        sent.push_back(c);
        return engine.push_command(c);
    });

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

    host.grabKeyboardFocus();
    (void)pun::test::pump_messages_until([] { return false; }, std::chrono::milliseconds(100));
    juce::Component* const before = juce::Component::getCurrentlyFocusedComponent();
    const bool os_focus = before == &host;
    if (!os_focus) {
        WARN("the OS did not give the test window focus; the focus checks are skipped");
    }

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
    const auto focus_kept = [&] { return !os_focus || juce::Component::getCurrentlyFocusedComponent() == before; };
    // A key as the frame gets it (without the OS focus the peer would give it
    // to the window, not the host; see the top bar's test).
    const auto key = [&](const juce::KeyPress& k) { return os_focus ? peer->handleKeyPress(k) : host.keyPressed(k); };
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

    if (os_focus) {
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
