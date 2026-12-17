// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/about_view.hpp>
#include <pun/ui/licence_view.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace pun::ui {

namespace {

// THIRD-PARTY-NOTICES' sections, in order. A library added there is added
// here (licence_panel_ui_test compares the file's index with this table).
constexpr std::array<Credit, 23> credit_table{{
    {"JUCE 8.0.15", "Raw Material Software Limited", "AGPLv3 (as used here)"},
    {"ASIO SDK (Steinberg)", "Steinberg Media Technologies GmbH", "GPLv3 (as used here)"},
    {"Signalsmith Stretch 1.4.0", "Geraint Luff / Signalsmith Audio Ltd.", "MIT"},
    {"Signalsmith Linear 0.6.4", "Signalsmith Audio", "MIT"},
    {"FLAC (libFLAC, inside JUCE)", "Josh Coalson, Xiph.Org Foundation", "BSD-style"},
    {"Ogg Vorbis (inside JUCE)", "Xiph.Org Foundation", "BSD-style"},
    {"Other libraries inside JUCE", "their authors",
     "GLEW (BSD), Mesa (MIT), Khronos (MIT), HarfBuzz (Old MIT), SheenBidi (Apache 2.0), IJG JPEG, libpng, zlib"},
    {"OCR A font", "Matthew Skala, after Richard B. Wales", "public domain / Richard B. Wales's terms"},
    {"Oboe 1.9.0 (inside JUCE; Android)", "The Android Open Source Project", "Apache 2.0"},
    {"eSpeak NG 1.52.0 (not on Android)", "Jonathan Duddington, Reece H. Dunn and others",
     "GPLv3 or later; its Unicode data under the Unicode licence"},
    {"LAME 3.100", "The LAME Project", "LGPLv2 or later"},
    {"Opus (libopus) 1.5.2", "Xiph.Org, Skype Limited, Octasic, Jean-Marc Valin and others", "BSD 3-clause"},
    {"libopusenc 0.2.1", "Xiph.Org Foundation, Jean-Marc Valin", "BSD 3-clause"},
    {"libogg 1.3.6 (tests only)", "Xiph.Org Foundation", "BSD 3-clause"},
    {"ONNX Runtime 1.32.0 (not on Android)", "Microsoft Corporation", "MIT; its third-party notices"},
    {"OpenJTalk 1.11 (not on Android)", "Nagoya Institute of Technology; MeCab: Taku Kudo, NTT",
     "Modified BSD; MeCab in it BSD"},
    {"piper-plus code (not on Android)", "Michael Hansen, ayutaz", "MIT"},
    // Not in the app: in the VOICES JAPANESE pack (ADR 0424).
    {"Japanese dictionary (VOICES JAPANESE)",
     "Nara Institute of Science and Technology, The UniDic Consortium, Nagoya Institute of Technology",
     "BSD 3-clause style, three notices"},
    // piper-plus's other languages (issue #398, ADR 0418): the two its front
    // ends compile in, then the data their packs carry.
    {"JSON for Modern C++ 3.11.2", "Niels Lohmann", "MIT"},
    {"UTF8-CPP", "Nemanja Trifunovic", "Boost Software License 1.0"},
    {"English dictionary (VOICES ENGLISH)", "Carnegie Mellon University", "BSD-style (CMU)"},
    {"Pinyin tables (VOICES CHINESE)", "mozillazg and the pypinyin authors", "MIT"},
    // SPEECH's MODE WORLD (issue #420, ADR 0436): the vocoder, compiled in.
    {"WORLD vocoder 1.0.1", "Masanori Morise", "Modified BSD"},
}};

// The index's columns: the licence from column 46, lines up to 79.
constexpr std::size_t index_licence_column = 45;
constexpr std::size_t index_width = 79;

std::vector<std::string_view> lines_of(std::string_view text)
{
    std::vector<std::string_view> out;
    while (!text.empty()) {
        const std::size_t end = text.find('\n');
        auto line = text.substr(0, end);
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        out.push_back(line);
        if (end == std::string_view::npos) {
            break;
        }
        text.remove_prefix(end + 1);
    }
    return out;
}

std::string trim(std::string_view s)
{
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
        return {};
    }
    const auto last = s.find_last_not_of(" \t\r\n");
    return std::string(s.substr(first, last - first + 1));
}

