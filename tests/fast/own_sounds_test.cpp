// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Your own sounds in the SOUNDS... picker's MINE tab (issue #195, ADR 0223):
// the folder's subfolders are the categories, the .punk3sound files in them
// the sounds (listed by name; a file that isn't a zip is known broken at
// once); ALL and a category; taps, ◀ ▶ round the category past broken ones;
// rename and delete as file operations; a refresh keeps what it can; the
// empty folder's hint; pages of tiles; MINE's layout.

#include "support/temp_path.hpp"

#include <pun/ui/factory_sounds.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/own_sounds.hpp>
#include <pun/ui/sound_in.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace u = pun::ui;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("own-sounds");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

// A file that starts as a zip does (the listing reads no further).
void zip_like(const fs::path& p)
{
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary);
    out.write("PK\x03\x04 rest", 9);
}

void junk(const fs::path& p)
{
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary);
    out << "not a zip at all";
}

std::vector<std::string> names(const u::OwnSounds& own, const std::vector<std::size_t>& list)
{
    std::vector<std::string> out;
    for (const auto i : list) {
        out.push_back(own.listing().sounds[i].name);
    }
    return out;
}

} // namespace

TEST_CASE("own sounds: categories are the subfolders, sounds listed by name, a non-zip known broken",
          "[ui][sounds][mine]")
{
    TempDir t;
    zip_like(t.dir / "BASSES" / "DEEP.punk3sound");
    zip_like(t.dir / "BASSES" / "Aardvark.punk3sound"); // shown upper case
    zip_like(t.dir / "PADS" / "GLASS.PUNK3SOUND");      // any case of the extension
    junk(t.dir / "PADS" / "BROKEN.punk3sound");
    junk(t.dir / "PADS" / "notes.txt");                 // not a sound
    zip_like(t.dir / "LOOSE.punk3sound");               // not in a category: not listed
    fs::create_directories(t.dir / "EMPTY");

    const auto l = u::list_own_sounds(t.dir);
    CHECK(l.folder == t.dir);
    CHECK(l.categories == std::vector<std::string>{"BASSES", "EMPTY", "PADS"});
    REQUIRE(l.sounds.size() == 4);
    CHECK(l.sounds[0].name == "AARDVARK");
    CHECK(l.sounds[0].category == "BASSES");
    CHECK(l.sounds[0].path == t.dir / "BASSES" / "Aardvark.punk3sound");
    CHECK(l.sounds[1].name == "DEEP");
    CHECK(l.sounds[2].name == "BROKEN");
    CHECK(l.sounds[2].category == "PADS");
    CHECK(l.sounds[2].broken());
    CHECK(l.sounds[2].reason == "NOT A ZIP");
    CHECK(l.sounds[3].name == "GLASS");
    for (const std::size_t i : {0u, 1u, 3u}) {
        CHECK_FALSE(l.sounds[i].broken()); // read only when loaded
    }

    // No folder, an empty one: nothing, and the hint.
    CHECK(u::list_own_sounds(t.dir / "missing").sounds.empty());
    CHECK(u::list_own_sounds(t.dir / "missing").categories.empty());
    CHECK(u::list_own_sounds(t.dir / "EMPTY").sounds.empty());
    u::OwnSounds none;
    none.set_listing(u::list_own_sounds(t.dir / "missing"));
    CHECK(none.empty());
    CHECK(none.shown().empty());
    CHECK_FALSE(none.step(1).has_value());
    CHECK(u::own_sounds_empty_hint == "SAVE SOUND IN SHAPE TO ADD YOURS");
}

