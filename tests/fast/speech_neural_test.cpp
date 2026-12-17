// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// NEURAL voices (issue #348, ADR 0374, 0412): a voice's .onnx.json and its
// phoneme ids; the runtime and a model that is missing or damaged; finding the
// installed voices and their licence status and id (#392); the alignment that carries
// the syllable marks; a set whose voice isn't installed. With a real voice
// (PUN_TEST_VOICE, the path of a Piper voice's .onnx, e.g.
// en_US-lessac-medium.onnx; skipped without it): real speech, its marks, TUNE
// and ROBOT on it, and how fast it is made.
//
// Japanese voices (issue #396, ADR 0417): their configs, their ids (golden,
// upstream Piper's and piper-plus's layouts), listed as needing the
// dictionary without it; with real ones (PUN_TEST_VOICE_JA, PUN_TEST_VOICE_PLUS,
// skipped without them) speech of a plausible length and level, a syllable a
// mora.

#include "support/signal_analysis.hpp"
#include "support/temp_path.hpp"
#include "support/test_samples.hpp"
#include "support/test_speech.hpp"

#include "neural.hpp"

#include <pun/engine/set_state.hpp>
#include <pun/engine/speech_sound.hpp>
#include <pun/engine/speech_world.hpp>
#include <pun/engine/voice_pool.hpp>
#include <pun/speech/japanese.hpp>
#include <pun/speech/render_set.hpp>
#include <pun/speech/speech.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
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
    zone.speech_controls.correct_ms = 0.0; // hard on the note (a new sound's 40 ms, issue #405, lets it move)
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
        // The vowels sound: the stressed ones loud (at most 6 dB under the
        // speech), and none silent (30 dB under). An unstressed one can be
        // quiet: ljspeech says "of", "to", "-ter" 7 to 22 dB under its speech,
        // as its reader did (issue #399, ADR 0427).
        const double level = pun::test::rms(s.audio);
        std::size_t stressed = 0;
        std::size_t loud = 0;
        double quietest = 1.0e9;
        for (const auto& y : s.syllables) {
            CAPTURE(y.text);
            const double vowel = pun::test::rms(std::span(s.audio).subspan(y.vowel_start, y.vowel_end - y.vowel_start));
            CHECK(vowel > level * 0.0316);
            quietest = std::min(quietest, vowel / level);
            if (y.stressed) {
                ++stressed;
                loud += vowel > level * 0.5 ? 1 : 0;
            }
        }
        std::printf("  stressed vowels: %zu of %zu loud; the quietest vowel %.1f dB under the speech\n", loud, stressed,
                    -20.0 * std::log10(quietest + 1.0e-9));
        CHECK(stressed >= s.syllables.size() / 3);
        CHECK(loud >= stressed * 9 / 10);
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
    // Every held syllable sounds: a vowel the voice left silent (norman's
    // "and", 0.0002-0.0007 here before issue #399) is held where its syllable
    // sounds (ADR 0427). A quiet one is held as quiet as it was said:
    // ljspeech says "of" 17-19 dB under its speech, held at 0.0053 at the
    // least, its ROBOT at 0.0039 (the speech is at about 0.093).
    std::size_t on_key = 0;
    std::size_t tried = 0;
    double quietest_tune = 1.0;
    double quietest_robot = 1.0;
    for (std::size_t s = 0; s < r.speech->syllables().size(); ++s) {
        for (const int key : {48, 60, 72}) {
            CAPTURE(r.speech->syllables()[s].text, s, key);
            const auto held = sung(tune, static_cast<std::uint32_t>(s), key, 52800);
            const auto part = std::span<const float>(held).subspan(28800, 24000);
            CHECK(pun::test::rms(part) > 0.003);
            quietest_tune = std::min(quietest_tune, pun::test::rms(part));
            ++tried;
            on_key += std::abs(cents_off(part, key)) < 5.0 ? 1 : 0;
            const auto said = sung(robot, static_cast<std::uint32_t>(s), key, 28800);
            const auto robot_part = std::span<const float>(said).subspan(4800, 9600);
            CHECK(pun::test::rms(robot_part) > 0.002);
            quietest_robot = std::min(quietest_robot, pun::test::rms(robot_part));
        }
    }
    std::printf("TUNE on a real voice: %zu of %zu held syllables within 5 cents; the quietest RMS %.4f, ROBOT's %.4f\n",
                on_key, tried, quietest_tune, quietest_robot);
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
    // The alignment, the fallback, is as close as the voice is to eSpeak NG's
    // CLASSIC speech: over 28 runs each (ADR 0427), lessac 23-39 ms,
    // ljspeech 35-58, norman 26-66 (their durations drawn at random).
    CHECK(total / static_cast<double>(count) < 0.075);
}

// --- Japanese voices (issue #396, ADR 0417) ---------------------------------------

namespace {

namespace jp = pun::speech::japanese;

const std::string japanese_voice = R"({
  "audio": {"sample_rate": 22050, "quality": "medium"},
  "espeak": {"voice": "ja"},
  "phoneme_type": "japanese",
  "inference": {"noise_scale": 0.5, "length_scale": 1.0, "noise_w": 0.333},
  "phoneme_id_map": {"_": [0], "^": [1], "$": [2], ",": [8], "?": [13], "a": [14], "i": [21], "k": [23],
                     "ɴ": [30], "#": [40]},
  "num_speakers": 1,
  "dataset": "small_japanese"
})";

