// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// eSpeak NG dictionaries from VOICES packs (issue #427, ADR 0453): the data
// folders espeak-<code> that make_speech_data --folders writes (the build's,
// PUN_TEST_ESPEAK_PACKS, one per language of speech_pack_dictionaries),
// copied into a scratch voices folder: the language is listed and CLASSIC
// speaks it with marks while the folder is there; a folder with another
// stamp, or of a built-in language, is ignored; a removed folder's language
// goes at the next listing; the built-in languages are as they were.
//
// With PUN_TEST_PACK_VOICE (a Piper voice's .onnx speaking one of those
// languages, e.g. hy_AM-gor-medium.onnx; skipped without it): the NEURAL
// voice is greyed NEEDS <LANGUAGE> DATA without its folder and speaks with it.

#include "support/temp_path.hpp"

#include "neural.hpp"

#include <pun/speech/speech.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;
namespace speech = pun::speech;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("speech-packs");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        speech::set_neural_voice_folder(""); // the languages go with it
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

std::string utf8(const fs::path& path)
{
    const auto s = path.u8string();
    return {s.begin(), s.end()};
}

const fs::path packs = PUN_TEST_ESPEAK_PACKS;

std::vector<std::string> pack_codes()
{
    std::vector<std::string> codes;
    std::stringstream list(PUN_TEST_ESPEAK_PACK_CODES);
    for (std::string code; std::getline(list, code, ',');)
        codes.push_back(code);
    return codes;
}

// A pack's folder as installing it leaves it: beside the packs' own folders.
void install(const std::string& code, const fs::path& voices)
{
    const std::string name = "espeak-" + code;
    fs::copy(packs / name, voices / name, fs::copy_options::recursive);
}

bool listed(std::string_view id)
{
    const auto all = speech::languages();
    return std::ranges::any_of(all, [&](const speech::Language& l) { return l.id == id; });
}

// A sentence in each language VOICES packs bring.
struct Sample {
    std::string_view code;
    std::string_view text;
};
constexpr Sample samples[] = {
    {"hy", "Բարև ձեզ, ես սիրում եմ երգել"},
    {"bn", "আমি গান গাইতে ভালোবাসি"},
    {"cmn", "我喜欢唱歌"},
    {"fa", "من آواز خواندن را دوست دارم"},
    {"ka", "გამარჯობა, მე მიყვარს სიმღერა"},
    {"gu", "મને ગાવાનું ગમે છે"},
    {"kn", "ನನಗೆ ಹಾಡುವುದು ಇಷ್ಟ"},
    {"kk", "Сәлеметсіз бе, мен ән айтқанды жақсы көремін"},
    {"ku", "Silav, ez ji stranan hez dikim"},
    {"lb", "Moien, ech sangen gären"},
    {"ml", "എനിക്ക് പാടാൻ ഇഷ്ടമാണ്"},
    {"mr", "मला गाणे गायला आवडते"},
    {"ne", "मलाई गीत गाउन मन पर्छ"},
    {"si", "මට ගී ගායනා කිරීමට කැමතියි"},
    {"ta", "எனக்கு பாடுவது பிடிக்கும்"},
    {"te", "నాకు పాడటం ఇష్టం"},
    {"ur", "مجھے گانا پسند ہے"},
    {"uz", "Salom, men qo'shiq aytishni yaxshi ko'raman"},
};

[[maybe_unused]] fs::path path_from_environment(const char* name)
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

std::string sample(std::string_view code)
{
    const auto s = std::ranges::find(samples, code, &Sample::code);
    REQUIRE(s != std::end(samples));
    return std::string(s->text);
}

} // namespace

TEST_CASE("speech packs: a pack's Armenian is listed, marked, and CLASSIC speaks it with marks", "[speech][packs]")
{
    const TempDir tmp;
    speech::set_neural_voice_folder(utf8(tmp.dir));
    CHECK_FALSE(listed("hy"));
    const std::string text = sample("hy");
    CHECK(speech::speak({text, "hy", 175, "classic"}).error == speech::Error::unknown_language);

    install("hy", tmp.dir);
    speech::set_neural_voice_folder(utf8(tmp.dir)); // as the app lists the voices folder
    const auto all = speech::languages();
    const auto hy = std::ranges::find(all, std::string("hy"), &speech::Language::id);
    REQUIRE(hy != all.end());
    CHECK(hy->from_pack);
    CHECK(hy->name.find("Armenian") != std::string::npos);
    CHECK(std::ranges::is_sorted(all, {}, &speech::Language::name));

    for (const char* voice : {"classic", "classic/amber"}) {
        INFO(voice);
        const auto r = speech::speak({text, "hy", 175, voice});
        INFO(r.message);
        REQUIRE(r.ok());
        CHECK(r.speech.audio.size() > 22050 / 2);
        REQUIRE(r.speech.words.size() == 6);
        CHECK(r.speech.words[0].text == "Բարև");
        CHECK(r.speech.words[5].text == "երգել");
        CHECK(r.speech.syllables.size() >= 8);
        for (const auto& y : r.speech.syllables)
            CHECK((y.start <= y.vowel_start && y.vowel_start < y.vowel_end && y.vowel_end <= y.end));
    }
    // The same request, the same result (ADR 0374), from the pack as built in.
    CHECK(speech::speak({text, "hy", 175, "classic"}).speech.audio == speech::speak({text, "hy", 175, "classic"}).speech.audio);
}

