// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// make_speech_data's dictionaries are the same bytes every run (issue #429):
// eSpeak NG's compiler put rule groups of the same name in the order of their
// heap addresses (cmake/patches/espeak-ng/0003), so bn_dict, fa_dict and
// ur_dict, whose rules files open a group twice, came out in another order
// from one run to the next; the VOICES packs pin each file's SHA-256 (ADR
// 0453). The tool is run three times here (each a process of its own, as the
// build runs it), and each run's folders are compared with the others and
// with the build's own (PUN_TEST_ESPEAK_PACKS).

#include "support/temp_path.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::string read_bytes(const fs::path& path)
{
    std::ifstream file(path, std::ios::binary);
    REQUIRE(file);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

std::string quoted(const fs::path& path)
{
    return "\"" + path.string() + "\"";
}

// make_speech_data --folders, into <dir>/out; its output into <dir>/log.txt.
void make_folders(const fs::path& dir, const std::vector<std::string>& codes)
{
    fs::create_directories(dir);
    std::string command = quoted(PUN_TEST_MAKE_SPEECH_DATA) + " --folders " + quoted(PUN_TEST_ESPEAK_SOURCE) + " "
                        + quoted(dir / "work") + " " + quoted(dir / "out");
    for (const std::string& code : codes)
        command += " " + code;
    command += " > " + quoted(dir / "log.txt");
#ifdef _WIN32
    command = "\"" + command + "\""; // cmd /c takes off the outer quotes
#endif
    INFO(command);
    REQUIRE(std::system(command.c_str()) == 0);
}

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("speech-dictionary-bytes");
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

} // namespace

TEST_CASE("speech packs: make_speech_data writes the same dictionary bytes every run", "[speech][packs]")
{
    const TempDir tmp;
    const fs::path& dir = tmp.dir;
    const std::vector<std::string> codes = {"bn", "fa", "ur"};
    constexpr int runs = 3;
    for (int run = 0; run < runs; ++run)
        make_folders(dir / std::to_string(run), codes);

    for (const std::string& code : codes) {
        const std::string folder = "espeak-" + code;
        for (const std::string& file : {code + "_dict", code + "_lang", std::string("stamp"), std::string("NOTICE.txt")}) {
            INFO(folder << "/" << file);
            const std::string built = read_bytes(fs::path(PUN_TEST_ESPEAK_PACKS) / folder / file);
            CHECK_FALSE(built.empty());
            for (int run = 0; run < runs; ++run) {
                INFO("run " << run);
                CHECK(read_bytes(dir / std::to_string(run) / "out" / folder / file) == built);
            }
        }
    }
}
