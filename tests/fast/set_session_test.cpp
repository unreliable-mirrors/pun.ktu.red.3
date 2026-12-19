// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SETS in the app (issue #140, ADR 0166): the plain logic. The name under
// the logo and the .punk3 extension (and the older .punset, ADR 0189); the
// set menu's entries and their enabled state; the shortcuts; the unsaved dot (a mark of the engine's
// revision and the TRACKS row's serial); one save at a time; the unsaved
// box's flow; and the TRACKS row in a set.

#include <pun/engine/set_state.hpp>
#include <pun/ui/set_session.hpp>
#include <pun/ui/shortcut.hpp>
#include <pun/ui/tracks_row.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace u = pun::ui;
namespace e = pun::engine;
using Flow = u::UnsavedFlow;
using Step = u::UnsavedFlow::Step;

TEST_CASE("sets: the name under the logo is the file's, in capitals, or UNTITLED", "[sets]")
{
    CHECK(u::set_display_name({}) == "UNTITLED");
    CHECK(u::set_display_name(fs::path("C:/sets/Friday Gig.punk3")) == "FRIDAY GIG");
    CHECK(u::set_display_name(fs::path("C:/sets/friday.PUNK3")) == "FRIDAY");
    CHECK(u::set_display_name(fs::path("C:/sets/v2.final.punk3")) == "V2.FINAL");
    CHECK(u::set_display_name(fs::path("C:/sets/no extension")) == "NO EXTENSION");
    CHECK(u::set_display_name(fs::path("C:/sets/.punk3")) == "UNTITLED");
    // An older set (before ADR 0189): either extension is dropped.
    CHECK(u::set_display_name(fs::path("C:/sets/Friday Gig.punset")) == "FRIDAY GIG");
    CHECK(u::set_display_name(fs::path("C:/sets/friday.PUNSET")) == "FRIDAY");
    CHECK(u::set_display_name(fs::path("C:/sets/.punset")) == "UNTITLED");
    CHECK(u::set_display_name(fs::path("C:/sets/old.punset.punk3")) == "OLD.PUNSET");
}

TEST_CASE("sets: .punk3 is added when missing, either extension kept when there in any case", "[sets]")
{
    CHECK(u::set_extension == ".punk3");
    CHECK(u::with_set_extension(fs::path("C:/sets/gig")) == fs::path("C:/sets/gig.punk3"));
    CHECK(u::with_set_extension(fs::path("C:/sets/gig.punk3")) == fs::path("C:/sets/gig.punk3"));
    CHECK(u::with_set_extension(fs::path("C:/sets/gig.PunK3")) == fs::path("C:/sets/gig.PunK3"));
    CHECK(u::with_set_extension(fs::path("C:/sets/gig.punset")) == fs::path("C:/sets/gig.punset"));
    CHECK(u::with_set_extension(fs::path("C:/sets/gig.PunSet")) == fs::path("C:/sets/gig.PunSet"));
    CHECK(u::with_set_extension(fs::path("C:/sets/gig.wav")) == fs::path("C:/sets/gig.wav.punk3"));
    CHECK(u::with_set_extension(fs::path("C:/sets/v1.2")) == fs::path("C:/sets/v1.2.punk3"));
    // SAVE AS... on an older set offers .punk3.
    CHECK(u::with_new_set_extension(fs::path("C:/sets/gig.punset")) == fs::path("C:/sets/gig.punk3"));
    CHECK(u::with_new_set_extension(fs::path("C:/sets/gig.PUNSET")) == fs::path("C:/sets/gig.punk3"));
    CHECK(u::with_new_set_extension(fs::path("C:/sets/.punset")) == fs::path("C:/sets/.punk3"));
    CHECK(u::with_new_set_extension(fs::path("C:/sets/gig.punk3")) == fs::path("C:/sets/gig.punk3"));
    CHECK(u::with_new_set_extension(fs::path("C:/sets/gig")) == fs::path("C:/sets/gig"));
    CHECK(u::with_new_set_extension({}).empty());
    CHECK(u::open_set_filter == "*.punk3;*.punset");
    CHECK(u::with_set_extension({}).empty());
    CHECK(u::default_set_folder(fs::path("C:/Users/me/Documents")) ==
          fs::path("C:/Users/me/Documents") / "pun.ktu.red.3" / "sets");
}

