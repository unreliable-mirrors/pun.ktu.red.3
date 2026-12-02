// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// OPEN RECENT (issue #141, ADR 0166): the list's plain logic. Push puts a
// set on top, moves one already there (paths compared normalised, ignoring
// case), and keeps at most 8; the submenu's labels (the folder when names
// clash), missing files through the passed-in check, CLEAR LIST greyed
// when empty; the settings form round-trips, and a corrupt one is an empty
// list.

#include <pun/ui/recent_sets.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <set>
#include <string>

namespace fs = std::filesystem;
namespace u = pun::ui;

// The cases written with Windows paths (drive letters, backslashes, any case)
// run on Windows; elsewhere the POSIX case at the end stands in (issue #265).
#if defined(_WIN32)
#define WINDOWS_PATHS_ONLY() (void)0
#else
#define WINDOWS_PATHS_ONLY() SKIP("Windows paths: drive letters, backslashes, any case")
#endif

namespace {

fs::path p(const char* s) { return fs::path(s); }

} // namespace

TEST_CASE("recent sets: push puts the set on top, newest first, without duplicates, at most 8", "[sets]")
{
    WINDOWS_PATHS_ONLY();
    u::RecentSets r;
    CHECK(r.empty());
    CHECK_FALSE(r.push({})); // an empty path is ignored
    CHECK(r.push(p("C:/sets/a.punset")));
    CHECK(r.push(p("C:/sets/b.punset")));
    CHECK(r.push(p("C:/sets/c.punset")));
    REQUIRE(r.size() == 3);
    CHECK(r.paths()[0] == p("C:\\sets\\c.punset")); // normalised, preferred separators
    CHECK(r.paths()[2] == p("C:\\sets\\a.punset"));

    // Again, spelt differently: moved to the top, not added.
    CHECK(r.push(p("c:\\SETS\\.\\x\\..\\A.PUNSET")));
    REQUIRE(r.size() == 3);
    CHECK(r.paths()[0] == p("c:\\SETS\\A.PUNSET")); // the newest spelling
    CHECK(r.paths()[1] == p("C:\\sets\\c.punset"));
    CHECK(r.paths()[2] == p("C:\\sets\\b.punset"));
    CHECK_FALSE(r.push(p("c:\\SETS\\A.PUNSET"))); // already on top: unchanged

    // The cap: the oldest goes.
    for (int i = 0; i < 10; ++i) {
        // appended, not +: GCC 13 at -O3 warns falsely (-Warray-bounds) on its moves
        std::string name = "C:/sets/n";
        name += std::to_string(i);
        name += ".punset";
        (void)r.push(fs::path(name));
    }
    REQUIRE(r.size() == u::recent_sets_max);
    CHECK(r.paths()[0] == p("C:\\sets\\n9.punset"));
    CHECK(r.paths()[7] == p("C:\\sets\\n2.punset"));

    CHECK(r.clear());
    CHECK(r.empty());
    CHECK_FALSE(r.clear());
}

TEST_CASE("recent sets: the same set ignores case, separators and dots", "[sets]")
{
    WINDOWS_PATHS_ONLY();
    CHECK(u::same_set_path(p("C:/Sets/Gig.punset"), p("c:\\sets\\GIG.PUNSET")));
    CHECK(u::same_set_path(p("C:/sets/x/../gig.punset"), p("C:/sets/gig.punset")));
    CHECK_FALSE(u::same_set_path(p("C:/sets/gig.punset"), p("C:/old/gig.punset")));
    CHECK_FALSE(u::same_set_path(p("C:/sets/gig.punset"), p("C:/sets/gig2.punset")));
}

TEST_CASE("recent sets: the submenu shows names, the folder when names clash, missing files and CLEAR LIST",
          "[sets]")
{
    WINDOWS_PATHS_ONLY();
    u::RecentSets r;
    auto menu = u::recent_set_menu(r, nullptr);
    CHECK(menu.items.empty());
    CHECK_FALSE(menu.clear_enabled); // greyed when empty

    (void)r.push(p("C:/old/sets/Gig.punset"));
    (void)r.push(p("C:/live/Rehearsal.punset"));
    (void)r.push(p("C:/new/Gig.punset"));
    (void)r.push(p("D:/backup/sets/gig.punset"));
    const std::set<fs::path> gone{p("C:\\live\\Rehearsal.punset")};
    menu = u::recent_set_menu(r, [&](const fs::path& f) { return gone.count(f) == 0; });
    CHECK(menu.clear_enabled);
    REQUIRE(menu.items.size() == 4);
    // Newest first; GIG three times: the folder, or its whole path when two
    // folders are named alike.
    CHECK(menu.items[0].label == "GIG  (D:\\backup\\sets)");
    CHECK(menu.items[1].label == "GIG  (NEW)");
    CHECK(menu.items[2].label == "REHEARSAL");
    CHECK(menu.items[3].label == "GIG  (C:\\old\\sets)");
    CHECK(menu.items[2].missing);
    CHECK_FALSE(menu.items[0].missing);
    CHECK_FALSE(menu.items[1].missing);
    CHECK(menu.items[1].path == p("C:\\new\\Gig.punset"));

    // No check passed: none missing.
    for (const auto& item : u::recent_set_menu(r, nullptr).items) {
        CHECK_FALSE(item.missing);
    }
}

