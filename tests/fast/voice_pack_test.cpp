// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The VOICES pack (issue #349, #392, #400; ADR 0413, 0415): pack.json's voices
// round trip, a model's and a config's checks, writing, reading and checking
// a pack, installing it into a voices folder (replace, repair, refuse), a pack
// with a missing or damaged model refused, a licence's status (the base
// voice's counting), each voice's status and licence kept beside its model,
// and (with the speech library and its runtime) the voices listed at once
// after an install, with their licences. With PUN_TEST_VOICE (a real Piper
// voice's .onnx; skipped without it): that voice packed, installed, listed
// and speaking. Issue #400: a voice whose file name isn't ASCII built from
// its recipe with the builder, installed and listed. Platform test.

#include "support/temp_path.hpp"

#include <pun/platform/pack_file.hpp>
#include <pun/platform/voice_pack.hpp>

#if PUN_TEST_VOICES_BUILDER
 #include "voices/voices_pack_builder.hpp"
#endif

#if PUN_TEST_SPEECH
 #include <pun/speech/speech.hpp>
#endif

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using pun::platform::PackFile;
using pun::platform::PackVoice;
using pun::platform::VoicePack;
using pun::platform::VoicePackInfo;
namespace pack_reason = pun::platform::pack_reason;
namespace voice_pack_reason = pun::platform::voice_pack_reason;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("voice-pack");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    [[nodiscard]] fs::path operator/(const std::string& name) const { return dir / name; }
};

void write_file(const fs::path& file, const std::string& bytes)
{
    std::ofstream out(file, std::ios::binary);
    out << bytes;
}

std::string read_file(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// The smallest ONNX-shaped model: ir_version 8, a graph of two bytes.
const std::string tiny_model("\x08\x08\x3a\x02\x0a\x00", 6);

const std::string tiny_config = R"({
  "audio": {"sample_rate": 16000, "quality": "low"},
  "espeak": {"voice": "en-us"},
  "inference": {"noise_scale": 0.5, "length_scale": 1.0, "noise_w": 0.7},
  "phoneme_type": "espeak",
  "phoneme_id_map": {"_": [0], "^": [1], "$": [2], " ": [3], "a": [14]},
  "num_symbols": 256,
  "num_speakers": 1,
  "speaker_id_map": {},
  "dataset": "tiny_test"
})";

// A path from UTF-8 (issue #400): not through the ANSI code page on Windows.
fs::path from_utf8(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())); }

// A voice's files in `dir`: <stem>.onnx and <stem>.onnx.json.
fs::path make_voice(const fs::path& dir, const std::string& stem, const std::string& model = tiny_model,
                    const std::string& config = tiny_config)
{
    const fs::path onnx = dir / from_utf8(stem + ".onnx");
    write_file(onnx, model);
    write_file(dir / from_utf8(stem + ".onnx.json"), config);
    return onnx;
}

PackVoice pack_voice(const std::string& stem)
{
    PackVoice v;
    v.model = stem + ".onnx";
    v.licence = "public-domain";
    v.source = "https://example.org/" + stem;
    v.licence_file = stem + ".licence.txt";
    return v;
}

VoicePackInfo info_of(const std::vector<std::string>& stems, const std::string& version = "1.0.0")
{
    VoicePackInfo info;
    info.name = "VOICES";
    info.version = version;
    info.credits = "test voices";
    for (const auto& s : stems) {
        info.voices.push_back(pack_voice(s));
    }
    return info;
}

// A pack of `stems`' tiny voices (made in `sources`) at `path`.
void make_pack(const fs::path& path, const fs::path& sources, const VoicePackInfo& info,
               const std::string& model = tiny_model)
{
    fs::create_directories(sources);
    std::vector<fs::path> models;
    std::vector<pun::platform::PackTextEntry> extras;
    for (const auto& v : info.voices) {
        models.push_back(make_voice(sources, v.model.substr(0, v.model.size() - 5), model));
        extras.push_back({v.licence_file, "Licence: " + v.licence + "\n"});
    }
    extras.push_back({"README.txt", "test"});
    const auto r = VoicePack::write(path, info, models, extras);
    REQUIRE(r.ok);
}

// A zip of these text entries (pack.json among them), for packs the writer
// wouldn't make.
void make_zip(const fs::path& path, const std::vector<std::pair<std::string, std::string>>& entries)
{
    juce::ZipFile::Builder zip;
    for (const auto& [name, text] : entries) {
        zip.addEntry(std::make_unique<juce::MemoryInputStream>(text.data(), text.size(), true), 6,
                     juce::String(name), juce::Time::getCurrentTime());
    }
    std::error_code ec;
    fs::remove(path, ec); // FileOutputStream appends
    juce::FileOutputStream out(juce::File(juce::String(path.wstring().c_str())));
    REQUIRE(out.openedOk());
    REQUIRE(zip.writeToStream(out, nullptr));
}

fs::path path_from_environment(const char* name)
{
#ifdef _MSC_VER
    char* value = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) {
        return {};
    }
    const std::string text(value);
    std::free(value);
    return fs::path(text);
#else
    const char* value = std::getenv(name);
    return value != nullptr ? fs::path(value) : fs::path();
#endif
}

std::string utf8(const fs::path& p)
{
    const auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

} // namespace

TEST_CASE("voice pack: pack.json's voices round trip", "[voice_pack]")
{
    VoicePackInfo info = info_of({"en_US-a-medium", "en_GB-b-low"});
    info.voices[0].name = "A VOICE";
    info.voices[1].licence_file.clear();
    info.licensed_to = "Ana P\xc3\xa9rez";
    const auto r = VoicePack::from_json(VoicePack::to_json(info));
    REQUIRE(r);
    CHECK(*r.pack == info);
    CHECK(r.pack->voices[0].config() == "en_US-a-medium.onnx.json");
    CHECK(VoicePack::installed_folder_name(info) == "voices");
    info.name = "My Voices 2!";
    CHECK(VoicePack::installed_folder_name(info) == "my-voices-2-");
}

TEST_CASE("voice pack: each voice's pitch round trips in pack.json; none, or one out of reason, is none", "[voice_pack]")
{
    // Issue #407: the builder's measure, in Hz to a tenth; the app's HIGH / MID / LOW.
    VoicePackInfo info = info_of({"en_US-a-medium", "en_GB-b-low"});
    info.voices[0].pitch = 212.34;
    const std::string json = VoicePack::to_json(info);
    CHECK(json.find("\"pitch\"") != std::string::npos);
    CHECK(json.find("\"pitch\"", json.find("en_GB-b-low")) == std::string::npos); // not measured: not written
    const auto r = VoicePack::from_json(json);
    REQUIRE(r);
    CHECK(std::abs(r.pack->voices[0].pitch - 212.3) < 1e-9);
    CHECK(r.pack->voices[1].pitch == 0.0);

    const auto pitch_of = [](const std::string& value) {
        std::string broken = VoicePack::to_json(info_of({"a"}));
        broken.insert(broken.find("\"model\""), "\"pitch\": " + value + ", ");
        const auto read = VoicePack::from_json(broken);
        REQUIRE(read); // a bad pitch is no broken pack
        return read.pack->voices[0].pitch;
    };
    CHECK(pitch_of("118") == 118.0);
    CHECK(pitch_of("5") == 0.0);
    CHECK(pitch_of("100000") == 0.0);
    CHECK(pitch_of("\"HIGH\"") == 0.0);
    CHECK(pitch_of("null") == 0.0);
}