TEST_CASE("sets: a drop holding a set opens the first set only; without one the files go as before", "[sets][drop]")
{
    // Issue #342 (ADR 0371).
    CHECK(u::is_set_file(fs::path("C:/sets/gig.punk3")));
    CHECK(u::is_set_file(fs::path("C:/sets/gig.PUNK3")));
    CHECK(u::is_set_file(fs::path("C:/sets/old.punset")));
    CHECK(u::is_set_file(fs::path("C:/sets/old.PunSet")));
    CHECK(u::is_set_file(fs::path("C:/my sets/v1.2 final.punk3")));
    CHECK_FALSE(u::is_set_file(fs::path("C:/sets/.punk3")));
    CHECK_FALSE(u::is_set_file(fs::path("C:/packs/basic.punk3pack"))); // an instruments pack
    CHECK_FALSE(u::is_set_file(fs::path("C:/sets/gig.punk3.wav")));
    CHECK_FALSE(u::is_set_file(fs::path("C:/sounds/kick.wav")));
    CHECK_FALSE(u::is_set_file(fs::path("C:/sets/punk3")));
    CHECK_FALSE(u::is_set_file({}));

    // Sounds, a pack, an instrument, a GIF: no set, the frame's own routing.
    for (const auto& files : std::vector<std::vector<fs::path>>{
             {},
             {"C:/sounds/kick.wav"},
             {"C:/sounds/kick.wav", "C:/sounds/snare.flac"},
             {"C:/packs/basic.punk3pack"},
             {"C:/inst/piano.sfz"},
             {"C:/gifs/loop.gif"},
         }) {
        const auto r = u::route_drop(files);
        CHECK_FALSE(r.opens_set());
        CHECK(r.ignored == 0);
    }

    // A set alone.
    auto r = u::route_drop({"C:/sets/gig.punk3"});
    CHECK(r.opens_set());
    CHECK(r.set == fs::path("C:/sets/gig.punk3"));
    CHECK(r.ignored == 0);
    CHECK(u::drop_ignored_note(r.ignored).empty());

    // A set among sounds: the set only, wherever it is in the drop.
    r = u::route_drop({"C:/sounds/kick.wav", "C:/sets/OLD.PUNSET", "C:/sounds/snare.wav"});
    CHECK(r.set == fs::path("C:/sets/OLD.PUNSET"));
    CHECK(r.ignored == 2);
    CHECK(u::drop_ignored_note(r.ignored) == "2 OTHER FILES IGNORED");

    // Several sets: the first; the other set is ignored too.
    r = u::route_drop({"C:/sets/a.punk3", "C:/sets/b.punk3"});
    CHECK(r.set == fs::path("C:/sets/a.punk3"));
    CHECK(r.ignored == 1);
    CHECK(u::drop_ignored_note(1) == "1 OTHER FILE IGNORED");

    CHECK(u::drop_set_text == "DROP TO OPEN THE SET");
}

TEST_CASE("sets: Ctrl+N, Ctrl+O, Ctrl+S and Ctrl+Shift+S", "[sets]")
{
    using u::SetCommand;
    CHECK(u::set_shortcut('N', true, false, false) == SetCommand::new_set);
    CHECK(u::set_shortcut('n', true, false, false) == SetCommand::new_set);
    CHECK(u::set_shortcut('O', true, false, false) == SetCommand::open);
    CHECK(u::set_shortcut('S', true, false, false) == SetCommand::save);
    CHECK(u::set_shortcut('S', true, true, false) == SetCommand::save_as);
    CHECK(u::set_shortcut('s', true, true, false) == SetCommand::save_as);
    CHECK_FALSE(u::set_shortcut('S', false, false, false)); // plain S plays
    CHECK_FALSE(u::set_shortcut('S', true, false, true));   // Alt: not ours
    CHECK_FALSE(u::set_shortcut('N', true, true, false));
    CHECK(u::set_shortcut('O', true, true, false) == SetCommand::from_set); // issue #450: FROM SET...
    CHECK(u::set_shortcut('o', true, true, false) == SetCommand::from_set);
    CHECK_FALSE(u::set_shortcut('L', true, false, false));  // MIDI learn
    CHECK_FALSE(u::set_shortcut('Z', true, false, false));  // the clip's undo
}

