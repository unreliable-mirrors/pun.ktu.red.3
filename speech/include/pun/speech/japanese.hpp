// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Japanese through OpenJTalk (issue #395, ADR 0417): kanji and kana to the
// reading Piper's and piper-plus's Japanese voices were trained on. OpenJTalk
// (MeCab, NJD, JPCommon) with pyopenjtalk-plus's accent rules, as piper-plus's
// front end runs them (third_party/piper-plus), reading the dictionary a
// VOICES JAPANESE pack installs (voices/openjtalk-dic). Without it, Japanese
// is as before: japanese_available() is false and read_japanese() fails.
//
// A text gives, per sentence:
//   - OpenJTalk's phones, each with its label's A1/A2/A3 (where its mora is
//     in its accent phrase);
//   - the phonemes of upstream Piper's `phoneme_type: "japanese"` voices
//     (piper1-gpl's phonemize_japanese.py: IPA with ↑ ↓ # , . ?);
//   - the tokens of piper-plus's voices (its Japanese front end: phones,
//     ^ _ # [ ] $, the N variants and the question markers ? ?! ?. ?~, each
//     with its prosody features A1/A2/A3);
//   - the morae (a Japanese syllable is a mora), each with its katakana and
//     its span in each of the three;
//   - the words, with their reading in katakana.
//
// Takes milliseconds, allocates and locks: a worker thread, never the audio
// thread. OpenJTalk is shared: calls from several threads wait for each
// other. Nothing here throws.

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace pun::speech {

// The dictionary's folder, as a VOICES pack unpacks it beside its voices
// (ADR 0417): "<voices folder>/openjtalk-dic".
inline constexpr const char* japanese_dictionary_folder_name = "openjtalk-dic";

// Where the OpenJTalk dictionary is (NAIST-JDIC compiled for UTF-8: sys.dic,
// unk.dic, matrix.bin, char.bin). Loaded when first needed. A different
// folder, or "", lets go of the one loaded: call it with "" before replacing
// the folder (Windows can't move a folder whose files are open).
void set_japanese_dictionary(const std::string& folder);

// Whether the dictionary set is there and loads (it is loaded here when it
// isn't yet). False when none is set.
[[nodiscard]] bool japanese_available();

namespace japanese {

inline constexpr std::size_t none = static_cast<std::size_t>(-1);

// [begin, end): indices into one of a Sentence's lists, or bytes of the text.
struct Span {
    std::size_t begin = 0;
    std::size_t end = 0;

    [[nodiscard]] bool empty() const noexcept { return begin == end; }
    friend bool operator==(const Span&, const Span&) = default;
};

// One of OpenJTalk's phones.
struct Phone {
    std::string phone;   // "a", "ky", "N", "cl"; a devoiced vowel in capitals ("U"); "pau" for a pause
    int a1 = 0;          // its mora's place relative to the accent nucleus (0: the nucleus)
    int a2 = 0;          // ... from the accent phrase's start (1, 2, ...)
    int a3 = 0;          // ... from its end (1: the last)
    std::size_t mora = none; // into Sentence::morae; none for a pause
    Span piper;              // in Sentence::piper (a pause: its ",")
    Span plus;               // in Sentence::plus (a pause: its "_")
};

struct Mora {
    std::string kana;           // katakana: "キョ", "ー", "ン", "ッ"
    std::size_t word = none;    // into Sentence::words
    std::size_t accent_phrase = 0; // counting from 0 in the sentence
    bool nucleus = false;       // the accent nucleus: the pitch falls after it
    Span phones;                // in Sentence::phones
    Span piper;                 // in Sentence::piper
    Span plus;                  // in Sentence::plus
};

struct Word {
    std::string text;    // as OpenJTalk read it (MeCab's, after its normalising: digits and letters full-width)
    std::string reading; // katakana
    Span bytes;          // in the text read; empty when `text` isn't there as written ("123" read as "１２３")
};

// A token of piper-plus's inventory.
struct PlusToken {
    std::string token;  // readable: "ky", "N_m", "?!", "^", "]"
    std::string symbol; // its key in a piper-plus voice's phoneme_id_map: the token, or its private-use character (UTF-8)
    int a1 = 0;         // its prosody features (the phone's A1/A2/A3; 0 for ^ _ # [ ] $ and the question markers)
    int a2 = 0;
    int a3 = 0;
};

struct Sentence {
    Span bytes;                     // in the text read, without the spaces around it
    std::vector<Phone> phones;      // pauses included
    std::vector<Mora> morae;
    std::vector<Word> words;        // the ones with morae
    std::vector<std::string> piper; // upstream Piper's: one code point each (UTF-8); no ^ or $ (the voice adds them)
    std::vector<PlusToken> plus;    // piper-plus's: ^ first, $ or a question marker last
    std::string kana;               // the morae's kana, a pause as "、"
    bool question = false;          // OpenJTalk read it as a question
};

struct Result {
    bool ok = false;
    std::string message; // English, for the log; empty when ok
    std::vector<Sentence> sentences; // none for text with nothing to say

    [[nodiscard]] explicit operator bool() const noexcept { return ok; }
};

// Text (UTF-8, at most speech::max_text_bytes) split into sentences at
// 。．！？!? (with the closing brackets and quotes after them), each read by
// OpenJTalk. Fails without the dictionary, or for text that isn't UTF-8 or is
// too long.
Result read(std::string_view text);

} // namespace japanese
} // namespace pun::speech
