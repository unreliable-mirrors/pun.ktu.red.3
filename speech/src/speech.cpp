// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// eSpeak NG behind speech.hpp: one call at a time, its state set up and torn
// down around each, so a call never depends on the one before.

#include <pun/speech/speech.hpp>

#include <pun/speech/japanese.hpp>

#include "data_stamp.hpp"
#include "embedded_files.h"
#include "neural.hpp"
#include "phoneme_events.h"
#include "syllables.hpp"

#include <espeak-ng/espeak_ng.h>
#include <espeak-ng/speak_lib.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace pun::speech {

namespace {

std::string to_utf8(const std::filesystem::path& path)
{
    const std::u8string s = path.u8string();
    return std::string(s.begin(), s.end());
}

struct LanguageFile {
    Language language;
    std::string file; // "gmw/en-US"
    // Its other "language" lines, with their priority (eSpeak NG: lower
    // first): gmw/en also answers to "en" (2), gmw/en-US to "en" (3).
    std::vector<std::pair<std::string, int>> aliases;
};

// A voice file's "name" and first "language" lines.
LanguageFile parse_language(std::string_view file_name, std::string_view text)
{
    LanguageFile voice;
    voice.file = file_name;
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
    return voice;
}

// The embedded voice files.
std::vector<LanguageFile> read_languages()
{
    constexpr std::string_view folder = "lang/";
    std::vector<LanguageFile> found;
    for (std::size_t i = 0; i < pun_speech_file_count; ++i) {
        const pun_speech_file& file = pun_speech_files[i];
        const std::string_view name = file.name;
        if (name.starts_with(folder))
            found.push_back(parse_language(name.substr(folder.size()),
                                           {reinterpret_cast<const char*>(file.data), file.size}));
    }
    std::ranges::sort(found, {}, [](const LanguageFile& file) { return file.language.name; });
    return found;
}

const std::vector<LanguageFile>& language_files()
{
    static const std::vector<LanguageFile> list = read_languages();
    return list;
}

bool same_id(std::string_view a, std::string_view b)
{
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
    return std::ranges::equal(a, b, {}, lower, lower);
}

// ---------------------------------------------------------------------------
// Languages from VOICES packs (issue #427, ADR 0453): each `espeak-<code>`
// folder in the voices folder, its dictionary and voice file read into
// memory and given to eSpeak NG's file access (embedded_files.c) as
// "<code>_dict" and "lang/<code>".

struct PackLanguage {
    LanguageFile file;  // file "<code>": eSpeak NG's voice "lang/<code>"
    std::string key;    // the folder, its files' sizes and times: unchanged, not read again
    std::string dictionary_name; // "hy_dict"
    std::string dictionary;
    std::string voice_name;      // "lang/hy"
    std::string voice;
};

std::mutex engine_mutex;
// Changed with both engine_mutex and pack_mutex held; read with either.
std::mutex pack_mutex;
std::vector<PackLanguage> pack_languages;
std::vector<pun_speech_file> pack_files; // pointing into pack_languages
std::vector<std::string> pack_keys; // every folder's key at the last look, those ignored too

std::string_view embedded(std::string_view name)
{
    for (std::size_t i = 0; i < pun_speech_file_count; ++i)
        if (name == pun_speech_files[i].name)
            return {reinterpret_cast<const char*>(pun_speech_files[i].data), pun_speech_files[i].size};
    return {};
}

// This program's phoneme tables, as a pack's stamp names them.
const std::string& own_stamp()
{
    static const std::string stamp =
        espeak_data::stamp(embedded("phontab"), embedded("phonindex"), embedded("phondata"));
    return stamp;
}

bool is_built_in(std::string_view id)
{
    return std::ranges::any_of(language_files(), [&](const LanguageFile& f) { return same_id(f.language.id, id); });
}

// A pack's language code: what eSpeak NG names its files by ("hy", "cmn").
bool is_code(std::string_view code)
{
    return code.size() >= 2 && code.size() <= 12
        && std::ranges::all_of(code, [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; });
}

std::optional<std::string> read_whole(const std::filesystem::path& file, std::uintmax_t most)
{
    std::error_code e;
    const auto size = std::filesystem::file_size(file, e);
    if (e || size > most)
        return std::nullopt;
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return std::nullopt;
    std::string bytes(static_cast<std::size_t>(size), '\0');
    in.read(bytes.data(), static_cast<std::streamsize>(size));
    if (!in)
        return std::nullopt;
    return bytes;
}

// A file's size and time, for the key; "" when it isn't there.
std::string file_key(const std::filesystem::path& file)
{
    std::error_code e;
    const auto size = std::filesystem::file_size(file, e);
    if (e)
        return {};
    const auto time = std::filesystem::last_write_time(file, e);
    if (e)
        return {};
    return std::to_string(size) + "@" + std::to_string(static_cast<long long>(time.time_since_epoch().count())); // Apple: an __int128 count
}

constexpr std::uintmax_t most_dictionary_bytes = 32u * 1024u * 1024u;
constexpr std::uintmax_t most_voice_bytes = 64u * 1024u;

// The language in a pack's folder, without its files' bytes; nothing when the
// folder isn't one, its stamp isn't ours or its language is built in.
std::optional<PackLanguage> look_at(const std::filesystem::path& folder, const std::string& code)
{
    const std::string dictionary_name = code + std::string(espeak_data::dictionary_suffix);
    const auto dictionary = folder / dictionary_name;
    const auto voice = folder / (code + std::string(espeak_data::language_suffix));
    const auto stamp = read_whole(folder / espeak_data::stamp_file, 1024);
    if (!stamp)
        return std::nullopt;
    std::string_view line = *stamp;
    line = line.substr(0, line.find('\n'));
    while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
        line.remove_suffix(1);
    if (line != own_stamp())
        return std::nullopt; // compiled against other tables
    const std::string dictionary_key = file_key(dictionary);
    const std::string voice_key = file_key(voice);
    if (dictionary_key.empty() || voice_key.empty())
        return std::nullopt;
    PackLanguage p;
    p.key = to_utf8(folder) + "|" + dictionary_key + "|" + voice_key;
    p.dictionary_name = dictionary_name;
    p.voice_name = "lang/" + code;
    p.file.file = code;
    return p;
}

// Reads its files; false when they don't read or say a language that is here.
bool read_in(const std::filesystem::path& folder, const std::string& code, PackLanguage& p)
{
    auto dictionary = read_whole(folder / p.dictionary_name, most_dictionary_bytes);
    auto voice = read_whole(folder / (code + std::string(espeak_data::language_suffix)), most_voice_bytes);
    if (!dictionary || !voice || dictionary->empty())
        return false;
    LanguageFile parsed = parse_language(code, *voice);
    if (!same_id(parsed.language.id, code) || is_built_in(parsed.language.id))
        return false; // another language than its folder says
    if (parsed.language.name.empty())
        parsed.language.name = parsed.language.id;
    parsed.language.from_pack = true;
    parsed.aliases.clear(); // its own id only: "zh" stays piper-plus's Chinese
    p.file = std::move(parsed);
    p.dictionary = std::move(*dictionary);
    p.voice = std::move(*voice);
    return true;
}

// The language `id` speaks, from the built-in ones or the packs'.
std::optional<LanguageFile> find_language(std::string_view id)
{
    const auto built_in = std::ranges::find_if(language_files(), [&](const LanguageFile& f) {
        return same_id(f.language.id, id);
    });
    if (built_in != language_files().end())
        return *built_in;
    const std::lock_guard lock(pack_mutex);
    for (const PackLanguage& p : pack_languages)
        if (same_id(p.file.language.id, id))
            return p.file;
    return std::nullopt;
}

// The English names of the languages VOICES packs bring, for "NEEDS ... DATA".
struct PackLanguageName {
    std::string_view id;
    std::string_view name;
};
constexpr PackLanguageName pack_language_names[] = {
    {"hy", "ARMENIAN"},  {"bn", "BENGALI"},   {"cmn", "CHINESE"}, {"fa", "PERSIAN"},
    {"ka", "GEORGIAN"},  {"gu", "GUJARATI"},  {"kn", "KANNADA"},  {"kk", "KAZAKH"},
    {"ku", "KURDISH"},   {"lb", "LUXEMBOURGISH"}, {"ml", "MALAYALAM"}, {"mr", "MARATHI"}, {"ne", "NEPALI"},
    {"si", "SINHALA"},   {"ta", "TAMIL"},     {"te", "TELUGU"},   {"ur", "URDU"},
    {"uz", "UZBEK"},
};

// The voices besides the plain one are eSpeak NG's variants, whose files
// CMakeLists.txt embeds (speech_variants) under the names here. Each one's
// pitch (issue #407, ADR 0433 decision 16) is its speaking pitch in English
// (voice_pitch.hpp), measured by the test "the CLASSIC voices' table is what
// they measure" (speech_voice_pitch_test.cpp), which fails with the new
// values when eSpeak NG's voices change; the whisper has none.
struct VoiceEntry {
    const char* id;
    const char* name;
    VoiceKind kind;
    const char* variant; // "" for none
    double pitch;        // Hz, as measured (issue #407); 0: none
};
constexpr VoiceEntry voice_table[] = {
    {"classic/amber", "Amber", VoiceKind::feminine, "amber", 173.5},
    {"classic/willow", "Willow", VoiceKind::feminine, "willow", 188.0},
    {"classic/silver", "Silver", VoiceKind::feminine, "silver", 176.3},
    {"classic/mist", "Mist", VoiceKind::feminine, "mist", 199.8},
    {plain_voice, "Classic", VoiceKind::masculine, "", 100.4},
    {"classic/flint", "Flint", VoiceKind::masculine, "flint", 101.9},
    {"classic/slate", "Slate", VoiceKind::masculine, "slate", 105.3},
    {"classic/hush", "Hush", VoiceKind::whisper, "hush", 0.0},
};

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
        || (c >= 0x3000 && c <= 0x3002) || (c >= 0x300C && c <= 0x300F) // 「」『』 (issue #412)
        || (c >= 0xFF01 && c <= 0xFF0F);
}

