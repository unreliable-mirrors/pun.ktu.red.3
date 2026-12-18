// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// KEYMAP sets (issue #196, ADR 0223): a keymap sound's zones in set.json
// ("keymap": each zone with its sample's name, as the samples list dedupes),
// round-tripping through a .punk3 file and the engine; a set without
// keymaps writes exactly the bytes it did before keymaps (the reference
// taken on the build before them). Platform test.

#include "support/temp_path.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/platform/set_file.hpp>

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace pun::engine;
using pun::platform::SetFile;

namespace {

juce::File to_juce(const fs::path& p) { return juce::File(juce::String(p.wstring().c_str())); }

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("keymap-set");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

// FNV-1a, 64 bits.
std::uint64_t fnv(const void* data, std::size_t size)
{
    std::uint64_t h = 1469598103934665603ull;
    const auto* p = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        h = (h ^ p[i]) * 1099511628211ull;
    }
    return h;
}
std::uint64_t fnv(const std::string& s) { return fnv(s.data(), s.size()); }

// Integer-made audio (no libm): the same floats on any machine.
std::shared_ptr<const Sample> made_sample(double rate, std::size_t frames, bool stereo, std::uint32_t seed)
{
    std::vector<float> l(frames), r(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        const auto k = static_cast<std::uint32_t>(i) * 7919u + seed * 104729u;
        l[i] = static_cast<float>(static_cast<int>(k % 2001u) - 1000) / 1024.0f;
        r[i] = static_cast<float>(static_cast<int>((k / 3u) % 1777u) - 888) / 1024.0f;
    }
    return stereo ? Sample::make_stereo(rate, l, r) : Sample::make_mono(rate, l);
}

// A set as sets were before keymaps: samples (one shared), a shaped sound
// with a loop and slices, an oscillator, the zone settings.
SetState old_style_set()
{
    SetState s;
    s.transport.tempo_bpm = 128.5;
    s.transport.beats_per_bar = 3;
    s.tracks.resize(3);
    const auto shared = made_sample(44100.0, 3000, true, 1);
    SetTrack& t = s.tracks[0];
    t.a.audio = made_sample(48000.0, 2500, false, 2);
    t.a.shaped = true;
    t.a.shape.start = 100;
    t.a.shape.end = 2000;
    t.a.shape.speed = 1.25;
    t.a.loop.on = true;
    t.a.loop.start = 500;
    t.a.loop.end = 1500;
    t.a.loop.crossfade_ms = 7.5;
    t.a.root_key = 62;
    t.a.fine_tune_cents = -12.5;
    t.a.slices.play = PlayMode::slices;
    const std::int64_t markers[] = {100, 700, 1400};
    t.a.slices.set_markers(markers);
    t.b.audio = shared;
    t.b.root_key = 55;
    t.amp.attack_seconds = 0.004;
    t.amp.release_seconds = 0.25;
    t.filter.type = FilterType::low_pass;
    t.filter.cutoff_hz = 3200.0;
    t.direction = PlayDirection::reverse;
    t.b_offset_semitones = -7;
    t.balance = 0.25f;
    s.tracks[1].a.osc.wave = OscWave::saw;
    s.tracks[1].a.osc.oct = -1;
    s.tracks[2].a.audio = shared;
    s.tracks[2].tape.on = true;
    s.tracks[2].tape.length_seconds = 2.5;
    s.tracks[2].tape_b = s.tracks[2].tape; // issue #443: one tape on both sounds, as a set from before opens
    s.channels.resize(1);
    s.channels[0].level_db = -3.0f;
    s.channels[0].pan = 0.5f;
    clamp_set_state(s);
    return s;
}

// The set.json and samples/ entries of a set file, each entry's bytes hashed.
std::vector<std::pair<std::string, std::uint64_t>> entry_hashes(const fs::path& path)
{
    std::vector<std::pair<std::string, std::uint64_t>> out;
    juce::ZipFile zip(to_juce(path));
    for (int i = 0; i < zip.getNumEntries(); ++i) {
        const auto* e = zip.getEntry(i);
        std::unique_ptr<juce::InputStream> in(zip.createStreamForEntry(*e));
        juce::MemoryBlock bytes;
        if (in != nullptr) {
            in->readIntoMemoryBlock(bytes);
        }
        out.emplace_back(e->filename.toStdString(), fnv(bytes.getData(), bytes.getSize()));
    }
    return out;
}

