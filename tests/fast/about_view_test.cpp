// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// ABOUT... (issue #401, ADR 0421), the plain part: the one credits table and
// the notices' index made from it, the BUILD and RUNNING lines and COPY's
// text, the ABOUT tab's sections and keys, and the VOICES rows (a pack's
// source and credit matched by model, a voice of several speakers once, a
// voice copied in by hand) and text.

#include <pun/ui/about_view.hpp>
#include <pun/ui/licence_view.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace u = pun::ui;

namespace {

bool contains(const std::string& s, std::string_view part)
{
    return s.find(part) != std::string::npos;
}

std::vector<std::string> lines(const std::string& s)
{
    std::vector<std::string> out;
    std::size_t from = 0;
    while (from < s.size()) {
        const auto end = s.find('\n', from);
        out.push_back(s.substr(from, end - from));
        if (end == std::string::npos) {
            break;
        }
        from = end + 1;
    }
    return out;
}

u::BuildInfo build()
{
    return {"3.0.3", "2026-12-16", "28a8f07c1d2e", "Windows x64", "release"};
}

u::RunningInfo running()
{
    u::RunningInfo r;
    r.os = "Windows 11";
    r.driver = "ASIO";
    r.output_device = "Focusrite USB ASIO";
    r.sample_rate = 48000.0;
    r.block_size = 128;
    r.midi_inputs = {"Launchkey Mini MK3", "nanoKONTROL2"};
    return r;
}

} // namespace

TEST_CASE("about view: one credits table, each line with its authors and licence", "[ui][about]")
{
    const auto table = u::credits();
    REQUIRE(table.size() == 22);
    CHECK(table.front().name == "JUCE 8.0.15");
    CHECK(table[7].name == "OCR A font");
    CHECK(table[17].name == "Japanese dictionary (VOICES JAPANESE)");
    CHECK(table.back().name == "Pinyin tables (VOICES CHINESE)");
    for (const auto& c : table) {
        CHECK_FALSE(c.name.empty());
        CHECK_FALSE(c.authors.empty());
        CHECK_FALSE(c.licence.empty());
    }
    CHECK(u::credit_line(table.front()) == "JUCE 8.0.15, by Raw Material Software Limited: AGPLv3 (as used here)");
}

TEST_CASE("about view: the notices' index is made from the table, in the file's columns", "[ui][about]")
{
    const auto index = u::notices_index();
    REQUIRE(index.size() >= u::credits().size());
    CHECK(index[0] == "  1. JUCE 8.0.15 ........................... AGPLv3 (as used here)");
    CHECK(index[1] == "  2. ASIO SDK (Steinberg) .................. GPLv3 (as used here)");
    // A long licence wraps under itself at 79 columns.
    CHECK(index[6] == "  7. Other libraries inside JUCE ........... GLEW (BSD), Mesa (MIT), Khronos");
    CHECK(index[7] == "                                             (MIT), HarfBuzz (Old MIT),");
    CHECK(index.back() == " 22. Pinyin tables (VOICES CHINESE) ........ MIT");
    for (const auto& l : index) {
        CHECK(l.size() <= 79);
    }

    // The file's index replaced by the table's, the rest as it was (CR LF too).
    const std::string file = "THIRD-PARTY NOTICES\r\n\r\nIntro.\r\n\r\n  1. OLD ..... X\r\n  2. OLDER ... Y\r\n"
                             "                Y2\r\n\r\nCatch2 line.\r\n";
    const auto text = lines(u::notices_text(file));
    REQUIRE(text.size() == 4 + index.size() + 2);
    CHECK(text[0] == "THIRD-PARTY NOTICES");
    CHECK(text[2] == "Intro.");
    CHECK(text[4] == index[0]);
    CHECK(text[4 + index.size() - 1] == index.back());
    CHECK(text[4 + index.size()].empty());
    CHECK(text.back() == "Catch2 line.");
    // No index: as it is.
    CHECK(u::notices_text("no index here\n") == "no index here\n");
}

