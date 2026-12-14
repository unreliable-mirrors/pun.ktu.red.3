// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The two halves of syllable marks (issue #347), without eSpeak NG: where a
// word's phonemes divide, and where its spelling does.

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pun::speech {

enum class Sound { vowel, liquid, obstruent, nasal, other };

struct Phoneme {
    Sound sound = Sound::other;
    std::string ipa;
    bool stressed = false;
    std::size_t start = 0; // samples
    std::size_t end = 0;
};

// The index of the first phoneme of each syllable after the first: one
// syllable per vowel, each starting with the consonant before its vowel, or
// two when they begin a syllable together (a stop or fricative and a liquid:
// "a-pron"). "ng" always ends a syllable.
std::vector<std::size_t> syllable_starts(std::span<const Phoneme> word);

// Splits a word's spelling into `count` parts that join to the word. When it
// can't (fewer letters than syllables, digits), the first part is the word
// and the rest are empty.
std::vector<std::string> split_spelling(std::string_view word, std::size_t count);

// UTF-8. Nothing when the text isn't valid.
struct CodePoint {
    char32_t value = 0;
    std::size_t begin = 0; // byte
    std::size_t end = 0;
};
std::optional<std::vector<CodePoint>> decode_utf8(std::string_view text);

} // namespace pun::speech