// piper-plus's: its PUA symbols for N and ?! (openjtalk_phonemize_utils).
const std::string plus_voice = R"({
  "dataset": "piper",
  "audio": {"sample_rate": 22050, "quality": "experimental"},
  "espeak": {"voice": "ja-en-zh-es-fr-pt"},
  "inference": {"noise_scale": 0.4, "length_scale": 1.0, "noise_w": 0.5},
  "phoneme_type": "multilingual",
  "phoneme_id_map": {"_": [0], "^": [1], "$": [2], "?": [3], "\ue016": [4], "#": [7], "a": [10], "i": [11], "k": [32],
                     "": [25], "ɔɪ": [90]},
  "num_speakers": 1,
  "speaker_id_map": {"tsukuyomi": 0},
  "num_languages": 6,
  "language_id_map": {"en": 1, "ja": 4},
  "prosody_num_symbols": 11
})";

jp::PlusToken plus_token(std::string token, std::string symbol, int a1 = 0, int a2 = 0, int a3 = 0)
{
    jp::PlusToken t;
    t.token = std::move(token);
    t.symbol = std::move(symbol);
    t.a1 = a1;
    t.a2 = a2;
    t.a3 = a3;
    return t;
}

// "かん、き？" as japanese::read gives it, by hand: k a N, a pause, k i.
jp::Sentence hand_made_sentence(const std::string& question_token)
{
    jp::Sentence s;
    const auto phone = [&](const char* p, jp::Span piper, jp::Span plus) {
        jp::Phone ph;
        ph.phone = p;
        ph.piper = piper;
        ph.plus = plus;
        s.phones.push_back(ph);
    };
    s.piper = {"k", "a", "\xc9\xb4", "#", ",", "k", "i", "?"};
    s.plus = {plus_token("^", "^"),
              plus_token("k", "k", -1, 1, 2),
              plus_token("a", "a", -1, 1, 2),
              plus_token("N_uvular", "\xee\x80\x99", 0, 2, 2), // U+E019
              plus_token("#", "#"),
              plus_token("_", "_"),
              plus_token("k", "k", 0, 1, 1),
              plus_token("i", "i", 0, 1, 1),
              plus_token(question_token, question_token == "?!" ? "\xee\x80\x96" : question_token)}; // ?! is U+E016
    phone("k", {0, 1}, {1, 2});
    phone("a", {1, 2}, {2, 3});
    phone("N", {2, 3}, {3, 4});
    phone("pau", {4, 5}, {5, 6});
    phone("k", {5, 6}, {6, 7});
    phone("i", {6, 7}, {7, 8});
    return s;
}

using Ids = std::vector<std::int64_t>;
using Spans = std::vector<std::pair<std::size_t, std::size_t>>;

// A model of nothing, with a config beside it.
void install(const fs::path& dir, const std::string& stem, const std::string& config)
{
    write(dir / (stem + ".onnx"), "model");
    write(dir / (stem + ".onnx.json"), config);
}

std::string utf8(const fs::path& p)
{
    const auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

} // namespace

TEST_CASE("speech neural: Japanese voices' configs, upstream Piper's and piper-plus's", "[speech][neural][japanese]")
{
    std::string error;
    const auto piper = neural::read_config(japanese_voice, &error);
    INFO(error);
    REQUIRE(piper);
    CHECK(piper->phonemes == neural::Phonemes::japanese);
    CHECK(piper->espeak_voice == "ja");

    const auto plus = neural::read_config(plus_voice, &error);
    REQUIRE(plus);
    CHECK(plus->phonemes == neural::Phonemes::plus);
    CHECK(plus->language_id == 4); // its "ja"
    CHECK(plus->espeak_voice == "ja");
    CHECK(plus->noise_scale == 0.4);

    // Its languages here (issue #398): Japanese first.
    REQUIRE(plus->plus_languages.size() == 2);
    CHECK(plus->plus_languages[0] == std::pair<std::string, std::int64_t>{"ja", 4});
    CHECK(plus->plus_languages[1] == std::pair<std::string, std::int64_t>{"en", 1});

    // piper-plus speaking only languages that aren't here: not ours.
    std::string none_here = plus_voice;
    none_here.replace(none_here.find("\"en\": 1, \"ja\": 4"), 16, "\"ko\": 1, \"sv\": 4");
    CHECK_FALSE(neural::read_config(none_here, &error));
    CHECK(error.find("none of the languages here") != std::string::npos);

    // The voices listed speak Japanese, named by their file when piper-plus's
    // dataset says only "piper"; piper-plus's also English (#398).
    const TempDir tmp;
    install(tmp.dir, "ja_JP-small-medium", japanese_voice);
    install(tmp.dir, "ja_JP-tsukuyomi-medium", plus_voice);
    install(tmp.dir, "tsukuyomi", plus_voice);
    const auto found = neural::find_voices(tmp.dir);
    REQUIRE(found.size() == 5);
    CHECK(found[3].voice.id == "neural/ja_JP-tsukuyomi-medium-en");
    CHECK(found[4].voice.id == "neural/tsukuyomi-en");
    CHECK(found[4].voice.language == "en-us");
    CHECK(found[0].voice.name == "Small Japanese");
    CHECK(found[0].voice.language == "ja");
    CHECK(found[1].voice.id == "neural/ja_JP-tsukuyomi-medium");
    CHECK(found[1].voice.name.starts_with("Tsukuyomi")); // and its quality: two of one name
    CHECK(found[1].voice.language == "ja");
    CHECK(found[2].voice.id == "neural/tsukuyomi");
    CHECK(found[2].voice.name.starts_with("Tsukuyomi"));
}