TEST_CASE("own sounds: ALL and a category, taps, steps round the category past broken ones",
          "[ui][sounds][mine]")
{
    TempDir t;
    zip_like(t.dir / "BASSES" / "DEEP.punk3sound");
    zip_like(t.dir / "BASSES" / "LOW.punk3sound");
    junk(t.dir / "PADS" / "BROKEN.punk3sound");
    zip_like(t.dir / "PADS" / "GLASS.punk3sound");
    zip_like(t.dir / "PADS" / "HAZE.punk3sound");

    u::OwnSounds own;
    own.set_listing(u::list_own_sounds(t.dir));
    CHECK_FALSE(own.empty());
    CHECK_FALSE(own.category().has_value()); // ALL
    CHECK(names(own, own.shown()) == std::vector<std::string>{"DEEP", "LOW", "BROKEN", "GLASS", "HAZE"});
    CHECK_FALSE(own.chosen().has_value());

    // ▶ with none chosen: the first; ◀: the last.
    CHECK(own.step(1) == std::size_t{0});
    own.show_category(std::nullopt);
    u::OwnSounds fresh;
    fresh.set_listing(own.listing());
    CHECK(fresh.step(-1) == std::size_t{4});

    // PADS: its three; a tap on the broken one chooses it but gives nothing to load.
    own.show_category(1);
    CHECK(own.category() == std::size_t{1});
    CHECK(names(own, own.shown()) == std::vector<std::string>{"BROKEN", "GLASS", "HAZE"});
    CHECK_FALSE(own.pick(2).has_value());
    CHECK(own.chosen() == std::size_t{2});
    CHECK(own.pick(3) == std::size_t{3});
    // ▶ HAZE, ▶ round past BROKEN to GLASS; ◀ round past BROKEN to HAZE.
    CHECK(own.step(1) == std::size_t{4});
    CHECK(own.step(1) == std::size_t{3});
    CHECK(own.step(-1) == std::size_t{4});
    // A file found broken on reading: dimmed, passed over too.
    own.mark_broken(3, "A SAMPLE IS MISSING");
    CHECK(own.listing().sounds[3].reason == "A SAMPLE IS MISSING");
    CHECK_FALSE(own.pick(3).has_value());
    CHECK(own.step(1) == std::size_t{4});
    CHECK(own.step(1) == std::size_t{4}); // the only one left that loads
    own.mark_broken(4, "");
    CHECK(own.listing().sounds[4].broken());
    CHECK_FALSE(own.step(1).has_value()); // every one broken: nothing to load
    // An out-of-range category is ALL.
    own.show_category(7);
    CHECK_FALSE(own.category().has_value());
    CHECK_FALSE(own.pick(99).has_value());

    // A refresh keeps the category, the chosen sound and the reasons found.
    own.show_category(1);
    (void)own.pick(3);
    zip_like(t.dir / "PADS" / "AIR.punk3sound");
    own.set_listing(u::list_own_sounds(t.dir));
    CHECK(own.category() == std::size_t{1});
    CHECK(names(own, own.shown()) == std::vector<std::string>{"AIR", "BROKEN", "GLASS", "HAZE"});
    REQUIRE(own.chosen().has_value());
    CHECK(own.listing().sounds[*own.chosen()].name == "GLASS");
    CHECK(own.listing().sounds[*own.chosen()].reason == "A SAMPLE IS MISSING");
}

