// SETS (issue #135, ADR 0166): the .punset file. A zip with set.json and
// samples/, written atomically; reading refuses what it can't open with a
// reason, ignores unknown fields and clamps. Platform test.

#include "support/temp_path.hpp"

#include <pun/engine/set_state.hpp>
#include <pun/platform/set_file.hpp>

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using pun::engine::SetState;
using pun::platform::SetFile;
namespace reason = pun::platform::set_reason;

namespace {

juce::File to_juce(const fs::path& p) { return juce::File(juce::String(p.wstring().c_str())); }

std::string file_bytes(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void write_bytes(const fs::path& p, const std::string& bytes)
{
    std::ofstream out(p, std::ios::binary);
    out << bytes;
}

// A zip with one entry of the given name and text.
void write_zip(const fs::path& p, const char* entry, const std::string& text)
{
    std::error_code ec;
    fs::remove(p, ec); // FileOutputStream would append
    juce::ZipFile::Builder zip;
    zip.addEntry(std::make_unique<juce::MemoryInputStream>(text.data(), text.size(), true), 0, entry,
                 juce::Time::getCurrentTime());
    juce::FileOutputStream out(to_juce(p));
    REQUIRE(out.openedOk());
    REQUIRE(zip.writeToStream(out, nullptr));
}

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("set-file");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

} // namespace

TEST_CASE("a set's tempo and metre round-trip through a .punset file", "[sets][file]")
{
    TempDir t;
    const fs::path path = t.dir / "sub folder" / "My Set.punset";
    SetState s;
    s.transport.tempo_bpm = 133.37;
    s.transport.beats_per_bar = 7;
    s.transport.beat_unit = 8;

    const auto written = SetFile::write(path, s);
    REQUIRE(written.ok);
    CHECK(written.reason.empty());
    CHECK(fs::is_regular_file(path));
    CHECK_FALSE(fs::exists(fs::path(path).concat(".tmp")));

    const auto read = SetFile::read(path);
    REQUIRE(read.state.has_value());
    CHECK(read.reason.empty());
    CHECK_THAT(read.state->transport.tempo_bpm, Catch::Matchers::WithinAbs(133.37, 1e-9));
    CHECK(read.state->transport.beats_per_bar == 7);
    CHECK(read.state->transport.beat_unit == 8);

    // The zip holds set.json, with its format, and the samples folder.
    {
        juce::ZipFile zip(to_juce(path));
        const auto* json = zip.getEntry("set.json");
        REQUIRE(json != nullptr);
        CHECK(zip.getEntry("samples/") != nullptr);
        std::unique_ptr<juce::InputStream> in(zip.createStreamForEntry(*json));
        REQUIRE(in != nullptr);
        const juce::var root = juce::JSON::parse(in->readEntireStreamAsString());
        CHECK(static_cast<int>(root["format"]) == pun::engine::set_format);
        CHECK(root["transport"].isObject());
    } // closed: Windows can't replace a file that is open

    // Saving again replaces it.
    s.transport.tempo_bpm = 90.0;
    REQUIRE(SetFile::write(path, s).ok);
    const auto again = SetFile::read(path);
    REQUIRE(again.state.has_value());
    CHECK(again.state->transport.tempo_bpm == 90.0);
}

TEST_CASE("a failed save leaves the old set file untouched", "[sets][file]")
{
    TempDir t;
    const fs::path path = t.dir / "keep.punset";
    SetState s;
    s.transport.tempo_bpm = 101.0;
    REQUIRE(SetFile::write(path, s).ok);
    const std::string before = file_bytes(path);

    // The temporary file can't be made: a folder (not empty) is in its place.
    const fs::path tmp = fs::path(path).concat(".tmp");
    fs::create_directories(tmp);
    write_bytes(tmp / "blocker", "x");

    s.transport.tempo_bpm = 202.0;
    const auto result = SetFile::write(path, s);
    CHECK_FALSE(result.ok);
    CHECK(result.reason == reason::cant_write);
    CHECK(file_bytes(path) == before);
    const auto read = SetFile::read(path);
    REQUIRE(read.state.has_value());
    CHECK(read.state->transport.tempo_bpm == 101.0);
}

TEST_CASE("a set file that can't be opened says why", "[sets][file]")
{
    TempDir t;

    SECTION("missing")
    {
        const auto r = SetFile::read(t.dir / "nothing.punset");
        CHECK_FALSE(r.state.has_value());
        CHECK(r.reason == reason::not_found);
    }
    SECTION("not a zip")
    {
        const fs::path p = t.dir / "text.punset";
        write_bytes(p, "this is not a zip file at all");
        const auto r = SetFile::read(p);
        CHECK_FALSE(r.state.has_value());
        CHECK(r.reason == reason::not_a_zip);

        write_bytes(p, "PK but broken");
        CHECK(SetFile::read(p).reason == reason::not_a_zip);
    }
    SECTION("no set.json")
    {
        const fs::path p = t.dir / "other.punset";
        write_zip(p, "readme.txt", "hello");
        const auto r = SetFile::read(p);
        CHECK_FALSE(r.state.has_value());
        CHECK(r.reason == reason::no_set_json);
    }
    SECTION("broken JSON")
    {
        const fs::path p = t.dir / "broken.punset";
        write_zip(p, "set.json", "{ \"format\": 1, \"transport\": ");
        CHECK(SetFile::read(p).reason == reason::broken_json);
        write_zip(p, "set.json", "[1, 2, 3]");
        CHECK(SetFile::read(p).reason == reason::broken_json);
        write_zip(p, "set.json", "{ \"transport\": {} }"); // no format
        CHECK(SetFile::read(p).reason == reason::broken_json);
    }
    SECTION("a newer format")
    {
        const fs::path p = t.dir / "future.punset";
        write_zip(p, "set.json", "{ \"format\": 2, \"transport\": { \"tempo_bpm\": 100 } }");
        const auto r = SetFile::read(p);
        CHECK_FALSE(r.state.has_value());
        CHECK(r.reason == reason::newer_version);
        CHECK(r.reason == "MADE BY A NEWER VERSION");
    }
}

TEST_CASE("reading a set ignores unknown fields and clamps values", "[sets][file]")
{
    const auto r = SetFile::from_json(R"({
        "format": 1,
        "comment": "anything",
        "future_section": { "x": 1 },
        "transport": { "tempo_bpm": 5000, "beats_per_bar": -3, "beat_unit": 12, "swing": 0.5 }
    })");
    REQUIRE(r.state.has_value());
    CHECK(r.state->transport.tempo_bpm == pun::engine::set_tempo_max_bpm);
    CHECK(r.state->transport.beats_per_bar == pun::engine::set_beats_per_bar_min);
    CHECK(r.state->transport.beat_unit == 8);

    // Missing sections and fields, or the wrong type, keep their defaults.
    const auto bare = SetFile::from_json(R"({ "format": 1, "transport": { "tempo_bpm": "fast" } })");
    REQUIRE(bare.state.has_value());
    CHECK(*bare.state == SetState{});
    const auto low = SetFile::from_json(R"({ "format": 1, "transport": { "tempo_bpm": 3 } })");
    REQUIRE(low.state.has_value());
    CHECK(low.state->transport.tempo_bpm == pun::engine::set_tempo_min_bpm);
}