// Issue #221 (ADR 0245): set.json lost its sends and returns. What the
// writer before it put there for a default channel and the default returns,
// in its own format (write_json, number_text), put back so the bytes can be
// compared with the reference taken before keymaps.
std::string number_text(double d)
{
    char buffer[64];
    const auto r = std::to_chars(buffer, buffer + sizeof(buffer), d);
    return std::string(buffer, r.ptr);
}

std::string with_sends_and_returns(std::string json)
{
    const std::string send = "        {\n          \"amount_db\": \"-inf\",\n          \"tap\": \"post\"\n        }";
    const std::string sends = "\n      \"sends\": [\n" + send + ",\n" + send + "\n      ],";
    const std::string solo = "\n      \"solo\": false,";
    const auto s = json.find(solo);
    REQUIRE(s != std::string::npos);
    json.insert(s + solo.size(), sends);
    const auto f = [](float v) { return number_text(static_cast<double>(v)); };
    std::string returns = "\n  \"returns\": {\n    \"level_db\": [0, 0],\n    \"delay\": {\n      \"on\": true";
    const char* delay_keys[] = {"time_mode", "division", "feel", "free_ms", "feedback",
                                "hp_hz",     "lp_hz",    "mix",  "ping_pong", "tail_on_stop"};
    const float delay[] = {0.0f, 2.0f, 2.0f, 375.0f, 0.35f, 80.0f, 8000.0f, 1.0f, 0.0f, 1.0f};
    for (std::size_t i = 0; i < 10; ++i) {
        returns += ",\n      \"" + std::string(delay_keys[i]) + "\": " + f(delay[i]);
    }
    returns += "\n    },\n    \"reverb\": {\n      \"on\": true";
    const char* reverb_keys[] = {"size", "decay_seconds", "pre_delay_ms", "damp", "width", "freeze", "tail_on_stop"};
    const float reverb[] = {0.5f, 2.0f, 10.0f, 0.4f, 1.0f, 0.0f, 1.0f};
    for (std::size_t i = 0; i < 7; ++i) {
        returns += ",\n      \"" + std::string(reverb_keys[i]) + "\": " + f(reverb[i]);
    }
    returns += "\n    }\n  },";
    const std::string master = "\n  \"master\": ";
    const auto m = json.find(master);
    REQUIRE(m != std::string::npos);
    json.insert(m, returns);
    return json;
}

} // namespace

