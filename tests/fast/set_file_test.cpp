// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SETS (issues #135-#139, ADR 0166): the .punset file. A zip with set.json
// and samples/, written atomically; reading refuses what it can't open with
// a reason, ignores unknown fields and clamps. Each track's sounds and their
// audio (32-bit float WAVs, each sample once), the mixer and FX round-trip
// exactly; an effect of an unknown type is skipped. Platform test.

#include "support/platform_hash.hpp"
#include "support/set_modulators.hpp"
#include "support/temp_path.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/chop_effect.hpp>
#include <pun/engine/comp_effect.hpp>
#include <pun/engine/gate_effect.hpp>
#include <pun/engine/delay_effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/platform/set_file.hpp>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using pun::engine::SetState;
using pun::platform::SetFile;
namespace reason = pun::platform::set_reason;

namespace {

juce::File to_juce(const fs::path& p) { return juce::File(juce::String(p.wstring().c_str())); }

std::string file_bytes(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void write_bytes(const fs::path& p, const std::string& bytes)
{
    std::ofstream out(p, std::ios::binary);
    out << bytes;
}

// A zip with one entry of the given name and text.
void write_zip(const fs::path& p, const char* entry, const std::string& text)
{
    std::error_code ec;
    fs::remove(p, ec); // FileOutputStream would append
    juce::ZipFile::Builder zip;
    zip.addEntry(std::make_unique<juce::MemoryInputStream>(text.data(), text.size(), true), 0, entry,
                 juce::Time::getCurrentTime());
    juce::FileOutputStream out(to_juce(p));
    REQUIRE(out.openedOk());
    REQUIRE(zip.writeToStream(out, nullptr));
}

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("set-file");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

} // namespace

TEST_CASE("a set's tempo and metre round-trip through a .punset file", "[sets][file]")
{
    TempDir t;
    const fs::path path = t.dir / "sub folder" / "My Set.punset";
    SetState s;
    s.transport.tempo_bpm = 133.37;
    s.transport.beats_per_bar = 7;
    s.transport.beat_unit = 8;

    const auto written = SetFile::write(path, s);
    REQUIRE(written.ok);
    CHECK(written.reason.empty());
    CHECK(fs::is_regular_file(path));
    CHECK_FALSE(fs::exists(fs::path(path).concat(".tmp")));

    const auto read = SetFile::read(path);
    REQUIRE(read.state.has_value());
    CHECK(read.reason.empty());
    CHECK_THAT(read.state->transport.tempo_bpm, Catch::Matchers::WithinAbs(133.37, 1e-9));
    CHECK(read.state->transport.beats_per_bar == 7);
    CHECK(read.state->transport.beat_unit == 8);

    // The zip holds set.json, with its format, and the samples folder.
    {
        juce::ZipFile zip(to_juce(path));
        const auto* json = zip.getEntry("set.json");
        REQUIRE(json != nullptr);
        CHECK(zip.getEntry("samples/") != nullptr);
        std::unique_ptr<juce::InputStream> in(zip.createStreamForEntry(*json));
        REQUIRE(in != nullptr);
        const juce::var root = juce::JSON::parse(in->readEntireStreamAsString());
        CHECK(static_cast<int>(root["format"]) == pun::engine::set_format);
        CHECK(root["transport"].isObject());
    } // closed: Windows can't replace a file that is open

    // Saving again replaces it.
    s.transport.tempo_bpm = 90.0;
    REQUIRE(SetFile::write(path, s).ok);
    const auto again = SetFile::read(path);
    REQUIRE(again.state.has_value());
    CHECK(again.state->transport.tempo_bpm == 90.0);
}

TEST_CASE("a failed save leaves the old set file untouched", "[sets][file]")
{
    TempDir t;
    const fs::path path = t.dir / "keep.punset";
    SetState s;
    s.transport.tempo_bpm = 101.0;
    REQUIRE(SetFile::write(path, s).ok);
    const std::string before = file_bytes(path);

    // The temporary file can't be made: a folder (not empty) is in its place.
    const fs::path tmp = fs::path(path).concat(".tmp");
    fs::create_directories(tmp);
    write_bytes(tmp / "blocker", "x");

    s.transport.tempo_bpm = 202.0;
    const auto result = SetFile::write(path, s);
    CHECK_FALSE(result.ok);
    CHECK(result.reason == reason::cant_write);
    CHECK(file_bytes(path) == before);
    const auto read = SetFile::read(path);
    REQUIRE(read.state.has_value());
    CHECK(read.state->transport.tempo_bpm == 101.0);
}

TEST_CASE("a set written before the filter envelope opens with the amp ADSR in it and VEL 0", "[sets][file]")
{
    // ADR 0174: Env followed the amp envelope then; with the amp ADSR copied
    // in the set renders as it did (filter_envelope_test.cpp compares the
    // render with one made before the change).
    const auto r = SetFile::from_json(R"({ "format": 1, "tracks": [
        { "amp": { "attack_seconds": 0.004, "decay_seconds": 0.25, "sustain_level": 0.4, "release_seconds": 0.6 },
          "filter": { "type": "low_pass", "cutoff_hz": 900, "resonance": 0.3, "env_octaves": 2.5 } },
        { "amp": { "attack_seconds": 0.01 },
          "filter_env": { "attack_seconds": 0.2, "vel": 0.5 } } ] })");
    REQUIRE(r.state.has_value());
    REQUIRE(r.state->tracks.size() == 2);
    const pun::engine::SetTrack& old = r.state->tracks[0];
    CHECK(old.filter.envelope == old.amp);
    CHECK(old.filter.envelope.decay_seconds == 0.25);
    CHECK(old.filter.env_velocity == 0.0f);
    CHECK(old.filter.env_octaves == 2.5);
    // A set with it reads it; a missing field takes a new sound's default.
    const pun::engine::SetTrack& with = r.state->tracks[1];
    CHECK(with.filter.envelope.attack_seconds == 0.2);
    CHECK(with.filter.envelope.decay_seconds == pun::engine::FilterSettings::default_envelope.decay_seconds);
    CHECK(with.filter.envelope.sustain_level == 0.0f);
    CHECK(with.filter.env_velocity == 0.5f);
    // Out of range: clamped.
    const auto wild = SetFile::from_json(
        R"({ "format": 1, "tracks": [ { "filter_env": { "attack_seconds": 99, "sustain_level": -1, "vel": 7 } } ] })");
    REQUIRE(wild.state.has_value());
    CHECK(wild.state->tracks[0].filter.envelope.attack_seconds == pun::engine::AmpEnvelopeSettings::max_seconds);
    CHECK(wild.state->tracks[0].filter.envelope.sustain_level == 0.0f);
    CHECK(wild.state->tracks[0].filter.env_velocity == 1.0f);
}

TEST_CASE("Cutoff KEY and its offset round-trip through set.json with HZ's cutoff; an old set opens in HZ",
          "[sets][file][filter-key]")
{
    // Issue #440 (ADR 0462): both values are kept, so a toggle returns to each.
    pun::engine::SetState s;
    s.tracks.resize(3);
    s.tracks[1].filter.type = pun::engine::FilterType::low_pass;
    s.tracks[1].filter.cutoff_hz = 1234.5;
    s.tracks[1].filter.key = true;
    s.tracks[1].filter.key_offset = 12.25;
    s.tracks[2].filter.cutoff_hz = 400.0; // HZ, with an offset kept from an earlier KEY
    s.tracks[2].filter.key_offset = -7.0;
    const std::string json = SetFile::to_json(s);
    const auto back = SetFile::from_json(json);
    REQUIRE(back.state.has_value());
    REQUIRE(back.state->tracks.size() == 3);
    for (std::size_t t = 0; t < 3; ++t) {
        CHECK(back.state->tracks[t].filter == s.tracks[t].filter);
    }
    const juce::var root = juce::JSON::parse(juce::String::fromUTF8(json.c_str()));
    CHECK(static_cast<bool>(root["tracks"][1]["filter"]["key"]));
    CHECK(static_cast<double>(root["tracks"][1]["filter"]["key_offset"]) == 12.25);
    // From before KEY: HZ, offset 0.
    const auto old = SetFile::from_json(R"({ "format": 1, "tracks": [
        { "filter": { "type": "low_pass", "cutoff_hz": 900, "resonance": 0.3, "env_octaves": 2.5 } } ] })");
    REQUIRE(old.state.has_value());
    CHECK_FALSE(old.state->tracks[0].filter.key);
    CHECK(old.state->tracks[0].filter.key_offset == 0.0);
    CHECK(old.state->tracks[0].filter.cutoff_hz == 900.0);
    // Out of range: clamped to +-48.
    const auto wild = SetFile::from_json(
        R"({ "format": 1, "tracks": [ { "filter": { "key": true, "key_offset": 99 } } ] })");
    REQUIRE(wild.state.has_value());
    CHECK(wild.state->tracks[0].filter.key);
    CHECK(wild.state->tracks[0].filter.key_offset == pun::engine::FilterSettings::max_key_offset);
}

TEST_CASE("a set without an amp Release opens with the old 30 ms; a saved one is kept (ADR 0195)", "[sets][file]")
{
    // New sounds start at 200 ms; a set from before that keeps its 30 ms.
    REQUIRE(pun::engine::AmpEnvelopeSettings{}.release_seconds == 0.2);
    const auto r = SetFile::from_json(R"({ "format": 1, "tracks": [
        { "amp": { "attack_seconds": 0.01, "decay_seconds": 0.1, "sustain_level": 0.5 } },
        { "filter": { "type": "low_pass" } },
        { "amp": { "release_seconds": 0.75 } } ] })");
    REQUIRE(r.state.has_value());
    REQUIRE(r.state->tracks.size() == 3);
    CHECK(r.state->tracks[0].amp.release_seconds == 0.030); // the amp without a Release
    CHECK(r.state->tracks[0].amp.attack_seconds == 0.01);
    CHECK(r.state->tracks[1].amp.release_seconds == 0.030); // no amp at all
    CHECK(r.state->tracks[2].amp.release_seconds == 0.75);  // saved: kept
    // A set without a filter envelope copies the amp in, its 30 ms too (0174).
    CHECK(r.state->tracks[0].filter.envelope.release_seconds == 0.030);
    // Written and read back, a 200 ms Release stays 200 ms.
    pun::engine::SetState s;
    s.tracks.resize(1);
    REQUIRE(s.tracks[0].amp.release_seconds == 0.2);
    const auto back = SetFile::from_json(SetFile::to_json(s));
    REQUIRE(back.state.has_value());
    REQUIRE(back.state->tracks.size() == 1);
    CHECK(back.state->tracks[0].amp.release_seconds == 0.2);
}

TEST_CASE("KEEP PITCH round-trips through set.json; a set without it opens tape-style", "[sets][file][stretch]")
{
    // Issue #188: on for new sounds; a set from before it plays as it did.
    REQUIRE(pun::engine::SoundShape{}.keep_pitch);
    const auto old = SetFile::from_json(R"({ "format": 1, "tracks": [
        { "a": { "shaped": true, "shape": { "mode": "bars", "bars": 2 } } },
        { "a": { "shaped": true } } ] })");
    REQUIRE(old.state.has_value());
    REQUIRE(old.state->tracks.size() == 2);
    CHECK(old.state->tracks[0].a.shape.mode == pun::engine::TimeMode::bars);
    CHECK_FALSE(old.state->tracks[0].a.shape.keep_pitch);
    CHECK_FALSE(old.state->tracks[0].b.shape.keep_pitch);
    CHECK_FALSE(old.state->tracks[1].a.shape.keep_pitch);
    for (const bool keep : {true, false}) {
        pun::engine::SetState s;
        s.tracks.resize(1);
        s.tracks[0].a.shape.mode = pun::engine::TimeMode::bars;
        s.tracks[0].a.shape.keep_pitch = keep;
        s.tracks[0].b.shape.keep_pitch = !keep;
        const std::string json = SetFile::to_json(s);
        CHECK(json.find("\"keep_pitch\"") != std::string::npos);
        const auto back = SetFile::from_json(json);
        REQUIRE(back.state.has_value());
        REQUIRE(back.state->tracks.size() == 1);
        CHECK(back.state->tracks[0].a.shape.keep_pitch == keep);
        CHECK(back.state->tracks[0].b.shape.keep_pitch == !keep);
    }
}

TEST_CASE("warp markers round-trip through set.json; a set without them has none", "[sets][file][warp]")
{
    // Issue #190: [source frame, beat] pairs in the shape; none: not written.
    const auto old = SetFile::from_json(R"({ "format": 1, "tracks": [
        { "a": { "shaped": true, "shape": { "mode": "bars", "bars": 2, "keep_pitch": true } } },
        { "a": { "shaped": true, "shape": { "warp": [[1000, 0.5], "x", [2000], [3000, null], [4000.4, 1.75]] } } } ] })");
    REQUIRE(old.state.has_value());
    REQUIRE(old.state->tracks.size() == 2);
    CHECK(old.state->tracks[0].a.shape.warp.empty());
    CHECK(old.state->tracks[0].b.shape.warp.empty());
    const std::vector<pun::engine::WarpMarker> read = {{1000, 0.5}, {4000, 1.75}}; // the malformed ones skipped
    CHECK(std::ranges::equal(old.state->tracks[1].a.shape.warp.markers(), read));

    pun::engine::SetState s;
    s.tracks.resize(1);
    CHECK(SetFile::to_json(s).find("\"warp\"") == std::string::npos);
    s.tracks[0].a.shape.mode = pun::engine::TimeMode::bars;
    const std::vector<pun::engine::WarpMarker> markers = {
        {12345, 0.25}, {48000, 1.0 / 3.0}, {9000000000LL, 7.123456789012345}};
    s.tracks[0].a.shape.warp.set_markers(markers);
    const std::string json = SetFile::to_json(s);
    CHECK(json.find("\"warp\"") != std::string::npos);
    const auto back = SetFile::from_json(json);
    REQUIRE(back.state.has_value());
    REQUIRE(back.state->tracks.size() == 1);
    CHECK(back.state->tracks[0].a.shape.warp == s.tracks[0].a.shape.warp);
    CHECK(back.state->tracks[0].b.shape.warp.empty());
}

TEST_CASE("CHANNELS round-trips through set.json and a saved sound; files without it open STEREO",
          "[sets][file][channels]")
{
    // Issue #294 (ADR 0337): "channels" in a sound's shape; STEREO is not
    // written (as before), and a file without it opens STEREO.
    using pun::engine::SoundChannels;
    REQUIRE(pun::engine::SoundShape{}.channels == SoundChannels::stereo);
    const auto old = SetFile::from_json(R"({ "format": 1, "tracks": [
        { "a": { "shaped": true, "shape": { "mode": "bars", "bars": 2, "keep_pitch": true } } },
        { "a": { "shaped": true, "shape": { "channels": "sideways" } } } ] })");
    REQUIRE(old.state.has_value());
    REQUIRE(old.state->tracks.size() == 2);
    for (const auto& t : old.state->tracks) {
        CHECK(t.a.shape.channels == SoundChannels::stereo); // absent, or a name it doesn't know
        CHECK(t.b.shape.channels == SoundChannels::stereo);
    }

    pun::engine::SetState s;
    s.tracks.resize(2);
    CHECK(SetFile::to_json(s).find("\"channels\": \"") == std::string::npos);
    s.tracks[0].a.shape.channels = SoundChannels::left;
    s.tracks[0].b.shape.channels = SoundChannels::mono;
    s.tracks[1].a.shape.channels = SoundChannels::right;
    const std::string json = SetFile::to_json(s);
    const juce::var root = juce::JSON::parse(juce::String::fromUTF8(json.c_str()));
    CHECK(root["tracks"][0]["a"]["shape"]["channels"].toString() == "left");
    CHECK(root["tracks"][0]["b"]["shape"]["channels"].toString() == "mono");
    CHECK(root["tracks"][1]["a"]["shape"]["channels"].toString() == "right");
    CHECK_FALSE(root["tracks"][1]["b"]["shape"].hasProperty("channels")); // STEREO: not written
    const auto back = SetFile::from_json(json);
    REQUIRE(back.state.has_value());
    REQUIRE(back.state->tracks.size() == 2);
    CHECK(back.state->tracks[0].a.shape.channels == SoundChannels::left);
    CHECK(back.state->tracks[0].b.shape.channels == SoundChannels::mono);
    CHECK(back.state->tracks[1].a.shape.channels == SoundChannels::right);
    CHECK(back.state->tracks[1].b.shape.channels == SoundChannels::stereo);

    // A saved sound (.punk3sound): the same shape object.
    const fs::path path = pun::test::unique_temp_path("channels", ".punk3sound");
    pun::engine::SetState sound;
    sound.tracks.resize(1);
    sound.channels.resize(1);
    sound.tracks[0].a.audio = pun::engine::Sample::make_stereo(48000.0, std::vector<float>(480, 0.25f),
                                                               std::vector<float>(480, 0.0f));
    sound.tracks[0].a.shape.channels = SoundChannels::right;
    const std::string sound_json = SetFile::sound_to_json(sound);
    CHECK(sound_json.find("\"channels\": \"right\"") != std::string::npos);
    REQUIRE(SetFile::write_sound(path, sound).ok);
    const auto read = SetFile::read_sound(path);
    REQUIRE(read.state.has_value());
    REQUIRE(read.state->tracks.size() == 1);
    CHECK(read.state->tracks[0].a.shape.channels == SoundChannels::right);
    CHECK(read.state->tracks[0].b.shape.channels == SoundChannels::stereo);
    std::error_code ec;
    fs::remove(path, ec);
}

TEST_CASE("a track's FM round-trips through set.json; a set without it opens with AMOUNT 0", "[sets][file][fm]")
{
    // Issue #170 (ADR 0192).
    pun::engine::SetState s;
    s.tracks.resize(2);
    pun::engine::FmSettings& fm = s.tracks[1].fm;
    fm.ratio = 3.5;
    fm.fine_cents = -12.25;
    fm.amount = 4.75;
    fm.feedback = 0.3;
    fm.envelope = {0.0125, 1.5, 0.45f, 0.625};
    fm.env_velocity = 0.33333334f;
    const std::string json = SetFile::to_json(s);
    const auto back = SetFile::from_json(json);
    REQUIRE(back.state.has_value());
    REQUIRE(back.state->tracks.size() == 2);
    CHECK(back.state->tracks[0].fm == pun::engine::FmSettings{});
    CHECK(back.state->tracks[1].fm == fm);
    const juce::var root = juce::JSON::parse(juce::String::fromUTF8(json.c_str()));
    CHECK(static_cast<double>(root["tracks"][1]["fm"]["ratio"]) == 3.5);
    CHECK(static_cast<double>(root["tracks"][1]["fm"]["envelope"]["decay_seconds"]) == 1.5);
    CHECK(static_cast<double>(root["tracks"][1]["fm"]["vel"]) == static_cast<double>(0.33333334f));
    // From before FM: no "fm", AMOUNT 0 (and the rest a new sound's).
    const auto old = SetFile::from_json(R"({ "format": 1, "tracks": [ { "amp": { "attack_seconds": 0.01 } } ] })");
    REQUIRE(old.state.has_value());
    CHECK(old.state->tracks[0].fm.amount == 0.0);
    CHECK(old.state->tracks[0].fm == pun::engine::FmSettings{});
    // Partial and out of range: the rest default, the values clamped.
    const auto wild = SetFile::from_json(
        R"({ "format": 1, "tracks": [ { "fm": { "ratio": 40, "amount": 12, "feedback": -1,
             "envelope": { "sustain_level": 2 }, "vel": 0.5 } } ] })");
    REQUIRE(wild.state.has_value());
    const pun::engine::FmSettings& w = wild.state->tracks[0].fm;
    CHECK(w.ratio == pun::engine::FmSettings::max_ratio);
    CHECK(w.amount == pun::engine::FmSettings::max_amount);
    CHECK(w.feedback == 0.0);
    CHECK(w.envelope.sustain_level == 1.0f);
    CHECK(w.envelope.decay_seconds == pun::engine::FmSettings::default_envelope.decay_seconds);
    CHECK(w.env_velocity == 0.5f);
    CHECK(w.fine_cents == 0.0);
    // Its modulation targets go by stable names and come back.
    using P = pun::engine::SoundParam;
    pun::engine::SetState m;
    m.modulators.slots[0] = pun::engine::default_modulator_settings(pun::engine::ModType::lfo);
    for (const P p : {P::fm_ratio, P::fm_fine, P::fm_amount, P::fm_feedback, P::fm_attack, P::fm_decay, P::fm_sustain,
                      P::fm_release, P::fm_vel}) {
        pun::engine::ModAssignment a;
        a.modulator = 0;
        a.target = pun::engine::sound_address(2, p);
        a.from = -0.25f;
        a.to = 0.5f;
        m.modulators.assignments.push_back(a);
    }
    const std::string text = SetFile::to_json(m);
    for (const char* name : {"sound/3/fm_ratio", "sound/3/fm_fine", "sound/3/fm_amount", "sound/3/fm_feedback",
                             "sound/3/fm_attack", "sound/3/fm_decay", "sound/3/fm_sustain", "sound/3/fm_release",
                             "sound/3/fm_vel"}) {
        INFO(name);
        CHECK(text.find(std::string("\"") + name + "\"") != std::string::npos);
    }
    const auto mb = SetFile::from_json(text);
    REQUIRE(mb.state.has_value());
    CHECK(mb.state->modulators.assignments == m.modulators.assignments);
}