// What eSpeak NG is given: the scripts of the languages here, digits and
// punctuation. Anything else has no dictionary, so it has nothing to say, and
// its code isn't safe with every character (it reads past its buffers on some
// it doesn't know). Control characters are commands to it.
struct Range {
    char32_t first;
    char32_t last;
};

// The scripts of the languages VOICES packs bring (issue #427), read only when
// speaking that language: eSpeak NG has their dictionaries then.
constexpr Range armenian[] = {{0x531, 0x58F}, {0xFB13, 0xFB17}};
constexpr Range bengali[] = {{0x980, 0x9FF}, {0x200C, 0x200D}};
constexpr Range chinese[] = {{0x3000, 0x303F}, {0x3400, 0x4DBF}, {0x4E00, 0x9FFF}, {0xF900, 0xFAFF}, {0xFF01, 0xFF5E}};
constexpr Range arabic[] = {{0x600, 0x6FF}, {0x750, 0x77F}, {0xFB50, 0xFDFF}, {0xFE70, 0xFEFF}, {0x200C, 0x200D}};
constexpr Range georgian[] = {{0x10A0, 0x10FF}, {0x1C90, 0x1CBF}};
constexpr Range gujarati[] = {{0xA80, 0xAFF}, {0x200C, 0x200D}};
constexpr Range kannada[] = {{0xC80, 0xCFF}, {0x200C, 0x200D}};
constexpr Range malayalam[] = {{0xD00, 0xD7F}, {0x200C, 0x200D}};
constexpr Range devanagari[] = {{0x200C, 0x200D}}; // Devanagari itself is read always
constexpr Range sinhala[] = {{0xD80, 0xDFF}, {0x200C, 0x200D}};
constexpr Range tamil[] = {{0xB80, 0xBFF}, {0x200C, 0x200D}};
constexpr Range telugu[] = {{0xC00, 0xC7F}, {0x200C, 0x200D}};
constexpr Range uzbek[] = {{0x2BB, 0x2BC}}; // the okina of o' and g'

