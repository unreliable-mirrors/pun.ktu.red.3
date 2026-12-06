// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// KEEP and RECENT CLIPS (issue #38, ADR 0043, 0056, 0073): the clip library
// (platform/clip_library.hpp). Temporary folders only, never the real app
// data.

#include "support/temp_path.hpp"

#include <pun/engine/clip_edit.hpp>
#include <pun/engine/engine.hpp>
#include <pun/platform/clip_library.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using pun::engine::ClipContents;
using pun::engine::ClipNote;
using pun::engine::Engine;
using pun::engine::LaunchQuantize;
using pun::engine::StepLength;
using pun::platform::ClipKeep;
using pun::platform::ClipLibrary;
using pun::platform::ClipLibrarySettings;
using pun::platform::LoadedClip;
using pun::platform::RecentClip;

namespace {

struct TempFolder {
    fs::path path;
    TempFolder()
    {
        path = pun::test::unique_temp_path("pun-clip-library-test");
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempFolder()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

constexpr std::int64_t t0 = 1'795'000'000'000LL; // 2026-11-18, ms since 1970

// A manual library whose clock reads `*clock` ms (bumped by the test).
ClipLibrarySettings manual(const fs::path& folder, const std::int64_t* clock)
{
    ClipLibrarySettings s;
    s.folder = folder;
    s.background = false;
    s.now = [clock] { return std::chrono::system_clock::time_point(std::chrono::milliseconds(*clock)); };
    return s;
}

ClipContents sample_clip(std::string name = "BASS \"LINE\" \xc3\xa9")
{
    ClipContents c;
    c.name = std::move(name);
    c.beats = 8;
    c.step = StepLength::sixteenth_triplet;
    c.quantize = LaunchQuantize::beat;
    c.rows = {72, 30};
    c.notes = {ClipNote{36, 0, 160, 100, false}, ClipNote{48, 160, 320, 127, true}, ClipNote{36, 3840, 80, 1, false},
               ClipNote{60, 5000, 13, 64, true}};
    return pun::engine::normalize(c);
}

std::string read_text(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void write_text(const fs::path& p, const std::string& text)
{
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << text;
}

std::size_t clip_files(const fs::path& folder)
{
    std::size_t n = 0;
    for (const auto& e : fs::directory_iterator(folder)) {
        const std::string name = e.path().filename().string();
        n += name.rfind("clip-", 0) == 0 && name.size() > 5 && name.substr(name.size() - 5) == ".json" ? 1 : 0;
    }
    return n;
}

double ms_since(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

} // namespace

TEST_CASE("clip library: the file holds everything in ClipContents, notes compact, and reads back equal",
          "[clips][library][platform]")
{
    const ClipContents c = sample_clip();
    const std::string json = pun::platform::clip_json(c, "2026-11-18T11:06:40.000Z", t0);
    CHECK(json.find("\"format\": \"pun.ktu.red.3 clip\"") != std::string::npos);
    CHECK(json.find("\"version\": 2") != std::string::npos);
    CHECK(json.find("\"beats\": 8,") != std::string::npos); // the length in beats (ADR 0323)
    CHECK(json.find("\"bars\"") == std::string::npos);
    CHECK(json.find("[48, 160, 320, 127, 1]") != std::string::npos);
    CHECK(json.find("\"step\": \"1/16T\"") != std::string::npos);
    CHECK(json.find("\"quantize\": \"beat\"") != std::string::npos);
    CHECK(json.find("\"rows\": [72, 30]") != std::string::npos);

    const auto back = pun::platform::clip_from_json(json);
    REQUIRE(back.has_value());
    CHECK(back->contents == c);
    CHECK(back->kept_at_unix_ms == t0);
    CHECK(back->kept_at == "2026-11-18T11:06:40.000Z");
    CHECK(back->hash == pun::platform::clip_contents_hash(c));

    // Every step length and quantize, and an empty clip.
    for (const auto step : {StepLength::sixteenth, StepLength::eighth, StepLength::thirty_second,
                            StepLength::eighth_triplet, StepLength::sixteenth_triplet,
                            StepLength::thirty_second_triplet, StepLength::quarter, StepLength::half,
                            StepLength::bar}) {
        for (const auto q : {LaunchQuantize::project, LaunchQuantize::bar, LaunchQuantize::beat,
                             LaunchQuantize::immediate}) {
            ClipContents e;
            e.name = "E";
            e.step = step;
            e.quantize = q;
            const auto r = pun::platform::clip_from_json(pun::platform::clip_json(e, "", 0));
            REQUIRE(r.has_value());
            CHECK(r->contents == pun::engine::normalize(e));
        }
    }

    // Another version or format, and bad notes, are refused.
    std::string v3 = json;
    v3.replace(v3.find("\"version\": 2"), 12, "\"version\": 3");
    CHECK_FALSE(pun::platform::clip_from_json(v3).has_value());
    std::string bad = json;
    bad.replace(bad.find("[48, 160, 320, 127, 1]"), 22, "[48, 160, 320, 128, 1]");
    CHECK_FALSE(pun::platform::clip_from_json(bad).has_value());
    CHECK_FALSE(pun::platform::clip_from_json("{\"format\": \"pun.ktu.red.3 take\"}").has_value());
    CHECK_FALSE(pun::platform::clip_from_json("not json").has_value());
    CHECK(pun::platform::clip_contents_hash(c) != pun::platform::clip_contents_hash(sample_clip("OTHER")));
}

TEST_CASE("clip library: a kept clip is at the top, survives a restart, and loads as a new clip with no history",
          "[clips][library][platform]")
{
    TempFolder folder;
    const fs::path library_folder = folder.path / "recent-clips"; // made at the first keep
    std::int64_t clock = t0;
    const ClipContents c = sample_clip();
    {
        ClipLibrary library(manual(library_folder, &clock));
        REQUIRE(library.process());
        CHECK(library.size() == 0);
        CHECK(library.last_open().why == "NO INDEX");
        CHECK_FALSE(fs::exists(library_folder)); // not made by an open

        const auto rev = library.revision();
        std::optional<ClipKeep> heard;
        library.keep(c, [&](const ClipKeep& k) { heard = k; });
        REQUIRE(library.process());
        REQUIRE(heard.has_value());
        CHECK(heard->ok);
        CHECK_FALSE(heard->refreshed);
        CHECK(heard->describe() == "KEPT " + c.name + " (4 NOTES)");
        CHECK(library.last_keep()->file == heard->file);
        CHECK(heard->file.filename().string() == "clip-20261118-110640-000.json");
        CHECK(library.revision() > rev);
        clock += 1000;
        ClipContents other = c;
        other.name = "OTHER";
        library.keep(other);
        REQUIRE(library.process());
        const auto rows = library.entries();
        REQUIRE(rows.size() == 2);
        CHECK(rows[0].name == "OTHER"); // newest first
        CHECK(rows[1].name == c.name);
        CHECK(rows[1].beats == 8);
        CHECK(rows[1].notes == 4);
        CHECK(rows[1].kept_at_unix_ms == t0);
        CHECK(fs::exists(library.index_path()));
        for (const auto& e : fs::directory_iterator(library_folder)) {
            CHECK(e.path().extension() != ".part");
        }
    }

    // A restart: from the index, no clip file read.
    ClipLibrary library(manual(library_folder, &clock));
    REQUIRE(library.process());
    CHECK(library.last_open().index_found);
    CHECK(library.last_open().files_read == 0);
    CHECK_FALSE(library.last_open().index_written);
    const auto rows = library.entries();
    REQUIRE(rows.size() == 2);
    CHECK(rows[1].name == c.name);

    std::optional<LoadedClip> loaded;
    library.load(rows[1], [&](const LoadedClip& l) { loaded = l; });
    REQUIRE(library.process());
    REQUIRE(loaded.has_value());
    REQUIRE(loaded->ok);
    CHECK(loaded->contents == c);

    // Into the engine: a new clip with a new id, fresh undo history.
    Engine engine;
    const auto first = engine.clip_store().create(sample_clip("EXISTING"));
    REQUIRE(engine.edit_clip(first, pun::engine::ClipEdit::transpose_by(1)).status ==
            pun::engine::ClipEditStatus::done);
    const auto id = pun::platform::add_kept_clip(engine, *loaded);
    REQUIRE(id != pun::engine::no_clip);
    CHECK(id != first);
    REQUIRE(engine.clip_store().get(id) != nullptr);
    CHECK(engine.clip_store().get(id)->contents() == c);
    CHECK(engine.clip_store().get(id)->version() == 1);
    CHECK(engine.clip_history().undo_count(id) == 0);
    CHECK(engine.clip_history().redo_count(id) == 0);
    const auto again = pun::platform::add_kept_clip(engine, *loaded);
    CHECK(again != id); // loading twice: two clips

    // A missing file fails with its reason.
    fs::remove(rows[1].file);
    const LoadedClip gone = pun::platform::load_kept_clip(rows[1]);
    CHECK_FALSE(gone.ok);
    CHECK(gone.error.rfind("CLIP MISSING", 0) == 0);
    CHECK(pun::platform::add_kept_clip(engine, gone) == pun::engine::no_clip);
}

TEST_CASE("clip library: KEEP twice unchanged refreshes the time; changed makes a new entry",
          "[clips][library][platform]")
{
    TempFolder folder;
    std::int64_t clock = t0;
    ClipLibrary library(manual(folder.path, &clock));
    const ClipContents a = sample_clip("A");
    const ClipContents b = sample_clip("B");
    library.keep(a);
    REQUIRE(library.process());
    clock += 1000;
    library.keep(b);
    REQUIRE(library.process());
    REQUIRE(library.size() == 2);
    const fs::path a_file = library.entries()[1].file;

    clock += 1000;
    library.keep(a); // unchanged: no new file, a moves to the top
    REQUIRE(library.process());
    REQUIRE(library.last_keep()->ok);
    CHECK(library.last_keep()->refreshed);
    CHECK(library.last_keep()->file == a_file);
    CHECK(library.last_keep()->describe() == "KEPT A AGAIN (UNCHANGED)");
    CHECK(clip_files(folder.path) == 2);
    auto rows = library.entries();
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].name == "A");
    CHECK(rows[0].kept_at_unix_ms == t0 + 2000);
    CHECK(pun::platform::clip_from_json(read_text(a_file))->kept_at_unix_ms == t0 + 2000);

    clock += 1000;
    ClipContents changed = a;
    changed.notes[0].velocity = 90;
    library.keep(changed); // changed: a new entry; the old one stays
    REQUIRE(library.process());
    CHECK_FALSE(library.last_keep()->refreshed);
    CHECK(library.last_keep()->file != a_file);
    CHECK(clip_files(folder.path) == 3);
    rows = library.entries();
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].kept_at_unix_ms == t0 + 3000);
    CHECK(rows[1].name == "A");

