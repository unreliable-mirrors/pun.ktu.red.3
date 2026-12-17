// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Text to speech with syllable marks (issue #347, ADR 0374): the CLASSIC
// voices, eSpeak NG, with its data compiled in, and the NEURAL voices (issue
// #348, ADR 0412), Piper voices run by ONNX Runtime. CLASSIC reads nothing
// from disk but the dictionaries VOICES packs bring (issue #427); NEURAL
// reads the runtime and the installed voices' files. Nothing
// is sent anywhere, and nothing is played: the caller gets samples.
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
    // From an installed VOICES pack's eSpeak NG dictionary (issue #427, ADR
    // 0453), not built in: there while the pack is installed.
    bool from_pack = false;
};

// Every language the program contains, sorted by name: the built-in ones and
// those the installed VOICES packs bring (set_neural_voice_folder).
std::vector<Language> languages();

// Issue #427 (ADR 0453): a VOICES pack can bring a language's eSpeak NG
// dictionary, as the data folder `espeak-<code>` in the voices folder (made by
// make_speech_data --folders): `<code>_dict`, `<code>_lang` (its voice file)
// and `stamp`, the phoneme tables it was compiled against. Listing the voices
// folder (set_neural_voice_folder, neural_voices) adds each such language,
// CLASSIC and NEURAL voices both speak it, and drops the ones whose folder is
// gone. A folder whose stamp isn't this program's tables, or whose language
// is built in, is ignored. The files are read into memory: the folder can be
// removed at any time.
inline constexpr const char* espeak_data_folder_prefix = "espeak-";

enum class VoiceKind {
    feminine,
    masculine,
    whisper, // no pitch of its own: in TUNE its breath takes on the note
    neural,  // a Piper voice (issue #348): one language, its own
};

// Every CLASSIC voice speaks every language (issue #362, ADR 0389).
struct Voice {
    std::string id;   // "classic/amber": what Request::voice takes, and a set stores
    std::string name; // "Amber"
    VoiceKind kind = VoiceKind::masculine;
    std::string language; // NEURAL: the one it speaks ("en-us"); CLASSIC: "" (all)
    // NEURAL: its licence status ("FREE", "CREDIT", "NC", "RESEARCH",
    // "UNKNOWN", "RESERVED") and licence id ("CC-BY-NC-4.0"): the two lines of
    // `<model>.licence` beside its model, which a VOICES pack's install writes
    // (issue #392, ADR 0415); "" when there is none (a voice copied in by
    // hand) and for CLASSIC.
    std::string licence_status;
    std::string licence;
    // NEURAL: why it can't speak here now, for the VOICE list
    // ("NEEDS JAPANESE DICTIONARY": a Japanese voice without the dictionary
    // a VOICES JAPANESE pack installs, issue #396, ADR 0417); "" when it can.
    std::string unavailable;
    // Its speaking pitch in Hz (issue #407, ADR 0433 decision 16; see
    // voice_pitch.hpp): CLASSIC, as measured into the table (0 for the
    // whisper, which has none); NEURAL, 0 here: its pack measures it, and the
    // app reads it from the pack's pack.json by `model`.
    double pitch = 0.0;
    // NEURAL: its model file (a full path, UTF-8), and whether it is the
    // model's default speaker (speaker 0; a voice of one speaker is), the one
    // a pack's builder measures. CLASSIC: "", true.
    std::string model;
    bool default_speaker = true;
};

// The CLASSIC voices: the feminine ones first, then the masculine ones, then
// the whisper. Always the same.
std::vector<Voice> voices();

// ---------------------------------------------------------------------------
// NEURAL voices (issue #348, ADR 0374, 0412): Piper voices, run by ONNX
// Runtime. The runtime is a shared library beside the program, loaded when
// asked; the voices are files a VOICES pack installs (#349): <name>.onnx with
// <name>.onnx.json beside it, in a folder or the folders in it. Without the
// runtime or a voice there are none, and everything else works as before.

// The runtime's file, as it ships beside the program on this platform
// ("onnxruntime.dll"); empty where there is none (Android).
const char* neural_runtime_file() noexcept;
// Loads it from `library` (a full path). Once loaded, later calls do nothing
// and return true. False, with `error` in English, when the file is missing or
// isn't a runtime this program can use. Any thread but the audio thread.
bool load_neural_runtime(const std::string& library, std::string* error = nullptr);
[[nodiscard]] bool neural_runtime_loaded() noexcept;

// Where installed voices are looked for, read again on each call (a few
// small files): this folder and the folders in it, one level down. Voices
// whose files don't read are left out.
//
// Japanese voices (issue #396, ADR 0417): upstream Piper's `phoneme_type:
// "japanese"` and piper-plus's `"multilingual"` ones (speaking Japanese)
// read the text through OpenJTalk, and need its dictionary
// (set_japanese_dictionary, japanese.hpp): without it they are listed with
// Voice::unavailable, and speaking one fails as a voice that isn't here.
// A voice reading eSpeak NG's phonemes in a language that isn't here (no
// pack brings its dictionary, issue #427) is listed with "NEEDS <LANGUAGE>
// DATA" ("NEEDS ARMENIAN DATA").
//
// Both read the languages VOICES packs bring from the folder (above); a
// change to them waits for a speak() under way.
void set_neural_voice_folder(const std::string& folder);
// The NEURAL voices found there, by name; none without the runtime. Their ids
// are "neural/<name>" (a voice of several speakers: one per speaker,
// "neural/<name>/<speaker>").
std::vector<Voice> neural_voices();
// Issue #426 (ADR 0451): lets go of the NEURAL voice kept in memory (the last
// one spoken) when its model is in `folder` or a folder in it (empty: any),
// as its VOICES pack is removed; true when one was let go. A render under way
// finishes first (it waits for it). Any thread but the audio thread.
bool release_neural_voices(const std::string& folder);
// A voice id of the NEURAL kind, installed or not.
[[nodiscard]] bool is_neural_voice(const std::string& id) noexcept;

// eSpeak NG's plain voice, as before there were others.
inline constexpr const char* plain_voice = "classic";

inline constexpr int min_words_per_minute = 80;
inline constexpr int max_words_per_minute = 450;
inline constexpr int default_words_per_minute = 175;

// The longest text speak() takes, in bytes of UTF-8.
inline constexpr std::size_t max_text_bytes = 16384;

struct Request {
    std::string text; // UTF-8, spoken as plain text (no markup)
    std::string language = "en-us"; // a NEURAL voice speaks its own, whatever this says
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

// With a CLASSIC voice the same request always gives the same result; a
// NEURAL voice's model adds noise of its own, so each result differs a little
// (a set keeps the one it got, ADR 0374). Text with nothing to say
// (empty, only punctuation) is no error: the audio and the marks are empty.
Result speak(const Request& request) noexcept;

} // namespace pun::speech