TEST_CASE("keymap set: a set without keymaps writes set.json and its samples exactly as before keymaps",
          "[sets][file][keymap]")
{
    const SetState s = old_style_set();
    const std::string json = SetFile::to_json(s);
    TempDir t;
    const fs::path path = t.dir / "old.punk3";
    REQUIRE(SetFile::write(path, s).ok);
    // Taken on origin/main before keymaps (09729eb), with this test's set.
    // Since 8 TRACK FX slots (ADR 0245, issue #216) the empty chain is
    // written with 8 nulls, not 4: with those 4 taken out, and the sends and
    // returns put back (issue #221), the same bytes. Since format 2 (ADR
    // 0323, clip lengths in beats; this set has no clips) only "format"
    // differs: with it put back to 1, the same bytes. Since the pitch
    // envelope (ADR 0367, issue #333) each track has a "pitch_env": with it
    // taken out, the same bytes. Since + ADD LAST's length (ADR 0404, issue
    // #372) the transport ends with "add_last_bars": with it taken out, the
    // same bytes. Since Direction per sound (ADR 0466, issue #442) each
    // track has a "b_direction": with it taken out, the same bytes.
    std::string json_v1 = json;
    for (auto p = json_v1.find("\"b_direction\": "); p != std::string::npos; p = json_v1.find("\"b_direction\": ")) {
        const auto from = json_v1.rfind('\n', p);
        const auto to = json_v1.find(',', p);
        REQUIRE(from != std::string::npos);
        REQUIRE(to != std::string::npos);
        json_v1.erase(from, to + 1 - from);
    }
    {
        const std::string len = "\"add_last_bars\": 2";
        const auto p = json_v1.find(len);
        REQUIRE(p != std::string::npos);
        const auto from = json_v1.rfind(',', p);
        REQUIRE(from != std::string::npos);
        json_v1.erase(from, p + len.size() - from);
    }
    for (auto p = json_v1.find("\"pitch_env\": {"); p != std::string::npos; p = json_v1.find("\"pitch_env\": {")) {
        const auto from = json_v1.rfind('\n', p);
        const auto to = json_v1.find("},", p);
        REQUIRE(from != std::string::npos);
        REQUIRE(to != std::string::npos);
        json_v1.erase(from, to + 2 - from);
    }
    const std::string format_2 = "\"format\": 2,";
    const auto f = json_v1.find(format_2);
    REQUIRE(f != std::string::npos);
    json_v1.replace(f, format_2.size(), "\"format\": 1,");
    std::string four_slots = with_sends_and_returns(json_v1);
    const std::string eight_nulls = "[null, null, null, null, null, null, null, null]";
    const auto at = four_slots.find(eight_nulls);
    REQUIRE(at != std::string::npos);
    four_slots.replace(at, eight_nulls.size(), "[null, null, null, null]");
    CHECK(four_slots.find(eight_nulls) == std::string::npos); // one chain only
    CHECK(four_slots.size() == 9084);
    CHECK(fnv(four_slots) == 0xf5f680e564a5f857ull);
    CHECK(json.find("\"sends\"") == std::string::npos);
    CHECK(json.find("\"returns\"") == std::string::npos);
    CHECK(json_v1.size() == 8419); // format 1 is as long as 2: the pitch envelopes out
    CHECK(fnv(json_v1) == 0xca2be6544be649c9ull);
    const std::vector<std::pair<std::string, std::uint64_t>> reference = {
        {"set.json", fnv(json)}, // the bytes above, format 2
        {"samples/", 0x14650fb0739d0383ull},
        {"samples/0001.wav", 0x07162aa942ef8c6full},
        {"samples/0002.wav", 0x8c4e6a50c50e6b05ull},
    };
    CHECK(entry_hashes(path) == reference);
    // Opened and saved again, it is the same set.json.
    const auto read = SetFile::read(path);
    REQUIRE(read.state.has_value());
    CHECK(*read.state == s);
    CHECK(SetFile::to_json(*read.state) == json);
    for (const SetTrack& track : read.state->tracks) {
        CHECK(track.a.keymap.empty());
        CHECK(track.b.keymap.empty());
    }
}

