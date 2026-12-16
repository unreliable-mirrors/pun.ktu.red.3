// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// LICENCE (issue #210, ADR 0241), the plain part: the header's lines (name
// and version, copyright, AGPLv3 with NO WARRANTY, source and tag), the
// tabs, the wrapping of a text to a width in characters and the lines in
// view for a scroll.

#include <pun/ui/about_view.hpp>
#include <pun/ui/licence_view.hpp>
#include <pun/ui/mapping_list.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

namespace u = pun::ui;

namespace {

std::size_t code_points(const std::string& s)
{
    std::size_t n = 0;
    for (const char c : s) {
        n += (static_cast<unsigned char>(c) & 0xc0u) != 0x80u ? 1 : 0;
    }
    return n;
}

} // namespace

TEST_CASE("licence view: the header names the app, the copyright, the terms, the source and the tag",
          "[ui][licence]")
{
    const auto h = u::licence_header("3.0.1");
    CHECK(h.title == "pun.ktu.red/3 3.0.1");
    CHECK(h.copyright == "Copyright (C) 2026 unreliable-mirrors");
    CHECK(h.terms == "Free software under the GNU Affero General Public License v3, with NO WARRANTY.");
    CHECK(h.source == "SOURCE https://github.com/unreliable-mirrors/pun.ktu.red.3");
    CHECK(h.tag == "TAG v3.0.1");
    CHECK(u::licence_source_url == "https://github.com/unreliable-mirrors/pun.ktu.red.3");
}

TEST_CASE("licence view: five tabs (ABOUT, VOICES, then the licences), stepping round both ways; the actions have names",
          "[ui][licence][about]")
{
    CHECK(u::licence_tab_count == 5);
    CHECK(u::licence_tab_label(u::LicenceTab::about) == "ABOUT");
    CHECK(u::licence_tab_label(u::LicenceTab::voices) == "VOICES");
    CHECK(u::licence_tab_label(u::LicenceTab::notices) == "THIRD-PARTY NOTICES");
    CHECK(u::licence_tab_label(u::LicenceTab::content) == "CONTENT LICENCE");
    CHECK(u::licence_tab_label(u::LicenceTab::agpl) == "AGPLv3");
    CHECK(u::next_licence_tab(u::LicenceTab::about, 1) == u::LicenceTab::voices);
    CHECK(u::next_licence_tab(u::LicenceTab::voices, 1) == u::LicenceTab::notices);
    CHECK(u::next_licence_tab(u::LicenceTab::notices, 1) == u::LicenceTab::content);
    CHECK(u::next_licence_tab(u::LicenceTab::agpl, 1) == u::LicenceTab::about);
    CHECK(u::next_licence_tab(u::LicenceTab::about, -1) == u::LicenceTab::agpl);
    CHECK(u::next_licence_tab(u::LicenceTab::content, -1) == u::LicenceTab::notices);
    const auto w = u::app_action_words(u::licence_action);
    CHECK(w.known);
    CHECK(w.text == "LICENCE");
    const auto a = u::app_action_words(u::about_action);
    CHECK(a.known);
    CHECK(a.text == "ABOUT");
}

TEST_CASE("licence view: wrapping keeps short lines, breaks long ones at spaces, keeps the indent",
          "[ui][licence]")
{
    // Line ends of every kind; blank lines stay; no line for the final end.
    CHECK(u::wrap_licence_text("one\r\ntwo\n\nthree\rfour\n", 40) ==
          std::vector<std::string>{"one", "two", "", "three", "four"});
    CHECK(u::wrap_licence_text("", 40).empty());
    // Tabs to the next multiple of 8.
    CHECK(u::wrap_licence_text("%\tRichard", 40) == std::vector<std::string>{"%       Richard"});

    // A long line breaks at its last space within the width.
    const auto a = u::wrap_licence_text("the quick brown fox jumps over the lazy dog", 16);
    CHECK(a == std::vector<std::string>{"the quick brown", "fox jumps over", "the lazy dog"});

    // An indented line keeps its indent on the lines it breaks into.
    const auto b = u::wrap_licence_text("    - Use the factory sounds in your music, royalty-free", 24);
    REQUIRE(b.size() >= 2);
    CHECK(b[0] == "    - Use the factory");
    for (std::size_t i = 1; i < b.size(); ++i) {
        CHECK(b[i].starts_with("    "));
        CHECK(b[i][4] != ' ');
    }

    // A word longer than the width breaks hard.
    const auto c = u::wrap_licence_text("https://github.com/unreliable-mirrors/pun.ktu.red.3", 20);
    CHECK(c == std::vector<std::string>{"https://github.com/u", "nreliable-mirrors/pu", "n.ktu.red.3"});

    // The width counts characters, not bytes: "©" is one.
    const std::string copyright = "Copyright \xc2\xa9 2010-2022  Google, Inc.";
    CHECK(u::wrap_licence_text(copyright, code_points(copyright)) == std::vector<std::string>{copyright});

    // No line is wider than the width, whatever the text.
    std::string text;
    for (int i = 0; i < 200; ++i) {
        text += (i % 7 == 0 ? "\n  " : " ") + std::string(static_cast<std::size_t>(i % 13 + 1), 'x');
    }
    for (const std::size_t columns : {8u, 13u, 40u, 99u}) {
        for (const auto& line : u::wrap_licence_text(text, columns)) {
            CHECK(code_points(line) <= columns);
        }
    }
}

TEST_CASE("licence view: the lines in view for a scroll", "[ui][licence]")
{
    // 100 lines of 28 px in 300 px: 11 lines, partly shown ones included.
    auto r = u::visible_licence_lines(100, 28, 300, 0);
    CHECK(r.first == 0);
    CHECK(r.end == 11);
    r = u::visible_licence_lines(100, 28, 300, 28 * 10 + 5);
    CHECK(r.first == 10);
    CHECK(r.end == 21);
    // At the end, and past it.
    r = u::visible_licence_lines(100, 28, 300, 28 * 100);
    CHECK(r.first == 100);
    CHECK(r.end == 100);
    r = u::visible_licence_lines(5, 28, 300, 0);
    CHECK(r.end == 5);
    // Nothing to show.
    r = u::visible_licence_lines(0, 28, 300, 0);
    CHECK(r.first == r.end);
    r = u::visible_licence_lines(10, 28, 0, 0);
    CHECK(r.first == r.end);
}

TEST_CASE("licence view: kana and kanji take two columns when wrapping (issue #403)", "[ui][licence]")
{
    // Ten hiragana (つ, 3 bytes each) are 20 columns: at 12 they break after six.
    std::string kana;
    for (int i = 0; i < 10; ++i) {
        kana += "\xe3\x81\xa4";
    }
    const auto a = pun::ui::wrap_licence_text(kana, 12);
    REQUIRE(a.size() == 2);
    CHECK(a[0].size() == 6 * 3);
    CHECK(a[1].size() == 4 * 3);
    // Mixed: "Piper Plus:" (11) and three kana (6) are 17 columns, not 14.
    const std::string credit = "Piper Plus:\xe3\x81\xa4\xe3\x81\x8f\xe3\x82\x88";
    CHECK(pun::ui::wrap_licence_text(credit, 17) == std::vector<std::string>{credit});
    CHECK(pun::ui::wrap_licence_text(credit, 16).size() == 2);
    // The copyright sign is one column, never split.
    const std::string c = "\xc2\xa9 Yuki Shindo (AITuber OnAir)";
    CHECK(pun::ui::wrap_licence_text(c, 30) == std::vector<std::string>{c});
}
