// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SETS in the app (issue #140, ADR 0166): SetSession with a real engine and
// the set thread, without a window (the file chooser is stood in for).
// SAVE on an untitled set asks for a place and adds .punk3; SAVING..., then
// SAVED <name>; a change during the write keeps the dot; OPEN replaces the
// set (tempo, the TRACKS row) and is clean; a bad file says CAN'T OPEN and
// changes nothing; NEW, OPEN and quitting with the dot ask in the box:
// Esc cancels, DON'T SAVE goes on, Enter saves and goes on, a failed save
// stops; the box eats every key. An older .punset set (ADR 0189) opens, by
// OPEN... and OPEN RECENT; SAVE keeps its name, SAVE AS... offers .punk3.
// The stage box's keys (issue #235, ADR 0274): Left / Right / Tab move the
// highlight with wrap-around, Enter presses it, Esc cancels, the ENTER hint
// moves along, OS repeat moves once.

#include "SetSession.h"
#include "TopBar.h"

#include "support/temp_path.hpp"

#include <pun/engine/engine.hpp>
#include <pun/platform/set_file.hpp>
#include <pun/ui/recent_sets.hpp>
#include <pun/ui/set_session.hpp>
#include <pun/ui/track_row_edits.hpp>
#include <pun/ui/shortcut.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace e = pun::engine;
namespace u = pun::ui;
using pun::app::SetSession;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("set-session");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

juce::File to_juce(const fs::path& p) { return juce::File(juce::String(p.wstring().c_str())); }

struct Rig {
    juce::ScopedJuceInitialiser_GUI juce_init;
    TempDir temp;
    e::Engine engine;
    u::ViewModel model{engine, [this](const e::Command& c) { return engine.push_command(c); }};
    juce::Component host;
    u::TrackList row{u::max_tracks, 1};
    u::SpectrumOverlay overlay; // issue #226: MASTER's
    std::vector<std::pair<std::string, u::MessageKind>> messages;
    int opened = 0;
    // The chooser stand-in: what the next chooser returns (empty: cancelled).
    fs::path next_choice;
    int choosers = 0;
    bool last_chooser_saves = false;
    fs::path last_initial; // the file or folder the chooser started at
    double now = 1000.0;
    std::unique_ptr<SetSession> session;

    Rig()
    {
        engine.prepare(48000.0, 512);
        host.setBounds(0, 0, 1280, 720);
        SetSession::Hooks hooks;
        hooks.row = [this]() -> u::TrackList& { return row; };
        hooks.opened = [this](u::TrackList r) {
            row.replace(std::move(r));
            ++opened;
        };
        hooks.spectrum_overlay = [this]() -> u::SpectrumOverlay& { return overlay; };
        hooks.post_message = [this](const juce::String& t, u::MessageKind k) {
            messages.emplace_back(t.toStdString(), k);
        };
        hooks.choose = [this](bool save, const juce::File& initial, std::function<void(const juce::File&)> done) {
            ++choosers;
            last_initial = fs::path(initial.getFullPathName().toWideCharPointer());
            last_chooser_saves = save;
            done(next_choice.empty() ? juce::File() : to_juce(next_choice));
        };
        session = std::make_unique<SetSession>(engine, model, host, std::move(hooks), temp.dir / "sets",
                                               temp.dir / "settings" / "recent-sets.txt");
    }

    // Frames until `done` (the set thread and an open's wait), 10 ms apart;
    // after each, the set thread's jobs are waited for.
    template <typename F>
    bool frames_until(F done, int max_frames = 400)
    {
        for (int i = 0; i < max_frames; ++i) {
            now += 10.0;
            (void)model.update(now);
            session->tick(now);
            if (done()) {
                return true;
            }
            // The set thread's jobs finish before the next frame (issue #156:
            // a 20 ms wait per frame ran out of frames under load).
            if (!session->io().wait_idle(std::chrono::seconds(30))) {
                return false;
            }
        }
        return false;
    }
    bool settle()
    {
        return frames_until([this] { return !session->saving() && !session->opening(); });
    }
    [[nodiscard]] double tempo() const { return engine.capture_set().transport.tempo_bpm; }
    [[nodiscard]] std::string last() const { return messages.empty() ? std::string() : messages.back().first; }
};

} // namespace

