// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// GET VOICES... (issue #394, ADR 0416): SHA-256 against the standard's
// vectors; the index read (STARTER first, each language with its HIGH pack
// after it, licence counts, broken entries left out, a newer format refused,
// relative URLs); what is installed of a pack; and a pack downloaded from a
// local index (a path, a file:// URL, an opener standing in for the network):
// checked, installed, its download deleted; a wrong hash, a short file, a
// cancel and an unreachable index refused with nothing left behind. Never the
// network. Platform test.

#include "support/temp_path.hpp"

#include <pun/platform/pack_file.hpp>
#include <pun/platform/voice_downloads.hpp>
#include <pun/platform/voice_pack.hpp>

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace pf = pun::platform;
using pf::VoiceIndexPack;
using pf::VoiceLicenceStatus;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("voice-downloads");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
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

std::string sha256_of(const std::string& bytes)
{
    pf::Sha256 h;
    h.update(bytes.data(), bytes.size());
    return h.hex();
}

std::string utf8(const fs::path& p)
{
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

// The smallest ONNX-shaped model and a Piper config (as voice_pack_test's).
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

// A VOICES pack named `name` of two tiny voices at `path`.
void make_pack(const fs::path& path, const fs::path& sources, const std::string& name, const std::string& version)
{
    fs::create_directories(sources);
    pf::VoicePackInfo info;
    info.name = name;
    info.version = version;
    std::vector<fs::path> models;
    std::vector<pf::PackTextEntry> extras;
    for (const char* name_c : {"en_US-one-medium", "en_US-two-medium"}) {
        const std::string stem = name_c;
        write_file(sources / (stem + ".onnx"), tiny_model);
        write_file(sources / (stem + ".onnx.json"), tiny_config);
        models.push_back(sources / (stem + ".onnx"));
        pf::PackVoice v;
        v.model = stem + ".onnx";
        v.licence = stem == "en_US-one-medium" ? "public-domain" : "CC-BY-NC-SA-4.0";
        v.source = "https://example.org/" + stem;
        info.voices.push_back(v);
    }
    extras.push_back({"README.txt", "test"});
    REQUIRE(pf::VoicePack::write(path, info, models, extras).ok);
}

std::string pack_json(const std::string& id, const std::string& name, const std::string& language,
                      const std::string& quality, const std::string& version, std::uint64_t size,
                      const std::string& sha, const std::string& url, const std::string& voices = "[]")
{
    return R"({"id":")" + id + R"(","name":")" + name + R"(","language":")" + language + R"(","quality":")" + quality +
           R"(","version":")" + version + R"(","size":)" + std::to_string(size) + R"(,"sha256":")" + sha +
           R"(","url":")" + url + R"(","voices":)" + voices + "}";
}

const std::string some_sha(64, 'a');

// The index beside `pack` (a relative URL), with its size and hash (or these).
struct Served {
    fs::path index;
    VoiceIndexPack pack;
};
Served serve(const TempDir& t, const fs::path& pack, const std::string& name, const std::string& version,
             std::optional<std::uint64_t> size = std::nullopt, std::optional<std::string> sha = std::nullopt)
{
    const std::string bytes = read_file(pack);
    const fs::path index = t.dir / "server" / "index.json";
    fs::create_directories(index.parent_path());
    write_file(index, R"({"format":1,"packs":[)" +
                          pack_json("english", name, "ENGLISH", "medium", version, size.value_or(bytes.size()),
                                    sha.value_or(sha256_of(bytes)), "../" + utf8(pack.filename()),
                                    R"([{"name":"ONE","speakers":1,"status":"FREE","licence":"public-domain"},
                                        {"name":"TWO","speakers":1,"status":"NC","licence":"CC-BY-NC-SA-4.0"}])") +
                          "]}");
    const auto r = pf::fetch_voice_index(utf8(index));
    REQUIRE(r.ok());
    REQUIRE(r.packs.size() == 1);
    return {index, r.packs[0]};
}

bool no_parts(const fs::path& folder)
{
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) {
        return true;
    }
    for (const auto& e : fs::directory_iterator(folder)) {
        if (e.path().extension() == ".part") {
            return false;
        }
    }
    return true;
}

} // namespace