TEST_CASE("about view: BUILD and RUNNING lines, and COPY's text", "[ui][about]")
{
    const auto b = u::build_lines(build());
    REQUIRE(b.size() == 5);
    CHECK(b[0] == "Version:      3.0.3");
    CHECK(b[1] == "Build date:   2026-12-16");
    CHECK(b[2] == "Commit:       28a8f07c1d2e");
    CHECK(b[3] == "Platform:     Windows x64");
    CHECK(b[4] == "Preset:       release");
    CHECK(u::build_lines({})[2] == "Commit:       unknown");

    const auto r = u::running_lines(running());
    REQUIRE(r.size() == 6);
    CHECK(r[0] == "OS:           Windows 11");
    CHECK(r[1] == "Audio driver: ASIO");
    CHECK(r[2] == "Audio device: Focusrite USB ASIO");
    CHECK(r[3] == "Sample rate:  48000 Hz");
    CHECK(r[4] == "Block size:   128 frames (2.7 ms)");
    CHECK(r[5] == "MIDI inputs:  Launchkey Mini MK3, nanoKONTROL2");

    // Another input device is named too; no device, no MIDI.
    auto two = running();
    two.input_device = "Microphone";
    CHECK(u::running_lines(two)[2] == "Audio device: Focusrite USB ASIO (out), Microphone (in)");
    const auto none = u::running_lines({});
    REQUIRE(none.size() == 2);
    CHECK(none[0] == "Audio:        no device open");
    CHECK(none[1] == "MIDI inputs:  none");

    const auto copy = u::about_copy_text(build(), running());
    const auto l = lines(copy);
    REQUIRE(l.size() == 1 + 5 + 6);
    CHECK(l[0] == "pun.ktu.red/3 3.0.3");
    CHECK(l[1] == b[0]);
    CHECK(l[6] == r[0]);
    CHECK(l.back() == r.back());
    CHECK(copy.ends_with('\n'));
}

TEST_CASE("about view: the ABOUT tab holds the legal notices, BUILD, RUNNING, CREDITS and LINKS", "[ui][about]")
{
    const auto text = u::about_text(build(), running());
    const auto l = lines(text);
    REQUIRE(l.size() > 30);
    CHECK(l[0] == "Copyright (C) 2026 unreliable-mirrors");
    CHECK(l[1] == "Free software under the GNU Affero General Public License v3, with NO WARRANTY.");
    CHECK(l[2] == "SOURCE https://github.com/unreliable-mirrors/pun.ktu.red.3");
    CHECK(l[3] == "TAG v3.0.3");
    for (const auto heading : {"BUILD", "RUNNING", "CREDITS", "LINKS"}) {
        CHECK(std::ranges::find(l, std::string(heading)) != l.end());
    }
    for (const auto& line : u::build_lines(build())) {
        CHECK(contains(text, line));
    }
    for (const auto& line : u::running_lines(running())) {
        CHECK(contains(text, line));
    }
    CHECK(contains(text, "Made by unreliable-mirrors."));
    for (const auto& c : u::credits()) {
        CHECK(std::ranges::find(l, u::credit_line(c)) != l.end()); // the same table, a line each
    }
    CHECK(contains(text, "Website:      https://pun.ktu.red/3/"));
    CHECK(contains(text, "Source code:  https://github.com/unreliable-mirrors/pun.ktu.red.3"));
    CHECK(contains(text, "Discussions:  https://github.com/unreliable-mirrors/pun.ktu.red.3/discussions"));
    CHECK(contains(text, "itch.io:      https://unreliablemirrors.itch.io/pun-ktu-red-3"));
    // OCR A has no copyright sign: "(C)".
    CHECK_FALSE(contains(text, "\xc2\xa9"));

    CHECK(u::about_key_count == 5);
    CHECK(u::about_key_label(u::AboutKey::copy) == "COPY");
    CHECK(u::about_key_url(u::AboutKey::copy).empty());
    CHECK(u::about_key_label(u::AboutKey::website) == "WEBSITE");
    CHECK(u::about_key_url(u::AboutKey::website) == u::website_url);
    CHECK(u::about_key_url(u::AboutKey::source) == u::licence_source_url);
    CHECK(u::about_key_label(u::AboutKey::discussions) == "DISCUSSIONS");
    CHECK(u::about_key_url(u::AboutKey::discussions) == u::discussions_url);
    CHECK(u::about_key_label(u::AboutKey::itch) == "ITCH.IO");
    CHECK(u::about_key_url(u::AboutKey::itch) == u::itch_url);
}

TEST_CASE("about view: a voice's credit is its licence text's Attribution line", "[ui][about]")
{
    CHECK(u::voice_attribution("x.onnx\n\nLicence:     CC-BY-4.0\nStatus:      CREDIT: ...\r\n"
                               "Attribution:   Piper Plus:\xe3\x81\xa4\xe3\x81\x8f\r\nSource: y\n") ==
          "Piper Plus:\xe3\x81\xa4\xe3\x81\x8f");
    CHECK(u::voice_attribution("Licence: MIT\n").empty());
    CHECK(u::voice_attribution("").empty());
}