std::string upper(std::string s)
{
    for (char& c : s) {
        c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c;
    }
    return s;
}

// "Name:" padded to `width`, then the value.
std::string field(std::string_view name, std::string_view value, std::size_t width)
{
    std::string s(name);
    s += ':';
    s.append(width > s.size() ? width - s.size() : 1, ' ');
    s += value;
    return s;
}

std::string join(const std::vector<std::string>& lines)
{
    std::string out;
    for (const auto& l : lines) {
        out += l;
        out += '\n';
    }
    return out;
}

// "neural/<stem>[/<speaker>]": the stem.
std::string_view model_stem(std::string_view id)
{
    constexpr std::string_view prefix = "neural/";
    if (id.starts_with(prefix)) {
        id.remove_prefix(prefix.size());
    }
    return id.substr(0, id.find('/'));
}

bool has_speaker(std::string_view id)
{
    constexpr std::string_view prefix = "neural/";
    if (id.starts_with(prefix)) {
        id.remove_prefix(prefix.size());
    }
    return id.find('/') != std::string_view::npos;
}

} // namespace

std::span<const Credit> credits() noexcept
{
    return credit_table;
}

std::string credit_line(const Credit& credit)
{
    return std::string(credit.name) + ", by " + std::string(credit.authors) + ": " + std::string(credit.licence);
}

std::vector<std::string> notices_index()
{
    std::vector<std::string> out;
    for (std::size_t i = 0; i < credit_table.size(); ++i) {
        const auto& c = credit_table[i];
        const std::string number = std::to_string(i + 1);
        std::string line(number.size() < 3 ? 3 - number.size() : 0, ' ');
        line += number + ". " + std::string(c.name) + ' ';
        if (line.size() + 1 < index_licence_column) {
            line.append(index_licence_column - 1 - line.size(), '.');
        }
        line += ' ';
        // The licence, a word at a time, wrapped under itself.
        std::string_view rest = c.licence;
        bool words = false; // on this line yet
        while (!rest.empty()) {
            const std::size_t space = rest.find(' ');
            const std::string_view word = rest.substr(0, space);
            if (words && line.size() + 1 + word.size() > index_width) {
                out.push_back(line);
                line.assign(index_licence_column, ' ');
                words = false;
            }
            if (words) {
                line += ' ';
            }
            line += word;
            words = true;
            rest = space == std::string_view::npos ? std::string_view() : rest.substr(space + 1);
        }
        out.push_back(line);
    }
    return out;
}

std::string notices_text(std::string_view file)
{
    const auto lines = lines_of(file);
    std::size_t from = lines.size();
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].starts_with("  1. ")) {
            from = i;
            break;
        }
    }
    if (from == lines.size()) {
        return std::string(file);
    }
    std::size_t to = from;
    while (to < lines.size() && !trim(lines[to]).empty()) {
        ++to;
    }
    std::string out;
    out.reserve(file.size());
    for (std::size_t i = 0; i < from; ++i) {
        out += lines[i];
        out += '\n';
    }
    for (const auto& l : notices_index()) {
        out += l;
        out += '\n';
    }
    for (std::size_t i = to; i < lines.size(); ++i) {
        out += lines[i];
        out += '\n';
    }
    return out;
}

std::vector<std::string> build_lines(const BuildInfo& build)
{
    constexpr std::size_t w = 14;
    const auto or_unknown = [](const std::string& s) { return s.empty() ? std::string("unknown") : s; };
    return {
        field("Version", or_unknown(build.version), w),
        field("Build date", or_unknown(build.date), w),
        field("Commit", or_unknown(build.commit), w),
        field("Platform", or_unknown(build.platform), w),
        field("Preset", or_unknown(build.preset), w),
    };
}

