// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// CLASSIC's Japanese with kanji (issue #397, ADR 0417): with the OpenJTalk
// dictionary set, words with kanji are read by OpenJTalk and eSpeak NG speaks
// their kana; the words and syllables are given back in the typed text.
// Without it, everything is as before. The sentences are ones whose reading
// doesn't depend on which dictionary the tests fetch.

#include <pun/speech/japanese.hpp>
#include <pun/speech/render_set.hpp>
#include <pun/speech/speech.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace s = pun::speech;

namespace {

s::Speech say(const std::string& text, const char* voice = "classic")
{
    s::Result r = s::speak({text, "ja", 150, voice});
    CAPTURE(text, voice, r.message);
    REQUIRE(r.ok());
    return std::move(r.speech);
}

std::vector<std::string> texts(const s::Speech& speech)
{
    std::vector<std::string> out;
    for (const auto& syllable : speech.syllables) {
        out.push_back(syllable.text);
    }
    return out;
}

std::vector<std::string> words(const s::Speech& speech)
{
    std::vector<std::string> out;
    for (const auto& word : speech.words) {
        out.push_back(word.text);
    }
    return out;
}

// The marks of `kanji` are those of `kana`, in the same places.
void same_sound(const s::Speech& kanji, const s::Speech& kana)
{
    CHECK((kanji.audio == kana.audio));
    REQUIRE(kanji.syllables.size() == kana.syllables.size());
    for (std::size_t i = 0; i < kanji.syllables.size(); ++i) {
        CAPTURE(i);
        CHECK(kanji.syllables[i].start == kana.syllables[i].start);
        CHECK(kanji.syllables[i].end == kana.syllables[i].end);
        CHECK(kanji.syllables[i].vowel_start == kana.syllables[i].vowel_start);
        CHECK(kanji.syllables[i].vowel_end == kana.syllables[i].vowel_end);
        CHECK(kanji.syllables[i].phonemes == kana.syllables[i].phonemes);
        CHECK(kanji.syllables[i].word == kana.syllables[i].word);
    }
}

std::string without_spaces(std::string text)
{
    std::erase(text, ' ');
    return text;
}

// The words are the typed text's, in order; the syllables join to them (a
// word without a vowel, "っ", goes with the next, as it does in kana).
void typed_marks(const std::string& text, const s::Speech& speech)
{
    std::size_t byte = 0;
    std::string words;
    for (const auto& word : speech.words) {
        CHECK(word.begin >= byte);
        REQUIRE(word.end <= text.size());
        CHECK(text.substr(word.begin, word.end - word.begin) == word.text);
        byte = word.end;
        words += word.text;
    }
    std::string syllables;
    for (const auto& syllable : speech.syllables) {
        syllables += syllable.text;
    }
    CHECK(without_spaces(syllables) == without_spaces(words));
}

float peak(const std::vector<float>& audio)
{
    float loudest = 0.0f;
    for (const float v : audio) {
        loudest = std::max(loudest, std::abs(v));
    }
    return loudest;
}

} // namespace

TEST_CASE("japanese classic: without the dictionary, kanji are silent as before", "[speech][japanese]")
{
    s::set_japanese_dictionary("");
    const std::string text = "空に 星が 光る";
    const s::Speech before = say(text);
    // Only the kana sound: に, が, る.
    CHECK(before.syllables.size() == 3);
#if defined(PUN_TEST_OPENJTALK_DIC)
    // With it, then without it again: the same as before, sample for sample.
    s::set_japanese_dictionary(PUN_TEST_OPENJTALK_DIC);
    REQUIRE(s::japanese_available());
    CHECK(say(text).syllables.size() == 9);
    s::set_japanese_dictionary("");
    const s::Speech after = say(text);
    CHECK((after.audio == before.audio));
    CHECK(texts(after) == texts(before));
#endif
}

#if defined(PUN_TEST_OPENJTALK_DIC)

TEST_CASE("japanese classic: kana is never rewritten, the dictionary set or not", "[speech][japanese]")
{
    for (const char* text : {"よるの そらに ほしが ひかる", "わたしわ そらえ いく", "コーヒー、らーめん！ 123 abc",
                             "\xF0\x9F\x98\x80 ・ ー"}) {
        s::set_japanese_dictionary("");
        const s::Speech without = say(text, "classic/silver");
        s::set_japanese_dictionary(PUN_TEST_OPENJTALK_DIC);
        REQUIRE(s::japanese_available());
        const s::Speech with = say(text, "classic/silver");
        CAPTURE(text);
        CHECK((with.audio == without.audio));
        CHECK(texts(with) == texts(without));
        CHECK(words(with) == words(without));
    }
}

