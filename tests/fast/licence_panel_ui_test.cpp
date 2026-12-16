// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// LICENCE (issue #210, ADR 0241): the texts compiled into the exe are the
// repository's THIRD-PARTY-NOTICES, CONTENT-LICENSE and LICENSE, present and
// whole; the panel, in a headless window, shows the header, wraps each tab's
// text to its width (no line wider), draws only the lines in view, scrolls
// with the keys, changes tab with a tap or Left / Right and closes with DONE
// or Esc.

#include "LicencePanel.h"

#include "support/headless_window.hpp"

#include <pun/ui/about_view.hpp>
#include <pun/ui/licence_view.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <string>
#include <vector>

using pun::app::LicencePanel;

namespace u = pun::ui;

namespace {

std::string repo_file(const char* name)
{
    const auto root = juce::File(PUN_ASSETS_DIR).getParentDirectory();
    juce::MemoryBlock data;
    REQUIRE(root.getChildFile(name).loadFileAsData(data));
    return std::string(static_cast<const char*>(data.getData()), data.getSize());
}

std::size_t code_points(const juce::String& s)
{
    return static_cast<std::size_t>(s.length());
}

} // namespace

TEST_CASE("licence panel: the embedded notices, content licence and AGPLv3 are the repository's files",
          "[ui][licence]")
{
    const auto notices = pun::app::licence_text(u::LicenceTab::notices);
    const auto content = pun::app::licence_text(u::LicenceTab::content);
    const auto agpl = pun::app::licence_text(u::LicenceTab::agpl);
    REQUIRE(notices.size() > 10000);
    REQUIRE(content.size() > 1000);
    REQUIRE(agpl.size() > 30000);
    CHECK(notices.starts_with("THIRD-PARTY NOTICES"));
    CHECK(notices.find("JUCE") != std::string_view::npos);
    CHECK(notices.find("ASIO") != std::string_view::npos);
    CHECK(notices.find("Signalsmith") != std::string_view::npos);
    CHECK(notices.find("OCR A") != std::string_view::npos);
    CHECK(notices.find("eSpeak NG") != std::string_view::npos);
    CHECK(notices.find("LAME 3.100") != std::string_view::npos);
    CHECK(notices.find("GNU LIBRARY GENERAL PUBLIC LICENSE") != std::string_view::npos);
    CHECK(notices.find("12. Opus (libopus)") != std::string_view::npos); // issue #383
    CHECK(notices.find("13. libopusenc") != std::string_view::npos);
    CHECK(notices.find("15. ONNX Runtime") != std::string_view::npos); // issue #348
    CHECK(notices.find("THIRD PARTY SOFTWARE NOTICES AND INFORMATION") != std::string_view::npos);
    CHECK(notices.find("datatracker.ietf.org/ipr/1524") != std::string_view::npos);
    CHECK(content.starts_with("pun.ktu.red/3 CONTENT LICENSE"));
    CHECK(agpl.find("GNU AFFERO GENERAL PUBLIC LICENSE") != std::string_view::npos);
    CHECK(agpl.find("Version 3, 19 November 2007") != std::string_view::npos);
    // Whole: the files as built (a stale copy fails here).
    CHECK(std::string(notices) == repo_file("THIRD-PARTY-NOTICES"));
    CHECK(std::string(content) == repo_file("CONTENT-LICENSE"));
    CHECK(std::string(agpl) == repo_file("LICENSE"));

    // ABOUT... (issue #401, ADR 0421): the file's index is the credits
    // table's, line for line (a library added to one is added to the other).
    std::vector<std::string> file_index;
    {
        std::string_view rest = notices;
        bool in_index = false;
        while (!rest.empty()) {
            const auto end = rest.find('\n');
            std::string line(rest.substr(0, end));
            if (line.ends_with('\r')) {
                line.pop_back();
            }
            if (line.starts_with("  1. ")) {
                in_index = true;
            }
            if (in_index && line.empty()) {
                break;
            }
            if (in_index) {
                file_index.push_back(line);
            }
            rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
        }
    }
    CHECK(file_index == u::notices_index());
    // So the tab shows the file as it is.
    const auto shown = u::notices_text(notices);
    CHECK(juce::StringArray::fromLines(juce::String::fromUTF8(shown.data(), static_cast<int>(shown.size())).trimEnd())
          == juce::StringArray::fromLines(juce::String::fromUTF8(notices.data(), static_cast<int>(notices.size())).trimEnd()));
}

