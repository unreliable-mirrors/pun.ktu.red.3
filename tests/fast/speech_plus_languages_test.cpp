// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// piper-plus's voices in English, Mandarin, Spanish, French and Portuguese
// (issue #398, ADR 0418): its front ends' tokens against piper-plus's own
// golden fixtures (tests/data/piper-plus, from the commit the front ends are
// from), their ids in its training data's layout, the voices listed once per
// language and greyed without their data. With PUN_TEST_VOICE_PLUS (a
// piper-plus voice speaking the six languages, tsukuyomi.onnx; skipped
// without it): real speech in each language, of a plausible length and level.

#include "support/signal_analysis.hpp"
#include "support/temp_path.hpp"

#include "neural.hpp"
#include "plus_languages.hpp"
#include "syllables.hpp"

#include <pun/speech/speech.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
namespace neural = pun::speech::neural;
namespace plus = pun::speech::plus;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("speech-plus");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

std::string read_file(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

void write(const fs::path& file, const std::string& text)
{
    std::ofstream out(file, std::ios::binary);
    out << text;
}

std::string utf8(const fs::path& p)
{
    const auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

const fs::path fixtures = fs::path(PUN_TEST_DATA_DIR) / "piper-plus";

neural::Json fixture(const char* name)
{
    auto json = neural::parse_json(read_file(fixtures / name));
    REQUIRE(json);
    return std::move(*json);
}

std::string text_at(const neural::Json& object, std::string_view key)
{
    const neural::Json* v = object.find(key);
    return v != nullptr && v->type == neural::Json::Type::string ? v->string : std::string();
}

// pua.json: a token of several characters to its private-use code point.
std::map<std::string, char32_t> pua_table()
{
    std::map<std::string, char32_t> table;
    const auto doc = fixture("pua.json");
    for (const auto& e : doc.find("entries")->items)
        table[text_at(e, "token")] = static_cast<char32_t>(std::stoul(text_at(e, "codepoint"), nullptr, 16));
    return table;
}

// A fixture's token as code points: its private-use one, else its own.
std::vector<char32_t> code_points(const std::string& token, const std::map<std::string, char32_t>& pua)
{
    if (const auto it = pua.find(token); it != pua.end())
        return {it->second};
    std::vector<char32_t> out;
    for (const auto& c : pun::speech::decode_utf8(token).value_or(std::vector<pun::speech::CodePoint>()))
        out.push_back(c.value);
    return out;
}

// The golden's "h ə l ˈ o ʊ" form: tokens joined by one space, a word's space
// as three (piper-plus's test_c_api_g2p_golden.cpp splits it the same way).
std::vector<std::string> split_phonemes(const std::string& s)
{
    std::vector<std::string> tokens;
    int empty = 0;
    std::size_t start = 0;
    while (!s.empty()) {
        const std::size_t end = s.find(' ', start);
        const std::string part = s.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!part.empty()) {
            empty = 0;
            tokens.push_back(part);
        } else if (++empty == 2) {
            empty = 0;
            tokens.emplace_back(" ");
        }
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    return tokens;
}

std::string show(const std::vector<char32_t>& points)
{
    std::string out;
    for (const char32_t c : points) {
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else {
            char buffer[16];
            std::snprintf(buffer, sizeof buffer, "U+%04X", static_cast<unsigned>(c));
            out += buffer;
        }
        out += ' ';
    }
    return out;
}

// The data the build fetched for the tests, as a voices folder has it:
// piper-plus-en and piper-plus-zh. Empty without it.
fs::path data_dir()
{
#ifdef PUN_TEST_PIPER_PLUS_DATA
    return fs::path(PUN_TEST_PIPER_PLUS_DATA);
#else
    return {};
#endif
}

void install_data(const fs::path& voices, std::string_view code)
{
    const plus::LanguageInfo* info = plus::find(code);
    REQUIRE(info != nullptr);
    const fs::path folder = voices / std::string(info->folder);
    fs::create_directories(folder);
    for (std::string_view name : info->files)
        fs::copy_file(data_dir() / std::string(name), folder / std::string(name), fs::copy_options::overwrite_existing);
}

plus::ReadResult read(std::string_view code, const std::string& text)
{
    const plus::LanguageInfo* info = plus::find(code);
    REQUIRE(info != nullptr);
    return plus::read_with_data(*info, text, data_dir());
}

bool needs_data(std::string_view code)
{
    return code == "en" || code == "zh";
}

} // namespace

TEST_CASE("speech plus: the languages, their data and their names", "[speech][neural][plus]")
{
    const auto list = plus::languages();
    REQUIRE(list.size() == 6);
    CHECK(list[0].code == "ja");
    for (const auto& l : list) {
        CAPTURE(l.code);
        CHECK(plus::find(l.code) == &l);
        CHECK(l.folder.empty() == l.files.empty());
        CHECK(l.folder.empty() == !needs_data(l.code));
        // Its language is one of the program's, but Mandarin's (eSpeak NG's
        // isn't here).
        const auto langs = pun::speech::languages();
        const bool known = std::ranges::any_of(langs, [&](const pun::speech::Language& x) { return x.id == l.language; });
        CHECK(known == (l.code != "zh"));
    }
    CHECK(plus::find("ko") == nullptr);
    CHECK(plus::needs_data(*plus::find("en")) == "NEEDS ENGLISH DATA");
    CHECK(plus::needs_data(*plus::find("zh")) == "NEEDS CHINESE DATA");

    const TempDir tmp;
    CHECK_FALSE(plus::data_installed(*plus::find("en"), tmp.dir));
    CHECK_FALSE(plus::data_installed(*plus::find("zh"), tmp.dir));
    CHECK(plus::data_installed(*plus::find("es"), tmp.dir)); // rules alone
    CHECK(plus::data_installed(*plus::find("fr"), {}));
    // Without its data English fails, Spanish reads.
    CHECK_FALSE(plus::read(*plus::find("en"), "hello", tmp.dir));
    CHECK(plus::read(*plus::find("es"), "hola", tmp.dir));
    CHECK_FALSE(plus::read(*plus::find("es"), "\xff", tmp.dir));
    // Half the Mandarin data is none.
    fs::create_directories(tmp.dir / "piper-plus-zh");
    write(tmp.dir / "piper-plus-zh" / "pinyin_single.json", "{}");
    CHECK_FALSE(plus::data_installed(*plus::find("zh"), tmp.dir));
    // Data that doesn't load fails cleanly.
    fs::create_directories(tmp.dir / "piper-plus-en");
    write(tmp.dir / "piper-plus-en" / "cmudict_data.json", "not json");
    CHECK(plus::data_installed(*plus::find("en"), tmp.dir));
    const auto broken = plus::read(*plus::find("en"), "hello", tmp.dir);
    CHECK_FALSE(broken);
    CHECK(broken.message.find("doesn't load") != std::string::npos);
}

TEST_CASE("speech plus: each language's tokens match piper-plus's golden fixtures", "[speech][neural][plus]")
{
    const auto pua = pua_table();
    // The cases piper-plus's own C++ runtime is known to differ on.
    std::set<std::pair<std::string, std::string>> known;
    const auto divergences = fixture("known_divergences.json");
    for (const auto& e : divergences.find("divergences")->items)
        for (const auto& r : e.find("runtimes")->items)
            if (r.string == "cpp")
                known.insert({text_at(e, "language"), text_at(e, "input")});

    std::map<std::string, int> compared;
    std::vector<std::string> failures;
    const auto golden = fixture("phoneme_test_cases_golden.json");
    for (const auto& c : golden.find("test_cases")->items) {
        const std::string lang = text_at(c, "language");
        const std::string input = text_at(c, "input");
        if (plus::find(lang) == nullptr || lang == "ja")
            continue;
        if (needs_data(lang) && data_dir().empty())
            continue;
        // A Latin or digit run in Mandarin text: piper-plus reads it in
        // English (its multilingual detector); a voice here speaks one.
        if (lang == "zh" && std::ranges::any_of(input, [](char ch) {
                return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
            }))
            continue;
        if (known.contains({lang, input}))
            continue;
        std::vector<char32_t> expected;
        for (const auto& t : split_phonemes(text_at(c, "expected_phonemes"))) {
            const auto points = code_points(t, pua);
            expected.insert(expected.end(), points.begin(), points.end());
        }
        const auto r = read(lang, input);
        ++compared[lang];
        if (!r || r.tokens.phonemes != expected)
            failures.push_back("[" + lang + "] '" + input + "'\n  expected: " + show(expected) +
                               "\n  actual:   " + (r ? show(r.tokens.phonemes) : r.message));
    }
    // The per-language matrices (Spanish, French, Portuguese).
    for (const char* name : {"es_golden.json", "fr_golden.json", "pt_golden.json"}) {
        const auto doc = fixture(name);
        const std::string lang = text_at(doc, "language");
        for (const auto& c : doc.find("cases")->items) {
            std::vector<char32_t> expected;
            for (const auto& t : c.find("expected_phonemes")->items) {
                const auto points = code_points(t.string, pua);
                expected.insert(expected.end(), points.begin(), points.end());
            }
            const auto r = read(lang, text_at(c, "text"));
            ++compared[lang + " matrix"];
            if (!r || r.tokens.phonemes != expected)
                failures.push_back("[" + lang + " matrix] '" + text_at(c, "text") + "'\n  expected: " + show(expected) +
                                   "\n  actual:   " + (r ? show(r.tokens.phonemes) : r.message));
        }
    }
    for (const auto& [lang, n] : compared)
        std::printf("%s: %d cases compared\n", lang.c_str(), n);
    std::string all;
    for (const auto& f : failures)
        all += f + "\n";
    INFO(failures.size() << " differ:\n" << all);
    CHECK(failures.empty());
    CHECK(compared["es"] > 10);
    CHECK(compared["fr"] > 10);
    CHECK(compared["pt"] > 10);
    if (!data_dir().empty()) {
        CHECK(compared["en"] > 10);
        CHECK(compared["zh"] > 10);
    }
}

TEST_CASE("speech plus: the ids, as piper-plus's training data lays them out (golden)", "[speech][neural][plus]")
{
    const auto pua = pua_table();
    std::string error;
    const auto config = neural::read_config(read_file(fixtures / "multilingual-test-medium.onnx.json"), &error);
    INFO(error);
    REQUIRE(config);
    REQUIRE(config->phonemes == neural::Phonemes::plus);
    const auto layout = fixture("encode_training_layout.json");
    int compared = 0;
    for (const auto& c : layout.find("cases")->items) {
        const std::string lang = text_at(c, "language");
        CAPTURE(text_at(c, "name"));
        if (lang == "ja")
            continue; // japanese_ids (speech_neural_test)
        plus::Tokens tokens;
        for (const auto& t : c.find("tokens")->items)
            for (const char32_t p : code_points(t.string, pua)) {
                tokens.phonemes.push_back(p);
                tokens.prosody.insert(tokens.prosody.end(), {1, 2, 3});
            }
        const auto ids = neural::plus_ids(*config, tokens);
        std::vector<std::int64_t> expected;
        for (const auto& id : c.find("expected_ids")->items)
            expected.push_back(static_cast<std::int64_t>(id.number));
        CHECK(ids.ids == expected);
        // Each token's ids carry its features; ^, the pads and $ none.
        REQUIRE(ids.prosody.size() == 3 * ids.ids.size());
        REQUIRE(ids.tokens.size() == tokens.phonemes.size());
        for (const auto& [begin, end] : ids.tokens)
            if (end > begin) {
                CHECK(ids.prosody[3 * begin] == 1);
                CHECK(ids.prosody[3 * begin + 2] == 3);
                CHECK(ids.prosody[3 * (end - 1)] == (end - begin == 1 ? 1 : 0)); // the pad after it
            }
        CHECK(ids.prosody.front() == 0);
        CHECK(ids.prosody.back() == 0);
        ++compared;

        // Its text read here gives its tokens.
        const std::string text = text_at(c, "text");
        if (!text.empty() && (!needs_data(lang) || !data_dir().empty())) {
            const auto r = read(lang, text);
            REQUIRE(r);
            CHECK(show(r.tokens.phonemes) == show(tokens.phonemes));
        }
    }
    CHECK(compared >= 7);
}

TEST_CASE("speech plus: a Mandarin text's characters, each a syllable's tokens", "[speech][neural][plus]")
{
    if (data_dir().empty())
        SKIP("this build has no test data");
    const std::string text = "你好，世界。ok";
    const auto r = read("zh", text);
    REQUIRE(r);
    const auto points = pun::speech::decode_utf8(text);
    REQUIRE(points);
    REQUIRE(r.tokens.chars.size() == points->size());
    const auto& c = r.tokens.chars;
    CHECK(c[0].chinese);
    CHECK(c[0].initial); // n
    CHECK(c[0].pinyin == "ni2"); // before 好, tone 3 becomes 2
    CHECK(c[1].pinyin == "hao3");
    CHECK(c[0].end == c[1].begin);
    CHECK(c[1].end - c[1].begin == 3); // x aʊ tone3
    CHECK_FALSE(c[2].chinese); // ，
    CHECK(c[2].end - c[2].begin == 1);
    CHECK(c[3].chinese);
    CHECK(text.substr(c[3].byte, c[3].byte_end - c[3].byte) == "世");
    CHECK_FALSE(c[6].chinese); // o
    CHECK(c.back().end == r.tokens.phonemes.size());
    // Prosody: the tone on its marker, the syllable's place in the word.
    REQUIRE(r.tokens.prosody.size() == 3 * r.tokens.phonemes.size());
    CHECK(r.tokens.prosody[3 * 2] == 2); // ni's tone marker: tone 2
}

namespace {

const std::string six_languages = R"({
  "dataset": "piper",
  "audio": {"sample_rate": 22050, "quality": "experimental"},
  "phoneme_type": "multilingual",
  "phoneme_id_map": {"_": [0], "^": [1], "$": [2], "a": [10]},
  "num_speakers": 1,
  "num_languages": 6,
  "language_id_map": {"ja": 0, "en": 1, "zh": 2, "es": 3, "fr": 4, "pt": 5}
})";