std::vector<std::string> running_lines(const RunningInfo& running)
{
    constexpr std::size_t w = 14;
    std::vector<std::string> out;
    if (!running.os.empty()) {
        out.push_back(field("OS", running.os, w));
    }
    if (running.driver.empty()) {
        out.push_back(field("Audio", "no device open", w));
    } else {
        out.push_back(field("Audio driver", running.driver, w));
        std::string device = running.output_device.empty() ? std::string("none") : running.output_device;
        if (!running.input_device.empty() && running.input_device != running.output_device) {
            device += " (out), " + running.input_device + " (in)";
        }
        out.push_back(field("Audio device", device, w));
        if (running.sample_rate > 0.0) {
            out.push_back(field("Sample rate", std::to_string(std::lround(running.sample_rate)) + " Hz", w));
        }
        if (running.block_size > 0) {
            std::string block = std::to_string(running.block_size) + " frames";
            if (running.sample_rate > 0.0) {
                const long tenths = std::lround(10000.0 * running.block_size / running.sample_rate);
                block += " (" + std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + " ms)";
            }
            out.push_back(field("Block size", block, w));
        }
    }
    std::string midi;
    for (const auto& m : running.midi_inputs) {
        midi += (midi.empty() ? "" : ", ") + m;
    }
    out.push_back(field("MIDI inputs", midi.empty() ? std::string("none") : midi, w));
    return out;
}

std::string about_copy_text(const BuildInfo& build, const RunningInfo& running)
{
    std::vector<std::string> lines{"pun.ktu.red/3 " + build.version};
    for (auto& l : build_lines(build)) {
        lines.push_back(std::move(l));
    }
    for (auto& l : running_lines(running)) {
        lines.push_back(std::move(l));
    }
    return join(lines);
}

std::string about_text(const BuildInfo& build, const RunningInfo& running)
{
    const auto header = licence_header(build.version);
    std::vector<std::string> lines{
        header.copyright,
        header.terms,
        header.source,
        header.tag,
        "",
        "BUILD",
    };
    for (auto& l : build_lines(build)) {
        lines.push_back(std::move(l));
    }
    lines.emplace_back();
    lines.emplace_back("RUNNING");
    for (auto& l : running_lines(running)) {
        lines.push_back(std::move(l));
    }
    lines.emplace_back();
    lines.emplace_back("CREDITS");
    lines.emplace_back("Made by unreliable-mirrors.");
    for (const auto& c : credits()) {
        lines.push_back(credit_line(c));
    }
    lines.emplace_back("The factory sounds and the default visuals: see CONTENT LICENCE.");
    lines.emplace_back("The NEURAL voices: each its own licence, see VOICES.");
    lines.emplace_back();
    lines.emplace_back("LINKS");
    constexpr std::size_t w = 14;
    lines.push_back(field("Website", website_url, w));
    lines.push_back(field("Source code", licence_source_url, w));
    lines.push_back(field("Discussions", discussions_url, w));
    lines.push_back(field("itch.io", itch_url, w));
    return join(lines);
}

std::string_view about_key_label(AboutKey key) noexcept
{
    switch (key) {
    case AboutKey::copy: return "COPY";
    case AboutKey::website: return "WEBSITE";
    case AboutKey::source: return "SOURCE";
    case AboutKey::discussions: return "DISCUSSIONS";
    case AboutKey::itch: return "ITCH.IO";
    }
    return {};
}

std::string_view about_key_url(AboutKey key) noexcept
{
    switch (key) {
    case AboutKey::copy: return {};
    case AboutKey::website: return website_url;
    case AboutKey::source: return licence_source_url;
    case AboutKey::discussions: return discussions_url;
    case AboutKey::itch: return itch_url;
    }
    return {};
}

// ---------------------------------------------------------------------------
// VOICES

namespace {

// A "Key:" line of a voice's licence text, trimmed; "" without one.
std::string licence_field(std::string_view licence_text, std::string_view key)
{
    for (const auto line : lines_of(licence_text)) {
        if (line.starts_with(key)) {
            return trim(line.substr(key.size()));
        }
    }
    return {};
}

} // namespace

std::string voice_attribution(std::string_view licence_text)
{
    return licence_field(licence_text, "Attribution:");
}

std::string voice_credit(std::string_view licence_text)
{
    if (auto credit = licence_field(licence_text, "Credit:"); !credit.empty()) {
        return credit;
    }
    return voice_attribution(licence_text);
}

std::string voice_licence_source(std::string_view licence_text)
{
    return licence_field(licence_text, "Source:");
}

