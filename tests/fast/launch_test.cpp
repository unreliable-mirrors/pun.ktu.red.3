// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Opening a set from outside the app (issue #341, ADR 0371): the command
// line's set file (quotes, spaces, flags mixed in, relative and absolute
// paths, a missing file) and the one-instance rule (independent test runs,
// --instance-id), and the hand-over line a second instance sends.

#include <pun/ui/launch.hpp>

#include "support/temp_path.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace u = pun::ui;

namespace {

using Args = std::vector<std::string>;

fs::path base()
{
#if defined(_WIN32)
    return fs::path(L"C:\\Users\\me\\Music");
#else
    return fs::path("/home/me/music");
#endif
}

std::string utf8(const fs::path& p)
{
    const auto u8 = p.u8string();
    return std::string(u8.begin(), u8.end());
}

// Every path exists but the ones listed.
u::FileExists all_but(std::set<fs::path> gone)
{
    return [missing = std::move(gone)](const fs::path& p) { return missing.count(p) == 0; };
}

} // namespace

TEST_CASE("launch: the command line splits on spaces; quotes group and go", "[ui][launch]")
{
    CHECK(u::split_command_line("") == Args{});
    CHECK(u::split_command_line("   ") == Args{});
    CHECK(u::split_command_line("a b  c") == Args{"a", "b", "c"});
    CHECK(u::split_command_line("\t a\tb \r\n") == Args{"a", "b"});
    // Windows paths with spaces, as Explorer passes them; backslashes stay.
    CHECK(u::split_command_line(R"("C:\My Sets\Friday Gig.punk3")") == Args{R"(C:\My Sets\Friday Gig.punk3)"});
    // POSIX paths with spaces, as JUCE quotes them on Linux and macOS.
    CHECK(u::split_command_line(R"(--utility "/home/me/My Sets/gig.punk3")")
          == Args{"--utility", "/home/me/My Sets/gig.punk3"});
    // Quotes inside an argument: the value of a flag.
    CHECK(u::split_command_line(R"(--settings="C:\a b\x.xml" set.punk3)") == Args{R"(--settings=C:\a b\x.xml)", "set.punk3"});
    CHECK(u::split_command_line(R"(a "" b)") == Args{"a", "", "b"});
    CHECK(u::split_command_line("\"unclosed quote here") == Args{"unclosed quote here"});
    // UTF-8 goes through untouched.
    CHECK(u::split_command_line("\"Fr\xC3\xBChling.punk3\"") == Args{"Fr\xC3\xBChling.punk3"});
}

TEST_CASE("launch: the first argument that isn't a flag is the set, made absolute", "[ui][launch]")
{
    const auto exists = all_but({});
    SECTION("none named")
    {
        const auto l = u::parse_launch(Args{"--utility", "--view=scenes"}, base(), exists);
        CHECK(l.set_file.empty());
        CHECK_FALSE(l.set_file_missing);
        CHECK(u::hand_over_line(l).empty());
    }
    SECTION("relative to the working directory, flags around it")
    {
        const auto l = u::parse_launch(Args{"--utility", "sets/Gig.punk3", "--view=scenes"}, base(), exists);
        CHECK(l.set_file == base() / "sets" / "Gig.punk3");
        CHECK(l.set_file.is_absolute());
        CHECK_FALSE(l.set_file_missing);
    }
    SECTION("absolute, with spaces, from one quoted line")
    {
        const fs::path file = base() / "My Sets" / "Friday Gig.punk3";
        const auto line = "--no-visuals \"" + utf8(file) + "\" --bottom=64";
        const auto l = u::parse_launch(line, fs::path("elsewhere"), exists);
        CHECK(l.set_file == file);
    }
    SECTION("an older .punset set; dots in the path are folded")
    {
        const auto l = u::parse_launch(Args{"./old/../old/set.punset"}, base(), exists);
        CHECK(l.set_file == base() / "old" / "set.punset");
    }
    SECTION("two named: the first")
    {
        const auto l = u::parse_launch(Args{"a.punk3", "b.punk3"}, base(), exists);
        CHECK(l.set_file == base() / "a.punk3");
    }
    SECTION("a flag's value is not a set")
    {
        const auto l = u::parse_launch(Args{"--import=kit.sfz", "--sets-folder=sets"}, base(), exists);
        CHECK(l.set_file.empty());
    }
}

TEST_CASE("launch: a set file that doesn't exist is flagged", "[ui][launch]")
{
    const auto l = u::parse_launch(Args{"gone.punk3"}, base(), all_but({base() / "gone.punk3"}));
    CHECK(l.set_file == base() / "gone.punk3");
    CHECK(l.set_file_missing);

    // The real check, on disk: a file and a folder.
    const fs::path dir = pun::test::unique_temp_path("launch");
    fs::create_directories(dir);
    { std::ofstream(dir / "here.punk3") << "x"; }
    CHECK_FALSE(u::parse_launch(Args{"here.punk3"}, dir).set_file_missing);
    CHECK(u::parse_launch(Args{"nothere.punk3"}, dir).set_file_missing);
    CHECK(u::parse_launch(Args{utf8(dir)}, dir).set_file_missing); // a folder isn't a set
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE("launch: test and automation runs are independent of the running app", "[ui][launch]")
{
    const auto exists = all_but({});
    // A normal start, with a set or not, or with the everyday debug flags.
    for (const auto& args : {Args{}, Args{"gig.punk3"}, Args{"--utility", "--driver=Windows Audio"},
                             Args{"--size=1280x720", "--view=scenes", "--snapshot-delay=3000"}}) {
        const auto l = u::parse_launch(args, base(), exists);
        CHECK_FALSE(l.independent);
        CHECK(l.single_instance());
        CHECK(l.group() == "pun.ktu.red.3");
    }
    // Its own settings, or a run that ends, captures or measures itself.
    for (const auto& args :
         {Args{"--settings=scratch/audio-device.xml"}, Args{"--quit-after=5"}, Args{"--snapshot=frame.png"},
          Args{"--snapshot-gl=gl.png"}, Args{"--gallery-snapshot=g.png"}, Args{"--capture-frames=out"},
          Args{"--measure-frames=4"}, Args{"gig.punk3", "--driver=none", "--settings=s.xml"}}) {
        const auto l = u::parse_launch(args, base(), exists);
        CHECK(l.independent);
        CHECK_FALSE(l.single_instance());
    }
    // --instance-id: takes part even when independent, in its own group.
    const auto l = u::parse_launch(Args{"--settings=s.xml", "--quit-after=8", "--instance-id=t41"}, base(), exists);
    CHECK(l.independent);
    CHECK(l.single_instance());
    CHECK(l.instance_id == "t41");
    CHECK(l.group() == "pun.ktu.red.3-t41");
    CHECK(u::parse_launch(Args{"--instance-id="}, base(), exists).instance_id.empty());
}

TEST_CASE("launch: the hand-over line parses back to the same set, from anywhere", "[ui][launch]")
{
    const auto exists = all_but({});
    const auto first = u::parse_launch(Args{"--utility", "My Sets/Friday Gig.punk3"}, base(), exists);
    const auto line = u::hand_over_line(first);
    CHECK_FALSE(line.empty());
    // The running app has another working directory: the path is absolute.
    const auto received = u::parse_launch(line, base() / "elsewhere", exists);
    CHECK(received.set_file == base() / "My Sets" / "Friday Gig.punk3");
    CHECK_FALSE(received.independent);
}