TEST_CASE("set session: SAVE, SAVE AS and the dot", "[ui][sets]")
{
    Rig r;
    auto& s = *r.session;
    CHECK(s.name() == "UNTITLED");
    CHECK_FALSE(s.dirty());
    REQUIRE(r.model.set_tempo(133.0));
    CHECK(s.dirty());

    // SAVE on an untitled set asks for a place; .punk3 is added.
    r.next_choice = r.temp.dir / "sets" / "Friday Gig";
    s.command(u::SetCommand::save);
    CHECK(r.choosers == 1);
    CHECK(r.last_chooser_saves);
    CHECK(fs::is_directory(r.temp.dir / "sets")); // the folder is made on first use
    CHECK(r.last() == "SAVING...");
    CHECK(s.saving());
    REQUIRE(r.settle());
    CHECK(r.last() == "SAVED FRIDAY GIG");
    CHECK(r.last_initial == r.temp.dir / "sets" / "UNTITLED.punk3");
    CHECK(s.path() == r.temp.dir / "sets" / "Friday Gig.punk3");
    CHECK(s.name() == "FRIDAY GIG");
    CHECK_FALSE(s.dirty());
    const auto file = pun::platform::SetFile::read(s.path());
    REQUIRE(file.state);
    CHECK(file.state->transport.tempo_bpm == 133.0);
    CHECK(file.state->row.present);

    // SAVE on a titled set writes to its file, no chooser; a change made
    // while it writes keeps the dot.
    REQUIRE(r.model.set_tempo(140.0));
    s.command(u::SetCommand::save);
    REQUIRE(r.model.set_tempo(141.0)); // after the capture
    CHECK(r.choosers == 1);
    REQUIRE(r.settle());
    CHECK(r.last() == "SAVED FRIDAY GIG");
    CHECK(s.dirty());
    CHECK(pun::platform::SetFile::read(s.path()).state->transport.tempo_bpm == 140.0);

    // Two saves asked for while one writes fold into one more.
    s.command(u::SetCommand::save);
    s.command(u::SetCommand::save);
    s.command(u::SetCommand::save);
    REQUIRE(r.settle());
    CHECK_FALSE(s.dirty());
    CHECK(pun::platform::SetFile::read(s.path()).state->transport.tempo_bpm == 141.0);

    // A TRACKS row change is a change too.
    u::rename_row_track(r.model, r.row, 0, "LEAD"); // a step (issue #458)
    CHECK(s.dirty());

    // SAVE AS... moves the set to a new file; cancelled, nothing happens.
    r.next_choice.clear();
    s.command(u::SetCommand::save_as);
    CHECK(r.choosers == 2);
    CHECK_FALSE(s.saving());
    r.next_choice = r.temp.dir / "other.punset";
    s.command(u::SetCommand::save_as);
    REQUIRE(r.settle());
    CHECK(s.name() == "OTHER");
    CHECK_FALSE(s.dirty());

    // A failed save says why in red and keeps the dot and the file.
    REQUIRE(r.model.set_tempo(90.0));
    { std::ofstream(r.temp.dir / "blocker") << "x"; }
    s.save_to(r.temp.dir / "blocker" / "x"); // the folder is a file
    REQUIRE(r.settle());
    CHECK(r.last().rfind("NOT SAVED: ", 0) == 0);
    CHECK(r.messages.back().second == u::MessageKind::failure);
    CHECK(s.name() == "OTHER");
    CHECK(s.dirty());
}

TEST_CASE("set session: OPEN replaces the set; a bad file changes nothing; NEW", "[ui][sets]")
{
    Rig r;
    auto& s = *r.session;
    REQUIRE(r.model.set_tempo(97.5));
    (void)u::add_row_track(r.model, r.row); // a step (issue #458)
    u::rename_row_track(r.model, r.row, 1, "BASS");
    r.next_choice = r.temp.dir / "a.punk3";
    s.command(u::SetCommand::save_as);
    REQUIRE(r.settle());
    REQUIRE_FALSE(s.dirty());

    // NEW (clean: no box): an empty set, UNTITLED, the tempo's default.
    s.command(u::SetCommand::new_set);
    CHECK_FALSE(s.prompt().asking());
    CHECK(s.opening());
    CHECK(s.menu_state().opening);
    CHECK_FALSE(u::set_menu_entries(s.menu_state())[0].enabled);
    REQUIRE(r.settle());
    CHECK(r.opened == 1);
    CHECK(s.name() == "UNTITLED");
    CHECK(r.tempo() == e::SetTransport{}.tempo_bpm);
    CHECK(r.row.count() == 1);
    CHECK_FALSE(s.dirty());
    CHECK(r.last() == "NEW SET");

    // OPEN: the chooser, then the set is read and replaces this one.
    s.command(u::SetCommand::open);
    CHECK(r.choosers == 2);
    CHECK_FALSE(r.last_chooser_saves);
    CHECK(r.last() == "OPENING A...");
    REQUIRE(r.settle());
    CHECK(r.opened == 2);
    CHECK(r.last() == "OPENED A");
    CHECK(s.name() == "A");
    CHECK(r.tempo() == 97.5);
    REQUIRE(r.row.count() == 2);
    CHECK(r.row.name(1) == "BASS");
    CHECK_FALSE(s.dirty()); // the restore's own changes are the opened set

    // A bad file: CAN'T OPEN in red, the set as it was.
    REQUIRE(r.model.set_tempo(111.0));
    { std::ofstream(r.temp.dir / "bad.punset") << "not a zip"; }
    s.open_path(r.temp.dir / "bad.punset"); // dirty: the box asks first
    REQUIRE(s.prompt().asking());
    s.prompt().press(1); // DON'T SAVE
    REQUIRE(r.settle());
    CHECK(r.last() == "CAN'T OPEN: NOT A ZIP");
    CHECK(r.messages.back().second == u::MessageKind::failure);
    CHECK(r.opened == 2);
    CHECK(s.name() == "A");
    CHECK(r.tempo() == 111.0);
    CHECK(s.dirty());
    s.open_path(r.temp.dir / "missing.punset");
    s.prompt().press(1);
    REQUIRE(r.settle());
    CHECK(r.last() == "CAN'T OPEN: SET NOT FOUND");
}

