// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// NEURAL voices inside the speech library (issue #348, ADR 0374, 0412): the
// parts, so the tests can reach each one.
//
//   text -> eSpeak NG (the CLASSIC voice: words, syllables, phonemes)
//        -> each sentence's phonemes as a Piper voice's ids (its .onnx.json)
//        -> ONNX Runtime runs the voice's model: its audio
//        -> the CLASSIC speech's syllable marks carried onto it by aligning
//           the two audios (dynamic time warping over their spectra)

#include <pun/speech/japanese.hpp>
#include <pun/speech/speech.hpp>
#include "plus_languages.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pun::speech {

// A phoneme as Piper reads it (eSpeak NG's IPA with its stress mark), and
// where it is in the CLASSIC audio: the same samples as the syllables' marks.
// Every one eSpeak NG said, also those too short for a sample (start == end).
struct PiperPhoneme {
    std::string text;
    std::size_t start = 0;
    std::size_t end = 0;
};

// speech.cpp: eSpeak NG. `word_phonemes`, if given, gets each of the result's
// words' phonemes.
Result speak_classic(const Request& request, std::vector<std::vector<PiperPhoneme>>* word_phonemes);
// speech.cpp: the language id (one of languages()) that eSpeak NG takes for
// `name`, a voice's "espeak.voice": itself when it is one, else the language
// that also answers to it, the highest priority first ("en": "en-gb", as
// eSpeak NG's own lookup gives Piper); "" when none does.
std::string language_id(std::string_view name);
// speech.cpp (issue #427, ADR 0453): the languages the VOICES packs in
// `voices_folder` bring (espeak-<code>), added to eSpeak NG's; those whose
// folder is gone dropped. Nothing is read again while the folders are as
// before. Waits for a CLASSIC speak() under way only when something changes.
void use_pack_languages(const std::filesystem::path& voices_folder);
// speech.cpp: `id` is one of languages() (exactly, case ignored).
[[nodiscard]] bool has_language(std::string_view id);
// speech.cpp: what a voice speaking `id` without its dictionary says:
// "NEEDS ARMENIAN DATA" (its name in English for the languages VOICES packs
// bring, else "NEEDS <ID> DATA").
[[nodiscard]] std::string needs_language_data(std::string_view id);
// neural.cpp: a NEURAL voice.
// `aligned`, if given, gets the marks that aligning the audios finds, beside
// the result's own from the model's durations (to measure one by the other).
Result speak_neural(const Request& request, std::vector<Syllable>* aligned = nullptr);
// A Japanese voice (issue #396): the text read by OpenJTalk, no CLASSIC; a
// syllable a mora or CLASSIC's few joined (japanese_syllables, #434), each
// sentence one run of the model. `aligned`, if given,
// gets the marks spread over each sentence's sound by its ids alone (the
// fallback for a model without durations), to measure the others by.

namespace neural {

// --- JSON, as much as a voice's .onnx.json needs ----------------------------

struct Json {
    enum class Type { null, boolean, number, string, array, object };
    Type type = Type::null;
    bool boolean = false;
    double number = 0.0;
    std::string string;
    std::vector<Json> items;        // array; object: the values
    std::vector<std::string> keys;  // object: the keys, beside items