std::span<const Range> pack_script(std::string_view language)
{
    struct Script {
        std::string_view language;
        std::span<const Range> ranges;
    };
    const Script scripts[] = {
        {"hy", armenian}, {"bn", bengali},   {"cmn", chinese},  {"fa", arabic},   {"ur", arabic},
        {"ka", georgian}, {"gu", gujarati},  {"kn", kannada},   {"ml", malayalam}, {"mr", devanagari},
        {"ne", devanagari}, {"si", sinhala}, {"ta", tamil},     {"te", telugu},   {"uz", uzbek},
    };
    for (const Script& s : scripts)
        if (same_id(s.language, language))
            return s.ranges;
    return {};
}

bool is_readable(char32_t c, std::span<const Range> also)
{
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
    const auto in = [&](const Range& range) { return c >= range.first && c <= range.last; };
    return c == U'\n' || std::ranges::any_of(ranges, in) || std::ranges::any_of(also, in);
}

// ---------------------------------------------------------------------------
// Japanese with kanji (issue #397, ADR 0417): with the OpenJTalk dictionary
// set, each typed word (between spaces) with a character only OpenJTalk reads
// (needs_reading: kanji, half-width kana) has the words OpenJTalk finds in it
// replaced by their reading in hiragana, as pronounced (は as わ, long vowels
// as ー); everything else stays as typed, spaces and punctuation included,
// so eSpeak NG's words are the typed ones. Typed words without such a
// character (kana) are never rewritten.

