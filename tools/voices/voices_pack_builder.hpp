// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The VOICES packs builder (issue #349, #392, #400; ADR 0413, 0414, 0415),
// as a function: make_voices_pack (the tool) runs it on its arguments, the
// platform tests on a recipe of their own. Its recipe and arguments:
// voices_pack_builder.cpp.

#pragma once

#include <filesystem>
#include <functional>
#include <ostream>
#include <string>
#include <vector>

namespace pun::tools {

// Measures a voice's speaking pitch (issue #407, ADR 0433 decision 16): its
// model in the sources and the language the recipe names for it ("" when
// none); its Hz (speech::speaking_pitch), 0 when it can't (no runtime, a
// whisper). The tool's speaks the voice; the tests' make one up.
using PitchMeasure = std::function<double(const std::filesystem::path& model, const std::string& language)>;

// Builds the pack `args` ask for (UTF-8, without the program's name: --pack
// <recipe.json> | --recipes <folder>, --sources, --out, --only, --no-pitch);
// its report to `report`, a failure to `err`. Each voice's pitch by `measure`
// (none given, or --no-pitch: none written). 0 when the pack is written and
// checked.
int make_voices_pack(const std::vector<std::string>& args, std::ostream& report, std::ostream& err,
                     const PitchMeasure& measure = {});

} // namespace pun::tools
