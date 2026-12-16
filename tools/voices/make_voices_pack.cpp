// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// make_voices_pack (issue #349, #392; ADR 0413, 0414, 0415): the VOICES packs
// builder (voices_pack_builder.cpp). Run it through scripts/make-voices-pack.ps1
// (or .sh) with the recipe to build (tools/voices/packs/<pack>.json).
//
// Its arguments as UTF-8 (issue #400): on Windows from the wide command line,
// so a folder with a name outside the ANSI code page is found.

#include "voices_pack_builder.hpp"

#include <juce_core/juce_core.h>

#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
{
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        args.push_back(juce::String(argv[i]).toStdString());
    }
    return pun::tools::make_voices_pack(args, std::cout, std::cerr);
}
#else
int main(int argc, char** argv)
{
    std::vector<std::string> args(argv + (argc > 0 ? 1 : 0), argv + argc);
    return pun::tools::make_voices_pack(args, std::cout, std::cerr);
}
#endif
