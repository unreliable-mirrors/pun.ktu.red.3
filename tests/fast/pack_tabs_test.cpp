// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// A tab per pack and the buyer's name (issue #253, ADR 0297): which packs
// get a tab, their rows by group (KEYS, DRUMS, BASS & GUITAR, TEXTURES,
// then the others), INSTRUMENTS without them, the texts (LICENSED TO, the
// install note, the tab's header line), the tab row with packs at 1280 and
// 1920 (even down to tab_min_w, then MORE), the pack tab's layout, and the
// learnable action.

#include <pun/ui/factory_sounds.hpp>
#include <pun/ui/instruments.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/sound_in.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace u = pun::ui;

namespace {

bool inside(const u::Rect& inner, const u::Rect& outer)
{
    return inner.x >= outer.x && inner.y >= outer.y && inner.right() <= outer.right() && inner.bottom() <= outer.bottom();
}

bool overlap(const u::Rect& a, const u::Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

// Three packs, as listed (by name): BASIC INSTRUMENTS, DUSTY (an unknown
// group), LO-FI (its four groups, given out of order).
std::vector<u::PackSoundEntry> entries()
{
    return {
        {"GRAND PIANO", "piano", "BASIC INSTRUMENTS 1.0", 0, 0, false},
        {"TIMPANI", "percussion", "BASIC INSTRUMENTS 1.0", 0, 1, false},
        {"OLD TAPE", "tapes", "DUSTY 2.1", 1, 0, true},
        {"DUST KEYS", "keys", "DUSTY 2.1", 1, 1, true},
        {"VINYL", "textures", "LO-FI 1.0", 2, 0, true},
        {"SUB BASS", "bass_guitar", "LO-FI 1.0", 2, 1, true},
        {"FELT PIANO", "keys", "LO-FI 1.0", 2, 2, true},
        {"KIT 1", "drums", "LO-FI 1.0", 2, 3, true},
        {"DUSTY EP", "Keys", "LO-FI 1.0", 2, 4, true},
        {"RAIN", "textures", "LO-FI 1.0", 2, 5, true},
        {"MUTED GTR", "bass_guitar", "LO-FI 1.0", 2, 6, true},
    };
}

std::vector<std::string> titles(const std::vector<u::InstrumentRow>& rows)
{
    std::vector<std::string> out;
    for (const auto& r : rows) {
        out.push_back(r.title);
    }
    return out;
}

} // namespace

TEST_CASE("pack tabs: every pack but BASIC INSTRUMENTS has its own tab, named after it", "[ui][packs]")
{
    CHECK_FALSE(u::pack_has_own_tab("BASIC INSTRUMENTS"));
    CHECK_FALSE(u::pack_has_own_tab("Basic Instruments "));
    CHECK_FALSE(u::pack_has_own_tab("INSTRUMENTS")); // its name before ADR 0294
    CHECK_FALSE(u::pack_has_own_tab(""));
    CHECK(u::pack_has_own_tab("LO-FI"));
    CHECK(u::pack_has_own_tab("BASIC INSTRUMENTS 2"));
    CHECK(u::pack_tab_name("Lo-Fi") == "LO-FI");
    CHECK(u::pack_tab_key("LO-FI") == "lo-fi");
    CHECK(u::pack_tab_key("My Pack: Keys_2") == "my-pack--keys-2");
}

TEST_CASE("pack tabs: rows by the pack's groups; INSTRUMENTS keeps BASIC INSTRUMENTS only", "[ui][packs]")
{
    const auto sounds = entries();
    // LO-FI: KEYS, DRUMS, BASS & GUITAR, TEXTURES, each in pack.json's order.
    const auto lofi = u::pack_tab_rows(sounds, 2);
    CHECK(titles(lofi) == std::vector<std::string>{"KEYS", "DRUMS", "BASS & GUITAR", "TEXTURES"});
    CHECK(lofi[0].items == std::vector<u::InstrumentItem>{{true, 6}, {true, 8}});
    CHECK(lofi[1].items == std::vector<u::InstrumentItem>{{true, 7}});
    CHECK(lofi[2].items == std::vector<u::InstrumentItem>{{true, 5}, {true, 10}});
    CHECK(lofi[3].items == std::vector<u::InstrumentItem>{{true, 4}, {true, 9}});
    CHECK(u::instrument_order(lofi) ==
          std::vector<u::InstrumentItem>{{true, 6}, {true, 8}, {true, 7}, {true, 5}, {true, 10}, {true, 4}, {true, 9}});
    // DUSTY: KEYS, then its own group (unknown) in a row of its own; empty rows left out.
    const auto dusty = u::pack_tab_rows(sounds, 1);
    CHECK(titles(dusty) == std::vector<std::string>{"KEYS", "TAPES"});
    CHECK(dusty[1].items == std::vector<u::InstrumentItem>{{true, 2}});
    CHECK(u::pack_tab_rows(sounds, 7).empty());
    // INSTRUMENTS: BASIC INSTRUMENTS' sounds only (and the built-in ones).
    const auto rows = u::instrument_rows({}, sounds);
    CHECK(titles(rows) == std::vector<std::string>{"PIANO", "PERCUSSION"});
    CHECK(u::instrument_order(rows) == std::vector<u::InstrumentItem>{{true, 0}, {true, 1}});
    // The group titles.
    CHECK(u::instrument_group_title("bass_guitar") == "BASS & GUITAR");
    CHECK(u::instrument_group_title("keys") == "KEYS");
    CHECK(u::instrument_group_title("field_recordings") == "FIELD RECORDINGS");
}

TEST_CASE("pack tabs: LICENSED TO <name> in the note and the tab's header line", "[ui][packs]")
{
    CHECK(u::licensed_to_text("Ana P\xc3\xa9rez") == "LICENSED TO Ana P\xc3\xa9rez");
    CHECK(u::licensed_to_text("").empty());
    CHECK(u::pack_installed_text("LO-FI", "1.0.0", 24, "Ana P\xc3\xa9rez") ==
          "LO-FI 1.0 INSTALLED \xc2\xb7 24 SOUNDS \xc2\xb7 LICENSED TO Ana P\xc3\xa9rez");
    // Unstamped: nothing special.
    CHECK(u::pack_installed_text("LO-FI", "1.0.0", 24, "") == "LO-FI 1.0 INSTALLED \xc2\xb7 24 SOUNDS");
    CHECK(u::pack_installed_text("LO-FI", "1.0.0", 24) == "LO-FI 1.0 INSTALLED \xc2\xb7 24 SOUNDS");
    CHECK(u::pack_tab_title_text("Lo-Fi", "1.2.0", 24) == "LO-FI 1.2 \xc2\xb7 24 SOUNDS");
    CHECK(u::pack_tab_title_text("DUSTY", "2", 1) == "DUSTY 2 \xc2\xb7 1 SOUND");
}

TEST_CASE("pack tabs: the tab row fits at 1280 and 1920, even down to its minimum, then MORE", "[ui][packs]")
{
    namespace sp = u::sound_picker;
    const auto check_row = [](const u::SoundPickerLayout& l, int width) {
        const u::Rect row{sp::pad, l.mine.y, width - 2 * sp::pad, sp::tab_h};
        std::vector<u::Rect> all(l.tabs.begin(), l.tabs.end());
        for (const auto& r : l.pack_tabs) {
            if (!r.empty()) {
                all.push_back(r);
            }
        }
        if (!l.more_packs.empty()) {
            all.push_back(l.more_packs);
        }
        all.push_back(l.mine);
        for (std::size_t i = 0; i < all.size(); ++i) {
            CHECK(inside(all[i], row));
            CHECK(all[i].h >= 44);
            for (std::size_t j = i + 1; j < all.size(); ++j) {
                CHECK_FALSE(overlap(all[i], all[j]));
            }
        }
        // In order: the families, the packs, MORE, MINE.
        for (std::size_t i = 0; i + 1 < all.size(); ++i) {
            CHECK(all[i].right() <= all[i + 1].x);
        }
        CHECK(l.mine.right() <= width - sp::pad);
    };

    // No pack: as before (seven tabs across).
    {
        const auto l = u::layout_sound_picker(960, 448, 8);
        CHECK(l.pack_tabs.empty());
        CHECK(l.more_packs.empty());
        CHECK(l.tabs[0].w == (944 - 6 * 8) / 7);
        check_row(l, 960);
    }
    // 1280 x 720 (SOUND 960 wide): one and two packs share the row evenly.
    for (const std::size_t packs : {1u, 2u}) {
        const auto l = u::layout_instruments(960, 448, {2, 2}, false, 0, {packs, 0});
        REQUIRE(l.pack_tabs.size() == packs);
        CHECK(l.more_packs.empty());
        CHECK(l.packs_shown == packs);
        CHECK(l.tabs[0].w >= sp::tab_min_w);
        CHECK(l.pack_tabs[0].x > l.tabs[5].right());
        CHECK(l.pack_tabs[0].w == l.tabs[0].w);
        CHECK(l.mine.x > l.pack_tabs.back().right());
        check_row(l, 960);
    }
    // Three and five packs at 1280: one pack tab at a time, MORE after it.
    for (const std::size_t packs : {3u, 5u}) {
        const auto l = u::layout_sound_picker(960, 448, 8, {packs, 0});
        CHECK(l.packs_shown == 1);
        REQUIRE_FALSE(l.more_packs.empty());
        CHECK(l.more_packs.w == sp::more_packs_w);
        CHECK_FALSE(l.pack_tabs[0].empty());
        for (std::size_t p = 1; p < packs; ++p) {
            CHECK(l.pack_tabs[p].empty());
        }
        CHECK(l.tabs[0].w >= sp::tab_min_w);
        CHECK(l.more_packs.x > l.pack_tabs[0].right());
        CHECK(l.mine.x > l.more_packs.right());
        check_row(l, 960);
        // The third window shows the third pack, in the same place.
        const auto third = u::layout_sound_picker(960, 448, 8, {packs, 2});
        CHECK(third.pack_tabs[2] == l.pack_tabs[0]);
        CHECK(third.mine == l.mine);
        check_row(third, 960);
    }
    // 1920 x 1080 (SOUND 1440 wide): six packs fit evenly; eight take MORE.
    {
        const auto six = u::layout_mine(1440, 652, 0, 0, 0, 0, {6, 0});
        CHECK(six.more_packs.empty());
        CHECK(six.packs_shown == 6);
        CHECK(six.tabs[0].w >= sp::tab_min_w);
        check_row(six, 1440);
        const auto eight = u::layout_pack_tab(1440, 652, {3, 2}, 0, {8, 0});
        REQUIRE_FALSE(eight.more_packs.empty());
        CHECK(eight.packs_shown >= 4);
        CHECK(eight.packs_shown < 8);
        check_row(eight, 1440);
        // A short last window keeps the slots (and MINE) where they are.
        const auto last = u::layout_pack_tab(1440, 652, {3, 2}, 0, {8, u::pack_tabs_first(7, eight.packs_shown)});
        CHECK(last.mine == eight.mine);
        CHECK(last.more_packs == eight.more_packs);
        CHECK_FALSE(last.pack_tabs[7].empty());
        check_row(last, 1440);
    }
    // MORE's windows: from the first, by how many fit, round after the last.
    CHECK(u::pack_tabs_first(0, 2) == 0);
    CHECK(u::pack_tabs_first(3, 2) == 2);
    CHECK(u::pack_tabs_first(4, 0) == 0);
    CHECK(u::pack_tabs_more(0, 2, 5) == 2);
    CHECK(u::pack_tabs_more(2, 2, 5) == 4);
    CHECK(u::pack_tabs_more(4, 2, 5) == 0);
    CHECK(u::pack_tabs_more(0, 1, 1) == 0);
}

TEST_CASE("pack tabs: a pack's tab has its header line above its rows, where it costs no line", "[ui][packs]")
{
    namespace sp = u::sound_picker;
    const std::vector<std::size_t> rows{5, 4, 4, 5}; // LO-FI-like: KEYS, DRUMS, BASS & GUITAR, TEXTURES
    for (const auto& [w, h] : std::vector<std::pair<int, int>>{{1440, 652}, {960, 448}, {960, 292}}) {
        const auto l = u::layout_pack_tab(w, h, rows, 0, {2, 0});
        // The line at 1920 and at 1280 folded; not at 1280 with the bottom
        // row at 220, where it would cost a line a page (two without it, one with it).
        const bool tight = h == 292;
        CHECK(l.tab_line.empty() == tight);
        if (!tight) {
            CHECK(l.tab_line.h == sp::tab_line_h);
            CHECK(l.tab_line.y >= l.mine.bottom());
            CHECK(l.tab_line.w == w - 2 * sp::pad);
        } else {
            CHECK(l.per_page == 2);
        }
        CHECK(l.pack_tile.empty());
        std::size_t shown = 0;
        for (std::size_t page = 0; page < l.pages; ++page) {
            const auto p = u::layout_pack_tab(w, h, rows, page, {2, 0});
            for (std::size_t i = 0; i < p.tiles.size(); ++i) {
                if (p.item_page[i] == page) {
                    REQUIRE_FALSE(p.tiles[i].empty());
                    ++shown;
                    CHECK(p.tiles[i].y >= std::max(p.tab_line.bottom(), p.mine.bottom()));
                    CHECK(p.tiles[i].bottom() <= p.prev.y);
                    CHECK(p.tiles[i].h >= sp::row_min_h);
                    CHECK(p.tiles[i].w >= sp::row_tile_min_w);
                }
            }
        }
        CHECK(shown == 18);
    }
    // 1920: one page, every row on one line.
    CHECK(u::layout_pack_tab(1440, 652, rows, 0).pages == 1);
    // INSTRUMENTS has none.
    CHECK(u::layout_instruments(960, 448, {2, 2}, false, 0, {2, 0}).tab_line.empty());
}

TEST_CASE("pack tabs: a pack's tab is learnable, by the pack's key", "[ui][packs]")
{
    const u::SoundAction lofi{u::SoundActionKind::sounds_pack, 0, "lo-fi"};
    CHECK(u::sound_action_name(lofi) == "sound_sounds_pack_lo-fi");
    CHECK(u::parse_sound_action("sound_sounds_pack_lo-fi") == std::optional<u::SoundAction>(lofi));
    CHECK_FALSE(u::parse_sound_action("sound_sounds_pack_").has_value());
    // The others still parse as before.
    CHECK(u::parse_sound_action("sound_sounds_instruments")->kind == u::SoundActionKind::sounds_instruments);
    const auto words = u::app_action_words("sound_sounds_pack_lo-fi");
    CHECK(words.known);
    CHECK(words.text == "SOUND IN SOUNDS PACK LO-FI");
    CHECK_FALSE(u::app_action_words("sound_sounds_pack_").known);
}
