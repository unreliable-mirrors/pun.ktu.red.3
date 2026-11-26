// SETS (issue #140, ADR 0166): the set file's thread, and the TRACKS row in
// the set file. Writes and reads run on SetIo's own thread in the order
// asked; take_done() hands them back; the destructor finishes what was
// asked. The row round-trips and is clamped. Platform test.

#include "support/temp_path.hpp"

#include <pun/engine/set_state.hpp>
#include <pun/platform/set_file.hpp>
#include <pun/platform/set_io.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using pun::engine::SetState;
using pun::platform::SetFile;
using pun::platform::SetIo;
namespace reason = pun::platform::set_reason;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("set-io");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

} // namespace

TEST_CASE("the set thread writes and reads sets in the order asked, off the caller's thread", "[sets][file]")
{
    TempDir t;
    const fs::path path = t.dir / "A Set.punset";
    std::atomic<int> wakes{0};
    std::atomic<std::thread::id> woke_on{};
    {
        SetIo io([&] {
            woke_on = std::this_thread::get_id();
            ++wakes;
        });
        SetState s;
        s.transport.tempo_bpm = 101.5;
        const auto w = io.write(path, s);
        const auto r = io.read(path);
        const auto missing = io.read(t.dir / "nope.punset");
        CHECK(w == 1);
        CHECK(r == 2);
        CHECK(missing == 3);
        REQUIRE(io.wait_idle(std::chrono::seconds(10)));
        CHECK(io.outstanding() == 3); // done, not yet taken
        const auto done = io.take_done();
        REQUIRE(done.size() == 3);
        CHECK(io.outstanding() == 0);
        CHECK(done[0].ticket == w);
        CHECK(done[0].kind == SetIo::Kind::write);
        CHECK(done[0].written.ok);
        CHECK(done[0].path == path);
        CHECK(done[1].kind == SetIo::Kind::read);
        REQUIRE(done[1].read.state.has_value());
        CHECK(done[1].read.state->transport.tempo_bpm == 101.5);
        CHECK_FALSE(done[2].read.state.has_value());
        CHECK(done[2].read.reason == reason::not_found);
        CHECK(io.take_done().empty());
        CHECK(wakes == 3);
        CHECK(woke_on.load() != std::this_thread::get_id());
    }
}

TEST_CASE("the set thread finishes the saves asked for before it goes", "[sets][file]")
{
    TempDir t;
    {
        SetIo io;
        for (int i = 0; i < 4; ++i) {
            SetState s;
            s.transport.tempo_bpm = 100.0 + i;
            (void)io.write(t.dir / ("set " + std::to_string(i) + ".punset"), s);
        }
    } // destroyed at once: the writes still happen
    for (int i = 0; i < 4; ++i) {
        const auto r = SetFile::read(t.dir / ("set " + std::to_string(i) + ".punset"));
        REQUIRE(r.state.has_value());
        CHECK(r.state->transport.tempo_bpm == 100.0 + i);
    }
}

TEST_CASE("the TRACKS row's names, colours and order round-trip through a set file", "[sets][file]")
{
    TempDir t;
    const fs::path path = t.dir / "row.punset";
    SetState s;
    s.row.present = true;
    s.row.tracks = {{3, "KICK", 2}, {0, "", 0}, {7, "B\xc3\x84SS \xe2\x97\x8f", 5}};
    REQUIRE(SetFile::write(path, s).ok);
    const auto r = SetFile::read(path);
    REQUIRE(r.state.has_value());
    CHECK(r.state->row == s.row);
    CHECK(*r.state == s);

    // No row written for a state without one (an engine capture), and none read.
    SetState none;
    const auto json = SetFile::to_json(none);
    CHECK(json.find("\"row\"") == std::string::npos);
    const auto back = SetFile::from_json(json);
    REQUIRE(back.state.has_value());
    CHECK_FALSE(back.state->row.present);
}

TEST_CASE("reading the TRACKS row skips broken entries and clamps the rest", "[sets][file]")
{
    const std::string long_name(80, 'X');
    const std::string json = R"({ "format": 1, "row": { "tracks": [
        { "track": 2, "name": "A", "colour": 3 },
        { "track": 0, "name": "zero" },
        { "track": "x" },
        7,
        { "track": 2, "name": "again" },
        { "track": 300 },
        { "track": 5, "name": ")" + long_name + R"(", "colour": 999 },
        { "track": 6 } ] } })";
    const auto r = SetFile::from_json(json);
    REQUIRE(r.state.has_value());
    const auto& row = r.state->row;
    CHECK(row.present);
    REQUIRE(row.tracks.size() == 3);
    CHECK(row.tracks[0] == pun::engine::SetRowTrack{1, "A", 3});
    CHECK(row.tracks[1].track == 4);
    CHECK(row.tracks[1].name.size() == pun::engine::set_row_name_max);
    CHECK(row.tracks[1].colour == 255);
    CHECK(row.tracks[2] == pun::engine::SetRowTrack{5, "", 0});

    // A row with no list is present and empty; a row that isn't an object is absent.
    const auto empty = SetFile::from_json(R"({ "format": 1, "row": {} })");
    REQUIRE(empty.state.has_value());
    CHECK(empty.state->row.present);
    CHECK(empty.state->row.tracks.empty());
    const auto odd = SetFile::from_json(R"({ "format": 1, "row": 5 })");
    REQUIRE(odd.state.has_value());
    CHECK_FALSE(odd.state->row.present);
}
