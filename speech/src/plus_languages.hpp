// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// piper-plus's voices in the languages they speak beside Japanese (issue
// #398, ADR 0418): English, Mandarin Chinese, Spanish, French and Portuguese,
// each read by piper-plus's own front end (third_party/piper-plus), its
// tokens laid out as piper-plus's training data has them.
//
// English and Mandarin read data a VOICES pack installs beside its voices
// (`<voices folder>/piper-plus-en`: the CMU dictionary; `piper-plus-zh`:
// pypinyin's tables); Spanish, French and Portuguese are rules alone. The data
// is read into memory when first needed (a few hundred milliseconds), and
// again when its files change; no file stays open.
//
// A worker thread, never the audio thread: this allocates, reads files and
// locks. Nothing here throws.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pun::speech::plus {

struct LanguageInfo {
    std::string_view code;     // its key in a voice's language_id_map: "en"
    std::string_view language; // Voice::language's: one of languages() ("en-us"), else the code ("zh")
    std::string_view tag;      // the voice list's: "EN" in "Tsukuyomi (EN)"
    std::string_view name;     // "ENGLISH", in NEEDS ENGLISH DATA
    std::string_view folder;   // its data's folder in the voices folder; "" when it has none
    std::span<const std::string_view> files; // the files it needs there
};

// Japanese first (OpenJTalk, japanese.hpp; its data the dictionary), then
// English, Mandarin, Spanish, French, Portuguese.
std::span<const LanguageInfo> languages() noexcept;
// One of them by its code ("en"); null for another.
const LanguageInfo* find(std::string_view code) noexcept;

// Whether a language's data files are in `voices_folder` (they aren't read);
// true for a language without data. Not for Japanese (japanese_available()).
[[nodiscard]] bool data_installed(const LanguageInfo& language, const std::filesystem::path& voices_folder);

// "NEEDS ENGLISH DATA".
[[nodiscard]] std::string needs_data(const LanguageInfo& language);

// Where a Mandarin text's code point's tokens are (read() gives one for each).
struct CharSpan {
    std::size_t begin = 0; // in Tokens::phonemes; begin == end: none
    std::size_t end = 0;
    std::size_t byte = 0;  // the code point's bytes in the text read
    std::size_t byte_end = 0;
    bool chinese = false;  // a character read as a syllable
    bool initial = false;  // its first token is the syllable's initial consonant
    std::string pinyin;    // "hao3": its pinyin as normalised there (y and w dropped: "i1" for yi1), and its tone
};

struct Tokens {
    std::vector<char32_t> phonemes; // piper-plus's tokens; one of several characters as its private-use code point
    std::vector<int> prosody;       // A1, A2, A3 for each token (piper-plus's runtime's computeNonJaProsody)
    std::vector<CharSpan> chars;    // Mandarin: one per code point of the text; else empty
};

struct ReadResult {
    bool ok = false;
    std::string message; // English, for the log
    Tokens tokens;

    [[nodiscard]] explicit operator bool() const noexcept { return ok; }
};

// `text` (UTF-8) read by the language's front end, with its data from
// `voices_folder` (loaded when it isn't, or its files changed). Fails for
// Japanese, without the data or when it doesn't load, and for text that isn't
// UTF-8.
ReadResult read(const LanguageInfo& language, std::string_view text, const std::filesystem::path& voices_folder);

// The same, with the data from `folder` itself (the tests'; the CMU
// dictionary's file in it, or the pinyin tables').
ReadResult read_with_data(const LanguageInfo& language, std::string_view text, const std::filesystem::path& folder);

// Forgets the data loaded (the next read loads it again).
void forget_data();

} // namespace pun::speech::plus