TEST_CASE("set session: MASTER's spectrum overlay is saved with the set, marks it unsaved, opens back", "[ui][sets][spectrum]")
{
    // Issue #226 (ADR 0249): the tracks over MAIN's spectrum.
    Rig r;
    auto& s = *r.session;
    (void)u::add_row_track(r.model, r.row); // a step (issue #458)
    (void)u::add_row_track(r.model, r.row); // a step (issue #458)
    (void)u::add_row_track(r.model, r.row); // tracks 1-4 on the row, a step each (issue #458)
    r.next_choice = r.temp.dir / "spec.punk3";
    s.command(u::SetCommand::save_as);
    REQUIRE(r.settle());
    REQUIRE_FALSE(s.dirty());
    // A track put on the overlay (an undo step, as MASTER makes it): the dot.
    {
        u::SetHistory::Transaction step(r.model.history(), "SPECTRUM T04 ON", u::UndoScope::of_spectrum());
        CHECK(r.overlay.toggle(3) == u::SpectrumOverlay::Toggle::added);
    }
    CHECK(s.dirty());
    {
        u::SetHistory::Transaction step(r.model.history(), "SPECTRUM T02 ON", u::UndoScope::of_spectrum());
        CHECK(r.overlay.toggle(1) == u::SpectrumOverlay::Toggle::added);
    }
    s.command(u::SetCommand::save);
    REQUIRE(r.settle());
    CHECK_FALSE(s.dirty());
    const auto file = pun::platform::SetFile::read(r.temp.dir / "spec.punk3");
    REQUIRE(file.state.has_value());
    CHECK(file.state->spectrum.overlay == std::vector<std::uint32_t>{3, 1});

    // NEW: none; OPEN: the set's, in its order, clean.
    s.command(u::SetCommand::new_set);
    REQUIRE(r.settle());
    CHECK(r.overlay.empty());
    CHECK_FALSE(s.dirty());
    s.open_path(r.temp.dir / "spec.punk3");
    REQUIRE(r.settle());
    CHECK(r.overlay.tracks() == std::vector<std::size_t>{3, 1});
    CHECK_FALSE(s.dirty());

    // A set whose overlay names a track off its row opens without it.
    e::SetState odd = r.engine.capture_set();
    odd.row.present = true;
    odd.row.tracks = {{0, "", 0}, {2, "", 1}};
    odd.spectrum.overlay = {2, 5};
    REQUIRE(pun::platform::SetFile::write(r.temp.dir / "odd.punk3", odd).ok);
    s.open_path(r.temp.dir / "odd.punk3");
    REQUIRE(r.settle());
    CHECK(r.overlay.tracks() == std::vector<std::size_t>{2});
    CHECK_FALSE(s.dirty());
}

TEST_CASE("set session: undo back to the saved state clears the dot; OPEN clears the undo stack, SAVE doesn't "
          "(issue 451)",
          "[ui][sets][undo]")
{
    Rig r;
    auto& s = *r.session;
    auto& h = r.model.history();
    REQUIRE(h.armed()); // the session opened the set the app starts with
    REQUIRE(r.model.set_master_limit_on(false));
    REQUIRE(r.frames_until([&s] { return s.dirty(); }));
    CHECK(h.undo() == u::SetHistory::Outcome::done);
    REQUIRE(r.frames_until([&s] { return !s.dirty(); })); // back at the state it opened as
    CHECK(h.redo() == u::SetHistory::Outcome::done);
    REQUIRE(r.frames_until([&s] { return s.dirty(); }));

    // SAVE: the stack stays; one more step, then undo it: clean again.
    r.next_choice = r.temp.dir / "undo.punk3";
    s.command(u::SetCommand::save_as);
    REQUIRE(r.settle());
    CHECK_FALSE(s.dirty());
    CHECK(h.size() == 1);
    REQUIRE(r.model.set_tempo(150.0));
    REQUIRE(r.frames_until([&s] { return s.dirty(); }));
    CHECK(h.undo() == u::SetHistory::Outcome::done);
    REQUIRE(r.frames_until([&s] { return !s.dirty(); }));
    // Undone past the save: unsaved again.
    CHECK(h.undo() == u::SetHistory::Outcome::done);
    REQUIRE(r.frames_until([&s] { return s.dirty(); }));
    // A change no step holds (a row rename outside a step; a row rename is a
    // step since #458) keeps the dot through undo and redo.
    CHECK(h.redo() == u::SetHistory::Outcome::done);
    REQUIRE(r.frames_until([&s] { return !s.dirty(); }));
    {
        u::SetHistory::NotAStep not_a_step(h);
        r.row.rename(0, "LEAD");
    }
    REQUIRE(r.model.set_master_level(-3.0f));
    CHECK(h.undo() == u::SetHistory::Outcome::done);
    for (int i = 0; i < 3; ++i) {
        r.now += 10.0;
        (void)r.model.update(r.now);
        s.tick(r.now);
    }
    CHECK(s.dirty());

    // OPEN: the stack empties.
    CHECK(h.can_redo());
    s.open_path(r.temp.dir / "undo.punk3");
    if (s.prompt().asking()) {
        s.prompt().press(1); // DON'T SAVE
    }
    REQUIRE(r.settle());
    CHECK_FALSE(s.dirty());
    CHECK(h.size() == 0);
    CHECK(h.redo_size() == 0);
    CHECK(h.violations() == 0);
}

