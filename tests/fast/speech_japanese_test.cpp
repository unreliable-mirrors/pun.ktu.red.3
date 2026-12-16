// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Japanese through OpenJTalk (issue #395, ADR 0417): without a dictionary
// nothing reads; with the one CMake fetches for the tests (pyopenjtalk-plus's,
// the one the VOICES JAPANESE pack carries; ADR 0424), kanji and kana read
// to upstream Piper's phonemes (expected values from piper1-gpl's own golden
// sentences and tests), piper-plus's tokens (the N variants and question
// markers its tests check), with their prosody features, the morae with their
// spans in each, and the words with their readings.

#include "support/temp_path.hpp"

#include <pun/speech/japanese.hpp>
#include <pun/speech/speech.hpp>

#include "syllables.hpp" // decode_utf8

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace jp = pun::speech::japanese;

namespace {

std::string joined(const std::vector<std::string>& parts)
{
    std::string out;
    for (const auto& p : parts) {
        out += (out.empty() ? "" : " ") + p;
    }
    return out;
}

std::string plus_tokens(const jp::Sentence& s)
{
    std::string out;
    for (const auto& t : s.plus) {
        out += (out.empty() ? "" : " ") + t.token;
    }
    return out;
}

std::string phones(const jp::Sentence& s)
{
    std::string out;
    for (const auto& p : s.phones) {
        out += (out.empty() ? "" : " ") + p.phone;
    }
    return out;
}

#if defined(PUN_TEST_OPENJTALK_DIC)
// The test dictionary set, and one sentence read.
jp::Sentence one(const std::string& text)
{
    pun::speech::set_japanese_dictionary(PUN_TEST_OPENJTALK_DIC);
    const auto r = jp::read(text);
    REQUIRE(r.ok);
    REQUIRE(r.sentences.size() == 1);
    return r.sentences[0];
}
#endif

} // namespace

TEST_CASE("japanese: nothing reads without a dictionary", "[speech][japanese]")
{
    pun::speech::set_japanese_dictionary("");
    CHECK_FALSE(pun::speech::japanese_available());
    auto r = jp::read("今日は良い天気です。");
    CHECK_FALSE(r.ok);
    CHECK(r.message == "no Japanese dictionary");
    CHECK(r.sentences.empty());

    // A folder that isn't one (missing, or without the dictionary's files).
    const auto dir = pun::test::unique_temp_path("japanese-dic");
    pun::speech::set_japanese_dictionary(dir.string());
    CHECK_FALSE(pun::speech::japanese_available());
    std::filesystem::create_directories(dir);
    CHECK_FALSE(pun::speech::japanese_available());
    r = jp::read("東京");
    CHECK_FALSE(r.ok);
    CHECK(r.message == "the Japanese dictionary doesn't load");
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    pun::speech::set_japanese_dictionary("");
}

#if defined(PUN_TEST_OPENJTALK_DIC)

TEST_CASE("japanese: the dictionary loads; text that isn't UTF-8 or is too long fails", "[speech][japanese]")
{
    pun::speech::set_japanese_dictionary(PUN_TEST_OPENJTALK_DIC);
    CHECK(pun::speech::japanese_available());
    CHECK_FALSE(jp::read("\xff\xfe"));
    CHECK(jp::read("\xff\xfe").message == "the text isn't UTF-8");
    CHECK_FALSE(jp::read(std::string(pun::speech::max_text_bytes + 1, 'a')));
    // Nothing to say: no sentences, no error.
    for (const char* empty : {"", "   ", "。", "！？"}) {
        CAPTURE(empty);
        const auto r = jp::read(empty);
        CHECK(r.ok);
        CHECK(r.sentences.empty());
    }
    // Let go of, then loaded again.
    pun::speech::set_japanese_dictionary("");
    CHECK_FALSE(pun::speech::japanese_available());
    pun::speech::set_japanese_dictionary(PUN_TEST_OPENJTALK_DIC);
    CHECK(pun::speech::japanese_available());
}

TEST_CASE("japanese: upstream Piper's phonemes, as its golden sentences", "[speech][japanese]")
{
    // piper1-gpl libpiper/tests/test_japanese.cpp, run as it says against
    // pyopenjtalk-plus's dictionary (ADR 0424): 7 of its 8 sentences. The
    // eighth, 三分の二は小数で表せます。, is the known difference: we read 三分
    // as サンプン, as the dictionary does; pyopenjtalk-plus makes it サンブン
    // in its Python reading rules, which we don't run.
    struct Case {
        const char* text;
        const char* piper;
    };
    const Case cases[] = {
        {"今日は良い天気です。", "k ʲ o ↓ o w a # j o ↓ i # t e ↓ ɴ k i d e s ɯ ."},
        {"これは1.5リットルのペットボトルです。",
         "k o ↑ ɾ e w a # i ↓ ʔ t e ɴ # ɡ o ↑ ɾ i ↓ ʔ t o ɾ ɯ n o # p e ↑ ʔ t o b o ↓ t o ɾ ɯ d e s ɯ ."},
        {"元気ですか？", "ɡ e ↓ ɴ k i d e s ɯ k a ?"},
        {"野球の球を投げた。", "j a ↑ k ʲ ɯ ɯ n o # t a ↓ m a o # n a ↓ ɡ e t a ."},
        {"おはようございます。", "o ↑ h a j o o # ɡ o ↑ z a i m a ↓ s ɯ ."},
        {"食べさせられたくなかった。", "t a ↑ b e s a s e ɾ a ↓ ɾ e t a k ɯ n a k a ʔ t a ."},
        {"情報が不足する場合は連絡してください。",
         "d ʑ o ↑ o h o o ɡ a # ɸ ɯ ↑ s o k ɯ s ɯ ɾ ɯ # b a ↑ a i w a # ɾ e ↑ ɴ ɾ a k ɯ ɕ i t e k ɯ d a s a ↓ i ."},
    };
    for (const auto& c : cases) {
        CAPTURE(c.text);
        CHECK(joined(one(c.text).piper) == c.piper);
    }
}