TEST_CASE("recent sets: the settings form round-trips; a corrupt one is an empty list", "[sets]")
{
    WINDOWS_PATHS_ONLY();
    u::RecentSets r;
    (void)r.push(p("C:/sets/a.punset"));
    (void)r.push(fs::path(u8"C:/Users/Zoë/sets/Fête.punset"));
    (void)r.push(p("C:/sets/c.punset"));
    const std::string text = u::recent_sets_text(r);
    CHECK(text.rfind(std::string(u::recent_sets_header) + "\n", 0) == 0);
    const auto back = u::parse_recent_sets(text);
    CHECK(back.paths() == r.paths());

    // Windows line ends, blank lines, duplicates and too many: cleaned up.
    std::string messy = std::string(u::recent_sets_header) + "\r\n";
    for (int i = 0; i < 12; ++i) {
        messy += "C:\\sets\\s" + std::to_string(i) + ".punset\r\n\r\n";
        if (i == 1) {
            messy += "c:/SETS/S0.punset\r\n"; // an older duplicate of the first
        }
    }
    const auto cleaned = u::parse_recent_sets(messy);
    REQUIRE(cleaned.size() == u::recent_sets_max);
    CHECK(cleaned.paths()[0] == p("C:\\sets\\s0.punset"));
    CHECK(cleaned.paths()[1] == p("C:\\sets\\s1.punset"));
    CHECK(cleaned.paths()[7] == p("C:\\sets\\s7.punset"));

    // Not the settings form: an empty list.
    CHECK(u::parse_recent_sets("").empty());
    CHECK(u::parse_recent_sets("garbage\nC:\\sets\\a.punset\n").empty());
    CHECK(u::parse_recent_sets(std::string("\x00\xff\xfe junk", 8)).empty());
    CHECK(u::parse_recent_sets("pun.ktu.red.3 recent sets 2\nC:\\sets\\a.punset\n").empty());
    // A bad line inside a good file is skipped.
    const auto partly = u::parse_recent_sets(std::string(u::recent_sets_header) + "\n\xff\xfe\nC:\\sets\\a.punset\n");
    REQUIRE(partly.size() == 1);
    CHECK(partly.paths()[0] == p("C:\\sets\\a.punset"));
}

TEST_CASE("recent sets: POSIX paths are normalised, newest first, at most 8, labelled and round-trip", "[sets]")
{
#if defined(_WIN32)
    SKIP("POSIX paths (the cases above are Windows')");
#else
    u::RecentSets r;
    CHECK(r.push(p("/home/me/sets/a.punset")));
    CHECK(r.push(p("/home/me/sets/b.punset")));
    // Again, spelt differently: moved to the top, not added.
    CHECK(r.push(p("/home/me/sets/./x/../a.punset")));
    REQUIRE(r.size() == 2);
    CHECK(r.paths()[0] == p("/home/me/sets/a.punset"));
    CHECK(r.paths()[1] == p("/home/me/sets/b.punset"));
    CHECK(u::same_set_path(p("/sets/x/../gig.punset"), p("/sets/gig.punset")));
    CHECK(u::same_set_path(p("/sets/old/"), p("/sets/old")));
#if defined(__APPLE__)
    CHECK(u::same_set_path(p("/sets/Gig.punset"), p("/sets/gig.punset"))); // the Mac's file system ignores case
#else
    CHECK_FALSE(u::same_set_path(p("/sets/Gig.punset"), p("/sets/gig.punset"))); // Linux's doesn't
#endif

    // Names clash: the folder, or the whole path when the folders do too.
    (void)r.push(p("/old/sets/Gig.punset"));
    (void)r.push(p("/new/Gig.punset"));
    (void)r.push(p("/backup/sets/Gig.punset"));
    const auto menu = u::recent_set_menu(r, nullptr);
    REQUIRE(menu.items.size() == 5);
    CHECK(menu.items[0].label == "GIG  (/backup/sets)");
    CHECK(menu.items[1].label == "GIG  (NEW)");
    CHECK(menu.items[2].label == "GIG  (/old/sets)");

    // The settings form round-trips, a name outside ASCII included.
    (void)r.push(fs::path(u8"/home/Zoë/sets/Fête.punset"));
    const auto back = u::parse_recent_sets(u::recent_sets_text(r));
    CHECK(back.paths() == r.paths());
    CHECK(back.paths()[0] == fs::path(u8"/home/Zoë/sets/Fête.punset"));

    // The cap: the oldest goes.
    for (int i = 0; i < 10; ++i) {
        std::string name = "/sets/n"; // appended, not +: see the first case
        name += std::to_string(i);
        name += ".punset";
        (void)r.push(fs::path(name));
    }
    REQUIRE(r.size() == u::recent_sets_max);
    CHECK(r.paths()[0] == p("/sets/n9.punset"));
    CHECK(r.paths()[7] == p("/sets/n2.punset"));
#endif
}