TEST_CASE("voice pack: a broken pack.json says why", "[voice_pack]")
{
    const auto reason = [](const std::string& json) { return VoicePack::from_json(json).reason; };
    const auto detail = [](const std::string& json) { return VoicePack::from_json(json).detail; };
    const std::string head = R"({"format": 1, "name": "VOICES", "version": "1.0", )";
    const std::string ok_voice = R"({"model": "a.onnx", "licence": "CC0-1.0", "source": "https://x"})";
    CHECK(VoicePack::from_json(head + R"("voices": [)" + ok_voice + "]}"));
    CHECK(reason("not json") == pack_reason::broken_pack_json);
    CHECK(reason(R"({"format": 2, "name": "V", "version": "1", "voices": []})") == pack_reason::newer_version);
    CHECK(detail(head + R"("voices": []})") == "NO VOICES");
    CHECK(detail(head + R"("sounds": [{"file": "a.punk3sound", "group": "piano"}]})") == "NO VOICES");
    CHECK(detail(head + R"("voices": [{"model": "a.onnx", "source": "https://x"}]})") ==
          "A.ONNX: NO LICENCE OR SOURCE");
    CHECK(detail(head + R"("voices": [{"model": "a.onnx", "licence": "CC0-1.0"}]})") ==
          "A.ONNX: NO LICENCE OR SOURCE");
    for (const char* model : {"../a.onnx", "sub/a.onnx", "a.bin", ".onnx", ".a.onnx", ""}) {
        CAPTURE(model);
        CHECK(detail(head + R"("voices": [{"model": ")" + model + R"(", "licence": "x", "source": "y"}]})") ==
              "A VOICE WITHOUT ITS MODEL");
    }
    CHECK(detail(head + R"("voices": [)" + ok_voice + "," + ok_voice + "]}") == "A.ONNX: LISTED TWICE");
    CHECK(detail(head +
                 R"("voices": [{"model": "a.onnx", "licence": "x", "source": "y", "licence_file": "../l.txt"}]})") ==
          "A.ONNX: A BAD LICENCE FILE NAME");
}

TEST_CASE("voice pack: a model reads as ONNX to its end, a config as a Piper voice's", "[voice_pack]")
{
    CHECK(VoicePack::model_problem(tiny_model).empty());
    CHECK(VoicePack::model_problem("") == "EMPTY");
    CHECK(VoicePack::model_problem(tiny_model.substr(0, 5)) == "CUT SHORT");
    CHECK(VoicePack::model_problem("hello world, not a model") == "NOT AN ONNX MODEL");
    CHECK(VoicePack::model_problem(std::string("\x08\x08", 2)) == "NOT AN ONNX MODEL"); // no graph
    CHECK(VoicePack::model_problem(std::string("\x3a\x7f\x00", 3)) == "CUT SHORT");    // a length past the end

    CHECK(VoicePack::config_problem(tiny_config).empty());
    CHECK(VoicePack::config_problem("{") == "NOT JSON");
    CHECK(VoicePack::config_problem(R"({"phoneme_id_map": {"_": [0], "^": [1], "$": [2]}})") == "NO SAMPLE RATE");
    CHECK(VoicePack::config_problem(R"({"audio": {"sample_rate": 22050}})") == "NO PHONEME ID MAP");
    CHECK(VoicePack::config_problem(R"({"audio": {"sample_rate": 22050}, "phoneme_id_map": {"_": [0], "^": [1]}})") ==
          "NO ^ _ $ IN THE PHONEME ID MAP");
    CHECK(VoicePack::config_problem(
              R"({"audio": {"sample_rate": 22050}, "phoneme_type": "text", "phoneme_id_map": {"_": [0], "^": [1], "$": [2]}})") ==
          "PHONEMES OF ANOTHER KIND");
    // Issue #396: Japanese voices, upstream Piper's and piper-plus's.
    CHECK(VoicePack::config_problem(
              R"({"audio": {"sample_rate": 22050}, "phoneme_type": "japanese", "phoneme_id_map": {"_": [0], "^": [1], "$": [2]}})")
              .empty());
    CHECK(VoicePack::config_problem(
              R"({"audio": {"sample_rate": 22050}, "phoneme_type": "multilingual", "language_id_map": {"ja": 0, "en": 1},
                  "phoneme_id_map": {"_": [0], "^": [1], "$": [2]}})")
              .empty());
    // Issue #398: piper-plus's other languages; the one a pack's copy speaks
    // must be among its languages.
    const char* english_plus = R"({"audio": {"sample_rate": 22050}, "phoneme_type": "multilingual", "language_id_map": {"en": 0},
                  "phoneme_id_map": {"_": [0], "^": [1], "$": [2]}})";
    CHECK(VoicePack::config_problem(english_plus).empty());
    CHECK(VoicePack::config_problem(english_plus, "en").empty());
    CHECK(VoicePack::config_problem(english_plus, "zh") == "NO ZH IN ITS LANGUAGES");
    CHECK(VoicePack::config_problem(
              R"({"audio": {"sample_rate": 22050}, "phoneme_type": "multilingual", "language_id_map": {"ko": 0, "sv": 1},
                  "phoneme_id_map": {"_": [0], "^": [1], "$": [2]}})") == "NO LANGUAGE OF ITS HERE");
    CHECK(VoicePack::config_problem(
              R"({"audio": {"sample_rate": 22050}, "phoneme_type": "multilingual", "phoneme_id_map": {"_": [0], "^": [1], "$": [2]}})") ==
          "NO LANGUAGE OF ITS HERE");
}

TEST_CASE("voice pack: written, read and checked; an instruments pack it isn't", "[voice_pack]")
{
    const TempDir t;
    const fs::path pack = t / "pun-voices-1.0.0.punk3pack";
    const auto info = info_of({"en_US-a-medium", "en_US-b-low"});
    make_pack(pack, t / "src", info);
    CHECK(VoicePack::is_voice_pack(pack));
    const auto read = VoicePack::read(pack);
    REQUIRE(read);
    CHECK(*read.pack == info);
    std::vector<std::size_t> steps;
    const auto checked = VoicePack::check(pack, [&](std::size_t done, std::size_t total) {
        CHECK(total == 2);
        steps.push_back(done);
    });
    REQUIRE(checked);
    CHECK(steps == std::vector<std::size_t>{1, 2});
    // The instruments pack's reader refuses it; the app asks is_voice_pack first.
    CHECK(PackFile::read(pack).reason == pack_reason::broken_pack_json);
    CHECK(PackFile::read(pack).detail == "NO SOUNDS");
    write_file(t / "x.punk3pack", "not a zip");
    CHECK_FALSE(VoicePack::is_voice_pack(t / "x.punk3pack"));
    CHECK(VoicePack::read(t / "x.punk3pack").reason == pack_reason::not_a_pack);
    CHECK(VoicePack::read(t / "gone.punk3pack").reason == pack_reason::not_found);
}

