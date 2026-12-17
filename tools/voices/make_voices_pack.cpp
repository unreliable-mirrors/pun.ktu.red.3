// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// make_voices_pack (issue #349, #392; ADR 0413, 0414, 0415): the VOICES packs
// builder (voices_pack_builder.cpp). Run it through scripts/make-voices-pack.ps1
// (or .sh) with the recipe to build (tools/voices/packs/<pack>.json).
//
// Its arguments as UTF-8 (issue #400): on Windows from the wide command line,
// so a folder with a name outside the ANSI code page is found.
//
// Each voice's speaking pitch (issue #407): the voice speaks the test text
// here (speech::speaking_pitch, three takes), through the ONNX Runtime copied
// beside this program, or the one --runtime <file> names. Without a runtime
// the build fails, unless --no-pitch.

#include "voices_pack_builder.hpp"

#include <pun/speech/japanese.hpp>
#include <pun/speech/speech.hpp>
#include <pun/speech/voice_pitch.hpp>

#include <juce_core/juce_core.h>

#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::string utf8_of(const fs::path& path)
{
    const std::u8string s = path.u8string();
    return std::string(s.begin(), s.end());
}

// The voice of `model` (its default speaker) speaking in `language` (a
// piper-plus voice's copy: "en"; "" for the others), from the sources folder
// the model is in.
double measure(const fs::path& model, const std::string& language)
{
    const fs::path folder = model.parent_path();
    pun::speech::set_neural_voice_folder(utf8_of(folder));
    std::error_code e;
    if (fs::is_directory(folder / pun::speech::japanese_dictionary_folder_name, e)) {
        pun::speech::set_japanese_dictionary(utf8_of(folder / pun::speech::japanese_dictionary_folder_name));
    }
    const pun::speech::Voice* chosen = nullptr;
    const auto voices = pun::speech::neural_voices();
    for (const auto& v : voices) {
        if (!v.default_speaker || fs::path(std::u8string(v.model.begin(), v.model.end())).filename() != model.filename()) {
            continue;
        }
        const bool speaks = language.empty() || v.language.starts_with(language);
        if (chosen == nullptr || (speaks && !chosen->language.starts_with(language))) {
            chosen = &v;
        }
    }
    return chosen == nullptr ? 0.0 : pun::speech::speaking_pitch(chosen->id, chosen->language, 3);
}

int run(std::vector<std::string> args)
{
    fs::path runtime;
    bool no_pitch = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--runtime" && i + 1 < args.size()) {
            runtime = fs::path(std::u8string(args[i + 1].begin(), args[i + 1].end()));
            args.erase(args.begin() + static_cast<std::ptrdiff_t>(i), args.begin() + static_cast<std::ptrdiff_t>(i) + 2);
            --i;
        } else if (args[i] == "--no-pitch") {
            no_pitch = true;
        }
    }
    if (!no_pitch) {
        if (runtime.empty()) {
            const auto self = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
            runtime = self.getChildFile(pun::speech::neural_runtime_file()).getFullPathName().toStdString();
        }
        std::string error;
        if (!pun::speech::load_neural_runtime(utf8_of(runtime), &error)) {
            std::cerr << "make_voices_pack: can't measure the voices' pitch (issue #407): " << error
                      << " (--runtime <file>, or --no-pitch)\n";
            return 1;
        }
    }
    return pun::tools::make_voices_pack(args, std::cout, std::cerr, measure);
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
{
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        args.push_back(juce::String(argv[i]).toStdString());
    }
    return run(std::move(args));
}
#else
int main(int argc, char** argv)
{
    return run(std::vector<std::string>(argv + (argc > 0 ? 1 : 0), argv + argc));
}
#endif