TEST_CASE("sets: the menu's entries, their shortcuts, and when they are greyed", "[sets]")
{
    // Ctrl, as on Windows and Linux, on any machine (shortcut_ui_test has the Mac's Cmd).
    const pun::ui::ScopedKeyPlatform keys(pun::ui::KeyPlatform::other);
    const auto idle = u::set_menu_entries({});
    REQUIRE(idle.size() == 5);
    CHECK(idle[0].command == u::SetCommand::new_set);
    CHECK(idle[0].label == "NEW");
    CHECK(idle[0].shortcut == "CTRL+N");
    CHECK(idle[1].command == u::SetCommand::open);
    CHECK(idle[1].label == "OPEN...");
    CHECK(idle[1].shortcut == "CTRL+O");
    CHECK(idle[2].command == u::SetCommand::save);
    CHECK(idle[2].label == "SAVE");
    CHECK(idle[2].shortcut == "CTRL+S");
    CHECK(idle[3].command == u::SetCommand::save_as);
    CHECK(idle[3].label == "SAVE AS...");
    CHECK(idle[3].shortcut == "CTRL+SHIFT+S");
    CHECK(idle[4].command == u::SetCommand::from_set); // issue #450: shown after OPEN RECENT
    CHECK(idle[4].label == "FROM SET...");
    CHECK(idle[4].shortcut == "CTRL+SHIFT+O");
    for (const auto& e : idle) {
        CHECK(e.enabled); // SAVE and OPEN are no longer greyed (0104)
    }
    for (const auto& state : {u::SetMenuState{true, false}, u::SetMenuState{false, true}}) {
        for (const auto& e : u::set_menu_entries(state)) {
            CHECK_FALSE(e.enabled);
        }
    }
}

TEST_CASE("sets: the dot shows while the mark differs from the clean one", "[sets]")
{
    u::SetDirty d;
    d.mark_clean({10, 3});
    CHECK_FALSE(d.dirty({10, 3}));
    CHECK(d.dirty({11, 3})); // the engine's set changed
    CHECK(d.dirty({10, 4})); // the TRACKS row changed

    // A save captured at {12, 3}; a change while it wrote moved the engine on
    // to 13: once written the set is clean at 12, so the dot stays.
    const u::SetMark captured{12, 3};
    d.mark_clean(captured);
    CHECK(d.dirty({13, 3}));
    CHECK_FALSE(d.dirty({12, 3}));

    // A recovered set (#142) has the dot until it is saved.
    d.force_dirty();
    CHECK(d.dirty({12, 3}));
    d.mark_clean({12, 3});
    CHECK_FALSE(d.dirty({12, 3}));
}

TEST_CASE("sets: one save at a time; the saves asked for meanwhile fold into one more", "[sets]")
{
    u::SaveQueue q;
    CHECK_FALSE(q.writing());
    const auto first = q.request({"a.punset", false});
    REQUIRE(first);
    CHECK(first->path == "a.punset");
    CHECK(q.writing());
    CHECK_FALSE(q.request({"a.punset", false}));      // waits
    CHECK_FALSE(q.request({"a.punset", true}));       // the box's SAVE: folds in, continues
    CHECK_FALSE(q.request({"b.punset", false}));      // SAVE AS meanwhile: the newest path wins
    REQUIRE(q.waiting());
    CHECK(*q.waiting() == u::SaveRequest{"b.punset", true});
    const auto next = q.finished();
    REQUIRE(next);
    CHECK(*next == u::SaveRequest{"b.punset", true});
    CHECK(q.writing());
    CHECK_FALSE(q.waiting());
    CHECK_FALSE(q.finished());
    CHECK_FALSE(q.writing());
    CHECK(q.request({"c.punset", false})); // idle again: starts at once
}

