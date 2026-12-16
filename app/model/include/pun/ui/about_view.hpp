// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// ABOUT... (issue #401, ADR 0421): the plain part of the panel that grew out
// of LICENCE... (licence_view.hpp), unit tested without a window.
//
// - The credits: ONE table of the libraries, the font and the data the app
//   uses, each with its authors and licence. The ABOUT tab lists it a line
//   each; THIRD-PARTY NOTICES shows the repository's file with its index
//   made from the same table (and a test keeps the file's own index equal to
//   it), so the two can't drift.
// - The ABOUT tab's text: the legal notices (name, copyright, AGPLv3 / NO
//   WARRANTY, source, tag), BUILD (version, date, commit, platform, preset),
//   RUNNING (driver, device, rate, block, MIDI inputs), CREDITS and LINKS.
//   COPY puts the BUILD and RUNNING lines on the clipboard.
// - The VOICES tab's text: each installed NEURAL voice with its language,
//   licence status (ADR 0415), licence, the credit it asks for and its model
//   page's link; one line when there are none. Its key LICENCE TEXTS shows
//   instead each voice's full licence text, its conditions of use (issue
//   #403, ADR 0429).
//
// Message thread only.

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

// The app action that opens the panel on ABOUT (a mapping's "about");
// licence_action still opens it, on AGPLv3.
inline constexpr std::string_view about_action = "about";

// The links (each a key on the ABOUT tab, and a line of LINKS).
inline constexpr std::string_view website_url = "https://pun.ktu.red/3/";
inline constexpr std::string_view discussions_url = "https://github.com/unreliable-mirrors/pun.ktu.red.3/discussions";
inline constexpr std::string_view itch_url = "https://unreliablemirrors.itch.io/pun-ktu-red-3";

// A line of the credits table, in THIRD-PARTY-NOTICES' order (its section
// number is the place in the table, from 1).
struct Credit {
    std::string_view name;    // as the notices' index names it: "JUCE 8.0.15", "Oboe 1.9.0 (inside JUCE; Android)"
    std::string_view authors; // "Raw Material Software Limited"
    std::string_view licence; // as the index says it: "AGPLv3 (as used here)"
};
[[nodiscard]] std::span<const Credit> credits() noexcept;
// "JUCE 8.0.15, by Raw Material Software Limited: AGPLv3 (as used here)".
[[nodiscard]] std::string credit_line(const Credit& credit);
// THIRD-PARTY-NOTICES' index, one entry a line or more, as the file has it:
// "  1. JUCE 8.0.15 ........................... AGPLv3 (as used here)" (the
// licence from column 46, wrapped at 79 under itself).
[[nodiscard]] std::vector<std::string> notices_index();
// The notices file with its index (the lines from the first "  1. " to the
// blank line after) made from the table; the file as it is if it has none.
[[nodiscard]] std::string notices_text(std::string_view file);

// What the build is (BuildInfo.cpp fills it from the generated header).
struct BuildInfo {
    std::string version;  // "3.0.3"
    std::string date;     // "2026-12-16"
    std::string commit;   // "28a8f07c1d2e"; "unknown" without git
    std::string platform; // "Windows x64", "macOS arm64"
    std::string preset;   // "dist", "release", "debug"
};

// What is running now (the app fills it; empty: none).
struct RunningInfo {
    std::string os;            // "Windows 11"
    std::string driver;        // "ASIO"; empty: no device open
    std::string output_device; // "Focusrite USB ASIO"
    std::string input_device;  // empty: none or the same as the output
    double sample_rate = 0.0;
    int block_size = 0;        // frames
    std::vector<std::string> midi_inputs; // the MIDI inputs open
};

// "Version: 3.0.3", "Build date: ...", "Commit: ...", "Platform: ...",
// "Preset: ..." (the names padded to one width).
[[nodiscard]] std::vector<std::string> build_lines(const BuildInfo& build);
// "OS: ...", "Audio driver: ..." (or "Audio: no device open"), "Audio
// device: ...", "Sample rate: 48000 Hz", "Block size: 128 frames (2.7 ms)",
// "MIDI inputs: A, B" (or "none").
[[nodiscard]] std::vector<std::string> running_lines(const RunningInfo& running);
// COPY: "pun.ktu.red/3 <version>", BUILD's lines, RUNNING's lines, a
// newline after each.
[[nodiscard]] std::string about_copy_text(const BuildInfo& build, const RunningInfo& running);
// The ABOUT tab's text (lines; headings in capitals).
[[nodiscard]] std::string about_text(const BuildInfo& build, const RunningInfo& running);