TEST_CASE("the tape per sound round-trips through set.json as tape (A) and tape_b; an old set's tape goes to both",
          "[sets][file][tape]")
{
    // Issue #443 (ADR 0466 item 9).
    pun::engine::SetState s;
    s.tracks.resize(2);
    pun::engine::SetTrack& t = s.tracks[1];
    t.tape.on = true;
    t.tape.length_seconds = 2.5;
    t.tape.rewind_seconds = 0.25;
    t.tape.mode = pun::engine::TapeMode::resume;
    t.tape_b.on = true;
    t.tape_b.length_seconds = 0.75;
    t.tape_b.rewind_seconds = 3.0;
    const std::string json = SetFile::to_json(s);
    const auto back = SetFile::from_json(json);
    REQUIRE(back.state.has_value());
    REQUIRE(back.state->tracks.size() == 2);
    CHECK(back.state->tracks[1].tape == t.tape);
    CHECK(back.state->tracks[1].tape_b == t.tape_b);
    CHECK(back.state->tracks[0].tape == pun::engine::TapeLength{});
    CHECK(back.state->tracks[0].tape_b == pun::engine::TapeLength{});
    // "tape" is A's, so a build from before reads A's as the track's.
    const juce::var root = juce::JSON::parse(juce::String::fromUTF8(json.c_str()));
    CHECK(static_cast<double>(root["tracks"][1]["tape"]["length_seconds"]) == 2.5);
    CHECK(root["tracks"][1]["tape"]["mode"].toString() == "resume");
    CHECK(static_cast<double>(root["tracks"][1]["tape_b"]["length_seconds"]) == 0.75);
    CHECK(root["tracks"][1]["tape_b"]["mode"].toString() == "restart");
    // The same tape on both: no "tape_b", the set written as before.
    CHECK(root["tracks"][0]["tape"].isObject());
    CHECK(root["tracks"][0]["tape_b"].isVoid());
    // From before the tape per sound: no "tape_b", B gets the track's tape.
    const auto old = SetFile::from_json(
        R"({ "format": 1, "tracks": [ { "tape": { "on": true, "length_seconds": 1.5, "rewind_seconds": 0.5,
             "mode": "resume" } }, { } ] })");
    REQUIRE(old.state.has_value());
    REQUIRE(old.state->tracks.size() == 2);
    const pun::engine::SetTrack& o = old.state->tracks[0];
    CHECK(o.tape.on);
    CHECK(o.tape.length_seconds == 1.5);
    CHECK(o.tape.mode == pun::engine::TapeMode::resume);
    CHECK(o.tape_b == o.tape);
    CHECK(old.state->tracks[1].tape_b == pun::engine::TapeLength{});
    // Out of range on B: clamped as A's.
    const auto wild = SetFile::from_json(
        R"({ "format": 1, "tracks": [ { "tape_b": { "on": true, "length_seconds": 1000, "rewind_seconds": -2 } } ] })");
    REQUIRE(wild.state.has_value());
    CHECK(wild.state->tracks[0].tape_b.length_seconds == pun::engine::TapeLength::max_length_seconds);
    CHECK(wild.state->tracks[0].tape_b.rewind_seconds == 0.0);
    CHECK_FALSE(wild.state->tracks[0].tape.on);
}

TEST_CASE("an old set's tape on an A/B track renders as the same tape on both sounds", "[sets][file][tape]")
{
    // Issue #443: the zone an old set opens to has B's tape equal to A's,
    // so it plays as the one tape per key did (tape_per_sound_test).
    const auto old = SetFile::from_json(
        R"({ "format": 1, "tracks": [ { "tape": { "on": true, "length_seconds": 0.3, "rewind_seconds": 0.6,
             "mode": "resume" }, "b_offset_semitones": 7 } ] })");
    REQUIRE(old.state.has_value());
    const pun::engine::SamplerZone z = pun::engine::zone_of(old.state->tracks[0]);
    CHECK(z.tape.on);
    CHECK(z.tape_b == z.tape);
    CHECK(pun::engine::set_track_of(z).tape_b == z.tape);
}

TEST_CASE("a track's pitch envelope round-trips through set.json; a set without it opens with AMOUNT 0",
          "[sets][file][pitch-env]")
{
    // Issue #333 (ADR 0367).
    pun::engine::SetState s;
    s.tracks.resize(2);
    pun::engine::PitchEnvSettings& pe = s.tracks[1].pitch_env;
    pe.semitones = -17.25;
    pe.decay_seconds = 0.0375;
    const std::string json = SetFile::to_json(s);
    const auto back = SetFile::from_json(json);
    REQUIRE(back.state.has_value());
    REQUIRE(back.state->tracks.size() == 2);
    CHECK(back.state->tracks[0].pitch_env == pun::engine::PitchEnvSettings{});
    CHECK(back.state->tracks[1].pitch_env == pe);
    const juce::var root = juce::JSON::parse(juce::String::fromUTF8(json.c_str()));
    CHECK(static_cast<double>(root["tracks"][1]["pitch_env"]["amount_semitones"]) == -17.25);
    CHECK(static_cast<double>(root["tracks"][1]["pitch_env"]["decay_seconds"]) == 0.0375);
    // From before the pitch envelope: no "pitch_env", AMOUNT 0 (DECAY a new sound's).
    const auto old = SetFile::from_json(R"({ "format": 1, "tracks": [ { "amp": { "attack_seconds": 0.01 } } ] })");
    REQUIRE(old.state.has_value());
    CHECK(old.state->tracks[0].pitch_env.semitones == 0.0);
    CHECK(old.state->tracks[0].pitch_env == pun::engine::PitchEnvSettings{});
    // Partial and out of range: the rest default, the values clamped.
    const auto wild = SetFile::from_json(
        R"({ "format": 1, "tracks": [ { "pitch_env": { "amount_semitones": 60 } },
                                       { "pitch_env": { "amount_semitones": -99, "decay_seconds": 0 } },
                                       { "pitch_env": { "decay_seconds": 9 } } ] })");
    REQUIRE(wild.state.has_value());
    REQUIRE(wild.state->tracks.size() == 3);
    CHECK(wild.state->tracks[0].pitch_env.semitones == 48.0);
    CHECK(wild.state->tracks[0].pitch_env.decay_seconds == pun::engine::PitchEnvSettings::default_decay_seconds);
    CHECK(wild.state->tracks[1].pitch_env.semitones == -48.0);
    CHECK(wild.state->tracks[1].pitch_env.decay_seconds == 0.001);
    CHECK(wild.state->tracks[2].pitch_env.semitones == 0.0);
    CHECK(wild.state->tracks[2].pitch_env.decay_seconds == 2.0);
    // Its modulation targets go by stable names and come back.
    using P = pun::engine::SoundParam;
    pun::engine::SetState m;
    m.modulators.slots[0] = pun::engine::default_modulator_settings(pun::engine::ModType::lfo);
    for (const P p : {P::pitch_env, P::pitch_decay}) {
        pun::engine::ModAssignment a;
        a.modulator = 0;
        a.target = pun::engine::sound_address(4, p);
        a.from = -0.25f;
        a.to = 0.5f;
        m.modulators.assignments.push_back(a);
    }
    const std::string text = SetFile::to_json(m);
    CHECK(text.find("\"sound/5/pitch_env\"") != std::string::npos);
    CHECK(text.find("\"sound/5/pitch_decay\"") != std::string::npos);
    const auto mb = SetFile::from_json(text);
    REQUIRE(mb.state.has_value());
    CHECK(mb.state->modulators.assignments == m.modulators.assignments);
}

TEST_CASE("a set file that can't be opened says why", "[sets][file]")
{
    TempDir t;

    SECTION("missing")
    {
        const auto r = SetFile::read(t.dir / "nothing.punset");
        CHECK_FALSE(r.state.has_value());
        CHECK(r.reason == reason::not_found);
    }
    SECTION("not a zip")
    {
        const fs::path p = t.dir / "text.punset";
        write_bytes(p, "this is not a zip file at all");
        const auto r = SetFile::read(p);
        CHECK_FALSE(r.state.has_value());
        CHECK(r.reason == reason::not_a_zip);

        write_bytes(p, "PK but broken");
        CHECK(SetFile::read(p).reason == reason::not_a_zip);
    }
    SECTION("no set.json")
    {
        const fs::path p = t.dir / "other.punset";
        write_zip(p, "readme.txt", "hello");
        const auto r = SetFile::read(p);
        CHECK_FALSE(r.state.has_value());
        CHECK(r.reason == reason::no_set_json);
    }
    SECTION("broken JSON")
    {
        const fs::path p = t.dir / "broken.punset";
        write_zip(p, "set.json", "{ \"format\": 1, \"transport\": ");
        CHECK(SetFile::read(p).reason == reason::broken_json);
        write_zip(p, "set.json", "[1, 2, 3]");
        CHECK(SetFile::read(p).reason == reason::broken_json);
        write_zip(p, "set.json", "{ \"transport\": {} }"); // no format
        CHECK(SetFile::read(p).reason == reason::broken_json);
    }
    SECTION("a newer format")
    {
        const fs::path p = t.dir / "future.punset";
        write_zip(p, "set.json", "{ \"format\": 3, \"transport\": { \"tempo_bpm\": 100 } }");
        const auto r = SetFile::read(p);
        CHECK_FALSE(r.state.has_value());
        CHECK(r.reason == reason::newer_version);
        CHECK(r.reason == "MADE BY A NEWER VERSION");
    }
}

TEST_CASE("reading a set ignores unknown fields and clamps values", "[sets][file]")
{
    const auto r = SetFile::from_json(R"({
        "format": 1,
        "comment": "anything",
        "future_section": { "x": 1 },
        "transport": { "tempo_bpm": 5000, "beats_per_bar": -3, "beat_unit": 12, "swing": 0.5 }
    })");
    REQUIRE(r.state.has_value());
    CHECK(r.state->transport.tempo_bpm == pun::engine::set_tempo_max_bpm);
    CHECK(r.state->transport.beats_per_bar == pun::engine::set_beats_per_bar_min);
    CHECK(r.state->transport.beat_unit == 8);

    // Missing sections and fields, or the wrong type, keep their defaults.
    const auto bare = SetFile::from_json(R"({ "format": 1, "transport": { "tempo_bpm": "fast" } })");
    REQUIRE(bare.state.has_value());
    CHECK(*bare.state == SetState{});
    const auto low = SetFile::from_json(R"({ "format": 1, "transport": { "tempo_bpm": 3 } })");
    REQUIRE(low.state.has_value());
    CHECK(low.state->transport.tempo_bpm == pun::engine::set_tempo_min_bpm);
}

