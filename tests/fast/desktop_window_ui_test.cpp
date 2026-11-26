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
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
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