TEST_CASE("voice pack: installed into the voices folder, its own folder", "[voice_pack]")
{
    const TempDir t;
    const fs::path pack = t / "download (1).punk3pack";
    const fs::path voices = t / "voices";
    make_pack(pack, t / "src", info_of({"en_US-a-medium", "en_US-b-low"}));
    std::size_t last = 0;
    const auto r = pun::platform::install_voice_pack(pack, voices, [&](std::size_t done, std::size_t) { last = done; });
    REQUIRE(r.ok);
    CHECK(last == 2);
    REQUIRE(r.installed);
    CHECK(r.installed->folder == voices / "voices");
    for (const char* file : {"en_US-a-medium.onnx", "en_US-a-medium.onnx.json", "en_US-a-medium.licence.txt",
                             "en_US-b-low.onnx", "en_US-b-low.onnx.json", "pack.json", "README.txt"}) {
        CAPTURE(file);
        CHECK(fs::is_regular_file(voices / "voices" / file));
    }
    CHECK(read_file(voices / "voices" / "en_US-a-medium.onnx") == tiny_model);
    CHECK(read_file(voices / "voices" / "en_US-a-medium.onnx.json") == tiny_config);
    CHECK(fs::exists(pack)); // the download stays
    // Nothing else in the voices folder: no .tmp, no .old, no .part.
    std::vector<fs::path> entries(fs::directory_iterator(voices), fs::directory_iterator{});
    CHECK(entries.size() == 1);
    for (const auto& e : fs::directory_iterator(voices / "voices")) {
        CHECK(e.path().extension() != ".part");
    }
    const auto listed = pun::platform::installed_voice_packs(voices);
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].info.name == "VOICES");
    CHECK(listed[0].info.voices.size() == 2);
}

TEST_CASE("voice pack: a newer version replaces, the same repairs, an older is refused", "[voice_pack]")
{
    const TempDir t;
    const fs::path voices = t / "voices";
    const fs::path v1 = t / "v1.punk3pack";
    const fs::path v2 = t / "v2.punk3pack";
    make_pack(v1, t / "src1", info_of({"en_US-a-medium"}, "1.0.0"));
    make_pack(v2, t / "src2", info_of({"en_US-c-high"}, "1.2"));
    REQUIRE(pun::platform::install_voice_pack(v1, voices));
    const auto newer = pun::platform::install_voice_pack(v2, voices);
    REQUIRE(newer.ok);
    CHECK(newer.replaced.size() == 1);
    CHECK_FALSE(fs::exists(voices / "voices" / "en_US-a-medium.onnx"));
    CHECK(fs::exists(voices / "voices" / "en_US-c-high.onnx"));

    const auto older = pun::platform::install_voice_pack(v1, voices);
    CHECK_FALSE(older.ok);
    CHECK(older.reason == pack_reason::newer_installed);
    CHECK(older.detail == "1.2");
    CHECK(fs::exists(voices / "voices" / "en_US-c-high.onnx"));

    fs::remove(voices / "voices" / "en_US-c-high.onnx"); // damaged by hand: install it again
    REQUIRE(pun::platform::install_voice_pack(v2, voices).ok);
    CHECK(fs::exists(voices / "voices" / "en_US-c-high.onnx"));
    std::vector<fs::path> entries(fs::directory_iterator(voices), fs::directory_iterator{});
    CHECK(entries.size() == 1);
}

TEST_CASE("voice pack: a missing or damaged model is refused, the folder left as it was", "[voice_pack]")
{
    const TempDir t;
    const fs::path voices = t / "voices";
    // A model cut short.
    const fs::path cut = t / "cut.punk3pack";
    make_pack(cut, t / "src", info_of({"en_US-a-medium"}), tiny_model.substr(0, 5));
    auto r = pun::platform::install_voice_pack(cut, voices);
    CHECK_FALSE(r.ok);
    CHECK(r.reason == voice_pack_reason::bad_voice);
    CHECK(r.detail == "EN_US-A-MEDIUM.ONNX: CUT SHORT");
    CHECK_FALSE(fs::exists(voices));
    // Not a model at all.
    const fs::path text = t / "text.punk3pack";
    make_pack(text, t / "src-text", info_of({"en_US-a-medium"}), "lorem ipsum, no model");
    r = pun::platform::install_voice_pack(text, voices);
    CHECK(r.reason == voice_pack_reason::bad_voice);
    CHECK(r.detail == "EN_US-A-MEDIUM.ONNX: NOT AN ONNX MODEL");
    // The model listed, not in the zip.
    const auto info = info_of({"en_US-a-medium"});
    const fs::path missing = t / "missing.punk3pack";
    make_zip(missing, {{"pack.json", VoicePack::to_json(info)},
                       {"en_US-a-medium.onnx.json", tiny_config},
                       {"en_US-a-medium.licence.txt", "x"}});
    r = pun::platform::install_voice_pack(missing, voices);
    CHECK(r.reason == voice_pack_reason::missing_voice);
    CHECK(r.detail == "EN_US-A-MEDIUM.ONNX");
    // Its config missing, or not a voice's.
    make_zip(missing, {{"pack.json", VoicePack::to_json(info)},
                       {"en_US-a-medium.onnx", tiny_model},
                       {"en_US-a-medium.licence.txt", "x"}});
    CHECK(pun::platform::install_voice_pack(missing, voices).detail == "EN_US-A-MEDIUM.ONNX.JSON");
    make_zip(missing, {{"pack.json", VoicePack::to_json(info)},
                       {"en_US-a-medium.onnx", tiny_model},
                       {"en_US-a-medium.onnx.json", "{}"},
                       {"en_US-a-medium.licence.txt", "x"}});
    r = pun::platform::install_voice_pack(missing, voices);
    CHECK(r.reason == voice_pack_reason::bad_voice);
    CHECK(r.detail == "EN_US-A-MEDIUM.ONNX.JSON: NO SAMPLE RATE");
    CHECK_FALSE(fs::exists(voices));

    // Refused over an installed pack: the installed one stays whole.
    const fs::path good = t / "good.punk3pack";
    make_pack(good, t / "src-good", info_of({"en_US-a-medium"}));
    REQUIRE(pun::platform::install_voice_pack(good, voices).ok);
    CHECK_FALSE(pun::platform::install_voice_pack(cut, voices).ok);
    CHECK(read_file(voices / "voices" / "en_US-a-medium.onnx") == tiny_model);
}

