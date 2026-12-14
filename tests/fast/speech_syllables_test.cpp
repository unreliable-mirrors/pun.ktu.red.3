// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The syllable rules on their own (issue #347): phonemes into syllables, a
// word's spelling into as many parts.

#include "syllables.hpp"

#include <catch2/catch_test_macros.hpp>

#include <numeric>
#include <string>
#include <vector>

using namespace pun::speech;

namespace {

// v: vowel, l: liquid, o: obstruent, n: nasal, g: the "ng" sound.
std::vector<Phoneme> phonemes(const std::string& kinds)
{
    std::vector<Phoneme> list;
    for (const char kind : kinds) {
        Phoneme phoneme;
        switch (kind) {
        case 'v': phoneme.sound = Sound::vowel; break;
        case 'l': phoneme.sound = Sound::liquid; break;
        case 'o': phoneme.sound = Sound::obstruent; break;
        case 'g': phoneme.ipa = "ŋ"; [[fallthrough]];
        default: phoneme.sound = Sound::nasal; break;
        }
        list.push_back(phoneme);
    }
    return list;
}

using Starts = std::vector<std::size_t>;
using Parts = std::vector<std::string>;

} // namespace

TEST_CASE("syllables: the consonant before a vowel starts its syllable", "[speech]")
{
    CHECK(syllable_starts(phonemes("")).empty());
    CHECK(syllable_starts(phonemes("ooo")).empty());
    CHECK(syllable_starts(phonemes("ov")).empty());
    CHECK(syllable_starts(phonemes("ovlv")) == Starts{2});   // hel-lo
    CHECK(syllable_starts(phonemes("vv")) == Starts{1});     // no consonant
    CHECK(syllable_starts(phonemes("ovoov")) == Starts{3});  // doc-tor
    CHECK(syllable_starts(phonemes("volvn")) == Starts{1});  // a-pron
    CHECK(syllable_starts(phonemes("vooolv")) == Starts{3}); // ex-tra
    CHECK(syllable_starts(phonemes("ovgvg")) == Starts{3});  // sing-ing
    CHECK(syllable_starts(phonemes("ovovov")) == Starts{2, 4});
}

TEST_CASE("syllables: a word's spelling splits where a reader would", "[speech]")
{
    CHECK(split_spelling("stone", 1) == Parts{"stone"});
    CHECK(split_spelling("hello", 2) == Parts{"hel", "lo"});
    CHECK(split_spelling("banana", 3) == Parts{"ba", "na", "na"});
    CHECK(split_spelling("something", 2) == Parts{"some", "thing"});
    CHECK(split_spelling("piano", 3) == Parts{"pi", "a", "no"});
    CHECK(split_spelling("mother", 2) == Parts{"mo", "ther"});
    CHECK(split_spelling("window", 2) == Parts{"win", "dow"});
    CHECK(split_spelling("beyond", 2) == Parts{"be", "yond"});
    CHECK(split_spelling("Überfall", 3) == Parts{"Ü", "ber", "fall"});
    CHECK(split_spelling("quelque", 2) == Parts{"quel", "que"});
    CHECK(split_spelling("labas", 2) == Parts{"la", "bas"});
    CHECK(split_spelling("молоко", 3) == Parts{"мо", "ло", "ко"});
    CHECK(split_spelling("사랑", 2) == Parts{"사", "랑"});
    // No part for each syllable: the first has the word.
    CHECK(split_spelling("20", 2) == Parts{"20", ""});
    CHECK(split_spelling("B", 2) == Parts{"B", ""});
    CHECK(split_spelling("", 2) == Parts{"", ""});
    CHECK(split_spelling("word", 0).empty());
}

TEST_CASE("syllables: the parts of a spelling join to the word, for any count", "[speech]")
{
    for (const std::string word : {"rhythm", "queue", "strengths", "naïve", "Świętość", "a\xCC\x81rbol", "e", "x",
                                   "नमस्ते", "ευχαριστώ", "eeee", "mississippi"}) {
        for (std::size_t count = 1; count < 9; ++count) {
            const Parts parts = split_spelling(word, count);
            CAPTURE(word, count);
            CHECK(parts.size() == count);
            CHECK(std::accumulate(parts.begin(), parts.end(), std::string()) == word);
            for (const std::string& part : parts)
                CHECK(decode_utf8(part).has_value());
        }
    }
}

TEST_CASE("syllables: UTF-8 is checked", "[speech]")
{
    CHECK(decode_utf8("")->empty());
    const auto letters = decode_utf8("aé€😀");
    REQUIRE(letters.has_value());
    REQUIRE(letters->size() == 4);
    CHECK((*letters)[1].value == U'é');
    CHECK((*letters)[3].value == U'😀');
    CHECK((*letters)[3].begin == 6);
    CHECK((*letters)[3].end == 10);
    for (const std::string bad : {"\x80", "\xC3", "\xC0\xAF", "\xE2\x82", "\xED\xA0\x80", "\xF4\x90\x80\x80", "\xFF"})
        CHECK_FALSE(decode_utf8(bad).has_value());
}