TEST_CASE("speech packs: CLASSIC speaks each language the packs bring", "[speech][packs]")
{
    const TempDir tmp;
    const auto codes = pack_codes();
    REQUIRE(codes.size() == 18);
    for (const std::string& code : codes)
        install(code, tmp.dir);
    speech::set_neural_voice_folder(utf8(tmp.dir));
    for (const std::string& code : codes) {
        INFO(code);
        CHECK(listed(code));
        CHECK(speech::language_id(code) == code);
        const auto r = speech::speak({sample(code), code, 175, "classic"});
        INFO(r.message);
        REQUIRE(r.ok());
        CHECK(r.speech.audio.size() > 22050 / 4);
        CHECK(r.speech.words.size() >= 1);
        CHECK(r.speech.syllables.size() >= 3);
    }
    // A pack's language answers to its own id only: piper-plus's "zh" stays
    // its own (Mandarin's voice file also says zh).
    CHECK(speech::language_id("zh").empty());
}

TEST_CASE("speech packs: a folder made for other phoneme tables is ignored", "[speech][packs]")
{
    const TempDir tmp;
    install("hy", tmp.dir);
    {
        std::ofstream stamp(tmp.dir / "espeak-hy" / "stamp", std::ios::binary | std::ios::trunc);
        stamp << "pun.ktu.red.3 espeak-ng phonemes 0000000000000000\n";
    }
    speech::set_neural_voice_folder(utf8(tmp.dir));
    CHECK_FALSE(listed("hy"));
    CHECK(speech::speak({sample("hy"), "hy", 175, "classic"}).error == speech::Error::unknown_language);
    CHECK_FALSE(speech::has_language("hy"));
    CHECK(speech::needs_language_data("hy") == "NEEDS ARMENIAN DATA");
    CHECK(speech::needs_language_data("xx") == "NEEDS XX DATA");

    // Without a stamp, the same; with it again, it is there.
    fs::remove(tmp.dir / "espeak-hy" / "stamp");
    speech::set_neural_voice_folder(utf8(tmp.dir));
    CHECK_FALSE(listed("hy"));
    fs::copy_file(packs / "espeak-hy" / "stamp", tmp.dir / "espeak-hy" / "stamp");
    speech::set_neural_voice_folder(utf8(tmp.dir));
    CHECK(listed("hy"));
}

TEST_CASE("speech packs: a removed pack's language goes at the next listing", "[speech][packs]")
{
    const TempDir tmp;
    install("hy", tmp.dir);
    install("ka", tmp.dir);
    speech::set_neural_voice_folder(utf8(tmp.dir));
    REQUIRE(listed("hy"));
    REQUIRE(listed("ka"));
    // The files are in memory: the folder goes at once (Windows refuses a
    // folder whose files are open), as REMOVE takes it (ADR 0451).
    fs::remove_all(tmp.dir / "espeak-hy");
    CHECK(listed("hy")); // until the folder is listed again
    (void)speech::neural_voices();
    CHECK_FALSE(listed("hy"));
    CHECK(listed("ka"));
    const auto r = speech::speak({sample("hy"), "hy", 175, "classic"});
    CHECK(r.error == speech::Error::unknown_language);
    CHECK(speech::speak({sample("ka"), "ka", 175, "classic"}).ok());
    // Another voices folder: none of this one's.
    speech::set_neural_voice_folder("");
    CHECK_FALSE(listed("ka"));
}

