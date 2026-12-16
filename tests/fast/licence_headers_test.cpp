// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Licence headers (issue #207, ADR 0241): every source file of ours starts
// with the SPDX line, so a new file can't be committed without it. Scans the
// repo's own folders on disk (PUN_REPO_ROOT, the project's source dir).
//
// Ours: engine/, platform/, speech/, app/, tests/, tools/, scripts/, cmake/ and the root
// CMakeLists.txt; C++ sources and headers, CMake files, PowerShell scripts
// and .in templates. Not ours: cmake/patches/ (upstream's), build output and
// fetched or local third-party code (build/, _deps/, external/, and
// third_party/, copied with its own licence: speech/third_party/), hidden
// folders. JSON can't hold a comment; Markdown, data and binary assets aren't
// source files.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace fs = std::filesystem;

constexpr std::string_view spdx_line = "SPDX-License-Identifier: AGPL-3.0-only";

bool is_source_file(const fs::path& path)
{
    if (path.filename() == "CMakeLists.txt")
        return true;
    constexpr std::array<std::string_view, 6> extensions{".cpp", ".hpp", ".h", ".cmake", ".ps1", ".in"};
    const std::string extension = path.extension().string();
    return std::find(extensions.begin(), extensions.end(), extension) != extensions.end();
}

bool is_skipped_folder(const fs::path& folder, const fs::path& root)
{
    const std::string name = folder.filename().string();
    if (name.empty() || name.front() == '.')
        return true;
    if (name == "build" || name == "_deps" || name == "external" || name == "third_party")
        return true;
    return folder.lexically_relative(root) == fs::path("cmake") / "patches";
}

// The header is the file's first lines: look in its first few hundred bytes.
bool starts_with_spdx(const fs::path& path)
{
    std::ifstream file(path, std::ios::binary);
    std::string head(512, '\0');
    file.read(head.data(), static_cast<std::streamsize>(head.size()));
    head.resize(static_cast<std::size_t>(file.gcount()));
    return head.find(spdx_line) != std::string::npos;
}

std::vector<fs::path> source_files(const fs::path& root)
{
    std::vector<fs::path> files;
    if (fs::is_regular_file(root / "CMakeLists.txt"))
        files.push_back(root / "CMakeLists.txt");
    for (const char* top : {"engine", "platform", "speech", "app", "tests", "tools", "scripts", "cmake"}) {
        const fs::path folder = root / top;
        if (!fs::is_directory(folder))
            continue;
        for (auto it = fs::recursive_directory_iterator(folder); it != fs::recursive_directory_iterator(); ++it) {
            if (it->is_directory()) {
                if (is_skipped_folder(it->path(), root))
                    it.disable_recursion_pending();
                continue;
            }
            if (it->is_regular_file() && is_source_file(it->path()))
                files.push_back(it->path());
        }
    }
    return files;
}

} // namespace

TEST_CASE("every source file starts with the SPDX licence line", "[licence]")
{
    const fs::path root{PUN_REPO_ROOT};
    REQUIRE(fs::is_directory(root / "engine"));

    const std::vector<fs::path> files = source_files(root);
    // A sanity floor: the scan found the tree, not an empty folder.
    REQUIRE(files.size() > 500);

    std::string missing;
    for (const fs::path& file : files) {
        if (!starts_with_spdx(file))
            missing += "  " + file.lexically_relative(root).generic_string() + "\n";
    }
    INFO("Files without the line \"// SPDX-License-Identifier: AGPL-3.0-only\" "
         "(or \"# ...\") at the top, followed by \"Copyright (C) 2026 unreliable-mirrors\" (ADR 0241):\n"
         << missing);
    CHECK(missing.empty());
}

TEST_CASE("the licence scan skips upstream patches and build output", "[licence]")
{
    const fs::path root{PUN_REPO_ROOT};
    CHECK(is_skipped_folder(root / "cmake" / "patches", root));
    CHECK(is_skipped_folder(root / "app" / "build", root));
    CHECK(is_skipped_folder(root / "tests" / "_deps", root));
    CHECK(is_skipped_folder(root / "platform" / ".cache", root));
    CHECK(is_skipped_folder(root / "speech" / "third_party", root));
    CHECK_FALSE(is_skipped_folder(root / "cmake", root));
    CHECK_FALSE(is_skipped_folder(root / "engine" / "src", root));
    CHECK(is_source_file("CMakeLists.txt"));
    CHECK(is_source_file("x.hpp"));
    CHECK(is_source_file("version.rc.in"));
    CHECK_FALSE(is_source_file("full.json"));
    CHECK_FALSE(is_source_file("README.md"));
}