bool runtime()
{
#ifdef PUN_TEST_NEURAL_RUNTIME
    std::string error;
    const bool ok = pun::speech::load_neural_runtime(PUN_TEST_NEURAL_RUNTIME, &error);
    INFO(error);
    REQUIRE(ok);
    return true;
#else
    return false;
#endif
}

fs::path path_from_environment(const char* name)
{
#ifdef _MSC_VER
    char* value = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&value, &length, name) != 0 || value == nullptr)
        return {};
    const std::string text(value);
    std::free(value);
    return fs::path(text);
#else
    const char* value = std::getenv(name);
    return value != nullptr ? fs::path(value) : fs::path();
#endif
}

} // namespace

TEST_CASE("speech plus: a voice of six languages is listed once in each, or in its pack's", "[speech][neural][plus]")
{
    const TempDir tmp;
    write(tmp.dir / "tsukuyomi.onnx", "model");
    write(tmp.dir / "tsukuyomi.onnx.json", six_languages);
    auto found = neural::find_voices(tmp.dir);
    REQUIRE(found.size() == 6);
    // By name: Japanese's first, as before (#396).
    CHECK(found[0].voice.id == "neural/tsukuyomi");
    CHECK(found[0].voice.name == "Tsukuyomi");
    CHECK(found[0].voice.language == "ja");
    CHECK(found[0].config.language_id == 0);
    const std::vector<std::pair<std::string, std::string>> expected = {
        {"neural/tsukuyomi-en", "Tsukuyomi (EN)"}, {"neural/tsukuyomi-es", "Tsukuyomi (ES)"},
        {"neural/tsukuyomi-fr", "Tsukuyomi (FR)"}, {"neural/tsukuyomi-pt", "Tsukuyomi (PT)"},
        {"neural/tsukuyomi-zh", "Tsukuyomi (ZH)"}};
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& v = found[i + 1];
        CAPTURE(v.voice.id);
        CHECK(v.voice.id == expected[i].first);
        CHECK(v.voice.name == expected[i].second);
        const plus::LanguageInfo* info = plus::find(v.plus_language);
        REQUIRE(info != nullptr);
        CHECK(v.voice.id.ends_with("-" + std::string(info->code)));
        CHECK(v.config.language_id == (std::array<std::int64_t, 6>{0, 1, 2, 3, 4, 5}[static_cast<std::size_t>(info - plus::languages().data())]));
    }
    CHECK(found[1].voice.language == "en-us");
    CHECK(found[2].voice.language == "es-419");
    CHECK(found[4].voice.language == "pt-br");
    CHECK(found[5].voice.language == "zh");

    // Its pack named the language its copy speaks.
    write(tmp.dir / "tsukuyomi.onnx.language", "fr\n");
    found = neural::find_voices(tmp.dir);
    REQUIRE(found.size() == 1);
    CHECK(found[0].voice.id == "neural/tsukuyomi-fr");
    CHECK(found[0].config.language_id == 4);
    write(tmp.dir / "tsukuyomi.onnx.language", "ja\n");
    found = neural::find_voices(tmp.dir);
    REQUIRE(found.size() == 1);
    CHECK(found[0].voice.id == "neural/tsukuyomi");

    // Greyed without its data (with the runtime: the list needs it).
    if (!runtime())
        return;
    fs::remove(tmp.dir / "tsukuyomi.onnx.language");
    pun::speech::set_neural_voice_folder(utf8(tmp.dir));
    const auto unavailable = [](const std::string& id) {
        for (const auto& v : pun::speech::neural_voices())
            if (v.id == id)
                return v.unavailable;
        return std::string("(not listed)");
    };
    CHECK(unavailable("neural/tsukuyomi-en") == "NEEDS ENGLISH DATA");
    CHECK(unavailable("neural/tsukuyomi-zh") == "NEEDS CHINESE DATA");
    CHECK(unavailable("neural/tsukuyomi-es").empty());
    CHECK(unavailable("neural/tsukuyomi-fr").empty());
    CHECK(unavailable("neural/tsukuyomi-pt").empty());
    // Saying one without its data says so.
    const auto r = pun::speech::speak({"hello", "en-us", 175, "neural/tsukuyomi-en"});
    CHECK(r.error == pun::speech::Error::unknown_voice);
    CHECK(r.message.find("ENGLISH data") != std::string::npos);
    if (!data_dir().empty()) {
        install_data(tmp.dir, "en");
        install_data(tmp.dir, "zh");
        CHECK(unavailable("neural/tsukuyomi-en").empty());
        CHECK(unavailable("neural/tsukuyomi-zh").empty());
        // Its model is no model: a clean failure.
        CHECK(pun::speech::speak({"hello", "en-us", 175, "neural/tsukuyomi-en"}).error == pun::speech::Error::engine_failed);
        CHECK(pun::speech::speak({"你好", "zh", 175, "neural/tsukuyomi-zh"}).error == pun::speech::Error::engine_failed);
        // Nothing to say is no error.
        const auto nothing = pun::speech::speak({"。", "zh", 175, "neural/tsukuyomi-zh"});
        CHECK(nothing.ok());
        CHECK(nothing.speech.audio.empty());
    }
    pun::speech::set_neural_voice_folder("");
}