TEST_CASE("speech neural: a Japanese sentence's ids, upstream Piper's way (golden)", "[speech][neural][japanese]")
{
    const auto config = neural::read_config(japanese_voice);
    REQUIRE(config);
    const auto ids = neural::japanese_ids(*config, hand_made_sentence("?"));
    // ^ _, then each phoneme and _, the marks too, then $ (piper1-gpl).
    CHECK(ids.ids == Ids{1, 0, 23, 0, 14, 0, 30, 0, 40, 0, 8, 0, 23, 0, 21, 0, 13, 0, 2});
    CHECK(ids.prosody.empty());
    CHECK(ids.phones == Spans{{2, 4}, {4, 6}, {6, 8}, {10, 12}, {12, 14}, {14, 16}});
}

TEST_CASE("speech neural: a Japanese sentence's ids and prosody, piper-plus's way (golden)", "[speech][neural][japanese]")
{
    const auto config = neural::read_config(plus_voice);
    REQUIRE(config);
    const auto ids = neural::japanese_ids(*config, hand_made_sentence("?"));
    // ^ _, each token and _ (none after the pause, the pad itself), the
    // question's marker among them, then $: the layout of its training data.
    CHECK(ids.ids == Ids{1, 0, 32, 0, 10, 0, 25, 0, 7, 0, 0, 32, 0, 11, 0, 3, 0, 2});
    // A token's A1/A2/A3 on its ids; the pads, ^ # _ ? and $ none.
    CHECK(ids.prosody == Ids{0, 0, 0, 0, 0, 0,   //
                             -1, 1, 2, 0, 0, 0,  // k _
                             -1, 1, 2, 0, 0, 0,  // a _
                             0, 2, 2, 0, 0, 0,   // N _
                             0, 0, 0, 0, 0, 0,   // # _
                             0, 0, 0,            // _
                             0, 1, 1, 0, 0, 0,   // k _
                             0, 1, 1, 0, 0, 0,   // i _
                             0, 0, 0, 0, 0, 0,   // ? _
                             0, 0, 0});          // $
    CHECK(ids.phones == Spans{{2, 4}, {4, 6}, {6, 8}, {10, 11}, {11, 13}, {13, 15}});

    // Another question marker: its own symbol (U+E016 for ?!).
    const auto emphatic = neural::japanese_ids(*config, hand_made_sentence("?!"));
    CHECK(emphatic.ids == Ids{1, 0, 32, 0, 10, 0, 25, 0, 7, 0, 0, 32, 0, 11, 0, 4, 0, 2});
    // Not a question: $ alone.
    const auto statement = neural::japanese_ids(*config, hand_made_sentence("$"));
    CHECK(statement.ids == Ids{1, 0, 32, 0, 10, 0, 25, 0, 7, 0, 0, 32, 0, 11, 0, 2});

    // A symbol the voice doesn't have: no ids, no pad, its phone none.
    auto odd = hand_made_sentence("?");
    odd.plus[2].symbol = "z";
    const auto without = neural::japanese_ids(*config, odd);
    CHECK(without.ids == Ids{1, 0, 32, 0, 25, 0, 7, 0, 0, 32, 0, 11, 0, 3, 0, 2});
    CHECK(without.prosody.size() == without.ids.size() * 3);
    CHECK(without.phones[1].first == without.phones[1].second);
}

#if defined(PUN_TEST_OPENJTALK_DIC)
TEST_CASE("speech neural: a Japanese text's ids from OpenJTalk's reading, every phone placed", "[speech][neural][japanese]")
{
    pun::speech::set_japanese_dictionary(PUN_TEST_OPENJTALK_DIC);
    const auto read = jp::read("今日は良い天気ですか？");
    REQUIRE(read.ok);
    REQUIRE(read.sentences.size() == 1);
    const jp::Sentence& s = read.sentences[0];

    // Every phoneme and token in the map: each phone has its ids, in order.
    std::string map = R"({"_": [0], "^": [1], "$": [2])";
    std::int64_t next = 3;
    for (const auto& p : s.piper)
        map += ", \"" + p + "\": [" + std::to_string(next++) + "]";
    std::string piper_config = japanese_voice;
    piper_config.replace(piper_config.find("\"phoneme_id_map\""), piper_config.find("\"num_speakers\"") - piper_config.find("\"phoneme_id_map\""),
                         "\"phoneme_id_map\": " + map + "},\n  ");
    const auto piper = neural::read_config(piper_config);
    REQUIRE(piper);
    const auto ids = neural::japanese_ids(*piper, s);
    CHECK(ids.ids.size() == 2 * s.piper.size() + 3);
    std::size_t before = 0;
    for (const auto& [b, e] : ids.phones) {
        CHECK(b < e);
        CHECK(b >= before);
        before = e;
    }
    CHECK(s.question);
    CHECK(s.piper.back() == "?");

    std::string plus_map = R"({"_": [0], "^": [1], "$": [2], "?": [3])";
    next = 4;
    for (std::size_t t = 1; t + 1 < s.plus.size(); ++t)
        if (s.plus[t].token != "_")
            plus_map += ", \"" + s.plus[t].symbol + "\": [" + std::to_string(next++) + "]";
    std::string plus_config = plus_voice;
    plus_config.replace(plus_config.find("\"phoneme_id_map\""),
                        plus_config.find("\"num_speakers\"") - plus_config.find("\"phoneme_id_map\""),
                        "\"phoneme_id_map\": " + plus_map + "},\n  ");
    const auto plus = neural::read_config(plus_config);
    REQUIRE(plus);
    const auto plus_ids = neural::japanese_ids(*plus, s);
    CHECK(plus_ids.prosody.size() == plus_ids.ids.size() * 3);
    CHECK(plus_ids.ids.front() == 1);
    CHECK(plus_ids.ids.back() == 2);
    CHECK(s.plus.back().token == "?"); // a question: its marker before $
    CHECK(plus_ids.ids[plus_ids.ids.size() - 3] == 3);
    before = 0;
    for (std::size_t p = 0; p < s.phones.size(); ++p) {
        const auto [b, e] = plus_ids.phones[p];
        CAPTURE(p, s.phones[p].phone);
        CHECK(b < e);
        CHECK(b >= before);
        before = e;
        if (s.phones[p].phone != "pau") {
            // The phone's own prosody on its first id.
            CHECK(plus_ids.prosody[b * 3] == s.phones[p].a1);
            CHECK(plus_ids.prosody[b * 3 + 1] == s.phones[p].a2);
            CHECK(plus_ids.prosody[b * 3 + 2] == s.phones[p].a3);
        }
    }
    pun::speech::set_japanese_dictionary("");
}