TEST_CASE("own sounds: rename and delete the files; the list follows", "[ui][sounds][mine]")
{
    TempDir t;
    zip_like(t.dir / "BASSES" / "DEEP.punk3sound");
    zip_like(t.dir / "BASSES" / "LOW.punk3sound");
    zip_like(t.dir / "PADS" / "GLASS.punk3sound");

    u::OwnSounds own;
    own.set_listing(u::list_own_sounds(t.dir));
    REQUIRE(own.pick(0) == std::size_t{0}); // BASSES/DEEP

    // Renamed: sanitised, in its own category; the list sorted again, chosen with it.
    const auto r = u::rename_own_sound(own.listing().sounds[0].path, "zz top/2");
    REQUIRE(r);
    CHECK(r.path == t.dir / "BASSES" / "ZZ TOP2.punk3sound");
    CHECK(fs::is_regular_file(r.path));
    CHECK_FALSE(fs::exists(t.dir / "BASSES" / "DEEP.punk3sound"));
    own.renamed(0, r.path);
    CHECK(names(own, own.shown()) == std::vector<std::string>{"LOW", "ZZ TOP2", "GLASS"});
    CHECK(own.chosen() == std::size_t{1});
    CHECK(own.listing().sounds[1].category == "BASSES");

    // A name taken in the category, no name, a missing file: refused, nothing moved.
    const auto taken = u::rename_own_sound(r.path, "LOW");
    CHECK_FALSE(taken);
    CHECK(taken.reason == u::own_reason::name_taken);
    CHECK(fs::is_regular_file(r.path));
    CHECK(u::rename_own_sound(r.path, "  //  ").reason == u::own_reason::no_name);
    CHECK(u::rename_own_sound(t.dir / "BASSES" / "GONE.punk3sound", "X").reason == u::own_reason::not_found);
    // The same name in another category is fine; the same name again is no change.
    CHECK(u::rename_own_sound(t.dir / "PADS" / "GLASS.punk3sound", "LOW"));
    CHECK(fs::is_regular_file(t.dir / "PADS" / "LOW.punk3sound"));
    const auto same = u::rename_own_sound(t.dir / "PADS" / "LOW.punk3sound", "low");
    CHECK(same);
    CHECK(same.path == t.dir / "PADS" / "LOW.punk3sound");

    // Deleted: the file gone, the tile gone, nothing chosen.
    const auto del = u::delete_own_sound(own.listing().sounds[1].path);
    REQUIRE(del);
    CHECK_FALSE(fs::exists(r.path));
    own.removed(1);
    CHECK(names(own, own.shown()) == std::vector<std::string>{"LOW", "GLASS"});
    CHECK_FALSE(own.chosen().has_value());
    CHECK(u::delete_own_sound(r.path).reason == u::own_reason::not_found);
    // An index before the chosen one moves it down.
    REQUIRE(own.pick(1) == std::size_t{1});
    own.removed(0);
    CHECK(own.chosen() == std::size_t{0});
    // The category stays when its last sound goes.
    CHECK(u::list_own_sounds(t.dir).categories == std::vector<std::string>{"BASSES", "PADS"});
}

