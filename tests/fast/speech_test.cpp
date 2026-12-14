// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Text to speech (issue #347, ADR 0374): audio and syllable marks from
// eSpeak NG, its data compiled in.

#include <pun/speech/speech.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <thread>
#include <vector>

namespace s = pun::speech;

namespace {

s::Speech say(const std::string& text, const std::string& language = "en-us",
              int words_per_minute = s::default_words_per_minute)
{
    s::Result result = s::speak({text, language, words_per_minute});
    CAPTURE(text, language, result.message);
    REQUIRE(result.ok());
    return std::move(result.speech);
}

float peak(const s::Speech& speech, std::size_t begin, std::size_t end)
{
    float loudest = 0.0f;
    for (std::size_t i = begin; i < end; ++i)
        loudest = std::max(loudest, std::abs(speech.audio[i]));
    return loudest;
}

std::vector<std::string> texts(const s::Speech& speech)
{
    std::vector<std::string> list;
    for (const s::Syllable& syllable : speech.syllables)
        list.push_back(syllable.text);
    return list;
}

// What every result with syllables keeps.
void check_marks(const std::string& text, const s::Speech& speech)
{
    CAPTURE(text);
    REQUIRE_FALSE(speech.syllables.empty());
    std::size_t sample = 0;
    std::size_t word = 0;
    for (const s::Syllable& syllable : speech.syllables) {
        CAPTURE(syllable.text, syllable.phonemes);
        CHECK(syllable.start >= sample);
        CHECK(syllable.vowel_start >= syllable.start);
        CHECK(syllable.vowel_end > syllable.vowel_start);
        CHECK(syllable.vowel_end <= syllable.end);
        REQUIRE(syllable.end <= speech.audio.size());
        CHECK(syllable.word >= word);
        REQUIRE(syllable.word < speech.words.size());
        CHECK_FALSE(syllable.phonemes.empty());
        CHECK(peak(speech, syllable.vowel_start, syllable.vowel_end) > 0.02f);
        sample = syllable.end;
        word = syllable.word;
    }
    std::size_t byte = 0;
    for (const s::Word& spoken : speech.words) {
        CHECK(spoken.begin >= byte);
        REQUIRE(spoken.end <= text.size());
        CHECK(text.substr(spoken.begin, spoken.end - spoken.begin) == spoken.text);
        byte = spoken.end;
    }
}

} // namespace

TEST_CASE("speech: a sentence gives audio that isn't silent", "[speech]")
{
    const std::string text = "The yellow lamp is humming.";
    const s::Speech speech = say(text);
    CHECK(speech.sample_rate == 22050.0);
    CHECK(speech.audio.size() > 22050);
    CHECK(speech.audio.size() < 22050 * 4);
    const float loudest = peak(speech, 0, speech.audio.size());
    CHECK(loudest > 0.1f);
    CHECK(loudest <= 1.0f);
    check_marks(text, speech);
}

TEST_CASE("speech: known words give their syllables in order", "[speech]")
{
    using Texts = std::vector<std::string>;
    CHECK(texts(say("lamp")) == Texts{"lamp"});
    CHECK(texts(say("window")) == Texts{"win", "dow"});
    CHECK(texts(say("banana")) == Texts{"ba", "na", "na"});
    CHECK(texts(say("Hello, yellow banana!")) == Texts{"Hel", "lo", "yel", "low", "ba", "na", "na"});

    const std::string text = "Seven paper windows, one tomato.";
    const s::Speech speech = say(text);
    check_marks(text, speech);
    std::vector<std::size_t> per_word(speech.words.size());
    for (const s::Syllable& syllable : speech.syllables)
        ++per_word[syllable.word];
    CHECK(per_word == std::vector<std::size_t>{2, 2, 2, 1, 3});
    REQUIRE(speech.words.size() == 5);
    CHECK(speech.words[2].text == "windows");
    CHECK(speech.words[4].text == "tomato");
    // to-MA-to
    CHECK_FALSE(speech.syllables[7].stressed);
    CHECK(speech.syllables[8].stressed);
}