// Issue #434, ADR 0454 (as built: 0455): a Japanese voice's syllables are
// CLASSIC's (eSpeak NG's): っ joins the mora before; ん does where eSpeak says
// it as a consonant (before k g n m t d r, at a word's end), not where it says
// a nasal vowel (before p b s z h f y w or a vowel); a long vowel's second
// half joins where CLASSIC reads it long (ー, the same vowel again, a kanji
// word's reading), not おう or えい written in kana. As many syllables as
// CLASSIC says, word by word and in kanji lines.
TEST_CASE("speech neural: Japanese syllables join N, cl and long vowels, as many as CLASSIC's",
          "[speech][neural][japanese]")
{
    pun::speech::set_japanese_dictionary(PUN_TEST_OPENJTALK_DIC);
    REQUIRE(pun::speech::japanese_available());
    struct Case {
        const char* text;
        std::vector<std::string> syllables; // the morae's kana joined; empty: the count alone
    };
    const Case cases[] = {
        {"こんにちは", {"コン", "ニ", "チ", "ワ"}},
        {"がっこう", {"ガッ", "コ", "ー"}}, // う written: two syllables, as CLASSIC
        {"おねえさん", {"オ", "ネー", "サン"}},
        {"ありがとう", {"ア", "リ", "ガ", "ト", "ー"}},
        {"さんぽ", {"サ", "ン", "ポ"}},
        {"ちょっと", {"チョッ", "ト"}},
        {"ラーメン", {"ラー", "メン"}},
        {"せんせい", {"セ", "ン", "セ", "イ"}}, // ん before s: a nasal vowel, as CLASSIC
        {"学校", {"ガッ", "コー"}},              // OpenJTalk's reading, as CLASSIC
        {"先生", {"セ", "ン", "セー"}},
        {"ほん を", {"ホン", "ヲ"}}, // a word's end
        {"ほんを", {"ホ", "ン", "ヲ"}},
        {"ゆうえんち", {"ユウ", "エン", "チ"}},
        {"おおきい", {"オー", "キイ"}},
        {"にっぽん", {"ニッ", "ポン"}},
        {"きんぎょ", {"キン", "ギョ"}},
        {"でんわ", {"デ", "ン", "ワ"}},
        {"書こう", {"カ", "コ", "ー"}}, // NJD's long vowel from the word after (う): said apart, as CLASSIC
        {"東京の先生と学校で新聞を読んだ", {}},
        {"今日は良い天気です。明日も晴れるでしょうか？", {}},
        // ん before each kind of consonant, and long vowels written each way.
        {"さんま", {}}, {"ほんや", {}}, {"はんい", {}}, {"ぜんぶ", {}}, {"かんじ", {}}, {"べんり", {}}, {"おんな", {}},
        {"りんご", {}}, {"ほんとう", {}}, {"とおい", {}}, {"いいえ", {}}, {"すうがく", {}}, {"こうこう", {}},
        {"えいが", {}}, {"ほっかいどう", {}}, {"コーヒー", {}}, {"おかあさん", {}}, {"おにいさん", {}}, {"ほん、", {}},
        {"本屋", {}}, {"本当", {}}, {"映画", {}}, {"大きい", {}}, {"通り", {}}, {"かんぱい", {}}, {"きんようび", {}},
        {"ふうせん", {}}, {"にほんご", {}}, {"しんぶん", {}}, {"あっ", {}}, {"きって", {}}, {"ゆうき", {}}, {"カレー", {}},
        {"ひこうき", {}}, {"おとうさん", {}}, {"きのう", {}}, {"かう", {}}, {"ぜんぜん", {}}, {"てんちょ", {}},
        {"かんしゃ", {}}, {"おんせん", {}}, {"ぜんはん", {}}, {"こんにゃく", {}}, {"さんみゃく", {}}, {"さんびゃく", {}},
        {"げんつき", {}}, {"しんゆ", {}}, {"てんいん", {}}, {"しんふ", {}}, {"きんぴか", {}}, {"かんぴょ", {}},
        {"ぶんひゃく", {}}, {"顔を", {}}, {"ほんっ", {}}, {"らーめんや", {}},
    };
    for (const Case& c : cases) {
        CAPTURE(c.text);
        const auto read = jp::read(c.text);
        REQUIRE(read.ok);
        std::vector<std::string> kana;
        std::size_t morae = 0;
        for (const jp::Sentence& s : read.sentences) {
            morae += s.morae.size();
            const auto spans = neural::japanese_syllables(s);
            std::size_t next = 0;
            for (const jp::Span span : spans) {
                CHECK(span.begin == next); // every mora, in order
                CHECK(span.end > span.begin);
                next = span.end;
                std::string joined;
                for (std::size_t k = span.begin; k < span.end; ++k)
                    joined += s.morae[k].kana;
                kana.push_back(joined);
            }
            CHECK(next == s.morae.size());
        }
        const pun::speech::Result classic = pun::speech::speak({c.text, "ja", 150, "classic"});
        INFO(classic.message);
        REQUIRE(classic.ok());
        std::string spelled;
        for (const auto& k : kana)
            spelled += " " + k;
        std::string said;
        for (const auto& y : classic.speech.syllables)
            said += " [" + y.phonemes + "]";
        CAPTURE(morae, spelled, said);
        CHECK(kana.size() == classic.speech.syllables.size());
        if (!c.syllables.empty())
            CHECK(kana == c.syllables);
    }
    pun::speech::set_japanese_dictionary("");
}