    // Same millisecond: the later keep a millisecond on, at the top.
    ClipContents c = a;
    c.beats = 16;
    library.keep(c);
    REQUIRE(library.process());
    CHECK(library.last_keep()->file.filename().string().find("-001.json") != std::string::npos);
    CHECK(library.entries().front().kept_at_unix_ms == t0 + 3001);
    CHECK(library.entries().front().beats == 16);

    // The refresh is seen after a restart too (the index and the file agree).
    ClipLibrary reopened(manual(folder.path, &clock));
    REQUIRE(reopened.process());
    CHECK(reopened.last_open().files_read == 0);
    REQUIRE(reopened.size() == 4);
}

TEST_CASE("clip library: a missing or corrupt index is rebuilt; broken and gone files are handled",
          "[clips][library][platform]")
{
    TempFolder folder;
    std::int64_t clock = t0;
    {
        ClipLibrary library(manual(folder.path, &clock));
        for (int i = 0; i < 5; ++i) {
            library.keep(sample_clip("C" + std::to_string(i)));
            REQUIRE(library.process());
            clock += 1000;
        }
        REQUIRE(library.size() == 5);
    }
    const fs::path index = folder.path / ClipLibrary::index_file_name;
    const std::string good = read_text(index);

    const auto reopen = [&](const char* why) {
        ClipLibrary library(manual(folder.path, &clock));
        REQUIRE(library.process());
        const auto open = library.last_open();
        CHECK(open.rebuilt);
        CHECK(open.why == why);
        CHECK(open.files_read == 5);
        CHECK(open.index_written);
        CHECK(library.size() == 5);
        CHECK(library.entries().front().name == "C4");
        CHECK(read_text(index) == good); // rebuilt byte for byte
    };
    fs::remove(index);
    reopen("NO INDEX");
    write_text(index, "\x01\x02 garbage {{{");
    reopen("INDEX BROKEN: NOT JSON");
    write_text(index, good.substr(0, good.size() / 2)); // cut off
    reopen("INDEX BROKEN: NOT JSON");
    {
        std::string other = good;
        other.replace(other.find("recent clips"), 12, "recent sound");
        write_text(index, other);
    }
    reopen("INDEX BROKEN: WRONG FORMAT");
    {
        std::string bad = good;
        bad.replace(bad.find("\"beats\": 8"), 10, "\"beats\": 0");
        write_text(index, bad);
    }
    reopen("INDEX BROKEN: BAD ENTRY");

    // A broken clip file is skipped; a gone one dropped; a foreign file ignored.
    std::vector<fs::path> files;
    {
        ClipLibrary library(manual(folder.path, &clock));
        REQUIRE(library.process());
        for (const auto& r : library.entries()) {
            files.push_back(r.file);
        }
    }
    write_text(files[0], "{ broken");
    fs::remove(files[1]);
    write_text(folder.path / "notes.txt", "not a clip");
    ClipLibrary library(manual(folder.path, &clock));
    REQUIRE(library.process());
    CHECK_FALSE(library.last_open().rebuilt);
    CHECK(library.last_open().files_read == 1);
    CHECK(library.last_open().files_skipped == 1);
    CHECK(library.size() == 3);
    CHECK(library.entries().front().name == "C2");
    const LoadedClip broken = pun::platform::load_kept_clip(RecentClip{"C4", files[0]});
    CHECK_FALSE(broken.ok);
    CHECK(broken.error.rfind("BROKEN CLIP", 0) == 0);
}