TEST_CASE("japanese classic: kanji read as their kana", "[speech][japanese]")
{
    s::set_japanese_dictionary(PUN_TEST_OPENJTALK_DIC);
    REQUIRE(s::japanese_available());
    struct Case {
        const char* kanji;
        const char* kana; // the same reading, typed
        std::vector<std::string> syllables;
    };
    const Case cases[] = {
        {"空に 星が 光る", "そらに ほしが ひかる", {"空", "", "に", "星", "", "が", "光る", "", ""}},
        {"東京に 行く", "とーきょーに いく", {"東京", "", "に", "行く", ""}},
        // は read as わ, へ as え: their pronunciation, in typed words with
        // kanji. Words all in kana stay as typed.
        {"私は 空へ いく", "わたしわ そらえ いく", {"私", "", "", "は", "空", "", "へ", "い", "く"}},
        {"山、川。", "やま、かわ。", {"山", "", "川", ""}},
    };
    for (const auto& c : cases) {
        for (const char* voice : {"classic", "classic/silver", "classic/hush"}) {
            CAPTURE(c.kanji, voice);
            const s::Speech kanji = say(c.kanji, voice);
            const s::Speech kana = say(c.kana, voice);
            same_sound(kanji, kana);
            typed_marks(c.kanji, kanji);
            CHECK(texts(kanji) == c.syllables);
        }
    }
}

TEST_CASE("japanese classic: a kanji sentence renders, a syllable for each mora", "[speech][japanese]")
{
    s::set_japanese_dictionary(PUN_TEST_OPENJTALK_DIC);
    REQUIRE(s::japanese_available());
    // No long vowels, ん or っ: each mora is a vowel that sounds.
    const std::string text = "青い 空に 白い 雲が 浮かぶ";
    const auto read = s::japanese::read(text);
    REQUIRE(read.ok);
    std::size_t morae = 0;
    for (const auto& sentence : read.sentences) {
        morae += sentence.morae.size();
    }
    CHECK(morae == 15); // あおい そらに しろい くもが うかぶ

    for (const char* voice : {"classic", "classic/amber", "classic/hush"}) {
        CAPTURE(voice);
        const auto r = s::render({voice, "ja", 150, text});
        CAPTURE(r.error);
        REQUIRE(r.ok());
        const auto syllables = r.speech->syllables();
        CHECK(syllables.size() == morae);
        std::vector<std::string> spelled;
        for (const auto& syllable : syllables) {
            spelled.push_back(syllable.text);
        }
        CHECK(spelled == std::vector<std::string>{"青い", "", "", "空", "", "に", "白い", "", "", "雲", "", "が",
                                                  "浮かぶ", "", ""});
        const auto& sample = *r.speech->audio();
        const float* audio = sample.channel(0);
        const auto frames = static_cast<std::size_t>(sample.frames());
        const double seconds = static_cast<double>(frames) / sample.sample_rate();
        UNSCOPED_INFO(voice << ": " << seconds << " s, " << syllables.size() << " syllables");
        CHECK(seconds > 1.5); // 15 morae at 150 words a minute
        CHECK(seconds < 6.0);
        CHECK(peak(std::vector<float>(audio, audio + frames)) > 0.1f);
        // Each syllable sounds where it is marked.
        for (const auto& syllable : syllables) {
            REQUIRE(syllable.vowel_end <= static_cast<std::int64_t>(frames));
            CHECK(peak(std::vector<float>(audio + syllable.vowel_start, audio + syllable.vowel_end)) > 0.02f);
        }
    }
}

TEST_CASE("japanese classic: odd texts keep the marks in order", "[speech][japanese]")
{
    s::set_japanese_dictionary(PUN_TEST_OPENJTALK_DIC);
    REQUIRE(s::japanese_available());
    for (const char* text : {"ｶﾀｶﾅ 漢字", "１２３ 円", "々 〆 〇", "今日は良い天気です。明日は？", "abc 東京 123",
                             "東京東京東京東京", "\xF0\xA0\x80\x8B 𠮷野家", "ー漢字ー", "っ 山 ん"}) {
        CAPTURE(text);
        const s::Speech speech = say(text);
        typed_marks(text, speech);
        std::size_t at = 0;
        for (const auto& syllable : speech.syllables) {
            CHECK(syllable.start >= at);
            CHECK(syllable.vowel_end > syllable.vowel_start);
            CHECK(syllable.end >= syllable.vowel_end);
            at = syllable.end;
        }
        CHECK(at <= speech.audio.size());
    }
}

#endif