TEST_CASE("about view: a voice's Credit line wins over its long Attribution line (issue #404)", "[ui][about]")
{
    const std::string text = "x.onnx\n\nStatus:      UNKNOWN: ...\n"
                             "Credit:      Piper Plus:\xe3\x81\xa4\xe3\x81\x8f\n"
                             "Attribution: Piper Plus:\xe3\x81\xa4\xe3\x81\x8f (credit required: ...). Model page: ...\n";
    CHECK(u::voice_credit(text) == "Piper Plus:\xe3\x81\xa4\xe3\x81\x8f");
    // Without a Credit line, the Attribution line as before.
    CHECK(u::voice_credit("Attribution: CC BY 4.0\n") == "CC BY 4.0");
    CHECK(u::voice_credit("Licence: MIT\n").empty());
}

TEST_CASE("about view: VOICES rows, a model a row, its pack's source and credit, by hand without", "[ui][about]")
{
    const std::vector<u::InstalledVoiceFacts> voices{
        {"neural/en_US-ljspeech-medium", "Ljspeech", "en-gb", "FREE", "public-domain"},
        {"neural/en_US-libritts-high/p1", "Libritts P1", "en-us", "CREDIT", "CC-BY-4.0"},
        {"neural/en_US-libritts-high/p2", "Libritts P2", "en-us", "CREDIT", "CC-BY-4.0"},
        {"neural/ja_JP-tsukuyomi", "Tsukuyomi", "ja", "", ""}, // installed before #392: from the pack
        {"neural/mine", "Mine", "en-us", "", ""},              // copied in by hand
    };
    const std::vector<u::PackVoiceFacts> packs{
        {"en_US-ljspeech-medium.onnx", "", "public-domain", "FREE", "https://example.org/ljspeech", "Licence: x\n"},
        {"en_US-libritts-high.onnx", "LibriTTS", "CC-BY-4.0", "CREDIT", "https://example.org/libritts", ""},
        {"ja_JP-tsukuyomi.onnx", "", "custom-tsukuyomi", "CREDIT", "https://example.org/tsukuyomi",
         "Attribution: Piper Plus:tsukuyomi\n"},
    };
    const auto rows = u::voice_credits(voices, packs);
    REQUIRE(rows.size() == 4);
    CHECK(rows[0] == u::VoiceCredit{"LJSPEECH", "en-gb", "FREE", "public-domain", "", "https://example.org/ljspeech", 1,
                                    "Licence: x\n"});
    CHECK(rows[1] == u::VoiceCredit{"LIBRITTS", "en-us", "CREDIT", "CC-BY-4.0", "", "https://example.org/libritts", 2});
    CHECK(rows[2] == u::VoiceCredit{"TSUKUYOMI", "ja", "CREDIT", "custom-tsukuyomi", "Piper Plus:tsukuyomi",
                                    "https://example.org/tsukuyomi", 1, "Attribution: Piper Plus:tsukuyomi\n"});
    CHECK(rows[3] == u::VoiceCredit{"MINE", "en-us", "", "", "", "", 1});

    const auto text = u::voices_text(rows);
    const auto l = lines(text);
    CHECK(contains(l[0], "VOICE LICENCES VARY"));
    CHECK(std::ranges::find(l, std::string("LJSPEECH")) != l.end());
    CHECK(std::ranges::find(l, std::string("LIBRITTS (2 SPEAKERS)")) != l.end());
    CHECK(contains(text, "  Status:     FREE: FREE TO USE"));
    CHECK(contains(text, "  Credit:     Piper Plus:tsukuyomi"));
    CHECK(contains(text, "  Link:       https://example.org/tsukuyomi"));
    CHECK(contains(text, "  Language:   ja"));
    CHECK(contains(text, "  Licence:    custom-tsukuyomi"));
    CHECK(contains(text, "  Status:     ?: NOT KNOWN: A VOICE COPIED IN BY HAND"));
    CHECK(contains(text, "  Licence:    not given"));
    CHECK(contains(text, "  Credit:     none asked"));

    // None: one line first, and where to get some.
    const auto empty = lines(u::voices_text({}));
    CHECK(empty[0] == u::no_voices_text);
    CHECK(contains(u::voices_text({}), "GET VOICES..."));

    for (const auto s : {"FREE", "CREDIT", "NC", "RESEARCH", "UNKNOWN", "RESERVED"}) {
        CHECK_FALSE(u::voice_status_meaning(s).empty());
        CHECK(u::voice_status_meaning(s) != u::voice_status_meaning(""));
    }
    CHECK(u::voice_status_meaning("NC") == "NON-COMMERCIAL: A SONG MADE WITH IT MAY NOT BE SOLD");
    CHECK(u::demo_voice_credits().size() == 7);
}

