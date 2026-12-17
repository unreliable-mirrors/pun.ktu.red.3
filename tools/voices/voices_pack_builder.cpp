// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// make_voices_pack (issue #349, #392, #400; ADR 0413, 0414, 0415): the VOICES packs
// builder. Run it through scripts/make-voices-pack.ps1 (or .sh) with the
// recipe to build (tools/voices/packs/<pack>.json: starter, ...).
//
//   make_voices_pack --pack <recipe.json> | --recipes <folder holding pack.json>
//                    --sources <folder> --out <folder> [--only a,b]
//
// A recipe (tools/voices/packs/starter.json and the others):
//   { "name": "VOICES STARTER", "version": "1.0.0", "credits": "...", "readme": "...",
//     "voices": [ { "model": "en_US-ljspeech-medium.onnx",
//                   "name": "..." (optional),
//                   "dataset": "LJ Speech 1.1 ...",
//                   "licence": "public-domain",   (the recordings')
//                   "licence_url": "https://...",
//                   "base": "none" | { "voice": "...", "licence": "CC0-1.0" },
//                   "source": "https://huggingface.co/...",
//                   "credit": "..." (optional: the short credit line ABOUT shows; issue #404),
//                   "attribution": "..." (optional),
//                   "model_card": "<file in the sources>" (optional),
//                   "language": "en" (optional: a piper-plus voice's, the language
//                                 this pack's copy speaks; issue #398, ADR 0418) }, ... ],
//     "data": [ { "folder": "openjtalk-dic",           (optional; issue #395, ADR 0417)
//                 "from": "<folder in the sources>",
//                 "description": "...", "licence": "BSD-3-Clause", "licence_url": "https://...",
//                 "source": "https://...",
//                 "licence_text": "COPYING" (optional: a file in that folder or the sources) }, ... ] }
//
// Each data folder's files go into the pack under its folder name (they
// unpack beside the voices), with a `<folder>.licence.txt` written as a
// voice's is, and a line in the README.
//
// For each voice (every licence goes in; issue #392, ADR 0415): its licence
// and its base ("none", or a voice and its licence; "unknown" when not
// documented) required; its status (FREE, CREDIT, NC, RESEARCH, UNKNOWN,
// RESERVED: pun::platform::voice_licence_status, the more restrictive of its
// licence's and its base's) recorded in pack.json; its model and
// <model>.json read from the sources folder; a `<model stem>.licence.txt`
// written with the dataset, licences, status, source, attribution and the
// model card. README.txt: the recipe's readme, then each voice with its
// status and licence. Then pun-<name>-<version>.punk3pack in the output
// folder (VoicePack::write), checked as the app will (VoicePack::check), and
// a report (build-report.txt).
// --only takes model stems ("en_US-ljspeech-medium") or names.
//
// Each voice's speaking pitch (issue #407, ADR 0433 decision 16): measured by
// the caller's PitchMeasure (the tool: the voice speaking a test text, its
// default speaker for a voice of several; speech/voice_pitch.hpp) into
// pack.json's `pitch` (Hz), from which the app shows HIGH, MID or LOW; one
// that can't be measured gets none, and the report says so. --no-pitch: none.

#include "voices_pack_builder.hpp"

#include <pun/platform/voice_pack.hpp>

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <ostream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace p = pun::platform;

namespace {

std::string text_of(const juce::var& v, const char* key)
{
    return v[key].isString() ? v[key].toString().trim().toStdString() : std::string();
}

// Paths from and to UTF-8 (issue #400): a recipe's names, the arguments and
// the report are UTF-8; std::string paths would go through the ANSI code page
// on Windows ("tugão" looked for as "tugÃ£o").
fs::path from_utf8(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())); }

std::string utf8_of(const fs::path& path)
{
    const std::u8string s = path.u8string();
    return std::string(s.begin(), s.end());
}