// Issue #435, with the voices (skipped without them): a syllable that is a
// vowel alone after a pause (the second オー of "オーバー、オーバー") starts
// where the vowel sounds, not in the pause the model's durations gave it;
// a short note on it sings, in WORLD and in TUNE, about as loud as on the
// first オー.
TEST_CASE("speech neural: real Japanese voices: a vowel after a pause sounds from its start, in WORLD too",
          "[speech][neural][japanese]")
{
    bool any = false;
    for (const char* variable : {"PUN_TEST_VOICE_JA", "PUN_TEST_VOICE_PLUS"}) {
        const fs::path model = path_from_environment(variable);
        if (model.empty() || !runtime())
            continue;
        any = true;
        CAPTURE(variable);
        REQUIRE(fs::exists(model));
        pun::speech::set_neural_voice_folder(utf8(model.parent_path()));
        pun::speech::set_japanese_dictionary(PUN_TEST_OPENJTALK_DIC);
        const std::string prefix = "neural/" + utf8(model.stem());
        std::vector<std::string> voices; // each speaker
        for (const auto& v : pun::speech::neural_voices())
            if (v.id == prefix || v.id.starts_with(prefix + "/"))
                voices.push_back(v.id);
        REQUIRE_FALSE(voices.empty());
        for (const std::string& voice : voices) {
            CAPTURE(voice);
            const auto r = pun::speech::render({voice, "ja", 175, "オーバー、オーバー"});
            INFO(r.error);
            REQUIRE(r.ok());
            const auto world = SpeechWorld::analyse(*r.speech);
            REQUIRE(world->usable());
            const auto syllables = r.speech->syllables();
            REQUIRE(syllables.size() == 4);
            const Sample& sample = r.speech->sample();
            const std::span<const float> audio(sample.channel(0), static_cast<std::size_t>(sample.frames()));
            const auto window = static_cast<std::size_t>(0.030 * sample.sample_rate());
            for (const std::size_t i : {std::size_t{0}, std::size_t{2}}) {
                const SpeechSyllable& y = syllables[i];
                CAPTURE(i, y.start, y.vowel_start, y.vowel_end);
                CHECK(y.start == y.vowel_start); // a vowel alone
                const auto vowel = audio.subspan(static_cast<std::size_t>(y.vowel_start),
                                                 static_cast<std::size_t>(y.vowel_end - y.vowel_start));
                const auto onset = audio.subspan(static_cast<std::size_t>(y.start), window);
                CHECK(pun::test::rms(onset) > pun::test::rms(vowel) * 0.1); // sounding within 30 ms
            }
            // 150 ms of a note on each オー, as a short sung note.
            double level[2][2] = {};
            for (int mode = 0; mode < 2; ++mode)
                for (int which = 0; which < 2; ++which) {
                    SpeechSettings s = pun::test::speech_settings("x");
                    s.mode = mode == 0 ? SpeechMode::world : SpeechMode::tune;
                    SamplerZone z;
                    z.speech = SpeechSound::make(s, {{"x", r.speech, world}});
                    z.speech_controls.correct_ms = 0.0;
                    z.amp = pun::test::instant_envelope();
                    VoicePool pool(4, 4, 0);
                    pool.prepare(48000.0);
                    pool.set_envelope(z);
                    pool.set_osc(z);
                    pool.set_speech(z);
                    REQUIRE(pool.note_on(0, z, false, nullptr, nullptr, nullptr, 59, 1.0f, 0,
                                         SpeechNote{0, static_cast<std::uint32_t>(2 * which)}) == KeySource::speech);
                    std::vector<float> out(7200, 0.0f);
                    std::vector<float> right(out.size(), 0.0f);
                    for (std::size_t at = 0; at < out.size(); at += 240)
                        pool.render(out.data() + at, right.data() + at, 240, static_cast<std::int64_t>(at));
                    level[mode][which] = 20.0 * std::log10(pun::test::rms(out) + 1e-12);
                }
            std::printf("%s: the first and second O, 150 ms: WORLD %.1f / %.1f dB, TUNE %.1f / %.1f dB\n", voice.c_str(),
                        level[0][0], level[0][1], level[1][0], level[1][1]);
            for (int mode = 0; mode < 2; ++mode) {
                CAPTURE(mode);
                CHECK(level[mode][1] > -40.0);
                CHECK(level[mode][1] > level[mode][0] - 12.0);
            }
        }
    }
    pun::speech::set_japanese_dictionary("");
    if (!any)
        SKIP("set PUN_TEST_VOICE_JA or PUN_TEST_VOICE_PLUS to a Japanese voice's .onnx to run this");
}