TEST_CASE("japanese: kanji read, particles, accent and question as piper1-gpl's tests", "[speech][japanese]")
{
    const auto segmental = [](const std::string& text) {
        std::string out;
        for (const auto& p : one(text).phones) {
            const bool devoiced = p.phone.size() == 1 && std::string("AIUEO").find(p.phone[0]) != std::string::npos;
            out += p.phone == "pau" ? "" : devoiced ? std::string(1, static_cast<char>(std::tolower(p.phone[0]))) : p.phone;
        }
        return out;
    };
    // 東京 is to-o-kyo-o, as its kana; 東 alone is higashi.
    CHECK(segmental("東京") == "tookyoo");
    CHECK(segmental("東京") == segmental("とうきょう"));
    CHECK(segmental("東") == "higashi");
    CHECK(segmental("123円") == "hyakunijuusaNeN");
    // は as a particle is wa.
    CHECK(joined(one("私は").piper).starts_with("w a ↑ t"));
    // 雨 (high-low) against 飴 (low-high); 橋 and 端 differ once a particle follows.
    CHECK(joined(one("雨が降る").piper).starts_with("a ↓ m e"));
    CHECK(joined(one("飴が好き").piper).starts_with("a ↑ m e"));
    CHECK(joined(one("橋の").piper).find("↓") != std::string::npos);
    CHECK(joined(one("端の").piper).find("↓") == std::string::npos);
    // A question, a statement, and a statement without its full stop.
    CHECK(joined(one("そうですか？").piper).ends_with("?"));
    CHECK(one("そうですか？").question);
    CHECK(joined(one("そうです。").piper).ends_with("."));
    CHECK(joined(one("そうです").piper).ends_with("d e s ɯ ."));
    // Long vowels stay two morae: four o, no length mark.
    const auto tokyo = one("東京").piper;
    CHECK(std::count(tokyo.begin(), tokyo.end(), "o") == 4);
    // Every phoneme a single code point.
    for (const auto& p : one("今日はいい天気ですね、音楽を聞きたいです。").piper) {
        CAPTURE(p);
        const auto cps = pun::speech::decode_utf8(p);
        REQUIRE(cps);
        CHECK(cps->size() == 1);
    }
}

TEST_CASE("japanese: sentences split at their end marks, a space is no pause", "[speech][japanese]")
{
    pun::speech::set_japanese_dictionary(PUN_TEST_OPENJTALK_DIC);
    CHECK(jp::read("今日はいい天気ですね。明日は雨です。").sentences.size() == 2);
    const std::string text = "えっ、そうですか？やった！";
    const auto r = jp::read(text);
    REQUIRE(r.sentences.size() == 2);
    CHECK(r.sentences[0].bytes == jp::Span{0, text.find("やった")});
    CHECK(r.sentences[1].bytes == jp::Span{text.find("やった"), text.size()});
    // 、 is a pause inside a sentence.
    CHECK(joined(r.sentences[0].piper) == "e ↓ ʔ , s o ↑ o d e s ɯ ↓ k a ?");
    CHECK(r.sentences[0].kana == "エッ、ソーデスカ");
    CHECK(jp::read("1.5リットルの水。").sentences.size() == 1);
    // A space, half- or full-width, isn't read as a pause (as pyopenjtalk-plus).
    CHECK(phones(one("今日は いい天気")) == phones(one("今日はいい天気")));
    CHECK(phones(one("今日は　いい天気")) == phones(one("今日はいい天気")));
}

