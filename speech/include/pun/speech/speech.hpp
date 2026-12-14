// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Text to speech with syllable marks (issue #347, ADR 0374): the CLASSIC
// voices, eSpeak NG, with its data compiled in. Nothing is read from disk or
// sent anywhere, and nothing is played: the caller gets samples.
//
// speak() takes milliseconds to seconds, allocates and locks: call it from a
// worker thread, never the audio thread. eSpeak NG has one global state, so
// calls from several threads wait for each other. Nothing here throws.

#include <cstddef>
#include <string>
#include <vector>

namespace pun::speech {

struct Language {
    std::string id;   // "en-us", "pt-br": what Request::language takes
    std::string name; // "English (America)"
};

// Every language the program contains, sorted by name.
std::vector<Language> languages();

enum class VoiceKind {
    feminine,
    masculine,
    whisper, // no pitch of its own: in TUNE its breath takes on the note
};

// Every voice speaks every language (issue #362, ADR 0389).
struct Voice {
    std::string id;   // "classic/amber": what Request::voice takes, and a set stores
    std::string name; // "Amber"
    VoiceKind kind = VoiceKind::masculine;
};

// The feminine ones first, then the masculine ones, then the whisper.
std::vector<Voice> voices();

// eSpeak NG's plain voice, as before there were others.
inline constexpr const char* plain_voice = "classic";

inline constexpr int min_words_per_minute = 80;
inline constexpr int max_words_per_minute = 450;
inline constexpr int default_words_per_minute = 175;

// The longest text speak() takes, in bytes of UTF-8.
inline constexpr std::size_t max_text_bytes = 16384;

struct Request {
    std::string text; // UTF-8, spoken as plain text (no markup)
    std::string language = "en-us";
    int words_per_minute = default_words_per_minute; // clamped to the range above
    std::string voice = plain_voice;
};

struct Word {
    std::string text;      // as written, without the punctuation around it
    std::size_t begin = 0; // its bytes in Request::text
    std::size_t end = 0;
};

// Positions are samples in Speech::audio; end is one past the last.
// Syllables are in order and don't overlap; start <= vowel_start < vowel_end <= end.
struct Syllable {
    // Its part of the word's spelling: a word's syllables joined give the word
    // (after any vowelless word spoken with it, "v " in Czech "v Praze"). The
    // split is a guess at where a reader would put it. When the spelling has
    // no part for each syllable ("20"), the first has it all, the rest "".
    std::string text;
    std::string phonemes; // IPA
    std::size_t word = 0; // index into Speech::words
    std::size_t start = 0;
    std::size_t end = 0;
    std::size_t vowel_start = 0; // the part to hold for a long note
    std::size_t vowel_end = 0;
    bool stressed = false;
};

struct Speech {
    std::vector<float> audio; // mono, -1 to 1
    double sample_rate = 0.0; // 22050
    std::vector<Word> words;
    std::vector<Syllable> syllables; // one per vowel sound
};

enum class Error {
    none,
    unknown_language, // not one of languages()
    unknown_voice,    // not one of voices()
    invalid_text,     // not UTF-8
    text_too_long,    // over max_text_bytes
    engine_failed,    // eSpeak NG or memory; see Result::message
};

struct Result {
    Error error = Error::none;
    std::string message; // English, for the log; empty when ok
    Speech speech;       // empty on an error

    bool ok() const noexcept { return error == Error::none; }
};

// The same request always gives the same result. Text with nothing to say
// (empty, only punctuation) is no error: the audio and the marks are empty.
Result speak(const Request& request) noexcept;

} // namespace pun::speech