namespace {

using pun::engine::Sample;
using pun::engine::SetSound;
using pun::engine::SetTrack;

std::shared_ptr<const Sample> stereo_sample(double rate, std::size_t frames)
{
    std::vector<float> l(frames), r(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        l[i] = static_cast<float>(std::sin(0.03 * static_cast<double>(i))) * 0.7f;
        r[i] = static_cast<float>(std::cos(0.011 * static_cast<double>(i))) * 1.75f; // over full scale
    }
    r[3] = 1.0e-30f; // a tiny value and a huge one
    r[4] = -3.0e30f;
    return Sample::make_stereo(rate, l, r);
}

std::shared_ptr<const Sample> mono_sample(double rate, std::size_t frames)
{
    std::vector<float> v(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        v[i] = static_cast<float>(std::sin(0.0123 * static_cast<double>(i) * static_cast<double>(i % 7)));
    }
    return Sample::make_mono(rate, v);
}

// Every field of a track away from its default.
SetTrack rich_track(std::shared_ptr<const Sample> a, std::shared_ptr<const Sample> b)
{
    SetTrack t;
    t.a.audio = std::move(a);
    t.a.shaped = true;
    t.a.shape.start = 123;
    t.a.shape.end = 4567;
    t.a.shape.mode = pun::engine::TimeMode::bars;
    t.a.shape.speed = 0.7234567891234567;
    t.a.shape.bars = 1.0 / 3.0;
    t.a.shape.seconds = 2.718281828459045;
    t.a.shape.tempo_bpm = 133.37;
    t.a.shape.beats_per_bar = 7;
    t.a.shape.keep_pitch = false; // issue #188 (on by default)
    t.a.loop.on = true;
    t.a.loop.start = 1000;
    t.a.loop.end = 3000;
    t.a.loop.crossfade_ms = 12.345678901234567;
    t.a.root_key = 61;
    t.a.fine_tune_cents = -3.3333333333333335;
    t.a.root_by_hand = true;
    t.a.hand_pitch = 63.123456789012345;
    t.a.hand_semitones = -5.6234132519034912;
    t.b.audio = std::move(b);
    t.b.root_key = 48;
    t.b.fine_tune_cents = 0.1;
    t.b.loop.on = true;
    t.b.loop.end = 200;
    t.b.loop.crossfade_ms = 0.0;
    t.b.shape.seconds = 0.00002345; // kept though B isn't shaped
    t.a.slices.play = pun::engine::PlayMode::slices; // issue #183
    const std::int64_t markers[] = {123, 900, 2000, 4000};
    t.a.slices.set_markers(markers);
    t.a.slices.choke = true;
    t.b.slices.one_shot = true;
    t.amp.attack_seconds = 0.0021;
    t.amp.decay_seconds = 1.0e-7;
    t.amp.sustain_level = 0.123456789f;
    t.amp.release_seconds = 29.5;
    t.filter.type = pun::engine::FilterType::band_pass;
    t.filter.cutoff_hz = 1234.5678;
    t.filter.resonance = 0.987654321f;
    t.filter.env_octaves = -2.25;
    t.filter.envelope.attack_seconds = 0.0123; // the filter envelope (ADR 0174)
    t.filter.envelope.decay_seconds = 2.5e-6;
    t.filter.envelope.sustain_level = 0.765432109f;
    t.filter.envelope.release_seconds = 12.75;
    t.filter.env_velocity = 0.33333334f;
    t.resampler = pun::engine::ResamplerKind::linear;
    t.may_play_uncached = false;
    t.direction = pun::engine::PlayDirection::ping_pong;
    t.b_direction = pun::engine::PlayDirection::reverse; // issue #442
    t.tape.on = true;
    t.tape.length_seconds = 3.25;
    t.tape.rewind_seconds = 0.75;
    t.tape.mode = pun::engine::TapeMode::resume;
    t.tape_b.on = true; // issue #443: B's own
    t.tape_b.length_seconds = 0.625;
    t.tape_b.rewind_seconds = 1.875;
    t.b_offset_semitones = 12;
    t.balance = 0.8765432f;
    return t;
}

void check_same_samples(const Sample& x, const Sample& y)
{
    REQUIRE(x.sample_rate() == y.sample_rate());
    REQUIRE(x.channel_count() == y.channel_count());
    REQUIRE(x.frames() == y.frames());
    for (std::uint32_t c = 0; c < x.channel_count(); ++c) {
        CHECK(std::memcmp(x.channel(c), y.channel(c), static_cast<std::size_t>(x.frames()) * sizeof(float)) == 0);
    }
}

std::vector<std::string> sample_entries(const fs::path& path)
{
    std::vector<std::string> names;
    juce::ZipFile zip(to_juce(path));
    for (int i = 0; i < zip.getNumEntries(); ++i) {
        const auto name = zip.getEntry(i)->filename;
        if (name.startsWith("samples/") && name != "samples/") {
            names.push_back(name.toStdString());
        }
    }
    return names;
}

std::string entry_text(const fs::path& path, const char* entry)
{
    juce::ZipFile zip(to_juce(path));
    const auto* e = zip.getEntry(entry);
    REQUIRE(e != nullptr);
    std::unique_ptr<juce::InputStream> in(zip.createStreamForEntry(*e));
    return in->readEntireStreamAsString().toStdString();
}

pun::engine::EngineConfig manual_config()
{
    pun::engine::EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

void settle(pun::engine::Engine& engine)
{
    while (engine.render_shape_next() || engine.analyze_key_next()) {
    }
}

} // namespace

TEST_CASE("a set saved in 3/4 opens in 3/4 through a set file", "[sets][file][meter]")
{
    TempDir t;
    const fs::path path = t.dir / "Waltz.punk3";
    pun::engine::Engine a(manual_config());
    a.prepare(48000.0, 512);
    REQUIRE(a.push_command(pun::engine::Command::make_set_beats_per_bar(3)));
    REQUIRE(SetFile::write(path, a.capture_set()).ok);

    const auto read = SetFile::read(path);
    REQUIRE(read.state.has_value());
    CHECK(read.state->transport.beats_per_bar == 3);
    CHECK(read.state->transport.beat_unit == 4);
    pun::engine::Engine b(manual_config());
    b.prepare(48000.0, 512);
    REQUIRE(b.restore_set(*read.state));
    std::vector<float> l(512);
    std::vector<float> r(512);
    float* outputs[] = {l.data(), r.data()};
    b.render(outputs, 2, 512); // the first frame is bar 0's bar line: from there
    CHECK(b.beats_per_bar() == 3);
    CHECK(b.capture_set().transport.beats_per_bar == 3);
}

TEST_CASE("every field of a set's tracks round-trips through a .punset file, the audio bit-exact", "[sets][file]")
{
    TempDir t;
    const fs::path path = t.dir / "tracks.punset";
    SetState s;
    s.tracks.resize(4);
    s.tracks[0] = rich_track(stereo_sample(44100.0, 5000), mono_sample(96000.0, 777));
    s.tracks[2] = rich_track(mono_sample(22050.0, 1), stereo_sample(48000.0, 70000)); // more than one WAV chunk
    s.tracks[2].a.root_by_hand = false;
    s.tracks[2].a.hand_pitch = 60.0;
    s.tracks[2].a.hand_semitones = 0.0;
    s.tracks[3].amp.release_seconds = 2.0; // settings without sounds
    pun::engine::clamp_set_state(s);
    REQUIRE(s.tracks[0].a.root_by_hand); // the state is in range as it is

    REQUIRE(SetFile::write(path, s).ok);
    const auto read = SetFile::read(path);
    REQUIRE(read.state.has_value());
    const SetState& r = *read.state;
    REQUIRE(r.tracks.size() == 4);
    CHECK(r == s);
    for (std::size_t i = 0; i < 4; ++i) {
        const SetTrack& x = s.tracks[i];
        const SetTrack& y = r.tracks[i];
        CHECK(x.a == y.a);
        CHECK(x.b == y.b);
        CHECK(x.a.shape == y.a.shape);
        CHECK(x.a.loop == y.a.loop);
        CHECK(x.a.hand_pitch == y.a.hand_pitch);
        CHECK(x.a.hand_semitones == y.a.hand_semitones);
        CHECK(x.b.shape == y.b.shape);
        CHECK(x.amp == y.amp);
        CHECK(x.filter == y.filter);
        CHECK(x.tape == y.tape);
        CHECK(x.tape_b == y.tape_b);
        CHECK(x.resampler == y.resampler);
        CHECK(x.direction == y.direction);
        CHECK(x.b_direction == y.b_direction); // issue #442
        CHECK(x.may_play_uncached == y.may_play_uncached);
        CHECK(x.b_offset_semitones == y.b_offset_semitones);
        CHECK(x.balance == y.balance);
        for (const auto* pair : {&x.a, &x.b}) {
            const SetSound& other = pair == &x.a ? y.a : y.b;
            REQUIRE((pair->audio == nullptr) == (other.audio == nullptr));
            if (pair->audio != nullptr) {
                check_same_samples(*pair->audio, *other.audio);
            }
        }
    }
    CHECK(r.tracks[1].empty());
    CHECK(r.tracks[3].amp.release_seconds == 2.0);
    CHECK(sample_entries(path).size() == 4);

    // set.json names each sound's sample and describes it.
    const juce::var json = juce::JSON::parse(juce::String(entry_text(path, "set.json")));
    CHECK(json["tracks"][0]["a"]["audio"].toString() == "0001.wav");
    CHECK(json["tracks"][0]["b"]["audio"].toString() == "0002.wav");
    CHECK(json["tracks"][2]["a"]["audio"].toString() == "0003.wav");
    CHECK_FALSE(json["tracks"][1]["a"].hasProperty("audio"));
    CHECK(static_cast<int>(json["samples"][1]["channels"]) == 1);
    CHECK(static_cast<double>(json["samples"][1]["sample_rate"]) == 96000.0);
    CHECK(json["tracks"][0]["filter"]["type"].toString() == "band_pass");
    CHECK(json["tracks"][0]["direction"].toString() == "ping_pong");
    CHECK(static_cast<double>(json["tracks"][0]["filter_env"]["release_seconds"]) == 12.75);
    CHECK(static_cast<double>(json["tracks"][0]["filter_env"]["vel"]) == static_cast<double>(0.33333334f));

    // The WAVs are 32-bit float, stored.
    {
        juce::ZipFile zip(to_juce(path));
        const auto* e = zip.getEntry("samples/0001.wav");
        REQUIRE(e != nullptr);
        CHECK(e->uncompressedSize > 5000u * 2u * 4u);
        std::unique_ptr<juce::InputStream> in(zip.createStreamForEntry(*e));
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatReader> reader(wav.createReaderFor(in.release(), true));
        REQUIRE(reader != nullptr);
        CHECK(reader->usesFloatingPointData);
        CHECK(reader->bitsPerSample == 32);
        CHECK(reader->numChannels == 2);
        CHECK(reader->sampleRate == 44100.0);
    }
}

TEST_CASE("a sample shared by sounds is written once and shared again when read", "[sets][file]")
{
    TempDir t;
    const fs::path path = t.dir / "shared.punset";
    const auto shared = stereo_sample(48000.0, 3000);
    const auto own = mono_sample(48000.0, 500);
    SetState s;
    s.tracks.resize(3);
    s.tracks[0].a.audio = shared; // A and B of one track
    s.tracks[0].b.audio = shared;
    s.tracks[0].b.shaped = true;
    s.tracks[2].a.audio = own;
    s.tracks[2].b.audio = shared; // and another track
    REQUIRE(SetFile::write(path, s).ok);

    const auto entries = sample_entries(path);
    CHECK(entries == std::vector<std::string>{"samples/0001.wav", "samples/0002.wav"});
    const auto read = SetFile::read(path);
    REQUIRE(read.state.has_value());
    const auto& r = read.state->tracks;
    CHECK(*read.state == s);
    REQUIRE(r[0].a.audio != nullptr);
    CHECK(r[0].a.audio == r[0].b.audio);
    CHECK(r[0].a.audio == r[2].b.audio);
    CHECK(r[2].a.audio != r[0].a.audio);
    check_same_samples(*r[0].a.audio, *shared);
}

TEST_CASE("a set whose sample is missing or damaged can't be opened", "[sets][file]")
{
    TempDir t;
    const fs::path good = t.dir / "good.punset";
    SetState s;
    s.tracks.resize(1);
    s.tracks[0].a.audio = mono_sample(48000.0, 1000);
    REQUIRE(SetFile::write(good, s).ok);
    const std::string json = entry_text(good, "set.json");

    SECTION("missing")
    {
        const fs::path p = t.dir / "missing.punset";
        write_zip(p, "set.json", json);
        const auto r = SetFile::read(p);
        CHECK_FALSE(r.state.has_value());
        CHECK(r.reason == reason::missing_sample);
    }
    SECTION("damaged")
    {
        const fs::path p = t.dir / "damaged.punset";
        std::error_code ec;
        fs::remove(p, ec);
        juce::ZipFile::Builder zip;
        const std::string junk = "RIFF but no WAV in here at all";
        zip.addEntry(std::make_unique<juce::MemoryInputStream>(json.data(), json.size(), true), 0, "set.json",
                     juce::Time::getCurrentTime());
        zip.addEntry(std::make_unique<juce::MemoryInputStream>(junk.data(), junk.size(), true), 0,
                     "samples/0001.wav", juce::Time::getCurrentTime());
        {
            juce::FileOutputStream out(to_juce(p));
            REQUIRE(out.openedOk());
            REQUIRE(zip.writeToStream(out, nullptr));
        }
        const auto r = SetFile::read(p);
        CHECK_FALSE(r.state.has_value());
        CHECK(r.reason == reason::bad_sample);
    }
}

TEST_CASE("a set saved and opened renders as the original does", "[sets][file]")
{
    using pun::engine::Command;
    using pun::engine::Engine;
    using pun::engine::SoundSlot;
    TempDir t;
    const fs::path path = t.dir / "render.punset";

    const auto source = stereo_sample(48000.0, 48000);
    pun::engine::SamplerZone zone;
    zone.source = source;
    zone.sample = source;
    zone.shape.start = 2000;
    zone.shape.speed = 1.25;
    zone.loop.on = true;
    zone.loop.start = 10000;
    zone.loop.end = 30000;
    zone.filter.type = pun::engine::FilterType::low_pass;
    zone.filter.cutoff_hz = 2500.0;
    zone.amp.release_seconds = 0.05;
    zone.b.sample = pun::test::sine_sample(220.0, 48000.0, 0.5, 0.3);
    zone.b.root_key = 62;
    zone.balance = 0.4f;

    Engine original(manual_config());
    original.prepare(48000.0, 64);
    auto snapshot = std::make_unique<pun::engine::ProjectSnapshot>();
    snapshot->zone = zone;
    original.publish(1, std::move(snapshot));
    settle(original);
    REQUIRE(original.set_root(1, 62, 0.0, SoundSlot::a));
    settle(original);
    // The mixer and FX (issue #137): a channel, an effect, a MIDI effect, a
    // DELAY and a REVERB (the sends and returns until issue #221), the master.
    REQUIRE(original.set_track_level(1, -2.5f));
    REQUIRE(original.set_track_pan(1, -0.3f));
    REQUIRE(original.set_track_fx(1, 0, pun::engine::EffectType::bitcrusher));
    REQUIRE(original.set_track_fx_mix(1, 0, 0.4f));
    REQUIRE(original.set_track_midi_fx(1, 0, pun::engine::MidiFxType::chord));
    REQUIRE(original.set_track_comp_on(1, true));
    REQUIRE(original.set_track_fx(1, 4, pun::engine::EffectType::delay));
    REQUIRE(original.set_track_fx_param(1, 4, pun::engine::DelayEffect::feedback, 0.7f));
    REQUIRE(original.set_track_fx(1, 5, pun::engine::EffectType::reverb));
    REQUIRE(original.set_track_fx_param(1, 5, pun::engine::ReverbEffect::size, 0.9f));
    original.set_master_comp_on(true);
    REQUIRE(original.set_master_level_db(4.5f)); // above 0 dB (ADR 0372)

    REQUIRE(SetFile::write(path, original.capture_set()).ok);
    const auto read = SetFile::read(path);
    REQUIRE(read.state.has_value());
    CHECK(read.state->master.level_db == 4.5f);
    Engine restored(manual_config());
    restored.prepare(48000.0, 64);
    REQUIRE(restored.restore_set(*read.state));
    settle(restored);
    CHECK(restored.capture_set() == original.capture_set());

    const auto play = [](Engine& engine) {
        std::vector<float> out, l(64), r(64);
        float* outputs[] = {l.data(), r.data()};
        REQUIRE(engine.push_command(Command::make_note_on(62, 1.0f, 0, 1)));
        for (int i = 0; i < 400; ++i) {
            if (i == 300) {
                REQUIRE(engine.push_command(Command::make_note_off(62, 0, 1)));
            }
            engine.render(outputs, 2, 64);
            out.insert(out.end(), l.begin(), l.end());
            out.insert(out.end(), r.begin(), r.end());
        }
        return out;
    };
    const auto a = play(original);
    const auto b = play(restored);
    REQUIRE(a.size() == b.size());
    float peak = 0.0f;
    for (const float v : a) {
        peak = std::max(peak, std::abs(v));
    }
    CHECK(peak > 0.1f);
    CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
}

TEST_CASE("a sound's slices round-trip through set.json; a set without them opens in KEYS", "[sets][file][slices]")
{
    // Issue #183 (ADR 0209): per sound, play, slices, one_shot and choke.
    SetState s;
    s.tracks.resize(2);
    pun::engine::SoundSlices& a = s.tracks[1].a.slices;
    a.play = pun::engine::PlayMode::slices;
    const std::int64_t markers[] = {0, 4410, 9000000000LL, 9000000001LL};
    a.set_markers(markers);
    a.one_shot = true;
    pun::engine::SoundSlices& b = s.tracks[1].b.slices;
    b.choke = true; // KEYS, with CHOKE kept for when it slices
    const std::int64_t b_markers[] = {7, 70};
    b.set_markers(b_markers);
    const std::string json = SetFile::to_json(s);
    const auto back = SetFile::from_json(json);
    REQUIRE(back.state.has_value());
    REQUIRE(back.state->tracks.size() == 2);
    CHECK(back.state->tracks[0].a.slices == pun::engine::SoundSlices{});
    CHECK(back.state->tracks[1].a.slices == a);
    CHECK(back.state->tracks[1].b.slices == b);
    const juce::var root = juce::JSON::parse(juce::String::fromUTF8(json.c_str()));
    CHECK(root["tracks"][1]["a"]["play"].toString() == "slices");
    CHECK(root["tracks"][1]["b"]["play"].toString() == "keys");
    CHECK(root["tracks"][1]["a"]["slices"].size() == 4);
    CHECK(static_cast<juce::int64>(root["tracks"][1]["a"]["slices"][2]) == 9000000000LL);

    // From before slicing: no fields, KEYS with no markers.
    const auto old = SetFile::from_json(R"({ "format": 1, "tracks": [ { "a": { "shaped": false } } ] })");
    REQUIRE(old.state.has_value());
    CHECK(old.state->tracks[0].a.slices == pun::engine::SoundSlices{});
    CHECK(old.state->tracks[0].b.slices == pun::engine::SoundSlices{});

    // Broken or wild: an unknown mode is KEYS; markers sorted, repeats and
    // non-numbers dropped, negatives at 0, at most 64.
    std::string many = R"({ "format": 1, "tracks": [ { "a": { "play": "sideways", "slices": [ 500, 20, "x", 20, -9 ],
        "one_shot": 1 }, "b": { "play": "slices", "slices": [)";
    for (int i = 0; i < 80; ++i) {
        many += (i > 0 ? "," : "") + std::to_string(1000 - i);
    }
    many += "] } } ] }";
    const auto wild = SetFile::from_json(many);
    REQUIRE(wild.state.has_value());
    const auto& wa = wild.state->tracks[0].a.slices;
    CHECK(wa.play == pun::engine::PlayMode::keys);
    CHECK(std::vector<std::int64_t>(wa.markers().begin(), wa.markers().end()) == std::vector<std::int64_t>{0, 20, 500});
    const auto& wb = wild.state->tracks[0].b.slices;
    CHECK(wb.play == pun::engine::PlayMode::slices);
    REQUIRE(wb.count == 64);
    CHECK(wb.starts[0] == 937);
    CHECK(wb.starts[63] == 1000);
    // The engine keeps them as set (capture after restore).
    pun::engine::Engine engine(manual_config());
    engine.prepare(48000.0, 64);
    REQUIRE(engine.restore_set(*back.state));
    settle(engine);
    const SetState captured = engine.capture_set();
    REQUIRE(captured.tracks.size() >= 2);
    CHECK(captured.tracks[1].a.slices == a);
    CHECK(captured.tracks[1].b.slices == b);
    const auto zone = engine.track_zone(1);
    REQUIRE(zone.has_value());
    CHECK(zone->slices == a);
    CHECK(zone->b.slices == b);
}

TEST_CASE("a set from before slicing renders bit-identically to one saved in KEYS with markers", "[sets][file][slices]")
{
    // Issue #183: KEYS ignores the markers, ONE-SHOT and CHOKE; a set
    // without them opens in KEYS and plays exactly as before.
    using pun::engine::Command;
    using pun::engine::Engine;
    const auto source = stereo_sample(48000.0, 24000);
    SetState plain;
    plain.tracks.resize(1);
    pun::engine::SetTrack& t = plain.tracks[0];
    t.a.audio = source; // played as given, from its root
    t.a.root_key = 60;
    t.amp.release_seconds = 0.05;
    t.direction = pun::engine::PlayDirection::reverse;
    // The old set, as the file has it: no slicing fields at all.
    const std::string json = SetFile::to_json(plain);
    juce::var root = juce::JSON::parse(juce::String::fromUTF8(json.c_str()));
    for (const char* who : {"a", "b"}) {
        auto* o = root["tracks"][0][who].getDynamicObject();
        REQUIRE(o != nullptr);
        for (const char* field : {"play", "slices", "one_shot", "choke"}) {
            o->removeProperty(field);
        }
    }
    const auto old = SetFile::from_json(juce::JSON::toString(root).toStdString());
    REQUIRE(old.state.has_value());
    SetState marked = plain;
    const std::int64_t markers[] = {1000, 5000, 9000};
    marked.tracks[0].a.slices.set_markers(markers);
    marked.tracks[0].a.slices.one_shot = true;
    marked.tracks[0].a.slices.choke = true;
    const auto with = SetFile::from_json(SetFile::to_json(marked));
    REQUIRE(with.state.has_value());
    CHECK(with.state->tracks[0].a.slices.count == 3);

    const auto play = [](const SetState& set) {
        Engine engine(manual_config());
        engine.prepare(48000.0, 64);
        REQUIRE(engine.restore_set(set));
        settle(engine);
        std::vector<float> out, l(64), r(64);
        float* outputs[] = {l.data(), r.data()};
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
        REQUIRE(engine.push_command(Command::make_note_on(61, 1.0f, 30, 0)));
        for (int i = 0; i < 300; ++i) {
            if (i == 100) {
                REQUIRE(engine.push_command(Command::make_note_off(60, 0, 0)));
            }
            engine.render(outputs, 2, 64);
            out.insert(out.end(), l.begin(), l.end());
            out.insert(out.end(), r.begin(), r.end());
        }
        return out;
    };
    // set.json names the audio; the zip holds it (from_json reads no zip).
    SetState old_set = *old.state;
    SetState with_set = *with.state;
    old_set.tracks[0].a.audio = source;
    with_set.tracks[0].a.audio = source;
    const auto a = play(old_set);
    const auto b = play(with_set);
    const auto c = play(plain);
    REQUIRE(a.size() == b.size());
    float peak = 0.0f;
    for (const float v : a) {
        peak = std::max(peak, std::abs(v));
    }
    CHECK(peak > 0.1f);
    CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
    CHECK(std::memcmp(a.data(), c.data(), a.size() * sizeof(float)) == 0);
}

TEST_CASE("every double in set.json reads back exactly", "[sets][file]")
{
    std::uint64_t seed = 0x9e3779b97f4a7c15ull;
    const auto next = [&] {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        return static_cast<double>(seed >> 11) / static_cast<double>(1ull << 53); // [0, 1)
    };
    SetState s;
    s.tracks.resize(200);
    for (auto& t : s.tracks) {
        // Every magnitude from 1e-9 up, each with all 53 bits in use.
        t.amp.attack_seconds = std::pow(10.0, -9.0 + 10.0 * next()) * (1.0 + next());
        t.amp.decay_seconds = next() * 1.0e-3;
        t.amp.release_seconds = next() * 30.0;
        t.filter.cutoff_hz = 20.0 + next() * 19980.0;
        t.filter.env_octaves = -10.0 + 20.0 * next();
        t.filter.envelope.attack_seconds = next() * 30.0;
        t.filter.envelope.release_seconds = std::pow(10.0, -9.0 + 10.0 * next());
        t.filter.env_velocity = static_cast<float>(next());
        t.a.shape.bars = std::pow(10.0, -4.0 + 9.0 * next());
        t.a.shape.seconds = next();
        t.balance = static_cast<float>(next());
    }
    pun::engine::clamp_set_state(s);
    const auto r = SetFile::from_json(SetFile::to_json(s));
    REQUIRE(r.state.has_value());
    CHECK(*r.state == s);
}

// ---- the mixer and FX (issue #137) ------------------------------------------

namespace {

using pun::engine::EffectType;
using pun::engine::MidiFxType;
using pun::engine::SetChannel;

constexpr float minus_inf = -std::numeric_limits<float>::infinity();

// Every mixer and FX field away from its default (and in range).
SetState rich_mixer()
{
    SetState s;
    s.channels.resize(4);
    SetChannel& c = s.channels[0];
    c.level_db = -3.25f;
    c.pan = 0.1f;
    c.mute = true;
    c.solo = true; // issue #176
    c.comp.on = true;
    c.comp.auto_makeup = true;
    c.comp.params = {-33.3f, 7.0f, 0.7f, 1234.5f, 3.5f, 11.0f};
    // All 8 slots (ADR 0245).
    const EffectType types[] = {EffectType::tremolo, EffectType::distortion, EffectType::bitcrusher,
                                EffectType::filter,  EffectType::lofi,       EffectType::autopan,
                                EffectType::filter,  EffectType::tremolo};
    static_assert(std::size(types) == pun::engine::fx_slot_count);
    for (std::size_t i = 0; i < pun::engine::fx_slot_count; ++i) {
        auto& slot = c.fx.slots[i];
        slot.type = types[i];
        slot.on = i % 2 == 0;
        slot.mix = 0.1f + 0.1f * static_cast<float>(i);
        for (std::size_t k = 0; k < pun::engine::effect_param_count; ++k) {
            slot.params[k] = 0.3f * static_cast<float>(k + 1) + static_cast<float>(i) / 7.0f;
        }
    }
    c.fx.bypass = true;
    const MidiFxType midi[] = {MidiFxType::arp, MidiFxType::chord, MidiFxType::none, MidiFxType::offset};
    for (std::size_t i = 0; i < pun::engine::midi_fx_slot_count; ++i) {
        auto& slot = c.midi_fx.slots[i];
        if (midi[i] == MidiFxType::none) {
            continue;
        }
        slot.type = midi[i];
        slot.on = i != 1;
        for (std::size_t k = 0; k < pun::engine::midi_fx_param_count; ++k) {
            slot.params[k] = static_cast<float>(k) - 0.5f * static_cast<float>(i);
        }
    }
    c.midi_fx.bypass = true;
    s.channels[1].fx.slots[3] = {EffectType::pass_through, true, 1.0f,
                                 pun::engine::default_effect_params(EffectType::pass_through).values};
    s.channels[2].level_db = minus_inf;
    s.channels[3].midi_fx.slots[0] = {MidiFxType::pass_through, true, {}};

    s.master.comp.on = true;
    s.master.comp.params = {-1.0f, 20.0f, 100.0f, 5.0f, 24.0f, 0.0f};
    s.master.limit_on = false;
    s.master.limit_true_peak = false;
    s.master.limit = {-11.5f, 999.0f, 4.75f};
    s.master.level_db = minus_inf;
    return s;
}

} // namespace

TEST_CASE("every mixer and FX field round-trips through a .punset file", "[sets][file]")
{
    TempDir t;
    const fs::path path = t.dir / "mixer.punset";
    SetState s = rich_mixer();
    const SetState unclamped = s;
    pun::engine::clamp_set_state(s);
    REQUIRE(s == unclamped); // the state is in range as it is

    const auto from_text = SetFile::from_json(SetFile::to_json(s));
    REQUIRE(from_text.state.has_value());
    CHECK(*from_text.state == s);

    REQUIRE(SetFile::write(path, s).ok);
    const auto read = SetFile::read(path);
    REQUIRE(read.state.has_value());
    const SetState& r = *read.state;
    REQUIRE(r.channels.size() == 4);
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK(r.channels[i].level_db == s.channels[i].level_db);
        CHECK(r.channels[i].comp == s.channels[i].comp);
        CHECK(r.channels[i].fx == s.channels[i].fx);
        CHECK(r.channels[i].midi_fx == s.channels[i].midi_fx);
        CHECK(r.channels[i] == s.channels[i]);
    }
    CHECK_FALSE(read.legacy.present); // issue #221: nothing of sends or returns written
    CHECK(r.master == s.master);
    CHECK(r == s);

    // Effect types by name, never an enum's value; -inf as "-inf"; an
    // empty slot as null; parameters by name.
    const juce::var json = juce::JSON::parse(juce::String(entry_text(path, "set.json")));
    const juce::var& fx = json["channels"][0]["fx"]["slots"];
    CHECK(fx[0]["type"].toString() == "tremolo");
    CHECK(fx[1]["type"].toString() == "distortion");
    CHECK(fx[2]["type"].toString() == "bitcrusher");
    CHECK(fx[3]["type"].toString() == "filter");
    CHECK(fx.size() == 8); // ADR 0245: 8 slots written
    CHECK(fx[4]["type"].toString() == "lofi");
    CHECK(fx[7]["type"].toString() == "tremolo");
    CHECK(json["channels"][1]["fx"]["slots"].size() == 8);
    CHECK(json["channels"][1]["fx"]["slots"][7].isVoid());
    CHECK(fx[0]["params"].size() == 8);
    CHECK(json["channels"][1]["fx"]["slots"][3]["type"].toString() == "test");
    CHECK(json["channels"][1]["fx"]["slots"][0].isVoid());
    const juce::var& midi = json["channels"][0]["midi_fx"]["slots"];
    CHECK(midi[0]["type"].toString() == "arp");
    CHECK(midi[1]["type"].toString() == "chord");
    CHECK(midi[2].isVoid());
    CHECK(midi[3]["type"].toString() == "offset");
    CHECK(json["channels"][2]["level_db"].toString() == "-inf");
    // Issue #221 (ADR 0245): no sends and no returns in the file.
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK_FALSE(json["channels"][static_cast<int>(i)].hasProperty("sends"));
    }
    CHECK_FALSE(json.hasProperty("returns"));
    CHECK(static_cast<double>(json["master"]["limit"]["lookahead_ms"]) == 4.75);
    CHECK(static_cast<double>(json["channels"][0]["comp"]["threshold_db"]) == static_cast<double>(-33.3f));
    CHECK(json["master"]["level_db"].toString() == "-inf");
    CHECK(static_cast<bool>(json["channels"][0]["solo"])); // issue #176
    CHECK_FALSE(static_cast<bool>(json["channels"][1]["solo"]));
}

TEST_CASE("a GLIDE MIDI effect round-trips through set.json as type glide", "[sets][file][glide]")
{
    using pun::engine::GlideMidiEffect;
    using pun::engine::MidiFxType;
    SetState s = rich_mixer();
    auto& slot = s.channels[2].midi_fx.slots[1];
    slot.type = MidiFxType::glide;
    slot.on = true;
    slot.params = pun::engine::default_midi_fx_params(MidiFxType::glide).values;
    slot.params[GlideMidiEffect::time] = 432.5f;
    slot.params[GlideMidiEffect::sync] = 4.0f;
    slot.params[GlideMidiEffect::hold] = 1.0f;
    const std::string text = SetFile::to_json(s);
    const juce::var json = juce::JSON::parse(juce::String(text));
    CHECK(json["channels"][2]["midi_fx"]["slots"][1]["type"].toString() == "glide");
    const auto read = SetFile::from_json(text);
    REQUIRE(read.state.has_value());
    CHECK(read.state->channels[2].midi_fx == s.channels[2].midi_fx);
    CHECK(*read.state == s);
}