TEST_CASE("clip library: the worker thread keeps and loads", "[clips][library][platform]")
{
    TempFolder folder;
    ClipLibrarySettings s;
    s.folder = folder.path;
    ClipLibrary library(s);
    library.keep(sample_clip());
    REQUIRE(library.wait_until_idle(std::chrono::milliseconds(5000)));
    REQUIRE(library.size() == 1);
    std::atomic<bool> ok{false};
    library.load(library.entries().front(), [&](const LoadedClip& l) { ok = l.ok && l.contents == sample_clip(); });
    REQUIRE(library.wait_until_idle(std::chrono::milliseconds(5000)));
    CHECK(ok.load());
}

TEST_CASE("clip library: 1000 clips open in under 500 ms from the index, 3 s rebuilt from the files",
          "[clips][library][platform]")
{
    TempFolder folder;
    constexpr int count = 1000;
    std::int64_t clock = t0;
    // The files as KEEP writes them (written here directly: keeping them one
    // by one rewrites the index each time, which is not what is measured).
    for (int i = 0; i < count; ++i) {
        ClipContents c = sample_clip("CLIP " + std::to_string(i));
        for (std::uint32_t n = 0; n < 32; ++n) { // 36 notes each
            c.notes.push_back(ClipNote{static_cast<std::uint8_t>(40 + n % 24), n * 240u, 120, 100, n % 4 == 0});
        }
        char name[40];
        std::snprintf(name, sizeof name, "clip-%06d.json", i);
        write_text(folder.path / name, pun::platform::clip_json(pun::engine::normalize(c), "", t0 + i * 1000LL));
    }
    clock = t0 + count * 1000LL;

    auto start = std::chrono::steady_clock::now();
    std::optional<ClipLibrary> library(std::in_place, manual(folder.path, &clock));
    REQUIRE(library->process());
    const double rebuild_ms = ms_since(start);
    CHECK(library->last_open().rebuilt);
    CHECK(library->last_open().files_read == count);
    REQUIRE(library->size() == count);

    double index_ms = 1e9;
    for (int run = 0; run < 3; ++run) { // the best of three
        library.reset();
        start = std::chrono::steady_clock::now();
        library.emplace(manual(folder.path, &clock));
        REQUIRE(library->process());
        index_ms = std::min(index_ms, ms_since(start));
        CHECK(library->last_open().index_found);
        CHECK(library->last_open().files_read == 0);
        REQUIRE(library->size() == count);
    }
    const auto rows = library->entries();
    CHECK(rows.front().name == "CLIP 999");
    CHECK(rows.back().name == "CLIP 0");

    // One more KEEP while open, and loading one.
    library->keep(sample_clip("NEW"));
    start = std::chrono::steady_clock::now();
    REQUIRE(library->process());
    const double keep_ms = ms_since(start);
    REQUIRE(library->size() == count + 1);
    start = std::chrono::steady_clock::now();
    const LoadedClip loaded = pun::platform::load_kept_clip(rows[500]);
    const double load_ms = ms_since(start);
    CHECK(loaded.ok);
    CHECK(loaded.contents.notes.size() == 36);

    std::printf("recent clips, %d clips: open from the index %.1f ms (best of 3), rebuilt from the files %.1f ms, "
                "a new keep %.1f ms, a load %.2f ms, index %.0f KB\n",
                count, index_ms, rebuild_ms, keep_ms, load_ms,
                static_cast<double>(fs::file_size(folder.path / ClipLibrary::index_file_name)) / 1024.0);
    CHECK(index_ms < 500.0);
    CHECK(rebuild_ms < 3000.0);
    CHECK(keep_ms < 500.0);
}

