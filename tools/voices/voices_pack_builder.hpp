// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The VOICES packs builder (issue #349, #392, #400; ADR 0413, 0414, 0415),
// as a function: make_voices_pack (the tool) runs it on its arguments, the
// platform tests on a recipe of their own. Its recipe and arguments:
// voices_pack_builder.cpp.

#pragma once

#include <ostream>
#include <string>
#include <vector>

namespace pun::tools {

// Builds the pack `args` ask for (UTF-8, without the program's name: --pack
// <recipe.json> | --recipes <folder>, --sources, --out, --only); its report
// to `report`, a failure to `err`. 0 when the pack is written and checked.
int make_voices_pack(const std::vector<std::string>& args, std::ostream& report, std::ostream& err);

} // namespace pun::tools