TEST_CASE("a CHORD's played order round-trips through set.json; an old set has none", "[sets][file][chorder]")
{
    using pun::engine::ChorderMidiEffect;
    using C = ChorderMidiEffect;
    SetState s = rich_mixer();
    auto& slot = s.channels[2].midi_fx.slots[1];
    slot.type = MidiFxType::chord;
    slot.on = true;
    slot.params = pun::engine::default_midi_fx_params(MidiFxType::chord).values;
    slot.params[C::shape] = static_cast<float>(C::shape_custom);
    slot.params[C::custom] = static_cast<float>((1u << 24) - 1u); // every interval: the widest mask
    slot.params[C::order_mask] = static_cast<float>((1u << 24) - 1u);
    slot.params[C::order] = static_cast<float>(C::order_count - 1); // the largest code
    slot.params[C::strum_dir] = static_cast<float>(C::dir_played);
    const std::string text = SetFile::to_json(s);
    const auto read = SetFile::from_json(text);
    REQUIRE(read.state.has_value());
    CHECK(read.state->channels[2].midi_fx == s.channels[2].midi_fx);
    CHECK(read.state->channels[2].midi_fx.slots[1].params[C::order] == 40319.0f);
    CHECK(read.state->channels[2].midi_fx.slots[1].params[C::order_mask] == 16777215.0f);
    CHECK(*read.state == s);

    // A set saved before (9 parameters): no order, PLAYED plays as UP.
    juce::var json = juce::JSON::parse(juce::String(text));
    juce::var params = json["channels"][2]["midi_fx"]["slots"][1]["params"];
    REQUIRE(params.size() == static_cast<int>(pun::engine::midi_fx_param_count));
    params.getArray()->removeRange(9, 2);
    const auto old = SetFile::from_json(juce::JSON::toString(json).toStdString());
    REQUIRE(old.state.has_value());
    const auto& p = old.state->channels[2].midi_fx.slots[1].params;
    CHECK(p[C::strum_dir] == static_cast<float>(C::dir_played));
    CHECK(p[C::order] == 0.0f);
    CHECK(p[C::order_mask] == 0.0f);
}

TEST_CASE("an ARP's rate MOD and source round-trip through set.json; an old set opens in SYNC", "[sets][file][arp-mod]")
{
    using A = pun::engine::ArpMidiEffect; // issue #303
    SetState s = rich_mixer();
    auto& slot = s.channels[2].midi_fx.slots[1];
    slot.type = pun::engine::MidiFxType::arp;
    slot.on = true;
    slot.params = pun::engine::default_midi_fx_params(slot.type).values;
    slot.params[A::rate_mode] = static_cast<float>(A::rate_mod);
    slot.params[A::source] = 15.0f; // M16
    const std::string text = SetFile::to_json(s);
    const auto read = SetFile::from_json(text);
    REQUIRE(read.state.has_value());
    CHECK(*read.state == s);

    // A set saved before #289 (9 parameters).
    juce::var json = juce::JSON::parse(juce::String(text));
    juce::var params = json["channels"][2]["midi_fx"]["slots"][1]["params"];
    params.getArray()->removeRange(9, 2);
    const auto old = SetFile::from_json(juce::JSON::toString(json).toStdString());
    REQUIRE(old.state.has_value());
    const auto& p = old.state->channels[2].midi_fx.slots[1].params;
    CHECK(p[A::rate_mode] == static_cast<float>(A::rate_sync));
    CHECK(p[A::source] == 0.0f);
}

TEST_CASE("an OFFSET's SLIDE round-trips through set.json; an old set opens at 80 ms", "[sets][file][offset-slide]")
{
    using O = pun::engine::OffsetMidiEffect; // issue #323, ADR 0358
    for (const float slide : {0.0f, 80.0f, 1234.0f, 2000.0f}) {
        CAPTURE(slide);
        SetState s = rich_mixer();
        auto& slot = s.channels[3].midi_fx.slots[2];
        slot.type = pun::engine::MidiFxType::offset;
        slot.on = true;
        slot.params = pun::engine::default_midi_fx_params(slot.type).values;
        slot.params[O::offset] = 7.0f;
        slot.params[O::slide] = slide;
        const std::string text = SetFile::to_json(s);
        const auto read = SetFile::from_json(text);
        REQUIRE(read.state.has_value());
        CHECK(*read.state == s);

        // A set saved before it: an unused 0 in its place, no "slide_ms".
        juce::var json = juce::JSON::parse(juce::String(text));
        juce::var old_slot = json["channels"][3]["midi_fx"]["slots"][2];
        old_slot["params"].getArray()->set(static_cast<int>(O::slide), 0.0);
        old_slot.getDynamicObject()->removeProperty("slide_ms");
        const auto old = SetFile::from_json(juce::JSON::toString(json).toStdString());
        REQUIRE(old.state.has_value());
        CHECK(old.state->channels[3].midi_fx.slots[2].params[O::slide] == 80.0f);
        CHECK(old.state->channels[3].midi_fx.slots[2].params[O::offset] == 7.0f);
    }
}

TEST_CASE("an ARP's Velocity round-trips through set.json; an old set opens at 100%", "[sets][file][arp-velocity]")
{
    using A = pun::engine::ArpMidiEffect; // issue #304
    for (const float velocity : {0.0f, 0.3f, 1.0f}) {
        CAPTURE(velocity);
        SetState s = rich_mixer();
        auto& slot = s.channels[2].midi_fx.slots[1];
        slot.type = pun::engine::MidiFxType::arp;
        slot.on = true;
        slot.params = pun::engine::default_midi_fx_params(slot.type).values;
        slot.params[A::velocity] = velocity;
        const std::string text = SetFile::to_json(s);
        const auto read = SetFile::from_json(text);
        REQUIRE(read.state.has_value());
        CHECK(*read.state == s);

        // A set saved before it: an unused 0 in its place, no "velocity".
        juce::var json = juce::JSON::parse(juce::String(text));
        juce::var old_slot = json["channels"][2]["midi_fx"]["slots"][1];
        old_slot["params"].getArray()->set(static_cast<int>(A::velocity), 0.0);
        old_slot.getDynamicObject()->removeProperty("velocity");
        const auto old = SetFile::from_json(juce::JSON::toString(json).toStdString());
        REQUIRE(old.state.has_value());
        CHECK(old.state->channels[2].midi_fx.slots[1].params[A::velocity] == 1.0f);
    }
}

TEST_CASE("a LO-FI effect round-trips through set.json as type lofi", "[sets][file][lofi]")
{
    using pun::engine::LofiEffect;
    SetState s = rich_mixer();
    auto& slot = s.channels[3].fx.slots[2]; // issue #192
    slot.type = EffectType::lofi;
    slot.on = true;
    slot.mix = 0.625f;
    slot.params = pun::engine::default_effect_params(EffectType::lofi).values;
    slot.params[LofiEffect::age] = 0.75f;
    slot.params[LofiEffect::wow] = 0.125f;
    slot.params[LofiEffect::hiss] = 0.3f;
    slot.params[LofiEffect::low_pass] = 0.9f;
    slot.params[LofiEffect::high_pass] = 0.2f;
    const std::string text = SetFile::to_json(s);
    const juce::var json = juce::JSON::parse(juce::String(text));
    CHECK(json["channels"][3]["fx"]["slots"][2]["type"].toString() == "lofi");
    const auto read = SetFile::from_json(text);
    REQUIRE(read.state.has_value());
    CHECK(read.state->channels[3].fx == s.channels[3].fx);
    CHECK(*read.state == s);
}

TEST_CASE("an AUTOPAN effect round-trips through set.json as type autopan", "[sets][file][autopan]")
{
    using pun::engine::AutopanEffect;
    SetState s = rich_mixer();
    auto& slot = s.channels[2].fx.slots[1]; // issue #214
    slot.type = EffectType::autopan;
    slot.on = true;
    slot.mix = 0.75f;
    slot.params = pun::engine::default_effect_params(EffectType::autopan).values;
    slot.params[AutopanEffect::division] = 0.0f; // 4 BARS
    slot.params[AutopanEffect::feel] = 2.0f;
    slot.params[AutopanEffect::depth] = 0.875f;
    slot.params[AutopanEffect::shape] = static_cast<float>(AutopanEffect::random);
    slot.params[AutopanEffect::phase] = 180.0f;
    slot.params[AutopanEffect::on_scene_launch] = 0.0f;
    const std::string text = SetFile::to_json(s);
    const juce::var json = juce::JSON::parse(juce::String(text));
    CHECK(json["channels"][2]["fx"]["slots"][1]["type"].toString() == "autopan");
    const auto read = SetFile::from_json(text);
    REQUIRE(read.state.has_value());
    CHECK(read.state->channels[2].fx == s.channels[2].fx);
    CHECK(*read.state == s);
}

TEST_CASE("a Rate MOD and its source round-trip through set.json; an older set has M1", "[sets][file][rate_mod]")
{
    using pun::engine::TremoloEffect;
    SetState s = rich_mixer(); // issue #302
    auto& slots = s.channels[2].fx.slots;
    slots[1] = {EffectType::tremolo, true, 1.0f, pun::engine::default_effect_params(EffectType::tremolo).values, 4};
    slots[1].params[TremoloEffect::rate_mode] = 2.0f;
    slots[2] = {EffectType::autopan, true, 1.0f, pun::engine::default_effect_params(EffectType::autopan).values, 15};
    slots[3] = {EffectType::filter, true, 1.0f, pun::engine::default_effect_params(EffectType::filter).values};
    const std::string text = SetFile::to_json(s);
    juce::var json = juce::JSON::parse(juce::String(text));
    const juce::var saved = json["channels"][2]["fx"]["slots"];
    CHECK(static_cast<int>(saved[1]["rate_source"]) == 5); // M5
    CHECK(static_cast<int>(saved[2]["rate_source"]) == 16);
    CHECK_FALSE(saved[3].hasProperty("rate_source"));
    const auto read = SetFile::from_json(text);
    REQUIRE(read.state.has_value());
    CHECK(*read.state == s);

    saved[1].getDynamicObject()->removeProperty("rate_source"); // as before #302
    saved[2].getDynamicObject()->setProperty("rate_source", 17);
    const auto old = SetFile::from_json(juce::JSON::toString(json).toStdString());
    REQUIRE(old.state.has_value());
    SetState want = s;
    want.channels[2].fx.slots[1].rate_source = 0;
    want.channels[2].fx.slots[2].rate_source = 0;
    CHECK(old.state->channels[2].fx == want.channels[2].fx);

    // In the engine: applied, and captured again.
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    REQUIRE(engine.restore_set(s));
    CHECK(engine.capture_channel(2).fx == s.channels[2].fx);
}

TEST_CASE("a REVERB effect round-trips through set.json as type reverb", "[sets][file][reverb]")
{
    using pun::engine::ReverbEffect;
    SetState s = rich_mixer();
    auto& slot = s.channels[1].fx.slots[6]; // issue #218
    slot.type = EffectType::reverb;
    slot.on = true;
    slot.mix = 0.375f;
    slot.params = pun::engine::default_effect_params(EffectType::reverb).values;
    slot.params[ReverbEffect::size] = 0.875f;
    slot.params[ReverbEffect::decay] = 7.5f;
    slot.params[ReverbEffect::pre_delay] = 42.0f;
    slot.params[ReverbEffect::damp] = 0.125f;
    slot.params[ReverbEffect::width] = 0.5f;
    slot.params[ReverbEffect::freeze] = 1.0f;
    slot.params[ReverbEffect::tail_on_stop] = 0.0f;
    const std::string text = SetFile::to_json(s);
    juce::var json = juce::JSON::parse(juce::String(text));
    CHECK(json["channels"][1]["fx"]["slots"][6]["type"].toString() == "reverb");
    const auto read = SetFile::from_json(text);
    REQUIRE(read.state.has_value());
    CHECK(read.state->channels[1].fx == s.channels[1].fx);
    CHECK(*read.state == s);

    // A slot without a Mix takes the type's default: 25% for a REVERB.
    REQUIRE(json["channels"][1]["fx"]["slots"][6].getDynamicObject() != nullptr);
    json["channels"][1]["fx"]["slots"][6].getDynamicObject()->removeProperty("mix");
    const auto no_mix = SetFile::from_json(juce::JSON::toString(json).toStdString());
    REQUIRE(no_mix.state.has_value());
    CHECK(no_mix.state->channels[1].fx.slots[6].mix == ReverbEffect::default_mix);
}

TEST_CASE("a set written with 4 TRACK FX slots opens with slots 5-8 empty; one saved now has 8",
          "[sets][file][fx]")
{
    // ADR 0245 (issue #216): sets from before 8 slots have 4 per chain.
    SetState s = rich_mixer();
    const juce::var json = juce::JSON::parse(juce::String(SetFile::to_json(s)));
    for (int i = 0; i < json["channels"].size(); ++i) {
        juce::Array<juce::var>* slots = json["channels"][i]["fx"]["slots"].getArray();
        REQUIRE(slots != nullptr);
        REQUIRE(slots->size() == 8);
        slots->resize(4);
    }
    const auto read = SetFile::from_json(juce::JSON::toString(json).toStdString());
    REQUIRE(read.state.has_value());
    for (std::size_t c = 0; c < s.channels.size(); ++c) {
        CAPTURE(c);
        const auto& fx = read.state->channels[c].fx;
        for (std::size_t i = 0; i < 4; ++i) {
            CHECK(fx.slots[i] == s.channels[c].fx.slots[i]);
        }
        for (std::size_t i = 4; i < pun::engine::fx_slot_count; ++i) {
            CHECK(fx.slots[i] == pun::engine::SetFxSlot{});
        }
        CHECK(fx.bypass == s.channels[c].fx.bypass);
    }

    // Into an engine: the first four slots as saved, 5-8 empty.
    pun::engine::Engine engine(manual_config());
    engine.prepare(48000.0, 256);
    REQUIRE(engine.set_track_fx(0, 6, EffectType::distortion)); // left over from before: emptied
    REQUIRE(engine.restore_set(*read.state));
    const auto chain = engine.track_fx(0);
    CHECK(chain.slots[0].type == EffectType::tremolo);
    CHECK(chain.slots[3].type == EffectType::filter);
    for (std::size_t i = 4; i < pun::engine::fx_slot_count; ++i) {
        CHECK(chain.slots[i].type == EffectType::none);
    }
    CHECK(engine.track_fx(1).slots[3].type == EffectType::pass_through);

    // Saved again: 8 slots, 5-8 null.
    const juce::var again = juce::JSON::parse(juce::String(SetFile::to_json(engine.capture_set())));
    const juce::var& slots = again["channels"][0]["fx"]["slots"];
    REQUIRE(slots.size() == 8);
    CHECK(slots[3]["type"].toString() == "filter");
    for (int i = 4; i < 8; ++i) {
        CHECK(slots[i].isVoid());
    }
}

TEST_CASE("a DELAY effect round-trips through set.json as type delay", "[sets][file][delay-fx]")
{
    SetState s = rich_mixer();
    auto& slot = s.channels[3].fx.slots[6]; // issue #217
    slot.type = EffectType::delay;
    slot.on = true;
    slot.mix = 0.3f;
    slot.params = pun::engine::default_effect_params(EffectType::delay).values;
    slot.params[1] = 13.0f;   // rate 1/32T
    slot.params[2] = 1234.5f; // FREE ms
    slot.params[3] = 0.9f;    // Fdbk
    slot.params[6] = 1.0f;    // PING
    slot.params[7] = 0.0f;    // Tail on Stop off
    const std::string text = SetFile::to_json(s);
    const juce::var json = juce::JSON::parse(juce::String(text));
    CHECK(json["channels"][3]["fx"]["slots"][6]["type"].toString() == "delay");
    const auto read = SetFile::from_json(text);
    REQUIRE(read.state.has_value());
    CHECK(read.state->channels[3].fx == s.channels[3].fx);
    CHECK(*read.state == s);

    // A DELAY slot written without a Mix reads at the type's 30%.
    juce::var edited = juce::JSON::parse(juce::String(text));
    REQUIRE(edited["channels"][3]["fx"]["slots"][6].getDynamicObject() != nullptr);
    edited["channels"][3]["fx"]["slots"][6].getDynamicObject()->removeProperty("mix");
    const auto bare = SetFile::from_json(juce::JSON::toString(edited).toStdString());
    REQUIRE(bare.state.has_value());
    CHECK(bare.state->channels[3].fx.slots[6].mix == 0.3f);
}

TEST_CASE("an EQ effect round-trips through set.json as type eq", "[sets][file][eq]")
{
    using pun::engine::EqEffect;
    SetState s = rich_mixer();
    auto& slot = s.channels[1].fx.slots[6]; // issue #227, in one of the slots 5-8
    slot.type = EffectType::eq;
    slot.on = true;
    slot.mix = 0.8f;
    slot.params = pun::engine::default_effect_params(EffectType::eq).values;
    slot.params[EqEffect::low_cut] = 85.5f;
    slot.params[EqEffect::low_gain] = -4.25f;
    slot.params[EqEffect::low_freq] = 220.0f;
    slot.params[EqEffect::mid_gain] = 7.5f;
    slot.params[EqEffect::mid_freq] = 2500.0f;
    slot.params[EqEffect::mid_q] = 3.5f;
    slot.params[EqEffect::high_gain] = -12.0f;
    slot.params[EqEffect::high_freq] = 12000.0f;
    const std::string text = SetFile::to_json(s);
    const juce::var json = juce::JSON::parse(juce::String(text));
    CHECK(json["channels"][1]["fx"]["slots"][6]["type"].toString() == "eq");
    const auto read = SetFile::from_json(text);
    REQUIRE(read.state.has_value());
    CHECK(read.state->channels[1].fx == s.channels[1].fx);
    CHECK(*read.state == s);
}

TEST_CASE("a COMP effect round-trips through set.json as type comp, its KEY as SELF or a track number", "[sets][file][comp]")
{
    using pun::engine::CompEffect;
    SetState s = rich_mixer();
    auto& slot = s.channels[2].fx.slots[3]; // issue #255
    slot.type = EffectType::comp;
    slot.on = true;
    slot.mix = 0.6f; // parallel
    slot.params = pun::engine::default_effect_params(EffectType::comp).values;
    slot.params[CompEffect::thresh] = -31.5f;
    slot.params[CompEffect::ratio] = 7.25f;
    slot.params[CompEffect::attack] = 3.5f;
    slot.params[CompEffect::release] = 450.0f;
    slot.params[CompEffect::makeup] = 4.75f;
    slot.params[CompEffect::knee] = 9.0f;
    slot.params[CompEffect::key_hpf] = 140.0f;
    auto& keyed = s.channels[3].fx.slots[0]; // a second COMP, keyed from T3 (stored; #256 makes it act)
    keyed.type = EffectType::comp;
    keyed.params = pun::engine::default_effect_params(EffectType::comp).values;
    keyed.params[CompEffect::key] = 3.0f;
    const std::string text = SetFile::to_json(s);
    const juce::var json = juce::JSON::parse(juce::String(text));
    const juce::var a = json["channels"][2]["fx"]["slots"][3];
    CHECK(a["type"].toString() == "comp");
    CHECK(a["key"].toString() == "SELF");
    CHECK(static_cast<double>(a["mix"]) == 0.6f);
    const juce::var b = json["channels"][3]["fx"]["slots"][0];
    CHECK(static_cast<int>(b["key"]) == 3);
    CHECK(static_cast<double>(b["params"][static_cast<int>(CompEffect::key)]) == 3.0);
    const auto read = SetFile::from_json(text);
    REQUIRE(read.state.has_value());
    CHECK(read.state->channels[2].fx == s.channels[2].fx);
    CHECK(read.state->channels[3].fx == s.channels[3].fx);
    CHECK(*read.state == s);

    // "key" wins over params[6]; a key out of range leaves params[6] as it is.
    juce::var edited = juce::JSON::parse(juce::String(text));
    edited["channels"][3]["fx"]["slots"][0].getDynamicObject()->setProperty("key", 12);
    edited["channels"][2]["fx"]["slots"][3].getDynamicObject()->setProperty("key", 99);
    const auto read2 = SetFile::from_json(juce::JSON::toString(edited).toStdString());
    REQUIRE(read2.state.has_value());
    CHECK(read2.state->channels[3].fx.slots[0].params[CompEffect::key] == 12.0f);
    CHECK(read2.state->channels[2].fx.slots[3].params[CompEffect::key] == 0.0f);
    edited["channels"][3]["fx"]["slots"][0].getDynamicObject()->setProperty("key", "self");
    const auto read3 = SetFile::from_json(juce::JSON::toString(edited).toStdString());
    REQUIRE(read3.state.has_value());
    CHECK(read3.state->channels[3].fx.slots[0].params[CompEffect::key] == 0.0f);
}

