// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "SpeechKit.h"

#include <pun/platform/app_folders.hpp>
#include <pun/platform/voice_pack.hpp>

#if PUN_SPEECH_RENDER
 #include <pun/speech/japanese.hpp>
 #include <pun/speech/render_set.hpp>
 #include <pun/speech/speech.hpp>

 #include <juce_core/juce_core.h>
#endif

#include <atomic>
#include <filesystem>
#include <string>
#include <utility>

namespace pun::app {

namespace {

std::string upper(std::string s) // ASCII: an accent stays as it is
{
    for (char& c : s) {
        c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c;
    }
    return s;
}

// Issue #397: whether the voices folder has the Japanese dictionary, as last
// set (CLASSIC then reads kanji).
std::atomic<bool> dictionary_installed{false};

// Issue #403: another voices folder for a test run (--voices-folder); empty:
// AppFolder::voices. Set once at start, before any thread reads it.
std::filesystem::path& voices_folder_override()
{
    static std::filesystem::path folder;
    return folder;
}

} // namespace

std::filesystem::path voices_folder()
{
    const auto& o = voices_folder_override();
    return o.empty() ? platform::app_folder(platform::AppFolder::voices) : o;
}

void set_voices_folder(std::filesystem::path folder)
{
    voices_folder_override() = std::move(folder);
}

bool japanese_dictionary_installed() noexcept
{
    return dictionary_installed.load(std::memory_order_relaxed);
}

std::string_view licence_mark(std::string_view licence_status) noexcept
{
    using S = platform::VoiceLicenceStatus;
    const auto status = platform::voice_licence_status_from_name(licence_status);
    if (!status) {
        return {};
    }
    switch (*status) {
    case S::free:
    case S::credit: return {};
    case S::non_commercial: return "NC";
    case S::research: return "RES";
    case S::reserved: return "ARR";
    case S::unknown: return "?";
    }
    return {};
}

ui::PickItem neural_voice_item(const std::string& id, const std::string& name, const std::string& language,
                               const std::string& licence_status, const std::string& unavailable, double pitch)
{
    const std::string_view mark = licence_mark(licence_status);
    return {id, upper(name) + (mark.empty() ? std::string() : " " + std::string(mark)), "NEURAL " + upper(language),
            language, unavailable, std::string(ui::pitch_range(pitch))};
}

#if PUN_SPEECH_RENDER

namespace {

std::string utf8_of(const std::filesystem::path& path)
{
    const std::u8string s = path.u8string();
    return std::string(s.begin(), s.end());
}

std::filesystem::path path_of(const std::string& utf8)
{
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

// Whether the voices folder (or a folder in it) holds a model: only then is
// ONNX Runtime loaded, so a computer without voices never pays for it.
bool has_models(const std::filesystem::path& folder)
{
    std::error_code e;
    for (std::filesystem::recursive_directory_iterator it(folder, e), end; !e && it != end; it.increment(e)) {
        if (it.depth() > 1) {
            it.disable_recursion_pending();
            continue;
        }
        if (it->path().extension() == ".onnx") {
            return true;
        }
    }
    return false;
}

// NEURAL voices (issue #348, ADR 0412): the runtime from beside the program
// (a macOS bundle: its Frameworks folder), the voices from the voices folder.
// The OpenJTalk dictionary a VOICES JAPANESE pack unpacks beside its voices
// (issue #396, ADR 0417), when it is there; else none.
void use_japanese_dictionary(const std::filesystem::path& voices)
{
    const auto folder = voices / speech::japanese_dictionary_folder_name;
    std::error_code e;
    const bool here = std::filesystem::is_directory(folder, e);
    speech::set_japanese_dictionary(here ? utf8_of(folder) : std::string());
    dictionary_installed.store(here, std::memory_order_relaxed);
}

void find_neural_voices()
{
    const auto folder = voices_folder();
    speech::set_neural_voice_folder(utf8_of(folder));
    use_japanese_dictionary(folder);
    const std::string file = speech::neural_runtime_file();
    if (file.empty() || !has_models(folder)) {
        return;
    }
    auto dir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
 #if JUCE_MAC
    if (dir.getSiblingFile("Frameworks").getChildFile(file).existsAsFile()) {
        dir = dir.getSiblingFile("Frameworks");
    }
 #endif
    std::string error;
    if (!speech::load_neural_runtime(dir.getChildFile(file).getFullPathName().toStdString(), &error)) {
        juce::Logger::writeToLog("NEURAL voices: " + juce::String(error));
    }
}

} // namespace

// The LANGUAGE list's items, as speech::languages() has them (by name); a
// VOICES pack's language marked (issue #427, ADR 0453).
std::vector<ui::PickItem> speech_language_items()
{
    std::vector<ui::PickItem> list;
    for (const auto& l : speech::languages()) {
        list.push_back(ui::language_item(l.id, l.name, l.from_pack));
    }
    return list;
}

std::vector<ui::PickItem> speech_voice_items()
{
    std::vector<ui::PickItem> list;
    for (const auto& v : speech::voices()) {
        // Issue #425 (ADR 0449): the kind, not the gender: "CLASSIC · HIGH".
        list.push_back({v.id, upper(v.name), ui::classic_voice_detail, {}, {},
                        std::string(ui::pitch_range(v.pitch))}); // issue #407: the table's
    }
    // After the CLASSIC ones; none without voices or the runtime, and the
    // list is as before. Issue #349: read again after a VOICES pack is
    // installed (the runtime loaded then if it wasn't).
    find_neural_voices();
    const auto neural = speech::neural_voices();
    std::vector<std::pair<std::filesystem::path, double>> pitches; // issue #407: each model's, from its pack
    if (!neural.empty()) {
        for (const auto& pack : platform::installed_voice_packs(voices_folder())) {
            for (const auto& pv : pack.info.voices) {
                if (pv.pitch > 0.0) {
                    pitches.emplace_back((pack.folder / path_of(pv.model)).lexically_normal(), pv.pitch);
                }
            }
        }
    }
    for (const auto& v : neural) {
        // Its default speaker's, as measured; the others' unknown.
        double pitch = 0.0;
        if (v.default_speaker) {
            const auto model = path_of(v.model).lexically_normal();
            for (const auto& [file, hz] : pitches) {
                if (file == model) {
                    pitch = hz;
                }
            }
        }
        list.push_back(neural_voice_item(v.id, v.name, v.language, v.licence_status, v.unavailable, pitch));
    }
    // Issue #406: CLASSIC, then NEURAL; by language as the LANGUAGE list
    // names it, then by name.
    ui::order_voices(list, speech_language_items());
    return list;
}

std::vector<ui::VoiceCredit> neural_voice_credits()
{
    // Issue #401: as the VOICE list finds them (the runtime loaded if a
    // model is there), with their packs' sources and credits.
    find_neural_voices();
    std::vector<ui::InstalledVoiceFacts> voices;
    for (const auto& v : speech::neural_voices()) {
        voices.push_back({v.id, v.name, v.language, v.licence_status, v.licence});
    }
    std::vector<ui::PackVoiceFacts> packs;
    if (!voices.empty()) {
        for (const auto& pack : platform::installed_voice_packs(voices_folder())) {
            for (const auto& pv : pack.info.voices) {
                std::string text;
                if (!pv.licence_file.empty()) {
                    const auto file = juce::File(juce::String(juce::CharPointer_UTF8(utf8_of(pack.folder / pv.licence_file).c_str())));
                    text = file.loadFileAsString().toStdString();
                }
                packs.push_back({pv.model, pv.name, pv.licence, pv.status, pv.source, std::move(text)});
            }
        }
    }
    return ui::voice_credits(voices, packs);
}

platform::DataFolderUse speech_data_folder_use()
{
    // Issue #427: and the languages the packs bring, read again (a pack's
    // espeak-<code> added or gone). Their files are in memory: nothing to let go.
    return {[] { speech::set_japanese_dictionary(""); },
            [] {
                const auto folder = voices_folder();
                use_japanese_dictionary(folder);
                speech::set_neural_voice_folder(utf8_of(folder));
            }};
}

void speech_release_voices(const std::filesystem::path& folder)
{
    (void)speech::release_neural_voices(utf8_of(folder));
}

SpeechKit speech_kit()
{
    SpeechKit kit;
    kit.voices = speech_voice_items();
    kit.languages = speech_language_items();
    kit.render = [](const engine::SpeechRequest& request) {
        auto r = speech::render(request);
        return ui::SpeechWork::Result{std::move(r.speech), std::move(r.error)};
    };
    return kit;
}

#else

std::vector<ui::PickItem> speech_voice_items()
{
    return {};
}

std::vector<ui::PickItem> speech_language_items()
{
    return {};
}

std::vector<ui::VoiceCredit> neural_voice_credits()
{
    return {};
}

platform::DataFolderUse speech_data_folder_use()
{
    return {};
}

void speech_release_voices(const std::filesystem::path&) {}

SpeechKit speech_kit()
{
    return {};
}

#endif

} // namespace pun::app