TEST_CASE("own sounds: 60 sounds in pages; MINE's layout keeps big targets inside at 1280 and 1920",
          "[ui][sounds][mine]")
{
    TempDir t;
    for (int i = 0; i < 60; ++i) {
        const std::string n = (i < 10 ? "SOUND 0" : "SOUND ") + std::to_string(i);
        zip_like(t.dir / (i % 2 == 0 ? "EVEN" : "ODD") / (n + ".punk3sound"));
    }
    u::OwnSounds own;
    own.set_listing(u::list_own_sounds(t.dir));
    REQUIRE(own.shown().size() == 60);

    const auto l = u::layout_mine(960, 372, 60, 0, 2, 0);
    REQUIRE(l.per_page > 0);
    CHECK(l.per_page < 60);
    CHECK(l.pages == (60 + l.per_page - 1) / l.per_page);
    CHECK(l.tiles.size() == l.per_page);
    CHECK_FALSE(l.page.empty()); // more than one page: PAGE
    CHECK(own.pages(l.per_page) == l.pages);
    CHECK(own.on_page(l.per_page).size() == l.per_page);
    // PAGE steps round; a pick far on follows to its page.
    own.next_page(l.per_page);
    CHECK(own.page() == 1);
    CHECK(own.on_page(l.per_page).front() == l.per_page);
    for (std::size_t p = 1; p < l.pages; ++p) {
        own.next_page(l.per_page);
    }
    CHECK(own.page() == 0);
    (void)own.pick(59);
    own.follow(l.per_page);
    CHECK(own.page() == l.pages - 1);
    const auto last = own.on_page(l.per_page);
    CHECK(last.back() == 59);
    CHECK(last.size() == 60 - (l.pages - 1) * l.per_page);
    // A category: page 0 again, its 30.
    own.show_category(0);
    CHECK(own.page() == 0);
    CHECK(own.shown().size() == 30);

    // 960 x 292: SOUND at 1280 x 720 (a row of tiles still fits).
    CHECK(u::layout_mine(960, 292, 60, 0, 4, 0).per_page >= 5);
    for (const auto& [w, h] : {std::pair{960, 292}, std::pair{960, 372}, std::pair{1440, 652}}) {
        INFO(w << " x " << h);
        for (const std::size_t cats : {0u, 2u, 14u}) {
            INFO(cats << " categories");
            const auto m = u::layout_mine(w, h, 60, 0, cats, 0);
            const auto inside = [&](const u::Rect& r) {
                return r.x >= 0 && r.y >= 0 && r.right() <= w && r.bottom() <= h;
            };
            CHECK(inside(m.mine));
            CHECK(m.mine.h >= 44);
            CHECK(m.mine.x > m.tabs[u::sound_family_count - 1].right());
            REQUIRE(m.categories.size() == cats + 1);
            CHECK_FALSE(m.categories[0].empty()); // ALL
            std::vector<u::Rect> row{m.rename, m.del};
            for (const auto& c : m.categories) {
                if (!c.empty()) {
                    row.push_back(c);
                }
            }
            if (!m.more.empty()) {
                row.push_back(m.more);
            }
            if (!m.page.empty()) {
                row.push_back(m.page);
            }
            for (std::size_t i = 0; i < row.size(); ++i) {
                CHECK(inside(row[i]));
                CHECK(row[i].h >= 44);
                CHECK(row[i].w >= 88);
                CHECK(row[i].y >= m.mine.bottom());
                for (std::size_t j = 0; j < i; ++j) {
                    CHECK((row[i].x >= row[j].right() || row[j].x >= row[i].right()));
                }
            }
            if (cats == 14) {
                CHECK_FALSE(m.more.empty()); // they don't all fit
            }
            if (cats <= 2) {
                CHECK(m.more.empty());
            }
            for (const auto& tile : m.tiles) {
                CHECK(inside(tile));
                CHECK(tile.h >= 44);
                CHECK(tile.y >= m.rename.bottom());
                CHECK(tile.bottom() <= m.prev.y);
            }
            CHECK(m.tiles.size() == std::min<std::size_t>(60, m.per_page));
        }
    }
    // MORE shows the next categories.
    const auto a = u::layout_mine(960, 372, 4, 0, 14, 0);
    const auto b = u::layout_mine(960, 372, 4, 0, 14, 3);
    CHECK_FALSE(a.categories[1].empty());
    CHECK(b.categories[1].empty());
    CHECK_FALSE(b.categories[4].empty());
    // A few fit on one page, as the factory tiles do; PAGE not shown.
    const auto few = u::layout_mine(960, 372, 3, 0, 2, 0);
    CHECK(few.tiles.size() == 3);
    CHECK(few.page.empty());
    CHECK(few.pages == 1);
    // Too low for the row: left out, the bar still inside.
    const auto low = u::layout_mine(960, 212, 3, 0, 2, 0);
    CHECK(low.rename.empty());
    CHECK(low.categories[0].empty());
    CHECK(low.done.bottom() <= 212);
}

TEST_CASE("own sounds: MINE is learnable, named in the mapping table's words", "[ui][sounds][mine]")
{
    const u::SoundAction mine{u::SoundActionKind::sounds_mine, 0};
    CHECK(u::sound_action_name(mine) == "sound_sounds_mine");
    CHECK(u::parse_sound_action("sound_sounds_mine") == std::optional<u::SoundAction>(mine));
    const auto words = u::app_action_words("sound_sounds_mine");
    CHECK(words.known);
    CHECK(words.text == "SOUND IN SOUNDS MINE");
    // The picker's tab state: MINE, then a family.
    u::SoundPicker picker;
    CHECK_FALSE(picker.mine());
    picker.show_mine();
    CHECK(picker.mine());
    picker.open(0, {}, "");
    CHECK(picker.mine()); // the last tab shown
    picker.show_family(u::SoundFamily::leads);
    CHECK_FALSE(picker.mine());
    CHECK(picker.family() == u::SoundFamily::leads);
}