// Issue #435: a ー written after hiragana is a word of its own to MeCab
// (ご + ー), its mora JPCommon's previous word's; the word's text and reading
// take it, so the long vowel joins as its katakana form's does (as many
// syllables as CLASSIC) and each syllable's text is its written kana.
TEST_CASE("speech neural: a long vowel written after hiragana joins, its syllable spelled as written",
          "[speech][neural][japanese]")
{
    pun::speech::set_japanese_dictionary(PUN_TEST_OPENJTALK_DIC);
    REQUIRE(pun::speech::japanese_available());
    struct Case {
        const char* text;
        std::vector<std::string> syllables; // each syllable's written text
    };
    const Case cases[] = {
        {"ばんごー", {"ばん", "ごー"}},
        {"バンゴー", {"バン", "ゴー"}},
        {"むこーの", {"む", "こー", "の"}},
        {"ろーか", {"ろー", "か"}},
        {"おーごんの", {"おー", "ごん", "の"}},
        {"わすれるだろー", {"わ", "す", "れ", "る", "だ", "ろー"}},
        {"りゆーも", {"り", "ゆー", "も"}},
        {"もー", {"もー"}},
        {"おはよー", {"お", "は", "よー"}},
        {"なつかしそーに", {"な", "つ", "か", "し", "そー", "に"}},
        {"すなに かかれた ばんごー", {}},
        {"むこーの きしで まってるよ", {}},
        {"ランプと かがみ はてない ろーか", {}},
        {"こえも わすれるだろー", {}},
        {"りゆーも きえるけど", {}},
        {"ねーさん", {}},
        {"とーきょー", {}},
        {"ちーずけーき", {}},
        {"きれーだね", {}},
        {"すーぱーで", {}},
        {"ゆーびん", {}},
        {"ぴーまんと", {}},
    };
    for (const Case& c : cases) {
        CAPTURE(c.text);
        const auto read = jp::read(c.text);
        REQUIRE(read.ok);
        std::vector<std::string> texts;
        for (const jp::Sentence& s : read.sentences) {
            // Each mora's spelling, word by word, as speak_japanese has it.
            std::vector<std::string> spelled(s.morae.size());
            for (std::size_t w = 0; w < s.words.size(); ++w) {
                std::vector<std::size_t> morae;
                std::vector<std::string> kana;
                for (std::size_t k = 0; k < s.morae.size(); ++k)
                    if (s.morae[k].word == w) {
                        morae.push_back(k);
                        kana.push_back(s.morae[k].kana);
                    }
                const auto parts = neural::mora_spellings(s.words[w].text, kana);
                for (std::size_t i = 0; i < morae.size(); ++i)
                    spelled[morae[i]] = parts[i];
            }
            for (const jp::Span span : neural::japanese_syllables(s)) {
                std::string text;
                for (std::size_t k = span.begin; k < span.end; ++k)
                    text += spelled[k];
                texts.push_back(text);
            }
        }
        const pun::speech::Result classic = pun::speech::speak({c.text, "ja", 150, "classic"});
        REQUIRE(classic.ok());
        std::string got;
        std::string written;
        for (const auto& t : texts)
            got += " " + t;
        for (const char ch : std::string_view(c.text))
            if (ch != ' ')
                written += ch;
        std::string said;
        for (const auto& y : classic.speech.syllables)
            said += " [" + y.phonemes + "]";
        CAPTURE(got, said);
        CHECK(texts.size() == classic.speech.syllables.size());
        // Every syllable has its own written kana, together the text.
        std::string joined;
        for (const auto& t : texts) {
            CHECK_FALSE(t.empty());
            CHECK_FALSE(t.starts_with("\xe3\x83\xbc")); // no syllable starts with ー
            joined += t;
        }
        CHECK(joined == written);
        if (!c.syllables.empty())
            CHECK(texts == c.syllables);
    }
    pun::speech::set_japanese_dictionary("");
}
#endif