TEST_CASE("voice pack: a licence's status, the base voice's when more restrictive", "[voice_pack]")
{
    using pun::platform::voice_licence_status;
    using S = pun::platform::VoiceLicenceStatus;
    const std::vector<std::pair<const char*, S>> ids{
        {"public-domain", S::free},
        {"CC0-1.0", S::free},
        {"MIT", S::free},
        {"Apache-2.0", S::free},
        {"Unlicense", S::free},
        {"cc0-1.0", S::free}, // case ignored
        {"CC-BY-4.0", S::credit},
        {"CC-BY-SA-4.0", S::credit},
        {"CC-BY-SA-3.0", S::credit},
        {"GPL-3.0-or-later", S::credit},
        {"AGPL-3.0-only", S::credit},
        {"IIT-Madras", S::credit},
        {"custom-jenny-dioco", S::credit},
        {"LicenseRef-cmu-arctic", S::credit},
        {"CC-BY-NC-4.0", S::non_commercial},
        {"CC-BY-NC-SA-4.0", S::non_commercial},
        {"CC-BY-NC-ND-3.0", S::non_commercial},
        {"blizzard-2013-research", S::research}, // lessac's
        {"research-only", S::research},
        {"all-rights-reserved", S::reserved},
        {"ARR", S::reserved},
        {"", S::unknown},
        {"unknown", S::unknown},
        {"undocumented", S::unknown},
        {"see-url", S::unknown},
        {"see https://example.org/licence", S::unknown},
        {"https://example.org/licence", S::unknown},
        {"something-else", S::unknown},
    };
    for (const auto& [id, status] : ids) {
        CAPTURE(id);
        CHECK(voice_licence_status(id) == status);
        CHECK(voice_licence_status(id, "") == status); // trained from scratch
        CHECK(voice_licence_status(id, "CC0-1.0") == status); // a free base adds nothing
    }
    // The more restrictive of the two.
    CHECK(voice_licence_status("CC0-1.0", "blizzard-2013-research") == S::research); // fine-tuned from lessac
    CHECK(voice_licence_status("CC-BY-4.0", "CC-BY-NC-SA-4.0") == S::non_commercial);
    CHECK(voice_licence_status("CC-BY-NC-4.0", "CC-BY-4.0") == S::non_commercial);
    CHECK(voice_licence_status("CC-BY-NC-4.0", "unknown") == S::unknown);
    CHECK(voice_licence_status("CC0-1.0", "all-rights-reserved") == S::reserved);
    CHECK(voice_licence_status("all-rights-reserved", "unknown") == S::reserved);
    // Names, both ways.
    for (const S s : {S::free, S::credit, S::non_commercial, S::research, S::unknown, S::reserved}) {
        const auto name = pun::platform::voice_licence_status_name(s);
        CAPTURE(name);
        CHECK(pun::platform::voice_licence_status_from_name(name) == s);
    }
    CHECK(pun::platform::voice_licence_status_name(S::non_commercial) == "NC");
    CHECK_FALSE(pun::platform::voice_licence_status_from_name("nc"));
    CHECK_FALSE(pun::platform::voice_licence_status_from_name(""));
}

TEST_CASE("voice pack: pack.json carries each voice's licence status", "[voice_pack]")
{
    VoicePackInfo info = info_of({"en_US-a-medium", "en_US-b-low"});
    info.voices[0].status = "NC";
    const auto r = VoicePack::from_json(VoicePack::to_json(info));
    REQUIRE(r);
    CHECK(r.pack->voices[0].status == "NC");
    CHECK(r.pack->voices[1].status.empty()); // an older pack's: none
    const std::string head = R"({"format": 1, "name": "VOICES", "version": "1.0", )";
    CHECK(VoicePack::from_json(head + R"("voices": [{"model": "a.onnx", "licence": "x", "source": "y", "status": "MAYBE"}]})")
              .detail == "A.ONNX: A BAD LICENCE STATUS");
}

TEST_CASE("voice pack: each voice's licence status and id kept beside its model at install", "[voice_pack]")
{
    const TempDir t;
    const fs::path pack = t / "p.punk3pack";
    const fs::path voices = t / "voices";
    auto info = info_of({"en_US-a-medium", "en_US-b-low", "en_US-c-low"});
    info.voices[0].status = "FREE";
    info.voices[1].licence = "CC0-1.0";
    info.voices[1].status = "RESEARCH"; // the builder's, from its base: kept as it says
    info.voices[2].licence = "CC-BY-NC-SA-4.0"; // no status: worked out from the licence
    make_pack(pack, t / "src", info);
    REQUIRE(pun::platform::install_voice_pack(pack, voices).ok);
    const fs::path folder = voices / "voices";
    CHECK(read_file(folder / "en_US-a-medium.onnx.licence") == "FREE\npublic-domain\n");
    CHECK(read_file(folder / "en_US-b-low.onnx.licence") == "RESEARCH\nCC0-1.0\n");
    CHECK(read_file(folder / "en_US-c-low.onnx.licence") == "NC\nCC-BY-NC-SA-4.0\n");
    // A repair writes them again.
    fs::remove(folder / "en_US-b-low.onnx.licence");
    REQUIRE(pun::platform::install_voice_pack(pack, voices).ok);
    CHECK(read_file(folder / "en_US-b-low.onnx.licence") == "RESEARCH\nCC0-1.0\n");
}

// Issue #398, ADR 0418: a piper-plus voice in a language pack names the
// language its copy speaks.
const std::string plus_config = R"({
  "audio": {"sample_rate": 22050, "quality": "experimental"},
  "phoneme_type": "multilingual",
  "phoneme_id_map": {"_": [0], "^": [1], "$": [2], "a": [10]},
  "num_speakers": 1,
  "num_languages": 6,
  "language_id_map": {"ja": 0, "en": 1, "zh": 2, "es": 3, "fr": 4, "pt": 5},
  "dataset": "piper"
})";

TEST_CASE("voice pack: a piper-plus voice's language round trips, is checked, and is kept beside its model",
          "[voice_pack]")
{
    auto info = info_of({"tsukuyomi"});
    info.voices[0].language = "en";
    auto r = VoicePack::from_json(VoicePack::to_json(info));
    REQUIRE(r);
    CHECK(r.pack->voices[0].language == "en");
    const std::string head = R"({"format": 1, "name": "VOICES", "version": "1.0", "voices": [)";
    CHECK(VoicePack::from_json(head + R"({"model": "a.onnx", "licence": "x", "source": "y", "language": "ko"}]})").detail ==
          "A.ONNX: A LANGUAGE NOT HERE");

    const TempDir t;
    const fs::path sources = t / "src";
    fs::create_directories(sources);
    const fs::path model = make_voice(sources, "tsukuyomi", tiny_model, plus_config);
    const fs::path pack = t / "english.punk3pack";
    info.name = "VOICES ENGLISH";
    REQUIRE(VoicePack::write(pack, info, {model}, {{"tsukuyomi.licence.txt", "Licence\n"}}).ok);
    const fs::path voices = t / "voices";
    REQUIRE(pun::platform::install_voice_pack(pack, voices).ok);
    CHECK(read_file(voices / "voices-english" / "tsukuyomi.onnx.language") == "en\n");

    // A language the voice doesn't speak: damaged.
    std::string korean_only = plus_config;
    korean_only.replace(korean_only.find("\"en\": 1"), 7, "\"ko\": 1");
    make_voice(sources, "tsukuyomi", tiny_model, korean_only);
    const fs::path bad = t / "bad.punk3pack";
    REQUIRE(VoicePack::write(bad, info, {model}, {{"tsukuyomi.licence.txt", "Licence\n"}}).ok);
    r = VoicePack::check(bad);
    CHECK(r.reason == pun::platform::voice_pack_reason::bad_voice);
    CHECK(r.detail == "TSUKUYOMI.ONNX.JSON: NO EN IN ITS LANGUAGES");

#if PUN_TEST_SPEECH && defined(PUN_TEST_NEURAL_RUNTIME)
    // Listed once, in its language: "Tsukuyomi (EN)".
    std::string error;
    REQUIRE(pun::speech::load_neural_runtime(PUN_TEST_NEURAL_RUNTIME, &error));
    pun::speech::set_neural_voice_folder(utf8(voices));
    const auto listed = pun::speech::neural_voices();
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].id == "neural/tsukuyomi-en");
    CHECK(listed[0].name == "Tsukuyomi (EN)");
    CHECK(listed[0].unavailable == "NEEDS ENGLISH DATA");
    pun::speech::set_neural_voice_folder("");