TEST_CASE("japanese: piper-plus's tokens, N variants, question markers and prosody", "[speech][japanese]")
{
    // piper-plus's tests (src/python/g2p/tests/test_japanese.py).
    CHECK(plus_tokens(one("新聞")) == "^ sh i [ N_m b u N_uvular $");
    CHECK(plus_tokens(one("こんにちは")) == "^ k o [ N_n n i ch i w a $");
    CHECK(plus_tokens(one("文化")) == "^ b u ] [ N_ng k a $");
    CHECK(plus_tokens(one("本")) == "^ h o ] [ N_uvular $");
    CHECK(one("何？").plus.back().token == "?");
    CHECK(one("何？！").plus.back().token == "?!");
    CHECK(one("何。？").plus.back().token == "?.");
    CHECK(one("何～？").plus.back().token == "?~");
    CHECK(one("何").plus.back().token == "$");

    // Each token's key in a voice's phoneme_id_map: piper-plus's private-use
    // characters for its multi-letter tokens.
    const auto s = one("今日は良い天気です。");
    CHECK(plus_tokens(s) ==
          "^ ky o ] [ o w a y o ] [ i t e ] [ N_ng k i d e s U $");
    const auto symbol = [&s](const std::string& token) {
        const auto it = std::find_if(s.plus.begin(), s.plus.end(), [&](const jp::PlusToken& t) { return t.token == token; });
        REQUIRE(it != s.plus.end());
        return it->symbol;
    };
    CHECK(symbol("ky") == "\xee\x80\x86");   // U+E006
    CHECK(symbol("N_ng") == "\xee\x80\x9b"); // U+E01B
    CHECK(symbol("o") == "o");
    CHECK(symbol("^") == "^");
    // The prosody features: the phone's A1/A2/A3, 0 for the marks.
    CHECK(s.plus[1].a1 == 0); // ky: the nucleus, mora 1 of 3 (from the end: 3)
    CHECK(s.plus[1].a2 == 1);
    CHECK(s.plus[1].a3 == 3);
    CHECK(s.plus[3].token == "]");
    CHECK((s.plus[3].a1 == 0 && s.plus[3].a2 == 0 && s.plus[3].a3 == 0));
    CHECK(s.plus[5].a1 == 1); // o: mora 2, one after the nucleus
    CHECK(s.plus[5].a2 == 2);
    CHECK(s.plus[5].a3 == 2);
    // A pause is _.
    CHECK(plus_tokens(one("えっ、そう")).find(" _ ") != std::string::npos);
}

TEST_CASE("japanese: morae with their kana and their spans in each inventory", "[speech][japanese]")
{
    const auto s = one("東京は晴れです。");
    CHECK(s.kana == "トーキョーワハレデス");
    std::vector<std::string> kana;
    for (const auto& m : s.morae) {
        kana.push_back(m.kana);
    }
    CHECK(joined(kana) == "ト ー キョ ー ワ ハ レ デ ス");
    CHECK(phones(s) == "t o o ky o o w a h a r e d e s U");
    // キョ: two phones; in Piper's IPA three (k ʲ o); one token and a vowel in piper-plus's.
    const jp::Mora& kyo = s.morae[2];
    CHECK(kyo.phones == jp::Span{3, 5});
    CHECK(joined(std::vector<std::string>(s.piper.begin() + static_cast<std::ptrdiff_t>(kyo.piper.begin),
                                          s.piper.begin() + static_cast<std::ptrdiff_t>(kyo.piper.end))) == "k ʲ o");
    CHECK(s.plus[kyo.plus.begin].token == "ky");
    CHECK(s.plus[kyo.plus.end - 1].token == "o");
    // Every phone in its mora, the morae in order, none overlapping.
    std::size_t next_phone = 0;
    for (std::size_t i = 0; i < s.morae.size(); ++i) {
        const auto& m = s.morae[i];
        CHECK(m.phones.begin == next_phone);
        CHECK(m.phones.end > m.phones.begin);
        for (std::size_t p = m.phones.begin; p < m.phones.end; ++p) {
            CHECK(s.phones[p].mora == i);
        }
        next_phone = m.phones.end;
        if (i > 0) {
            CHECK(m.piper.begin >= s.morae[i - 1].piper.end);
            CHECK(m.plus.begin >= s.morae[i - 1].plus.end);
        }
    }
    CHECK(next_phone == s.phones.size());
    // Words with their readings, found where they are written; accent phrases
    // and the nuclei (東京 is flat; キョ, ヨ and テ in 今日は良い天気です).
    REQUIRE(s.words.size() == 4);
    CHECK(s.words[0].text == "東京");
    CHECK(s.words[0].reading == "トーキョー");
    CHECK(s.words[0].bytes == jp::Span{0, 6});
    CHECK(s.words[2].text == "晴れ");
    CHECK(s.words[2].reading == "ハレ");
    CHECK(s.morae[5].word == 2);
    CHECK(s.morae[0].accent_phrase == 0);
    CHECK(s.morae[4].accent_phrase == 0);
    CHECK(s.morae[5].accent_phrase == 1);
    CHECK(std::none_of(s.morae.begin(), s.morae.begin() + 4, [](const jp::Mora& m) { return m.nucleus; }));
    const auto weather = one("今日は良い天気です。");
    for (std::size_t i = 0; i < weather.morae.size(); ++i) {
        CAPTURE(i);
        CHECK(weather.morae[i].nucleus == (i == 0 || i == 3 || i == 5));
    }
    CHECK(weather.morae[3].accent_phrase == 1);
    CHECK(weather.morae[5].accent_phrase == 2);
    // A word read from normalised text isn't found as written: no span.
    const auto digits = one("123円");
    CHECK(digits.words.front().bytes.empty());
    CHECK(digits.words.back().text == "円");
    CHECK(digits.words.back().bytes == jp::Span{3, 6});
}

#endif
