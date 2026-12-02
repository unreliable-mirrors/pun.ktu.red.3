// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The [desktop] tests' window helper (issue #155): a test window opened over
// another window still gets its mouse events, and one under another
// always-on-top window moves to a free place on the work area. The covering
// windows are the test's own.

#include "support/desktop_window.hpp"

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

namespace {

struct Cover final : juce::Component {
    void paint(juce::Graphics& g) override { g.fillAll(juce::Colours::darkslateblue); }
};

struct Target final : juce::Component {
    int downs = 0;
    void paint(juce::Graphics& g) override { g.fillAll(juce::Colours::black); }
    void mouseDown(const juce::MouseEvent&) override { ++downs; }
};

// A tap at `at` (window-local) through the peer, as the [desktop] tests send it.
void tap(juce::Component& window, juce::Point<int> at)
{
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    const auto time = juce::Time::currentTimeMillis();
    for (const auto mods : {juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), juce::ModifierKeys()}) {
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                              time);
    }
}

} // namespace

TEST_CASE("desktop window: a test window over another window, or moved from under an always-on-top one, gets its clicks",
          "[ui][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();

    // A normal window over the top-left, as a maximised Explorer would be.
    Cover cover;
    cover.setOpaque(true);
    cover.setBounds(area.getX(), area.getY(), 1200, 400);
    cover.addToDesktop(0);
    cover.setVisible(true);
    cover.toFront(false);

    Target window;
    window.setOpaque(true);
    window.setBounds(area.getX(), area.getY(), 1096, 220);
    pun::test::show_on_desktop(window);
    CHECK(window.isAlwaysOnTop());
    CHECK(pun::test::desktop_window_uncovered(window)); // in front of the cover
    CHECK(area.contains(window.getScreenBounds()));
    CHECK(window.getPeer()->contains({548, 110}, true));
    tap(window, {548, 110});
    CHECK(window.downs == 1);
    window.removeFromDesktop();

    // An always-on-top window over the top-left (Task Manager's "always on
    // top"): the next test window goes in front of it, or, if it can't,
    // somewhere on the work area nothing is above it.
    Cover topmost;
    topmost.setOpaque(true);
    topmost.setAlwaysOnTop(true);
    topmost.setBounds(area.getX(), area.getY(), 1200, 400);
    topmost.addToDesktop(0);
    topmost.setVisible(true);
    topmost.toFront(false);

    Target moved;
    moved.setOpaque(true);
    moved.setBounds(area.getX(), area.getY(), 1096, 220);
    pun::test::show_on_desktop(moved);
    CHECK(pun::test::desktop_window_uncovered(moved));
    CHECK(area.contains(moved.getScreenBounds()));
    tap(moved, {548, 110});
    CHECK(moved.downs == 1);
}

// Issue #166: a window that comes over the test's after it was placed (a
// shell flyout did, over the EXPORT panel) takes the point, so a tap waits
// until it has gone instead of going nowhere.
TEST_CASE("desktop window: a tap on a point another window covers for a while waits for it to go", "[ui][desktop]")
{
#if !defined(_WIN32)
    // JUCE's X11 peer doesn't see a window over it (contains() asks only for
    // child windows), and the tests' X display has no other windows. On
    // macOS the tests don't wait for a covered point (support/
    // desktop_window.cpp's waiting is Windows only).
    SKIP("Windows only: a peer covered by another top-level window");
#endif
    juce::ScopedJuceInitialiser_GUI juce_init;
    Target window;
    window.setOpaque(true);
    window.setSize(300, 200);
    pun::test::show_on_desktop(window);

    // Our own always-on-top window over it, in front, gone after 300 ms.
    Cover cover;
    cover.setOpaque(true);
    cover.setAlwaysOnTop(true);
    cover.setBounds(window.getScreenBounds());
    cover.addToDesktop(0);
    cover.setVisible(true);
    cover.toFront(false);
    REQUIRE_FALSE(window.getPeer()->contains({150, 100}, true));
    // The timer runs only while the tap waits (it pumps the messages).
    struct Remove final : juce::Timer {
        Cover* c = nullptr;
        Target* t = nullptr;
        int downs_before = -1;
        void timerCallback() override
        {
            stopTimer();
            downs_before = t->downs;
            c->removeFromDesktop();
        }
    } remove;
    remove.c = &cover;
    remove.t = &window;
    remove.startTimer(300);

    tap(window, {150, 100});
    CHECK(remove.downs_before == 0); // the cover went first: the tap waited for it
    CHECK(window.downs == 1);        // then the tap arrived
    CHECK_FALSE(cover.isOnDesktop());
    window.removeFromDesktop();
}