#endif
}

#if PUN_TEST_SPEECH && defined(PUN_TEST_NEURAL_RUNTIME)
TEST_CASE("voice pack: its voices are listed at once after the install", "[voice_pack]")
{
    std::string error;
    REQUIRE(pun::speech::load_neural_runtime(PUN_TEST_NEURAL_RUNTIME, &error));
    const TempDir t;
    const fs::path voices = t / "voices";
    pun::speech::set_neural_voice_folder(utf8(voices)); // as the app does when it starts
    CHECK(pun::speech::neural_voices().empty());
    const fs::path pack = t / "p.punk3pack";
    auto info = info_of({"en_US-a-medium", "en_US-b-low"});
    info.voices[1].licence = "CC-BY-NC-4.0";
    make_pack(pack, t / "src", info);
    REQUIRE(pun::platform::install_voice_pack(pack, voices).ok);
    make_voice(voices, "en_US-hand-low"); // copied in by hand: .onnx and .onnx.json only
    const auto listed = pun::speech::neural_voices(); // no restart
    REQUIRE(listed.size() == 3);
    const auto licence_of = [&listed](const std::string& id) {
        const auto v = std::find_if(listed.begin(), listed.end(), [&id](const pun::speech::Voice& w) { return w.id == id; });
        return v != listed.end() ? v->licence_status + " " + v->licence : std::string("(not listed)");
    };
    CHECK(listed[0].language == "en-us");
    // Issue #392: each voice's status and licence read from beside its model;
    // none by hand.
    CHECK(licence_of("neural/en_US-a-medium") == "FREE public-domain");
    CHECK(licence_of("neural/en_US-b-low") == "NC CC-BY-NC-4.0");
    CHECK(licence_of("neural/en_US-hand-low") == " ");
}
#endif

#if PUN_TEST_SPEECH
TEST_CASE("voice pack: a real voice packed, installed, listed and speaking", "[voice_pack]")
{
    const fs::path model = path_from_environment("PUN_TEST_VOICE");
    if (model.empty()) {
        SKIP("set PUN_TEST_VOICE to a Piper voice's .onnx to run this");
    }
 #ifndef PUN_TEST_NEURAL_RUNTIME
    SKIP("no ONNX Runtime in this build");
 #else
    REQUIRE(fs::is_regular_file(model));
    std::string error;
    REQUIRE(pun::speech::load_neural_runtime(PUN_TEST_NEURAL_RUNTIME, &error));
    const TempDir t;
    const auto stem = model.stem().string();
    VoicePackInfo info = info_of({stem});
    const fs::path pack = t / "real.punk3pack";
    REQUIRE(VoicePack::write(pack, info, {model}, {{stem + ".licence.txt", "test only"}}).ok);
    const fs::path voices = t / "voices";
    pun::speech::set_neural_voice_folder(utf8(voices));
    REQUIRE(pun::platform::install_voice_pack(pack, voices).ok);
    CHECK(fs::file_size(voices / "voices" / (stem + ".onnx")) == fs::file_size(model));
    const auto listed = pun::speech::neural_voices();
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].id == "neural/" + stem);
    CHECK(listed[0].licence_status == "FREE"); // beside its model (issue #392)
    CHECK(listed[0].licence == "public-domain");
    pun::speech::Request request;
    request.text = "Hello there.";
    request.voice = listed[0].id;
    const auto r = pun::speech::speak(request);
    INFO(r.message);
    REQUIRE(r.ok());
    CHECK(r.speech.audio.size() > static_cast<std::size_t>(r.speech.sample_rate * 0.3));
    CHECK(r.speech.syllables.size() >= 3);
 #endif
}
#endif

// ---- data folders (issue #395, ADR 0417) ---------------------------------------

namespace {

pun::platform::PackData dictionary_data()
{
    pun::platform::PackData d;
    d.folder = "openjtalk-dic";
    d.licence = "BSD-3-Clause";
    d.source = "https://example.org/dic";
    d.licence_file = "openjtalk-dic.licence.txt";
    return d;
}

// A pack of one tiny voice and a data folder of `files` (made in `sources`).
void make_data_pack(const fs::path& path, const fs::path& sources, const std::string& version,
                    const std::vector<std::pair<std::string, std::string>>& files)
{
    VoicePackInfo info = info_of({"ja_JP-a-medium"}, version);
    info.name = "VOICES JAPANESE";
    info.data.push_back(dictionary_data());
    const fs::path dic = sources / "dic";
    fs::create_directories(dic);
    for (const auto& [name, bytes] : files) {
        write_file(dic / name, bytes);
    }
    std::vector<pun::platform::PackTextEntry> extras{{"ja_JP-a-medium.licence.txt", "Licence\n"},
                                                     {"openjtalk-dic.licence.txt", "BSD\n"}};
    const auto r = VoicePack::write(path, info, {make_voice(sources, "ja_JP-a-medium")}, extras, {dic});
    REQUIRE(r.ok);
}

} // namespace

