// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// eSpeak NG behind speech.hpp: one call at a time, its state set up and torn
// down around each, so a call never depends on the one before.

#include <pun/speech/speech.hpp>

#include "embedded_files.h"
#include "neural.hpp"
#include "phoneme_events.h"
#include "syllables.hpp"

#include <espeak-ng/espeak_ng.h>
#include <espeak-ng/speak_lib.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <optional>
#include <string_view>
#include <utility>

namespace pun::speech {

namespace {

struct LanguageFile {
    Language language;
    std::string file; // "gmw/en-US"
    // Its other "language" lines, with their priority (eSpeak NG: lower
    // first): gmw/en also answers to "en" (2), gmw/en-US to "en" (3).
    std::vector<std::pair<std::string, int>> aliases;
};

// The voice files' "name" and first "language" lines.
std::vector<LanguageFile> read_languages()
{
    constexpr std::string_view folder = "lang/";
    std::vector<LanguageFile> found;
    for (std::size_t i = 0; i < pun_speech_file_count; ++i) {
        const pun_speech_file& file = pun_speech_files[i];
        const std::string_view name = file.name;
        if (!name.starts_with(folder))
            continue;
        LanguageFile voice;
        voice.file = name.substr(folder.size());
        std::string_view text(reinterpret_cast<const char*>(file.data), file.size);
        while (!text.empty()) {
            const std::size_t end = std::min(text.find('\n'), text.size());
            std::string_view line = text.substr(0, end);
            text.remove_prefix(std::min(end + 1, text.size()));
            while (!line.empty() && (line.back() == ' ' || line.back() == '\r' || line.back() == '\t'))
                line.remove_suffix(1);
            if (line.starts_with("name ") && voice.language.name.empty())
                voice.language.name = line.substr(5);
            if (line.starts_with("language ")) {
                line.remove_prefix(9);
                const std::string_view id = line.substr(0, line.find(' '));
                if (voice.language.id.empty()) {
                    voice.language.id = id;
                } else {
                    std::string_view rest = line.substr(id.size());
                    while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t'))
                        rest.remove_prefix(1);
                    int priority = 0;
                    bool digits = false;
                    for (; !rest.empty() && rest.front() >= '0' && rest.front() <= '9' && priority < 100;
                         rest.remove_prefix(1)) {
                        priority = priority * 10 + (rest.front() - '0');
                        digits = true;
                    }
                    voice.aliases.emplace_back(id, digits ? priority : 5);
                }
            }
        }
        found.push_back(std::move(voice));
    }
    std::ranges::sort(found, {}, [](const LanguageFile& file) { return file.language.name; });
    return found;
}

const std::vector<LanguageFile>& language_files()
{
    static const std::vector<LanguageFile> list = read_languages();
    return list;
}

// The voices besides the plain one are eSpeak NG's variants, whose files
// CMakeLists.txt embeds (speech_variants) under the names here.
struct VoiceEntry {
    const char* id;
    const char* name;
    VoiceKind kind;
    const char* variant; // "" for none
};
constexpr VoiceEntry voice_table[] = {
    {"classic/amber", "Amber", VoiceKind::feminine, "amber"},
    {"classic/willow", "Willow", VoiceKind::feminine, "willow"},
    {"classic/silver", "Silver", VoiceKind::feminine, "silver"},
    {"classic/mist", "Mist", VoiceKind::feminine, "mist"},
    {plain_voice, "Classic", VoiceKind::masculine, ""},
    {"classic/flint", "Flint", VoiceKind::masculine, "flint"},
    {"classic/slate", "Slate", VoiceKind::masculine, "slate"},
    {"classic/hush", "Hush", VoiceKind::whisper, "hush"},
};

bool same_id(std::string_view a, std::string_view b)
{
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
    return std::ranges::equal(a, b, {}, lower, lower);
}

struct Event {
    bool word = false;        // else a phoneme
    std::size_t value = 0;    // word: the position in characters, from 0; phoneme: the record
    std::size_t sample = 0;
};

// What eSpeak NG's callbacks fill in during one speak().
struct Capture {
    std::vector<float> audio;
    std::vector<pun_phoneme> phonemes;
    std::vector<Event> events;
    bool failed = false; // out of memory
};

std::mutex engine_mutex;
Capture* capture = nullptr; // under engine_mutex

int on_phoneme(const pun_phoneme* phoneme)
{
    if (capture == nullptr)
        return -1;
    try {
        capture->phonemes.push_back(*phoneme);
        return static_cast<int>(capture->phonemes.size()) - 1;
    } catch (...) { // never through eSpeak NG's C
        capture->failed = true;
        return -1;
    }
}

int on_audio(short* samples, int count, espeak_EVENT* events)
{
    if (capture == nullptr || capture->failed)
        return 1;
    try {
        if (samples != nullptr)
            for (int i = 0; i < count; ++i)
                capture->audio.push_back(static_cast<float>(samples[i]) / 32768.0f);
        for (; events->type != espeakEVENT_LIST_TERMINATED; ++events) {
            const auto sample = static_cast<std::size_t>(std::max(events->sample, 0));
            if (events->type == espeakEVENT_WORD) {
                capture->events.push_back({true, static_cast<std::size_t>(std::max(events->text_position - 1, 0)), sample});
            } else if (events->type == espeakEVENT_PHONEME) {
                int record = -1;
                std::memcpy(&record, events->id.string, sizeof(record));
                if (record >= 0)
                    capture->events.push_back({false, static_cast<std::size_t>(record), sample});
            }
        }
        return 0;
    } catch (...) {
        capture->failed = true;
        return 1;
    }
}

// eSpeak NG set up with a voice, for one call.
class Engine {
public:
    Engine(const LanguageFile& language, const VoiceEntry& voice, int words_per_minute, Capture& target)
    {
        espeak_ng_InitializePath("pun");
        if (!check(espeak_ng_Initialize(nullptr)))
            return;
        // Blocks of a second: room for the events of any rate (220 a block).
        if (!check(espeak_ng_InitializeOutput(ENOUTPUT_MODE_SYNCHRONOUS, 1000, nullptr)))
            return;
        // "gmw/en-US+amber"
        std::string name = language.file;
        if (*voice.variant != 0)
            name += std::string("+") + voice.variant;
        if (!check(espeak_ng_SetVoiceByName(name.c_str())))
            return;
        espeak_ng_SetParameter(espeakRATE, words_per_minute, 0);
        espeak_ng_SetPhonemeEvents(1, 0);
        espeak_ng_SetRandSeed(1); // the same noise every time
        capture = &target;
        pun_espeak_phoneme_sink = on_phoneme;
        espeak_SetSynthCallback(on_audio);
    }

