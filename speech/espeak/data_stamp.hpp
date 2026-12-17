// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// eSpeak NG dictionaries from VOICES packs (issue #427, ADR 0453): a pack's
// data folder `espeak-<code>` holds a dictionary compiled by make_speech_data
// and a stamp naming the phoneme tables it was compiled against. A dictionary
// stores phonemes by their numbers in those tables, so it only fits a program
// whose tables are the same: the speech library compares the stamp with its
// own tables' and ignores a folder whose stamp differs. Shared by the tool and
// the library, so both write and read the same text.
//
//   espeak-hy/hy_dict     the compiled dictionary (eSpeak NG's own name)
//   espeak-hy/hy_lang     the language's voice file (eSpeak NG's lang/ine/hy)
//   espeak-hy/stamp       one line: stamp() of the tables
//   espeak-hy/NOTICE.txt  what it is, where it came from, its licence
//   espeak-hy/LICENCE.txt eSpeak NG's licence (GPL-3.0)

#include <cstdint>
#include <string>
#include <string_view>

namespace pun::speech::espeak_data {

inline constexpr std::string_view folder_prefix = "espeak-";
inline constexpr std::string_view dictionary_suffix = "_dict";
inline constexpr std::string_view language_suffix = "_lang";
inline constexpr std::string_view stamp_file = "stamp";

// "pun.ktu.red.3 espeak-ng phonemes 0123456789abcdef": FNV-1a (64 bits) of
// the compiled tables phontab, phonindex and phondata, each after its size.
inline std::string stamp(std::string_view phontab, std::string_view phonindex, std::string_view phondata)
{
    std::uint64_t hash = 14695981039346656037ull;
    const auto add = [&hash](std::string_view bytes) {
        for (const char c : bytes) {
            hash ^= static_cast<std::uint64_t>(static_cast<unsigned char>(c));
            hash *= 1099511628211ull;
        }
    };
    for (const std::string_view table : {phontab, phonindex, phondata}) {
        add(std::to_string(table.size()));
        add(table);
    }
    std::string hex(16, '0');
    for (std::size_t i = 0; i < 16; ++i)
        hex[15 - i] = "0123456789abcdef"[(hash >> (4 * i)) & 0xfu];
    return "pun.ktu.red.3 espeak-ng phonemes " + hex;
}

} // namespace pun::speech::espeak_data