TEST_CASE("speech: the marks hold over clauses, rates and unusual text", "[speech]")
{
    for (const std::string text : {"Blue rain. Green rain! Who called? Nobody, really; only the little button.",
                                   "I have 21 red boats, 3 of them in the U.S.A.", "don't stop the rhythm",
                                   "well-known (quiet) \"words\" ... psst", "one\ntwo\tthree\x01"
                                                                          "20S four",
                                   "psst", "a a a", "<b>bold</b> & [[kæt]]"}) {
        for (const int rate : {1, 80, 175, 450, 9999}) {
            CAPTURE(rate);
            check_marks(text, say(text, "en-us", rate));
        }
    }
}

TEST_CASE("speech: a number is one word, its spelling on the first syllable", "[speech]")
{
    const s::Speech speech = say("take 2026");
    REQUIRE(speech.words.size() == 2);
    CHECK(speech.words[1].text == "2026");
    const std::vector<std::string> parts = texts(speech);
    REQUIRE(parts.size() > 4);
    CHECK(parts[1] == "2026");
    CHECK(parts[2].empty());
}

TEST_CASE("speech: a word's last sound is its own before another word's vowel", "[speech]")
{
    const s::Speech speech = say("rhythm of");
    REQUIRE(speech.syllables.size() == 3);
    CHECK(speech.syllables[1].phonemes == "ðəm");
    CHECK(speech.syllables[1].end - speech.syllables[1].vowel_end > 500);
}

TEST_CASE("speech: odd texts in every language keep the marks in order", "[speech]")
{
    // Texts like these read or wrote past eSpeak NG 1.52.0's buffers
    // (cmake/patches/espeak-ng/0002).
    const char* const texts_to_say[] = {
        "8526!4 777777777777 1234567890123456789012345678901234567890 99,999.999 MCMXCIX 3rd",
        "ywkl xz wvuhggcs khnvbsclyoohkylzlez l jgvhuwnus",
        "a.b.c.d.e.f.g.h.i.j.k.l.m.n.o.p.q.r.s.t.u.v.w.x.y.z... \"(!?)\" <b> &amp; [[x]]",
        "žalia ночь γάτα नमस्ते 안녕 こんにちは مرحبا שלום \U0001F600 ქა",
    };
    for (const s::Language& language : s::languages()) {
        for (const char* const text : texts_to_say) {
            INFO(language.id << ": " << text);
            const s::Result result = s::speak({text, language.id, 450});
            REQUIRE(result.ok());
            std::size_t at = 0;
            for (const s::Syllable& syllable : result.speech.syllables) {
                REQUIRE(syllable.start >= at);
                REQUIRE(syllable.vowel_start >= syllable.start);
                REQUIRE(syllable.vowel_end > syllable.vowel_start);
                REQUIRE(syllable.end >= syllable.vowel_end);
                REQUIRE(syllable.word < result.speech.words.size());
                at = syllable.end;
            }
            REQUIRE(at <= result.speech.audio.size());
        }
    }
}

TEST_CASE("speech: the voices, feminine first, each with its own sound in every kind of language", "[speech]")
{
    const std::vector<s::Voice> voices = s::voices();
    REQUIRE(voices.size() == 8);
    CHECK(std::ranges::count(voices, s::VoiceKind::feminine, &s::Voice::kind) == 4);
    CHECK(std::ranges::count(voices, s::VoiceKind::masculine, &s::Voice::kind) == 3);
    CHECK(std::ranges::count(voices, s::VoiceKind::whisper, &s::Voice::kind) == 1);
    CHECK(voices.front().kind == s::VoiceKind::feminine);
    CHECK(std::ranges::count(voices, s::plain_voice, &s::Voice::id) == 1);

    struct Line {
        const char* language;
        const char* text;
    };
    for (const Line& line : {Line{"en-us", "silver rain, quiet water"}, Line{"ja", "よるの そらに ほしが ひかる"},
                             Line{"es", "la luna canta"}, Line{"de", "der Mond singt leise"}, Line{"lt", "žalia žuvis"},
                             Line{"ko", "나무"}}) {
        std::vector<s::Speech> said;
        for (const s::Voice& voice : voices) {
            CAPTURE(voice.id, line.language);
            s::Result result = s::speak({line.text, line.language, 160, voice.id});
            REQUIRE(result.ok());
            check_marks(line.text, result.speech);
            for (const s::Speech& other : said) {
                CHECK_FALSE((result.speech.audio == other.audio)); // a missing variant would be the plain voice
                CHECK(result.speech.syllables.size() == other.syllables.size());
            }
            said.push_back(std::move(result.speech));
        }
    }
    // A voice leaves nothing behind for the next call.
    const s::Speech plain = say("over the water");
    (void)s::speak({"over the water", "en-us", 175, "classic/mist"});
    CHECK((say("over the water").audio == plain.audio));
}