    ~Engine()
    {
        espeak_SetSynthCallback(nullptr);
        pun_espeak_phoneme_sink = nullptr;
        capture = nullptr;
        espeak_ng_Terminate();
    }

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    bool speak(const std::string& text)
    {
        return check(espeak_ng_Synthesize(text.c_str(), text.size() + 1, 0, POS_CHARACTER, 0,
                                          espeakCHARS_UTF8, nullptr, nullptr));
    }

    espeak_ng_STATUS status() const { return status_; }

private:
    bool check(espeak_ng_STATUS status)
    {
        if (status_ == ENS_OK)
            status_ = status;
        return status_ == ENS_OK;
    }

    espeak_ng_STATUS status_ = ENS_OK;
};

bool is_edge(char32_t c) // what a word's text is trimmed of
{
    if (c < 0x80)
        return !((c >= U'a' && c <= U'z') || (c >= U'A' && c <= U'Z') || (c >= U'0' && c <= U'9'));
    return (c >= 0x80 && c <= 0xBF && c != 0xAA && c != 0xB5 && c != 0xBA) || (c >= 0x2000 && c <= 0x206F)
        || (c >= 0x3000 && c <= 0x3002) || (c >= 0xFF01 && c <= 0xFF0F);
}

// What eSpeak NG is given: the scripts of the languages here, digits and
// punctuation. Anything else has no dictionary, so it has nothing to say, and
// its code isn't safe with every character (it reads past its buffers on some
// it doesn't know). Control characters are commands to it.
bool is_readable(char32_t c)
{
    struct Range {
        char32_t first;
        char32_t last;
    };
    constexpr Range ranges[] = {
        {0x20, 0x7E},     {0xA0, 0x24F},   // Latin
        {0x300, 0x36F},                    // accents
        {0x370, 0x3FF},   {0x1F00, 0x1FFF}, // Greek
        {0x400, 0x52F},                    // Cyrillic
        {0x5B0, 0x5EA},                    // Hebrew
        {0x60C, 0x669},                    // Arabic
        {0x900, 0x97F},                    // Devanagari
        {0x1E00, 0x1EFF},                  // Latin (Vietnamese)
        {0x2010, 0x2026}, {0x20A0, 0x20BF}, // punctuation, currencies
        {0x3001, 0x3002}, {0x3041, 0x30FF}, // kana
        {0xAC00, 0xD7A3},                  // Hangul
    };
    return c == U'\n' || std::ranges::any_of(ranges, [&](const Range& range) { return c >= range.first && c <= range.last; });
}

struct SpokenWord {
    std::size_t position = 0; // characters
    std::vector<Phoneme> phonemes;
    std::vector<PiperPhoneme> full; // its phonemes as Piper reads them, every one (issue #348)
};

// The events as words of phonemes with their time. A phoneme lasts until the
// next one or a pause (not until the next word's event, which can come before
// the sound of a last "m"); a pause belongs to none.
std::vector<SpokenWord> spoken_words(const Capture& captured, const std::vector<CodePoint>& characters)
{
    const auto digit_at = [&](std::size_t position) {
        return position < characters.size() && characters[position].value >= U'0' && characters[position].value <= U'9';
    };
    std::vector<SpokenWord> words;
    Phoneme* open = nullptr;
    const std::size_t length = captured.audio.size();
    for (const Event& event : captured.events) {
        const std::size_t sample = std::min(event.sample, length);
        if (event.word) {
            // One written word can be several spoken ones ("20"), the later ones
            // at the first's position or inside the number: they stay one.
            const bool inside_number = event.value > 0 && digit_at(event.value - 1) && digit_at(event.value);
            if (words.empty() || (event.value > words.back().position && !inside_number))
                words.push_back({event.value, {}});
            continue;
        }
        if (open != nullptr)
            open->end = sample;
        open = nullptr;
        const pun_phoneme& record = captured.phonemes[event.value];
        if (record.kind == pun_phoneme_pause)
            continue;
        if (words.empty())
            words.push_back({});
        words.back().full.push_back({record.full, sample, length});
        Phoneme phoneme;
        switch (record.kind) {
        case pun_phoneme_vowel: phoneme.sound = Sound::vowel; break;
        case pun_phoneme_liquid: phoneme.sound = Sound::liquid; break;
        case pun_phoneme_obstruent: phoneme.sound = Sound::obstruent; break;
        case pun_phoneme_nasal: phoneme.sound = Sound::nasal; break;
        default: break;
        }
        phoneme.ipa = record.ipa;
        phoneme.stressed = record.stressed != 0;
        phoneme.start = sample;
        phoneme.end = length;
        words.back().phonemes.push_back(std::move(phoneme));
        open = &words.back().phonemes.back();
    }
    for (SpokenWord& word : words) {
        for (std::size_t i = 0; i < word.full.size() && i < word.phonemes.size(); ++i)
            word.full[i].end = word.phonemes[i].end; // made one for one
        // Phonemes too short to have a sample of their own can't be marked.
        std::erase_if(word.phonemes, [](const Phoneme& phoneme) { return phoneme.end <= phoneme.start; });
        // Some languages (Lithuanian "labas") have their first l marked as a
        // syllable of its own before a vowel. It isn't one.
        constexpr std::string_view syllabic = "\u0329";
        if (word.phonemes.size() > 1 && word.phonemes[1].sound == Sound::vowel) {
            Phoneme& first = word.phonemes[0];
            if (const std::size_t sign = first.ipa.find(syllabic); sign != std::string::npos) {
                first.ipa.erase(sign, syllabic.size());
                first.sound = Sound::liquid;
                first.stressed = false;
            }
        }
    }
    std::erase_if(words, [](const SpokenWord& word) { return word.phonemes.empty(); });
    return words;
}

bool has_vowel(const std::vector<Phoneme>& phonemes)
{
    return std::ranges::any_of(phonemes, [](const Phoneme& phoneme) { return phoneme.sound == Sound::vowel; });
}

void add_syllables(std::span<const Phoneme> phonemes, const std::string& before, std::size_t word, Speech& speech)
{
    std::vector<std::size_t> starts = syllable_starts(phonemes);
    const std::vector<std::string> texts = split_spelling(speech.words[word].text, starts.size() + 1);
    starts.insert(starts.begin(), 0);
    starts.push_back(phonemes.size());
    for (std::size_t i = 0; i + 1 < starts.size(); ++i) {
        const auto part = phonemes.subspan(starts[i], starts[i + 1] - starts[i]);
        // A text without any vowel ("psst") is one syllable, held on its last sound.
        auto vowel = std::ranges::find(part, Sound::vowel, &Phoneme::sound);
        if (vowel == part.end())
            --vowel;
        Syllable syllable;
        syllable.text = (i == 0 ? before : std::string()) + texts[i];
        for (const Phoneme& phoneme : part)
            syllable.phonemes += phoneme.ipa;
        syllable.word = word;
        syllable.start = part.front().start;
        syllable.end = part.back().end;
        syllable.vowel_start = vowel->start;
        syllable.vowel_end = vowel->end;
        syllable.stressed = vowel->stressed;
        speech.syllables.push_back(std::move(syllable));
    }
}

void mark(const std::string& text, const std::vector<CodePoint>& characters, Capture& captured, Speech& speech,
          std::vector<std::vector<PiperPhoneme>>* word_phonemes)
{
    const std::vector<SpokenWord> spoken = spoken_words(captured, characters);
    if (spoken.empty())
        return; // only silence: nothing to say
    speech.audio = std::move(captured.audio);
    if (word_phonemes != nullptr)
        for (const SpokenWord& word : spoken)
            word_phonemes->push_back(word.full);

    for (std::size_t i = 0; i < spoken.size(); ++i) {
        std::size_t begin = std::min(i == 0 ? 0 : spoken[i].position, characters.size());
        std::size_t end = std::min(i + 1 < spoken.size() ? spoken[i + 1].position : characters.size(), characters.size());
        const auto trim = [&](auto edge) {
            while (begin < end && edge(characters[begin].value))
                ++begin;
            while (end > begin && edge(characters[end - 1].value))
                --end;
        };
        trim([](char32_t c) { return c <= U' '; });
        // A sign that is spoken ("&") is its own word.
        if (std::any_of(characters.begin() + static_cast<std::ptrdiff_t>(begin),
                        characters.begin() + static_cast<std::ptrdiff_t>(end),
                        [](const CodePoint& character) { return !is_edge(character.value); }))
            trim(is_edge);
        Word word;
        word.begin = begin < characters.size() ? characters[begin].begin : text.size();
        word.end = begin < end ? characters[end - 1].end : word.begin;
        word.text = text.substr(word.begin, word.end - word.begin);
        speech.words.push_back(std::move(word));
    }

    // A word without a vowel (Czech "v") is sung with the word after it, or
    // at the end with the syllable before it.
    std::vector<Phoneme> waiting;
    std::string waiting_text;
    for (std::size_t i = 0; i < spoken.size(); ++i) {
        const bool last = i + 1 == spoken.size();
        if (has_vowel(spoken[i].phonemes) || (last && speech.syllables.empty())) {
            waiting.insert(waiting.end(), spoken[i].phonemes.begin(), spoken[i].phonemes.end());
            add_syllables(waiting, waiting_text, i, speech);
            waiting.clear();
            waiting_text.clear();
            continue;
        }
        waiting.insert(waiting.end(), spoken[i].phonemes.begin(), spoken[i].phonemes.end());
        waiting_text += speech.words[i].text + " ";
        if (last) {
            Syllable& before = speech.syllables.back();
            before.end = waiting.back().end;
            before.text += " " + waiting_text.substr(0, waiting_text.size() - 1);
            for (const Phoneme& phoneme : waiting)
                before.phonemes += phoneme.ipa;
        }
    }
}

Result failure(Error error, std::string message)
{
    Result result;
    result.error = error;
    result.message = std::move(message);
    return result;
}

} // namespace

Result speak_classic(const Request& request, std::vector<std::vector<PiperPhoneme>>* word_phonemes)
{
    if (request.text.size() > max_text_bytes)
        return failure(Error::text_too_long, "the text is longer than " + std::to_string(max_text_bytes) + " bytes");
    const auto characters = decode_utf8(request.text);
    if (!characters)
        return failure(Error::invalid_text, "the text isn't valid UTF-8");
    const auto language = std::ranges::find_if(language_files(), [&](const LanguageFile& candidate) {
        return same_id(candidate.language.id, request.language);
    });
    if (language == language_files().end())
        return failure(Error::unknown_language, "no language \"" + request.language + "\"");
    const auto voice = std::ranges::find_if(voice_table, [&](const VoiceEntry& entry) { return request.voice == entry.id; });
    if (voice == std::end(voice_table))
        return failure(Error::unknown_voice, "no voice \"" + request.voice + "\"");

    // One character for one character: eSpeak NG's positions count them.
    std::string text;
    for (const CodePoint& character : *characters) {
        if (is_readable(character.value))
            text.append(request.text, character.begin, character.end - character.begin);
        else
            text += ' ';
    }

    const std::lock_guard lock(engine_mutex);
    Capture captured;
    Engine engine(*language, *voice,
                  std::clamp(request.words_per_minute, min_words_per_minute, max_words_per_minute), captured);
    if (engine.status() == ENS_OK)
        engine.speak(text);
    if (captured.failed)
        return failure(Error::engine_failed, "out of memory");
    if (engine.status() != ENS_OK) {
        char message[256] = "";
        espeak_ng_GetStatusCodeMessage(engine.status(), message, sizeof(message));
        return failure(Error::engine_failed, std::string("eSpeak NG: ") + message);
    }

    Result result;
    result.speech.sample_rate = espeak_ng_GetSampleRate();
    mark(request.text, *characters, captured, result.speech, word_phonemes);
    return result;
}

std::vector<Language> languages()
{
    std::vector<Language> list;
    for (const LanguageFile& file : language_files())
        list.push_back(file.language);
    return list;
}

std::string language_id(std::string_view name)
{
    const LanguageFile* best = nullptr;
    int best_priority = 0;
    for (const LanguageFile& file : language_files()) {
        if (same_id(file.language.id, name))
            return file.language.id;
        for (const auto& [alias, priority] : file.aliases)
            if (same_id(alias, name) && (best == nullptr || priority < best_priority)) {
                best = &file;
                best_priority = priority;
            }
    }
    return best != nullptr ? best->language.id : std::string();
}

std::vector<Voice> voices()
{
    std::vector<Voice> list;
    for (const VoiceEntry& entry : voice_table)
        list.push_back({entry.id, entry.name, entry.kind});
    return list;
}

Result speak(const Request& request) noexcept
{
    try {
        if (is_neural_voice(request.voice))
            return speak_neural(request);
        return speak_classic(request, nullptr);
    } catch (...) { // only memory can fail here; the message is too short to need any
        Result result;
        result.error = Error::engine_failed;
        result.message = "out of memory";
        return result;
    }
}

} // namespace pun::speech