juce::File to_juce(const fs::path& path) { return juce::File(juce::String::fromUTF8(utf8_of(path).c_str())); }

std::string lower(std::string s)
{
    for (char& c : s) {
        c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    }
    return s;
}

std::vector<std::string> split(const std::string& list)
{
    std::vector<std::string> out;
    std::stringstream in(list);
    for (std::string item; std::getline(in, item, ',');) {
        if (!item.empty()) {
            out.push_back(lower(item));
        }
    }
    return out;
}

std::string megabytes(std::uintmax_t bytes)
{
    char text[32];
    std::snprintf(text, sizeof text, "%.1f MB", static_cast<double>(bytes) / 1.0e6);
    return text;
}

std::string status_meaning(p::VoiceLicenceStatus status)
{
    switch (status) {
    case p::VoiceLicenceStatus::free: return "free to use";
    case p::VoiceLicenceStatus::credit: return "free to use, crediting it as its licence asks";
    case p::VoiceLicenceStatus::non_commercial: return "non-commercial: a song made with it may not be sold";
    case p::VoiceLicenceStatus::research: return "research only: not for songs you release";
    case p::VoiceLicenceStatus::unknown: return "its licence isn't documented: ask its makers before releasing a song made with it";
    case p::VoiceLicenceStatus::reserved: return "all rights reserved: not for songs you release";
    }
    return {};
}

} // namespace

namespace pun::tools {

int make_voices_pack(const std::vector<std::string>& args, std::ostream& report_to, std::ostream& err,
                     const PitchMeasure& measure)
{
    const auto fail = [&err](const std::string& message) {
        err << "make_voices_pack: " << message << "\n";
        return 1;
    };
    fs::path pack_file;
    fs::path sources;
    fs::path out;
    std::vector<std::string> only;
    bool no_pitch = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        const auto value = [&]() -> std::string { return i + 1 < args.size() ? args[++i] : std::string(); };
        if (arg == "--pack") {
            pack_file = from_utf8(value());
        } else if (arg == "--recipes") {
            pack_file = from_utf8(value()) / "pack.json";
        } else if (arg == "--sources") {
            sources = from_utf8(value());
        } else if (arg == "--out") {
            out = from_utf8(value());
        } else if (arg == "--no-pitch") {
            no_pitch = true;
        } else if (arg == "--only") {
            only = split(value());
        } else {
            return fail("unknown argument: " + arg);
        }
    }
    if (pack_file.empty() || sources.empty() || out.empty()) {
        return fail("needs --pack (or --recipes), --sources and --out");
    }

    const juce::var def = juce::JSON::parse(to_juce(pack_file));
    if (!def.isObject()) {
        return fail("can't read " + utf8_of(pack_file));
    }
    p::VoicePackInfo info;
    info.name = text_of(def, "name");
    info.version = text_of(def, "version");
    info.credits = text_of(def, "credits");
    if (info.name.empty() || !p::PackFile::valid_version(info.version)) {
        return fail(utf8_of(pack_file) + ": no name or version");
    }
    const auto* list = def["voices"].getArray();
    if (list == nullptr || list->isEmpty()) {
        return fail(utf8_of(pack_file) + ": no voices");
    }

