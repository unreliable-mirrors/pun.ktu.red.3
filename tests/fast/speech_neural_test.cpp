// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// NEURAL voices (issue #348, ADR 0374, 0412): a voice's .onnx.json and its
// phoneme ids; the runtime and a model that is missing or damaged; finding the
// installed voices and their licence status and id (#392); the alignment that carries
// the syllable marks; a set whose voice isn't installed. With a real voice
// (PUN_TEST_VOICE, the path of a Piper voice's .onnx, e.g.
// en_US-lessac-medium.onnx; skipped without it): real speech, its marks, TUNE
// and ROBOT on it, and how fast it is made.

#include "support/signal_analysis.hpp"
#include "support/temp_path.hpp"
#include "support/test_samples.hpp"
#include "support/test_speech.hpp"

#include "neural.hpp"

#include <pun/engine/set_state.hpp>
#include <pun/engine/speech_sound.hpp>
#include <pun/engine/voice_pool.hpp>
#include <pun/speech/render_set.hpp>
#include <pun/speech/speech.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace neural = pun::speech::neural;
using namespace pun::engine;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("speech-neural");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

void write(const fs::path& file, const std::string& text)
{
    std::ofstream out(file, std::ios::binary);
    out << text;
}

const std::string small_voice = R"({
  "audio": {"sample_rate": 16000, "quality": "low"},
  "espeak": {"voice": "en-us"},
  "inference": {"noise_scale": 0.5, "length_scale": 1.25, "noise_w": 0.7},
  "phoneme_type": "espeak",
  "phoneme_id_map": {
    "_": [0], "^": [1], "$": [2], " ": [3], ",": [8], "a": [14], "c": [16], "h": [20],
    "\u0327": [140], "\u02c8": [120], "\u0259": [59]
  },
  "num_symbols": 256,
  "num_speakers": 1,
  "speaker_id_map": {},
  "dataset": "small_test"
})";

// The runtime this build ships, loaded; false where there is none.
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

// PUN_TEST_VOICE, set up as the only installed voice; its id, or "".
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

std::string test_voice()
{
    const fs::path model = path_from_environment("PUN_TEST_VOICE");
    if (model.empty() || !runtime())
        return {};
    REQUIRE(fs::exists(model));
    const auto folder = model.parent_path().u8string();
    pun::speech::set_neural_voice_folder(std::string(folder.begin(), folder.end()));
    const auto stem = model.stem().u8string();
    return "neural/" + std::string(stem.begin(), stem.end());
}

} // namespace

TEST_CASE("speech neural: JSON as a voice's config has it", "[speech][neural]")
{
    const auto j = neural::parse_json(R"( {"a": [1, -2.5e1, true, null], "b": "\u00e7\ud83d\ude00\n", "c": {}} )");
    REQUIRE(j);
    REQUIRE(j->find("a") != nullptr);
    CHECK(j->find("a")->items.size() == 4);
    CHECK(j->find("a")->items[1].number == -25.0);
    CHECK(j->find("b")->string == "\xC3\xA7\xF0\x9F\x98\x80\n");
    CHECK(j->find("c")->type == neural::Json::Type::object);
    CHECK(j->find("d") == nullptr);
    for (const char* bad : {"", "{", "[1,]", "{\"a\" 1}", "\"\\ud800\"", "01x", "nul", "[1] 2"}) {
        CAPTURE(bad);
        CHECK_FALSE(neural::parse_json(bad));
    }
    CHECK_FALSE(neural::parse_json(std::string(100, '[') + std::string(100, ']'))); // too deep
}