TEST_CASE("a GATE effect round-trips through set.json as type gate, its KEY as DRY, SELF or a track number", "[sets][file][gate]")
{
    using pun::engine::GateEffect;
    SetState s = rich_mixer();
    auto& slot = s.channels[2].fx.slots[3]; // issue #335
    slot.type = EffectType::gate;
    slot.on = true;
    slot.mix = 0.75f;
    slot.params = pun::engine::default_effect_params(EffectType::gate).values; // KEY DRY
    slot.params[GateEffect::threshold] = -42.5f;
    slot.params[GateEffect::attack] = 2.5f;
    slot.params[GateEffect::hold] = 333.0f;
    slot.params[GateEffect::release] = 750.0f;
    slot.params[GateEffect::range] = -24.0f;
    slot.params[GateEffect::key_hpf] = 160.0f;
    auto& keyed = s.channels[3].fx.slots[0];
    keyed.type = EffectType::gate;
    keyed.params = pun::engine::default_effect_params(EffectType::gate).values;
    keyed.params[GateEffect::key] = 3.0f;
    auto& self = s.channels[3].fx.slots[1];
    self = keyed;
    self.params[GateEffect::key] = 0.0f;
    const std::string text = SetFile::to_json(s);
    const juce::var json = juce::JSON::parse(juce::String(text));
    const juce::var a = json["channels"][2]["fx"]["slots"][3];
    CHECK(a["type"].toString() == "gate");
    CHECK(a["key"].toString() == "DRY");
    CHECK(static_cast<int>(json["channels"][3]["fx"]["slots"][0]["key"]) == 3);
    CHECK(json["channels"][3]["fx"]["slots"][1]["key"].toString() == "SELF");
    const auto read = SetFile::from_json(text);
    REQUIRE(read.state.has_value());
    CHECK(*read.state == s);

    // "key" wins over params[6]; one out of range leaves params[6] as it is.
    // DRY is GATE's alone: a COMP's KEY stays.
    const auto with_key = [&](const juce::var& key, const char* type) {
        juce::var edited = juce::JSON::parse(juce::String(text));
        auto* o = edited["channels"][3]["fx"]["slots"][0].getDynamicObject();
        o->setProperty("type", type);
        o->setProperty("key", key);
        const auto r = SetFile::from_json(juce::JSON::toString(edited).toStdString());
        REQUIRE(r.state.has_value());
        return r.state->channels[3].fx.slots[0].params[GateEffect::key];
    };
    CHECK(with_key("dry", "gate") == static_cast<float>(pun::engine::fx_key_dry));
    CHECK(with_key("self", "gate") == 0.0f);
    CHECK(with_key(12, "gate") == 12.0f);
    CHECK(with_key(99, "gate") == 3.0f);
    CHECK(with_key("dry", "comp") == 3.0f);

    // Without params or a key: the defaults.
    const auto bare = SetFile::from_json(R"({ "format": 1, "channels": [ { "fx": { "slots": [ { "type": "gate" } ] } } ] })");
    REQUIRE(bare.state.has_value());
    CHECK(bare.state->channels[0].fx.slots[0].params == pun::engine::default_effect_params(EffectType::gate).values);
}

TEST_CASE("a CHOP effect round-trips through set.json as type chop, its steps as x and -", "[sets][file][chop]")
{
    using pun::engine::ChopEffect;
    SetState s = rich_mixer();
    auto& slot = s.channels[2].fx.slots[3]; // issue #337
    slot.type = EffectType::chop;
    slot.on = false;
    slot.mix = 0.5f;
    slot.params = pun::engine::default_effect_params(EffectType::chop).values;
    slot.params[ChopEffect::rate] = 3.0f;
    slot.params[ChopEffect::pattern] = 0.0f;
    slot.params[ChopEffect::steps] = static_cast<float>(0x8105); // steps 1, 3, 9 and 16
    slot.params[ChopEffect::depth] = 0.75f;
    slot.params[ChopEffect::smooth] = 12.5f;
    slot.params[ChopEffect::swing] = 0.25f;
    const std::string text = SetFile::to_json(s);
    const juce::var json = juce::JSON::parse(juce::String(text));
    const juce::var a = json["channels"][2]["fx"]["slots"][3];
    CHECK(a["type"].toString() == "chop");
    CHECK(a["steps"].toString() == "x-x-----x------x");
    const auto read = SetFile::from_json(text);
    REQUIRE(read.state.has_value());
    CHECK(*read.state == s);

    // "steps" wins over params[2]; anything but 16 x and - leaves it as it is.
    const auto with_steps = [&](const juce::var& steps) {
        juce::var edited = juce::JSON::parse(juce::String(text));
        edited["channels"][2]["fx"]["slots"][3].getDynamicObject()->setProperty("steps", steps);
        const auto r = SetFile::from_json(juce::JSON::toString(edited).toStdString());
        REQUIRE(r.state.has_value());
        return r.state->channels[2].fx.slots[3].params[ChopEffect::steps];
    };
    CHECK(with_steps("XXXXXXXXXXXXXXXX") == 65535.0f);
    CHECK(with_steps("-x--------------") == 2.0f);
    CHECK(with_steps("x-x") == 33029.0f);
    CHECK(with_steps("x-x-----x------o") == 33029.0f);
    CHECK(with_steps(7) == 33029.0f);

    // A pattern past 16 steps saves as the 16 it plays.
    SetState over = s;
    over.channels[2].fx.slots[3].params[ChopEffect::steps] = 1e6f;
    const auto clamped = SetFile::from_json(SetFile::to_json(over));
    REQUIRE(clamped.state.has_value());
    CHECK(clamped.state->channels[2].fx.slots[3].params[ChopEffect::steps] == 65535.0f);

    // Without params: the defaults. Only a CHOP's slot has "steps": the other
    // types' are saved as they were.
    const auto bare = SetFile::from_json(R"({ "format": 1, "channels": [ { "fx": { "slots": [ { "type": "chop" } ] } } ] })");
    REQUIRE(bare.state.has_value());
    CHECK(bare.state->channels[0].fx.slots[0].params == pun::engine::default_effect_params(EffectType::chop).values);
    for (int t = 0; t < 4; ++t) {
        for (int i = 0; i < 8; ++i) {
            CHECK(json["channels"][t]["fx"]["slots"][i].hasProperty("steps") == (t == 2 && i == 3));
        }
    }
}

TEST_CASE("the ARP's Rate round-trips through set.json, 1 BAR and 1/2 as -2 and -1; 1/4 .. 1/32 as before",
          "[sets][file][arp]")
{
    // Issue #437 (ADR 0459): the division is params[1] as it always was:
    // 0 1/4, 1 1/8, 2 1/16, 3 1/32; the new steps below them, so that a build
    // from before them (which clamps to 0..3) opens 1 BAR and 1/2 as 1/4.
    using pun::engine::ArpMidiEffect;
    for (const int division : {-2, -1, 0, 1, 2, 3}) {
        CAPTURE(division);
        SetState s = rich_mixer();
        auto& slot = s.channels[1].midi_fx.slots[2];
        slot.type = MidiFxType::arp;
        slot.on = true;
        slot.params = pun::engine::default_midi_fx_params(MidiFxType::arp).values;
        slot.params[ArpMidiEffect::division] = static_cast<float>(division);
        slot.params[ArpMidiEffect::feel] = 1.0f;
        const SetState unclamped = s;
        pun::engine::clamp_set_state(s);
        REQUIRE(s == unclamped);
        const std::string text = SetFile::to_json(s);
        const juce::var json = juce::JSON::parse(juce::String(text));
        const juce::var a = json["channels"][1]["midi_fx"]["slots"][2];
        CHECK(a["type"].toString() == "arp");
        CHECK(static_cast<int>(a["params"][1]) == division);
        const auto read = SetFile::from_json(text);
        REQUIRE(read.state.has_value());
        CHECK(read.state->channels[1].midi_fx.slots[2].params[ArpMidiEffect::division] == static_cast<float>(division));
        CHECK(*read.state == s);
    }
    // A set written before: its 1/4 .. 1/32 open as they were.
    const auto old = SetFile::from_json(
        R"({ "format": 1, "channels": [ { "midi_fx": { "slots": [ { "type": "arp", "params": [0, 3, 1] } ] } } ] })");
    REQUIRE(old.state.has_value());
    CHECK(old.state->channels[0].midi_fx.slots[0].params[ArpMidiEffect::division] == 3.0f);
    CHECK(ArpMidiEffect::step_beats(3, 0) == 0.125);
    CHECK(ArpMidiEffect::step_beats(0, 0) == 1.0);
}

TEST_CASE("VARI and its modulation round-trip through set.json; a set without it opens at x1", "[sets][file][vari]")
{
    // Issue #296 (ADR 0340): "vari" in a track's channel, written only when not x1.
    const auto old = SetFile::from_json(R"({ "format": 1, "channels": [ { "pan": 0.5 } ] })");
    REQUIRE(old.state.has_value());
    REQUIRE(!old.state->channels.empty());
    CHECK(old.state->channels[0].vari == 1.0f);

    pun::engine::SetState s;
    s.channels.resize(2);
    s.channels[0].vari = 0.7f;
    s.channels[1].pan = 0.5f;
    pun::engine::ModAssignment a;
    a.target = pun::engine::sound_address(1, pun::engine::SoundParam::vari);
    a.to = 0.25f;
    s.modulators.assignments.push_back(a);
    const std::string json = SetFile::to_json(s);
    const juce::var root = juce::JSON::parse(juce::String::fromUTF8(json.c_str()));
    CHECK(root["channels"][0].hasProperty("vari"));
    CHECK_FALSE(root["channels"][1].hasProperty("vari"));
    const auto back = SetFile::from_json(json);
    REQUIRE(back.state.has_value());
    REQUIRE(back.state->channels.size() == 2);
    CHECK(back.state->channels[0].vari == 0.7f);
    CHECK(back.state->channels[1].vari == 1.0f);
    REQUIRE(back.state->modulators.assignments.size() == 1);
    CHECK(back.state->modulators.assignments[0].target == a.target);
}

TEST_CASE("a set file without solo reads as no solo", "[sets][file]")
{
    // Sets saved before issue #176 have no "solo" key: off.
    SetState s = rich_mixer();
    const juce::var json = juce::JSON::parse(juce::String(SetFile::to_json(s)));
    REQUIRE(json["channels"][0].getDynamicObject() != nullptr);
    json["channels"][0].getDynamicObject()->removeProperty("solo");
    const auto read = SetFile::from_json(juce::JSON::toString(json).toStdString());
    REQUIRE(read.state.has_value());
    CHECK_FALSE(read.state->channels[0].solo);
    CHECK(read.state->channels[0].mute);
}

TEST_CASE("an effect of a type set.json doesn't know is skipped, the rest of the chain kept", "[sets][file]")
{
    SetState s = rich_mixer();
    std::string json = SetFile::to_json(s);
    const auto rename = [&](const std::string& from, const std::string& to) {
        const auto at = json.find(from);
        REQUIRE(at != std::string::npos);
        json.replace(at, from.size(), to);
    };
    rename("\"distortion\"", "\"warble\""); // TRACK FX slot 2
    rename("\"chord\"", "\"harmonize\"");   // MIDI FX slot 2
    const auto r = SetFile::from_json(json);
    REQUIRE(r.state.has_value());
    const SetChannel& c = r.state->channels[0];
    CHECK(c.fx.slots[1] == pun::engine::SetFxSlot{});
    CHECK(c.fx.slots[0] == s.channels[0].fx.slots[0]);
    CHECK(c.fx.slots[2] == s.channels[0].fx.slots[2]);
    CHECK(c.fx.slots[3] == s.channels[0].fx.slots[3]);
    CHECK(c.fx.bypass);
    CHECK(c.midi_fx.slots[1] == pun::engine::SetMidiFxSlot{});
    CHECK(c.midi_fx.slots[0] == s.channels[0].midi_fx.slots[0]);
    CHECK(c.midi_fx.slots[3] == s.channels[0].midi_fx.slots[3]);

    // Missing fields keep their defaults: a slot's parameters its type's,
    // a level 0 dB; out of range is clamped. An old set's sends and returns
    // (issue #221) are kept aside in `legacy`, as written.
    const auto bare = SetFile::from_json(R"({ "format": 1,
        "channels": [ { "pan": 9, "sends": [ { "tap": "sideways" }, { "amount_db": "-inf" } ],
                        "fx": { "slots": [ null, { "type": "tremolo", "params": [ 1, "x" ] } ] } } ],
        "returns": { "level_db": [ "loud" ], "delay": { "feedback": 3 } },
        "master": { "level_db": 9, "limit": { "true_peak": "yes" } } })");
    REQUIRE(bare.state.has_value());
    const SetChannel& b = bare.state->channels[0];
    CHECK(b.level_db == 0.0f);
    CHECK(b.pan == 1.0f);
    CHECK(b.fx.slots[0] == pun::engine::SetFxSlot{});
    auto tremolo = pun::engine::default_effect_params(EffectType::tremolo).values;
    tremolo[0] = 1.0f;
    CHECK(b.fx.slots[1].type == EffectType::tremolo);
    CHECK(b.fx.slots[1].on);
    CHECK(b.fx.slots[1].mix == 1.0f);
    CHECK(b.fx.slots[1].params == tremolo);
    CHECK(bare.legacy.present);
    REQUIRE(bare.legacy.sends.size() == 1);
    CHECK(bare.legacy.sends[0][0].amount_db == minus_inf); // missing: off
    CHECK_FALSE(bare.legacy.sends[0][0].pre);              // "sideways": POST
    CHECK(bare.legacy.sends[0][1].amount_db == minus_inf);
    CHECK(bare.legacy.returns.level_db[0] == 0.0f);        // "loud": the default
    CHECK(bare.legacy.returns.delay[4] == 3.0f);           // "feedback" as written (#222 clamps)
    CHECK(bare.state->master.level_db == 6.0f); // clamped to +6 (ADR 0372)
    CHECK(bare.state->master.limit_true_peak);
}

// Issue #221 (ADR 0245): a 3.0.1 set, with sends into the returns and the
// returns' settings, as that version wrote it.
constexpr const char* sends_301_json = R"({ "format": 1, "app": "pun.ktu.red.3",
    "channels": [
      { "level_db": -3.0, "pan": 0.25, "mute": false,
        "sends": [ { "amount_db": -6.0, "tap": "pre" }, { "amount_db": -12.5, "tap": "post" } ],
        "comp": { "on": false },
        "fx": { "bypass": false, "slots": [ { "type": "filter", "on": true, "mix": 1.0, "params": [ 0, 1200 ] },
                                            null, null, null ] } },
      { "level_db": 0.0, "sends": [ { "amount_db": "-inf", "tap": "post" }, { "amount_db": 0.0, "tap": "post" } ] } ],
    "returns": { "level_db": [ -2.0, "-inf" ],
      "delay": { "on": false, "time_mode": 1, "division": 3, "feel": 0, "free_ms": 500, "feedback": 0.6,
                 "hp_hz": 120, "lp_hz": 6000, "mix": 0.8, "ping_pong": 1, "tail_on_stop": 0 },
      "reverb": { "on": true, "size": 0.7, "decay_seconds": 4.5, "pre_delay_ms": 25, "damp": 0.3,
                  "width": 0.9, "freeze": 0, "tail_on_stop": 1 } },
    "modulators": { "assignments": [
      { "modulator": 1, "target": "channel/1/send_a", "from": 0, "to": 0.5 },
      { "modulator": 1, "target": "returns/b/size", "from": 0, "to": 0.3 },
      { "modulator": 1, "target": "channel/1/pan", "from": 0, "to": 0.4 } ] } })";

TEST_CASE("an old set with sends and returns opens; they are kept aside for issue 222, the rest as saved",
          "[sets][file]")
{
    const auto r = SetFile::from_json(sends_301_json);
    REQUIRE(r.state.has_value());
    REQUIRE(r.reason.empty());
    // The rest of the set as it was.
    REQUIRE(r.state->channels.size() == 2);
    CHECK(r.state->channels[0].level_db == -3.0f);
    CHECK(r.state->channels[0].pan == 0.25f);
    CHECK(r.state->channels[0].fx.slots[0].type == EffectType::filter);
    CHECK(r.state->channels[1].empty());
    // The sends' and returns' modulation is dropped (ADR 0245), the rest kept.
    REQUIRE(r.state->modulators.assignments.size() == 1);
    CHECK(r.state->modulators.assignments[0].target == pun::engine::channel_address(0, pun::engine::ChannelParam::pan));
    // The sends and returns, as written, for #222 to move into slots.
    const pun::platform::LegacySendsAndReturns& l = r.legacy;
    CHECK(l.present);
    CHECK(l.any_send());
    REQUIRE(l.sends.size() == 2);
    CHECK(l.sends[0][0].amount_db == -6.0f);
    CHECK(l.sends[0][0].pre);
    CHECK(l.sends[0][1].amount_db == -12.5f);
    CHECK_FALSE(l.sends[0][1].pre);
    CHECK(l.sends[1][0].amount_db == minus_inf);
    CHECK(l.sends[1][1].amount_db == 0.0f);
    CHECK(l.returns.level_db[0] == -2.0f);
    CHECK(l.returns.level_db[1] == minus_inf);
    CHECK_FALSE(l.returns.delay_on);
    CHECK(l.returns.delay == std::array<float, 10>{1.0f, 3.0f, 0.0f, 500.0f, 0.6f, 120.0f, 6000.0f, 0.8f, 1.0f, 0.0f});
    CHECK(l.returns.reverb_on);
    CHECK(l.returns.reverb == std::array<float, 7>{0.7f, 4.5f, 25.0f, 0.3f, 0.9f, 0.0f, 1.0f});

    // Written again: no sends, no returns; read back, nothing legacy.
    const std::string again = SetFile::to_json(*r.state);
    const juce::var json = juce::JSON::parse(juce::String(again));
    CHECK_FALSE(json.hasProperty("returns"));
    CHECK_FALSE(json["channels"][0].hasProperty("sends"));
    const auto back = SetFile::from_json(again);
    REQUIRE(back.state.has_value());
    CHECK(*back.state == *r.state);
    CHECK_FALSE(back.legacy.present);
    CHECK_FALSE(back.legacy.any_send());

    // A set without sends (written since) has nothing legacy; one with only
    // sends at -inf has them, none above -inf.
    const auto quiet = SetFile::from_json(R"({ "format": 1, "channels": [ { "sends": [ { "amount_db": "-inf" } ] } ] })");
    REQUIRE(quiet.state.has_value());
    CHECK(quiet.legacy.present);
    CHECK_FALSE(quiet.legacy.any_send());

    // And opened into an engine, it plays (the sends ignored until #222).
    pun::engine::Engine engine;
    engine.prepare(48000.0, 256);
    REQUIRE(engine.restore_set(*r.state));
    CHECK(engine.track_fx(0).slots[0].type == EffectType::filter);
}

// ---- clips and scenes (issue #138) --------------------------------------------

namespace {

using pun::engine::ClipNote;
using pun::engine::LaunchQuantize;
using pun::engine::StepLength;

// Clips and scenes with every field away from its default (and in range).
SetState rich_clips()
{
    SetState s;
    s.transport.launch_quantize = LaunchQuantize::immediate;
    const StepLength steps[] = {StepLength::eighth,        StepLength::thirty_second, StepLength::eighth_triplet,
                                StepLength::sixteenth_triplet, StepLength::thirty_second_triplet, StepLength::quarter,
                                StepLength::half,          StepLength::bar,           StepLength::sixteenth};
    const LaunchQuantize quantizes[] = {LaunchQuantize::project, LaunchQuantize::bar, LaunchQuantize::beat,
                                        LaunchQuantize::immediate};
    for (std::uint32_t i = 0; i < 9; ++i) {
        pun::engine::SetClip c;
        c.id = 3 + i * 7; // gaps
        c.contents.name = i == 4 ? "BASS \xc3\xa9t\xc3\xa9 \"2\"" : "CLIP_" + std::to_string(c.id);
        c.contents.beats = (1 + i * 7) * 4;
        c.contents.step = steps[i];
        c.contents.quantize = quantizes[i % 4];
        c.contents.rows = {static_cast<std::uint8_t>(100 - i), static_cast<std::uint8_t>(20 + i)};
        for (std::uint32_t n = 0; n < 5 + i; ++n) {
            c.contents.notes.push_back(ClipNote{static_cast<std::uint8_t>(36 + n * 7 % 90), n * 333 + i, 1 + n * 41,
                                                static_cast<std::uint8_t>(1 + n * 10), n % 2 == 1});
        }
        c.linked = i % 3 == 0;
        s.clips.push_back(c);
    }
    for (std::uint32_t i = 0; i < 4; ++i) {
        pun::engine::SetScene sc;
        sc.id = 10 - i * 3; // 10, 7, 4, 1: not in id order
        sc.contents.name = "SCENE " + std::to_string(i);
        sc.contents.slots = {s.clips[i].id, 0, s.clips[8 - i].id, 0, s.clips[2].id};
        sc.contents.beats = (i * 50) * 4;
        sc.contents.quantize = quantizes[3 - i];
        sc.contents.tempo_bpm = i == 0 ? 0.0 : 60.5 + i * 31; // issue #339; 0: none, its RAMP kept
        sc.contents.ramp_bars = i * 5;
        s.scenes.push_back(sc);
    }
    return s;
}

} // namespace

