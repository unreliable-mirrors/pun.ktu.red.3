// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Getting help and giving feedback (issue #382, ADR 0408), the plain part:
// the five menu items and their actions, the URLs (encoded, the System
// prefill kept short), the system block, and the CPU ALARM count.

#include <pun/ui/cpu_monitor.hpp>
#include <pun/ui/feedback.hpp>
#include <pun/ui/mapping_list.hpp>

#include <catch2/catch_test_macros.hpp>

#include <set>
#include <string>

namespace u = pun::ui;
using u::FeedbackItem;

TEST_CASE("feedback: five items in order, each a learnable action with a readable name", "[ui][feedback]")
{
    const auto entries = u::feedback_entries();
    REQUIRE(entries.size() == 5);
    CHECK(entries[0].label == "MANUAL");
    CHECK(entries[1].label == "ASK A QUESTION");
    CHECK(entries[2].label == "SUGGEST AN IDEA");
    CHECK(entries[3].label == "REPORT A BUG");
    CHECK(entries[4].label == "OPEN LOG FOLDER");
    std::set<std::string> actions;
    for (const auto& e : entries) {
        INFO(std::string(e.action));
        CHECK(actions.insert(std::string(e.action)).second);
        CHECK(u::parse_feedback_action(e.action) == e.item);
        CHECK(u::feedback_entry(e.item).label == e.label);
        // MAPPINGS... shows the menu's words.
        const auto w = u::app_action_words(e.action);
        CHECK(w.known);
        CHECK(w.text == e.label);
    }
    CHECK(actions == std::set<std::string>{"manual", "ask", "idea", "report_bug", "open_log"});
    CHECK_FALSE(u::parse_feedback_action("help").has_value());
    CHECK_FALSE(u::parse_feedback_action("").has_value());
}

TEST_CASE("feedback: url encoding keeps the unreserved characters and encodes every other byte", "[ui][feedback]")
{
    CHECK(u::url_encode("") == "");
    CHECK(u::url_encode("AZaz09-._~") == "AZaz09-._~");
    CHECK(u::url_encode("a b") == "a%20b");
    CHECK(u::url_encode("x: 1\ny") == "x%3A%201%0Ay");
    CHECK(u::url_encode("&=?#+/%") == "%26%3D%3F%23%2B%2F%25");
    CHECK(u::url_encode("(Exclusive Mode)") == "%28Exclusive%20Mode%29");
    CHECK(u::url_encode("\xC3\xA9") == "%C3%A9"); // é in UTF-8
}

TEST_CASE("feedback: the URLs: the manual's start, the discussion categories, the bug form prefilled", "[ui][feedback]")
{
    CHECK(u::feedback_url(FeedbackItem::manual, "3.0.3") == "https://dl.ktu.red/pun.ktu.red.3-3.0.3-manual.pdf");
    CHECK(u::feedback_url(FeedbackItem::ask, "3.0.3")
          == "https://github.com/unreliable-mirrors/pun.ktu.red.3/discussions/new?category=q-a");
    CHECK(u::feedback_url(FeedbackItem::idea, "3.0.3")
          == "https://github.com/unreliable-mirrors/pun.ktu.red.3/discussions/new?category=ideas");
    CHECK(u::feedback_url(FeedbackItem::report_bug, "3.0.3")
          == "https://github.com/unreliable-mirrors/pun.ktu.red.3/discussions/new?category=bug-reports");
    CHECK(u::feedback_url(FeedbackItem::open_log, "3.0.3").empty());

    const std::string bug = u::feedback_url(FeedbackItem::report_bug, "3.0.3", "OS: Windows 11\nCPU: 0\n");
    CHECK(bug
          == "https://github.com/unreliable-mirrors/pun.ktu.red.3/discussions/new?category=bug-reports"
             "&system=OS%3A%20Windows%2011%0ACPU%3A%200%0A");
    // Only one ? and no raw space or newline: the block is one query value.
    CHECK(bug.find(' ') == std::string::npos);
    CHECK(bug.find('\n') == std::string::npos);
    CHECK(bug.find('?') == bug.rfind('?'));

    // Too long for a link: no prefill (the clipboard still has it).
    const std::string huge(800, ' '); // 2400 encoded
    CHECK(u::feedback_url(FeedbackItem::report_bug, "3.0.3", huge)
          == "https://github.com/unreliable-mirrors/pun.ktu.red.3/discussions/new?category=bug-reports");
    // The bar says whether the form was filled in or the block is to paste.
    CHECK(u::report_bug_message(bug) == "SYSTEM INFO FILLED IN AND COPIED");
    CHECK(u::report_bug_message(u::feedback_url(FeedbackItem::report_bug, "3.0.3", huge))
          == "SYSTEM INFO COPIED: PASTE IT IN THE FORM");
    CHECK(u::system_prefill("", 10).empty());
    CHECK(u::system_prefill("a b", 10) == "&system=a%20b");
    CHECK(u::system_prefill("a b", u::feedback_url_max - 12).empty());
    CHECK(u::system_prefill("a b", u::feedback_url_max - 13) == "&system=a%20b");
}

TEST_CASE("feedback: the system block: version, OS, driver type, rate, buffer, CPU ALARMs", "[ui][feedback]")
{
    u::SystemInfo info;
    info.app_version = "3.0.3";
    info.os = "Windows 11";
    info.driver_type = "Windows Audio (Exclusive Mode)";
    info.sample_rate = 48000.0;
    info.buffer_size = 128;
    info.cpu_alarms = 2;
    CHECK(u::system_block(info)
          == "pun.ktu.red.3: 3.0.3\n"
             "OS: Windows 11\n"
             "Audio driver: Windows Audio (Exclusive Mode)\n"
             "Sample rate: 48000 Hz\n"
             "Buffer: 128 frames (2.7 ms)\n"
             "CPU ALARMs this session: 2\n");
    info.sample_rate = 44100.0;
    info.buffer_size = 441;
    CHECK(u::system_block(info).find("Sample rate: 44100 Hz\nBuffer: 441 frames (10.0 ms)\n") != std::string::npos);

    // No device open: no rate or buffer to give.
    u::SystemInfo none;
    none.app_version = "3.0.3";
    none.os = "Linux";
    CHECK(u::system_block(none)
          == "pun.ktu.red.3: 3.0.3\n"
             "OS: Linux\n"
             "Audio driver: none open\n"
             "CPU ALARMs this session: 0\n");

    // The block with a typical driver fits a link with room to spare.
    CHECK(u::feedback_url(FeedbackItem::report_bug, "3.0.3", u::system_block(info)).find("&system=")
          != std::string::npos);
    CHECK(u::feedback_url(FeedbackItem::report_bug, "3.0.3", u::system_block(info)).size() < 600);
}

TEST_CASE("feedback: the CPU monitor counts the alarms of the session; a tap does not take them back", "[ui][feedback]")
{
    u::CpuMonitor m;
    CHECK(m.alarms() == 0);
    m.second(0.5f, 0.4f);
    CHECK(m.alarms() == 0);
    m.dropouts(1); // a dropout: an alarm
    CHECK(m.alarms() == 1);
    m.dropouts(3); // more while it is on: the same alarm
    m.second(0.9f, 0.9f);
    CHECK(m.alarms() == 1);
    m.clear();
    CHECK(m.alarms() == 1);
    m.second(0.9f, 0.9f); // a second at 85%: a new one
    CHECK(m.alarms() == 2);
    m.clear();
    m.dropouts(0); // a new device restarts the counter: no alarm
    CHECK(m.alarms() == 2);
    m.dropouts(1);
    CHECK(m.alarms() == 3);
}