bool is_japanese(std::string_view language)
{
    return same_id(language, "ja") || (language.size() > 3 && same_id(language.substr(0, 3), "ja-"));
}

// The text eSpeak NG reads, in pieces of the typed text: a run as typed, or
// a word replaced by its reading.
struct Piece {
    std::size_t said_begin = 0; // bytes in Reading::said
    std::size_t said_end = 0;
    std::size_t begin = 0; // bytes in the typed text
    std::size_t end = 0;
    bool read = false; // a reading, not the typed bytes
};

struct Reading {
    std::string said;
    std::vector<Piece> pieces; // in order, together all of `said`
    std::size_t typed_size = 0;

    // A word that starts at `at` in `said` starts here in the typed text. A
    // reading belongs to the word (or syllable) that has its first byte.
    std::size_t begin_of(std::size_t at) const
    {
        for (const Piece& p : pieces)
            if (at >= p.said_begin && at < p.said_end)
                return !p.read ? p.begin + (at - p.said_begin) : at == p.said_begin ? p.begin : p.end;
        return typed_size;
    }
    // ... and one that ends at `at` ends here.
    std::size_t end_of(std::size_t at) const
    {
        for (const Piece& p : pieces)
            if (at > p.said_begin && at <= p.said_end)
                return p.read ? p.end : p.begin + (at - p.said_begin);
        return 0;
    }
    // The typed text of [from, to) in `said`: a reading's whole word where
    // its first byte is, nothing where the rest of it is.
    std::string typed(const std::string& text, std::size_t from, std::size_t to) const
    {
        std::string out;
        for (const Piece& p : pieces) {
            if (p.said_end <= from || p.said_begin >= to)
                continue;
            if (p.read) {
                if (from <= p.said_begin)
                    out.append(text, p.begin, p.end - p.begin);
            } else {
                const std::size_t a = std::max(from, p.said_begin);
                const std::size_t b = std::min(to, p.said_end);
                out.append(text, p.begin + (a - p.said_begin), b - a);
            }
        }
        return out;
    }
};

// What eSpeak NG can't read and OpenJTalk can: kanji (with 々 〆 〇),
// half-width kana, full-width letters and digits. Not punctuation (！).
bool needs_reading(char32_t c)
{
    return (c >= 0x3005 && c <= 0x3007) || (c >= 0x3400 && c <= 0x4DBF) || (c >= 0x4E00 && c <= 0x9FFF)
        || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0x20000 && c <= 0x3FFFF) || (c >= 0xFF10 && c <= 0xFF19)
        || (c >= 0xFF21 && c <= 0xFF3A) || (c >= 0xFF41 && c <= 0xFF5A) || (c >= 0xFF66 && c <= 0xFF9F);
}