TEST_CASE("every clip and scene field round-trips through a .punset file", "[sets][file]")
{
    TempDir t;
    const fs::path path = t.dir / "clips.punset";
    SetState s = rich_clips();
    const SetState unclamped = s;
    pun::engine::clamp_set_state(s);
    REQUIRE(s == unclamped); // in range as it is

    const auto from_text = SetFile::from_json(SetFile::to_json(s));
    REQUIRE(from_text.state.has_value());
    CHECK(*from_text.state == s);

    REQUIRE(SetFile::write(path, s).ok);
    const auto read = SetFile::read(path);
    REQUIRE(read.state.has_value());
    const SetState& r = *read.state;
    REQUIRE(r.clips.size() == s.clips.size());
    for (std::size_t i = 0; i < s.clips.size(); ++i) {
        CHECK(r.clips[i].contents.notes == s.clips[i].contents.notes);
        CHECK(r.clips[i] == s.clips[i]);
    }
    REQUIRE(r.scenes.size() == s.scenes.size());
    for (std::size_t i = 0; i < s.scenes.size(); ++i) {
        CHECK(r.scenes[i] == s.scenes[i]);
    }
    CHECK(r.transport.launch_quantize == LaunchQuantize::immediate);
    CHECK(r == s);

    // Steps and quantizes by name; ids as numbers; a note as one line.
    const std::string text = entry_text(path, "set.json");
    const juce::var json = juce::JSON::parse(juce::String::fromUTF8(text.c_str()));
    CHECK(json["clips"][0]["step"].toString() == "1/8");
    CHECK(json["clips"][2]["step"].toString() == "1/8T");
    CHECK(json["clips"][7]["step"].toString() == "1 BAR");
    CHECK(json["clips"][3]["quantize"].toString() == "now");
    CHECK(static_cast<int>(json["clips"][1]["id"]) == 10);
    // THEN, GO TO and repeat are no longer written (ADR 0170).
    for (const char* gone : {"then", "go_to", "repeat"}) {
        CHECK_FALSE(json["scenes"][1].getDynamicObject()->hasProperty(gone));
    }
    CHECK(static_cast<int>(json["scenes"][1]["beats"]) == 200); // 50 bars of 4/4 (ADR 0323)
    CHECK(static_cast<double>(json["scenes"][1]["tempo"]) == 91.5); // issue #339
    CHECK_FALSE(json["scenes"][0].getDynamicObject()->hasProperty("tempo")); // none: as an older set
    CHECK_FALSE(json["scenes"][0].getDynamicObject()->hasProperty("ramp_bars"));
    CHECK_FALSE(json["scenes"][1].getDynamicObject()->hasProperty("bars"));
    CHECK(static_cast<int>(json["clips"][1]["beats"]) == 32);
    CHECK_FALSE(json["clips"][1].getDynamicObject()->hasProperty("bars"));
    CHECK(json["transport"]["launch_quantize"].toString() == "now");
    CHECK(text.find("[36, 0, 1, 1, false]") != std::string::npos);
}

TEST_CASE("a clip's hidden notes round-trip through set.json; a set without them has none", "[sets][file]")
{
    // Issue #438: a 4-bar clip made 2 bars long keeps bars 3-4 hidden.
    pun::engine::ClipContents whole;
    whole.name = "LONG";
    whole.beats = 16;
    whole.notes = {ClipNote{60, 0, 240, 100, false}, ClipNote{62, 7200, 960, 90, false},
                   ClipNote{64, 7680, 240, 100, false}, ClipNote{67, 12000, 240, 120, true}};
    SetState s;
    pun::engine::SetClip c;
    c.id = 1;
    c.contents = pun::engine::resized(whole, 8);
    REQUIRE(c.contents.hidden.size() == 3);
    s.clips.push_back(c);
    const std::string json = SetFile::to_json(s);
    CHECK(json.find("\"hidden\"") != std::string::npos);
    const auto back = SetFile::from_json(json);
    REQUIRE(back.state.has_value());
    REQUIRE(back.state->clips.size() == 1);
    CHECK(back.state->clips[0].contents.hidden == c.contents.hidden);
    CHECK(back.state->clips[0].contents == c.contents);
    CHECK(pun::engine::resized(back.state->clips[0].contents, 16) == pun::engine::normalize(whole));

    s.clips[0].contents = whole; // nothing hidden: not written, as an older set
    CHECK(SetFile::to_json(s).find("\"hidden\"") == std::string::npos);
}

TEST_CASE("reading clips and scenes skips what is broken and keeps the rest", "[sets][file]")
{
    const auto r = SetFile::from_json(R"({ "format": 1,
        "clips": [ { "id": 2, "bars": 99, "step": "1/7", "quantize": "soon", "linked": "yes",
                     "notes": [ [60, 0, 240, 100, true], "x", [61], [62, 480, 0, 300, 1], [999, 0, 10, 50] ],
                     "rows": [ 64, 300, "a" ], "colour": "red" },
                   { "name": "NO ID" },
                   { "id": 5.5 },
                   { "id": 7, "name": "SEVEN" } ],
        "scenes": [ { "id": 3, "slots": [ 2, 4, "x", 7, -1 ], "then": "jump", "go_to": 9, "repeat": 500,
                      "bars": -4 },
                    { "id": 9, "then": "go_to", "go_to": 3, "tempo": 900, "ramp_bars": 40 } ] })");
    REQUIRE(r.state.has_value());
    const SetState& s = *r.state;
    REQUIRE(s.clips.size() == 2);
    const auto& c = s.clips[0];
    CHECK(c.id == 2);
    CHECK(c.contents.name == "CLIP_002");
    CHECK(c.contents.beats == pun::engine::ClipContents::max_beats);
    CHECK(c.contents.step == StepLength::sixteenth);
    CHECK(c.contents.quantize == LaunchQuantize::project);
    CHECK_FALSE(c.linked);
    CHECK(c.contents.rows == std::vector<std::uint8_t>{64});
    REQUIRE(c.contents.notes.size() == 2);
    CHECK(c.contents.notes[0] == ClipNote{60, 0, 240, 100, true});
    CHECK(c.contents.notes[1] == ClipNote{62, 480, 1, 127, true});
    CHECK(s.clips[1].id == 7);
    CHECK(s.clips[1].contents.name == "SEVEN");
    REQUIRE(s.scenes.size() == 2);
    CHECK(s.scenes[0].contents.slots == std::vector<pun::engine::ClipId>{2, 0, 0, 7, 0});
    CHECK(s.scenes[0].contents.beats == pun::engine::SceneContents::auto_beats);
    CHECK(s.scenes[1].contents.name == "SCENE_009");
    CHECK_FALSE(s.scenes[0].contents.has_tempo()); // issue #339
    CHECK(s.scenes[1].contents.tempo_bpm == 300.0);
    CHECK(s.scenes[1].contents.ramp_bars == 16);
}

TEST_CASE("a set written with THEN, GO TO and repeat (before ADR 0170) opens with them ignored", "[sets][file]")
{
    const auto r = SetFile::from_json(R"({ "format": 1,
        "clips": [ { "id": 2, "bars": 2 } ],
        "scenes": [ { "id": 1, "name": "INTRO", "slots": [ 2 ], "bars": 4, "then": "next", "go_to": 0,
                      "repeat": 3, "quantize": "beat" },
                    { "id": 5, "name": "DROP", "slots": [ 0, 2 ], "bars": 0, "then": "go_to", "go_to": 1,
                      "repeat": 1, "quantize": "now" } ] })");
    REQUIRE(r.state.has_value());
    const SetState& s = *r.state;
    REQUIRE(s.scenes.size() == 2);
    CHECK(s.scenes[0].id == 1);
    CHECK(s.scenes[0].contents.name == "INTRO");
    CHECK(s.scenes[0].contents.slots == std::vector<pun::engine::ClipId>{2});
    CHECK(s.scenes[0].contents.beats == 16);
    CHECK(s.scenes[0].contents.quantize == LaunchQuantize::beat);
    CHECK(s.scenes[1].id == 5);
    CHECK(s.scenes[1].contents.is_auto());
    CHECK(s.scenes[1].contents.quantize == LaunchQuantize::immediate);

    // Written again: without them.
    const juce::var json = juce::JSON::parse(juce::String::fromUTF8(SetFile::to_json(s).c_str()));
    for (const char* gone : {"then", "go_to", "repeat"}) {
        CHECK_FALSE(json["scenes"][0].getDynamicObject()->hasProperty(gone));
        CHECK_FALSE(json["scenes"][1].getDynamicObject()->hasProperty(gone));
    }
    CHECK(static_cast<int>(json["format"]) == pun::engine::set_format); // format 2: in beats (ADR 0323)
    CHECK(static_cast<int>(json["scenes"][0]["beats"]) == 16);
    CHECK(static_cast<int>(json["clips"][0]["beats"]) == 8);
}

TEST_CASE("clip and scene lengths are written in beats; an older set's bars read as 4 beats each (ADR 0323)",
          "[sets][file][meter]")
{
    SetState s;
    s.transport.beats_per_bar = 3;
    for (const std::uint32_t beats : {3u, 4u, 7u, 256u}) {
        pun::engine::SetClip c;
        c.id = beats;
        c.contents.name = "C" + std::to_string(beats);
        c.contents.beats = beats;
        s.clips.push_back(c);
    }
    pun::engine::SetScene sc;
    sc.id = 1;
    sc.contents.slots = {3, 7};
    sc.contents.beats = 9;
    s.scenes.push_back(sc);
    const std::string text = SetFile::to_json(s);
    const juce::var json = juce::JSON::parse(juce::String::fromUTF8(text.c_str()));
    CHECK(static_cast<int>(json["format"]) == 2);
    CHECK(static_cast<int>(json["clips"][0]["beats"]) == 3);
    CHECK(static_cast<int>(json["clips"][2]["beats"]) == 7);
    CHECK_FALSE(json["clips"][0].getDynamicObject()->hasProperty("bars"));
    CHECK(static_cast<int>(json["scenes"][0]["beats"]) == 9);
    CHECK_FALSE(json["scenes"][0].getDynamicObject()->hasProperty("bars"));
    const auto back = SetFile::from_json(text);
    REQUIRE(back.state.has_value());
    REQUIRE(back.state->clips.size() == 4);
    CHECK(back.state->clips[0].contents.beats == 3);
    CHECK(back.state->clips[2].contents.beats == 7);
    CHECK(back.state->clips[3].contents.beats == 256);
    CHECK(back.state->scenes.at(0).contents.beats == 9);
    CHECK(back.state->transport.beats_per_bar == 3);

    // Format 1: "bars" x 4 (a scene's 0 stays AUTO); clamped as beats.
    const auto old = SetFile::from_json(R"({ "format": 1,
        "clips": [ { "id": 1, "bars": 2 }, { "id": 2, "bars": 64 }, { "id": 3, "bars": 65 }, { "id": 4 } ],
        "scenes": [ { "id": 1, "bars": 3 }, { "id": 2, "bars": 0 }, { "id": 3, "bars": 256 }, { "id": 4, "bars": 300 } ] })");
    REQUIRE(old.state.has_value());
    REQUIRE(old.state->clips.size() == 4);
    CHECK(old.state->clips[0].contents.beats == 8);
    CHECK(old.state->clips[1].contents.beats == 256);
    CHECK(old.state->clips[2].contents.beats == 256);
    CHECK(old.state->clips[3].contents.beats == 4); // none: the default, a 4/4 bar
    REQUIRE(old.state->scenes.size() == 4);
    CHECK(old.state->scenes[0].contents.beats == 12);
    CHECK(old.state->scenes[1].contents.is_auto());
    CHECK(old.state->scenes[2].contents.beats == 1024);
    CHECK(old.state->scenes[3].contents.beats == 1024);

    // "beats" wins over a stray "bars"; a set newer than format 2 is refused.
    const auto both = SetFile::from_json(R"({ "format": 2, "clips": [ { "id": 1, "beats": 3, "bars": 5 } ] })");
    REQUIRE(both.state.has_value());
    CHECK(both.state->clips.at(0).contents.beats == 3);
    CHECK_FALSE(SetFile::from_json(R"({ "format": 3 })").state.has_value());
}

TEST_CASE("a set's clips and scenes saved and opened play as the original's do", "[sets][file]")
{
    using pun::engine::ClipContents;
    using pun::engine::Command;
    using pun::engine::Engine;
    using pun::engine::SceneContents;
    TempDir t;
    const fs::path path = t.dir / "song.punset";

    const auto prepare = [](Engine& engine) {
        engine.prepare(48000.0, 64);
        auto snapshot = std::make_unique<pun::engine::ProjectSnapshot>();
        snapshot->zone.sample = pun::test::sine_sample(294.0, 48000.0, 1.0, 0.4);
        snapshot->zone.root_key = 62;
        snapshot->zone.amp = pun::test::instant_envelope();
        engine.publish(1, std::move(snapshot));
        settle(engine);
    };
    Engine original(manual_config());
    prepare(original);
    ClipContents a;
    a.beats = 8;
    a.step = StepLength::eighth_triplet;
    a.notes = {ClipNote{62, 0, 320, 120, false}, ClipNote{62, 1280, 640, 70, true}, ClipNote{62, 4000, 100, 100, false}};
    const auto clip_a = original.clip_store().create(a);
    ClipContents b;
    b.notes = {ClipNote{62, 960, 960, 90, false}};
    const auto clip_b = original.clip_store().create(b);
    SceneContents first;
    first.slots = {0, clip_a};
    SceneContents second;
    second.slots = {0, clip_b};
    const auto scene_1 = original.create_scene(first);
    const auto scene_2 = original.create_scene(second);

    REQUIRE(SetFile::write(path, original.capture_set()).ok);
    const auto read = SetFile::read(path);
    REQUIRE(read.state.has_value());
    Engine restored(manual_config());
    prepare(restored);
    REQUIRE(restored.restore_set(*read.state));
    CHECK(restored.capture_set() == original.capture_set());
    CHECK(restored.scene_store().get(scene_2)->slot(1) == clip_b);

    const auto play = [&](Engine& engine) {
        REQUIRE(engine.launch_scene(scene_1));
        REQUIRE(engine.push_command(Command::make_transport(pun::engine::TransportAction::start)));
        std::vector<float> out, l(64), r(64);
        float* outputs[] = {l.data(), r.data()};
        for (int i = 0; i < 7500; ++i) { // 10 s: scene 1 loops
            engine.render(outputs, 2, 64);
            out.insert(out.end(), l.begin(), l.end());
            out.insert(out.end(), r.begin(), r.end());
        }
        return out;
    };
    const auto x = play(original);
    const auto y = play(restored);
    REQUIRE(x.size() == y.size());
    float peak = 0.0f;
    for (const float v : x) {
        peak = std::max(peak, std::abs(v));
    }
    CHECK(peak > 0.1f);
    CHECK(std::memcmp(x.data(), y.data(), x.size() * sizeof(float)) == 0);
}

// ---- the modulators (issue #139) ---------------------------------------------------

TEST_CASE("every modulator setting and assignment round-trips through a .punset file, and plays alike", "[sets][file]")
{
    using pun::engine::Command;
    using pun::engine::Engine;
    TempDir t;
    const fs::path path = t.dir / "mods.punset";

    const auto prepare = [](Engine& engine) {
        engine.prepare(48000.0, 64);
        auto snapshot = std::make_unique<pun::engine::ProjectSnapshot>();
        snapshot->zone.sample = pun::test::sine_sample(220.0, 48000.0, 1.0, 0.4);
        snapshot->zone.root_key = 57;
        snapshot->zone.amp = pun::test::instant_envelope();
        snapshot->zone.filter.type = pun::engine::FilterType::low_pass;
        engine.publish(0, std::move(snapshot));
        settle(engine);
        REQUIRE(engine.select_track(3));
    };
    Engine original(manual_config());
    prepare(original);
    REQUIRE(original.set_track_fx(0, 1, pun::engine::EffectType::tremolo));
    REQUIRE(pun::test::set_rich_modulators(original));
    for (const std::size_t m : {std::size_t{0}, std::size_t{3}, std::size_t{4}}) {
        pun::engine::ModAssignment a; // issue #300: a MACRO on the LFO's, RANDOM's and STEP's length
        a.modulator = 5;
        a.target = pun::engine::modulator_setting_address(
            m, pun::engine::modulator_length_setting(original.modulation().modulator(m).type));
        REQUIRE(original.assign_modulation(a) == pun::engine::ModResult::ok);
    }
    const SetState s = original.capture_set();

    REQUIRE(SetFile::write(path, s).ok);
    const auto read = SetFile::read(path);
    REQUIRE(read.state.has_value());
    CHECK(read.state->modulators == s.modulators);
    CHECK(*read.state == s);

    // Targets by what they are, a SEL note track as "sel".
    const juce::var json = juce::JSON::parse(juce::String(SetFile::to_json(s)));
    const juce::var& mods = json["modulators"];
    REQUIRE(mods["slots"].getArray() != nullptr);
    CHECK(mods["slots"].getArray()->size() == 16);
    CHECK(mods["slots"][0]["type"].toString() == "lfo");
    CHECK(mods["slots"][1]["note_track"].toString() == "sel");
    CHECK(static_cast<int>(mods["slots"][0]["note_track"]) == 4); // track 4 (index 3)
    CHECK(mods["slots"][4]["steps"].getArray()->size() == 16);
    CHECK(mods["slots"][5]["type"].toString() == "macro");
    CHECK(static_cast<double>(mods["slots"][5]["value"]) == static_cast<double>(0.3f));
    CHECK(mods["slots"][8].isVoid());
    std::vector<std::string> targets;
    for (const auto& a : *mods["assignments"].getArray()) {
        targets.push_back(a["target"].toString().toStdString());
    }
    CHECK(targets == std::vector<std::string>{
                         "channel/1/level", "channel/1/pan", "channel/6/level", "track_comp/4/ratio", "sound/1/cutoff",
                         "sound/3/b_offset", "track_fx/1/2/p3", "track_fx/1/2/mix", "midi_fx/3/1/p5",
                         "track_comp/2/threshold_db", "master/comp/threshold_db", "master/comp/ratio",
                         "master/comp/attack_ms", "master/comp/release_ms", "master/comp/knee_db", "master/limit/ceiling_db", "master/level_db",
                         "modulator/1/p6", "sound/1/resonance", "modulator/1/p3", "modulator/4/p2",
                         "modulator/5/p2"});
    const juce::var& first = mods["assignments"][0];
    CHECK(static_cast<int>(first["modulator"]) == 1);
    CHECK(static_cast<double>(first["from"]) == static_cast<double>(-0.2f)); // ranges: FROM / TO (ADR 0188)
    CHECK(static_cast<double>(first["to"]) == static_cast<double>(0.2f));
    CHECK_FALSE(first.hasProperty("depth"));
    CHECK_FALSE(first.hasProperty("polarity"));
    CHECK_FALSE(static_cast<bool>(first["sel"]));
    CHECK(static_cast<bool>(mods["assignments"][2]["sel"]));

    // Opened into another engine, it plays as the original does.
    Engine restored(manual_config());
    prepare(restored);
    REQUIRE(restored.restore_set(*read.state));
    CHECK(restored.capture_set() == s);
    const auto play = [](Engine& engine) {
        REQUIRE(engine.push_command(Command::make_transport(pun::engine::TransportAction::start)));
        std::vector<float> out, l(64), r(64);
        float* outputs[] = {l.data(), r.data()};
        for (int n = 0; n < 3; ++n) {
            REQUIRE(engine.push_command(Command::make_note_on(static_cast<std::uint8_t>(57 + n), 0.7f, 0, 0)));
            for (int i = 0; i < 600; ++i) {
                engine.render(outputs, 2, 64);
                out.insert(out.end(), l.begin(), l.end());
                out.insert(out.end(), r.begin(), r.end());
            }
            REQUIRE(engine.push_command(Command::make_note_off(static_cast<std::uint8_t>(57 + n), 0, 0)));
        }
        return out;
    };
    const auto x = play(original);
    const auto y = play(restored);
    REQUIRE(x.size() == y.size());
    float peak = 0.0f;
    for (const float v : x) {
        peak = std::max(peak, std::abs(v));
    }
    CHECK(peak > 0.05f);
    CHECK(std::memcmp(x.data(), y.data(), x.size() * sizeof(float)) == 0);
}