namespace {

// A keymap of every field away from its default: two velocity layers over
// two key ranges, a round-robin pair, one sample shared by two zones and
// with track 1's B, S / E, loops, gains and pans.
std::vector<KeymapZone> rich_keymap(const std::shared_ptr<const Sample>& shared)
{
    std::vector<KeymapZone> zones;
    const auto zone = [&](std::shared_ptr<const Sample> sample, int lo, int hi, int vlo, int vhi, int root) {
        KeymapZone z;
        z.sample = std::move(sample);
        z.key_lo = static_cast<std::uint8_t>(lo);
        z.key_hi = static_cast<std::uint8_t>(hi);
        z.vel_lo = static_cast<std::uint8_t>(vlo);
        z.vel_hi = static_cast<std::uint8_t>(vhi);
        z.root_key = static_cast<std::uint8_t>(root);
        zones.push_back(z);
        return &zones.back();
    };
    zone(made_sample(44100.0, 4000, false, 11), 40, 59, 1, 63, 48)->fine_tune_cents = 12.345678901234567;
    {
        KeymapZone* z = zone(made_sample(48000.0, 6000, true, 12), 40, 59, 64, 127, 50);
        z->start = 250;
        z->end = 5000;
        z->loop.on = true;
        z->loop.start = 1000;
        z->loop.end = 4000;
        z->loop.crossfade_ms = 3.25;
        z->gain_db = -4.5;
        z->pan = -0.75;
    }
    zone(shared, 60, 80, 1, 127, 64)->group = 7;
    {
        KeymapZone* z = zone(shared, 60, 80, 1, 127, 66);
        z->group = 7;
        z->pan = 0.3333333333333333;
        z->gain_db = 2.0;
        z->end = 2000;
    }
    return zones;
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

} // namespace

TEST_CASE("keymap set: a keymap's zones round-trip through a .punk3 file, each sample written once",
          "[sets][file][keymap]")
{
    TempDir t;
    const fs::path path = t.dir / "keymap.punk3";
    const auto shared = made_sample(48000.0, 3000, true, 13);
    SetState s;
    s.tracks.resize(2);
    s.tracks[0].a.keymap = rich_keymap(shared);
    s.tracks[0].b.audio = shared; // also the keymap's zones 3 and 4
    s.tracks[1].b.keymap = rich_keymap(shared);
    s.tracks[1].b.keymap.resize(1);
    s.tracks[1].b.keymap[0].sample = made_sample(22050.0, 100, false, 14);
    s.tracks[1].amp.release_seconds = 1.5;
    clamp_set_state(s);
    REQUIRE(s.tracks[0].a.keymap.size() == 4);

    REQUIRE(SetFile::write(path, s).ok);
    const auto read = SetFile::read(path);
    REQUIRE(read.state.has_value());
    const SetState& r = *read.state;
    CHECK(r == s);
    REQUIRE(r.tracks[0].a.keymap.size() == 4);
    for (std::size_t k = 0; k < 4; ++k) {
        const KeymapZone& x = s.tracks[0].a.keymap[k];
        const KeymapZone& y = r.tracks[0].a.keymap[k];
        CHECK(same_audio(x.sample, y.sample));
        CHECK(x.key_lo == y.key_lo);
        CHECK(x.key_hi == y.key_hi);
        CHECK(x.vel_lo == y.vel_lo);
        CHECK(x.vel_hi == y.vel_hi);
        CHECK(x.root_key == y.root_key);
        CHECK(x.fine_tune_cents == y.fine_tune_cents);
        CHECK(x.start == y.start);
        CHECK(x.end == y.end);
        CHECK(x.loop == y.loop);
        CHECK(x.gain_db == y.gain_db);
        CHECK(x.pan == y.pan);
        CHECK(x.group == y.group);
    }
    // One sample once: B's audio and zones 3 and 4 share it again.
    CHECK(r.tracks[0].b.audio == r.tracks[0].a.keymap[2].sample);
    CHECK(r.tracks[0].a.keymap[2].sample == r.tracks[0].a.keymap[3].sample);
    CHECK(r.tracks[0].a.audio == nullptr);
    CHECK(r.tracks[1].b.keymap.size() == 1);

    juce::ZipFile zip(to_juce(path));
    int wavs = 0;
    for (int i = 0; i < zip.getNumEntries(); ++i) {
        wavs += zip.getEntry(i)->filename.endsWith(".wav") ? 1 : 0;
    }
    CHECK(wavs == 4); // zones 1 and 2, the shared one, track 2's zone
    const auto* entry = zip.getEntry("set.json");
    REQUIRE(entry != nullptr);
    std::unique_ptr<juce::InputStream> in(zip.createStreamForEntry(*entry));
    const juce::var json = juce::JSON::parse(in->readEntireStreamAsString());
    const juce::var& a = json["tracks"][0]["a"];
    CHECK_FALSE(a.hasProperty("audio"));
    REQUIRE(a["keymap"].isArray());
    CHECK(a["keymap"][0]["audio"].toString() == "0001.wav");
    CHECK(a["keymap"][2]["audio"].toString() == a["keymap"][3]["audio"].toString());
    CHECK(json["tracks"][0]["b"]["audio"].toString() == a["keymap"][2]["audio"].toString());
    CHECK(static_cast<int>(a["keymap"][1]["vels"][0]) == 64);
    CHECK(static_cast<int>(a["keymap"][3]["group"]) == 7);

    // Without its samples (from_json), the zones are dropped: the sound is empty.
    const auto bare = SetFile::from_json(SetFile::to_json(s));
    REQUIRE(bare.state.has_value());
    CHECK(bare.state->tracks[0].a.keymap.empty());
}

TEST_CASE("keymap set: a keymap saved and opened renders as the original does", "[sets][file][keymap]")
{
    TempDir t;
    const fs::path path = t.dir / "render.punk3";
    Engine original(manual_config());
    original.prepare(48000.0, 64);
    auto snapshot = std::make_unique<ProjectSnapshot>();
    snapshot->zone.keymap = Keymap::make(rich_keymap(made_sample(48000.0, 3000, true, 15)));
    snapshot->zone.amp.release_seconds = 0.02;
    snapshot->zone.balance = 0.5f;
    original.publish(0, std::move(snapshot));
    (void)original.pitch_cache(0, SoundSlot::a).render_all();

    REQUIRE(SetFile::write(path, original.capture_set()).ok);
    const auto read = SetFile::read(path);
    REQUIRE(read.state.has_value());
    Engine restored(manual_config());
    restored.prepare(48000.0, 64);
    REQUIRE(restored.restore_set(*read.state));
    (void)restored.pitch_cache(0, SoundSlot::a).render_all();
    CHECK(restored.capture_set() == original.capture_set());

    const auto play = [](Engine& engine) {
        std::vector<float> out, l(64), r(64);
        float* outputs[] = {l.data(), r.data()};
        REQUIRE(engine.push_command(Command::make_note_on(50, 0.9f, 0, 0)));
        REQUIRE(engine.push_command(Command::make_note_on(53, 0.2f, 3, 0)));
        REQUIRE(engine.push_command(Command::make_note_on(64, 0.6f, 7, 0)));
        REQUIRE(engine.push_command(Command::make_note_on(70, 0.6f, 9, 0)));
        for (int i = 0; i < 120; ++i) {
            if (i == 90) {
                for (const int n : {50, 53, 64, 70}) {
                    REQUIRE(engine.push_command(Command::make_note_off(static_cast<std::uint8_t>(n), 0, 0)));
                }
            }
            engine.render(outputs, 2, 64);
            out.insert(out.end(), l.begin(), l.end());
            out.insert(out.end(), r.begin(), r.end());
        }
        CHECK(engine.keys_not_cached() == 0);
        return out;
    };
    const auto a = play(original);
    const auto b = play(restored);
    REQUIRE(a.size() == b.size());
    float peak = 0.0f;
    for (const float v : a) {
        peak = std::max(peak, std::abs(v));
    }
    CHECK(peak > 0.05f);
    CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
}

TEST_CASE("keymap set: a VARISPEED zone round-trips through a .punk3 file; a zone without the field reads as off",
          "[sets][file][keymap][varispeed]")
{
    // Issue #261 (ADR 0307): "varispeed": true on a zone; absent = off, so
    // files from before it read as they did.
    TempDir t;
    const fs::path path = t.dir / "varispeed.punk3";
    SetState s;
    s.tracks.resize(1);
    s.tracks[0].a.keymap = rich_keymap(made_sample(48000.0, 3000, false, 16));
    REQUIRE(s.tracks[0].a.keymap.size() >= 2);
    s.tracks[0].a.keymap[0].varispeed = true;
    clamp_set_state(s);

    REQUIRE(SetFile::write(path, s).ok);
    const auto read = SetFile::read(path);
    REQUIRE(read.state.has_value());
    CHECK(*read.state == s);
    CHECK(read.state->tracks[0].a.keymap[0].varispeed);
    CHECK_FALSE(read.state->tracks[0].a.keymap[1].varispeed);

    juce::ZipFile zip(to_juce(path));
    const auto* entry = zip.getEntry("set.json");
    REQUIRE(entry != nullptr);
    std::unique_ptr<juce::InputStream> in(zip.createStreamForEntry(*entry));
    const juce::var json = juce::JSON::parse(in->readEntireStreamAsString());
    const juce::var& zones = json["tracks"][0]["a"]["keymap"];
    REQUIRE(zones.isArray());
    CHECK(static_cast<bool>(zones[0]["varispeed"]));
    CHECK_FALSE(zones[1].hasProperty("varispeed")); // off: not written, as before
}