TEST_CASE("voice pack: data folders round trip in pack.json, bad ones refused", "[voice_pack]")
{
    VoicePackInfo info = info_of({"ja_JP-a-medium"});
    info.data.push_back(dictionary_data());
    info.data.push_back(dictionary_data());
    info.data[1].folder = "more-data_2";
    info.data[1].licence_file.clear();
    const auto r = VoicePack::from_json(VoicePack::to_json(info));
    REQUIRE(r);
    CHECK(*r.pack == info);
    // A pack without data reads as before.
    CHECK(VoicePack::from_json(VoicePack::to_json(info_of({"a"}))).pack->data.empty());

    const auto detail = [](const std::string& data) {
        return VoicePack::from_json(R"({"format": 1, "name": "VOICES", "version": "1.0", "voices": [)"
                                    R"({"model": "a.onnx", "licence": "CC0-1.0", "source": "https://x"}], "data": )" +
                                    data + "}")
            .detail;
    };
    CHECK(detail(R"([{"folder": "openjtalk-dic", "licence": "BSD-3-Clause", "source": "https://x"}])").empty());
    CHECK(detail(R"("openjtalk-dic")") == "A BAD DATA LIST");
    for (const char* bad : {"", "OpenJTalk", "../dic", "a/b", ".dic", "dic.tmp", "dic.old", "voices"}) {
        CAPTURE(bad);
        CHECK(detail(std::string(R"([{"folder": ")") + bad + R"(", "licence": "BSD", "source": "https://x"}])") ==
              "A BAD DATA FOLDER NAME");
    }
    CHECK(detail(R"([{"folder": "dic", "source": "https://x"}])") == "DIC: NO LICENCE OR SOURCE");
    CHECK(detail(R"([{"folder": "dic", "licence": "BSD", "source": "https://x", "licence_file": "a/b.txt"}])") ==
          "DIC: A BAD LICENCE FILE NAME");
    CHECK(detail(R"([{"folder": "dic", "licence": "BSD", "source": "x"}, {"folder": "dic", "licence": "BSD", "source": "x"}])") ==
          "DIC: LISTED TWICE");
}

TEST_CASE("voice pack: a data folder installed beside the voices, replaced and repaired", "[voice_pack]")
{
    const TempDir t;
    const fs::path voices = t / "voices";
    const fs::path v1 = t / "v1.punk3pack";
    const fs::path v2 = t / "v2.punk3pack";
    make_data_pack(v1, t / "src1", "1.0.0", {{"sys.dic", "dictionary 1"}, {"char.bin", "chars"}, {"COPYING", "BSD"}});
    make_data_pack(v2, t / "src2", "1.1.0", {{"sys.dic", "dictionary 2"}, {"unk.dic", "unknown"}});

    const auto read = VoicePack::read(v1);
    REQUIRE(read);
    REQUIRE(read.pack->data.size() == 1);
    CHECK(read.pack->data[0] == dictionary_data());

    const auto first = pun::platform::install_voice_pack(v1, voices);
    REQUIRE(first.ok);
    CHECK(first.replaced.empty());
    const fs::path dic = voices / "openjtalk-dic";
    CHECK(read_file(dic / "sys.dic") == "dictionary 1");
    CHECK(read_file(dic / "char.bin") == "chars");
    CHECK(read_file(dic / "COPYING") == "BSD");
    CHECK(fs::is_regular_file(voices / "voices-japanese" / "ja_JP-a-medium.onnx"));
    CHECK(read_file(voices / "voices-japanese" / "openjtalk-dic.licence.txt") == "BSD\n");
    CHECK_FALSE(fs::exists(voices / "voices-japanese" / "openjtalk-dic"));
    // The data folder isn't a pack.
    REQUIRE(pun::platform::installed_voice_packs(voices).size() == 1);

    // A newer version replaces it: its files, not the older's.
    const auto newer = pun::platform::install_voice_pack(v2, voices);
    REQUIRE(newer.ok);
    CHECK(std::find(newer.replaced.begin(), newer.replaced.end(), dic) != newer.replaced.end());
    CHECK(read_file(dic / "sys.dic") == "dictionary 2");
    CHECK(read_file(dic / "unk.dic") == "unknown");
    CHECK_FALSE(fs::exists(dic / "char.bin"));

    // Damaged by hand: the same version repairs it; an older one is refused
    // and leaves it alone.
    fs::remove(dic / "unk.dic");
    write_file(dic / "sys.dic", "damaged");
    REQUIRE(pun::platform::install_voice_pack(v2, voices).ok);
    CHECK(read_file(dic / "sys.dic") == "dictionary 2");
    CHECK(read_file(dic / "unk.dic") == "unknown");
    CHECK_FALSE(pun::platform::install_voice_pack(v1, voices).ok);
    CHECK(read_file(dic / "sys.dic") == "dictionary 2");

    // Nothing else beside them: no .tmp, no .old.
    std::vector<fs::path> entries(fs::directory_iterator(voices), fs::directory_iterator{});
    CHECK(entries.size() == 2);
}

TEST_CASE("voice pack: a data folder in use is let go of while it is replaced, and taken again", "[voice_pack]")
{
    // Issue #396: MeCab keeps the dictionary's files open, and Windows can't
    // move a folder whose files are open. Here a file held open stands in for it.
    const TempDir t;
    const fs::path voices = t / "voices";
    const fs::path v1 = t / "v1.punk3pack";
    const fs::path v2 = t / "v2.punk3pack";
    make_data_pack(v1, t / "src1", "1.0.0", {{"sys.dic", "dictionary 1"}});
    make_data_pack(v2, t / "src2", "1.1.0", {{"sys.dic", "dictionary 2"}});
    REQUIRE(pun::platform::install_voice_pack(v1, voices).ok); // nothing in use: no hooks needed
    const fs::path dic = voices / "openjtalk-dic";

    auto held = std::make_unique<std::ifstream>(dic / "sys.dic", std::ios::binary);
    REQUIRE(held->is_open());
    std::vector<std::string> calls;
    pun::platform::DataFolderUse use;
    use.let_go = [&] {
        calls.emplace_back("let go");
        held.reset();
    };
    use.take_again = [&] {
        calls.emplace_back("take again: " + read_file(dic / "sys.dic"));
        held = std::make_unique<std::ifstream>(dic / "sys.dic", std::ios::binary);
    };
#ifdef _WIN32
    // Without letting go: the folder can't be replaced, and stays as it was.
    const auto refused = pun::platform::install_voice_pack(v2, voices);
    CHECK_FALSE(refused.ok);
    CHECK(refused.reason == "CAN'T WRITE THE FILE");
    CHECK(read_file(dic / "sys.dic") == "dictionary 1");
#endif
    const auto r = pun::platform::install_voice_pack(v2, voices, {}, use);
    CHECK(r.ok);
    CHECK(calls == std::vector<std::string>{"let go", "take again: dictionary 2"});
    CHECK(held != nullptr);
    held.reset();

    // A refused install (an older version) lets go of nothing, and a pack
    // without data calls neither.
    calls.clear();
    CHECK_FALSE(pun::platform::install_voice_pack(v1, voices, {}, use).ok);
    CHECK(calls.empty());
    const fs::path plain = t / "plain.punk3pack";
    make_pack(plain, t / "src3", info_of({"en_US-a-medium"}));
    CHECK(pun::platform::install_voice_pack(plain, voices, {}, use).ok);
    CHECK(calls.empty());
}

TEST_CASE("voice pack: a data folder without its files is refused", "[voice_pack]")
{
    const TempDir t;
    const std::string json =
        R"({"format": 1, "name": "VOICES", "version": "1.0", "voices": [{"model": "a.onnx", "licence": "CC0-1.0", )"
        R"("source": "https://x"}], "data": [{"folder": "dic", "licence": "BSD", "source": "https://x"}]})";
    const fs::path empty = t / "empty.punk3pack";
    make_zip(empty, {{"pack.json", json}, {"a.onnx", tiny_model}, {"a.onnx.json", tiny_config}, {"dic", "not a folder"}});
    const auto r = VoicePack::read(empty);
    CHECK(r.reason == voice_pack_reason::missing_voice);
    CHECK(r.detail == "DIC/");
    const fs::path ok = t / "ok.punk3pack";
    make_zip(ok, {{"pack.json", json}, {"a.onnx", tiny_model}, {"a.onnx.json", tiny_config}, {"dic/sys.dic", "x"}});
    CHECK(VoicePack::read(ok));
    // The writer refuses a data folder that holds a folder, or none at all.
    const fs::path src = t / "src";
    fs::create_directories(src / "dic" / "sub");
    VoicePackInfo info = info_of({"a"});
    info.data.push_back(dictionary_data());
    const auto model = make_voice(src, "a");
    CHECK_FALSE(VoicePack::write(t / "w.punk3pack", info, {model}, {}, {src / "dic"}).ok);
    CHECK_FALSE(VoicePack::write(t / "w.punk3pack", info, {model}, {}, {}).ok);
}

#if PUN_TEST_VOICES_BUILDER
// Issue #400: a voice whose file name isn't ASCII ("pt_PT-tugão-medium"), its
// model card's too, in folders whose names aren't either: the builder finds
// them from its recipe (UTF-8), the pack installs, and the voice is listed by
// its own name.
TEST_CASE("voice pack: a voice with a non-ASCII file name built from its recipe then installed and listed", "[voice_pack]")
{
    const TempDir t;
    const std::string stem = "pt_PT-tug\xC3\xA3o-medium";             // tugão
    const fs::path sources = t.dir / from_utf8("fontes-a\xC3\xA7\xC3\xA3o"); // fontes-ação
    const fs::path out = t.dir / from_utf8("sa\xC3\xAD" "da");               // saída
    const fs::path voices = t.dir / from_utf8("vozes-\xE5\xA3\xB0");         // vozes-声
    fs::create_directories(sources);
    std::string config = tiny_config;
    config.replace(config.find("tiny_test"), 9, "piper"); // its name from its file name
    make_voice(sources, stem, tiny_model, config);
    write_file(sources / from_utf8("cart\xC3\xA3o.md"), "Model card: tug\xC3\xA3o\n");
    write_file(sources / "pack.json", R"({"name": "VOICES PT", "version": "1.0.0", "credits": "test", "readme": "test",
        "voices": [{"model": ")" + stem + R"(.onnx", "dataset": "test", "licence": "CC0-1.0",
                    "licence_url": "https://example.org/cc0", "base": "none",
                    "source": "https://example.org/tugão", "model_card": "cartão.md",
                    "credit": "Tugão (c) test", "attribution": "Tugão (c) test, with its long terms."}]})");

    std::ostringstream report;
    std::ostringstream err;
    const int built = pun::tools::make_voices_pack(
        {"--recipes", utf8(sources), "--sources", utf8(sources), "--out", utf8(out)}, report, err);
    INFO(err.str());
    REQUIRE(built == 0);
    CHECK(report.str().find(stem + ".onnx") != std::string::npos);
    const fs::path pack = out / "pun-voices-pt-1.0.0.punk3pack";
    const auto checked = VoicePack::check(pack);
    REQUIRE(checked);
    REQUIRE(checked.pack->voices.size() == 1);
    CHECK(checked.pack->voices[0].model == stem + ".onnx");
    CHECK(checked.pack->voices[0].licence_file == stem + ".licence.txt");

    const auto installed = pun::platform::install_voice_pack(pack, voices);
    INFO(installed.reason + " " + installed.detail);
    REQUIRE(installed.ok);
    const fs::path folder = voices / VoicePack::installed_folder_name(*checked.pack);
    CHECK(read_file(folder / from_utf8(stem + ".onnx")) == tiny_model);
    CHECK(read_file(folder / from_utf8(stem + ".onnx.json")) == config);
    CHECK(read_file(folder / from_utf8(stem + ".onnx.licence")) == "FREE\nCC0-1.0\n");
    CHECK(read_file(folder / from_utf8(stem + ".licence.txt")).find("Model card: tug\xC3\xA3o") != std::string::npos);
    // The short credit line comes before the long attribution (issue #404).
    const std::string licence_text = read_file(folder / from_utf8(stem + ".licence.txt"));
    const auto credit_at = licence_text.find("Credit:      Tug\xC3\xA3o (c) test\n");
    REQUIRE(credit_at != std::string::npos);
    CHECK(credit_at < licence_text.find("Attribution: Tug\xC3\xA3o (c) test, with its long terms."));
    const auto packs = pun::platform::installed_voice_packs(voices);
    REQUIRE(packs.size() == 1);
    CHECK(packs[0].folder == folder);
    CHECK(packs[0].info.voices[0].model == stem + ".onnx");

 #if PUN_TEST_SPEECH && defined(PUN_TEST_NEURAL_RUNTIME)
    std::string error;
    REQUIRE(pun::speech::load_neural_runtime(PUN_TEST_NEURAL_RUNTIME, &error));
    pun::speech::set_neural_voice_folder(utf8(voices));
    const auto listed = pun::speech::neural_voices();
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].id == "neural/" + stem);
    CHECK(listed[0].name == "Tug\xC3\xA3o");
    CHECK(listed[0].licence_status == "FREE");
    CHECK(listed[0].licence == "CC0-1.0");
 #endif
}
#endif

#if PUN_TEST_VOICES_BUILDER
// Issue #407: the builder writes each voice's pitch as its measure gives it
// (the tool's speaks the voice; this one makes it up), with the language its
// recipe names; one it can't measure, and every one with --no-pitch, none.
TEST_CASE("voice pack: the builder writes each voice's measured pitch into pack.json", "[voice_pack]")
{
    const TempDir t;
    const fs::path sources = t / "sources";
    fs::create_directories(sources);
    make_voice(sources, "en_US-low-medium");
    make_voice(sources, "en_US-whisper-medium");
    write_file(sources / "pack.json", R"({"name": "VOICES PITCH", "version": "1.0.0", "credits": "test", "readme": "test",
        "voices": [{"model": "en_US-low-medium.onnx", "licence": "CC0-1.0", "base": "none", "language": "en",
                    "source": "https://example.org/low"},
                   {"model": "en_US-whisper-medium.onnx", "licence": "CC0-1.0", "base": "none",
                    "source": "https://example.org/whisper"}]})");
    std::vector<std::pair<std::string, std::string>> asked;
    const pun::tools::PitchMeasure measure = [&](const fs::path& model, const std::string& language) {
        asked.emplace_back(utf8(model.filename()), language);
        return model.filename() == "en_US-low-medium.onnx" ? 118.04 : 0.0;
    };
    const auto build = [&](const fs::path& out, std::vector<std::string> extra) {
        std::vector<std::string> args{"--recipes", utf8(sources), "--sources", utf8(sources), "--out", utf8(out)};
        args.insert(args.end(), extra.begin(), extra.end());
        std::ostringstream report;
        std::ostringstream err;
        const int built = pun::tools::make_voices_pack(args, report, err, measure);
        INFO(err.str());
        REQUIRE(built == 0);
        const auto checked = VoicePack::check(out / "pun-voices-pitch-1.0.0.punk3pack");
        REQUIRE(checked);
        REQUIRE(checked.pack->voices.size() == 2);
        return std::make_pair(*checked.pack, report.str());
    };

    const auto [measured, report] = build(t / "out", {});
    CHECK(std::abs(measured.voices[0].pitch - 118.0) < 1e-9);
    CHECK(measured.voices[1].pitch == 0.0);
    CHECK(report.find("en_US-low-medium.onnx") != std::string::npos);
    CHECK(report.find("pitch 118.0 Hz") != std::string::npos);
    CHECK(report.find("pitch NOT MEASURED") != std::string::npos);
    CHECK(asked == std::vector<std::pair<std::string, std::string>>{{"en_US-low-medium.onnx", "en"},
                                                                     {"en_US-whisper-medium.onnx", ""}});

    asked.clear();
    const auto [unmeasured, plain_report] = build(t / "out-no-pitch", {"--no-pitch"});
    CHECK(asked.empty());
    CHECK(unmeasured.voices[0].pitch == 0.0);
    CHECK(plain_report.find("  pitch ") == std::string::npos);
}
#endif

// ---- removing a pack (issue #426, ADR 0451) ----------------------------------------

namespace {

// A pack named `name` of one tiny voice and the dictionary's data folder.
void make_named_data_pack(const fs::path& path, const fs::path& sources, const std::string& name,
                          const std::string& stem)
{
    VoicePackInfo info = info_of({stem});
    info.name = name;
    info.data.push_back(dictionary_data());
    const fs::path dic = sources / "dic";
    fs::create_directories(dic);
    write_file(dic / "sys.dic", "dictionary of " + name);
    std::vector<pun::platform::PackTextEntry> extras{{stem + ".licence.txt", "Licence\n"},
                                                     {"openjtalk-dic.licence.txt", "BSD\n"}};
    REQUIRE(VoicePack::write(path, info, {make_voice(sources, stem)}, extras, {dic}).ok);
}

} // namespace

TEST_CASE("voice pack: removed to the trash, else deleted; a shared data folder kept while another pack has it",
          "[voice_pack]")
{
    const TempDir t;
    const fs::path voices = t / "voices";
    const fs::path trash_can = t / "trash"; // never the system's recycle bin in a test
    make_named_data_pack(t / "ja.punk3pack", t / "src-ja", "VOICES JAPANESE", "ja_JP-a-medium");
    make_named_data_pack(t / "jah.punk3pack", t / "src-jah", "VOICES JAPANESE HIGH", "ja_JP-b-high");
    VoicePackInfo english = info_of({"en_US-a-medium"});
    english.name = "VOICES ENGLISH";
    make_pack(t / "en.punk3pack", t / "src-en", english);
    REQUIRE(pun::platform::install_voice_pack(t / "ja.punk3pack", voices).ok);
    REQUIRE(pun::platform::install_voice_pack(t / "jah.punk3pack", voices).ok);
    REQUIRE(pun::platform::install_voice_pack(t / "en.punk3pack", voices).ok);
    fs::create_directories(voices / "by-hand"); // voices copied in by hand: not a pack, never touched
    make_voice(voices / "by-hand", "en_US-hand-low");
    REQUIRE(pun::platform::installed_voice_packs(voices).size() == 3);
    const fs::path dic = voices / "openjtalk-dic";
    REQUIRE(fs::is_directory(dic));

    std::vector<std::string> calls;
    pun::platform::DataFolderUse use;
    use.let_go = [&] { calls.emplace_back("let go"); };
    use.take_again = [&] { calls.emplace_back(fs::exists(dic) ? "take again: there" : "take again: gone"); };
    std::vector<fs::path> asked;
    const pun::platform::MoveToTrash to_trash = [&](const fs::path& folder) {
        asked.push_back(folder);
        fs::create_directories(trash_can);
        std::error_code ec;
        fs::rename(folder, trash_can / (folder.filename().string() + "-" + std::to_string(asked.size())), ec);
        return !ec;
    };

    // VOICES JAPANESE (its name in any case): to the trash; the dictionary
    // stays, VOICES JAPANESE HIGH carries it too.
    const auto first = pun::platform::remove_voice_pack(voices, "voices japanese", use, to_trash);
    REQUIRE(first.ok);
    CHECK(first.reason.empty());
    CHECK(first.removed == std::vector<fs::path>{voices / "voices-japanese"});
    CHECK(first.trashed == first.removed);
    CHECK(first.kept == std::vector<fs::path>{dic});
    CHECK(first.left.empty());
    CHECK(asked == std::vector<fs::path>{voices / "voices-japanese"});
    CHECK_FALSE(fs::exists(voices / "voices-japanese"));
    CHECK(fs::is_regular_file(trash_can / "voices-japanese-1" / "ja_JP-a-medium.onnx"));
    CHECK(fs::is_regular_file(dic / "sys.dic"));
    CHECK(calls.empty()); // the dictionary not touched: not let go of
    CHECK(pun::platform::installed_voice_packs(voices).size() == 2);

    // VOICES JAPANESE HIGH, no trash here: deleted, and the dictionary with
    // it (the speech library let go of it first, and looks again after).
    asked.clear();
    const pun::platform::MoveToTrash no_trash = [&](const fs::path& folder) {
        asked.push_back(folder);
        return false;
    };
    const auto second = pun::platform::remove_voice_pack(voices, "VOICES JAPANESE HIGH", use, no_trash);
    REQUIRE(second.ok);
    CHECK(second.removed == std::vector<fs::path>{voices / "voices-japanese-high", dic});
    CHECK(second.trashed.empty());
    CHECK(second.kept.empty());
    CHECK(asked == second.removed);
    CHECK_FALSE(fs::exists(voices / "voices-japanese-high"));
    CHECK_FALSE(fs::exists(dic));
    CHECK(calls == std::vector<std::string>{"let go", "take again: gone"});

    // Not installed (any more): said, nothing touched.
    const auto again = pun::platform::remove_voice_pack(voices, "VOICES JAPANESE HIGH", use, to_trash);
    CHECK_FALSE(again.ok);
    CHECK(again.reason == "NOT INSTALLED");
    CHECK(again.removed.empty());
    CHECK(pun::platform::remove_voice_pack(voices, "VOICES", {}, to_trash).reason == "NOT INSTALLED");
    CHECK(pun::platform::remove_voice_pack(t / "nowhere", "VOICES ENGLISH", {}, to_trash).reason == "NOT INSTALLED");

    // The others as they were: VOICES ENGLISH, the voices by hand.
    const auto left = pun::platform::installed_voice_packs(voices);
    REQUIRE(left.size() == 1);
    CHECK(left[0].info.name == "VOICES ENGLISH");
    CHECK(fs::is_regular_file(voices / "by-hand" / "en_US-hand-low.onnx"));

    // The last one, STARTER or not: removable too; the folder empty of packs.
    REQUIRE(pun::platform::remove_voice_pack(voices, "VOICES ENGLISH", {}, no_trash).ok);
    CHECK(pun::platform::installed_voice_packs(voices).empty());
    CHECK(fs::is_directory(voices / "by-hand"));
}

#ifdef _WIN32
TEST_CASE("voice pack: a pack whose files are in use isn't removed, and says so", "[voice_pack]")
{
    const TempDir t;
    const fs::path voices = t / "voices";
    VoicePackInfo english = info_of({"en_US-a-medium"});
    english.name = "VOICES ENGLISH";
    make_pack(t / "en.punk3pack", t / "src-en", english);
    REQUIRE(pun::platform::install_voice_pack(t / "en.punk3pack", voices).ok);
    auto held = std::make_unique<std::ifstream>(voices / "voices-english" / "en_US-a-medium.onnx", std::ios::binary);
    REQUIRE(held->is_open());
    const auto r = pun::platform::remove_voice_pack(voices, "VOICES ENGLISH", {},
                                                    [](const fs::path&) { return false; });
    CHECK_FALSE(r.ok);
    CHECK(r.reason == "CAN'T REMOVE THE FOLDER");
    CHECK(r.detail == "VOICES-ENGLISH");
    held.reset();
    CHECK(pun::platform::remove_voice_pack(voices, "VOICES ENGLISH", {}, [](const fs::path&) { return false; }).ok);
}
#endif
