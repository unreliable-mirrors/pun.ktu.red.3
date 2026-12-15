// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The log writes the home folder as ~ (issue #381, ADR 0408): Windows and
// POSIX paths, only whole folder names, and the log file itself.
// Platform test.

#include <pun/platform/home_path.hpp>

#include "support/temp_path.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <string>

using pun::platform::home_as_tilde;
using pun::platform::PathStyle;

TEST_CASE("home_as_tilde writes a Windows home as ~, any case and slash", "[home-path]")
{
    const std::string home = R"(C:\Users\ann)";
    const auto w = [&](const std::string& text) { return home_as_tilde(text, home, PathStyle::windows); };

    CHECK(w(R"(C:\Users\ann\Documents\pun.ktu.red.3\sets\a.punset)") == R"(~\Documents\pun.ktu.red.3\sets\a.punset)");
    CHECK(w("C:/Users/ann/AppData/Roaming/pun.ktu.red.3") == "~/AppData/Roaming/pun.ktu.red.3");
    CHECK(w(R"(c:\users\ANN\Music\kick.wav)") == R"(~\Music\kick.wav)");
    CHECK(w(R"(C:\Users/ann\x)") == R"(~\x)");
    CHECK(w(R"(C:\Users\ann)") == "~");
    CHECK(w(R"(opened "C:\Users\ann\a.wav" and C:\Users\ann\b.wav.)") == R"(opened "~\a.wav" and ~\b.wav.)");
    CHECK(w(R"(home is C:\Users\ann.)") == "home is ~.");
    // A home given with a trailing separator matches the same.
    CHECK(home_as_tilde(R"(C:\Users\ann\x)", R"(C:\Users\ann\)", PathStyle::windows) == R"(~\x)");
}

TEST_CASE("home_as_tilde leaves a folder that only starts with the home", "[home-path]")
{
    const std::string home = R"(C:\Users\ann)";
    const auto w = [&](const std::string& text) { return home_as_tilde(text, home, PathStyle::windows); };

    CHECK(w(R"(C:\Users\anna\Documents)") == R"(C:\Users\anna\Documents)");
    CHECK(w(R"(C:\Users\ann-b\x)") == R"(C:\Users\ann-b\x)");
    CHECK(w(R"(C:\Users\ann.smith\x)") == R"(C:\Users\ann.smith\x)");
    CHECK(w("C:\\Users\\ann\xC3\xA4\\x") == "C:\\Users\\ann\xC3\xA4\\x");
    CHECK(w(R"(D:\C:\Users\annx)") == R"(D:\C:\Users\annx)");
    // Not the start of a path: a drive letter glued to a word.
    CHECK(w(R"(XC:\Users\ann\x)") == R"(XC:\Users\ann\x)");
    CHECK(w(R"(C:\Users\anna and C:\Users\ann\b)") == R"(C:\Users\anna and ~\b)");

    const auto p = [](const std::string& text) { return home_as_tilde(text, "/home/ann", PathStyle::posix); };
    CHECK(p("/home/anna/x") == "/home/anna/x");
    CHECK(p("/mnt/home/ann/x") == "/mnt/home/ann/x");
}

TEST_CASE("home_as_tilde writes a POSIX home as ~, exactly", "[home-path]")
{
    const auto p = [](const std::string& text, const std::string& home = "/home/ann") {
        return home_as_tilde(text, home, PathStyle::posix);
    };

    CHECK(p("/home/ann/.config/pun.ktu.red.3/audio-device.xml") == "~/.config/pun.ktu.red.3/audio-device.xml");
    CHECK(p("set: /home/ann/Documents/pun.ktu.red.3/sets/a.punset (3 tracks)")
          == "set: ~/Documents/pun.ktu.red.3/sets/a.punset (3 tracks)");
    CHECK(p("/Users/ann/Library/Application Support/pun.ktu.red.3", "/Users/ann/")
          == "~/Library/Application Support/pun.ktu.red.3");
    // POSIX names are case-sensitive, and a backslash is part of a name.
    CHECK(p("/home/ANN/x") == "/home/ANN/x");
    CHECK(p("/home/ann\\x") == "/home/ann\\x");
}

TEST_CASE("home_as_tilde changes nothing for an empty or root home", "[home-path]")
{
    const std::string text = R"(C:\Users\ann\x /home/ann/x)";
    CHECK(home_as_tilde(text, "", PathStyle::windows) == text);
    CHECK(home_as_tilde(text, "", PathStyle::posix) == text);
    CHECK(home_as_tilde(text, "/", PathStyle::posix) == text);
    CHECK(home_as_tilde(text, "C:", PathStyle::windows) == text);
    CHECK(home_as_tilde(text, R"(C:\)", PathStyle::windows) == text);
    CHECK(home_as_tilde("", R"(C:\Users\ann)", PathStyle::windows).empty());
}

TEST_CASE("this machine's home folder is written as ~", "[home-path]")
{
    const std::string home = pun::platform::this_home_folder();
    REQUIRE(!home.empty());
    const char separator = pun::platform::this_path_style() == PathStyle::windows ? '\\' : '/';
    CHECK(pun::platform::home_as_tilde(home + separator + "sets") == std::string("~") + separator + "sets");
}

TEST_CASE("the log file writes the home folder as ~", "[home-path]")
{
    const auto folder = pun::test::unique_temp_path("home_path_log");
    std::filesystem::create_directories(folder);
    const juce::File file(juce::String(folder.wstring().c_str()) + juce::File::getSeparatorString() + "app.log");
    {
        pun::platform::HomeTildeFileLogger logger(file, R"(started from C:\Users\ann\app)", 256 * 1024,
                                                  R"(C:\Users\ann)", PathStyle::windows);
        CHECK(logger.getLogFile() == file);
        juce::Logger::setCurrentLogger(&logger);
        juce::Logger::writeToLog(R"(loaded C:/Users/Ann/Documents/a.punset, not C:\Users\anna\b.punset)");
        juce::Logger::setCurrentLogger(nullptr);
    }
    const juce::String written = file.loadFileAsString();
    CHECK(written.contains(R"(started from ~\app)"));
    CHECK(written.contains(R"(loaded ~/Documents/a.punset, not C:\Users\anna\b.punset)"));
    CHECK(!written.contains(R"(C:\Users\ann\)"));
    std::filesystem::remove_all(folder);
}
