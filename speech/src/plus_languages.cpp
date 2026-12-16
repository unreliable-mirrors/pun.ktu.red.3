// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// piper-plus's other languages (issue #398, ADR 0418): its front ends, and
// their data loaded from the voices folder.

#include "plus_languages.hpp"
#include "syllables.hpp"

#include <chinese_phonemize.hpp>
#include <cjk_punctuation.hpp>
#include <english_phonemize.hpp>
#include <french_phonemize.hpp>
#include <non_ja_prosody.hpp>
#include <portuguese_phonemize.hpp>
#include <spanish_phonemize.hpp>
#include <text_sanitize.hpp>

#include <algorithm>
#include <array>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>

namespace pun::speech::plus {

namespace {

constexpr std::array<std::string_view, 1> english_files{"cmudict_data.json"};
constexpr std::array<std::string_view, 2> chinese_files{"pinyin_single.json", "pinyin_phrases.json"};

constexpr std::array<LanguageInfo, 6> table{{
    {"ja", "ja", "JA", "JAPANESE", "", {}},
    {"en", "en-us", "EN", "ENGLISH", "piper-plus-en", english_files},
    {"zh", "zh", "ZH", "CHINESE", "piper-plus-zh", chinese_files},
    {"es", "es-419", "ES", "SPANISH", "", {}},
    {"fr", "fr-fr", "FR", "FRENCH", "", {}},
    {"pt", "pt-br", "PT", "PORTUGUESE", "", {}},
}};

std::string to_utf8(const std::filesystem::path& path)
{
    const std::u8string s = path.u8string();
    return std::string(s.begin(), s.end());
}

// What a data file was when loaded: a changed one loads again.
struct Stamp {
    std::filesystem::file_time_type time{};
    std::uintmax_t size = 0;
    friend bool operator==(const Stamp&, const Stamp&) = default;
};

std::optional<Stamp> stamp_of(const std::filesystem::path& file)
{
    std::error_code e;
    Stamp s;
    s.size = std::filesystem::file_size(file, e);
    if (e)
        return std::nullopt;
    s.time = std::filesystem::last_write_time(file, e);
    if (e)
        return std::nullopt;
    return s;
}

struct Loaded {
    std::filesystem::path folder;
    std::vector<Stamp> stamps;
    bool ok = false;
    std::unordered_map<std::string, std::string> cmu;
    std::unordered_map<int, std::string> single;
    std::unordered_map<std::string, std::string> phrases;
};

std::mutex data_mutex;
Loaded english_data; // under data_mutex
Loaded chinese_data; // under data_mutex

// The language's data from `folder`, loaded when it isn't (or changed);
// data_mutex held. Null, with `error`, when it isn't there or doesn't load.
const Loaded* data_of(const LanguageInfo& language, const std::filesystem::path& folder, std::string& error)
{
    Loaded& d = language.code == "en" ? english_data : chinese_data;
    std::vector<Stamp> stamps;
    for (std::string_view name : language.files) {
        const auto s = stamp_of(folder / std::filesystem::path(std::u8string(name.begin(), name.end())));
        if (!s) {
            error = "the " + std::string(language.name) + " data isn't there (" + std::string(name) + ")";
            return nullptr;
        }
        stamps.push_back(*s);
    }
    if (d.ok && d.folder == folder && d.stamps == stamps)
        return &d;
    d = Loaded{};
    try {
        const std::string first = to_utf8(folder / std::string(language.files[0]));
        if (language.code == "en") {
            d.ok = piper::loadCmuDict(first, d.cmu) && !d.cmu.empty();
        } else {
            const std::string second = to_utf8(folder / std::string(language.files[1]));
            d.ok = piper::loadPinyinDicts(first, second, d.single, d.phrases) && !d.single.empty();
        }
    } catch (...) { // out of memory
        d = Loaded{};
    }
    if (!d.ok) {
        d = Loaded{};
        error = "the " + std::string(language.name) + " data doesn't load";
        return nullptr;
    }
    d.folder = folder;
    d.stamps = std::move(stamps);
    return &d;
}

ReadResult read_from(const LanguageInfo& language, std::string_view text, const std::filesystem::path& folder)
{
    ReadResult r;
    const auto points = decode_utf8(text);
    if (!points) {
        r.message = "the text isn't valid UTF-8";
        return r;
    }
    if (language.code == "ja" || find(language.code) == nullptr) {
        r.message = "no front end here for " + std::string(language.code);
        return r;
    }
    try {
        std::vector<std::vector<piper::Phoneme>> sentences;
        std::vector<piper::ChineseSpan> spans;
        const std::lock_guard lock(data_mutex);
        if (!language.files.empty()) {
            std::string error;
            const Loaded* d = data_of(language, folder, error);
            if (d == nullptr) {
                r.message = error;
                return r;
            }
            if (language.code == "en")
                piper::phonemize_english(piper::normalizeCjkPunctuationForLatin(piper::stripControlChars(std::string(text))), sentences, d->cmu);
            else // Each code point's span: not after stripping (a SPEECH text holds no control characters)
                piper::phonemize_chinese(std::string(text), sentences, d->single, d->phrases, &spans);
        } else {
            const std::string clean = piper::normalizeCjkPunctuationForLatin(piper::stripControlChars(std::string(text)));
            if (language.code == "es")
                piper::phonemize_spanish(clean, sentences);
            else if (language.code == "fr")
                piper::phonemize_french(clean, sentences);
            else
                piper::phonemize_portuguese(clean, sentences);
        }
        // One run of tokens, as piper-plus's runtime joins a segment's
        // sentences; its prosody over each sentence.
        for (const auto& sentence : sentences) {
            const auto prosody = piper::computeNonJaProsody(sentence, std::string(language.code));
            for (std::size_t i = 0; i < sentence.size(); ++i) {
                r.tokens.phonemes.push_back(sentence[i]);
                const piper::ProsodyFeature p = i < prosody.size() ? prosody[i] : piper::ProsodyFeature{0, 0, 0};
                r.tokens.prosody.insert(r.tokens.prosody.end(), {p.a1, p.a2, p.a3});
            }
        }
        if (language.code == "zh") {
            // Its spans are in its one sentence (it gives one, or none).
            for (std::size_t i = 0; i < spans.size() && i < points->size(); ++i) {
                CharSpan c;
                c.begin = std::min(spans[i].begin, r.tokens.phonemes.size());
                c.end = std::clamp(spans[i].end, c.begin, r.tokens.phonemes.size());
                c.byte = (*points)[i].begin;
                c.byte_end = (*points)[i].end;
                c.chinese = spans[i].chinese && c.end > c.begin;
                c.initial = spans[i].initial;
                c.pinyin = std::move(spans[i].pinyin);
                r.tokens.chars.push_back(std::move(c));
            }
        }
    } catch (...) { // out of memory; the front ends don't throw otherwise
        r = ReadResult{};
        r.message = "the " + std::string(language.name) + " front end failed";
        return r;
    }
    r.ok = true;
    return r;
}

} // namespace

std::span<const LanguageInfo> languages() noexcept
{
    return table;
}

const LanguageInfo* find(std::string_view code) noexcept
{
    const auto it = std::ranges::find(table, code, &LanguageInfo::code);
    return it != table.end() ? &*it : nullptr;
}

bool data_installed(const LanguageInfo& language, const std::filesystem::path& voices_folder)
{
    if (language.folder.empty())
        return true;
    if (voices_folder.empty())
        return false;
    const std::filesystem::path folder = voices_folder / std::string(language.folder);
    return std::ranges::all_of(language.files, [&](std::string_view name) {
        std::error_code e;
        return std::filesystem::is_regular_file(folder / std::string(name), e);
    });
}

std::string needs_data(const LanguageInfo& language)
{
    return "NEEDS " + std::string(language.name) + " DATA";
}

ReadResult read(const LanguageInfo& language, std::string_view text, const std::filesystem::path& voices_folder)
{
    if (language.folder.empty())
        return read_from(language, text, {});
    if (voices_folder.empty()) {
        ReadResult r;
        r.message = "the " + std::string(language.name) + " data isn't there (no voices folder)";
        return r;
    }
    return read_from(language, text, voices_folder / std::string(language.folder));
}

ReadResult read_with_data(const LanguageInfo& language, std::string_view text, const std::filesystem::path& folder)
{
    return read_from(language, text, folder);
}

void forget_data()
{
    const std::lock_guard lock(data_mutex);
    english_data = Loaded{};
    chinese_data = Loaded{};
}

} // namespace pun::speech::plus