TEST_CASE("speech neural: a Japanese voice without the dictionary is listed as needing it, and says so",
          "[speech][neural][japanese]")
{
    if (!runtime())
        SKIP("this build has no NEURAL voices");
    const TempDir tmp;
    install(tmp.dir, "ja_JP-small-medium", japanese_voice);
    install(tmp.dir, "ja_JP-tsukuyomi-medium", plus_voice);
    install(tmp.dir, "en_US-small-low", small_voice);
    pun::speech::set_neural_voice_folder(utf8(tmp.dir));

    pun::speech::set_japanese_dictionary("");
    auto voices = pun::speech::neural_voices();
    // The piper-plus voice also in English, without its data (issue #398).
    const auto english_plus = [](const pun::speech::Voice& v) { return v.id.ends_with("-en"); };
    REQUIRE(voices.size() == 4);
    for (const auto& v : voices) {
        CAPTURE(v.id);
        CHECK(v.unavailable == (v.language == "ja" ? "NEEDS JAPANESE DICTIONARY"
                                : english_plus(v) ? "NEEDS ENGLISH DATA"
                                                  : ""));
    }
    const auto r = pun::speech::speak({"今日は", "ja", 175, "neural/ja_JP-small-medium"});
    CHECK(r.error == pun::speech::Error::unknown_voice);
    CHECK(r.message.find("Japanese dictionary") != std::string::npos);
    CHECK(r.speech.audio.empty());

    // Text that can't be read fails as such first.
    CHECK(pun::speech::speak({"\xff", "ja", 175, "neural/ja_JP-small-medium"}).error == pun::speech::Error::invalid_text);

#if defined(PUN_TEST_OPENJTALK_DIC)
    pun::speech::set_japanese_dictionary(PUN_TEST_OPENJTALK_DIC);
    voices = pun::speech::neural_voices();
    REQUIRE(voices.size() == 4);
    for (const auto& v : voices)
        CHECK(v.unavailable == (english_plus(v) ? "NEEDS ENGLISH DATA" : ""));
    // Its model is no model: a clean failure, no longer the dictionary's.
    const auto failed = pun::speech::speak({"今日は", "ja", 175, "neural/ja_JP-small-medium"});
    CHECK(failed.error == pun::speech::Error::engine_failed);
    // Nothing to say is no error.
    const auto nothing = pun::speech::speak({"。、", "ja", 175, "neural/ja_JP-small-medium"});
    CHECK(nothing.ok());
    CHECK(nothing.speech.audio.empty());
    pun::speech::set_japanese_dictionary("");
#endif
}

// With the voices (skipped without them): PUN_TEST_VOICE_JA, upstream Piper's
// ja_JP-hi_fi_captain-medium.onnx; PUN_TEST_VOICE_PLUS, a piper-plus voice
// speaking Japanese (tsukuyomi.onnx, piper-plus's releases/zs-v1).
TEST_CASE("speech neural: real Japanese voices speak, a syllable a mora, from the model's durations",
          "[speech][neural][japanese]")
{
#if !defined(PUN_TEST_OPENJTALK_DIC)
    SKIP("this build has no test dictionary");
#else
    bool any = false;
    for (const char* variable : {"PUN_TEST_VOICE_JA", "PUN_TEST_VOICE_PLUS"}) {
        const fs::path model = path_from_environment(variable);
        if (model.empty() || !runtime())
            continue;
        any = true;
        CAPTURE(variable);
        REQUIRE(fs::exists(model));
        pun::speech::set_neural_voice_folder(utf8(model.parent_path()));
        pun::speech::set_japanese_dictionary(PUN_TEST_OPENJTALK_DIC);
        const std::string prefix = "neural/" + utf8(model.stem());
        std::string voice;
        for (const auto& v : pun::speech::neural_voices())
            if (voice.empty() && (v.id == prefix || v.id.starts_with(prefix + "/"))) {
                voice = v.id;
                CHECK(v.language == "ja");
                CHECK(v.unavailable.empty());
            }
        REQUIRE_FALSE(voice.empty());
        std::string error;
        const auto opened = neural::open_model(model, &error);
        INFO(error);
        REQUIRE(opened != nullptr);
        CHECK(opened->durations());

        const std::string text = "今日は良い天気です。明日も晴れるでしょうか？";
        const auto read = jp::read(text);
        REQUIRE(read.ok);
        std::size_t morae = 0; // as syllables: ん, っ and long vowels joined (#434)
        std::size_t words = 0;
        for (const auto& s : read.sentences) {
            morae += neural::japanese_syllables(s).size();
            words += s.words.size();
        }
        for (const int speed : {120, 175, 300}) {
            CAPTURE(speed);
            std::vector<pun::speech::Syllable> evenly;
            const auto started = std::chrono::steady_clock::now();
            const auto r = pun::speech::speak_neural({text, "ja", speed, voice}, &evenly);
            const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
            INFO(r.message);
            REQUIRE(r.ok());
            const pun::speech::Speech& s = r.speech;
            const double seconds = static_cast<double>(s.audio.size()) / s.sample_rate;
            const double level = pun::test::rms(s.audio);
            std::printf("%s at %d wpm: %.2f s of speech in %.3f s, RMS %.3f (%.1f dBFS), peak %.3f, %zu syllables\n",
                        voice.c_str(), speed, seconds, took, level, 20.0 * std::log10(level), pun::test::peak(s.audio),
                        s.syllables.size());
            CHECK(s.sample_rate == 22050.0);
            // 22 morae: about 3 s at the usual speed, slower when slower.
            CHECK(seconds > 1.2 * 175.0 / speed);
            CHECK(seconds < 7.0 * 175.0 / speed);
            CHECK(level > 0.05);
            CHECK(pun::test::peak(s.audio) <= 0.951);
            // A syllable a mora (ん, っ and long vowels joined), each word
            // where it is written.
            CHECK(s.syllables.size() == morae);
            REQUIRE(s.words.size() == words);
            CHECK(s.words[0].text == "今日");
            CHECK(text.substr(s.words[0].begin, s.words[0].end - s.words[0].begin) == "今日");
            CHECK(s.syllables[0].text == "今日"); // kanji: the first mora has the word; キョー one syllable
            CHECK(s.syllables[1].text == "は");
            std::size_t before = 0;
            std::size_t loud = 0;
            std::size_t sounding = 0;
            for (const auto& y : s.syllables) {
                CAPTURE(y.text, y.phonemes);
                CHECK(y.start >= before);
                CHECK(y.start <= y.vowel_start);
                CHECK(y.vowel_start < y.vowel_end);
                CHECK(y.vowel_end <= y.end);
                CHECK(y.end <= s.audio.size());
                CHECK(y.word < s.words.size());
                before = y.end;
                if (y.phonemes != "\xca\x94") { // a held cl (ッ) is silence
                    ++sounding;
                    const auto vowel = std::span(s.audio).subspan(y.vowel_start, y.vowel_end - y.vowel_start);
                    loud += pun::test::rms(vowel) > level * 0.3 ? 1 : 0;
                }
            }
            // Most vowels sound (devoiced ones, as in です, and some the voice
            // says softly, don't).
            std::printf("  %zu of %zu vowels sounding\n", loud, sounding);
            CHECK(loud >= sounding * 6 / 10);
            // The marks span the speech: the first early, the last late.
            CHECK(static_cast<double>(s.syllables.front().start) / s.sample_rate < 0.5);
            CHECK(static_cast<double>(s.syllables.back().end) > static_cast<double>(s.audio.size()) * 0.8);
            // The durations' marks, by the evenly spread ones.
            REQUIRE(evenly.size() == s.syllables.size());
            double off = 0.0;
            for (std::size_t i = 0; i < evenly.size(); ++i)
                off += std::abs(static_cast<double>(evenly[i].start) - static_cast<double>(s.syllables[i].start));
            std::printf("  marks: durations vs spread evenly, mean %.1f ms apart\n",
                        off / static_cast<double>(evenly.size()) / s.sample_rate * 1000.0);
        }
    }
    pun::speech::set_japanese_dictionary("");
    if (!any)
        SKIP("set PUN_TEST_VOICE_JA or PUN_TEST_VOICE_PLUS to a Japanese voice's .onnx to run this");
#endif
}

