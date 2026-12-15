// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// HELP (issue #366, ADR 0402, 0405), the plain part: the topic table (the
// manual PDF's named destinations), the URL, what is on screen to its
// topic, and the table as assets/help-topics.txt, which must match it.

#include <pun/ui/help_topics.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/top_bar.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <set>
#include <string>

namespace u = pun::ui;
using u::HelpArea;
using u::HelpSituation;
using u::HelpTopic;
using u::Tab;
using u::View;

TEST_CASE("help: every topic is a destination in the version's manual PDF; the contents has none", "[ui][help]")
{
    std::set<std::string> ids;
    std::set<HelpTopic> seen;
    for (const auto& t : u::help_topics()) {
        INFO(std::string(t.id));
        CHECK(t.topic != HelpTopic::contents);
        CHECK(ids.insert(std::string(t.id)).second);
        CHECK(seen.insert(t.topic).second);
        // A named destination: lower case, digits and '-'.
        CHECK_FALSE(t.id.empty());
        for (const char c : t.id) {
            CHECK(((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'));
        }
        CHECK(u::help_topic_id(t.topic) == t.id);
        CHECK(u::help_url(t.topic, "3.0.4") ==
              "https://dl.ktu.red/pun.ktu.red.3-3.0.4-manual.pdf#nameddest=" + std::string(t.id));
    }
    // Every enum value but the contents is in the table.
    CHECK(seen.size() == static_cast<std::size_t>(HelpTopic::instrument));

    CHECK(u::help_url(HelpTopic::recent_sounds, "3.0.3") ==
          "https://dl.ktu.red/pun.ktu.red.3-3.0.3-manual.pdf#nameddest=recent-sounds");
    CHECK(u::help_url(HelpTopic::song_chain, "3.0.3") ==
          "https://dl.ktu.red/pun.ktu.red.3-3.0.3-manual.pdf#nameddest=song-chain");
    CHECK(u::help_url(HelpTopic::track_fx, "3.1.0") ==
          "https://dl.ktu.red/pun.ktu.red.3-3.1.0-manual.pdf#nameddest=track-fx");
    CHECK(u::help_url(HelpTopic::contents, "3.0.3") == "https://dl.ktu.red/pun.ktu.red.3-3.0.3-manual.pdf");
    CHECK(u::help_topic_id(HelpTopic::contents) == "contents");
}

TEST_CASE("help: the bar's message after a tap on ? (also --demo-help-tap)", "[ui][help]")
{
    CHECK(u::help_message(HelpTopic::track_fx) == "MANUAL: TRACK FX");
    CHECK(u::help_message(HelpTopic::recent_sounds) == "MANUAL: RECENT SOUNDS");
    CHECK(u::help_message(HelpTopic::export_) == "MANUAL: EXPORT");
    CHECK(u::help_message(HelpTopic::contents) == "MANUAL: CONTENTS");
}

TEST_CASE("help: the switcher's tab shown is the topic: CONTEXT as RECENT SOUNDS, CLIP BAR or SONG CHAIN",
          "[ui][help]")
{
    HelpSituation s;
    CHECK(u::help_topic(s) == HelpTopic::recent_sounds); // an empty track
    s.has_sound = true;
    s.sound_in = false;
    CHECK(u::help_topic(s) == HelpTopic::clip_bar);
    s.load_into = true; // LOAD INTO: CONTEXT lists the recent sounds again
    CHECK(u::help_topic(s) == HelpTopic::recent_sounds);
    s.load_into = false;
    s.tab = Tab::track_fx;
    CHECK(u::help_topic(s) == HelpTopic::track_fx);
    s.tab = Tab::modulators;
    CHECK(u::help_topic(s) == HelpTopic::modulators);
    s.tab = Tab::master;
    CHECK(u::help_topic(s) == HelpTopic::master);

    s.view = View::scenes;
    s.tab = Tab::context;
    CHECK(u::help_topic(s) == HelpTopic::song_chain);
    s.tab = Tab::track_fx;
    CHECK(u::help_topic(s) == HelpTopic::track_fx); // in both views
}

TEST_CASE("help: the part of the frame touched last: the SOUND block, the TRACKS row, the SCENES grid",
          "[ui][help]")
{
    HelpSituation s;
    s.tab = Tab::master;
    s.area = HelpArea::sound;
    CHECK(u::help_topic(s) == HelpTopic::sound_in); // an empty track: SOUND IN
    s.has_sound = true;
    s.sound_in = false;
    CHECK(u::help_topic(s) == HelpTopic::shape);
    s.speech = true;
    CHECK(u::help_topic(s) == HelpTopic::speech);
    s.area = HelpArea::view;
    CHECK(u::help_topic(s) == HelpTopic::instrument);
    s.area = HelpArea::bottom;
    CHECK(u::help_topic(s) == HelpTopic::master);

    s.view = View::scenes; // no SOUND block: the grid
    s.area = HelpArea::view;
    CHECK(u::help_topic(s) == HelpTopic::scenes);
    s.area = HelpArea::sound;
    CHECK(u::help_topic(s) == HelpTopic::scenes);
}

TEST_CASE("help: a panel open over the frame is the topic, the topmost first", "[ui][help]")
{
    HelpSituation s;
    s.has_sound = true;
    s.sound_in = false;
    s.area = HelpArea::sound;
    s.sound_picker = true; // SOUNDS... over SHAPE
    CHECK(u::help_topic(s) == HelpTopic::sound_in);
    s.keymap = true;
    CHECK(u::help_topic(s) == HelpTopic::keymap);
    s.hum = true;
    CHECK(u::help_topic(s) == HelpTopic::hum);
    s.settings = true;
    CHECK(u::help_topic(s) == HelpTopic::settings);
    s.mappings = true;
    CHECK(u::help_topic(s) == HelpTopic::contents); // MAPPINGS: no topic of its own
    s.licence = true;
    CHECK(u::help_topic(s) == HelpTopic::licence);

    HelpSituation scenes;
    scenes.view = View::scenes;
    scenes.export_panel = true;
    CHECK(u::help_topic(scenes) == HelpTopic::export_);
    scenes.keymap = true; // the keymap editor shows in INSTRUMENT only
    scenes.sound_picker = true;
    CHECK(u::help_topic(scenes) == HelpTopic::export_);

    HelpSituation visuals; // full-screen visuals: nothing else shows
    visuals.fullscreen = true;
    CHECK(u::help_topic(visuals) == HelpTopic::contents);
}

TEST_CASE("help: the button is the learnable bar action help", "[ui][help]")
{
    CHECK(u::bar_action::help == "help");
    const auto words = u::app_action_words(u::bar_action::help);
    CHECK(words.text == "HELP");
    CHECK(words.known);
}

TEST_CASE("help: assets/help-topics.txt is the table (PUN_UPDATE_HELP_TOPICS=1 writes it)", "[ui][help]")
{
#ifdef PUN_ASSETS_DIR
    const std::string path = PUN_ASSETS_DIR "/help-topics.txt";
    const std::string want = u::help_topics_text();
    CHECK(want.starts_with("recent-sounds\nsound-in\n"));
    std::string update;
#ifdef _MSC_VER
    char* value = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&value, &size, "PUN_UPDATE_HELP_TOPICS") == 0 && value != nullptr) {
        update = value;
        std::free(value);
    }
#else
    if (const char* value = std::getenv("PUN_UPDATE_HELP_TOPICS"); value != nullptr) {
        update = value;
    }
#endif
    if (update == "1") {
        std::ofstream out(path, std::ios::binary);
        out << want;
    }
    std::ifstream in(path, std::ios::binary);
    REQUIRE(in.good());
    std::string have((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::erase(have, '\r'); // a checkout's line endings
    INFO("the file differs from the table: run the test with PUN_UPDATE_HELP_TOPICS=1 to write it");
    CHECK(have == want);
#else
    SKIP("no assets folder");
#endif
}
