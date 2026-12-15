// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "SpeechKit.h"

#if PUN_SPEECH_RENDER
 #include <pun/platform/app_folders.hpp>
 #include <pun/speech/render_set.hpp>
 #include <pun/speech/speech.hpp>

 #include <juce_core/juce_core.h>

 #include <filesystem>
#endif

#include <string>
#include <utility>

namespace pun::app {

#if PUN_SPEECH_RENDER

namespace {

std::string utf8_of(const std::filesystem::path& path)
{
    const std::u8string s = path.u8string();
    return std::string(s.begin(), s.end());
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
void find_neural_voices()
{
    const auto folder = platform::app_folder(platform::AppFolder::voices);
    speech::set_neural_voice_folder(utf8_of(folder));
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

namespace {

std::string upper(std::string s) // ASCII: an accent stays as it is
{
    for (char& c : s) {
        c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c;
    }
    return s;
}

} // namespace

std::vector<ui::PickItem> speech_voice_items()
{
    std::vector<ui::PickItem> list;
    for (const auto& v : speech::voices()) {
        list.push_back({v.id, upper(v.name),
                              v.kind == speech::VoiceKind::feminine    ? "FEMININE"
                              : v.kind == speech::VoiceKind::masculine ? "MASCULINE"
                                                                       : "WHISPER",
                              {}});
    }
    // After the CLASSIC ones; none without voices or the runtime, and the
    // list is as before. Issue #349: read again after a VOICES pack is
    // installed (the runtime loaded then if it wasn't).
    find_neural_voices();
    for (const auto& v : speech::neural_voices()) {
        list.push_back({v.id, upper(v.name), "NEURAL " + upper(v.language), v.language});
    }
    return list;
}

SpeechKit speech_kit()
{
    SpeechKit kit;
    kit.voices = speech_voice_items();
    for (const auto& l : speech::languages()) {
        kit.languages.push_back({l.id, upper(l.name), upper(l.id), {}});
    }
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

SpeechKit speech_kit()
{
    return {};
}

#endif

} // namespace pun::app