TEST_CASE("reading modulators drops a target name that doesn't resolve and keeps the rest", "[sets][file]")
{
    using pun::engine::ChannelParam;
    using pun::engine::ModType;
    const auto r = SetFile::from_json(R"({ "format": 1,
        "modulators": {
          "slots": [ { "type": "macro", "value": 0.75, "smoothing_ms": "slow", "wobble": 3 },
                     { "type": "wobble", "rate": 2 },
                     null,
                     { "type": "env", "note_track": "sel", "attack_ms": 99999 },
                     { "type": "note", "note_track": 2 },
                     "lfo" ],
          "assignments": [
            { "modulator": 1, "target": "channel/2/pan", "depth": -0.5, "polarity": "bi" },
            { "modulator": 1, "target": "channel/2/volume" },
            { "modulator": 1, "target": "channel/0/level" },
            { "modulator": 1, "target": "channel/2" },
            { "modulator": 1, "target": "nowhere/1/level" },
            { "modulator": 1, "target": "track_fx/1/9/p1" },
            { "modulator": 1, "target": "track_fx/1/1/p9" },
            { "modulator": 1, "target": "returns/a/time_mode" },
            { "modulator": 1, "target": "returns/c/level_db" },
            { "modulator": 1, "target": "returns/b/level_db" },
            { "modulator": 1, "target": "channel/2/send_a" },
            { "modulator": 1, "target": "master/limit/lookahead_ms" },
            { "modulator": 1, "target": "modulator/17/p1" },
            { "modulator": 1, "target": "modulator/2/p28" },
            { "modulator": 17, "target": "channel/1/level" },
            { "target": "channel/1/level" },
            { "modulator": 1, "target": 12 },
            { "modulator": 4, "target": "track_fx/1/1/mix", "sel": true, "polarity": "sideways" },
            { "modulator": 5, "target": "modulator/1/p1", "depth": 9 },
            { "modulator": 5, "target": "master/level_db" } ] } })");
    REQUIRE(r.state.has_value());
    const auto& m = r.state->modulators;
    CHECK(m.slots[0].type == ModType::macro);
    CHECK(m.slots[0].values[0] == 0.75f);
    CHECK(m.slots[0].values[1] == pun::engine::macro_default_smoothing_ms); // not a number: the default
    CHECK(m.slots[1] == pun::engine::ModulatorSettings{});                    // unknown type: empty
    CHECK(m.slots[2] == pun::engine::ModulatorSettings{});
    CHECK(m.slots[3].values[static_cast<std::size_t>(pun::engine::EnvSetting::note_track)] == 255.0f);
    CHECK(m.slots[3].values[static_cast<std::size_t>(pun::engine::EnvSetting::attack_ms)] == pun::engine::env_max_ms);
    CHECK(m.slots[4].values[static_cast<std::size_t>(pun::engine::NoteSetting::note_track)] == 1.0f);
    CHECK(m.slots[5] == pun::engine::ModulatorSettings{});
    REQUIRE(m.assignments.size() == 4);
    CHECK(m.assignments[0].target == pun::engine::channel_address(1, ChannelParam::pan));
    CHECK(m.assignments[0].from == 0.5f); // BI -0.5: FROM +0.5, TO -0.5
    CHECK(m.assignments[0].to == -0.5f);
    CHECK(m.assignments[1].modulator == 3);
    CHECK(m.assignments[1].target == pun::engine::track_fx_address(0, 0, pun::engine::track_fx_mix_param));
    CHECK(m.assignments[1].follow_selected);
    CHECK(m.assignments[1].from == 0.0f); // an unknown polarity: UNI, the default depth
    CHECK(m.assignments[1].to == 0.25f);
    CHECK(m.assignments[2].target == pun::engine::modulator_setting_address(0, 0));
    CHECK(m.assignments[2].to == 1.0f);
    CHECK(m.assignments[3].target == pun::engine::master_address(pun::engine::master_level_slot, 0));
}

TEST_CASE("modulation targets on TRACK FX slots 5-8 round-trip by name", "[sets][file][fx]")
{
    // ADR 0245 (issue #216): "track_fx/<track>/<slot>/..." with slots 1-8.
    using pun::engine::track_fx_address;
    SetState s;
    s.modulators.slots[0] = pun::engine::default_modulator_settings(pun::engine::ModType::lfo);
    for (std::size_t slot = 4; slot < pun::engine::fx_slot_count; ++slot) {
        pun::engine::ModAssignment a;
        a.modulator = 0;
        a.target = track_fx_address(slot - 3, slot, slot == 7 ? pun::engine::track_fx_mix_param : slot - 4);
        a.to = 0.125f * static_cast<float>(slot);
        s.modulators.assignments.push_back(a);
    }
    const std::string text = SetFile::to_json(s);
    const juce::var json = juce::JSON::parse(juce::String(text));
    CHECK(json["modulators"]["assignments"][0]["target"].toString() == "track_fx/2/5/p1");
    CHECK(json["modulators"]["assignments"][3]["target"].toString() == "track_fx/5/8/mix");
    const auto r = SetFile::from_json(text);
    REQUIRE(r.state.has_value());
    CHECK(r.state->modulators.assignments == s.modulators.assignments);
}

namespace {

// The rich bank's assignments (support/set_modulators.hpp) as a set written
// before ADR 0188 holds them: a depth and a polarity each.
constexpr const char* depth_polarity_json = R"({ "format": 1,
    "modulators": { "assignments": [
      { "modulator": 1, "target": "channel/1/level", "depth": 0.2, "polarity": "bi" },
      { "modulator": 8, "target": "channel/1/pan", "depth": -0.5, "polarity": "bi" },
      { "modulator": 1, "target": "channel/6/level", "sel": true, "depth": 0.3, "polarity": "uni" },
      { "modulator": 7, "target": "track_comp/4/ratio", "depth": 0.7, "polarity": "uni" },
      { "modulator": 2, "target": "sound/1/cutoff", "depth": -0.6, "polarity": "uni" },
      { "modulator": 2, "target": "sound/3/b_offset", "depth": 0.1, "polarity": "uni" },
      { "modulator": 3, "target": "track_fx/1/2/p3", "depth": 0.3, "polarity": "uni" },
      { "modulator": 8, "target": "track_fx/1/2/mix", "depth": 0.4, "polarity": "bi" },
      { "modulator": 4, "target": "midi_fx/3/1/p5", "depth": 0.25, "polarity": "bi" },
      { "modulator": 4, "target": "track_comp/2/threshold_db", "depth": -0.3, "polarity": "bi" },
      { "modulator": 5, "target": "master/comp/threshold_db", "depth": 0.5, "polarity": "uni" },
      { "modulator": 5, "target": "master/comp/ratio", "depth": 0.15, "polarity": "bi" },
      { "modulator": 5, "target": "master/comp/attack_ms", "depth": -0.2, "polarity": "uni" },
      { "modulator": 6, "target": "master/comp/release_ms", "depth": 0.2, "polarity": "uni" },
      { "modulator": 6, "target": "master/comp/knee_db", "depth": 0.4, "polarity": "uni" },
      { "modulator": 6, "target": "master/limit/ceiling_db", "depth": -0.1, "polarity": "uni" },
      { "modulator": 8, "target": "master/level_db", "depth": -0.05, "polarity": "bi" },
      { "modulator": 6, "target": "modulator/1/p6", "depth": 0.2, "polarity": "uni" },
      { "modulator": 8, "target": "sound/1/resonance", "sel": true, "depth": 1.0, "polarity": "uni" } ] } })";

std::uint64_t fnv1a(const std::vector<float>& v)
{
    std::uint64_t h = 1469598103934665603ull;
    for (const float x : v) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &x, sizeof bits);
        for (int b = 0; b < 4; ++b) {
            h ^= (bits >> (8 * b)) & 0xffu;
            h *= 1099511628211ull;
        }
    }
    return h;
}

} // namespace

namespace {

// Three notes through the rich bank with `modulators`' assignments.
std::vector<float> render_rich_bank(const pun::engine::SetModulators& modulators)
{
    using pun::engine::Command;
    using pun::engine::Engine;
    Engine engine(manual_config());
    engine.prepare(48000.0, 64);
    auto snapshot = std::make_unique<pun::engine::ProjectSnapshot>();
    snapshot->zone.sample = pun::test::sine_sample(220.0, 48000.0, 1.0, 0.4);
    snapshot->zone.root_key = 57;
    snapshot->zone.amp = pun::test::instant_envelope();
    snapshot->zone.filter.type = pun::engine::FilterType::low_pass;
    engine.publish(0, std::move(snapshot));
    settle(engine);
    REQUIRE(engine.select_track(3));
    REQUIRE(engine.set_track_fx(0, 1, pun::engine::EffectType::tremolo));
    SetState s = engine.capture_set();
    const auto mods = pun::test::rich_modulators();
    std::copy(mods.begin(), mods.end(), s.modulators.slots.begin());
    s.modulators.assignments = modulators.assignments;
    s.modulators.old_master_range = modulators.old_master_range;
    REQUIRE(engine.restore_set(s));
    settle(engine);

    REQUIRE(engine.push_command(Command::make_transport(pun::engine::TransportAction::start)));
    std::vector<float> out, l(64), r(64);
    float* outputs[] = {l.data(), r.data()};
    for (int n = 0; n < 3; ++n) {
        REQUIRE(engine.push_command(Command::make_note_on(static_cast<std::uint8_t>(57 + n), 0.7f, 0, 0)));
        for (int i = 0; i < 600; ++i) {
            engine.render(outputs, 2, 64);
            out.insert(out.end(), l.begin(), l.end());
            out.insert(out.end(), r.begin(), r.end());
        }
        REQUIRE(engine.push_command(Command::make_note_off(static_cast<std::uint8_t>(57 + n), 0, 0)));
    }
    return out;
}

// render_rich_bank of the old set below, recorded at d22a009: before ADR 0188
// (depth and polarity summed as depth x (2v - 1) / depth x v) and before the
// master level went above 0 dB (ADR 0372).
std::uint64_t old_set_hash()
{
    return pun::test::platform_hash(0x30a62426d51a9545ull, 0x30a62426d51a9545ull, 0x0b4e909164764286ull);
}

} // namespace

TEST_CASE("a set with depths and polarities (before ADR 0188) converts and plays bit-identically", "[sets][file]")
{
    const auto read = SetFile::from_json(depth_polarity_json);
    REQUIRE(read.state.has_value());
    REQUIRE(read.state->modulators.assignments.size() == 19);
    // BI d as -d..+d, UNI d as 0..d (a negative d: a TO below 0).
    CHECK(read.state->modulators.assignments == pun::test::rich_assignments());
    CHECK(read.state->modulators.assignments[1].from == 0.5f); // BI -0.5
    CHECK(read.state->modulators.assignments[1].to == -0.5f);
    CHECK(read.state->modulators.assignments[4].from == 0.0f); // UNI -0.6
    CHECK(read.state->modulators.assignments[4].to == -0.6f);

    CHECK(read.state->modulators.old_master_range); // no mark: from before ADR 0372
    CHECK(fnv1a(render_rich_bank(read.state->modulators)) == old_set_hash());
}

// ---- the master level's old range (issue #359, ADR 0381) ---------------------------

TEST_CASE("an old set's modulated master level plays as it did, saved again too", "[sets][file]")
{
    const auto old = SetFile::from_json(depth_polarity_json);
    REQUIRE(old.state.has_value());

    // Saved again: FROM / TO as they are, marked as shares of -60..0 dB.
    const std::string saved = SetFile::to_json(*old.state);
    const std::string mark = "\"master_level_top_db\": 0";
    const auto at = saved.find(mark);
    REQUIRE(at != std::string::npos);
    const auto again = SetFile::from_json(saved);
    REQUIRE(again.state.has_value());
    CHECK(again.state->modulators == old.state->modulators);
    CHECK(fnv1a(render_rich_bank(again.state->modulators)) == old_set_hash());

    // The FROM / TO form as 3.0.2 wrote it: no mark.
    std::string unmarked = saved;
    unmarked.replace(at, mark.size(), "\"unknown\": 0");
    const auto from_to = SetFile::from_json(unmarked);
    REQUIRE(from_to.state.has_value());
    CHECK(from_to.state->modulators == old.state->modulators);

    // The same numbers in a new set: shares of 66 dB, another sound.
    std::string fresh = saved;
    fresh.replace(at, mark.size(), "\"master_level_top_db\": 6");
    const auto now = SetFile::from_json(fresh);
    REQUIRE(now.state.has_value());
    CHECK_FALSE(now.state->modulators.old_master_range);
    CHECK(now.state->modulators.assignments == old.state->modulators.assignments);
    CHECK(fnv1a(render_rich_bank(now.state->modulators)) != old_set_hash());
}

namespace {

pun::engine::SetModulators macro_on_master(float value, float from, float to, bool old_range)
{
    pun::engine::SetModulators m;
    m.slots[0] = pun::engine::default_modulator_settings(pun::engine::ModType::macro);
    m.slots[0].values[static_cast<std::size_t>(pun::engine::MacroSetting::value)] = value;
    pun::engine::ModAssignment a;
    a.target = pun::engine::master_address(pun::engine::master_level_slot, 0);
    a.from = from;
    a.to = to;
    m.assignments = {a};
    m.old_master_range = old_range;
    return m;
}

// MAIN's level against the master at 0 dB without modulation, in dB, with
// the player's level at `level_db`; the LIMIT off.
float main_db(const pun::engine::SetModulators& modulators, float level_db)
{
    const auto rms = [](const pun::engine::SetModulators& mods, float level) {
        pun::engine::Engine engine(manual_config());
        engine.prepare(48000.0, 64);
        auto snapshot = std::make_unique<pun::engine::ProjectSnapshot>();
        snapshot->zone.sample = pun::test::sine_sample(220.0, 48000.0, 1.0, 0.1);
        snapshot->zone.root_key = 57;
        snapshot->zone.amp = pun::test::instant_envelope();
        engine.publish(0, std::move(snapshot));
        SetState s = engine.capture_set();
        s.master.limit_on = false;
        s.master.level_db = level;
        s.modulators = mods;
        REQUIRE(engine.restore_set(s));
        settle(engine);
        REQUIRE(engine.push_command(pun::engine::Command::make_note_on(57, 1.0f, 0, 0)));
        std::vector<float> l(64), r(64);
        float* outputs[] = {l.data(), r.data()};
        double sum = 0.0;
        for (int i = 0; i < 300; ++i) {
            engine.render(outputs, 2, 64);
            for (std::size_t k = 0; i >= 100 && k < l.size(); ++k) {
                sum += static_cast<double>(l[k]) * static_cast<double>(l[k]);
            }
        }
        REQUIRE(sum > 0.0);
        return std::sqrt(sum);
    };
    return static_cast<float>(20.0 * std::log10(rms(modulators, level_db) / rms({}, 0.0f)));
}

} // namespace

TEST_CASE("an old set's modulation swings the master level over 60 dB and never lifts it above 0 dB", "[sets][file]")
{
    using Catch::Approx;
    const auto close = [](double db) { return Approx(db).margin(0.02); };
    // Down and up below 0 dB: shares of 60 dB, not 66.
    CHECK(main_db(macro_on_master(1.0f, 0.0f, -0.5f, true), 0.0f) == close(-30.0));
    CHECK(main_db(macro_on_master(1.0f, 0.0f, 0.1f, true), -12.0f) == close(-6.0));
    CHECK(main_db(macro_on_master(1.0f, 0.0f, 0.1f, false), -12.0f) == close(-5.4));
    // Up from 0 dB: it stops there; a new set's goes to +6.
    CHECK(main_db(macro_on_master(1.0f, 0.0f, 0.5f, true), 0.0f) == close(0.0));
    CHECK(main_db(macro_on_master(1.0f, -0.5f, 0.5f, true), -6.0f) == close(0.0));
    CHECK(main_db(macro_on_master(1.0f, 0.0f, 0.5f, false), 0.0f) == close(6.0));
    // The player's level above 0 dB: modulation swings down from it, no higher.
    CHECK(main_db(macro_on_master(0.5f, -0.1f, 0.1f, true), 3.0f) == close(3.0));
    CHECK(main_db(macro_on_master(1.0f, 0.0f, 0.5f, true), 3.0f) == close(3.0));
    CHECK(main_db(macro_on_master(1.0f, 0.0f, -0.1f, true), 3.0f) == close(-3.0));
}

TEST_CASE("the master level's range mark: new sets round-trip, none without an assignment on it", "[sets][file]")
{
    using pun::engine::ModResult;
    SetState s;
    s.modulators = macro_on_master(1.0f, -0.25f, 0.5f, false);
    const std::string text = SetFile::to_json(s);
    CHECK(text.find("\"master_level_top_db\": 6") != std::string::npos);
    const auto read = SetFile::from_json(text);
    REQUIRE(read.state.has_value());
    CHECK(read.state->modulators == s.modulators);

    // Not on the master level: no mark, and none is missed.
    s.modulators.assignments[0].target = pun::engine::channel_address(0, pun::engine::ChannelParam::level);
    const std::string plain = SetFile::to_json(s);
    CHECK(plain.find("master_level_top_db") == std::string::npos);
    const auto untouched = SetFile::from_json(plain);
    REQUIRE(untouched.state.has_value());
    CHECK(untouched.state->modulators == s.modulators);

    // In the engine: an edit keeps the old range, the last assignment going
    // ends it, and a new set opened over an old one brings its own.
    pun::engine::Engine engine(manual_config());
    engine.prepare(48000.0, 64);
    const auto old = macro_on_master(1.0f, 0.0f, 0.5f, true);
    REQUIRE(engine.restore_modulator_bank(old));
    CHECK(engine.capture_modulators() == old);
    auto a = old.assignments[0];
    a.to = 1.0f;
    const auto revision = engine.set_revision();
    REQUIRE(engine.assign_modulation(a) == ModResult::ok);
    CHECK(engine.set_revision() != revision);
    CHECK(engine.capture_modulators().old_master_range);
    REQUIRE(engine.remove_modulation(0, a.target, false) == ModResult::ok);
    CHECK_FALSE(engine.capture_modulators().old_master_range);
    REQUIRE(engine.assign_modulation(a) == ModResult::ok);
    CHECK_FALSE(engine.capture_modulators().old_master_range);
    REQUIRE(engine.restore_modulator_bank(old));
    REQUIRE(engine.clear_modulator(0) == ModResult::ok);
    CHECK_FALSE(engine.capture_modulators().old_master_range);
    REQUIRE(engine.restore_modulator_bank(old));
    const auto fresh = macro_on_master(1.0f, 0.0f, 0.5f, false); // the same but for the range
    REQUIRE(engine.restore_modulator_bank(fresh));
    CHECK(engine.capture_modulators() == fresh);
}

TEST_CASE("FROM / TO round-trip through set.json: lopsided, inverted, a TO below 0; 0 / 0 dropped", "[sets][file]")
{
    using pun::engine::ChannelParam;
    SetState s;
    s.modulators.slots[0] = pun::engine::default_modulator_settings(pun::engine::ModType::macro);
    const auto a = [](ChannelParam p, float from, float to) {
        pun::engine::ModAssignment x;
        x.target = pun::engine::channel_address(0, p);
        x.from = from;
        x.to = to;
        return x;
    };
    const auto comp = [](std::size_t p, float from, float to) {
        pun::engine::ModAssignment x;
        x.target = pun::engine::track_comp_address(0, p);
        x.from = from;
        x.to = to;
        return x;
    };
    s.modulators.assignments = {a(ChannelParam::level, -0.1f, 0.3f), a(ChannelParam::pan, 0.7f, -0.2f),
                                comp(0, 0.0f, -0.6f), comp(1, 0.0f, 0.0f)};
    const auto read = SetFile::from_json(SetFile::to_json(s));
    REQUIRE(read.state.has_value());
    const auto& list = read.state->modulators.assignments;
    REQUIRE(list.size() == 3); // 0 / 0 is no assignment
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK(list[i] == s.modulators.assignments[i]);
    }
    // Only one of the two given: the other is 0; a range wins over a depth.
    const auto mixed = SetFile::from_json(R"({ "format": 1, "modulators": { "assignments": [
        { "modulator": 1, "target": "channel/1/level", "to": 0.4 },
        { "modulator": 1, "target": "channel/1/pan", "from": -0.3, "depth": 0.9, "polarity": "bi" } ] } })");
    REQUIRE(mixed.state.has_value());
    REQUIRE(mixed.state->modulators.assignments.size() == 2);
    CHECK(mixed.state->modulators.assignments[0].from == 0.0f);
    CHECK(mixed.state->modulators.assignments[0].to == 0.4f);
    CHECK(mixed.state->modulators.assignments[1].from == -0.3f);
    CHECK(mixed.state->modulators.assignments[1].to == 0.0f);
}

// ---- the SONG CHAIN (issue #144) ---------------------------------------------------

TEST_CASE("the SONG CHAIN round-trips through the engine and a .punset file", "[sets][file][chain]")
{
    using pun::engine::ChainStep;
    using pun::engine::Engine;
    using pun::engine::SetChainStep;
    TempDir t;
    const fs::path path = t.dir / "chain.punset";

    Engine original(manual_config());
    original.prepare(48000.0, 64);
    const auto a = original.create_scene();
    const auto b = original.create_scene();
    const auto c = original.create_scene();
    REQUIRE(original.move_scene(c, 0));
    REQUIRE(original.append_chain_step(b, 8, 2));
    REQUIRE(original.append_chain_step(a));
    REQUIRE(original.append_chain_step(c, 256, 16));
    REQUIRE(original.append_chain_step(b, ChainStep::default_length, 5));
    REQUIRE(original.set_chain_loop(true));
    const SetState s = original.capture_set();

    const auto from_text = SetFile::from_json(SetFile::to_json(s));
    REQUIRE(from_text.state.has_value());
    CHECK(from_text.state->chain == s.chain);

    REQUIRE(SetFile::write(path, s).ok);
    const auto read = SetFile::read(path);
    REQUIRE(read.state.has_value());
    CHECK(read.state->chain == s.chain);
    CHECK(*read.state == s);

    Engine restored(manual_config());
    restored.prepare(48000.0, 64);
    REQUIRE(restored.restore_set(*read.state));
    CHECK(restored.capture_set() == s);
    REQUIRE(restored.chain().steps.size() == 4);
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK(restored.chain().steps[i].same_as(original.chain().steps[i]));
    }
    CHECK(restored.chain().loop);

    // set.json: scene ids as numbers; a default length is absent.
    const std::string text = entry_text(path, "set.json");
    const juce::var json = juce::JSON::parse(juce::String::fromUTF8(text.c_str()));
    const juce::var& chain = json["chain"];
    CHECK(static_cast<bool>(chain["loop"]));
    REQUIRE(chain["steps"].size() == 4);
    CHECK(static_cast<int>(chain["steps"][0]["scene"]) == static_cast<int>(b));
    CHECK(static_cast<int>(chain["steps"][0]["length"]) == 8);
    CHECK(static_cast<int>(chain["steps"][0]["repeat"]) == 2);
    CHECK_FALSE(chain["steps"][1].getDynamicObject()->hasProperty("length"));
    CHECK(static_cast<int>(chain["steps"][1]["repeat"]) == 1);
    CHECK(static_cast<int>(chain["steps"][2]["length"]) == 256);

    // An empty chain is written too, and reads back empty.
    const auto empty = SetFile::from_json(SetFile::to_json(SetState{}));
    REQUIRE(empty.state.has_value());
    CHECK(empty.state->chain == pun::engine::SetChain{});
}

