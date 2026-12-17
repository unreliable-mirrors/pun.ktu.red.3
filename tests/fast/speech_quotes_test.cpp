// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Quoted words are one note (issue #412, ADR 0433): text in quotation marks
// ("...", the curly ones, Japanese 「...」) is one syllable unit, whichever
// voice says it; the marks aren't spoken; a note on it says it all.

#include "support/signal_analysis.hpp"
#include "support/test_speech.hpp"

#include "syllables.hpp"

#include <pun/engine/speech_sound.hpp>
#include <pun/engine/voice_pool.hpp>
#include <pun/speech/render_set.hpp>
#include <pun/speech/speech.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace s = pun::speech;
using Strings = std::vector<std::string>;

namespace {

// Each quotation's inside, as text.
Strings quoted(const std::string& text)
{
    Strings out;
    for (const s::Quotation& q : s::quotations(text)) {
        CHECK(q.open < q.begin);
        CHECK(q.begin < q.end);
        out.push_back(text.substr(q.begin, q.end - q.begin));
    }
    return out;
}

s::Speech say(const std::string& text, const std::string& language = "en-us", const std::string& voice = "classic")
{
    s::Result r = s::speak({text, language, 175, voice});
    CAPTURE(text, language, voice, r.message);
    REQUIRE(r.ok());
    return std::move(r.speech);
}

Strings texts(const s::Speech& speech)
{
    Strings out;
    for (const auto& y : speech.syllables)
        out.push_back(y.text);
    return out;
}

void in_order(const s::Speech& speech)
{
    std::size_t at = 0;
    for (const auto& y : speech.syllables) {
        CAPTURE(y.text);
        CHECK(y.start >= at);
        CHECK(y.start <= y.vowel_start);
        CHECK(y.vowel_start < y.vowel_end);
        CHECK(y.vowel_end <= y.end);
        CHECK(y.word < speech.words.size());
        at = y.end;
    }
    CHECK(at <= speech.audio.size());
}

// The RMS of each 10 ms of `v`, at `rate`, `count` of them.
std::vector<double> envelope(std::span<const float> v, double rate, std::size_t count)
{
    const auto hop = static_cast<std::size_t>(rate * 0.01);
    std::vector<double> out;
    for (std::size_t i = 0; i < count && (i + 1) * hop <= v.size(); ++i)
        out.push_back(pun::test::rms(v.subspan(i * hop, hop)));
    return out;
}

double correlation(const std::vector<double>& a, const std::vector<double>& b)
{
    const std::size_t n = std::min(a.size(), b.size());
    double ma = 0.0;
    double mb = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        ma += a[i] / static_cast<double>(n);
        mb += b[i] / static_cast<double>(n);
    }
    double ab = 0.0;
    double aa = 0.0;
    double bb = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        ab += (a[i] - ma) * (b[i] - mb);
        aa += (a[i] - ma) * (a[i] - ma);
        bb += (b[i] - mb) * (b[i] - mb);
    }
    return aa > 0.0 && bb > 0.0 ? ab / std::sqrt(aa * bb) : 0.0;
}

} // namespace

