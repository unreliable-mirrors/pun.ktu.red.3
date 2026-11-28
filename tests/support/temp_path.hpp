// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A fresh path in the system temp folder for one test (issue #66). CTest
// runs tests in parallel, each test case in its own process, so a name has
// to be unique across processes, not just within one: a random number drawn
// once per process plus a per-process counter. The path is not created.

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <random>
#include <string>
#include <string_view>

namespace pun::test {

inline std::filesystem::path unique_temp_path(std::string_view prefix, std::string_view suffix = {})
{
    static const std::uint64_t process_tag = [] {
        std::random_device rd;
        return (static_cast<std::uint64_t>(rd()) << 32) ^ rd();
    }();
    static std::atomic<int> n{0};
    std::string name(prefix);
    name += "-" + std::to_string(process_tag) + "-" + std::to_string(n++);
    name += suffix;
    return std::filesystem::temp_directory_path() / name;
}

} // namespace pun::test