// Issue #434, ADR 0454, with the voices (skipped without them): the joined
// syllables are CLASSIC's in number, their marks in order; the vowel is the
// first mora's (after its consonant), a long vowel going on to its end, a
// closing ん or っ after the vowel's end.
TEST_CASE("speech neural: real Japanese voices join N, cl and long vowels, the vowel first", "[speech][neural][japanese]")
{
#if !defined(PUN_TEST_OPENJTALK_DIC)
    SKIP("this build has no test dictionary");
#else
    bool any = false;
    for (const char* variable : {"PUN_TEST_VOICE_JA", "PUN_TEST_VOICE_PLUS"}) {
        const fs::path model = path_from_environment(variable);
        if (model.empty() || !runtime())
            continue;
        any = true;
        CAPTURE(variable);
        REQUIRE(fs::exists(model));
        pun::speech::set_neural_voice_folder(utf8(model.parent_path()));
        pun::speech::set_japanese_dictionary(PUN_TEST_OPENJTALK_DIC);
        const std::string prefix = "neural/" + utf8(model.stem());
        std::string voice;
        for (const auto& v : pun::speech::neural_voices())
            if (voice.empty() && (v.id == prefix || v.id.starts_with(prefix + "/")))
                voice = v.id;
        REQUIRE_FALSE(voice.empty());
        for (const char* text : {"こんにちは", "がっこう", "おねえさん", "ありがとう", "さんぽ", "ちょっと", "ラーメン",
                                 "せんせい", "東京の先生と学校で新聞を読んだ"}) {
            CAPTURE(text);
            const auto classic = pun::speech::speak({text, "ja", 175, "classic"});
            REQUIRE(classic.ok());
            const auto r = pun::speech::speak_neural({text, "ja", 175, voice});
            INFO(r.message);
            REQUIRE(r.ok());
            const pun::speech::Speech& s = r.speech;
            std::printf("%s %s: %zu syllables (CLASSIC %zu):", voice.c_str(), text, s.syllables.size(),
                        classic.speech.syllables.size());
            CHECK(s.syllables.size() == classic.speech.syllables.size());
            std::size_t before = 0;
            for (const auto& y : s.syllables) {
                CAPTURE(y.text, y.phonemes);
                std::printf(" %s [%s] %.0f-%.0f-%.0f-%.0f ms;", y.text.c_str(), y.phonemes.c_str(),
                            static_cast<double>(y.start) / s.sample_rate * 1000.0,
                            static_cast<double>(y.vowel_start) / s.sample_rate * 1000.0,
                            static_cast<double>(y.vowel_end) / s.sample_rate * 1000.0,
                            static_cast<double>(y.end) / s.sample_rate * 1000.0);
                CHECK(y.start >= before);
                CHECK(y.start <= y.vowel_start);
                CHECK(y.vowel_start < y.vowel_end);
                CHECK(y.vowel_end <= y.end);
                CHECK(y.end <= s.audio.size());
                before = y.end;
                const auto has = [&](const char* ipa) { return y.phonemes.find(ipa) != std::string::npos; };
                // A closing ん (ɴ) or っ (ʔ) after a vowel: the vowel ends before it.
                const bool vowel = y.phonemes.find_first_of("aiueo") != std::string::npos || has("\xC9\xAF"); // ɯ
                const bool closed = (has("\xC9\xB4") || has("\xCA\x94")) && vowel;
                if (closed)
                    CHECK(y.vowel_end < y.end);
                // A consonant first: the vowel after it, not on the closing consonant.
                if (closed && std::string_view("aiueo").find(y.phonemes.front()) == std::string_view::npos)
                    CHECK(y.vowel_start > y.start);
            }
            std::printf("\n");
        }
    }
    pun::speech::set_japanese_dictionary("");
    if (!any)
        SKIP("set PUN_TEST_VOICE_JA or PUN_TEST_VOICE_PLUS to a Japanese voice's .onnx to run this");
#endif
}
