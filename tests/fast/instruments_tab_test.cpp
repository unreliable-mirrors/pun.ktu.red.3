// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The INSTRUMENTS tab's model (issue #245, ADR 0285, 0288): the rows by
// group (the packs' sounds first, then the built-in ones; empty rows left
// out; a group the app doesn't know after the five), ◀ ▶ in row order, the
// texts (the wide tile, the install's progress and its note), the layout at
// the frame's sizes (1280 and 1920 wide windows) with PAGE when the rows
// don't fit, and the learnable actions.

#include "FactorySounds.h"

#include <pun/ui/factory_sounds.hpp>
#include <pun/ui/instruments.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/sound_in.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace u = pun::ui;

namespace {

u::FactorySound sound(std::string name, u::SoundFamily family, std::string group = {})
{
    u::FactorySound s;
    s.name = std::move(name);
    s.family = family;
    s.group = std::move(group);
    return s;
}

std::vector<u::PackSoundEntry> pack_entries()
{
    const std::vector<std::pair<std::string, std::string>> sounds{
        {"GRAND PIANO", "piano"},  {"UPRIGHT", "piano"},     {"PIPE ORGAN", "organs"}, {"STRINGS", "strings"},
        {"VIOLINS", "strings"},    {"CELLOS", "strings"},    {"DRUM KIT", "percussion"}, {"TIMPANI", "percussion"},
        {"GLOCKENSPIEL", "percussion"}, {"XYLOPHONE", "percussion"}, {"MARIMBA", "percussion"},
        {"VIBRAPHONE", "percussion"},   {"TUBULAR BELLS", "percussion"}, {"ORCHESTRA HITS", "percussion"}};
    std::vector<u::PackSoundEntry> out;
    for (std::size_t i = 0; i < sounds.size(); ++i) {
        out.push_back({sounds[i].first, sounds[i].second, "INSTRUMENTS 1.0", 0, i});
    }
    return out;
}

bool inside(const u::Rect& inner, const u::Rect& outer)
{
    return inner.x >= outer.x && inner.y >= outer.y && inner.right() <= outer.right() && inner.bottom() <= outer.bottom();
}

bool overlap(const u::Rect& a, const u::Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

} // namespace

TEST_CASE("instruments tab: rows by group, the packs' sounds first, empty rows left out", "[ui][instruments]")
{
    const std::vector<u::FactorySound> lib{
        sound("VOID BASS", u::SoundFamily::basses),
        sound("DRAWBAR ORGAN", u::SoundFamily::instruments, "organs"),
        sound("CHOIR AAH", u::SoundFamily::instruments, "choir"),
        sound("COMBO ORGAN", u::SoundFamily::instruments, "organs"),
        sound("CHOIR OOH", u::SoundFamily::instruments, "choir"),
    };

    // Without a pack: the built-in ones in ORGANS and CHOIR.
    {
        const auto rows = u::instrument_rows(lib, {});
        REQUIRE(rows.size() == 2);
        CHECK(rows[0].title == "ORGANS");
        CHECK(rows[0].items == std::vector<u::InstrumentItem>{{false, 1}, {false, 3}});
        CHECK(rows[1].title == "CHOIR");
        CHECK(rows[1].items == std::vector<u::InstrumentItem>{{false, 2}, {false, 4}});
        CHECK(u::instrument_order(rows) ==
              std::vector<u::InstrumentItem>{{false, 1}, {false, 3}, {false, 2}, {false, 4}});
    }

    // With the pack: PIANO, ORGANS (PIPE ORGAN, then the built-in), STRINGS,
    // CHOIR, PERCUSSION.
    const auto pack = pack_entries();
    const auto rows = u::instrument_rows(lib, pack);
    REQUIRE(rows.size() == 5);
    std::vector<std::string> titles;
    for (const auto& r : rows) {
        titles.push_back(r.title);
    }
    CHECK(titles == std::vector<std::string>{"PIANO", "ORGANS", "STRINGS", "CHOIR", "PERCUSSION"});
    CHECK(rows[0].items == std::vector<u::InstrumentItem>{{true, 0}, {true, 1}});
    CHECK(rows[1].items == std::vector<u::InstrumentItem>{{true, 2}, {false, 1}, {false, 3}});
    CHECK(rows[4].items.size() == 8);
    CHECK(u::instrument_row_sizes(rows) == std::vector<std::size_t>{2, 3, 3, 2, 8});
    CHECK(u::instrument_order(rows).size() == 18);

    // A group the app doesn't know (a newer pack's), and a built-in one
    // without a group: rows of their own after the five.
    auto more = pack;
    more.push_back({"THEREMIN", "Electronic", "INSTRUMENTS 1.0", 0, 14});
    auto lib2 = lib;
    lib2.push_back(sound("ODD ONE", u::SoundFamily::instruments));
    const auto rows2 = u::instrument_rows(lib2, more);
    REQUIRE(rows2.size() == 7);
    CHECK(rows2[5].title == "ELECTRONIC");
    CHECK(rows2[5].items == std::vector<u::InstrumentItem>{{true, 14}});
    CHECK(rows2[6].title == "MORE");
    CHECK(rows2[6].items == std::vector<u::InstrumentItem>{{false, 5}});
}

TEST_CASE("instruments tab: arrows step through the tab in row order, round at the ends", "[ui][instruments]")
{
    const std::vector<u::InstrumentItem> order{{true, 0}, {true, 2}, {false, 1}, {false, 3}};
    CHECK(u::step_instrument(order, std::nullopt, 1) == u::InstrumentItem{true, 0});
    CHECK(u::step_instrument(order, std::nullopt, -1) == u::InstrumentItem{false, 3});
    CHECK(u::step_instrument(order, u::InstrumentItem{true, 2}, 1) == u::InstrumentItem{false, 1});
    CHECK(u::step_instrument(order, u::InstrumentItem{true, 2}, -1) == u::InstrumentItem{true, 0});
    CHECK(u::step_instrument(order, u::InstrumentItem{false, 3}, 1) == u::InstrumentItem{true, 0});
    CHECK(u::step_instrument(order, u::InstrumentItem{true, 0}, -1) == u::InstrumentItem{false, 3});
    // A current one not in the tab (a bass): the first / the last.
    CHECK(u::step_instrument(order, u::InstrumentItem{false, 0}, 1) == u::InstrumentItem{true, 0});
    CHECK_FALSE(u::step_instrument({}, std::nullopt, 1).has_value());
    CHECK_FALSE(u::step_instrument(order, std::nullopt, 0).has_value());
    CHECK(u::instrument_place(order, {false, 1}) == 2u);
    CHECK_FALSE(u::instrument_place(order, {false, 7}).has_value());
}

TEST_CASE("instruments tab: the pack's texts", "[ui][instruments]")
{
    // ADR 0357: not published yet, so the tab doesn't offer it.
    CHECK_FALSE(u::basic_pack_published);
    // ADR 0294: the pack is BASIC INSTRUMENTS.
    CHECK(u::pack_tile_text == "BASIC INSTRUMENTS PACK: FREE AT pun.ktu.red/3 \xc2\xb7 DROP IT HERE");
    CHECK(u::is_pack_file("C:/Downloads/pun-basic-instruments-1.0.0.punk3pack"));
    CHECK(u::is_pack_file("x.PUNK3PACK"));
    CHECK_FALSE(u::is_pack_file("x.punk3sound"));
    CHECK_FALSE(u::is_pack_file("punk3pack"));
    CHECK(u::pack_version_text("1.0.0") == "1.0");
    CHECK(u::pack_version_text("1.2.0") == "1.2");
    CHECK(u::pack_version_text("1.0.3") == "1.0.3");
    CHECK(u::pack_version_text("2") == "2");
    CHECK(u::pack_version_text("1.0") == "1.0");
    CHECK(u::pack_title_text("Instruments", "1.0.0") == "INSTRUMENTS 1.0");
    CHECK(u::pack_title_text("Basic Instruments", "1.0.0") == "BASIC INSTRUMENTS 1.0");
    CHECK(u::pack_installed_text("INSTRUMENTS", "1.0.0", 18) == "INSTRUMENTS 1.0 INSTALLED \xc2\xb7 18 SOUNDS");
    CHECK(u::pack_installed_text("BASIC INSTRUMENTS", "1.0.0", 14) ==
          "BASIC INSTRUMENTS 1.0 INSTALLED \xc2\xb7 14 SOUNDS");
    CHECK(u::pack_installed_text("INSTRUMENTS", "1", 1) == "INSTRUMENTS 1 INSTALLED \xc2\xb7 1 SOUND");
    CHECK(u::pack_installing_text("C:/d/pun-basic-instruments-1.0.0.punk3pack") ==
          "INSTALLING PUN-BASIC-INSTRUMENTS-1.0.0.PUNK3PACK...");
    CHECK(u::pack_checking_text(5, 18) == "INSTALLING PACK: CHECKED 5/18 SOUNDS");
    // Issue #349: a VOICES pack's.
    CHECK(u::voice_pack_installed_text("VOICES", "1.0.0", 2) == "VOICES 1.0 INSTALLED \xc2\xb7 2 VOICES");
    CHECK(u::voice_pack_installed_text("VOICES", "1.0.0", 1, "Ana") ==
          "VOICES 1.0 INSTALLED \xc2\xb7 1 VOICE \xc2\xb7 LICENSED TO Ana");
    CHECK(u::pack_checking_text(1, 2, true) == "INSTALLING PACK: CHECKED 1/2 VOICES");
    CHECK(u::pack_not_installed_text("A SOUND IS DAMAGED", "GRAND PIANO: A SAMPLE IS DAMAGED") ==
          "PACK NOT INSTALLED: A SOUND IS DAMAGED \xc2\xb7 GRAND PIANO: A SAMPLE IS DAMAGED");
    CHECK(u::pack_not_installed_text("NOT A PACK", "") == "PACK NOT INSTALLED: NOT A PACK");
}

TEST_CASE("instruments tab: the rows fit and read at 1280 and 1920; PAGE when they don't", "[ui][instruments]")
{
    namespace sp = u::sound_picker;
    const std::vector<std::size_t> rows{2, 3, 3, 2, 8}; // the full pack with the built-in ones
    const auto check_layout = [&](const u::SoundPickerLayout& l, int width, int height) {
        const u::Rect panel{0, 0, width, height};
        // Every item has a tile on its page, the pages cover them all.
        std::size_t shown = 0;
        for (std::size_t page = 0; page < l.pages; ++page) {
            const auto p = u::layout_instruments(width, height, rows, false, page);
            for (std::size_t i = 0; i < p.tiles.size(); ++i) {
                if (p.item_page[i] == page) {
                    REQUIRE_FALSE(p.tiles[i].empty());
                    ++shown;
                    CHECK(inside(p.tiles[i], panel));
                    CHECK(p.tiles[i].h >= sp::row_min_h);   // a hit target
                    CHECK(p.tiles[i].w >= sp::row_tile_min_w); // the name readable
                    CHECK(p.tiles[i].bottom() <= p.prev.y);
                    CHECK(p.tiles[i].y >= p.mine.bottom());
                    for (std::size_t j = i + 1; j < p.tiles.size(); ++j) {
                        if (!p.tiles[j].empty()) {
                            CHECK_FALSE(overlap(p.tiles[i], p.tiles[j]));
                        }
                    }
                } else {
                    CHECK(p.tiles[i].empty());
                }
            }
        }
        CHECK(shown == 18);
    };

    // A 1920 x 1080 window: the column 1440 wide, SOUND 652 high (the
    // bottom row at 220): every row on one line, one page.
    {
        const auto l = u::layout_instruments(1440, 652, rows, false, 0);
        CHECK(l.pages == 1);
        CHECK(l.page.empty());
        check_layout(l, 1440, 652);
        // Each row on its own line, its title at the left.
        for (std::size_t r = 0; r < rows.size(); ++r) {
            REQUIRE_FALSE(l.row_titles[r].empty());
            CHECK(l.row_titles[r].w >= 120);
        }
        CHECK(l.tiles[0].y == l.row_titles[0].y);
        CHECK(l.tiles[17].y == l.row_titles[4].y); // PERCUSSION's 8 on one line
        CHECK(l.tiles[0].h >= 80);
        CHECK(l.tiles[0].x > l.row_titles[0].right());
        // The header: INSTALL PACK... left of IMPORT..., beside SAVE SOUND.
        CHECK(l.install_pack.w == sp::install_w);
        CHECK(l.install_pack.right() < l.import_file.x);
        CHECK(l.header.right() < l.install_pack.x);
    }
    // A 1280 x 720 window with the bottom row folded: SOUND 960 x 448;
    // PERCUSSION over two lines of 4, the second on page 2 (its title again).
    {
        const auto l = u::layout_instruments(960, 448, rows, false, 0);
        check_layout(l, 960, 448);
        CHECK(l.pages == 2);
        CHECK(l.tiles[10].y == l.row_titles[4].y);
        CHECK(l.tiles[13].w >= 180);
        CHECK(l.item_page[13] == 0);
        CHECK(l.item_page[14] == 1);
        const auto p1 = u::layout_instruments(960, 448, rows, false, 1);
        CHECK(p1.tiles[14].x == l.tiles[10].x);
        CHECK_FALSE(p1.row_titles[4].empty());
        CHECK(p1.row_titles[3].empty());
    }
    // 1280 x 720 with the bottom row at 220: SOUND 960 x 292, two lines a
    // page: PAGE in the bar, left of UNDO.
    {
        const auto l = u::layout_instruments(960, 292, rows, false, 0);
        CHECK(l.pages == 3);
        CHECK(l.per_page == 2);
        REQUIRE_FALSE(l.page.empty());
        CHECK(l.page.right() < l.undo.x);
        CHECK(l.line.right() < l.page.x);
        check_layout(l, 960, 292);
        CHECK(l.item_page[0] == 0);
        CHECK(l.item_page[17] == 2);
        // PERCUSSION's title on its first line on page 2.
        const auto p2 = u::layout_instruments(960, 292, rows, false, 2);
        CHECK(p2.row_titles[0].empty());
        CHECK_FALSE(p2.row_titles[4].empty());
        // A page past the last: the last.
        const auto past = u::layout_instruments(960, 292, rows, false, 9);
        CHECK_FALSE(past.tiles[17].empty());
    }
    // Without a pack: ORGANS, CHOIR; no line kept for the wide tile (ADR 0357).
    {
        const auto l = u::layout_instruments(960, 292, {2, 2}, false, 0);
        CHECK(l.pages == 1);
        CHECK(l.pack_tile.empty());
        CHECK(l.page.empty());
        CHECK_FALSE(l.tiles[3].empty());
        CHECK_FALSE(l.install_pack.empty());
    }
    // The same with the wide tile across (basic_pack_published).
    {
        const auto l = u::layout_instruments(960, 372, {2, 2}, true, 0);
        CHECK(l.pages == 1);
        REQUIRE_FALSE(l.pack_tile.empty());
        CHECK(l.pack_tile.w == 960 - 2 * sp::pad);
        CHECK(l.pack_tile.y > l.tiles[3].y);
        CHECK(l.pack_tile.h >= sp::row_min_h);
        CHECK(l.pack_tile.bottom() <= l.prev.y);
        const auto low = u::layout_instruments(960, 292, {2, 2}, true, 0);
        CHECK(low.pages == 2);
        CHECK(low.pack_tile.empty());
        CHECK(low.pack_tile_page == 1);
        CHECK_FALSE(u::layout_instruments(960, 292, {2, 2}, true, 1).pack_tile.empty());
    }
}

TEST_CASE("instruments tab: INSTRUMENTS and INSTALL PACK... are learnable", "[ui][instruments]")
{
    const u::SoundAction tab{u::SoundActionKind::sounds_instruments, 0};
    const u::SoundAction install{u::SoundActionKind::sounds_install_pack, 0};
    CHECK(u::sound_action_name(tab) == "sound_sounds_instruments");
    CHECK(u::sound_action_name(install) == "sound_sounds_install_pack");
    CHECK(u::parse_sound_action("sound_sounds_instruments") == std::optional<u::SoundAction>(tab));
    CHECK(u::parse_sound_action("sound_sounds_install_pack") == std::optional<u::SoundAction>(install));
    const auto tab_words = u::app_action_words("sound_sounds_instruments");
    CHECK(tab_words.known);
    CHECK(tab_words.text == "SOUND IN SOUNDS INSTRUMENTS");
    const auto install_words = u::app_action_words("sound_sounds_install_pack");
    CHECK(install_words.known);
    CHECK(install_words.text == "SOUND IN SOUNDS INSTALL PACK");
}

TEST_CASE("instruments tab: a sound whose A is only a keymap is a sound to load", "[ui][instruments]")
{
    // A pack's instruments are keymaps: no sample of A's own, no oscillator.
    pun::engine::SetState s;
    s.tracks.resize(1);
    s.channels.resize(1);
    CHECK_FALSE(u::saved_sound_of("NONE", s).has_value());
    pun::engine::KeymapZone z;
    z.sample = pun::engine::Sample::make_mono(48000.0, std::vector<float>(480, 0.25f));
    s.tracks[0].a.keymap.push_back(z);
    const auto sound = u::saved_sound_of("GRAND PIANO", s);
    REQUIRE(sound.has_value());
    CHECK(sound->track.a.keymap.size() == 1);
    // B's keymap alone counts too.
    std::swap(s.tracks[0].a.keymap, s.tracks[0].b.keymap);
    CHECK(u::saved_sound_of("B", s).has_value());
}

TEST_CASE("instruments tab: the shipped library's built-in ones fill ORGANS and CHOIR", "[ui][instruments]")
{
    const auto& lib = pun::app::factory_sounds();
    const auto rows = u::instrument_rows(lib, {});
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].group == "organs");
    CHECK(rows[1].group == "choir");
    CHECK(rows[0].items.size() == 2);
    CHECK(rows[1].items.size() == 2);
}