    [[nodiscard]] const Json* find(std::string_view key) const noexcept; // object
};
// Nothing when it isn't JSON (or nests over 64 deep).
std::optional<Json> parse_json(std::string_view text);

// --- A voice's config -------------------------------------------------------

// The phonemes a voice reads (its "phoneme_type"; issue #396, ADR 0417).
enum class Phonemes {
    espeak,   // eSpeak NG's IPA (upstream Piper, "espeak" or none)
    japanese, // OpenJTalk's, as upstream Piper's Japanese voices read them ("japanese")
    plus,     // piper-plus's tokens and prosody ("multilingual", "bilingual"): its Japanese, and its other languages (issue #398)
};

struct VoiceConfig {
    double sample_rate = 22050.0;
    Phonemes phonemes = Phonemes::espeak;
    std::int64_t language_id = 0; // plus: its language_id_map's "ja" (else its first language here), the model's `lid`
    // plus: the languages it speaks that are here (plus::languages()), by
    // code, with their `lid`s from its language_id_map (issue #398, ADR 0418)
    std::vector<std::pair<std::string, std::int64_t>> plus_languages;
    std::string espeak_voice = "en-us"; // the language its phonemes are in ("ja" for the Japanese ones)
    double noise_scale = 0.667;
    double length_scale = 1.0;
    double noise_w = 0.8;
    int speakers = 1;
    std::vector<std::pair<std::string, std::int64_t>> speaker_ids; // by name
    std::unordered_map<char32_t, std::vector<std::int64_t>> phoneme_ids;
    std::string dataset; // "lessac"
    std::string quality; // "medium"
};
// From the text of a .onnx.json. Nothing, with `error`, when it lacks what a
// voice needs (the sample rate, the phoneme ids, Piper's ^ _ $), reads
// phonemes of another kind, or is a piper-plus voice speaking none of the
// languages here (plus::languages()).
std::optional<VoiceConfig> read_config(std::string_view json, std::string* error = nullptr);

// Phonemes (UTF-8) as Piper's ids: ^, then each code point followed by _
// (the pad), then $. Code points are first decomposed (NFD, for the letters
// eSpeak NG writes), and one the voice doesn't know is left out.
std::vector<std::int64_t> phoneme_ids(const VoiceConfig& config, std::string_view phonemes);
// The same in steps: begin_ids(), then append_ids() for each piece (it returns
// where the piece's ids begin), then end_ids().
void begin_ids(const VoiceConfig& config, std::vector<std::int64_t>& ids);
std::size_t append_ids(const VoiceConfig& config, std::string_view phonemes, std::vector<std::int64_t>& ids);
void end_ids(const VoiceConfig& config, std::vector<std::int64_t>& ids);

// --- Japanese (issue #396, ADR 0417) ----------------------------------------

// One sentence of japanese::read's as a Japanese voice's model takes it: the
// ids, the prosody features (A1/A2/A3 for each id; plus voices only, else
// empty), and where each of the sentence's phones' ids are ([begin, end),
// the pads after them included; empty for a phone the voice has no id for).
struct JapaneseIds {
    std::vector<std::int64_t> ids;
    std::vector<std::int64_t> prosody; // 3 per id
    std::vector<std::pair<std::size_t, std::size_t>> phones;
};
// - japanese (upstream Piper, piper1-gpl): ^ _, each of Sentence::piper's
//   code points and _, then $; no prosody.
// - plus (piper-plus, as its training data lays the ids out:
//   piper_plus_g2p's tokens through prepare_multilingual_dataset's
//   _post_process_ids): ^ _, each token (its id-map symbol) and _ (none
//   after the pause _, itself the pad), a question's marker (? ?! ?. ?~)
//   among them, then $. A token's ids carry its A1/A2/A3; the marks, the
//   pads, ^ and $ 0.
JapaneseIds japanese_ids(const VoiceConfig& config, const japanese::Sentence& sentence);

// Each of a word's morae's part of its spelling: written in kana with a
// character a mora's, split as the morae are (は read ワ still splits);
// else the first has it all, the rest "".
std::vector<std::string> mora_spellings(const std::string& written, const std::vector<std::string>& morae);

// A sentence's syllables as a Japanese voice says them (issue #434, ADR 0454,
// as built in 0455): its morae, [begin, end) each, joined as CLASSIC's
// (eSpeak NG's) syllables are, so that a line has as many either way.
// - っ (cl) joins the mora before it, as its closing consonant.
// - ん (N) joins the mora before it, as its closing consonant, where eSpeak
//   says it as a consonant: before k, g, n, m, t, ch, ts, d, r (and their
//   y forms), before っ, and at the end of a word written with a space
//   after it or before a pause. Before p, b, s, sh, z, j, h, f, y, w or a
//   vowel eSpeak says a nasal vowel: a syllable of its own.
// - A long vowel's second half (a mora that is only the vowel before it
//   again) continues the vowel before it, in its word, where CLASSIC reads
//   it long: written ー or as the same vowel again (ねえ, ゆう, おお), or in a
//   word written with kanji (OpenJTalk's reading: 先生 センセー); おう and
//   えい written in kana (がっこう, せんせい), and a long vowel OpenJTalk
//   took from the word after (書こ+う, でしょ+う), stay two syllables, as
//   CLASSIC says them.
// Never across a pause. Every mora is in one span, in order.
std::vector<japanese::Span> japanese_syllables(const japanese::Sentence& sentence);

// --- piper-plus's other languages (issue #398, ADR 0418) -------------------

// One run of a plus voice's model in a language other than Japanese, as its
// training data lays the ids out (prepare_multilingual_dataset's
// _post_process_ids): ^ _, each token's ids followed by _ (none after an id
// that is the pad itself; a token the voice has no id for left out, with no
// pad), then $. A token's ids carry its prosody features; ^, the pads and $
// zeros. `tokens`: where each token's ids and the pads after them are
// ([begin, end); empty for one left out).
struct PlusIds {
    std::vector<std::int64_t> ids;
    std::vector<std::int64_t> prosody; // 3 per id
    std::vector<std::pair<std::size_t, std::size_t>> tokens;
};
PlusIds plus_ids(const VoiceConfig& config, const plus::Tokens& tokens);

// --- The runtime and a model ------------------------------------------------

// What a model says: the audio at the voice's rate and, when the model lets
// them be read, how many frames of it each id lasts (VITS's duration
// predictor, rounded up: the output "durations" piper-plus's export declares,
// else the tensor "/Ceil_output_0" of Piper's export).
struct Spoken {
    std::vector<float> audio;
    std::vector<float> frames; // one per id, or empty
};

// What a model is given. Its inputs are read from the model: Piper's
// (input, input_lengths, scales, sid), piper-plus's (lid, prosody_features
// [1, ids, 3]), and any other it declares, as zeros of its type and shape
// (piper-plus's speaker_embedding and its mask, off), issue #396.
struct ModelInput {
    std::span<const std::int64_t> ids;
    float noise_scale = 0.667f;
    float length_scale = 1.0f;
    float noise_w = 0.8f;
    std::int64_t speaker = 0;
    std::int64_t language = 0;              // lid
    std::span<const std::int64_t> prosody;  // 3 per id; empty: zeros
};

// The model of one voice, opened. run() may be called from any thread, one at
// a time (the caller's lock).
class Model {
public:
    virtual ~Model() = default;
    // Nothing, with `error`, when the model fails.
    virtual std::optional<Spoken> run(const ModelInput& input, std::string* error) = 0;
    // Whether run() gives the frames.
    [[nodiscard]] virtual bool durations() const noexcept = 0;
};
// Opens a model file. Nothing, with `error`, without the runtime or when the
// file is missing or isn't a Piper voice's model. `durations`: also read the
// durations, when the model has them.
std::unique_ptr<Model> open_model(const std::filesystem::path& file, std::string* error, bool durations = true);

// A model (ONNX's protobuf) with one more of its graph's outputs: the tensor
// named `tensor`, of floats. Nothing when it isn't a model or has no such
// tensor.
std::optional<std::string> with_output(std::string model, std::string_view tensor);

// --- Installed voices -------------------------------------------------------

struct InstalledVoice {
    Voice voice;                 // id, name, kind neural, language
    std::filesystem::path model; // .onnx
    std::filesystem::path config_file; // .onnx.json
    VoiceConfig config;
    std::int64_t speaker = 0;
    // A plus voice: the language this entry speaks ("ja", "en", ...; issue
    // #398), config.language_id its `lid`. "" for the others.
    std::string plus_language;
};
// The voices in `folder` and the folders in it, by name. Doesn't need the
// runtime.
//
// A piper-plus voice is listed once for each language it speaks here (issue
// #398, ADR 0418), or, with `<model>.language` beside its model (a VOICES
// pack's install writes it from the voice's entry), once in that language:
// in Japanese as "neural/<model stem>" named as before, in another as
// "neural/<model stem>-<code>" named "<name> (EN)".
inline constexpr std::string_view language_suffix = ".language";
std::vector<InstalledVoice> find_voices(const std::filesystem::path& folder);

// --- Alignment --------------------------------------------------------------

// Where the times of one audio fall in another that says the same thing.
class TimeMap {
public:
    TimeMap() = default;
    TimeMap(std::vector<double> to, double hop, double offset, double from_seconds, double to_seconds);
    // A time in the first audio, in seconds from its start, to one in the
    // second. Never goes back as `seconds` goes forward.
    [[nodiscard]] double operator()(double seconds) const noexcept;

private:
    std::vector<double> to_; // for each frame of the first, the second's (fractional frame)
    double hop_ = 0.01;
    double offset_ = 0.0;
    double from_seconds_ = 0.0;
    double to_seconds_ = 0.0;
};
// Dynamic time warping over the two audios' spectra (MFCCs, 10 ms apart),
// their ends to each other's.
TimeMap align(std::span<const float> from, double from_rate, std::span<const float> to, double to_rate);

} // namespace neural
} // namespace pun::speech