TEST_CASE("speech: odd texts in every voice keep the marks in order", "[speech]")
{
    for (const s::Voice& voice : s::voices()) {
        for (const char* language : {"en-us", "ja", "ar", "ru", "hi", "vi"}) {
            for (const char* const text : {"8526!4 777777777777 99,999.999 MCMXCIX 3rd", "ywkl xz wvuhggcs khnvbsclyoohkylzlez",
                                           "žalia ночь γάτα नमस्ते 안녕 んー っ ゃ مرحبا שלום \U0001F600"}) {
                INFO(voice.id << ", " << language << ": " << text);
                const s::Result result = s::speak({text, language, 450, voice.id});
                REQUIRE(result.ok());
                std::size_t at = 0;
                for (const s::Syllable& syllable : result.speech.syllables) {
                    REQUIRE(syllable.start >= at);
                    REQUIRE(syllable.vowel_end > syllable.vowel_start);
                    REQUIRE(syllable.end >= syllable.vowel_end);
                    at = syllable.end;
                }
                REQUIRE(at <= result.speech.audio.size());
            }
        }
    }
}

// Syllables follow the vowels that sound, not the moras (issue #362): a long
// vowel is one, a small tsu closes the syllable before it, small kana go with
// theirs, and ん mostly ends a syllable but is one before a vowel, a glide, s or h.
TEST_CASE("speech: Japanese in kana, a syllable for each vowel that sounds", "[speech]")
{
    struct Case {
        const char* text;
        std::size_t syllables;
    };
    for (const Case& c : {Case{"さくら", 3}, Case{"らーめん", 2}, Case{"コーヒー", 2}, Case{"おかあさん", 3},
                          Case{"きっと", 2}, Case{"まって", 2}, Case{"がっこー", 2}, Case{"あっ", 1},
                          Case{"きゃ きゅ きょ", 3}, Case{"ちゅ しゃ じゃ", 3}, Case{"ティー ファ チェ", 3},
                          Case{"そんな", 2}, Case{"にゃんこ", 2}, Case{"ほんや", 3}, Case{"せんせい", 4},
                          Case{"わたしわ そらえ いく", 9}, Case{"うみを みる", 5}, Case{"ありがとう", 5}}) {
        for (const char* voice : {"classic", "classic/silver"}) {
            CAPTURE(c.text, voice);
            const s::Result result = s::speak({c.text, "ja", 150, voice});
            REQUIRE(result.ok());
            check_marks(c.text, result.speech);
            CHECK(result.speech.syllables.size() == c.syllables);
        }
    }
    // The long vowel is longer, and is what is held.
    const s::Speech held = say("らー", "ja");
    const s::Speech quick = say("ら", "ja");
    const auto vowel = [](const s::Speech& speech) { return speech.syllables[0].vowel_end - speech.syllables[0].vowel_start; };
    CHECK(vowel(held) > vowel(quick));
}

TEST_CASE("speech: a higher rate is shorter", "[speech]")
{
    const std::string text = "A slow train over the river";
    CHECK(say(text, "en-us", 100).audio.size() > say(text, "en-us", 200).audio.size() * 3 / 2);
}

TEST_CASE("speech: text with nothing to say is empty, not an error", "[speech]")
{
    for (const std::string text : {"", "   ", "\n", "..."}) {
        CAPTURE(text);
        const s::Speech speech = say(text);
        CHECK(speech.audio.empty());
        CHECK(speech.syllables.empty());
        CHECK(speech.words.empty());
    }
}