TEST_CASE("speech neural: a voice's config and its phoneme ids, Piper's way", "[speech][neural]")
{
    std::string error;
    const auto c = neural::read_config(small_voice, &error);
    INFO(error);
    REQUIRE(c);
    CHECK(c->sample_rate == 16000.0);
    CHECK(c->espeak_voice == "en-us");
    CHECK(c->noise_scale == 0.5);
    CHECK(c->length_scale == 1.25);
    CHECK(c->noise_w == 0.7);
    CHECK(c->dataset == "small_test");
    CHECK(c->quality == "low");

    // ^ _ then each phoneme and a pad, then $. One the voice lacks (b) is left out.
    using Ids = std::vector<std::int64_t>;
    CHECK(neural::phoneme_ids(*c, "ha") == Ids{1, 0, 20, 0, 14, 0, 2});
    CHECK(neural::phoneme_ids(*c, "hab a,") == Ids{1, 0, 20, 0, 14, 0, 3, 0, 14, 0, 8, 0, 2});
    CHECK(neural::phoneme_ids(*c, "") == Ids{1, 0, 2});
    // Stress marks and IPA are code points like the rest; a precomposed
    // letter is decomposed (NFD), as Piper's phonemizer does.
    CHECK(neural::phoneme_ids(*c, "\xCB\x88\xC9\x99") == Ids{1, 0, 120, 0, 59, 0, 2});
    CHECK(neural::phoneme_ids(*c, "\xC3\xA7") == Ids{1, 0, 16, 0, 140, 0, 2});

    // What a voice needs.
    CHECK_FALSE(neural::read_config("not json", &error));
    CHECK_FALSE(neural::read_config(R"({"phoneme_id_map": {"_": [0], "^": [1], "$": [2]}})", &error));
    CHECK(error.find("sample rate") != std::string::npos);
    CHECK_FALSE(neural::read_config(R"({"audio": {"sample_rate": 22050}})", &error));
    CHECK(error.find("phoneme_id_map") != std::string::npos);
    CHECK_FALSE(neural::read_config(R"({"audio": {"sample_rate": 22050}, "phoneme_id_map": {"_": [0], "$": [2]}})", &error));
    CHECK_FALSE(neural::read_config(
        R"({"audio": {"sample_rate": 22050}, "phoneme_type": "text", "phoneme_id_map": {"_": [0], "^": [1], "$": [2]}})",
        &error));
}

TEST_CASE("speech neural: the installed voices, from a folder and the folders in it", "[speech][neural]")
{
    const TempDir tmp;
    write(tmp.dir / "en_US-small-low.onnx", "model");
    write(tmp.dir / "en_US-small-low.onnx.json", small_voice);
    write(tmp.dir / "no-config.onnx", "model");
    write(tmp.dir / "broken.onnx", "model");
    write(tmp.dir / "broken.onnx.json", "{");
    fs::create_directories(tmp.dir / "pack" / "deeper");
    std::string several = small_voice;
    several.replace(several.find("\"num_speakers\": 1"), 17, "\"num_speakers\": 3");
    several.replace(several.find("\"speaker_id_map\": {}"), 20, R"("speaker_id_map": {"p2": 2, "p0": 0, "p9": 9})");
    several.replace(several.find("small_test"), 10, "many");
    write(tmp.dir / "pack" / "en_GB-many-medium.onnx", "model");
    write(tmp.dir / "pack" / "en_GB-many-medium.onnx.json", several);
    write(tmp.dir / "pack" / "deeper" / "x.onnx", "model"); // two levels down: not looked at
    write(tmp.dir / "pack" / "deeper" / "x.onnx.json", small_voice);

    const auto found = neural::find_voices(tmp.dir);
    REQUIRE(found.size() == 3);
    CHECK(found[0].voice.id == "neural/en_GB-many-medium/p0");
    CHECK(found[0].voice.name == "Many P0");
    CHECK(found[0].speaker == 0);
    CHECK(found[1].voice.id == "neural/en_GB-many-medium/p2");
    CHECK(found[1].speaker == 2); // p9 is past the speakers
    CHECK(found[2].voice.id == "neural/en_US-small-low");
    CHECK(found[2].voice.name == "Small Test");
    CHECK(found[2].voice.language == "en-us");
    CHECK(found[2].voice.kind == pun::speech::VoiceKind::neural);
    CHECK(found[2].config.sample_rate == 16000.0);
    CHECK(neural::find_voices(tmp.dir / "nowhere").empty());
    CHECK(neural::find_voices({}).empty());

    CHECK(pun::speech::is_neural_voice("neural/en_US-small-low"));
    CHECK_FALSE(pun::speech::is_neural_voice("classic/amber"));
    // The CLASSIC list never has them.
    for (const auto& v : pun::speech::voices())
        CHECK(v.kind != pun::speech::VoiceKind::neural);
}

