// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The installed app tells Explorer once after each install that file types
// changed (issue #363). Windows only (tests/CMakeLists.txt). Nothing here
// touches the registry or sends the message; scripts/test-msi.ps1 checks both
// on GitHub's runners.

#include <pun/platform/file_types.hpp>

#include "support/temp_path.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <optional>
#include <system_error>

namespace fs = std::filesystem;
using pun::platform::FileTypes;
using pun::platform::Install;

TEST_CASE("file types: the installed app tells Explorer once after each install", "[platform]")
{
    const fs::path root = pun::test::unique_temp_path("file-types");
    const fs::path app = root / "app";
    const fs::path zip = root / "zip";
    const fs::path note = root / "file-types.txt";
    fs::create_directories(app);
    fs::create_directories(zip);
    int sent = 0;
    const auto start = [&](const std::optional<Install>& install, const fs::path& folder) {
        return pun::platform::tell_file_types(install, folder / "pun.ktu.red.3.exe", note, [&] { ++sent; });
    };
    // The installer writes the folder with a '\' at its end.
    const Install first{app / "", 133'000'000'000'000'001};
    const Install upgrade{app / "", 133'000'000'000'000'002};

    CHECK(start(std::nullopt, app) == FileTypes::not_installed);
    CHECK(start(first, zip) == FileTypes::not_installed);
    CHECK(start(Install{root / "gone", 1}, zip) == FileTypes::not_installed);
    CHECK(sent == 0);
    CHECK_FALSE(fs::exists(note));

    CHECK(start(first, app) == FileTypes::told);
    CHECK(start(first, app) == FileTypes::known);
    CHECK(sent == 1);
    CHECK(start(upgrade, app) == FileTypes::told);
    CHECK(start(upgrade, zip) == FileTypes::not_installed);
    CHECK(start(upgrade, app) == FileTypes::known);
    CHECK(sent == 2);

    std::error_code ec;
    fs::remove_all(root, ec);
}