TEST_CASE("speech packs: the built-in languages are as they were", "[speech][packs]")
{
    const TempDir tmp;
    speech::set_neural_voice_folder("");
    const auto before = speech::languages();
    const std::string english = "the silver mirrors sing";
    const auto said = speech::speak({english, "en-us", 175, "classic"});
    REQUIRE(said.ok());

    for (const std::string& code : pack_codes())
        install(code, tmp.dir);
    // A folder for a built-in language is never used: the built-in one stays.
    fs::copy(packs / "espeak-hy", tmp.dir / "espeak-en", fs::copy_options::recursive);
    for (const char* file : {"hy_dict", "hy_lang"})
        fs::rename(tmp.dir / "espeak-en" / file, tmp.dir / "espeak-en" / (std::string("en") + (file + 2)));
    speech::set_neural_voice_folder(utf8(tmp.dir));

    auto after = speech::languages();
    CHECK(after.size() == before.size() + 18);
    std::erase_if(after, [](const speech::Language& l) { return l.from_pack; });
    REQUIRE(after.size() == before.size());
    for (std::size_t i = 0; i < before.size(); ++i) {
        CHECK(after[i].id == before[i].id);
        CHECK(after[i].name == before[i].name);
        CHECK_FALSE(after[i].from_pack);
    }
    const auto again = speech::speak({english, "en-us", 175, "classic"});
    REQUIRE(again.ok());
    CHECK(again.speech.audio == said.speech.audio);
    CHECK(speech::language_id("en") == "en-gb");
}

TEST_CASE("speech packs: a NEURAL voice speaks its language with its pack's folder (PUN_TEST_PACK_VOICE)",
          "[speech][packs][neural]")
{
#ifndef PUN_TEST_NEURAL_RUNTIME
    SKIP("this build has no NEURAL voices");
#else
    const fs::path model = path_from_environment("PUN_TEST_PACK_VOICE");
    if (model.empty())
        SKIP("set PUN_TEST_PACK_VOICE to a Piper voice's .onnx (hy_AM-gor-medium.onnx) to run this");
    std::string error;
    REQUIRE(speech::load_neural_runtime(PUN_TEST_NEURAL_RUNTIME, &error));
    const TempDir tmp;
    fs::create_directories(tmp.dir / "voices-pack");
    fs::copy_file(model, tmp.dir / "voices-pack" / model.filename());
    fs::path config = model;
    config += ".json";
    fs::copy_file(config, tmp.dir / "voices-pack" / config.filename());

    speech::set_neural_voice_folder(utf8(tmp.dir));
    auto voices = speech::neural_voices();
    REQUIRE(voices.size() >= 1);
    const speech::Voice voice = voices.front();
    const std::string code = voice.language;
    INFO(voice.id << " speaks " << code);
    CHECK(voice.unavailable == speech::needs_language_data(code));
    const std::string text = sample(code);
    CHECK_FALSE(speech::speak({text, code, 175, voice.id}).ok());

    install(code, tmp.dir);
    voices = speech::neural_voices();
    REQUIRE(voices.size() >= 1);
    CHECK(voices.front().unavailable.empty());
    const auto r = speech::speak({text, code, 175, voice.id});
    INFO(r.message);
    REQUIRE(r.ok());
    const double seconds = static_cast<double>(r.speech.audio.size()) / r.speech.sample_rate;
    double sum = 0.0;
    for (float x : r.speech.audio)
        sum += static_cast<double>(x) * x;
    const double level = r.speech.audio.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(r.speech.audio.size()));
    std::printf("%s: %.2f s, RMS %.3f, %zu words, %zu syllables\n", voice.id.c_str(), seconds, level,
                r.speech.words.size(), r.speech.syllables.size());
    CHECK(seconds > 0.5);
    CHECK(seconds < 15.0);
    CHECK(level > 0.02);
    CHECK(r.speech.syllables.size() >= 3);
    if (const fs::path out = path_from_environment("PUN_TEST_PACK_WAV"); !out.empty()) {
        // 16-bit mono WAV, to listen to.
        std::ofstream wav(out / (code + ".wav"), std::ios::binary);
        const auto put = [&wav](std::uint32_t v, int bytes) {
            for (int i = 0; i < bytes; ++i)
                wav.put(static_cast<char>((v >> (8 * i)) & 0xffu));
        };
        const auto rate = static_cast<std::uint32_t>(r.speech.sample_rate);
        const auto data = static_cast<std::uint32_t>(r.speech.audio.size() * 2);
        wav << "RIFF";
        put(36 + data, 4);
        wav << "WAVEfmt ";
        put(16, 4);
        put(1, 2);
        put(1, 2);
        put(rate, 4);
        put(rate * 2, 4);
        put(2, 2);
        put(16, 2);
        wav << "data";
        put(data, 4);
        for (float x : r.speech.audio)
            put(static_cast<std::uint32_t>(static_cast<std::uint16_t>(static_cast<std::int16_t>(std::clamp(x, -1.0f, 1.0f) * 32767.0f))), 2);
    }
#endif
}