TEST_CASE("sets: the unsaved box asks only with the dot, and goes on, saves first or stops", "[sets]")
{
    using A = u::SetAction;
    SECTION("clean: the action goes on at once")
    {
        Flow f;
        CHECK(f.request(A::new_set, false) == Flow::Result{Step::proceed, A::new_set});
        CHECK_FALSE(f.busy());
        CHECK(f.request(A::quit, false) == Flow::Result{Step::proceed, A::quit});
    }
    SECTION("DON'T SAVE goes on, CANCEL drops it")
    {
        Flow f;
        CHECK(f.request(A::open, true) == Flow::Result{Step::ask, A::open});
        CHECK(f.asking());
        CHECK(f.action() == A::open);
        CHECK(f.request(A::quit, true).step == Step::none); // ignored while it asks
        CHECK(f.action() == A::open);
        CHECK(f.choose(u::UnsavedChoice::dont_save) == Flow::Result{Step::proceed, A::open});
        CHECK_FALSE(f.busy());
        CHECK(f.request(A::quit, true).step == Step::ask);
        CHECK(f.choose(u::UnsavedChoice::cancel) == Flow::Result{Step::none, A::quit});
        CHECK_FALSE(f.busy());
        CHECK(f.saved(true).step == Step::none); // nothing waits
    }
    SECTION("SAVE saves, then goes on once it succeeded")
    {
        Flow f;
        CHECK(f.request(A::quit, true).step == Step::ask);
        CHECK(f.choose(u::UnsavedChoice::save) == Flow::Result{Step::save, A::quit});
        CHECK(f.saving());
        CHECK(f.request(A::new_set, true).step == Step::none); // busy
        CHECK(f.choose(u::UnsavedChoice::dont_save).step == Step::none); // not asking any more
        CHECK(f.saved(true) == Flow::Result{Step::proceed, A::quit});
        CHECK_FALSE(f.busy());
    }
    SECTION("a failed save (or SAVE AS cancelled) stops: the set stays")
    {
        Flow f;
        CHECK(f.request(A::new_set, true).step == Step::ask);
        CHECK(f.choose(u::UnsavedChoice::save).step == Step::save);
        CHECK(f.saved(false) == Flow::Result{Step::none, A::new_set});
        CHECK_FALSE(f.busy());
    }
    CHECK(u::unsaved_title("FRIDAY GIG") == "UNSAVED CHANGES IN FRIDAY GIG");
    CHECK(u::unsaved_detail(A::quit) == "SAVE THEM BEFORE QUITTING?");
    CHECK(u::unsaved_detail(A::open) == u::unsaved_detail(A::open_recent));
}

TEST_CASE("sets: the TRACKS row goes into a set and comes back with its order, names and colours", "[sets]")
{
    u::TrackList list(u::max_tracks, 3);
    list.rename(1, "KICK");
    list.set_colour(2, 6);
    REQUIRE(list.move(2, -1)); // 0, 2, 1
    const auto row = u::row_of(list);
    CHECK(row.present);
    REQUIRE(row.tracks.size() == 3);
    CHECK(row.tracks[0] == e::SetRowTrack{0, "", list.colour(0)});
    CHECK(row.tracks[1] == e::SetRowTrack{2, "", 6});
    CHECK(row.tracks[2] == e::SetRowTrack{1, "KICK", list.colour(1)});

    e::SetState s;
    s.row = row;
    const auto back = u::row_list(s);
    CHECK(u::row_of(back) == row);
    CHECK(back.name(2) == "KICK");
    CHECK(back.name(0) == "TRACK 01");

    // Past the engine's tracks, repeated, a colour past the palette, a long name.
    s.row.tracks = {{20, "GONE", 0}, {4, "A NAME LONGER THAN SIXTEEN", 11}, {4, "AGAIN", 0}};
    const auto odd = u::row_list(s);
    REQUIRE(odd.count() == 1);
    CHECK(odd.engine_track(0) == 4);
    CHECK(odd.custom_name(4) == "A NAME LONGER TH");
    CHECK(odd.colour(4) == 11 % u::tracks::colours);

    // An empty row still has track 1.
    s.row.tracks.clear();
    const auto empty = u::row_list(s);
    REQUIRE(empty.count() == 1);
    CHECK(empty.engine_track(0) == 0);
}

TEST_CASE("sets: a set without a row gets the tracks up to the last that holds anything", "[sets]")
{
    e::SetState s; // NEW: an empty set
    CHECK(u::row_list(s).count() == 1);

    s.channels.resize(3);
    s.channels[2].mute = true; // track 3 has a channel setting
    CHECK(u::row_list(s).count() == 3);

    e::SetScene scene;
    scene.id = 1;
    scene.contents.slots.assign(6, e::no_clip);
    scene.contents.slots[5] = 7; // track 6 has a scene slot
    s.scenes.push_back(scene);
    const auto list = u::row_list(s);
    REQUIRE(list.count() == 6);
    for (std::size_t p = 0; p < 6; ++p) {
        CHECK(list.engine_track(p) == p);
        CHECK(list.name(p) == "TRACK " + u::track_number(p));
    }
    CHECK(u::row_list(s, 4).count() == 4); // no more than the engine has
}

TEST_CASE("sets: a new row moves the serial on, so the dot and the repaints see it", "[sets]")
{
    u::TrackList list(u::max_tracks, 1);
    list.rename(0, "A");
    const auto before = list.serial();
    list.replace(u::TrackList(u::max_tracks, 1));
    CHECK(list.serial() != before);
    CHECK(list.custom_name(0).empty());
}
