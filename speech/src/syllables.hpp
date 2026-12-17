// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The two halves of syllable marks (issue #347), without eSpeak NG: where a
// word's phonemes divide, and where its spelling does.

#include <pun/speech/speech.hpp>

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

// Quoted words are one note (issue #412, ADR 0433): a quotation in a text.
// Its marks: "...", the curly ones (any of " “ ” closes any), Japanese 「...」
// and 『...』. Inside one, the other marks are text (one level, no nesting);
// single quotes are no marks (apostrophes: "don't"). Unclosed: to the text's end.
struct Quotation {
    std::size_t open = 0;  // the opening mark's first byte
    std::size_t begin = 0; // the words inside, [begin, end), bytes
    std::size_t end = 0;
};
// In order, each with something inside; none when the text isn't UTF-8.
std::vector<Quotation> quotations(std::string_view text);

// Each quotation's syllables in `speech` (`text`'s) joined into one: one note
// says them all. Its text the quotation's words as typed (spaces run
// together), its vowel the last one's (a held note holds the last vowel).
// A syllable is inside when its word begins at the opening mark or after.
void join_quotations(std::string_view text, Speech& speech);

} // namespace pun::speech