TEST_CASE("clip library: a version 1 file's bars read as 4 beats each; KEEP writes beats (ADR 0323)",
          "[clips][library][platform][meter]")
{
    // A 3-beat clip (a bar of 3/4) round-trips.
    ClipContents three = sample_clip("WALTZ");
    three.beats = 3;
    three = pun::engine::normalize(three);
    const std::string json = pun::platform::clip_json(three, "", t0);
    CHECK(json.find("\"beats\": 3,") != std::string::npos);
    const auto back = pun::platform::clip_from_json(json);
    REQUIRE(back.has_value());
    CHECK(back->contents == three);
    CHECK(back->contents.beats == 3);

    // Version 1, as KEEP wrote it before 3/4: "bars".
    const auto v1 = [&](const std::string& bars) {
        std::string text = pun::platform::clip_json(sample_clip(), "2026-11-18T11:06:40.000Z", t0);
        text.replace(text.find("\"version\": 2"), 12, "\"version\": 1");
        text.replace(text.find("\"beats\": 8"), 10, "\"bars\": " + bars);
        return text;
    };
    const auto old = pun::platform::clip_from_json(v1("2"));
    REQUIRE(old.has_value());
    CHECK(old->contents == sample_clip()); // 2 bars: 8 beats, the notes as they were
    CHECK(old->hash == pun::platform::clip_contents_hash(sample_clip()));
    const auto longest = pun::platform::clip_from_json(v1("64"));
    REQUIRE(longest.has_value());
    CHECK(longest->contents.beats == 256);
    CHECK_FALSE(pun::platform::clip_from_json(v1("65")).has_value()); // out of range, as before
    CHECK_FALSE(pun::platform::clip_from_json(v1("0")).has_value());
    // Version 2 with "bars" only has no length: refused.
    std::string no_beats = json;
    no_beats.replace(no_beats.find("\"beats\": 3"), 10, "\"bars\": 3");
    CHECK_FALSE(pun::platform::clip_from_json(no_beats).has_value());

    // A library folder from before: a version 1 file and a version 1 index.
    TempFolder folder;
    std::int64_t clock = t0;
    const fs::path file = folder.path / "clip-20261118-110640-000.json";
    write_text(file, v1("2"));
    write_text(folder.path / ClipLibrary::index_file_name,
               "{\n\"format\": \"pun.ktu.red.3 recent clips\",\n\"version\": 1,\n\"entries\": [\n"
               "  {\"file\": \"clip-20261118-110640-000.json\", \"file_time\": 1, \"name\": \"BASS\", \"bars\": 2, "
               "\"notes\": 4, \"kept_at\": \"\", \"kept_at_unix_ms\": 1, \"hash\": \"0000000000000000\"}\n]\n}\n");
    ClipLibrary library(manual(folder.path, &clock));
    REQUIRE(library.process());
    CHECK(library.last_open().rebuilt);
    CHECK(library.last_open().why == "INDEX BROKEN: WRONG FORMAT");
    REQUIRE(library.size() == 1);
    CHECK(library.entries().front().beats == 8);
    const LoadedClip loaded = pun::platform::load_kept_clip(library.entries().front());
    REQUIRE(loaded.ok);
    CHECK(loaded.contents == sample_clip());
    // The index is written again in beats.
    const std::string index = read_text(folder.path / ClipLibrary::index_file_name);
    CHECK(index.find("\"version\": 2") != std::string::npos);
    CHECK(index.find("\"beats\": 8") != std::string::npos);
    CHECK(index.find("\"bars\"") == std::string::npos);
}
