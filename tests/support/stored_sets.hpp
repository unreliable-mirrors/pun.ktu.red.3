// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The stored sets (issue #200): set.json files written by hand, one per
// format change, and a tiny WAV (tests/data/sets/tone.wav: 4800 frames of a
// 440 Hz sine at 0.5, mono 32-bit float, 48 kHz) that every one of them
// names as samples/0001.wav. A test packs one into a zip to open it. Test
// code only (platform tests: JUCE's zip builder).

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>

namespace pun::test {

inline std::filesystem::path stored_sets_dir() { return std::filesystem::path(PUN_TEST_DATA_DIR) / "sets"; }

inline std::string file_text(const std::filesystem::path& p)
{
    std::ifstream in(p, std::ios::binary);
    REQUIRE(in);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

inline std::string stored_set_json(const std::string& name) { return file_text(stored_sets_dir() / (name + ".json")); }

inline std::string stored_tone_wav() { return file_text(stored_sets_dir() / "tone.wav"); }

inline juce::File juce_file(const std::filesystem::path& p) { return juce::File(juce::String(p.wstring().c_str())); }

// A set file at `path` (made afresh): `json` as `entry`, and with `wav` the
// tone as samples/0001.wav. `json_level` deflates set.json (0: stored).
inline void pack_set(const std::filesystem::path& path, const std::string& json, bool wav = true,
                     const char* entry = "set.json", int json_level = 6)
{
    std::error_code ec;
    std::filesystem::remove(path, ec); // FileOutputStream would append
    juce::ZipFile::Builder zip;
    const auto now = juce::Time::getCurrentTime();
    zip.addEntry(std::make_unique<juce::MemoryInputStream>(json.data(), json.size(), true), json_level, entry, now);
    if (wav) {
        const std::string tone = stored_tone_wav();
        zip.addEntry(std::make_unique<juce::MemoryInputStream>(tone.data(), tone.size(), true), 0,
                     "samples/0001.wav", now);
    }
    juce::FileOutputStream out(juce_file(path));
    REQUIRE(out.openedOk());
    REQUIRE(zip.writeToStream(out, nullptr));
}

} // namespace pun::test