TEST_CASE("set session: an older .punset set opens; SAVE keeps its name, SAVE AS offers .punk3", "[ui][sets]")
{
    Rig r;
    auto& s = *r.session;
    // A set saved before ADR 0189: the same contents, the old name.
    const fs::path old = r.temp.dir / "Old Gig.punset";
    e::SetState state;
    state.transport.tempo_bpm = 101.0;
    REQUIRE(pun::platform::SetFile::write(old, state).ok);

    // OPEN... (both extensions in the filter) opens it, named without .punset.
    r.next_choice = old;
    s.command(u::SetCommand::open);
    REQUIRE(r.settle());
    CHECK(r.last() == "OPENED OLD GIG");
    CHECK(s.name() == "OLD GIG");
    CHECK(s.path() == old);
    CHECK(r.tempo() == 101.0);

    // SAVE writes back to the same .punset file, not renamed.
    REQUIRE(r.model.set_tempo(102.0));
    const int choosers = r.choosers;
    s.command(u::SetCommand::save);
    REQUIRE(r.settle());
    CHECK(r.choosers == choosers); // no chooser
    CHECK(r.last() == "SAVED OLD GIG");
    CHECK(s.path() == old);
    CHECK_FALSE(fs::exists(r.temp.dir / "Old Gig.punk3"));
    CHECK(pun::platform::SetFile::read(old).state->transport.tempo_bpm == 102.0);

    // SAVE AS... offers the .punk3 name beside it.
    r.next_choice.clear();
    s.command(u::SetCommand::save_as);
    CHECK(r.last_initial == r.temp.dir / "Old Gig.punk3");

    // OPEN RECENT opens it too, by its .punset path; then a new .punk3 one.
    s.command(u::SetCommand::new_set);
    REQUIRE(r.settle());
    s.open_recent(old);
    REQUIRE(r.settle());
    CHECK(s.name() == "OLD GIG");
    CHECK(r.tempo() == 102.0);
    r.next_choice = r.temp.dir / "New Gig";
    s.command(u::SetCommand::save_as);
    REQUIRE(r.settle());
    CHECK(s.path() == r.temp.dir / "New Gig.punk3");
    CHECK(pun::platform::SetFile::read(r.temp.dir / "New Gig.punk3").state->transport.tempo_bpm == 102.0);
    s.open_recent(old);
    REQUIRE(r.settle());
    CHECK(s.path() == old);
}

