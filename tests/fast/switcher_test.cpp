// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The bottom row's F1-F4 switcher (issue #76, ADR 0048): tap latches, hold
// peeks, a situation change returns it to CONTEXT; CONTEXT's name follows
// the situation.

#include <pun/ui/switcher.hpp>

#include <catch2/catch_test_macros.hpp>

using pun::ui::Situation;
using pun::ui::Switcher;
using pun::ui::Tab;
using pun::ui::View;

TEST_CASE("switcher: starts on CONTEXT")
{
    const Switcher s;
    REQUIRE(s.shown() == Tab::context);
    REQUIRE(s.latched() == Tab::context);
    REQUIRE_FALSE(s.held());
}

TEST_CASE("switcher: a tap latches its tab")
{
    Switcher s;
    s.press(Tab::master, 1000.0);
    REQUIRE(s.shown() == Tab::master); // shows at once, before the release
    REQUIRE_FALSE(s.peeking(1100.0));
    s.release(Tab::master, 1100.0);
    REQUIRE(s.shown() == Tab::master);
    REQUIRE(s.latched() == Tab::master);
    // Another tap moves the latch.
    s.press(Tab::track_fx, 2000.0);
    s.release(Tab::track_fx, 2050.0);
    REQUIRE(s.latched() == Tab::track_fx);
}

TEST_CASE("switcher: a hold peeks and goes back to the latched tab on release")
{
    Switcher s;
    s.press(Tab::master, 0.0);
    s.release(Tab::master, 50.0); // MASTER latched
    s.press(Tab::track_fx, 1000.0);
    REQUIRE(s.shown() == Tab::track_fx);
    REQUIRE_FALSE(s.peeking(1000.0 + Switcher::hold_ms - 1.0));
    REQUIRE(s.peeking(1000.0 + Switcher::hold_ms));
    s.release(Tab::track_fx, 1000.0 + Switcher::hold_ms);
    REQUIRE(s.shown() == Tab::master);
    REQUIRE(s.latched() == Tab::master);
}

TEST_CASE("switcher: OS key repeat does not restart a hold")
{
    Switcher s;
    s.press(Tab::modulators, 0.0);
    for (double t = 30.0; t < 600.0; t += 30.0) {
        s.press(Tab::modulators, t); // repeats
    }
    s.release(Tab::modulators, 600.0);
    REQUIRE(s.latched() == Tab::context); // it was a hold: a peek
}

TEST_CASE("switcher: a second key during a hold takes over; the first key's release is ignored")
{
    Switcher s;
    s.press(Tab::master, 0.0);
    s.press(Tab::track_fx, 500.0);
    REQUIRE(s.shown() == Tab::track_fx);
    s.release(Tab::master, 520.0); // ignored
    REQUIRE(s.shown() == Tab::track_fx);
    s.release(Tab::track_fx, 550.0); // a tap of TRACK FX
    REQUIRE(s.latched() == Tab::track_fx);
}

TEST_CASE("switcher: a situation change returns to CONTEXT by itself")
{
    Switcher s;
    s.press(Tab::master, 0.0);
    s.release(Tab::master, 10.0);
    s.situation_changed();
    REQUIRE(s.shown() == Tab::context);

    // During a peek: the peek goes on until its release, then CONTEXT.
    s.press(Tab::track_fx, 100.0);
    s.release(Tab::track_fx, 110.0); // TRACK FX latched
    s.press(Tab::master, 1000.0);
    s.situation_changed();
    REQUIRE(s.shown() == Tab::master);
    s.release(Tab::master, 2000.0);
    REQUIRE(s.shown() == Tab::context);
}

TEST_CASE("switcher: CONTEXT is named by the situation")
{
    Situation s;
    REQUIRE(context_name(s) == "RECENT SOUNDS");
    s.has_sound = true;
    REQUIRE(context_name(s) == "CLIP BAR");
    s.view = View::scenes;
    REQUIRE(context_name(s) == "SONG CHAIN");
    REQUIRE(tab_name(Tab::context, s) == "SONG CHAIN");
    REQUIRE(tab_name(Tab::track_fx, s) == "TRACK FX");
    REQUIRE(tab_name(Tab::modulators, s) == "MODULATORS");
    REQUIRE(tab_name(Tab::master, s) == "MASTER");
}

TEST_CASE("switcher: the press remembers what holds it (issue #154)")
{
    Switcher s;
    s.press(Tab::master, 0.0); // an F key by default
    REQUIRE(s.held_by() == pun::ui::Source::key);
    s.release(Tab::master, 10.0);
    s.press(Tab::track_fx, 100.0, pun::ui::Source::mouse);
    REQUIRE(s.held_by() == pun::ui::Source::mouse);
    // The same tab pressed another way meanwhile (F2 during the click) is a repeat.
    s.press(Tab::track_fx, 150.0, pun::ui::Source::key);
    REQUIRE(s.held_by() == pun::ui::Source::mouse);
    s.release(Tab::track_fx, 200.0);
    REQUIRE(s.latched() == Tab::track_fx);
    s.press(Tab::modulators, 300.0, pun::ui::Source::midi);
    REQUIRE(s.held_by() == pun::ui::Source::midi);
}

TEST_CASE("switcher: the tabs' learn actions (issue #154)")
{
    for (std::size_t i = 0; i < pun::ui::tab_count; ++i) {
        const auto tab = static_cast<Tab>(i);
        REQUIRE(pun::ui::parse_tab_action(pun::ui::tab_action_name(tab)) == tab);
    }
    REQUIRE(pun::ui::tab_action_name(Tab::context) == "tab_context");
    REQUIRE(pun::ui::tab_action_name(Tab::track_fx) == "tab_track_fx");
    REQUIRE(pun::ui::tab_action_name(Tab::modulators) == "tab_modulators");
    REQUIRE(pun::ui::tab_action_name(Tab::master) == "tab_master");
    REQUIRE_FALSE(pun::ui::parse_tab_action("tab_"));
    REQUIRE_FALSE(pun::ui::parse_tab_action("play"));
}

TEST_CASE("switcher: a sound loading, REC, a view switch and a track switch are situation changes")
{
    const Situation base;
    Situation sound = base;
    sound.has_sound = true;
    Situation rec = base;
    rec.recording = true;
    Situation view = base;
    view.view = View::scenes;
    Situation track = base;
    track.track = 3;
    for (const auto& changed : {sound, rec, view, track}) {
        REQUIRE(changed != base);
    }
}