std::vector<VoiceCredit> voice_credits(const std::vector<InstalledVoiceFacts>& voices,
                                       const std::vector<PackVoiceFacts>& packs)
{
    std::vector<VoiceCredit> out;
    std::vector<std::string> stems;
    for (const auto& v : voices) {
        const std::string stem(model_stem(v.id));
        if (const auto at = std::ranges::find(stems, stem); at != stems.end()) {
            ++out[static_cast<std::size_t>(at - stems.begin())].speakers; // another speaker of it
            continue;
        }
        const auto pack = std::ranges::find_if(packs, [&](const PackVoiceFacts& p) {
            return p.model == stem + ".onnx" || p.model == stem;
        });
        VoiceCredit row;
        row.language = v.language;
        row.status = v.licence_status;
        row.licence = v.licence;
        if (has_speaker(v.id)) {
            row.name = pack != packs.end() && !pack->name.empty() ? pack->name : stem;
        } else {
            row.name = v.name;
        }
        if (pack != packs.end()) {
            row.source = pack->source.empty() ? voice_licence_source(pack->licence_text) : pack->source;
            row.credit = voice_credit(pack->licence_text);
            row.licence_text = pack->licence_text;
            if (row.licence.empty()) {
                row.licence = pack->licence;
            }
            if (row.status.empty()) {
                row.status = pack->status;
            }
        }
        row.name = upper(row.name);
        stems.push_back(stem);
        out.push_back(std::move(row));
    }
    return out;
}

std::string_view voice_status_meaning(std::string_view status) noexcept
{
    if (status == "FREE") {
        return "FREE TO USE";
    }
    if (status == "CREDIT") {
        return "FREE TO USE WITH THE CREDIT IT ASKS FOR";
    }
    if (status == "NC") {
        return "NON-COMMERCIAL: A SONG MADE WITH IT MAY NOT BE SOLD";
    }
    if (status == "RESEARCH") {
        return "RESEARCH ONLY: NOT FOR SONGS YOU RELEASE";
    }
    if (status == "RESERVED") {
        return "ALL RIGHTS RESERVED: NOT FOR SONGS YOU RELEASE";
    }
    if (status == "UNKNOWN") {
        return "ITS LICENCE ISN'T DOCUMENTED: ASK ITS MAKERS BEFORE RELEASING A SONG";
    }
    return "NOT KNOWN: A VOICE COPIED IN BY HAND";
}

std::string voices_text(const std::vector<VoiceCredit>& voices)
{
    std::vector<std::string> lines;
    if (voices.empty()) {
        lines.emplace_back(no_voices_text);
        lines.emplace_back("");
        lines.emplace_back("SPEECH's NEURAL voices come in VOICES packs: GET VOICES... lists them to download,");
        lines.emplace_back("each voice with its licence. The CLASSIC voices (eSpeak NG) are always here.");
        return join(lines);
    }
    lines.emplace_back("VOICE LICENCES VARY: READ A VOICE'S BEFORE RELEASING A SONG MADE WITH IT.");
    constexpr std::size_t w = 12; // "  Conditions: "
    for (const auto& v : voices) {
        lines.emplace_back();
        lines.push_back(v.speakers > 1 ? v.name + " (" + std::to_string(v.speakers) + " SPEAKERS)" : v.name);
        lines.push_back(field("  Language", v.language.empty() ? std::string("unknown") : v.language, w + 2));
        const std::string status = v.status.empty() ? std::string("?") : v.status;
        lines.push_back(field("  Status", status + ": " + std::string(voice_status_meaning(v.status)), w + 2));
        lines.push_back(field("  Licence", v.licence.empty() ? std::string("not given") : v.licence, w + 2));
        lines.push_back(field("  Credit", v.credit.empty() ? std::string("none asked") : v.credit, w + 2));
        lines.push_back(field("  Link", v.source.empty() ? std::string("not known") : v.source, w + 2));
        // Built by appending, not `literal + std::string(...)` in a ternary:
        // GCC 13 reads that as a memcpy out of bounds (-Werror; CI on cac5530).
        std::string conditions;
        if (v.licence_text.empty()) {
            conditions = "no licence text (not from a pack)";
        } else {
            conditions = "its full licence text: ";
            conditions.append(voice_texts_key_label);
        }
        lines.push_back(field("  Conditions", conditions, w + 2));
    }
    return join(lines);
}