TEST_CASE("set session: the unsaved box asks before NEW, OPEN and quitting", "[ui][sets]")
{
    Rig r;
    auto& s = *r.session;
    int quits = 0;
    const auto quit = [&quits] { ++quits; };

    // Clean: quitting goes at once.
    s.request_quit(quit);
    CHECK(quits == 1);
    CHECK_FALSE(s.prompt().asking());

    REQUIRE(r.model.set_tempo(150.0));
    // Esc is CANCEL: nothing happens.
    s.command(u::SetCommand::new_set);
    REQUIRE(s.prompt().asking());
    CHECK(s.prompt().title() == "UNSAVED CHANGES IN UNTITLED");
    CHECK(s.prompt().detail() == "SAVE THEM BEFORE THE NEW SET?");
    CHECK(s.menu_state().asking);
    CHECK(s.prompt().keyPressed(juce::KeyPress('a'))); // every key is eaten
    // but the window's own (issue #374): Alt+Enter and Alt+F4 go on.
    CHECK_FALSE(s.prompt().keyPressed(juce::KeyPress(juce::KeyPress::returnKey, juce::ModifierKeys::altModifier, 0)));
    CHECK_FALSE(s.prompt().keyPressed(juce::KeyPress(juce::KeyPress::F4Key, juce::ModifierKeys::altModifier, 0)));
    CHECK(s.prompt().asking());
    CHECK(s.prompt().keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    CHECK_FALSE(s.prompt().asking());
    REQUIRE(r.settle());
    CHECK(r.opened == 0);
    CHECK(r.tempo() == 150.0);

    // Untitled, Enter is SAVE: SAVE AS... first; cancelled there, the quit stops.
    s.request_quit(quit);
    REQUIRE(s.prompt().asking());
    CHECK(s.prompt().detail() == "SAVE THEM BEFORE QUITTING?");
    r.next_choice.clear();
    CHECK(s.prompt().keyPressed(juce::KeyPress(juce::KeyPress::returnKey)));
    CHECK(r.last_chooser_saves);
    CHECK(quits == 1);
    CHECK_FALSE(s.flow().busy());

    // A failed save stops too: the app keeps running, the dot stays.
    { std::ofstream(r.temp.dir / "blocker") << "x"; }
    r.next_choice = r.temp.dir / "blocker" / "set";
    s.request_quit(quit);
    REQUIRE(s.prompt().asking());
    s.prompt().press(0);
    REQUIRE(r.settle());
    CHECK(r.last().rfind("NOT SAVED: ", 0) == 0);
    CHECK(quits == 1);
    CHECK(s.dirty());
    CHECK_FALSE(s.flow().busy());

    // SAVE that succeeds goes on with the action once written.
    r.next_choice = r.temp.dir / "keep";
    s.request_quit(quit);
    s.prompt().press(0);
    CHECK(quits == 1); // not before the save is written
    REQUIRE(r.frames_until([&] { return quits == 2; }));
    CHECK(s.name() == "KEEP");
    CHECK_FALSE(s.dirty());
    CHECK(fs::is_regular_file(r.temp.dir / "keep.punk3"));

    // DON'T SAVE goes on: OPEN's chooser, then the file opens.
    REQUIRE(r.model.set_tempo(160.0));
    r.next_choice = r.temp.dir / "keep.punk3";
    s.command(u::SetCommand::open);
    REQUIRE(s.prompt().asking());
    CHECK(s.prompt().detail() == "SAVE THEM BEFORE OPENING ANOTHER SET?");
    const int choosers = r.choosers;
    s.prompt().press(1);
    CHECK(r.choosers == choosers + 1);
    REQUIRE(r.settle());
    CHECK(r.tempo() == 150.0);
    CHECK_FALSE(s.dirty());

    // A titled set's SAVE in the box writes to its file, then NEW goes on.
    REQUIRE(r.model.set_tempo(170.0));
    s.command(u::SetCommand::new_set);
    s.prompt().press(0);
    REQUIRE(r.settle());
    REQUIRE(r.settle());
    CHECK(pun::platform::SetFile::read(r.temp.dir / "keep.punk3").state->transport.tempo_bpm == 170.0);
    CHECK(s.name() == "UNTITLED");
    CHECK(r.tempo() == e::SetTransport{}.tempo_bpm);
}

namespace {

// A key pressed on the box, then let go (the box ignores OS repeat until a
// key change says the key is up; synthetic keys are never down).
bool tap_key(pun::app::StagePrompt& p, int code, juce::ModifierKeys mods = {})
{
    const bool eaten = p.keyPressed(juce::KeyPress(code, mods, 0));
    (void)p.keyStateChanged(false);
    return eaten;
}

} // namespace

TEST_CASE("set session: the quit box's keys: Left / Right / Tab move the highlight, Enter presses it",
          "[ui][sets][prompt]")
{
    using K = juce::KeyPress;
    Rig r;
    auto& s = *r.session;
    auto& p = s.prompt();
    int quits = 0;
    const auto quit = [&quits] { ++quits; };
    REQUIRE(r.model.set_tempo(150.0));

    // The highlight starts on SAVE, the Enter button; ENTER under it, ESC
    // under CANCEL.
    s.request_quit(quit);
    REQUIRE(p.asking());
    CHECK(p.highlighted() == 0);
    CHECK(p.key_hint(0) == "ENTER");
    CHECK(p.key_hint(1) == "");
    CHECK(p.key_hint(2) == "ESC");

    // Right moves it; the ENTER hint goes along.
    CHECK(tap_key(p, K::rightKey));
    CHECK(p.highlighted() == 1);
    CHECK(p.key_hint(0) == "");
    CHECK(p.key_hint(1) == "ENTER");
    CHECK(p.key_hint(2) == "ESC");
    // OS key repeat (no key change in between) moves it once per press.
    CHECK(p.keyPressed(K(K::rightKey)));
    CHECK(p.keyPressed(K(K::rightKey)));
    CHECK(p.highlighted() == 2);
    CHECK(p.key_hint(2) == "ENTER / ESC");
    (void)p.keyStateChanged(false);
    // Wrapping at both ends.
    CHECK(tap_key(p, K::rightKey));
    CHECK(p.highlighted() == 0);
    CHECK(tap_key(p, K::leftKey));
    CHECK(p.highlighted() == 2);
    CHECK(tap_key(p, K::leftKey));
    CHECK(p.highlighted() == 1);
    // Tab / Shift+Tab as Right / Left.
    CHECK(tap_key(p, K::tabKey));
    CHECK(p.highlighted() == 2);
    CHECK(tap_key(p, K::tabKey));
    CHECK(p.highlighted() == 0);
    CHECK(tap_key(p, K::tabKey, juce::ModifierKeys::shiftModifier));
    CHECK(p.highlighted() == 2);
    CHECK(tap_key(p, K::tabKey, juce::ModifierKeys::shiftModifier));
    CHECK(p.highlighted() == 1);
    // Other keys are eaten and move nothing.
    CHECK(tap_key(p, 'a'));
    CHECK(tap_key(p, K::upKey));
    CHECK(p.highlighted() == 1);
    CHECK(p.asking());

    // Esc is CANCEL wherever the highlight is.
    CHECK(tap_key(p, K::escapeKey));
    CHECK_FALSE(p.asking());
    CHECK(quits == 0);
    CHECK_FALSE(s.flow().busy());

    // Enter on CANCEL cancels; asked again, the highlight is back on SAVE.
    s.request_quit(quit);
    REQUIRE(p.asking());
    CHECK(p.highlighted() == 0);
    CHECK(tap_key(p, K::leftKey));
    CHECK(tap_key(p, K::returnKey));
    CHECK_FALSE(p.asking());
    CHECK(quits == 0);
    CHECK(r.choosers == 0);
    CHECK_FALSE(s.flow().busy());

    // Enter on SAVE (untitled): SAVE AS... first; cancelled there, the quit stops.
    s.request_quit(quit);
    REQUIRE(p.asking());
    r.next_choice.clear();
    CHECK(tap_key(p, K::returnKey));
    CHECK(r.choosers == 1);
    CHECK(r.last_chooser_saves);
    CHECK(quits == 0);
    CHECK_FALSE(s.flow().busy());

    // Enter on DON'T SAVE: quits.
    s.request_quit(quit);
    REQUIRE(p.asking());
    CHECK(tap_key(p, K::rightKey));
    CHECK(p.key_hint(1) == "ENTER");
    CHECK(tap_key(p, K::returnKey));
    CHECK_FALSE(p.asking());
    CHECK(quits == 1);
    CHECK(r.choosers == 1);

    // A tap still presses what it taps, wherever the highlight is.
    s.request_quit(quit);
    REQUIRE(p.asking());
    CHECK(tap_key(p, K::rightKey));
    p.press(2);
    CHECK_FALSE(p.asking());
    CHECK(quits == 1);
}

TEST_CASE("stage box: any box's keys: the highlight from the default button, wrap, Enter, Esc", "[ui][prompt]")
{
    using K = juce::KeyPress;
    using pun::app::StagePrompt;
    juce::ScopedJuceInitialiser_GUI juce_init;
    juce::Component host;
    host.setBounds(0, 0, 1280, 720);
    StagePrompt p;
    host.addChildComponent(p);
    std::vector<int> chosen;
    const auto ask = [&](std::vector<StagePrompt::Button> buttons, int enter, int escape) {
        p.ask("OVERWRITE GLASSPAD?", "PADS ALREADY HOLDS GLASSPAD", std::move(buttons), enter, escape,
              [&chosen](int i) { chosen.push_back(i); });
    };

    // Two buttons: OVERWRITE (Enter), CANCEL (Esc).
    ask({{"OVERWRITE"}, {"CANCEL"}}, 0, 1);
    REQUIRE(p.asking());
    CHECK(p.highlighted() == 0);
    CHECK(p.key_hint(0) == "ENTER");
    CHECK(p.key_hint(1) == "ESC");
    CHECK(p.key_hint(2) == "");
    CHECK(tap_key(p, K::rightKey));
    CHECK(p.highlighted() == 1);
    CHECK(p.key_hint(0) == "");
    CHECK(p.key_hint(1) == "ENTER / ESC");
    CHECK(tap_key(p, K::rightKey)); // wraps
    CHECK(p.highlighted() == 0);
    CHECK(tap_key(p, K::leftKey)); // wraps
    CHECK(p.highlighted() == 1);
    CHECK(p.keyPressed(K(K::returnKey))); // not let go: see below
    CHECK(chosen == std::vector<int>{1});
    CHECK_FALSE(p.asking());

    // Asked again (the Enter let go meanwhile): back on the default button,
    // and the first Enter counts.
    ask({{"OVERWRITE"}, {"CANCEL"}}, 0, 1);
    CHECK(p.highlighted() == 0);
    CHECK(tap_key(p, K::tabKey));
    CHECK(tap_key(p, K::tabKey, juce::ModifierKeys::shiftModifier));
    CHECK(tap_key(p, K::returnKey));
    CHECK(chosen == std::vector<int>{1, 0});

    // Esc presses the cancel button, not the highlighted one.
    ask({{"OVERWRITE"}, {"CANCEL"}}, 0, 1);
    CHECK(tap_key(p, K::escapeKey));
    CHECK(chosen == std::vector<int>{1, 0, 1});

    // The default button need not be the first; one button never moves.
    ask({{"A"}, {"B"}, {"C"}}, 2, 0);
    CHECK(p.highlighted() == 2);
    CHECK(p.key_hint(0) == "ESC");
    CHECK(p.key_hint(2) == "ENTER");
    CHECK(tap_key(p, K::rightKey));
    CHECK(p.highlighted() == 0);
    CHECK(p.key_hint(0) == "ENTER / ESC");
    p.dismiss();
    ask({{"OK"}}, 0, 0);
    CHECK(tap_key(p, K::rightKey));
    CHECK(tap_key(p, K::leftKey));
    CHECK(p.highlighted() == 0);
    CHECK(p.key_hint(0) == "ENTER / ESC");
    CHECK(tap_key(p, K::returnKey));
    CHECK(chosen == std::vector<int>{1, 0, 1, 0});

    // Keys while hidden do nothing.
    CHECK(tap_key(p, K::returnKey));
    CHECK(chosen == std::vector<int>{1, 0, 1, 0});
}

TEST_CASE("set session: the top bar's keys and the name under the logo", "[ui][sets]")
{
    // Ctrl, as on Windows and Linux, on any machine (shortcut_ui_test has the Mac's Cmd).
    const pun::ui::ScopedKeyPlatform keys(pun::ui::KeyPlatform::other);
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    pun::app::TopBarComponent bar(model);
    std::vector<u::SetCommand> got;
    bar.on_set_command = [&](u::SetCommand c) { got.push_back(c); };
    const auto ctrl = juce::ModifierKeys::ctrlModifier;
    const auto shift = juce::ModifierKeys::shiftModifier;
    CHECK(bar.key_pressed(juce::KeyPress('N', ctrl, 0)));
    bar.key_state_changed(); // no key is really down: each press counts
    CHECK(bar.key_pressed(juce::KeyPress('O', ctrl, 0)));
    bar.key_state_changed();
    CHECK(bar.key_pressed(juce::KeyPress('S', ctrl, 0)));
    bar.key_state_changed();
    CHECK(bar.key_pressed(juce::KeyPress('S', ctrl | shift, 0)));
    CHECK(bar.key_pressed(juce::KeyPress('S', ctrl | shift, 0))); // OS repeat: eaten, once
    CHECK_FALSE(bar.key_pressed(juce::KeyPress('Q', ctrl, 0)));
    CHECK(got == std::vector<u::SetCommand>{u::SetCommand::new_set, u::SetCommand::open, u::SetCommand::save,
                                            u::SetCommand::save_as});

    CHECK(bar.set_name() == "UNTITLED");
    CHECK_FALSE(bar.set_dirty());
    bar.set_set_name("FRIDAY GIG", true);
    CHECK(bar.set_name() == "FRIDAY GIG");
    CHECK(bar.set_dirty());
}

TEST_CASE("set session: OPEN RECENT lists the sets opened and saved, kept in the settings", "[ui][sets]")
{
    Rig r;
    auto& s = *r.session;
    const fs::path recent_file = r.temp.dir / "settings" / "recent-sets.txt";
    CHECK(s.recent().empty());
    CHECK_FALSE(s.recent_menu().clear_enabled);
    CHECK_FALSE(fs::exists(recent_file)); // written when it changes

    // SAVE AS twice, then OPEN the first: newest first, no duplicates.
    REQUIRE(r.model.set_tempo(101.0));
    r.next_choice = r.temp.dir / "one";
    s.command(u::SetCommand::save_as);
    REQUIRE(r.settle());
    REQUIRE(r.model.set_tempo(102.0));
    r.next_choice = r.temp.dir / "two";
    s.command(u::SetCommand::save_as);
    REQUIRE(r.settle());
    r.next_choice = r.temp.dir / "one.punk3";
    s.command(u::SetCommand::open);
    REQUIRE(r.settle());
    REQUIRE(r.last() == "OPENED ONE");
    auto menu = s.recent_menu();
    REQUIRE(menu.items.size() == 2);
    CHECK(menu.items[0].label == "ONE");
    CHECK(menu.items[1].label == "TWO");
    CHECK(menu.clear_enabled);
    CHECK(u::same_set_path(menu.items[0].path, r.temp.dir / "one.punk3"));

    // On disk, in the settings form; a new session reads it back.
    {
        std::ifstream in(recent_file, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(u::parse_recent_sets(text).paths() == s.recent().paths());
    }
    {
        SetSession::Hooks hooks;
        hooks.row = [&r]() -> u::TrackList& { return r.row; };
        juce::Component other;
        SetSession again(r.engine, r.model, other, std::move(hooks), r.temp.dir / "sets", recent_file);
        CHECK(again.recent().paths() == s.recent().paths());
    }

    // A file gone: greyed; chosen anyway, SET NOT FOUND, and it stays.
    fs::remove(r.temp.dir / "two.punk3");
    menu = s.recent_menu();
    REQUIRE(menu.items.size() == 2);
    CHECK_FALSE(menu.items[0].missing);
    CHECK(menu.items[1].missing);
    const int opened = r.opened;
    s.open_recent(menu.items[1].path);
    CHECK(r.last() == "SET NOT FOUND");
    CHECK(r.messages.back().second == u::MessageKind::failure);
    CHECK_FALSE(s.prompt().asking());
    CHECK_FALSE(s.opening());
    CHECK(s.recent().size() == 2);

    // An entry with unsaved changes: the box asks first; DON'T SAVE opens it.
    REQUIRE(r.model.set_tempo(140.0));
    s.open_recent(menu.items[0].path);
    REQUIRE(s.prompt().asking());
    CHECK(s.prompt().detail() == "SAVE THEM BEFORE OPENING ANOTHER SET?");
    s.prompt().press(1);
    REQUIRE(r.settle());
    CHECK(r.opened == opened + 1);
    CHECK(r.tempo() == 101.0);
    CHECK_FALSE(s.dirty());

    // CLEAR LIST: empty, greyed, written.
    s.clear_recent();
    CHECK(s.recent().empty());
    CHECK_FALSE(s.recent_menu().clear_enabled);
    {
        std::ifstream in(recent_file, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        // append, not +: GCC 13 at -O3 warns falsely (-Warray-bounds) on its moves
        CHECK(text == std::string(u::recent_sets_header).append("\n"));
    }

    // A corrupt settings file: an empty list.
    { std::ofstream(recent_file, std::ios::binary) << "\xff\xfe garbage\nC:\\x.punset\n"; }
    {
        SetSession::Hooks hooks;
        hooks.row = [&r]() -> u::TrackList& { return r.row; };
        juce::Component other;
        SetSession again(r.engine, r.model, other, std::move(hooks), r.temp.dir / "sets", recent_file);
        CHECK(again.recent().empty());
    }
}

namespace {

// Issue #222: a 3.0.1 set (no samples) with sends, packed as its zip. Return
// A's DELAY OFF: T1's and T2's sends A are dropped; T1's and T3's sends B
// move into a REVERB each.
void pack_301_set(const fs::path& path)
{
    const std::string json = R"({ "format": 1, "app": "pun.ktu.red.3", "transport": { "tempo_bpm": 111 },
        "channels": [ { "sends": [ { "amount_db": -6 }, { "amount_db": -10, "tap": "pre" } ] },
                      { "sends": [ { "amount_db": 0 } ] },
                      { "sends": [ { "amount_db": "-inf" }, { "amount_db": -3 } ] } ],
        "returns": { "level_db": [ 0, -2 ], "delay": { "on": false }, "reverb": { "on": true, "size": 0.8 } } })";
    juce::ZipFile::Builder zip;
    zip.addEntry(std::make_unique<juce::MemoryInputStream>(json.data(), json.size(), true), 6, "set.json",
                 juce::Time::getCurrentTime());
    juce::FileOutputStream out(to_juce(path));
    REQUIRE(out.openedOk());
    REQUIRE(zip.writeToStream(out, nullptr));
}

} // namespace

TEST_CASE("set session: a 3.0.1 set's sends move into slots, and the message says so", "[ui][sets]")
{
    Rig r;
    auto& s = *r.session;
    const fs::path old = r.temp.dir / "Old Sends.punk3";
    pack_301_set(old);
    s.open_path(old);
    REQUIRE(r.settle());
    CHECK(r.last() ==
          "OPENED OLD SENDS \xc2\xb7 SENDS MOVED INTO SLOTS ON 2 TRACKS \xc2\xb7 2 SENDS INTO AN OFF RETURN DROPPED");
    CHECK(r.messages.back().second == u::MessageKind::info);
    CHECK(r.tempo() == 111.0);
    CHECK(r.engine.track_fx(0).slots[0].type == e::EffectType::reverb);
    CHECK(r.engine.track_fx(0).slots[1].type == e::EffectType::none);
    CHECK(r.engine.track_fx(1).slots[0].type == e::EffectType::none);
    CHECK(r.engine.track_fx(2).slots[0].type == e::EffectType::reverb);
    CHECK_FALSE(s.dirty());

    // Saved, it is in the new format: opened again, nothing moves, no note.
    s.command(u::SetCommand::save);
    REQUIRE(r.settle());
    CHECK(r.last() == "SAVED OLD SENDS");
    s.command(u::SetCommand::new_set);
    REQUIRE(r.settle());
    s.open_path(old);
    REQUIRE(r.settle());
    CHECK(r.last() == "OPENED OLD SENDS");
    CHECK(r.engine.track_fx(0).slots[0].type == e::EffectType::reverb);
    CHECK(r.engine.track_fx(2).slots[0].type == e::EffectType::reverb);
    CHECK(r.engine.track_fx(0).slots[1].type == e::EffectType::none);
}

TEST_CASE("set session: a set from outside the app opens as OPEN... does, after the box", "[ui][sets][launch]")
{
    // Issue #341 (ADR 0371): the command line's set, or one a second start
    // hands over.
    Rig r;
    auto& s = *r.session;
    REQUIRE(r.model.set_tempo(123.0));
    r.next_choice = r.temp.dir / "My Sets" / "Friday Gig";
    fs::create_directories(r.temp.dir / "My Sets");
    s.command(u::SetCommand::save_as);
    REQUIRE(r.settle());
    const fs::path gig = r.temp.dir / "My Sets" / "Friday Gig.punk3";
    REQUIRE(fs::is_regular_file(gig));
    s.command(u::SetCommand::new_set);
    REQUIRE(r.settle());
    const int choosers = r.choosers;

    // Clean: it opens at once, no chooser.
    CHECK(s.open_from_outside(gig));
    REQUIRE(r.settle());
    CHECK(r.last() == "OPENED FRIDAY GIG");
    CHECK(s.path() == gig);
    CHECK(r.tempo() == 123.0);
    CHECK(r.choosers == choosers);
    CHECK(s.recent().paths().front() == gig); // on top of OPEN RECENT

    // Unsaved changes: the box asks first; CANCEL keeps the set.
    REQUIRE(r.model.set_tempo(99.0));
    CHECK(s.open_from_outside(gig));
    REQUIRE(s.prompt().asking());
    CHECK(s.prompt().detail() == "SAVE THEM BEFORE OPENING ANOTHER SET?");
    // While the box asks, another one is turned away.
    CHECK_FALSE(s.open_from_outside(gig));
    CHECK(r.last() == "CAN'T OPEN: BUSY");
    CHECK(r.messages.back().second == u::MessageKind::failure);
    s.prompt().press(2); // CANCEL
    REQUIRE(r.settle());
    CHECK(r.tempo() == 99.0);
    CHECK(s.dirty());
    // DON'T SAVE: it opens.
    CHECK(s.open_from_outside(gig));
    s.prompt().press(1);
    REQUIRE(r.settle());
    CHECK(r.last() == "OPENED FRIDAY GIG");
    CHECK(r.tempo() == 123.0);
    CHECK_FALSE(s.dirty());

    // Not there: said in red, no box, the set as it was.
    REQUIRE(r.model.set_tempo(101.0));
    CHECK_FALSE(s.open_from_outside(r.temp.dir / "gone.punk3"));
    CHECK_FALSE(s.prompt().asking());
    CHECK(r.last() == "CAN'T OPEN: SET NOT FOUND");
    CHECK(r.messages.back().second == u::MessageKind::failure);
    CHECK(r.tempo() == 101.0);
    // Not a set: the usual CAN'T OPEN after the box.
    { std::ofstream(r.temp.dir / "notes.punk3") << "not a zip"; }
    CHECK(s.open_from_outside(r.temp.dir / "notes.punk3"));
    s.prompt().press(1);
    REQUIRE(r.settle());
    CHECK(r.last() == "CAN'T OPEN: NOT A ZIP");
    CHECK(s.path() == gig);
}

TEST_CASE("set session: a set dropped on the frame opens it, the rest of the drop ignored and said", "[ui][sets][drop]")
{
    // Issue #342 (ADR 0371): the frame's filesDropped routes the drop
    // (ui::route_drop) and opens the set through open_from_outside, with the
    // ignored files said after OPENED <NAME>.
    Rig r;
    auto& s = *r.session;
    REQUIRE(r.model.set_tempo(124.0));
    r.next_choice = r.temp.dir / "Friday Gig";
    s.command(u::SetCommand::save_as);
    REQUIRE(r.settle());
    const fs::path gig = r.temp.dir / "Friday Gig.punk3";
    REQUIRE(fs::is_regular_file(gig));
    s.command(u::SetCommand::new_set);
    REQUIRE(r.settle());

    const auto drop = [&s](const std::vector<fs::path>& files) {
        const auto route = u::route_drop(files);
        REQUIRE(route.opens_set());
        return s.open_from_outside(route.set, u::drop_ignored_note(route.ignored));
    };

    // The set alone: it opens.
    CHECK(drop({gig}));
    REQUIRE(r.settle());
    CHECK(r.last() == "OPENED FRIDAY GIG");
    CHECK(s.path() == gig);
    CHECK(r.tempo() == 124.0);

    // With sounds: the set only, and the red line says the rest was ignored.
    s.command(u::SetCommand::new_set);
    REQUIRE(r.settle());
    CHECK(drop({r.temp.dir / "kick.wav", gig, r.temp.dir / "snare.wav"}));
    REQUIRE(r.settle());
    CHECK(r.last() == "OPENED FRIDAY GIG \xc2\xb7 2 OTHER FILES IGNORED");
    CHECK(s.path() == gig);

    // Unsaved changes: the box first; the note survives it.
    REQUIRE(r.model.set_tempo(90.0));
    CHECK(drop({gig, r.temp.dir / "other.punk3"}));
    REQUIRE(s.prompt().asking());
    s.prompt().press(2); // CANCEL: nothing opens
    REQUIRE(r.settle());
    CHECK(r.tempo() == 90.0);
    CHECK(drop({gig, r.temp.dir / "other.punk3"}));
    s.prompt().press(1); // DON'T SAVE
    REQUIRE(r.settle());
    CHECK(r.last() == "OPENED FRIDAY GIG \xc2\xb7 1 OTHER FILE IGNORED");
    CHECK(r.tempo() == 124.0);

    // OPEN RECENT afterwards carries no note.
    s.open_recent(gig);
    REQUIRE(r.settle());
    CHECK(r.last() == "OPENED FRIDAY GIG");
}