// With the voice (skipped without it): PUN_TEST_VOICE_PLUS, a piper-plus voice
// of the six languages (tsukuyomi.onnx, piper-plus's releases/zs-v1).
TEST_CASE("speech plus: a real piper-plus voice speaks English, Mandarin, Spanish, French and Portuguese",
          "[speech][neural][plus]")
{
    const fs::path model = path_from_environment("PUN_TEST_VOICE_PLUS");
    if (model.empty() || !runtime() || data_dir().empty())
        SKIP("set PUN_TEST_VOICE_PLUS to a piper-plus voice's .onnx (speaking EN, ZH, ES, FR, PT) to run this");
    REQUIRE(fs::exists(model));
    // A voices folder of its own: the voice, and the data.
    const TempDir tmp;
    fs::copy_file(model, tmp.dir / "voice.onnx");
    fs::path config = model;
    config += ".json";
    fs::copy_file(config, tmp.dir / "voice.onnx.json");
    install_data(tmp.dir, "en");
    install_data(tmp.dir, "zh");
    pun::speech::set_neural_voice_folder(utf8(tmp.dir));

    struct Case {
        const char* code;
        const char* language;
        std::string text;
        std::size_t syllables_at_least;
    };
    const std::vector<Case> cases = {
        {"en", "en-us", "The weather is lovely today. Shall we go for a walk?", 12},
        {"zh", "zh", "今天天气很好。我们去散步吧？", 12},
        {"es", "es-419", "Hoy hace muy buen tiempo. ¿Vamos a dar un paseo?", 12},
        {"fr", "fr", "Il fait très beau aujourd'hui. On va se promener ?", 10},
        {"pt", "pt-br", "O tempo está muito bom hoje. Vamos dar um passeio?", 12},
    };
    for (const auto& c : cases) {
        CAPTURE(c.code);
        const std::string id = std::string("neural/voice-") + c.code;
        for (const int speed : {120, 175, 300}) {
            CAPTURE(speed);
            std::vector<pun::speech::Syllable> aligned;
            const auto r = pun::speech::speak_neural({c.text, c.language, speed, id}, &aligned);
            INFO(r.message);
            REQUIRE(r.ok());
            const pun::speech::Speech& s = r.speech;
            const double seconds = static_cast<double>(s.audio.size()) / s.sample_rate;
            const double level = pun::test::rms(s.audio);
            std::printf("%s at %d wpm: %.2f s of speech, RMS %.3f, peak %.3f, %zu syllables, %zu words\n", id.c_str(),
                        speed, seconds, level, pun::test::peak(s.audio), s.syllables.size(), s.words.size());
            CHECK(s.sample_rate == 22050.0);
            // About 3-4 s at the usual speed, slower when slower.
            CHECK(seconds > 1.2 * 175.0 / speed);
            CHECK(seconds < 9.0 * 175.0 / speed);
            CHECK(level > 0.03);
            CHECK(pun::test::peak(s.audio) <= 0.951);
            CHECK(s.syllables.size() >= c.syllables_at_least);
            std::size_t before = 0;
            std::size_t loud = 0;
            for (const auto& y : s.syllables) {
                CAPTURE(y.text, y.phonemes);
                CHECK(y.start >= before);
                CHECK(y.start <= y.vowel_start);
                CHECK(y.vowel_start < y.vowel_end);
                CHECK(y.vowel_end <= y.end);
                CHECK(y.end <= s.audio.size());
                REQUIRE(y.word < s.words.size());
                before = y.end;
                const auto vowel = std::span(s.audio).subspan(y.vowel_start, y.vowel_end - y.vowel_start);
                loud += pun::test::rms(vowel) > level * 0.3 ? 1 : 0;
            }
            std::printf("  %zu of %zu vowels sounding\n", loud, s.syllables.size());
            CHECK(loud >= s.syllables.size() * 6 / 10);
            // The marks span the speech.
            CHECK(static_cast<double>(s.syllables.front().start) / s.sample_rate < 0.6);
            CHECK(static_cast<double>(s.syllables.back().end) > static_cast<double>(s.audio.size()) * 0.75);
            REQUIRE(aligned.size() == s.syllables.size());
            double off = 0.0;
            for (std::size_t i = 0; i < aligned.size(); ++i)
                off += std::abs(static_cast<double>(aligned[i].start) - static_cast<double>(s.syllables[i].start));
            std::printf("  marks: vs the other way, mean %.1f ms apart\n",
                        off / static_cast<double>(aligned.size()) / s.sample_rate * 1000.0);
        }
    }
    pun::speech::set_neural_voice_folder("");
}