// The ABOUT tab's keys, left to right: COPY, then the links.
enum class AboutKey { copy, website, source, discussions, itch };
inline constexpr std::size_t about_key_count = 5;
[[nodiscard]] std::string_view about_key_label(AboutKey key) noexcept;
// The URL a link key opens ("" for COPY).
[[nodiscard]] std::string_view about_key_url(AboutKey key) noexcept;
inline constexpr std::string_view about_copied_message = "BUILD AND RUNNING DETAILS COPIED";

// ---------------------------------------------------------------------------
// VOICES

// An installed NEURAL voice, as the speech library lists it (one a speaker).
struct InstalledVoiceFacts {
    std::string id;             // "neural/<model stem>" or "neural/<model stem>/<speaker>"
    std::string name;           // "Ljspeech", "Libritts P123"
    std::string language;       // "en-us"
    std::string licence_status; // "FREE" ...; "" by hand
    std::string licence;        // "public-domain"; "" by hand
};
// A voice as its pack's pack.json lists it, with its licence text.
struct PackVoiceFacts {
    std::string model;        // "en_US-ljspeech-medium.onnx"
    std::string name;         // optional
    std::string licence;
    std::string status;
    std::string source;       // a URL
    std::string licence_text; // the voice's licence file in the pack, "" if none
};

// A row of VOICES: a model (its speakers counted).
struct VoiceCredit {
    std::string name;     // "LJSPEECH"
    std::string language; // "en-us"
    std::string status;   // "FREE"; "" unknown (by hand)
    std::string licence;  // "" not given
    std::string credit;   // the credit it asks for; "" none
    std::string source;   // its model page's link; "" not known
    std::size_t speakers = 1;
    std::string licence_text; // its full licence text from its pack (its conditions); "" none
    friend bool operator==(const VoiceCredit&, const VoiceCredit&) = default;
};

// The "Attribution:" line of a voice's licence text (the builder writes it),
// trimmed; "" without one.
[[nodiscard]] std::string voice_attribution(std::string_view licence_text);
// The credit ABOUT shows for a voice: the licence text's short "Credit:" line
// (the builder writes it when the voice asks for one, issue #404), else its
// "Attribution:" line; "" without either.
[[nodiscard]] std::string voice_credit(std::string_view licence_text);
// The licence text's "Source:" line (the model's page), trimmed; "" without.
[[nodiscard]] std::string voice_licence_source(std::string_view licence_text);
// Each model's row, in the speech library's order: its name (a voice of
// several speakers: the pack's name for it, else its model's stem), and from
// its pack (matched by model) the source (pack.json's, else the licence
// text's Source line), the credit, the licence text and, where the library
// has none, the licence and status.
[[nodiscard]] std::vector<VoiceCredit> voice_credits(const std::vector<InstalledVoiceFacts>& voices,
                                                     const std::vector<PackVoiceFacts>& packs);
// What a status allows, in capitals: "FREE TO USE", "FREE TO USE WITH THE
// CREDIT IT ASKS FOR", "NON-COMMERCIAL: A SONG MADE WITH IT MAY NOT BE SOLD",
// ...; "NOT KNOWN: A VOICE COPIED IN BY HAND" for "".
[[nodiscard]] std::string_view voice_status_meaning(std::string_view status) noexcept;
inline constexpr std::string_view no_voices_text = "NO NEURAL VOICES INSTALLED.";
// The VOICES tab's text: the disclaimer, then each voice (its name in
// capitals, then Language, Status, Licence, Credit, Link, Conditions); with
// none, no_voices_text and where to get some.
[[nodiscard]] std::string voices_text(const std::vector<VoiceCredit>& voices);
// VOICES' second view (issue #403, ADR 0429): what it is, then each voice's
// name and its full licence text as its pack wrote it (its conditions of
// use), or a line saying it has none. With no voices: voices_text's.
[[nodiscard]] std::string voice_licence_texts(const std::vector<VoiceCredit>& voices);
// VOICES' second key: shows the licence texts, then the list again.
inline constexpr std::string_view voice_texts_key_label = "LICENCE TEXTS";
inline constexpr std::string_view voice_list_key_label = "VOICE LIST";
// Made-up rows for the demo state (--demo-about=voices): one of each kind,
// and the two real credits written in Japanese and with the copyright sign
// (issue #403): "Piper Plus:" with Tsukuyomi-chan's name in hiragana, and
// "(c) Yuki Shindo (AITuber OnAir)" with the sign itself.
[[nodiscard]] std::vector<VoiceCredit> demo_voice_credits();

} // namespace pun::ui