TEST_CASE("reading the chain skips what is broken and keeps the rest", "[sets][file][chain]")
{
    using pun::engine::SetChainStep;
    const auto r = SetFile::from_json(R"({ "format": 1,
        "scenes": [ { "id": 3 }, { "id": 5 } ],
        "chain": { "loop": "yes", "steps": [
            { "scene": 3, "length": 4, "repeat": 2 },
            "x",
            { "scene": 5, "length": "long", "repeat": 99 },
            { "scene": 7, "repeat": 1 },
            { "scene": 3, "length": 9999, "repeat": 0 },
            { "length": 2 },
            { "scene": 5.5 },
            { "scene": 5 } ] } })");
    REQUIRE(r.state.has_value());
    pun::engine::SetState s = *r.state;
    CHECK_FALSE(s.chain.loop); // not a bool: the default
    pun::engine::clamp_set_state(s);
    REQUIRE(s.chain.steps.size() == 4);
    CHECK(s.chain.steps[0] == SetChainStep{3, 4, 2});
    CHECK(s.chain.steps[1] == SetChainStep{5, 0, 16}); // not a number: the scene's length
    CHECK(s.chain.steps[2] == SetChainStep{3, 256, 1});
    CHECK(s.chain.steps[3] == SetChainStep{5, 0, 1});

    // No chain section (a set from before #144): an empty chain.
    const auto old = SetFile::from_json(R"({ "format": 1, "scenes": [ { "id": 1 } ] })");
    REQUIRE(old.state.has_value());
    CHECK(old.state->chain == pun::engine::SetChain{});
}

TEST_CASE("a SCENE modulator and its per-scene values round-trip through set.json; a set without them has none",
          "[sets][file][modulation][scene]")
{
    // Issue #258 (ADR 0303): "type": "scene" with "default", "smooth_ms" and
    // "scene_values" (the set scenes only, by id).
    using namespace pun::engine;
    SetState s;
    s.scenes.push_back({3, SceneContents{}});
    s.scenes.push_back({7, SceneContents{}});
    s.scenes.push_back({12, SceneContents{}});
    ModulatorSettings scene = default_modulator_settings(ModType::scene);
    scene.values[static_cast<std::size_t>(SceneModSetting::default_value)] = 0.25f;
    scene.values[static_cast<std::size_t>(SceneModSetting::smooth_ms)] = 120.0f;
    s.modulators.slots[4] = scene;
    s.modulators.scene_values[4] = {{3, 0.75f}, {12, 0.0f}};
    s.modulators.slots[9] = default_modulator_settings(ModType::scene); // every scene unset
    clamp_set_state(s);
    REQUIRE(s.modulators.scene_values[4].size() == 2);

    const std::string text = SetFile::to_json(s);
    const juce::var json = juce::JSON::parse(juce::String(text));
    const juce::var& slot = json["modulators"]["slots"][4];
    CHECK(slot["type"].toString() == "scene");
    CHECK(static_cast<double>(slot["default"]) == 0.25);
    CHECK(static_cast<double>(slot["smooth_ms"]) == 120.0);
    REQUIRE(slot["scene_values"].isArray());
    CHECK(slot["scene_values"].size() == 2);
    CHECK(static_cast<int>(slot["scene_values"][0]["scene"]) == 3);
    CHECK(static_cast<double>(slot["scene_values"][0]["value"]) == 0.75);
    CHECK(json["modulators"]["slots"][9]["scene_values"].size() == 0);
    CHECK_FALSE(json["modulators"]["slots"][0].hasProperty("scene_values")); // empty slot: null

    const auto read = SetFile::from_json(text);
    REQUIRE(read.state.has_value());
    SetState back = *read.state;
    clamp_set_state(back);
    CHECK(back.modulators == s.modulators);
    CHECK(back == s);

    // Without "scene_values": every scene unset. Wild entries are dropped or
    // clamped; a scene the set doesn't hold is dropped; a type other than
    // SCENE holds none.
    const auto old = SetFile::from_json(R"({ "format": 1, "scenes": [ { "id": 3 }, { "id": 7 } ],
        "modulators": { "slots": [ { "type": "scene", "default": 0.5 },
            { "type": "scene", "scene_values": [ { "scene": 7, "value": 2.5 }, { "scene": 3, "value": 0.25 },
                { "scene": 7, "value": 0.1 }, { "scene": 99, "value": 0.5 }, { "scene": 0, "value": 0.5 },
                { "value": 0.5 }, { "scene": 3 }, "x" ] },
            { "type": "lfo", "scene_values": [ { "scene": 3, "value": 0.5 } ] } ] } })");
    REQUIRE(old.state.has_value());
    SetState o = *old.state;
    clamp_set_state(o);
    CHECK(o.modulators.slots[0].type == ModType::scene);
    CHECK(o.modulators.scene_values[0].empty());
    CHECK(o.modulators.scene_values[1] == std::vector<ModSceneValue>{{3, 0.25f}, {7, 1.0f}});
    CHECK(o.modulators.scene_values[2].empty());
}

TEST_CASE("STEP's counts 3, 6 and 12 round-trip through set.json; an old set's 4, 8 and 16 read as saved",
          "[sets][file][step]")
{
    // Issue #284 (ADR 0324): "count" is the stored StepCount. 4, 8 and 16
    // keep 0, 1 and 2 (the sets saved before), 3, 6 and 12 are 3, 4, 5.
    using pun::engine::ModType;
    using pun::engine::StepCount;
    using pun::engine::StepSetting;
    const std::vector<std::pair<StepCount, std::size_t>> counts{
        {StepCount::four, 4}, {StepCount::eight, 8}, {StepCount::sixteen, 16},
        {StepCount::three, 3}, {StepCount::six, 6}, {StepCount::twelve, 12}};
    const auto count_at = static_cast<std::size_t>(StepSetting::count);
    SetState s;
    for (std::size_t m = 0; m < counts.size(); ++m) {
        auto& slot = s.modulators.slots[m];
        slot = pun::engine::default_modulator_settings(ModType::step);
        slot.values[count_at] = static_cast<float>(counts[m].first);
        slot.values[pun::engine::step_value_setting(m)] = 0.5f;
    }
    const std::string text = SetFile::to_json(s);
    const juce::var json = juce::JSON::parse(juce::String(text));
    for (std::size_t m = 0; m < counts.size(); ++m) {
        CAPTURE(m);
        CHECK(static_cast<int>(json["modulators"]["slots"][static_cast<int>(m)]["count"]) ==
              static_cast<int>(counts[m].first));
    }
    CHECK(static_cast<int>(json["modulators"]["slots"][0]["count"]) == 0); // 4, as before
    CHECK(static_cast<int>(json["modulators"]["slots"][1]["count"]) == 1); // 8
    CHECK(static_cast<int>(json["modulators"]["slots"][2]["count"]) == 2); // 16
    const auto read = SetFile::from_json(text);
    REQUIRE(read.state.has_value());
    CHECK(read.state->modulators == s.modulators);

    // Opened in an engine, each plays its count.
    pun::engine::Engine engine(manual_config());
    engine.prepare(48000.0, 64);
    REQUIRE(engine.restore_set(*read.state));
    CHECK(engine.capture_set().modulators == s.modulators);
    for (std::size_t m = 0; m < counts.size(); ++m) {
        CAPTURE(m);
        const float v = engine.modulation().modulator(m).values[count_at];
        CHECK(pun::engine::step_count_of_stored(static_cast<std::size_t>(v)) == counts[m].second);
    }
}

TEST_CASE("STEP's FEEL round-trips through set.json; an old set's STEP, without one, opens STRAIGHT and unchanged",
          "[sets][file][step]")
{
    // Issue #285 (ADR 0324): "feel" is the LfoFeel, after the step values.
    using pun::engine::LfoFeel;
    using pun::engine::ModType;
    using pun::engine::StepCount;
    using pun::engine::StepSetting;
    const auto feel_at = static_cast<std::size_t>(StepSetting::feel);
    SetState s;
    for (std::size_t m = 0; m < 3; ++m) {
        auto& slot = s.modulators.slots[m];
        slot = pun::engine::default_modulator_settings(ModType::step);
        slot.values[static_cast<std::size_t>(StepSetting::count)] = static_cast<float>(StepCount::twelve);
        slot.values[static_cast<std::size_t>(StepSetting::length)] = 1.0f; // 1/8
        slot.values[feel_at] = static_cast<float>(m); // STRAIGHT, TRIPLET, DOTTED
        for (std::size_t i = 0; i < pun::engine::step_max_count; ++i) {
            slot.values[pun::engine::step_value_setting(i)] = static_cast<float>(i) / 16.0f;
        }
    }
    const std::string text = SetFile::to_json(s);
    juce::var json = juce::JSON::parse(juce::String(text));
    for (int m = 0; m < 3; ++m) {
        CAPTURE(m);
        CHECK(static_cast<int>(json["modulators"]["slots"][m]["feel"]) == m);
        CHECK(json["modulators"]["slots"][m]["steps"].getArray()->size() == 16); // the step values as before
    }
    const auto read = SetFile::from_json(text);
    REQUIRE(read.state.has_value());
    CHECK(read.state->modulators == s.modulators);

    // An old set: no "feel". It opens STRAIGHT, the rest as saved.
    for (int m = 0; m < 3; ++m) {
        REQUIRE(json["modulators"]["slots"][m].getDynamicObject() != nullptr);
        json["modulators"]["slots"][m].getDynamicObject()->removeProperty("feel");
    }
    const auto old = SetFile::from_json(juce::JSON::toString(json).toStdString());
    REQUIRE(old.state.has_value());
    auto expected = s.modulators;
    for (std::size_t m = 0; m < 3; ++m) {
        expected.slots[m].values[feel_at] = static_cast<float>(LfoFeel::straight);
    }
    CHECK(old.state->modulators == expected);
    CHECK(old.state->modulators.slots[0] == s.modulators.slots[0]); // a STRAIGHT one unchanged

    // Opened in an engine, each keeps its FEEL.
    pun::engine::Engine engine(manual_config());
    engine.prepare(48000.0, 64);
    REQUIRE(engine.restore_set(*read.state));
    CHECK(engine.capture_set().modulators == s.modulators);
    for (std::size_t m = 0; m < 3; ++m) {
        CHECK(engine.modulation().modulator(m).values[feel_at] == static_cast<float>(m));
    }
}

TEST_CASE("A modulator's GATE and its targets round-trip through set.json; an old set opens with it OFF",
          "[sets][file][gate]")
{
    // Issue #298 (ADR 0343): an object "gate" on every modulator.
    using pun::engine::GateSetting;
    using pun::engine::ModType;
    const auto at = [](GateSetting g) { return static_cast<std::size_t>(g); };
    SetState s;
    const ModType types[] = {ModType::lfo,  ModType::env,   ModType::note, ModType::random,
                             ModType::step, ModType::macro, ModType::scene};
    for (std::size_t m = 0; m < 7; ++m) {
        auto& slot = s.modulators.slots[m];
        slot = pun::engine::default_modulator_settings(types[m]);
        slot.values[at(GateSetting::on)] = m % 2 == 0 ? 1.0f : 0.0f;
        slot.values[at(GateSetting::low)] = 0.1f * static_cast<float>(m);
        slot.values[at(GateSetting::low_to)] = 0.9f;
        slot.values[at(GateSetting::high)] = 0.7f;
        slot.values[at(GateSetting::high_to)] = 0.2f;
        slot.values[at(GateSetting::smooth_ms)] = 250.0f;
    }
    for (const GateSetting g : {GateSetting::low, GateSetting::smooth_ms}) {
        pun::engine::ModAssignment a;
        a.modulator = 0;
        a.target = pun::engine::modulator_setting_address(2, at(g));
        s.modulators.assignments.push_back(a);
    }
    const std::string text = SetFile::to_json(s);
    juce::var json = juce::JSON::parse(juce::String(text));
    const juce::var& mods = json["modulators"];
    CHECK(static_cast<bool>(mods["slots"][0]["gate"]["on"]));
    CHECK_FALSE(static_cast<bool>(mods["slots"][1]["gate"]["on"]));
    CHECK(static_cast<double>(mods["slots"][1]["gate"]["smooth_ms"]) == 250.0);
    CHECK(mods["assignments"][0]["target"].toString() == "modulator/3/p23");
    CHECK(mods["assignments"][1]["target"].toString() == "modulator/3/p27");
    const auto read = SetFile::from_json(text);
    REQUIRE(read.state.has_value());
    CHECK(read.state->modulators == s.modulators);

    pun::engine::Engine engine(manual_config());
    engine.prepare(48000.0, 64);
    REQUIRE(engine.restore_set(*read.state));
    CHECK(engine.capture_set().modulators == s.modulators);

    // An old set: no "gate". OFF at its defaults, the rest as saved.
    auto expected = s.modulators;
    for (std::size_t m = 0; m < 7; ++m) {
        auto* slot = mods["slots"][static_cast<int>(m)].getDynamicObject();
        REQUIRE(slot != nullptr);
        slot->removeProperty("gate");
        expected.slots[m] = pun::engine::default_modulator_settings(types[m]);
    }
    const auto old = SetFile::from_json(juce::JSON::toString(json).toStdString());
    REQUIRE(old.state.has_value());
    CHECK(old.state->modulators == expected);
}

TEST_CASE("+ ADD LAST's length round-trips through a set file; an older set reads 2 bars (issue #372)", "[sets][file]")
{
    TempDir t;
    for (const std::uint32_t bars : pun::engine::add_last_lengths) {
        SetState s;
        s.transport.add_last_bars = bars;
        const fs::path path = t.dir / ("len" + std::to_string(bars) + ".punk3");
        REQUIRE(SetFile::write(path, s).ok);
        const auto read = SetFile::read(path);
        REQUIRE(read.state.has_value());
        CHECK(read.state->transport.add_last_bars == bars);
        CHECK(*read.state == s);
        const std::string text = entry_text(path, "set.json");
        const juce::var json = juce::JSON::parse(juce::String::fromUTF8(text.c_str()));
        CHECK(static_cast<int>(json["transport"]["add_last_bars"]) == static_cast<int>(bars));
    }

    // An older set has no add_last_bars: 2 bars.
    const auto old = SetFile::from_json(
        R"({ "format": 2, "transport": { "tempo_bpm": 120, "beats_per_bar": 4, "beat_unit": 4, "launch_quantize": "bar" } })");
    REQUIRE(old.state.has_value());
    CHECK(old.state->transport.add_last_bars == 2);
    // Not 1, 2, 4 or 8, or not a number: 2 bars.
    for (const char* v : {"3", "0", "-4", "16", "\"four\"", "1000000000"}) {
        const auto odd = SetFile::from_json(std::string(R"({ "format": 2, "transport": { "add_last_bars": )") + v + " } }");
        REQUIRE(odd.state.has_value());
        CHECK(odd.state->transport.add_last_bars == 2);
    }
    const auto eight = SetFile::from_json(R"({ "format": 2, "transport": { "add_last_bars": 8 } })");
    REQUIRE(eight.state.has_value());
    CHECK(eight.state->transport.add_last_bars == 8);
}

TEST_CASE("a MACRO's inputs, INV and operation round-trip through set.json, written only off their defaults",
          "[sets][file][modulation]")
{
    // Issue #441 (ADR 0464): "a" / "b" by name, "op", "a_inv" / "b_inv";
    // absent (an older set, or a MACRO at its defaults): KNOB, NONE, AxB.
    using pun::engine::MacroOp;
    using pun::engine::MacroSetting;
    using pun::engine::ModType;
    const auto at = [](MacroSetting k) { return static_cast<std::size_t>(k); };
    const auto base = SetFile::from_json(R"({ "format": 1 })");
    REQUIRE(base.state.has_value());
    SetState s = *base.state;
    s.modulators.slots[0] = pun::engine::default_modulator_settings(ModType::lfo);
    s.modulators.slots[1] = pun::engine::default_modulator_settings(ModType::env);
    auto duck = pun::engine::default_modulator_settings(ModType::macro);
    duck.values[at(MacroSetting::a)] = pun::engine::macro_a_of(0);   // M1
    duck.values[at(MacroSetting::b)] = pun::engine::macro_b_of(15);  // M16
    duck.values[at(MacroSetting::b_inv)] = 1.0f;
    s.modulators.slots[2] = duck;
    auto depth = pun::engine::default_modulator_settings(ModType::macro);
    depth.values[at(MacroSetting::value)] = 0.5f;
    depth.values[at(MacroSetting::b)] = pun::engine::macro_b_knob;
    depth.values[at(MacroSetting::op)] = static_cast<float>(MacroOp::div);
    depth.values[at(MacroSetting::a_inv)] = 1.0f;
    s.modulators.slots[3] = depth;
    auto plain = pun::engine::default_modulator_settings(ModType::macro);
    plain.values[at(MacroSetting::value)] = 0.4f;
    s.modulators.slots[4] = plain;

    const std::string text = SetFile::to_json(s);
    const auto r = SetFile::from_json(text);
    REQUIRE(r.state.has_value());
    CHECK(r.state->modulators == s.modulators);

    const juce::var json = juce::JSON::parse(juce::String(text));
    const juce::var& slots = json["modulators"]["slots"];
    CHECK(slots[2]["a"].toString() == "m1");
    CHECK(slots[2]["b"].toString() == "m16");
    CHECK(static_cast<bool>(slots[2]["b_inv"]));
    CHECK_FALSE(slots[2].hasProperty("op")); // AxB, the default
    CHECK_FALSE(slots[2].hasProperty("a_inv"));
    CHECK(slots[3]["b"].toString() == "knob");
    CHECK(slots[3]["op"].toString() == "div");
    CHECK(static_cast<bool>(slots[3]["a_inv"]));
    CHECK_FALSE(slots[3].hasProperty("a")); // KNOB
    for (const char* key : {"a", "b", "op", "a_inv", "b_inv"}) {
        CHECK_FALSE(slots[4].hasProperty(key)); // the MACRO before #441, as it was written
    }

    // An older set's MACRO: the defaults. Names this build doesn't know: the defaults too.
    const auto old = SetFile::from_json(R"({ "format": 1, "modulators": { "slots": [
        { "type": "macro", "value": 0.4, "smoothing_ms": 20 },
        { "type": "macro", "value": 0.4, "a": "m99", "b": "wobble", "op": "pow" } ] } })");
    REQUIRE(old.state.has_value());
    CHECK(old.state->modulators.slots[0] == plain);
    CHECK(old.state->modulators.slots[1] == plain);
}

TEST_CASE("a set keeps each sound's direction; an old set plays B in the track's", "[sets][file][direction]")
{
    // Issue #442 (ADR 0466 item 9): "direction" is A's (what a build before
    // it reads, for both sounds), "b_direction" B's.
    using pun::engine::PlayDirection;
    SetState s;
    s.tracks.resize(2);
    s.tracks[0].direction = PlayDirection::forward;
    s.tracks[0].b_direction = PlayDirection::reverse;
    s.tracks[1].direction = PlayDirection::ping_pong;
    s.tracks[1].b_direction = PlayDirection::forward;
    const std::string text = SetFile::to_json(s);
    const auto r = SetFile::from_json(text);
    REQUIRE(r.state.has_value());
    REQUIRE(r.state->tracks.size() == 2);
    CHECK(r.state->tracks[0].direction == PlayDirection::forward);
    CHECK(r.state->tracks[0].b_direction == PlayDirection::reverse);
    CHECK(r.state->tracks[1].direction == PlayDirection::ping_pong);
    CHECK(r.state->tracks[1].b_direction == PlayDirection::forward);
    const juce::var json = juce::JSON::parse(juce::String(text));
    CHECK(json["tracks"][0]["direction"].toString() == "forward");
    CHECK(json["tracks"][0]["b_direction"].toString() == "reverse");
    CHECK(json["tracks"][1]["direction"].toString() == "ping_pong");
    CHECK(json["tracks"][1]["b_direction"].toString() == "forward");

    // A set from before: no "b_direction". B takes the track's direction, so
    // it sounds the same.
    juce::var old = juce::JSON::parse(juce::String(text));
    for (int i = 0; i < 2; ++i) {
        auto* o = old["tracks"][i].getDynamicObject();
        REQUIRE(o != nullptr);
        o->removeProperty("b_direction");
    }
    const auto before = SetFile::from_json(juce::JSON::toString(old).toStdString());
    REQUIRE(before.state.has_value());
    CHECK(before.state->tracks[0].direction == PlayDirection::forward);
    CHECK(before.state->tracks[0].b_direction == PlayDirection::forward);
    CHECK(before.state->tracks[1].direction == PlayDirection::ping_pong);
    CHECK(before.state->tracks[1].b_direction == PlayDirection::ping_pong);
    // An unknown name (a newer build's): the track's direction, as when absent.
    auto* o = old["tracks"][0].getDynamicObject();
    o->setProperty("b_direction", "sideways");
    const auto odd = SetFile::from_json(juce::JSON::toString(old).toStdString());
    REQUIRE(odd.state.has_value());
    CHECK(odd.state->tracks[0].b_direction == PlayDirection::forward);
}