    std::vector<fs::path> models;
    std::vector<p::PackTextEntry> extras;
    std::ostringstream report;
    std::ostringstream readme_voices;
    report << info.name << " " << info.version << " (make_voices_pack, ADR 0413, 0414, 0415)\n";
    for (const auto& v : *list) {
        p::PackVoice voice;
        voice.model = text_of(v, "model");
        voice.name = text_of(v, "name");
        voice.licence = text_of(v, "licence");
        voice.source = text_of(v, "source");
        voice.language = text_of(v, "language"); // a piper-plus voice's (issue #398)
        const std::string stem = voice.model.size() > 5 ? voice.model.substr(0, voice.model.size() - 5) : voice.model;
        if (!only.empty() && std::find(only.begin(), only.end(), lower(stem)) == only.end() &&
            std::find(only.begin(), only.end(), lower(voice.name)) == only.end()) {
            continue;
        }
        if (!voice.model.ends_with(".onnx") || voice.source.empty()) {
            return fail(voice.model + ": needs a model (.onnx) and a source");
        }
        // The base voice: "none" (trained from scratch) or { voice, licence }.
        std::string base_voice;
        std::string base_licence;
        const juce::var& base = v["base"];
        if (base.isObject()) {
            base_voice = text_of(base, "voice");
            base_licence = text_of(base, "licence");
            if (base_voice.empty() || base_licence.empty()) {
                return fail(voice.model + ": its base needs a voice and a licence");
            }
        } else if (!(base.isString() && base.toString() == "none")) {
            return fail(voice.model + ": say its base voice (\"none\" when trained from scratch)");
        }
        if (voice.licence.empty()) {
            return fail(voice.model + ": say its licence (\"unknown\" when it isn't documented)");
        }
        // Every voice goes in; its status says what its licence allows (issue #392).
        const p::VoiceLicenceStatus status = p::voice_licence_status(voice.licence, base_licence);
        voice.status = std::string(p::voice_licence_status_name(status));
        const std::string meaning = status_meaning(status);
        const fs::path model = sources / from_utf8(voice.model);
        fs::path config = model;
        config += ".json";
        std::error_code ec;
        if (!fs::is_regular_file(model, ec) || !fs::is_regular_file(config, ec)) {
            return fail(voice.model + ": not in " + utf8_of(sources) + " (with its .onnx.json)");
        }

        std::ostringstream licence;
        licence << voice.model << "\n\n"
                << "Dataset:     " << text_of(v, "dataset") << "\n"
                << "Licence:     " << voice.licence << " " << text_of(v, "licence_url") << "\n"
                << "Base voice:  " << (base_voice.empty() ? "none (trained from scratch)" : base_voice + ", " + base_licence)
                << "\n"
                << "Source:      " << voice.source << "\n";
        licence << "Status:      " << voice.status << ": " << meaning << "\n";
        if (const auto credit = text_of(v, "credit"); !credit.empty()) {
            licence << "Credit:      " << credit << "\n";
        }
        if (const auto attribution = text_of(v, "attribution"); !attribution.empty()) {
            licence << "Attribution: " << attribution << "\n";
        }
        if (const auto card = text_of(v, "model_card"); !card.empty()) {
            const juce::File file = to_juce(sources / from_utf8(card));
            if (!file.existsAsFile()) {
                return fail(voice.model + ": its model card " + card + " isn't in the sources");
            }
            licence << "\n---- " << card << " ----\n" << file.loadFileAsString().toStdString();
        }
        voice.licence_file = stem + ".licence.txt";
        extras.push_back({voice.licence_file, licence.str()});
        // Its speaking pitch (issue #407): the app's HIGH / MID / LOW.
        std::string pitch_note;
        if (measure && !no_pitch) {
            voice.pitch = measure(model, voice.language);
            char hz[48];
            std::snprintf(hz, sizeof hz, "%.1f Hz", voice.pitch);
            pitch_note = voice.pitch > 0.0 ? std::string("  pitch ") + hz : std::string("  pitch NOT MEASURED");
        }
        report << "  " << voice.model << "  " << megabytes(fs::file_size(model, ec)) << "  " << voice.licence
               << (base_voice.empty() ? "" : ", base " + base_voice + " " + base_licence)
               << "  " << voice.status << pitch_note << "\n";
        readme_voices << "  " << stem << "  " << voice.status << "  " << voice.licence
                      << (base_voice.empty() ? "" : " (base " + base_voice + ": " + base_licence + ")") << "\n    "
                      << meaning << "; see " << voice.licence_file << "\n";
        info.voices.push_back(std::move(voice));
        models.push_back(model);
    }
    if (info.voices.empty()) {
        return fail("no voice left to pack (--only?)");
    }
    // Data folders (issue #395, ADR 0417): each a folder of the sources, with
    // its licence; a `<folder>.licence.txt` written as a voice's is.
    std::vector<fs::path> data_folders;
    std::ostringstream readme_data;
    if (const auto* data = def["data"].getArray(); data != nullptr) {
        for (const auto& d : *data) {
            p::PackData item;
            item.folder = text_of(d, "folder");
            item.licence = text_of(d, "licence");
            item.source = text_of(d, "source");
            const std::string from = text_of(d, "from");
            if (item.folder.empty() || from.empty() || item.licence.empty() || item.source.empty()) {
                return fail("a data folder needs a folder, from (in the sources), a licence and a source");
            }
            const fs::path dir = sources / from_utf8(from);
            std::error_code ec;
            if (!fs::is_directory(dir, ec)) {
                return fail(item.folder + ": " + utf8_of(dir) + " isn't a folder");
            }
            std::uintmax_t bytes = 0;
            for (const auto& e : fs::directory_iterator(dir, ec)) {
                std::error_code e2;
                bytes += e.is_regular_file(e2) ? e.file_size(e2) : 0;
            }
            std::ostringstream licence;
            licence << item.folder << "/\n\n"
                    << "What:        " << text_of(d, "description") << "\n"
                    << "Licence:     " << item.licence << " " << text_of(d, "licence_url") << "\n"
                    << "Source:      " << item.source << "\n";
            if (const auto text = text_of(d, "licence_text"); !text.empty()) {
                const fs::path in_dir = dir / from_utf8(text);
                const juce::File file = to_juce(fs::is_regular_file(in_dir, ec) ? in_dir : sources / from_utf8(text));
                if (!file.existsAsFile()) {
                    return fail(item.folder + ": its licence text " + text + " isn't in " + from + " or the sources");
                }
                licence << "\n---- " << text << " ----\n" << file.loadFileAsString().toStdString();
            }
            item.licence_file = item.folder + ".licence.txt";
            extras.push_back({item.licence_file, licence.str()});
            report << "  " << item.folder << "/  " << megabytes(bytes) << "  " << item.licence << "\n";
            readme_data << "  " << item.folder << "/  " << item.licence << "; see " << item.licence_file << "\n";
            info.data.push_back(std::move(item));
            data_folders.push_back(dir);
        }
    }
    // The README: the recipe's text, then the voices with their licences (ADR 0414).
    std::string readme = text_of(def, "readme");
    if (!readme.empty() && !readme.ends_with("\n")) {
        readme += "\n";
    }
    readme += (readme.empty() ? "" : "\n") +
              std::string("Voices (status, licence; voice licences vary: read a voice's before releasing a song made with it):\n") +
              readme_voices.str();
    if (!info.data.empty()) {
        readme += "\nData (unpacked beside the voices):\n" + readme_data.str();
    }
    extras.push_back({"README.txt", readme});

    std::string stem;
    for (const char c : lower(info.name)) {
        stem += c == ' ' ? '-' : c;
    }
    const fs::path pack = out / from_utf8("pun-" + stem + "-" + info.version + std::string(p::PackFile::extension));
    if (const auto written = p::VoicePack::write(pack, info, models, extras, data_folders); !written.ok) {
        return fail(utf8_of(pack) + ": " + written.reason);
    }
    if (const auto checked = p::VoicePack::check(pack); !checked) {
        return fail(utf8_of(pack) + " doesn't check: " + checked.reason + " " + checked.detail);
    }
    std::error_code ec;
    report << "Pack: " << utf8_of(pack) << "  " << megabytes(fs::file_size(pack, ec)) << ", checked\n";
    report_to << report.str();
    std::ofstream(out / "build-report.txt") << report.str();
    return 0;
}

} // namespace pun::tools
