// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The bottom row's switcher tiles (issue #154, ADR 0048) through a real
// window's peer: a click latches a tab, a hold peeks and returns on release,
// at 220 and folded at 64 (the tiles hit-tested at 400 and in SCENES too);
// in MIDI learn a tap picks the tab's learn action and changes nothing;
// nothing takes the keyboard focus. The tiles drive a ui::Switcher as the
// frame wires them (FrameComponent::tab_press).

#include "SwitcherTiles.h"

#include "support/desktop_window.hpp"

#include <pun/ui/frame_layout.hpp>
#include <pun/ui/switcher.hpp>
#include <pun/ui/top_bar.hpp>

#include <catch2/catch_test_macros.hpp>

using pun::app::SwitcherTiles;
using pun::ui::BottomHeight;
using pun::ui::Switcher;
using pun::ui::Tab;

namespace {

pun::ui::FrameLayout layout_at(BottomHeight bottom, pun::ui::View view = pun::ui::View::instrument)
{
    pun::ui::FrameOptions o;
    o.width = 1280;
    o.height = 1080;
    o.bottom = bottom;
    o.view = view;
    return pun::ui::layout_frame(o);
}

// The look the frame gives the tiles (FrameComponent::update_blocks).
SwitcherTiles::Look look_of(const pun::ui::FrameLayout& layout, const Switcher& s)
{
    SwitcherTiles::Look look;
    for (std::size_t i = 0; i < pun::ui::tab_count; ++i) {
        const auto& r = layout.tabs[i];
        look.names[i] = juce::String(std::string(pun::ui::tab_name(static_cast<Tab>(i), {})));
        look.tiles[i] = juce::Rectangle<int>(r.x - layout.switcher.x, r.y - layout.switcher.y, r.w, r.h);
    }
    look.shown = s.shown();
    look.latched = s.latched();
    look.peeking = s.held().has_value();
    look.folded = layout.tabs[1].y == layout.tabs[0].y;
    return look;
}

juce::Point<int> centre(const pun::ui::FrameLayout& layout, Tab tab)
{
    const auto& r = layout.tabs[static_cast<std::size_t>(tab)];
    return {r.x - layout.switcher.x + r.w / 2, r.y - layout.switcher.y + r.h / 2};
}

} // namespace

TEST_CASE("switcher tiles ui: a click latches a tab, a hold peeks, at 220 and 64; learn picks; no focus",
          "[ui][switcher][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;

    Switcher switcher;
    double now = 0.0;
    SwitcherTiles tiles;
    int presses = 0;
    tiles.on_press = [&](Tab t) {
        ++presses;
        switcher.press(t, now, pun::ui::Source::mouse);
    };
    tiles.on_release = [&](Tab t) { switcher.release(t, now); };

    auto layout = layout_at(BottomHeight::normal);
    REQUIRE(layout.switcher.h <= 220);
    juce::Component window;
    window.setSize(layout.switcher.w, layout.switcher.h);
    tiles.setBounds(0, 0, layout.switcher.w, layout.switcher.h);
    window.addAndMakeVisible(tiles);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    CHECK_FALSE(tiles.getWantsKeyboardFocus());

    const auto frame = [&] { tiles.set(look_of(layout, switcher)); };
    frame();

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, bool down) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(),
                              down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    // A tap: press and release 50 ms apart.
    const auto tap = [&](Tab tab) {
        const auto p = window.getLocalPoint(&tiles, centre(layout, tab));
        mouse(p, true);
        frame();
        now += 50.0;
        mouse(p, false);
        frame();
        now += 100.0;
    };

    // At 220: a click on TRACK FX latches it; the tile shows it filled.
    tap(Tab::track_fx);
    CHECK(switcher.latched() == Tab::track_fx);
    CHECK(switcher.shown() == Tab::track_fx);
    CHECK_FALSE(switcher.held());
    CHECK(tiles.look().shown == Tab::track_fx);
    CHECK_FALSE(tiles.look().peeking);

    // A hold on MASTER peeks: shown while held, TRACK FX again on release.
    {
        const auto p = window.getLocalPoint(&tiles, centre(layout, Tab::master));
        mouse(p, true);
        frame();
        CHECK(switcher.shown() == Tab::master);
        CHECK(tiles.look().peeking);
        now += Switcher::hold_ms + 100.0;
        frame();
        CHECK(switcher.peeking(now));
        CHECK(switcher.held_by() == pun::ui::Source::mouse);
        mouse(p, false);
        frame();
        CHECK(switcher.shown() == Tab::track_fx);
        CHECK(switcher.latched() == Tab::track_fx);
        CHECK(tiles.look().shown == Tab::track_fx);
        CHECK_FALSE(tiles.look().peeking);
    }

    // MIDI learn: a tap picks the tab's action and doesn't switch.
    pun::ui::LearnSession learn;
    tiles.set_learn(&learn);
    learn.start();
    frame();
    CHECK(tiles.look().learn);
    const int before = presses;
    tap(Tab::modulators);
    CHECK(presses == before);
    CHECK(learn.target() == pun::ui::tab_action_name(Tab::modulators));
    CHECK(tiles.look().learn_target == static_cast<int>(Tab::modulators));
    CHECK(switcher.latched() == Tab::track_fx);
    CHECK_FALSE(switcher.held());
    learn.stop();
    frame();
    CHECK_FALSE(tiles.look().learn);

    // Folded at 64: the tiles show just F1-F4, side by side; a tap on F4
    // latches MASTER, a hold on F1 peeks CONTEXT.
    layout = layout_at(BottomHeight::folded);
    REQUIRE(layout.switcher.h <= 64);
    window.setSize(layout.switcher.w, layout.switcher.h);
    tiles.setBounds(0, 0, layout.switcher.w, layout.switcher.h);
    frame();
    CHECK(tiles.look().folded);
    tap(Tab::master);
    CHECK(switcher.latched() == Tab::master);
    {
        const auto p = window.getLocalPoint(&tiles, centre(layout, Tab::context));
        mouse(p, true);
        frame();
        now += Switcher::hold_ms + 50.0;
        CHECK(switcher.shown() == Tab::context);
        CHECK(switcher.peeking(now));
        mouse(p, false);
        frame();
        CHECK(switcher.shown() == Tab::master);
    }

    CHECK_FALSE(tiles.hasKeyboardFocus(true));
    CHECK_FALSE(window.hasKeyboardFocus(true));
    window.removeFromDesktop();

    // At 400 and in SCENES the tiles hit-test against their own rectangles.
    for (const auto view : {pun::ui::View::instrument, pun::ui::View::scenes}) {
        for (const auto bottom : {BottomHeight::folded, BottomHeight::normal, BottomHeight::grown}) {
            const auto l = layout_at(bottom, view);
            tiles.set(look_of(l, switcher));
            for (std::size_t i = 0; i < pun::ui::tab_count; ++i) {
                CHECK(tiles.tab_at(centre(l, static_cast<Tab>(i))) == static_cast<Tab>(i));
            }
        }
    }
}