TEST_CASE("speech neural: a voice's licence status and id are read from beside its model, none when copied by hand",
          "[speech][neural]")
{
    // Issue #392 (ADR 0415): a VOICES pack's install writes <model>.licence:
    // the status, then the licence id.
    const TempDir tmp;
    fs::create_directories(tmp.dir / "pack");
    std::string several = small_voice;
    several.replace(several.find("\"num_speakers\": 1"), 17, "\"num_speakers\": 2");
    several.replace(several.find("\"speaker_id_map\": {}"), 20, R"("speaker_id_map": {"p0": 0, "p1": 1})");
    several.replace(several.find("small_test"), 10, "many");
    write(tmp.dir / "pack" / "en_GB-many-medium.onnx", "model");
    write(tmp.dir / "pack" / "en_GB-many-medium.onnx.json", several);
    write(tmp.dir / "pack" / "en_GB-many-medium.onnx.licence", " NC \r\n  CC-BY-NC-SA-4.0 \r\nmore lines\n");
    write(tmp.dir / "en_US-small-low.onnx", "model"); // by hand: no licence
    write(tmp.dir / "en_US-small-low.onnx.json", small_voice);
    write(tmp.dir / "pack" / "en_US-odd-low.onnx", "model");
    std::string odd = small_voice;
    odd.replace(odd.find("small_test"), 10, "odd");
    write(tmp.dir / "pack" / "en_US-odd-low.onnx.json", odd);
    write(tmp.dir / "pack" / "en_US-odd-low.onnx.licence", "FREE\n" + std::string(65, 'x')); // a licence too long: none

    const auto found = neural::find_voices(tmp.dir);
    REQUIRE(found.size() == 4);
    CHECK(found[0].voice.id == "neural/en_GB-many-medium/p0");
    CHECK(found[0].voice.licence_status == "NC");
    CHECK(found[0].voice.licence == "CC-BY-NC-SA-4.0");
    CHECK(found[1].voice.licence_status == "NC"); // every speaker of the model
    CHECK(found[1].voice.licence == "CC-BY-NC-SA-4.0");
    CHECK(found[2].voice.id == "neural/en_US-odd-low");
    CHECK(found[2].voice.licence_status == "FREE");
    CHECK(found[2].voice.licence.empty());
    CHECK(found[3].voice.id == "neural/en_US-small-low");
    CHECK(found[3].voice.licence_status.empty());
    CHECK(found[3].voice.licence.empty());
    for (const auto& v : pun::speech::voices())
        CHECK((v.licence.empty() && v.licence_status.empty()));
}

TEST_CASE("speech neural: a voice's eSpeak NG voice named by an alias speaks that language", "[speech][neural]")
{
    // Issue #392: ljspeech and norman (VOICES STARTER) say "en", which eSpeak
    // NG takes as its en-gb (gmw/en, the highest priority "en").
    const TempDir tmp;
    const auto voice_in = [&](const std::string& stem, const std::string& espeak) {
        std::string config = small_voice;
        config.replace(config.find("\"voice\": \"en-us\""), 16, "\"voice\": \"" + espeak + "\"");
        write(tmp.dir / (stem + ".onnx"), "model");
        write(tmp.dir / (stem + ".onnx.json"), config);
    };
    voice_in("a", "en");
    voice_in("b", "EN-US");
    voice_in("c", "xx-nowhere");
    const auto found = neural::find_voices(tmp.dir);
    REQUIRE(found.size() == 3);
    const auto language_of = [&found](const std::string& id) {
        const auto v = std::ranges::find_if(found, [&id](const neural::InstalledVoice& w) { return w.voice.id == id; });
        return v != found.end() ? v->voice.language : std::string("(not found)");
    };
    CHECK(language_of("neural/a") == "en-gb");
    CHECK(language_of("neural/b") == "en-us");
    CHECK(language_of("neural/c") == "xx-nowhere"); // as it says: speaking it is a clean error
    CHECK(pun::speech::language_id("en") == "en-gb");
    CHECK(pun::speech::language_id("pt-br") == "pt-br");
    CHECK(pun::speech::language_id("xx-nowhere").empty());
}