std::string voice_licence_texts(const std::vector<VoiceCredit>& voices)
{
    if (voices.empty()) {
        return voices_text(voices);
    }
    std::vector<std::string> lines;
    lines.emplace_back("EACH VOICE'S LICENCE TEXT, AS ITS PACK WROTE IT: ITS CONDITIONS OF USE.");
    for (const auto& v : voices) {
        lines.emplace_back();
        lines.emplace_back(std::string(4, '=') + ' ' + v.name + ' ' + std::string(4, '='));
        if (v.licence_text.empty()) {
            lines.emplace_back("No licence text: a voice copied in by hand, or its pack had none.");
            continue;
        }
        for (const auto l : lines_of(v.licence_text)) {
            lines.emplace_back(l);
        }
        while (lines.back().empty()) {
            lines.pop_back();
        }
    }
    return join(lines);
}

std::vector<VoiceCredit> demo_voice_credits()
{
    // Issue #403: the two Japanese pack voices with their real credits, as
    // their packs write them (Tsukuyomi Chan's conditions shortened).
    const std::string tsukuyomi_credit = "Piper Plus:\xe3\x81\xa4\xe3\x81\x8f\xe3\x82\x88\xe3\x81\xbf"
                                         "\xe3\x81\xa1\xe3\x82\x83\xe3\x82\x93";
    const std::string tsukuyomi_link = "https://huggingface.co/ayousanz/piper-plus-tsukuyomi-chan";
    const std::string miko_credit = "\xc2\xa9 Yuki Shindo (AITuber OnAir)";
    const std::string miko_link = "https://huggingface.co/shinshin86/miko-voice-piper-plus";
    const std::string tsukuyomi_text =
        "ja_JP-tsukuyomi_chan-medium.onnx\n\n"
        "Dataset:     Tsukuyomi-chan corpus (CV: \xe5\xa4\xa2\xe5\x89\x8d\xe9\xbb\x8e Rei Yumesaki)\n"
        "Licence:     LicenseRef-tsukuyomi-chan-corpus https://tyc.rei-yumesaki.net/material/corpus/\n"
        "Base voice:  piper-plus zs-v1, unknown\n"
        "Source:      " + tsukuyomi_link + "\n"
        "Status:      UNKNOWN: ITS LICENCE ISN'T DOCUMENTED\n"
        "Attribution: " + tsukuyomi_credit + "\n\n"
        "Conditions of use (the corpus terms, section 3):\n"
        "- Do not use its audio to criticise or attack people.\n"
        "- Do not use it to call for support of, or opposition to, a political, religious or ideological position.\n"
        "- Do not publish intense content without zoning.\n"
        "- Do not publish its audio as material others may reuse.\n"
        "These conditions pass on to derived and redistributed copies.\n";
    const std::string miko_text = "ja_JP-miko-medium.onnx\n\n"
                                  "Licence:     LicenseRef-miko-character-usage-guidelines https://miko.aituberonair.com/#terms\n"
                                  "Source:      " + miko_link + "\n"
                                  "Attribution: " + miko_credit + "\n";
    return {
        {"TSUKUYOMI CHAN", "ja", "UNKNOWN", "LicenseRef-tsukuyomi-chan-corpus", tsukuyomi_credit, tsukuyomi_link, 1,
         tsukuyomi_text},
        {"MIKO", "ja", "UNKNOWN", "LicenseRef-miko-character-usage-guidelines", miko_credit, miko_link, 1, miko_text},
        {"AURORA", "en-gb", "FREE", "public-domain", "", "https://example.org/voices/aurora", 1},
        {"MERIDIAN", "es", "CREDIT", "CC-BY-4.0", "Meridian voice by the Example Choir (CC BY 4.0)",
         "https://example.org/voices/meridian", 1},
        {"EXAMPLE-CHORUS-MEDIUM", "en-us", "NC", "CC-BY-NC-SA-4.0", "", "https://example.org/voices/chorus", 120},
        {"STUDY", "en-us", "RESEARCH", "research-only", "", "https://example.org/voices/study", 1},
        {"MY VOICE", "en-us", "", "", "", "", 1},
    };
}

} // namespace pun::ui