TEST_CASE("about view: a voice's link and its full licence text, its conditions (issue #403)", "[ui][about]")
{
    // The credit holds Japanese and the copyright sign, kept byte for byte.
    const std::string credit = "Piper Plus:\xe3\x81\xa4\xe3\x81\x8f\xe3\x82\x88\xe3\x81\xbf\xe3\x81\xa1\xe3\x82\x83\xe3\x82\x93";
    const std::string text = "ja_JP-tsukuyomi_chan-medium.onnx\n\n"
                             "Source:      https://example.org/tsukuyomi-page\r\n"
                             "Attribution: " + credit + "\n\n"
                             "Conditions of use:\n- Do not use its audio to attack people.\n\n";
    CHECK(u::voice_licence_source(text) == "https://example.org/tsukuyomi-page");
    CHECK(u::voice_licence_source("Licence: MIT\n").empty());

    const std::vector<u::InstalledVoiceFacts> voices{
        {"neural/ja_JP-tsukuyomi_chan-medium", "Tsukuyomi Chan", "ja", "UNKNOWN", "LicenseRef-tsukuyomi"},
        {"neural/ja_JP-miko-medium", "Miko", "ja", "UNKNOWN", "LicenseRef-miko"},
        {"neural/mine", "Mine", "en-us", "", ""}, // copied in by hand
    };
    const std::vector<u::PackVoiceFacts> packs{
        // No source in pack.json: the licence text's Source line is the link.
        {"ja_JP-tsukuyomi_chan-medium.onnx", "", "LicenseRef-tsukuyomi", "UNKNOWN", "", text},
        {"ja_JP-miko-medium.onnx", "", "LicenseRef-miko", "UNKNOWN", "https://example.org/miko",
         "Source: https://example.org/other\nAttribution: \xc2\xa9 Yuki Shindo (AITuber OnAir)\n"},
    };
    const auto rows = u::voice_credits(voices, packs);
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].source == "https://example.org/tsukuyomi-page");
    CHECK(rows[0].credit == credit);
    CHECK(rows[0].licence_text == text);
    CHECK(rows[1].source == "https://example.org/miko"); // pack.json's first
    CHECK(rows[1].credit == "\xc2\xa9 Yuki Shindo (AITuber OnAir)");
    CHECK(rows[2].licence_text.empty());

    // The list: the link, and where the conditions are.
    const auto list = u::voices_text(rows);
    CHECK(contains(list, "  Credit:     " + credit + "\n"));
    CHECK(contains(list, "  Credit:     \xc2\xa9 Yuki Shindo (AITuber OnAir)\n"));
    CHECK(contains(list, "  Link:       https://example.org/tsukuyomi-page\n"));
    CHECK(contains(list, "  Conditions: its full licence text: LICENCE TEXTS\n"));
    CHECK(contains(list, "  Conditions: no licence text (not from a pack)\n"));

    // The licence texts: each voice's name, then its text as written.
    const auto full = u::voice_licence_texts(rows);
    const auto l = lines(full);
    CHECK(contains(l[0], "CONDITIONS OF USE"));
    const auto at = std::ranges::find(l, std::string("==== TSUKUYOMI CHAN ===="));
    REQUIRE(at != l.end());
    CHECK(*(at + 1) == "ja_JP-tsukuyomi_chan-medium.onnx");
    CHECK(contains(full, "Attribution: " + credit + "\n"));
    CHECK(contains(full, "- Do not use its audio to attack people.\n\n==== MIKO ===="));
    CHECK(contains(full, "==== MINE ====\nNo licence text"));
    CHECK(u::voice_licence_texts({}) == u::voices_text({}));
    CHECK(u::voice_texts_key_label == "LICENCE TEXTS");
    CHECK(u::voice_list_key_label == "VOICE LIST");

    // The demo voices carry the two credits, as written.
    const auto demo = u::demo_voice_credits();
    REQUIRE(demo.size() >= 2);
    CHECK(demo[0].credit == credit);
    CHECK(demo[1].credit == "\xc2\xa9 Yuki Shindo (AITuber OnAir)");
    CHECK(contains(demo[0].licence_text, "Conditions of use"));
    CHECK_FALSE(demo[0].source.empty());
}