TEST_CASE("speech neural: without the runtime there are no NEURAL voices, and saying one is a plain error",
          "[speech][neural]")
{
    const TempDir tmp;
    write(tmp.dir / "en_US-small-low.onnx", "model");
    write(tmp.dir / "en_US-small-low.onnx.json", small_voice);
    const auto folder = tmp.dir.u8string();
    pun::speech::set_neural_voice_folder(std::string(folder.begin(), folder.end()));
    if (pun::speech::neural_runtime_loaded())
        SKIP("loaded by another test case in this process (CTest runs each alone)");
    CHECK(pun::speech::neural_voices().empty());
    std::string error;
    CHECK_FALSE(pun::speech::load_neural_runtime((tmp.dir / "missing-runtime.dll").string(), &error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(pun::speech::neural_runtime_loaded());
    const auto r = pun::speech::speak({"words", "en-us", 175, "neural/en_US-small-low"});
    CHECK(r.error == pun::speech::Error::unknown_voice);
    CHECK(r.message.find("neural/en_US-small-low") != std::string::npos);
    CHECK(r.speech.audio.empty());
}

TEST_CASE("speech neural: a model that is missing or damaged is a clean error", "[speech][neural]")
{
    if (!runtime())
        SKIP("this build has no NEURAL voices");
    CHECK(pun::speech::neural_runtime_loaded());
    CHECK(pun::speech::load_neural_runtime("again: already loaded"));
    const TempDir tmp;
    std::string error;
    CHECK(neural::open_model(tmp.dir / "missing.onnx", &error) == nullptr);
    CHECK(error.find("isn't there") != std::string::npos);
    // 4096 bytes of 0x7f, then "not a model" (built by insert: GCC 13 takes
    // a temporary string + "..." for an out-of-bounds copy, -Warray-bounds).
    std::string damaged = "not a model";
    damaged.insert(0, 4096, '\x7f');
    write(tmp.dir / "damaged.onnx", damaged);
    error.clear();
    CHECK(neural::open_model(tmp.dir / "damaged.onnx", &error) == nullptr);
    CHECK_FALSE(error.empty());

    // Installed beside a good config, it is listed, and saying it fails cleanly.
    write(tmp.dir / "en_US-small-low.onnx", "model");
    write(tmp.dir / "en_US-small-low.onnx.json", small_voice);
    const auto folder = tmp.dir.u8string();
    pun::speech::set_neural_voice_folder(std::string(folder.begin(), folder.end()));
    REQUIRE(pun::speech::neural_voices().size() == 1); // damaged.onnx has no config
    const auto r = pun::speech::speak({"words", "en-us", 175, "neural/en_US-small-low"});
    CHECK(r.error == pun::speech::Error::engine_failed);
    CHECK_FALSE(r.message.empty());
}

TEST_CASE("speech neural: the alignment finds one voice's syllables in another's speech", "[speech][neural]")
{
    // Two CLASSIC voices at two speeds: both sets of marks are known, so the
    // marks carried from one onto the other can be checked.
    const std::string text = "the silver mirrors sing of quiet water, and the lanterns answer them softly";
    const auto a = pun::speech::speak({text, "en-us", 160, "classic/flint"});
    const auto b = pun::speech::speak({text, "en-us", 230, "classic/amber"});
    REQUIRE(a.ok());
    REQUIRE(b.ok());
    REQUIRE(a.speech.syllables.size() == b.speech.syllables.size());
    const std::size_t a0 = a.speech.syllables.front().start;
    const std::size_t a1 = a.speech.syllables.back().end;
    const std::size_t b0 = b.speech.syllables.front().start;
    const std::size_t b1 = b.speech.syllables.back().end;
    const auto map = neural::align(std::span(a.speech.audio).subspan(a0, a1 - a0), a.speech.sample_rate,
                                   std::span(b.speech.audio).subspan(b0, b1 - b0), b.speech.sample_rate);
    double total = 0.0;
    double worst = 0.0;
    double before = -1.0;
    for (std::size_t i = 0; i < a.speech.syllables.size(); ++i) {
        for (const auto& [from, to] : {std::pair{a.speech.syllables[i].start, b.speech.syllables[i].start},
                                       std::pair{a.speech.syllables[i].vowel_start, b.speech.syllables[i].vowel_start}}) {
            const double t = map(static_cast<double>(from - a0) / a.speech.sample_rate);
            CHECK(t >= before);
            before = t;
            const double off = std::abs(t - static_cast<double>(to - b0) / b.speech.sample_rate);
            total += off;
            worst = std::max(worst, off);
        }
    }
    const double mean = total / (2.0 * static_cast<double>(a.speech.syllables.size()));
    std::printf("alignment, CLASSIC flint 160 -> amber 230: mean %.1f ms, worst %.1f ms over %zu syllables\n",
                mean * 1000.0, worst * 1000.0, a.speech.syllables.size());
    CHECK(mean < 0.030);
    CHECK(worst < 0.120);
}

TEST_CASE("speech neural: a set whose NEURAL voice isn't installed plays its saved speech", "[speech][neural]")
{
    SetState s;
    s.tracks.resize(1);
    s.tracks[0].a.speech = pun::test::speech_settings("sung words");
    s.tracks[0].a.speech.voice = "neural/en_US-nobody-medium";
    s.tracks[0].a.speech_renders = {{"sung words", pun::test::tone_speech(3)}};
    clamp_set_state(s);
    CHECK(missing_speech(s).empty()); // nothing to make: it plays as saved
    // A new text can't be made, and says why; the saved one stays.
    s.tracks[0].a.speech.text = "new words";
    const auto failed = pun::speech::render_missing(s);
    REQUIRE(failed.size() == 1);
    CHECK(failed[0].error.find("neural/en_US-nobody-medium") != std::string::npos);
    CHECK(s.tracks[0].a.speech_renders.size() == 1);
}

// --- With a real voice --------------------------------------------------------

namespace {

constexpr double rate = 48000.0;

SamplerZone zone_of(std::shared_ptr<const SpeechAudio> speech, SpeechMode mode)
{
    SamplerZone zone;
    SpeechSettings s = pun::test::speech_settings("x");
    s.mode = mode;
    zone.speech = SpeechSound::make(s, {{"x", std::move(speech)}});
    zone.amp = AmpEnvelopeSettings{0.0, 0.0, 1.0f, 0.0};
    return zone;
}

std::vector<float> sung(const SamplerZone& zone, std::uint32_t syllable, int key, std::int64_t frames)
{
    VoicePool pool{4, 4, 1};
    pool.prepare(rate);
    pool.set_balance(zone);
    pool.set_envelope(zone);
    pool.set_osc(zone);
    pool.set_speech(zone);
    std::vector<float> left(64);
    std::vector<float> right(64);
    std::vector<float> out;
    REQUIRE(pool.note_on(0, zone, false, nullptr, nullptr, nullptr, static_cast<std::uint8_t>(key), 1.0f, 0,
                         SpeechNote{0, syllable}) == KeySource::speech);
    for (std::int64_t at = 0; at < frames; at += 64) {
        std::fill(left.begin(), left.end(), 0.0f);
        pool.render(left.data(), right.data(), 64, at);
        out.insert(out.end(), left.begin(), left.end());
    }
    return out;
}

double cents_off(std::span<const float> v, int key)
{
    const double hz = osc_frequency(key);
    int strongest = 1;
    for (int h = 2; h <= 4; ++h)
        if (pun::test::dft_magnitude(v, rate, h * hz) > pun::test::dft_magnitude(v, rate, strongest * hz))
            strongest = h;
    const double heard = pun::test::peak_frequency(v, rate, strongest * hz * 0.97, strongest * hz * 1.03);
    return pun::test::cents_between(heard, strongest * hz);
}

} // namespace

TEST_CASE("speech neural: a real voice speaks, its marks in order and in its audio", "[speech][neural]")
{
    const std::string voice = test_voice();
    if (voice.empty())
        SKIP("set PUN_TEST_VOICE to a Piper voice's .onnx to run this");
    const auto voices = pun::speech::neural_voices();
    REQUIRE(std::ranges::find(voices, voice, &pun::speech::Voice::id) != voices.end());

    const std::string text = "Hello, the silver mirrors sing of quiet water. How are you today? Twenty one lanterns.";
    const auto classic = pun::speech::speak({text, "en-us", 175, "classic"});
    REQUIRE(classic.ok());
    for (const int speed : {120, 175, 300}) {
        CAPTURE(speed);
        const auto started = std::chrono::steady_clock::now();
        const auto r = pun::speech::speak({text, "en-us", speed, voice});
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        INFO(r.message);
        REQUIRE(r.ok());
        const pun::speech::Speech& s = r.speech;
        const double seconds = static_cast<double>(s.audio.size()) / s.sample_rate;
        std::printf("neural %s at %d wpm: %.2f s of speech in %.3f s (%.1f ms a second of speech), %zu syllables\n",
                    voice.c_str(), speed, seconds, took, took / seconds * 1000.0, s.syllables.size());
        CHECK(s.sample_rate > 8000.0);
        CHECK(pun::test::rms(s.audio) > 0.02);
        CHECK(pun::test::peak(s.audio) <= 0.951);
        // As long as CLASSIC's, give or take, slower when slower.
        const double classic_seconds =
            static_cast<double>(classic.speech.audio.size()) / classic.speech.sample_rate * 175.0 / speed;
        CHECK(seconds > classic_seconds * 0.4);
        CHECK(seconds < classic_seconds * 2.5);
        // The same words and syllables as CLASSIC, in order, apart, inside.
        REQUIRE(s.words.size() == classic.speech.words.size());
        REQUIRE(s.syllables.size() == classic.speech.syllables.size());
        std::size_t before = 0;
        for (std::size_t i = 0; i < s.syllables.size(); ++i) {
            const auto& y = s.syllables[i];
            CAPTURE(i, y.text);
            CHECK(y.text == classic.speech.syllables[i].text);
            CHECK(y.start >= before);
            CHECK(y.start <= y.vowel_start);
            CHECK(y.vowel_start < y.vowel_end);
            CHECK(y.vowel_end <= y.end);
            CHECK(y.end <= s.audio.size());
            before = y.end;
        }
        // The vowels sound.
        std::size_t loud = 0;
        for (const auto& y : s.syllables) {
            const auto vowel = std::span(s.audio).subspan(y.vowel_start, y.vowel_end - y.vowel_start);
            loud += pun::test::rms(vowel) > pun::test::rms(s.audio) * 0.5 ? 1 : 0;
        }
        CHECK(loud >= s.syllables.size() * 8 / 10);
    }
}

TEST_CASE("speech neural: TUNE sings a real voice on the note, ROBOT says it in the carrier", "[speech][neural][tune][robot]")
{
    const std::string voice = test_voice();
    if (voice.empty())
        SKIP("set PUN_TEST_VOICE to a Piper voice's .onnx to run this");
    const auto r = pun::speech::render({voice, "en-us", 175, "mirrors sing of silver and the quiet water"});
    INFO(r.error);
    REQUIRE(r.ok());
    REQUIRE_FALSE(r.speech->pitch().empty());
    const SamplerZone tune = zone_of(r.speech, SpeechMode::tune);
    const SamplerZone robot = zone_of(r.speech, SpeechMode::robot);
    std::size_t on_key = 0;
    std::size_t tried = 0;
    for (std::size_t s = 0; s < r.speech->syllables().size(); ++s) {
        for (const int key : {48, 60, 72}) {
            CAPTURE(r.speech->syllables()[s].text, s, key);
            const auto held = sung(tune, static_cast<std::uint32_t>(s), key, 52800);
            const auto part = std::span<const float>(held).subspan(28800, 24000);
            CHECK(pun::test::rms(part) > 0.01);
            ++tried;
            on_key += std::abs(cents_off(part, key)) < 5.0 ? 1 : 0;
            const auto said = sung(robot, static_cast<std::uint32_t>(s), key, 28800);
            const auto robot_part = std::span<const float>(said).subspan(4800, 9600);
            CHECK(pun::test::rms(robot_part) > 0.005);
        }
    }
    std::printf("TUNE on a real voice: %zu of %zu held syllables within 5 cents\n", on_key, tried);
    CHECK(on_key >= tried * 9 / 10);
}

TEST_CASE("speech neural: the marks come from the model's own durations; aligning the audios comes close",
          "[speech][neural]")
{
    const std::string voice = test_voice();
    if (voice.empty())
        SKIP("set PUN_TEST_VOICE to a Piper voice's .onnx to run this");
    const fs::path model = path_from_environment("PUN_TEST_VOICE");
    std::string error;
    const auto opened = neural::open_model(model, &error);
    INFO(error);
    REQUIRE(opened != nullptr);
    CHECK(opened->durations());
    const auto plain = neural::open_model(model, &error, false);
    REQUIRE(plain != nullptr);
    CHECK_FALSE(plain->durations());

    const std::string text = "the silver mirrors sing of quiet water, and the lanterns answer them softly. "
                             "Twenty one birds remember the morning.";
    std::vector<pun::speech::Syllable> aligned;
    const auto r = pun::speech::speak_neural({text, "en-us", 175, voice}, &aligned);
    INFO(r.message);
    REQUIRE(r.ok());
    REQUIRE(aligned.size() == r.speech.syllables.size());
    double total = 0.0;
    double worst = 0.0;
    std::size_t within = 0;
    std::size_t count = 0;
    for (std::size_t i = 0; i < aligned.size(); ++i) {
        const auto& m = r.speech.syllables[i];
        const auto& a = aligned[i];
        for (const auto& [x, y] : {std::pair{m.start, a.start}, std::pair{m.vowel_start, a.vowel_start}}) {
            const double off = std::abs(static_cast<double>(x) - static_cast<double>(y)) / r.speech.sample_rate;
            total += off;
            worst = std::max(worst, off);
            within += off < 0.05 ? 1 : 0;
            ++count;
        }
    }
    std::printf("NEURAL marks, durations vs alignment: mean %.1f ms, worst %.1f ms, %zu of %zu within 50 ms\n",
                total / static_cast<double>(count) * 1000.0, worst * 1000.0, within, count);
    CHECK(total / static_cast<double>(count) < 0.060);
}
