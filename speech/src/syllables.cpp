// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "syllables.hpp"

#include <algorithm>
#include <utility>

namespace pun::speech {

namespace {

bool one_of(char32_t c, std::u32string_view set)
{
    return set.find(c) != std::u32string_view::npos;
}

// Latin, Greek and Cyrillic vowel letters with their accents, both cases.
bool is_vowel_letter(char32_t c)
{
    constexpr std::u32string_view vowels =
        U"aeiouyAEIOUY"
        U"àáâãäåæèéêëìíîïòóôõöøùúûüýÿÀÁÂÃÄÅÆÈÉÊËÌÍÎÏÒÓÔÕÖØÙÚÛÜÝŸ"
        U"āăąēĕėęěĩīĭįıōŏőœũūŭůűųŷǎǐǒǔơưĀĂĄĒĔĖĘĚĨĪĬĮİŌŎŐŒŨŪŬŮŰŲŶƠƯ"
        U"αεηιουωάέήίόύώϊϋΐΰΑΕΗΙΟΥΩΆΈΉΊΌΎΏΪΫ"
        U"аеёиоуыэюяіїєАЕЁИОУЫЭЮЯІЇЄ";
    if (one_of(c, vowels))
        return true;
    return c >= 0x1EA0 && c <= 0x1EF9; // Vietnamese
}

// Marks that belong to the letter before them: combining accents, and the
// vowel signs and joiners of the Semitic and Indic scripts and Thai.
bool is_mark(char32_t c)
{
    if (c >= 0x300 && c <= 0x36F)
        return true;
    if ((c >= 0x591 && c <= 0x5C7) || (c >= 0x64B && c <= 0x65F) || c == 0x670)
        return true;
    if (c >= 0x900 && c <= 0xDFF) {
        const char32_t low = c & 0x7F;
        return low <= 0x03 || (low >= 0x3A && low <= 0x4F && low != 0x3D) || (low >= 0x51 && low <= 0x57)
            || low == 0x62 || low == 0x63;
    }
    return c == 0x200C || c == 0x200D;
}

bool is_digit(char32_t c)
{
    return c >= U'0' && c <= U'9';
}

char32_t lower_ascii(char32_t c)
{
    return c >= U'A' && c <= U'Z' ? c + 32 : c;
}

// A run of letters: [first, last).
struct Run {
    std::size_t first;
    std::size_t last;
    std::size_t size() const { return last - first; }
};

using Letters = std::vector<CodePoint>;

std::vector<Run> vowel_runs(const Letters& letters)
{
    std::vector<Run> runs;
    for (std::size_t i = 0; i < letters.size(); ++i) {
        const char32_t c = lower_ascii(letters[i].value);
        bool vowel = is_vowel_letter(c);
        // A consonant y ("you", "beyond") and the u of "qu".
        if (c == U'y' && i + 1 < letters.size() && is_vowel_letter(letters[i + 1].value))
            vowel = false;
        if (c == U'u' && i > 0 && lower_ascii(letters[i - 1].value) == U'q')
            vowel = false;
        const bool mark = is_mark(c) && !runs.empty() && runs.back().last == i;
        if (!vowel && !mark)
            continue;
        if (!runs.empty() && runs.back().last == i)
            runs.back().last = i + 1;
        else
            runs.push_back({i, i + 1});
    }
    return runs;
}

// Two consonant letters that make one sound.
bool is_pair(char32_t a, char32_t b)
{
    a = lower_ascii(a);
    b = lower_ascii(b);
    return (b == U'h' && one_of(a, U"cgpstw")) || (a == U'c' && b == U'k') || (a == U'n' && b == U'g')
        || (a == U'q' && b == U'u') || (a == U's' && b == U'z') || (a == U'c' && b == U'z');
}

// Where the syllable after the consonants [first, last) starts.
std::size_t onset(const Letters& letters, std::size_t first, std::size_t last)
{
    if (first == last)
        return last;
    std::size_t start = last - 1;
    while (start > first && is_mark(letters[start].value))
        --start;
    const char32_t c = lower_ascii(letters[start].value);
    if (start > first && is_pair(letters[start - 1].value, c))
        return c == U'g' ? start : start - 1; // "sin-ger" as "fin-ger"
    if (start > first && one_of(c, U"lr") && one_of(lower_ascii(letters[start - 1].value), U"bcdfgkptv")
        && !(c == U'l' && one_of(lower_ascii(letters[start - 1].value), U"dt")))
        return start - 1;
    return start;
}

std::vector<std::string> cut(std::string_view word, const Letters& letters, const std::vector<std::size_t>& starts)
{
    std::vector<std::string> parts;
    std::size_t begin = 0;
    for (const std::size_t start : starts) {
        parts.emplace_back(word.substr(begin, letters[start].begin - begin));
        begin = letters[start].begin;
    }
    parts.emplace_back(word.substr(begin));
    return parts;
}

// Equal shares of the letters, each with its marks: one syllable block or
// consonant with its vowel sign each, where the script works that way.
std::vector<std::string> split_evenly(std::string_view word, const Letters& letters, std::size_t count)
{
    std::vector<std::size_t> clusters;
    for (std::size_t i = 0; i < letters.size(); ++i)
        if (i == 0 || !is_mark(letters[i].value))
            clusters.push_back(i);
    std::vector<std::string> parts(count);
    if (clusters.size() < count) {
        parts.front() = word;
        return parts;
    }
    std::vector<std::size_t> starts;
    for (std::size_t i = 1; i < count; ++i)
        starts.push_back(clusters[i * clusters.size() / count]);
    return cut(word, letters, starts);
}

} // namespace

std::vector<std::size_t> syllable_starts(std::span<const Phoneme> word)
{
    std::vector<std::size_t> starts;
    std::optional<std::size_t> previous;
    for (std::size_t i = 0; i < word.size(); ++i) {
        if (word[i].sound != Sound::vowel)
            continue;
        if (previous) {
            std::size_t start = i;
            if (i - *previous > 1 && word[i - 1].ipa != "ŋ") {
                start = i - 1;
                if (start - *previous > 1 && word[start].sound == Sound::liquid
                    && word[start - 1].sound == Sound::obstruent)
                    --start;
            }
            starts.push_back(start);
        }
        previous = i;
    }
    return starts;
}

std::vector<std::string> split_spelling(std::string_view word, std::size_t count)
{
    if (count == 0)
        return {};
    if (count == 1)
        return {std::string(word)};
    std::vector<std::string> whole(count);
    whole.front() = word;
    const auto decoded = decode_utf8(word);
    if (!decoded)
        return whole;
    const Letters& letters = *decoded;
    if (std::ranges::any_of(letters, [](const CodePoint& letter) { return is_digit(letter.value); }))
        return whole;

    std::vector<Run> runs = vowel_runs(letters);
    if (runs.empty())
        return split_evenly(word, letters, count);

    // Too many groups: silent e's first, from the end ("some-thing"), then
    // whatever comes last.
    while (runs.size() > count) {
        auto silent = runs.size();
        for (std::size_t i = runs.size(); i-- > 1;)
            if (runs[i].size() == 1 && lower_ascii(letters[runs[i].first].value) == U'e') {
                silent = i;
                break;
            }
        runs.erase(runs.begin() + static_cast<std::ptrdiff_t>(silent == runs.size() ? silent - 1 : silent));
    }
    // Too few: vowels next to each other are separate sounds ("pi-a-no").
    while (runs.size() < count) {
        const auto longest = std::ranges::max_element(runs, {}, &Run::size);
        std::size_t middle = longest->first + 1;
        while (middle < longest->last && is_mark(letters[middle].value))
            ++middle;
        if (middle >= longest->last)
            return split_evenly(word, letters, count);
        const std::size_t last = longest->last;
        longest->last = middle;
        runs.insert(longest + 1, Run{middle, last});
    }

    std::vector<std::size_t> starts;
    for (std::size_t i = 1; i < runs.size(); ++i) {
        // A dropped silent e ends its syllable.
        std::size_t first = runs[i - 1].last;
        for (std::size_t k = first; k < runs[i].first; ++k)
            if (is_vowel_letter(letters[k].value) && lower_ascii(letters[k].value) == U'e')
                first = k + 1;
        starts.push_back(first > runs[i - 1].last ? first : onset(letters, first, runs[i].first));
    }
    return cut(word, letters, starts);
}

std::optional<std::vector<CodePoint>> decode_utf8(std::string_view text)
{
    std::vector<CodePoint> out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        const auto byte = [&](std::size_t at) { return static_cast<unsigned char>(text[at]); };
        const unsigned char lead = byte(i);
        std::size_t length = 0;
        char32_t value = 0;
        char32_t smallest = 0;
        if (lead < 0x80) {
            length = 1;
            value = lead;
        } else if (lead >= 0xC2 && lead < 0xE0) {
            length = 2;
            value = lead & 0x1Fu;
            smallest = 0x80;
        } else if (lead >= 0xE0 && lead < 0xF0) {
            length = 3;
            value = lead & 0x0Fu;
            smallest = 0x800;
        } else if (lead >= 0xF0 && lead < 0xF5) {
            length = 4;
            value = lead & 0x07u;
            smallest = 0x10000;
        } else {
            return std::nullopt;
        }
        if (i + length > text.size())
            return std::nullopt;
        for (std::size_t k = 1; k < length; ++k) {
            if ((byte(i + k) & 0xC0u) != 0x80u)
                return std::nullopt;
            value = (value << 6) | (byte(i + k) & 0x3Fu);
        }
        if (value < smallest || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF))
            return std::nullopt;
        out.push_back({value, i, i + length});
        i += length;
    }
    return out;
}