TEST_CASE("voice downloads: SHA-256 gives the standard's digests, fed whole or in pieces", "[platform][voices]")
{
    CHECK(sha256_of("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha256_of("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha256_of("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    // A million a's in uneven pieces.
    pf::Sha256 h;
    const std::string a(2000, 'a');
    std::size_t fed = 0;
    for (std::size_t piece = 1; fed < 1000000; piece = piece % 997 + 7) {
        const std::size_t n = std::min(piece, 1000000 - fed);
        h.update(a.data(), n);
        fed += n;
    }
    CHECK(h.hex() == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST_CASE("voice downloads: the index in its order, with each pack's licence counts", "[platform][voices]")
{
    const std::string voices =
        R"([{"name":"A","speakers":1,"status":"FREE","licence":"MIT"},
            {"name":"B","speakers":4,"status":"NC","licence":"CC-BY-NC-4.0"},
            {"name":"C","speakers":1,"licence":"CC-BY-NC-SA-4.0"},
            {"name":"D","speakers":1,"status":"RESEARCH","licence":"blizzard-2013-research"},
            {"name":"E","speakers":1,"status":"RESERVED","licence":"all-rights-reserved"},
            {"name":"F","speakers":1,"status":"UNKNOWN","licence":""}])";
    const std::string json =
        R"({"format":1,"packs":[)" +
        pack_json("spanish", "VOICES SPANISH", "SPANISH", "medium", "1.0.0", 5000000, some_sha, "spanish.punk3pack") +
        "," + pack_json("english-high", "VOICES ENGLISH HIGH", "ENGLISH", "high", "1.0.0", 9, some_sha, "eh.punk3pack") +
        "," + pack_json("english", "VOICES ENGLISH", "ENGLISH", "medium", "1.2", 2100000000, some_sha,
                        "https://cdn.example.org/voices/english.punk3pack", voices) +
        "," + pack_json("starter", "VOICES STARTER", "", "medium", "1.0.0", 120000000, some_sha, "starter.punk3pack") +
        // Broken entries: no hash, no version, no size, no name.
        "," + pack_json("x", "VOICES X", "X", "medium", "1.0.0", 9, "nothex", "x.punk3pack") + "," +
        pack_json("y", "VOICES Y", "Y", "medium", "one", 9, some_sha, "y.punk3pack") + "," +
        pack_json("z", "VOICES Z", "Z", "medium", "1.0.0", 0, some_sha, "z.punk3pack") + "," +
        pack_json("w", "", "W", "medium", "1.0.0", 9, some_sha, "w.punk3pack") + "]}";
    const auto r = pf::parse_voice_index(json, "https://dl.example.org/voices/index.json");
    REQUIRE(r.ok());
    REQUIRE(r.packs.size() == 4);
    CHECK(r.packs[0].name == "VOICES STARTER");
    CHECK(r.packs[0].starter());
    CHECK(r.packs[1].name == "VOICES ENGLISH");
    CHECK(r.packs[2].name == "VOICES ENGLISH HIGH");
    CHECK(r.packs[2].high());
    CHECK(r.packs[3].name == "VOICES SPANISH");
    // Relative URLs beside the index; absolute ones as they are.
    CHECK(r.packs[0].url == "https://dl.example.org/voices/starter.punk3pack");
    CHECK(r.packs[1].url == "https://cdn.example.org/voices/english.punk3pack");
    const auto& en = r.packs[1];
    CHECK(en.version == "1.2");
    CHECK(en.size == 2100000000u);
    REQUIRE(en.voices.size() == 6);
    CHECK(en.voices[1].speakers == 4);
    CHECK(en.count(VoiceLicenceStatus::free) == 1);
    CHECK(en.count(VoiceLicenceStatus::non_commercial) == 2); // C's worked out from its licence
    CHECK(en.count(VoiceLicenceStatus::research) == 1);
    CHECK(en.count(VoiceLicenceStatus::reserved) == 1);
    CHECK(en.count(VoiceLicenceStatus::unknown) == 1);

    CHECK(pf::parse_voice_index("not json").reason == pf::voice_download_reason::bad_index);
    CHECK(pf::parse_voice_index(R"({"format":1})").reason == pf::voice_download_reason::bad_index);
    CHECK(pf::parse_voice_index(R"({"format":2,"packs":[]})").reason == pf::pack_reason::newer_version);
    CHECK(pf::parse_voice_index(R"({"format":1,"packs":[]})").ok());

    CHECK(pf::resolve_voice_url("C:/srv/voices/index.json", "a.punk3pack") ==
          utf8(fs::path("C:/srv/voices") / "a.punk3pack"));
    CHECK(pf::resolve_voice_url("file:///srv/voices/index.json", "a.punk3pack") == "file:///srv/voices/a.punk3pack");
    CHECK(pf::resolve_voice_url("https://x.org/index.json", "file:///a.punk3pack") == "file:///a.punk3pack");
}

TEST_CASE("voice downloads: what is installed of a pack: none, the same or newer, older", "[platform][voices]")
{
    VoiceIndexPack p;
    p.name = "VOICES ENGLISH";
    p.version = "1.1.0";
    std::vector<pf::InstalledVoicePack> installed;
    CHECK(pf::voice_pack_state(p, installed) == pf::VoicePackState::none);
    installed.push_back({fs::path("voices-english"), {}});
    installed.back().info.name = "Voices English";
    installed.back().info.version = "1.0.0";
    CHECK(pf::voice_pack_state(p, installed) == pf::VoicePackState::update);
    installed.back().info.version = "1.1";
    CHECK(pf::voice_pack_state(p, installed) == pf::VoicePackState::installed);
    installed.back().info.version = "2.0.0";
    CHECK(pf::voice_pack_state(p, installed) == pf::VoicePackState::installed);
    p.id = "english/../x";
    CHECK(pf::voice_download_path(fs::path("v"), p) == fs::path("v") / "english-..-x.punk3pack.part");
}

TEST_CASE("voice downloads: a pack from a local index: downloaded, checked, installed, its download deleted",
          "[platform][voices]")
{
    TempDir t;
    const fs::path pack = t.dir / "voices-english-1.0.0.punk3pack";
    make_pack(pack, t.dir / "src", "VOICES ENGLISH", "1.0.0");
    const auto served = serve(t, pack, "VOICES ENGLISH", "1.0.0");
    const fs::path voices = t.dir / "voices"; // made by the download
    CHECK(served.pack.count(VoiceLicenceStatus::non_commercial) == 1);

    std::uint64_t last = 0;
    std::uint64_t total = 0;
    std::size_t checked = 0;
    const auto r = pf::get_voice_pack(
        served.pack, voices,
        [&](std::uint64_t done, std::uint64_t all) {
            CHECK(done >= last);
            last = done;
            total = all;
            return true;
        },
        [&](std::size_t done, std::size_t) { checked = done; });
    REQUIRE(r.ok);
    CHECK(r.downloaded);
    CHECK(last == served.pack.size);
    CHECK(total == served.pack.size);
    CHECK(checked == 2);
    REQUIRE(r.installed.has_value());
    CHECK(r.installed->info.name == "VOICES ENGLISH");
    CHECK(fs::exists(voices / "voices-english" / "en_US-one-medium.onnx"));
    CHECK(no_parts(voices));
    const auto installed = pf::installed_voice_packs(voices);
    REQUIRE(installed.size() == 1);
    CHECK(pf::voice_pack_state(served.pack, installed) == pf::VoicePackState::installed);

    // A newer one listed: UPDATE, and it replaces the older.
    const fs::path newer = t.dir / "voices-english-1.1.0.punk3pack";
    make_pack(newer, t.dir / "src2", "VOICES ENGLISH", "1.1.0");
    const auto served2 = serve(t, newer, "VOICES ENGLISH", "1.1.0");
    CHECK(pf::voice_pack_state(served2.pack, installed) == pf::VoicePackState::update);
    // Through a file:// URL this time.
    const auto index_url = juce::URL(juce::File(juce::String(served2.index.wstring().c_str()))).toString(false);
    const auto by_url = pf::fetch_voice_index(index_url.toStdString());
    REQUIRE(by_url.ok());
    REQUIRE(by_url.packs.size() == 1);
    CHECK(by_url.packs[0].url.rfind("file://", 0) == 0);
    REQUIRE(pf::get_voice_pack(by_url.packs[0], voices).ok);
    const auto after = pf::installed_voice_packs(voices);
    REQUIRE(after.size() == 1);
    CHECK(after[0].info.version == "1.1.0");
    CHECK(no_parts(voices));
}

TEST_CASE("voice downloads: a wrong hash, a short file, a cancel, nowhere to read: refused, nothing left",
          "[platform][voices]")
{
    TempDir t;
    const fs::path pack = t.dir / "voices-english-1.0.0.punk3pack";
    make_pack(pack, t.dir / "src", "VOICES ENGLISH", "1.0.0");
    const std::uint64_t size = fs::file_size(pack);
    const fs::path voices = t.dir / "voices";

    {
        const auto served = serve(t, pack, "VOICES ENGLISH", "1.0.0", std::nullopt, some_sha);
        const auto r = pf::get_voice_pack(served.pack, voices);
        CHECK_FALSE(r.ok);
        CHECK_FALSE(r.downloaded);
        CHECK(r.reason == pf::voice_download_reason::damaged);
        CHECK(r.detail == "SHA-256");
    }
    {
        const auto served = serve(t, pack, "VOICES ENGLISH", "1.0.0", size + 10);
        const auto r = pf::get_voice_pack(served.pack, voices);
        CHECK(r.reason == pf::voice_download_reason::damaged);
        CHECK(r.detail == "CUT SHORT");
    }
    {
        const auto served = serve(t, pack, "VOICES ENGLISH", "1.0.0", size - 10);
        const auto r = pf::get_voice_pack(served.pack, voices);
        CHECK(r.reason == pf::voice_download_reason::damaged);
        CHECK(r.detail == "TOO BIG");
    }
    {
        const auto served = serve(t, pack, "VOICES ENGLISH", "1.0.0");
        const auto r = pf::get_voice_pack(served.pack, voices, [](std::uint64_t done, std::uint64_t) { return done == 0; });
        CHECK(r.cancelled);
        CHECK(r.reason == pf::voice_download_reason::cancelled);
    }
    {
        VoiceIndexPack missing;
        missing.name = "VOICES NONE";
        missing.size = 10;
        missing.sha256 = some_sha;
        missing.url = utf8(t.dir / "nowhere.punk3pack");
        const auto r = pf::get_voice_pack(missing, voices);
        CHECK(r.reason == pf::voice_download_reason::unreachable);
        CHECK(r.detail == "NOT FOUND");
    }
    CHECK(no_parts(voices));
    CHECK(pf::installed_voice_packs(voices).empty());

    const auto offline = pf::fetch_voice_index(utf8(t.dir / "no-index.json"));
    CHECK(offline.reason == pf::voice_download_reason::unreachable);
    CHECK(offline.packs.empty());
}

TEST_CASE("voice downloads: an opener stands in for the network", "[platform][voices]")
{
    TempDir t;
    const fs::path pack = t.dir / "p.punk3pack";
    make_pack(pack, t.dir / "src", "VOICES STARTER", "1.0.0");
    const std::string bytes = read_file(pack);
    const std::string index = R"({"format":1,"packs":[)" +
                              pack_json("starter", "VOICES STARTER", "", "medium", "1.0.0", bytes.size(),
                                        sha256_of(bytes), "starter.punk3pack") +
                              "]}";
    std::vector<std::string> asked;
    const pf::VoiceOpener opener = [&](const std::string& where, std::string& error) -> std::unique_ptr<juce::InputStream> {
        asked.push_back(where);
        const std::string* body = where == "https://dl.example.org/voices/index.json"          ? &index
                                  : where == "https://dl.example.org/voices/starter.punk3pack" ? &bytes
                                                                                               : nullptr;
        if (body == nullptr) {
            error = "HTTP 404";
            return nullptr;
        }
        return std::make_unique<juce::MemoryInputStream>(body->data(), body->size(), true);
    };
    const auto r = pf::fetch_voice_index("https://dl.example.org/voices/index.json", opener);
    REQUIRE(r.ok());
    REQUIRE(r.packs.size() == 1);
    const auto got = pf::get_voice_pack(r.packs[0], t.dir / "voices", {}, {}, opener);
    REQUIRE(got.ok);
    CHECK(asked == std::vector<std::string>{"https://dl.example.org/voices/index.json",
                                            "https://dl.example.org/voices/starter.punk3pack"});
    const auto offline = pf::fetch_voice_index("https://dl.example.org/other.json", opener);
    CHECK(offline.reason == pf::voice_download_reason::unreachable);
    CHECK(offline.detail == "HTTP 404");
}