TEST_CASE("speech quotes: quotations are cut from the text, English and Japanese", "[speech]")
{
    CHECK(quoted(R"(carry "me home" now)") == Strings{"me home"});
    CHECK(quoted("carry \xE2\x80\x9Cme home\xE2\x80\x9D now") == Strings{"me home"}); // “ ”
    CHECK(quoted(R"("one" two "three four")") == Strings{"one", "three four"});
    CHECK(quoted("\xE3\x80\x8C\xE3\x81\x9D\xE3\x82\x89\xE3\x80\x8D\xE3\x81\xAB") == Strings{"\xE3\x81\x9D\xE3\x82\x89"}); // 「そら」に
    CHECK(quoted("\xE3\x80\x8E\xE3\x81\x8B\xE3\x80\x8F") == Strings{"\xE3\x81\x8B"}); // 『か』
    // Unclosed: to the end.
    CHECK(quoted(R"(carry "me home now)") == Strings{"me home now"});
    CHECK(quoted("\xE3\x80\x8C\xE3\x81\x9D\xE3\x82\x89") == Strings{"\xE3\x81\x9D\xE3\x82\x89"});
    // Mixed: inside one quotation the other marks are text; any of " “ ”
    // closes " or “; 」 only closes 「.
    CHECK(quoted("\xE3\x80\x8C" R"(a "b" c)" "\xE3\x80\x8D d") == Strings{R"(a "b" c)"});
    CHECK(quoted("\"a\xE2\x80\x9D b") == Strings{"a"});
    CHECK(quoted("\"a \xE3\x80\x8C" "b\xE3\x80\x8D c\" d") == Strings{"a \xE3\x80\x8C" "b\xE3\x80\x8D c"});
    // A closing mark alone isn't a quotation; 」 never opens one.
    CHECK(quoted("a \xE3\x80\x8D b").empty());
    // Single quotes aren't marks: apostrophes.
    CHECK(quoted("don't 'go' home").empty());
    // Nothing inside: none.
    CHECK(quoted(R"(a "" b ")").empty());
    CHECK(quoted("").empty());
    CHECK(quoted("\xff\"a\"").empty()); // not UTF-8
}

TEST_CASE("speech quotes: joining a quotation's syllables keeps its start, its last vowel and the words as typed",
          "[speech]")
{
    const std::string text = R"(carry "me   home" now)";
    s::Speech speech;
    speech.audio.resize(1000);
    speech.words = {{"carry", 0, 5}, {"me", 7, 9}, {"home", 12, 16}, {"now", 18, 21}};
    const auto y = [](const char* t, std::size_t word, std::size_t start, bool stressed = false) {
        s::Syllable out;
        out.text = t;
        out.phonemes = t;
        out.word = word;
        out.start = start;
        out.vowel_start = start + 20;
        out.vowel_end = start + 60;
        out.end = start + 100;
        out.stressed = stressed;
        return out;
    };
    speech.syllables = {y("car", 0, 0, true), y("ry", 0, 100), y("me", 1, 200), y("home", 2, 300, true), y("now", 3, 400)};
    s::join_quotations(text, speech);
    REQUIRE(texts(speech) == Strings{"car", "ry", "me home", "now"});
    const s::Syllable& one = speech.syllables[2];
    CHECK(one.phonemes == "mehome");
    CHECK(one.word == 1);
    CHECK(one.start == 200);
    CHECK(one.end == 400);
    CHECK(one.vowel_start == 320); // home's: a held note holds the last vowel
    CHECK(one.vowel_end == 360);
    CHECK(one.stressed);
    // Nothing quoted: as it was.
    s::Speech plain = speech;
    s::join_quotations("carry me home now", plain);
    CHECK(texts(plain) == texts(speech));
}

TEST_CASE("speech quotes: CLASSIC English: a quotation is one syllable, its marks unspoken", "[speech]")
{
    const s::Speech plain = say("carry me to the silver water now");
    const s::Speech speech = say(R"(carry "me to the silver water" now)");
    in_order(speech);
    // The plain text's syllables, those of words 1 to 5 joined.
    std::string phonemes;
    std::size_t inside = 0;
    Strings expected;
    for (const auto& y : plain.syllables) {
        if (y.word >= 1 && y.word <= 5) {
            phonemes += y.phonemes;
            if (inside++ == 0)
                expected.push_back("me to the silver water");
        } else {
            expected.push_back(y.text);
        }
    }
    CHECK(inside >= 6); // me to the sil ver wa ter
    CHECK(texts(speech) == expected);
    REQUIRE(speech.syllables.size() == plain.syllables.size() - inside + 1);
    // The marks aren't spoken: the same sounds.
    const s::Syllable& one = speech.syllables[expected.size() - 2];
    CHECK(one.phonemes == phonemes);
    CHECK(speech.words.size() == plain.words.size());
    for (const auto& w : speech.words)
        CHECK(w.text.find('"') == std::string::npos);
    // Its vowel is water's last: held, the last vowel goes on.
    CHECK(one.vowel_start > one.start + (one.end - one.start) / 2);

    // Curly marks, and one left open: to the end.
    CHECK(texts(say("carry \xE2\x80\x9Cme home\xE2\x80\x9D now")) == Strings{"car", "ry", "me home", "now"});
    CHECK(texts(say(R"(carry "me home now)")) == Strings{"car", "ry", "me home now"});
    CHECK(texts(say(R"("me home" "now")")) == Strings{"me home", "now"});
    // Apostrophes and single quotes change nothing.
    CHECK(texts(say("don't 'go' home")) == texts(say("don't go home")));
}

TEST_CASE("speech quotes: CLASSIC Japanese: corner brackets are one syllable, the marks in no text", "[speech][japanese]")
{
    // そらに ほしが: そ ら に ほ し が
    const s::Speech plain = say("\xE3\x81\x9D\xE3\x82\x89\xE3\x81\xAB \xE3\x81\xBB\xE3\x81\x97\xE3\x81\x8C", "ja");
    REQUIRE(plain.syllables.size() == 6);
    const s::Speech speech =
        say("\xE3\x80\x8C\xE3\x81\x9D\xE3\x82\x89\xE3\x81\xAB\xE3\x80\x8D \xE3\x81\xBB\xE3\x81\x97\xE3\x81\x8C", "ja");
    in_order(speech);
    CHECK(texts(speech) == Strings{"\xE3\x81\x9D\xE3\x82\x89\xE3\x81\xAB", "\xE3\x81\xBB", "\xE3\x81\x97", "\xE3\x81\x8C"});
    for (const auto& w : speech.words)
        CHECK(w.text.find("\xE3\x80") == std::string::npos); // no 「 or 」
    // Unclosed, after a word: to the end.
    const s::Speech open = say("\xE3\x81\x9D\xE3\x82\x89\xE3\x81\xAB \xE3\x80\x8C\xE3\x81\xBB\xE3\x81\x97\xE3\x81\x8C", "ja");
    CHECK(texts(open) == Strings{"\xE3\x81\x9D", "\xE3\x82\x89", "\xE3\x81\xAB", "\xE3\x81\xBB\xE3\x81\x97\xE3\x81\x8C"});
}

namespace {

pun::engine::SamplerZone zone_of(std::shared_ptr<const pun::engine::SpeechAudio> speech)
{
    pun::engine::SamplerZone zone;
    zone.speech = pun::engine::SpeechSound::make(pun::test::speech_settings("x"), {{"x", std::move(speech)}});
    zone.amp = pun::engine::AmpEnvelopeSettings{0.0, 0.0, 1.0f, 0.0};
    zone.speech_controls.correct_ms = 0.0;
    return zone;
}

// One held note on `syllable`, `frames` at 48 kHz.
std::vector<float> sung(const pun::engine::SamplerZone& zone, std::uint32_t syllable, std::int64_t frames)
{
    using namespace pun::engine;
    VoicePool pool{4, 4, 1};
    pool.prepare(48000.0);
    pool.set_balance(zone);
    pool.set_envelope(zone);
    std::vector<float> left(64);
    std::vector<float> right(64);
    std::vector<float> out;
    REQUIRE(pool.note_on(0, zone, false, nullptr, nullptr, nullptr, 60, 1.0f, 0, SpeechNote{0, syllable}) ==
            KeySource::speech);
    for (std::int64_t at = 0; at < frames; at += 64) {
        std::fill(left.begin(), left.end(), 0.0f);
        pool.render(left.data(), right.data(), 64, at);
        out.insert(out.end(), left.begin(), left.end());
    }
    return out;
}

} // namespace

TEST_CASE("speech quotes: one note on a quotation sings all of it, as the speech says it", "[speech][tune]")
{
    const auto r = s::render({"classic", "en-us", 175, R"(carry "me to the silver water" now)"});
    REQUIRE(r.ok());
    const auto syllables = r.speech->syllables();
    REQUIRE(syllables.size() == 4);
    const pun::engine::SpeechSyllable& one = syllables[2];
    CHECK(one.text == "me to the silver water");
    const pun::engine::Sample& audio = r.speech->sample();
    const double rate = audio.sample_rate();
    const double seconds = static_cast<double>(one.end - one.start) / rate;
    CAPTURE(seconds);
    CHECK(seconds > 0.6); // seven syllables' worth

    // Held as long as the quotation lasts: the note goes through it, word by
    // word, at the speech's own speed, its loudness rising and falling as the
    // speech's does; a note on the plain text's "me" only holds its vowel.
    const auto frames = static_cast<std::int64_t>(seconds * 48000.0);
    const std::vector<float> note = sung(zone_of(r.speech), 2, frames);
    const auto count = static_cast<std::size_t>(seconds * 100.0) - 1;
    const auto said = envelope(std::span<const float>(audio.channel(0) + one.start, static_cast<std::size_t>(one.end - one.start)),
                               rate, count);
    const auto heard = envelope(note, 48000.0, count);
    REQUIRE(said.size() == count);
    REQUIRE(heard.size() == count);
    const double alike = correlation(said, heard);

    const auto p = s::render({"classic", "en-us", 175, "carry me to the silver water now"});
    REQUIRE(p.ok());
    const std::vector<float> me = sung(zone_of(p.speech), 2, frames);
    const double held = correlation(said, envelope(me, 48000.0, count));
    CAPTURE(alike, held);
    CHECK(alike > 0.7);
    CHECK(held < alike - 0.2);
    // It sounds to the end: the last word's vowel, not silence.
    CHECK(pun::test::rms(std::span<const float>(note).last(4800)) > 0.01);
}

TEST_CASE("speech quotes: NEURAL voices join a quotation too", "[speech][neural]")
{
    namespace fs = std::filesystem;
    std::string model;
#if defined(PUN_TEST_NEURAL_RUNTIME)
#ifdef _MSC_VER
    char* value = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&value, &length, "PUN_TEST_VOICE") == 0 && value != nullptr) {
        model = value;
        std::free(value);
    }
#else
    if (const char* value = std::getenv("PUN_TEST_VOICE"))
        model = value;
#endif
#endif
    if (model.empty())
        SKIP("set PUN_TEST_VOICE to a Piper voice's .onnx to run this");
#if defined(PUN_TEST_NEURAL_RUNTIME)
    REQUIRE(s::load_neural_runtime(PUN_TEST_NEURAL_RUNTIME));
#endif
    const fs::path path(model);
    const auto folder = path.parent_path().u8string();
    s::set_neural_voice_folder(std::string(folder.begin(), folder.end()));
    const auto stem = path.stem().u8string();
    const std::string voice = "neural/" + std::string(stem.begin(), stem.end());
    const s::Speech speech = say(R"(carry "me home" now)", "en-us", voice);
    in_order(speech);
    CHECK(texts(speech) == Strings{"car", "ry", "me home", "now"});
}