std::string to_hiragana(std::string_view katakana)
{
    std::string out;
    const auto characters = decode_utf8(katakana);
    if (!characters)
        return out;
    for (const CodePoint& c : *characters) {
        if (c.value < 0x30A1 || c.value > 0x30F6) { // ー, and anything else, as it is
            out.append(katakana, c.begin, c.end - c.begin);
            continue;
        }
        const char32_t v = c.value - 0x60;
        out += static_cast<char>(0xE0 | (v >> 12));
        out += static_cast<char>(0x80 | ((v >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (v & 0x3F));
    }
    return out;
}

// Nothing when there is nothing to replace: no dictionary, no character that
// needs reading, or none of them in a word OpenJTalk read.
std::optional<Reading> read_kanji(const std::string& text, const std::vector<CodePoint>& characters)
{
    if (std::ranges::none_of(characters, [](const CodePoint& c) { return needs_reading(c.value); }))
        return std::nullopt;
    const japanese::Result read = japanese::read(text);
    if (!read)
        return std::nullopt;

    // A typed word (between spaces) with a character that needs reading is
    // read whole, its particles too (は as わ); one all in kana stays as typed.
    std::vector<bool> kanji_word(characters.size(), false);
    const auto is_gap = [](char32_t c) { return c <= U' ' || c == 0x3000; };
    for (std::size_t i = 0; i < characters.size();) {
        std::size_t j = i;
        while (j < characters.size() && !is_gap(characters[j].value))
            ++j;
        const bool any = std::any_of(characters.begin() + static_cast<std::ptrdiff_t>(i),
                                     characters.begin() + static_cast<std::ptrdiff_t>(j),
                                     [](const CodePoint& c) { return needs_reading(c.value); });
        std::fill(kanji_word.begin() + static_cast<std::ptrdiff_t>(i), kanji_word.begin() + static_cast<std::ptrdiff_t>(j), any);
        i = std::max(j, i + 1);
    }
    const auto in_kanji_word = [&](std::size_t byte) {
        const auto c = std::ranges::lower_bound(characters, byte, {}, &CodePoint::begin);
        return c != characters.end() && kanji_word[static_cast<std::size_t>(c - characters.begin())];
    };

    struct Replace {
        std::size_t begin;
        std::size_t end;
        std::string kana;
    };
    std::vector<Replace> replaced;
    // The characters to be read in [from, to).
    const auto to_read = [&](std::size_t from, std::size_t to) {
        std::optional<std::pair<std::size_t, std::size_t>> span;
        auto c = std::ranges::lower_bound(characters, from, {}, &CodePoint::begin);
        for (; c != characters.end() && c->end <= to; ++c)
            if (needs_reading(c->value))
                span = span ? std::pair{span->first, c->end} : std::pair{c->begin, c->end};
        return span;
    };
    for (const japanese::Sentence& sentence : read.sentences) {
        // Words OpenJTalk didn't find as written (half-width kana, read as
        // full-width) take what needs reading between their neighbours.
        std::string waiting;
        std::size_t after = sentence.bytes.begin;
        const auto place_waiting = [&](std::size_t before) {
            if (waiting.empty())
                return;
            if (const auto span = to_read(after, before))
                replaced.push_back({span->first, span->second, to_hiragana(waiting)});
            waiting.clear();
        };
        for (const japanese::Word& word : sentence.words) {
            if (word.bytes.empty()) {
                waiting += word.reading;
                continue;
            }
            if (word.bytes.begin < after)
                continue; // not in order: left as typed
            place_waiting(word.bytes.begin);
            if (in_kanji_word(word.bytes.begin))
                replaced.push_back({word.bytes.begin, word.bytes.end, to_hiragana(word.reading)});
            after = word.bytes.end;
        }
        place_waiting(sentence.bytes.end);
    }
    std::erase_if(replaced, [](const Replace& r) { return r.kana.empty(); });
    if (replaced.empty())
        return std::nullopt;

    Reading reading;
    reading.typed_size = text.size();
    std::size_t at = 0;
    const auto add = [&](std::size_t begin, std::size_t end, std::string_view said, bool is_read) {
        if (said.empty())
            return;
        const std::size_t from = reading.said.size();
        reading.said += said;
        reading.pieces.push_back({from, reading.said.size(), begin, end, is_read});
    };
    for (const Replace& r : replaced) {
        add(at, r.begin, std::string_view(text).substr(at, r.begin - at), false);
        add(r.begin, r.end, r.kana, true);
        at = r.end;
    }
    add(at, text.size(), std::string_view(text).substr(at), false);
    return reading;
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

// What eSpeak NG read, when it isn't the typed text (Japanese with kanji).
struct Said {
    const Reading& reading;
    const std::string& typed;
    std::vector<std::size_t> word_begins; // each word's first byte in Reading::said
    std::vector<std::string> words;       // ... and its text there
};

void add_syllables(std::span<const Phoneme> phonemes, const std::string& before, std::size_t word, Speech& speech,
                   const Said* said)
{
    std::vector<std::size_t> starts = syllable_starts(phonemes);
    std::vector<std::string> texts =
        split_spelling(said != nullptr ? said->words[word] : speech.words[word].text, starts.size() + 1);
    if (said != nullptr) {
        // The reading's parts back to the typed text: a kanji word's
        // spelling on its first syllable, as "20" is.
        std::size_t at = said->word_begins[word];
        for (std::string& part : texts) {
            const std::size_t size = part.size();
            part = said->reading.typed(said->typed, at, at + size);
            at += size;
        }
    }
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

// `text` is what eSpeak NG read; with `said`, the words and syllables are
// given back in the typed text.
void mark(const std::string& text, const std::vector<CodePoint>& characters, Capture& captured, Speech& speech,
          std::vector<std::vector<PiperPhoneme>>* word_phonemes, Said* said)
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
        if (said != nullptr) {
            said->word_begins.push_back(word.begin);
            const std::size_t typed_begin = said->reading.begin_of(word.begin);
            word.end = word.end > word.begin ? std::max(typed_begin, said->reading.end_of(word.end)) : typed_begin;
            word.begin = typed_begin;
            said->words.push_back(std::move(word.text));
            word.text = said->typed.substr(word.begin, word.end - word.begin);
        }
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
            add_syllables(waiting, waiting_text, i, speech, said);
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
    // A copy: a pack's language can go while this speaks (issue #427).
    const std::optional<LanguageFile> language = find_language(request.language);
    if (!language)
        return failure(Error::unknown_language, "no language \"" + request.language + "\"");
    const auto voice = std::ranges::find_if(voice_table, [&](const VoiceEntry& entry) { return request.voice == entry.id; });
    if (voice == std::end(voice_table))
        return failure(Error::unknown_voice, "no voice \"" + request.voice + "\"");

    // Japanese with kanji, the dictionary set (issue #397): eSpeak NG reads
    // their reading. Read before eSpeak NG is locked: OpenJTalk has its own.
    std::optional<Reading> reading;
    if (is_japanese(language->language.id))
        reading = read_kanji(request.text, *characters);
    std::optional<std::vector<CodePoint>> read_characters;
    if (reading) {
        read_characters = decode_utf8(reading->said);
        if (!read_characters)
            reading.reset(); // can't be: a reading is UTF-8
    }
    const std::string& said = reading ? reading->said : request.text;
    const std::vector<CodePoint>& said_characters = reading ? *read_characters : *characters;

    // One character for one character: eSpeak NG's positions count them.
    const std::span<const Range> also = language->language.from_pack ? pack_script(language->language.id) : std::span<const Range>();
    std::string text;
    for (const CodePoint& character : said_characters) {
        if (is_readable(character.value, also))
            text.append(said, character.begin, character.end - character.begin);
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
        if (language->language.from_pack && engine.status() == ENS_VOICE_NOT_FOUND)
            return failure(Error::unknown_language, "no language \"" + request.language + "\" (its pack was removed)");
        char message[256] = "";
        espeak_ng_GetStatusCodeMessage(engine.status(), message, sizeof(message));
        return failure(Error::engine_failed, std::string("eSpeak NG: ") + message);
    }

    Result result;
    result.speech.sample_rate = espeak_ng_GetSampleRate();
    if (reading) {
        Said back{*reading, request.text, {}, {}};
        mark(said, said_characters, captured, result.speech, word_phonemes, &back);
    } else {
        mark(request.text, *characters, captured, result.speech, word_phonemes, nullptr);
    }
    return result;
}

std::vector<Language> languages()
{
    std::vector<Language> list;
    for (const LanguageFile& file : language_files())
        list.push_back(file.language);
    {
        const std::lock_guard lock(pack_mutex);
        for (const PackLanguage& p : pack_languages)
            list.push_back(p.file.language);
    }
    std::ranges::stable_sort(list, {}, &Language::name);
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
    if (best != nullptr)
        return best->language.id;
    const std::lock_guard lock(pack_mutex);
    for (const PackLanguage& p : pack_languages)
        if (same_id(p.file.language.id, name))
            return p.file.language.id;
    return {};
}

bool has_language(std::string_view id)
{
    return find_language(id).has_value();
}

std::string needs_language_data(std::string_view id)
{
    for (const PackLanguageName& n : pack_language_names)
        if (same_id(n.id, id))
            return "NEEDS " + std::string(n.name) + " DATA";
    std::string upper(id);
    for (char& c : upper)
        c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c;
    return "NEEDS " + upper + " DATA";
}

namespace {

void look_for_pack_languages(const std::filesystem::path& voices_folder)
{
    // What is there now, without the files' bytes.
    std::vector<std::pair<PackLanguage, std::filesystem::path>> found;
    try {
        std::error_code e;
        if (!voices_folder.empty()) {
            for (std::filesystem::directory_iterator it(voices_folder, e), end; !e && it != end; it.increment(e)) {
                std::error_code f;
                if (!it->is_directory(f))
                    continue;
                const std::string name = to_utf8(it->path().filename());
                if (!name.starts_with(espeak_data::folder_prefix))
                    continue;
                const std::string code = name.substr(espeak_data::folder_prefix.size());
                // A built-in dictionary or language stays the built-in one.
                if (!is_code(code) || is_built_in(code) || !embedded(code + std::string(espeak_data::dictionary_suffix)).empty())
                    continue;
                if (auto p = look_at(it->path(), code))
                    found.emplace_back(std::move(*p), it->path());
            }
        }
    } catch (...) { // a name that doesn't convert, memory: as far as it got
    }
    std::ranges::sort(found, {}, [](const auto& f) { return f.first.key; });
    {
        const std::lock_guard lock(pack_mutex);
        if (std::ranges::equal(found, pack_keys, {}, [](const auto& f) { return f.first.key; }))
            return; // as before
    }
    // Read the folders that are new or changed; the rest are kept.
    std::vector<std::string> keys;
    for (const auto& f : found)
        keys.push_back(f.first.key);
    std::vector<PackLanguage> next;
    for (auto& [p, folder] : found) {
        {
            const std::lock_guard lock(pack_mutex);
            const auto same = std::ranges::find(pack_languages, p.key, &PackLanguage::key);
            if (same != pack_languages.end()) {
                next.push_back(*same);
                continue;
            }
        }
        if (!read_in(folder, p.file.file, p))
            continue;
        // Two folders saying one language: the first.
        if (std::ranges::none_of(next, [&](const PackLanguage& n) { return same_id(n.file.language.id, p.file.language.id); }))
            next.push_back(std::move(p));
    }
    std::vector<pun_speech_file> files;
    files.reserve(next.size() * 2);
    for (const PackLanguage& p : next) {
        files.push_back({p.dictionary_name.c_str(), reinterpret_cast<const unsigned char*>(p.dictionary.data()), p.dictionary.size()});
        files.push_back({p.voice_name.c_str(), reinterpret_cast<const unsigned char*>(p.voice.data()), p.voice.size()});
    }
    // eSpeak NG reads them only while it holds engine_mutex.
    const std::scoped_lock lock(engine_mutex, pack_mutex);
    pack_languages.swap(next); // the strings stay where they are: `files` points at them
    pack_files.swap(files);
    pack_keys.swap(keys);
    pun_speech_pack_files = pack_files.data();
    pun_speech_pack_file_count = pack_files.size();
}

} // namespace

void use_pack_languages(const std::filesystem::path& voices_folder)
{
    try {
        look_for_pack_languages(voices_folder);
    } catch (...) { // memory: the languages as they were
    }
}

std::vector<Voice> voices()
{
    std::vector<Voice> list;
    for (const VoiceEntry& entry : voice_table)
        list.push_back({entry.id, entry.name, entry.kind, {}, {}, {}, {}, entry.pitch});
    return list;
}

Result speak(const Request& request) noexcept
{
    try {
        Result result = is_neural_voice(request.voice) ? speak_neural(request) : speak_classic(request, nullptr);
        // Quoted words are one note (issue #412, ADR 0433), whichever voice.
        if (result.ok())
            join_quotations(request.text, result.speech);
        return result;
    } catch (...) { // only memory can fail here; the message is too short to need any
        Result result;
        result.error = Error::engine_failed;
        result.message = "out of memory";
        return result;
    }
}

} // namespace pun::speech
