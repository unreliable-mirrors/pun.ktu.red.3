// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Window placement through JUCE (issue #99, ADR 0121): a real window with
// the native title bar is fitted inside its monitor's work area
// (Displays::userBounds) frame included, its state reads back as placed, and
// window.xml keeps the state between runs.

#include "WindowPlacement.h"

#include "support/pump_messages.hpp"
#include "support/temp_path.hpp"

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <chrono>
#include <cstdlib>

namespace wp = pun::app::window_placement;
using pun::ui::Rect;

TEST_CASE("window placement ui: a native window is fitted and centred inside its work area, title bar included",
          "[ui][window][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    const auto m = wp::monitors();
    REQUIRE_FALSE(m.work_areas.empty());
    REQUIRE(m.primary < m.work_areas.size());

    juce::DocumentWindow window("placement test", juce::Colours::black, juce::DocumentWindow::allButtons);
    window.setUsingNativeTitleBar(true);
    auto* content = new juce::Component();
    content->setSize(300, 200);
    window.setContentOwned(content, true);
    window.setResizable(true, false);
    wp::place_fitted(window, 300, 200);
    window.setVisible(true);
    (void)pun::test::pump_messages_until([] { return false; }, std::chrono::milliseconds(50));

    const auto frame = wp::frame_of(window);
    CHECK(frame.top > 0); // a title bar
    const Rect bounds = wp::to_rect(window.getBounds());
    CHECK(bounds.w == 300);
    CHECK(bounds.h == 200);
    const Rect work = m.work_areas[m.primary];
    const Rect o = pun::ui::window::outer(bounds, frame);
    CHECK(o.x >= work.x);
    CHECK(o.y >= work.y);
    CHECK(o.right() <= work.right());
    CHECK(o.bottom() <= work.bottom());
    CHECK(std::abs((o.x - work.x) - (work.right() - o.right())) <= 1); // centred

    // The state a restart keeps: as placed, neither maximised nor full-screen.
    wp::FullScreen fullscreen(window);
    const auto state = fullscreen.state();
    CHECK(state.bounds == bounds);
    CHECK_FALSE(state.maximised);
    CHECK_FALSE(state.fullscreen);

    // Restored where it was saved (it fits and is on screen).
    const Rect saved{work.x + 40, work.y + 60, 320, 180};
    wp::place_restored(window, saved, 1920, 1080);
    CHECK(wp::to_rect(window.getBounds()) == saved);
}

TEST_CASE("window placement ui: window.xml keeps the bounds, maximised and full-screen", "[ui][window]")
{
    const juce::File file(pun::test::unique_temp_path("pun-window", ".xml").wstring().c_str());
    CHECK_FALSE(wp::load_state(file).has_value()); // missing: nothing

    pun::ui::window::State s;
    s.bounds = {-1500, 40, 1600, 900}; // a monitor to the left
    s.maximised = true;
    s.fullscreen = true;
    REQUIRE(wp::save_state(file, s));
    const auto back = wp::load_state(file);
    REQUIRE(back.has_value());
    CHECK(*back == s);

    // Broken or empty: nothing.
    REQUIRE(file.replaceWithText("<WINDOW x=\"0\" y=\"0\" w=\"0\" h=\"0\"/>"));
    CHECK_FALSE(wp::load_state(file).has_value());
    REQUIRE(file.replaceWithText("not xml"));
    CHECK_FALSE(wp::load_state(file).has_value());
    (void)file.deleteFile();
}