TEST_CASE("speech: other languages, in UTF-8", "[speech]")
{
    struct Case {
        std::string language;
        std::string text;
        std::size_t syllables;
        std::size_t words;
    };
    for (const Case& c : {Case{"lt", "Žalia žuvis", 4, 2}, Case{"de", "Grüße, schöner Mond", 5, 3},
                          Case{"es", "mañana azul", 5, 2}, Case{"fr-fr", "déjà l'été", 4, 2},
                          Case{"ru", "синяя вода", 5, 2}, Case{"el", "καλημέρα", 4, 1}, Case{"ko", "나무", 2, 1},
                          Case{"pl", "żółta łódź", 3, 2}}) {
        const s::Speech speech = say(c.text, c.language);
        check_marks(c.text, speech);
        CAPTURE(c.text, texts(speech));
        CHECK(speech.syllables.size() == c.syllables);
        CHECK(speech.words.size() == c.words);
    }
    // A first l that eSpeak NG marks as its own syllable isn't one.
    CHECK(texts(say("labas", "lt")) == std::vector<std::string>{"la", "bas"});
    // The spelling's parts are whole letters.
    CHECK(texts(say("mañana", "es")) == std::vector<std::string>{"ma", "ña", "na"});
}

TEST_CASE("speech: a word without a vowel goes with the next", "[speech]")
{
    const std::string text = "v lese";
    const s::Speech speech = say(text, "cs");
    check_marks(text, speech);
    CHECK(texts(speech) == std::vector<std::string>{"v le", "se"});
}

TEST_CASE("speech: every listed language speaks", "[speech]")
{
    const std::vector<s::Language> languages = s::languages();
    CHECK(languages.size() >= 50);
    for (const char* id : {"en-us", "en-gb", "es", "fr-fr", "de", "lt", "ja", "pt-br"})
        CHECK(std::ranges::count(languages, id, &s::Language::id) == 1);
    for (const s::Language& language : languages) {
        CAPTURE(language.id);
        CHECK_FALSE(language.name.empty());
        check_marks("2 3 4", say("2 3 4", language.id));
    }
}

TEST_CASE("speech: errors are returned", "[speech]")
{
    const auto fails = [](const s::Request& request, s::Error error) {
        const s::Result result = s::speak(request);
        CHECK(result.error == error);
        CHECK_FALSE(result.ok());
        CHECK_FALSE(result.message.empty());
        CHECK(result.speech.audio.empty());
        CHECK(result.speech.syllables.empty());
    };
    fails({.text = "hello", .language = "xx-none"}, s::Error::unknown_language);
    fails({.text = "hello", .language = ""}, s::Error::unknown_language);
    fails({.text = "hello", .language = "../en"}, s::Error::unknown_language);
    fails({.text = "hello", .voice = "classic/nobody"}, s::Error::unknown_voice);
    fails({.text = "hello", .voice = ""}, s::Error::unknown_voice);
    fails({.text = "caf\xC3"}, s::Error::invalid_text);
    fails({.text = std::string(s::max_text_bytes + 1, 'a')}, s::Error::text_too_long);
    // And the next call is fine.
    CHECK(say("hello", "EN-US").syllables.size() == 2);
}

TEST_CASE("speech: the same request gives the same result, whatever came before", "[speech]")
{
    const std::string text = "Soft shoes, fast horses";
    const s::Speech first = say(text);
    (void)say("Ein anderes Lied", "de", 300);
    const s::Speech second = say(text);
    CHECK((first.audio == second.audio)); // not printed: long
    REQUIRE(first.syllables.size() == second.syllables.size());
    for (std::size_t i = 0; i < first.syllables.size(); ++i) {
        CHECK(first.syllables[i].start == second.syllables[i].start);
        CHECK(first.syllables[i].vowel_start == second.syllables[i].vowel_start);
        CHECK(first.syllables[i].text == second.syllables[i].text);
    }
}

TEST_CASE("speech: calls from several threads wait for each other", "[speech]")
{
    const s::Speech expected = say("over the water");
    std::vector<s::Result> results(4);
    {
        std::vector<std::jthread> threads;
        for (s::Result& result : results)
            threads.emplace_back([&result] { result = s::speak({.text = "over the water"}); });
    }
    for (const s::Result& result : results) {
        REQUIRE(result.ok());
        CHECK((result.speech.audio == expected.audio));
    }
}