TEST_CASE("licence panel ui: header, wrapped tabs, only the lines in view drawn, keys, taps, DONE",
          "[ui][licence]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;

    pun::test::HeadlessWindow window;
    LicencePanel panel;
    int closed = 0;
    panel.on_close = [&] { ++closed; };
    panel.set_version("3.0.1");
    window.setSize(1920, 1032); // the frame under the top bar at 1920x1080
    panel.setBounds(window.getLocalBounds());
    window.addChildComponent(panel); // hidden until opened, as in the frame
    window.show();
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    CHECK_FALSE(panel.is_open());
    panel.open();
    REQUIRE(panel.is_open());
    CHECK(panel.hasKeyboardFocus(false));
    CHECK(panel.tab() == u::LicenceTab::about); // ABOUT first (issue #401)
    panel.show_tab(u::LicenceTab::notices);
    CHECK(panel.tab() == u::LicenceTab::notices);
    CHECK(panel.header().title == "pun.ktu.red/3 3.0.1");
    CHECK(panel.header().tag == "TAG v3.0.1");

    // Wrapped to the width: the 80-column notices mostly fit unbroken.
    REQUIRE_FALSE(panel.lines().empty());
    CHECK(panel.columns() >= 90);
    CHECK(panel.lines().front() == "THIRD-PARTY NOTICES");
    CHECK(panel.lines().size() > 800);
    for (const auto& line : panel.lines()) {
        CHECK(code_points(line) <= panel.columns());
    }

    // A paint draws only the lines in view.
    const auto paint = [&] {
        juce::Image image(juce::Image::RGB, panel.getWidth(), panel.getHeight(), true, juce::SoftwareImageType());
        juce::Graphics g(image);
        panel.paint(g);
    };
    paint();
    const auto view = panel.visible_lines();
    CHECK(view.first == 0);
    CHECK(view.end - view.first > 15);
    CHECK(view.end - view.first < 60);
    CHECK(panel.lines_drawn() > 10);
    CHECK(panel.lines_drawn() <= view.end - view.first);

    // The keys scroll it: Down, Page Down, End, Home.
    CHECK(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::downKey)));
    CHECK(panel.scroll() == LicencePanel::line_h);
    CHECK(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::pageDownKey)));
    CHECK(panel.scroll() > LicencePanel::line_h * 10);
    CHECK(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::endKey)));
    CHECK(panel.scroll() == panel.max_scroll());
    paint();
    CHECK(panel.visible_lines().end == panel.lines().size());
    CHECK(panel.lines_drawn() <= panel.visible_lines().end - panel.visible_lines().first);
    CHECK(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::homeKey)));
    CHECK(panel.scroll() == 0);
    // Other keys are eaten (nothing plays under it).
    CHECK(peer->handleKeyPress(juce::KeyPress('A')));
    CHECK(panel.is_open());
    // Alt+Enter and Alt+F4 are the window's (issue #374): through the panel.
    CHECK_FALSE(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::returnKey, juce::ModifierKeys::altModifier, 0)));
    CHECK_FALSE(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::F4Key, juce::ModifierKeys::altModifier, 0)));
    CHECK(panel.is_open());

    // Right: the content licence, at its top; Left back.
    CHECK(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::rightKey)));
    CHECK(panel.tab() == u::LicenceTab::content);
    CHECK(panel.scroll() == 0);
    CHECK(panel.lines().front() == "pun.ktu.red/3 CONTENT LICENSE");
    CHECK(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::leftKey)));
    CHECK(panel.tab() == u::LicenceTab::notices);

    // A tap on a tab shows it (on the press); a tap on DONE closes.
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto tap = [&](juce::Rectangle<int> r) {
        const auto at = window.getLocalPoint(&panel, r.getCentre()).toFloat();
        time += 1000;
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at,
                               juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at, juce::ModifierKeys(),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                               time + 20);
    };
    CHECK(panel.tab_bounds(u::LicenceTab::agpl).getHeight() >= 44);
    CHECK(panel.done_bounds().getHeight() >= 44);
    tap(panel.tab_bounds(u::LicenceTab::agpl));
    CHECK(panel.tab() == u::LicenceTab::agpl);
    CHECK(panel.lines().front().trim() == "GNU AFFERO GENERAL PUBLIC LICENSE");
    tap(panel.done_bounds());
    CHECK_FALSE(panel.is_open());
    CHECK(closed == 1);

    // Esc closes it too; at 1280x720 it wraps narrower, no line wider.
    window.setSize(1280, 672);
    panel.setBounds(window.getLocalBounds());
    panel.open(u::LicenceTab::notices);
    CHECK(panel.columns() >= 80);
    CHECK(panel.columns() < 120);
    for (const auto& line : panel.lines()) {
        CHECK(code_points(line) <= panel.columns());
    }
    paint();
    CHECK(panel.lines_drawn() > 5);
    CHECK(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::escapeKey)));
    CHECK_FALSE(panel.is_open());
    CHECK(closed == 2);
}