std::vector<Quotation> quotations(std::string_view text)
{
    std::vector<Quotation> out;
    const auto characters = decode_utf8(text);
    if (!characters)
        return out;
    const auto latin = [](char32_t c) { return c == U'"' || c == U'“' || c == U'”'; };
    char32_t closer = 0; // inside a quotation: what closes it
    Quotation open;
    const auto add = [&](std::size_t end) {
        open.end = end;
        if (open.end > open.begin)
            out.push_back(open);
        closer = 0;
    };
    for (const CodePoint& c : *characters) {
        if (closer == 0) {
            if (latin(c.value))
                closer = U'"';
            else if (c.value == U'「')
                closer = U'」';
            else if (c.value == U'『')
                closer = U'』';
            else
                continue;
            open = {c.begin, c.end, c.end};
        } else if (closer == U'"' ? latin(c.value) : c.value == closer) {
            add(c.begin);
        }
    }
    if (closer != 0)
        add(text.size()); // unclosed: to the end
    return out;
}

void join_quotations(std::string_view text, Speech& speech)
{
    const std::vector<Quotation> quoted = quotations(text);
    if (quoted.empty())
        return;
    std::vector<Syllable> joined;
    joined.reserve(speech.syllables.size());
    std::size_t q = 0;
    for (std::size_t s = 0; s < speech.syllables.size();) {
        const auto begin_of = [&](std::size_t i) { return speech.words[speech.syllables[i].word].begin; };
        while (q < quoted.size() && quoted[q].end <= begin_of(s))
            ++q;
        const auto inside = [&](std::size_t i) {
            return q < quoted.size() && begin_of(i) >= quoted[q].open && begin_of(i) < quoted[q].end;
        };
        if (!inside(s)) {
            joined.push_back(std::move(speech.syllables[s++]));
            continue;
        }
        std::size_t last = s;
        while (last + 1 < speech.syllables.size() && inside(last + 1))
            ++last;
        Syllable one = std::move(speech.syllables[s]);
        for (std::size_t i = s + 1; i <= last; ++i) {
            const Syllable& y = speech.syllables[i];
            one.phonemes += y.phonemes;
            one.end = y.end;
            one.vowel_start = y.vowel_start;
            one.vowel_end = y.vowel_end;
            one.stressed = one.stressed || y.stressed;
        }
        // The words as typed, from the first word inside to the last's end.
        const std::size_t from = std::max(begin_of(s), quoted[q].begin);
        const std::size_t to = std::min(std::max(speech.words[speech.syllables[last].word].end, from), quoted[q].end);
        std::string words;
        bool space = false;
        for (const char c : text.substr(from, to - from)) {
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                space = !words.empty();
                continue;
            }
            if (space)
                words += ' ';
            space = false;
            words += c;
        }
        if (!words.empty())
            one.text = std::move(words);
        joined.push_back(std::move(one));
        s = last + 1;
    }
    speech.syllables = std::move(joined);
}

} // namespace pun::speech
