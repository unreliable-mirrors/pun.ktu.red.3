// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Decent Sampler import (issue #198, ADR 0223): .dspreset XML into keymap
// zones (platform/dspreset_import.hpp). The presets and their tiny samples
// are written here, into temporary folders.

#include "support/temp_path.hpp"

#include <pun/engine/keymap.hpp>
#include <pun/platform/dspreset_import.hpp>
#include <pun/platform/sound_file.hpp>

#include <juce_audio_formats/juce_audio_formats.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;
using Catch::Approx;
using pun::platform::import_dspreset;
using pun::platform::ImportResult;

namespace {

struct TempFolder {
    fs::path path;
    TempFolder()
    {
        path = pun::test::unique_temp_path("pun-dspreset-test");
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempFolder()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

// A short tone, written with JUCE's writer (WAV unless the format says).
bool write_sample(const fs::path& path, std::int64_t frames, double rate = 48000.0, int channels = 1,
                  std::unordered_map<juce::String, juce::String> meta = {}, bool ogg = false)
{
    fs::create_directories(path.parent_path());
    const juce::File file(path.wstring().c_str());
    (void)file.deleteFile();
    std::unique_ptr<juce::OutputStream> out = std::make_unique<juce::FileOutputStream>(file);
    auto options = juce::AudioFormatWriterOptions{}
                       .withSampleRate(rate)
                       .withNumChannels(channels)
                       .withBitsPerSample(16)
                       .withMetadataValues(meta);
    std::unique_ptr<juce::AudioFormat> format;
    if (ogg) {
        format = std::make_unique<juce::OggVorbisAudioFormat>();
    } else {
        format = std::make_unique<juce::WavAudioFormat>();
    }
    auto writer = format->createWriterFor(out, options);
    if (writer == nullptr) {
        return false;
    }
    std::vector<std::vector<float>> data(static_cast<std::size_t>(channels));
    std::vector<const float*> ptrs;
    for (auto& d : data) {
        d.resize(static_cast<std::size_t>(frames));
        for (std::size_t i = 0; i < d.size(); ++i) {
            d[i] = static_cast<float>(0.3 * std::sin(2.0 * 3.14159265358979 * 220.0 * static_cast<double>(i) / rate));
        }
        ptrs.push_back(d.data());
    }
    const bool ok = writer->writeFromFloatArrays(ptrs.data(), channels, static_cast<int>(frames));
    writer.reset();
    return ok;
}

void write_text(const fs::path& path, const std::string& text)
{
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f << text;
}

ImportResult import_text(const TempFolder& dir, const std::string& xml, double rate = 48000.0)
{
    const fs::path p = dir.path / "inst.dspreset";
    write_text(p, xml);
    return import_dspreset(p, rate);
}

bool reported(const ImportResult& r, const std::string& part)
{
    return std::any_of(r.report.begin(), r.report.end(),
                       [&](const std::string& line) { return line.find(part) != std::string::npos; });
}

std::string report_text(const ImportResult& r)
{
    std::string s;
    for (const auto& line : r.report) {
        s += line + "\n";
    }
    return s + r.error;
}

} // namespace

TEST_CASE("dspreset import inherits attributes from groups to samples", "[platform][import]")
{
    TempFolder dir;
    REQUIRE(write_sample(dir.path / "Samples" / "c3.wav", 4800));
    REQUIRE(write_sample(dir.path / "Samples" / "e3.wav", 4800, 48000.0, 2));
    const auto r = import_text(dir, R"(<?xml version="1.0" encoding="UTF-8"?>
<DecentSampler minVersion="1.0.0">
  <groups volume="-3dB" pan="-50">
    <group volume="0.5" tuning="1.25" loNote="C3" hiNote="63" rootNote="60">
      <sample path="Samples/c3.wav" tuning="0.5"/>
      <sample path="Samples\e3.wav" loNote="64" hiNote="F#3" rootNote="64" pan="100" volume="-1 dB"/>
      <sample path="./Samples/c3.wav" loNote="0" hiNote="10"/>
    </group>
  </groups>
</DecentSampler>)");
    INFO(report_text(r));
    REQUIRE(r.ok);
    CHECK(r.name == "inst");
    REQUIRE(r.zones.size() == 3);
    CHECK(r.samples == 2); // the same file twice is read once
    CHECK(r.audio_bytes == (4800u + 4800u * 2u) * sizeof(float));

    const auto& a = r.zones[0];
    CHECK(a.key_lo == 60);
    CHECK(a.key_hi == 63);
    // tuning 1.25 + 0.5 = 1.75 semitones up: the root two lower, -25 cents.
    CHECK(a.root_key == 58);
    CHECK(a.fine_tune_cents == Approx(-25.0));
    // -3 dB, then 0.5 (-6.02 dB): they multiply.
    CHECK(a.gain_db == Approx(-3.0 + 20.0 * std::log10(0.5)).margin(1e-6));
    CHECK(a.pan == Approx(-0.5)); // from <groups>
    CHECK(a.sample == r.zones[2].sample);
    CHECK(a.sample->channel_count() == 1);

    const auto& b = r.zones[1];
    CHECK(b.key_lo == 64);
    CHECK(b.key_hi == 66); // F#3
    CHECK(b.root_key == 63); // 64 with the group's 1.25 semitones
    CHECK(b.fine_tune_cents == Approx(25.0));
    CHECK(b.pan == Approx(1.0));
    CHECK(b.gain_db == Approx(-3.0 + 20.0 * std::log10(0.5) - 1.0).margin(1e-6));
    CHECK(b.sample->channel_count() == 2);
    CHECK(r.zones[2].key_hi == 10);
    CHECK_FALSE(r.envelope.has_value()); // no ADSR in the file: the track's stays
    CHECK(r.report.empty());
}

TEST_CASE("dspreset import maps velocity layers", "[platform][import]")
{
    TempFolder dir;
    REQUIRE(write_sample(dir.path / "soft.wav", 2000));
    REQUIRE(write_sample(dir.path / "hard.wav", 2000));
    const auto r = import_text(dir, R"(<DecentSampler><groups>
  <group loNote="48" hiNote="72" rootNote="60">
    <sample path="soft.wav" loVel="1" hiVel="63"/>
    <sample path="hard.wav" loVel="64" hiVel="127"/>
  </group></groups></DecentSampler>)");
    INFO(report_text(r));
    REQUIRE(r.ok);
    REQUIRE(r.zones.size() == 2);
    CHECK(r.zones[0].vel_lo == 1);
    CHECK(r.zones[0].vel_hi == 63);
    CHECK(r.zones[1].vel_lo == 64);
    CHECK(r.zones[1].vel_hi == 127);

    const auto km = pun::engine::Keymap::make(r.zones);
    REQUIRE(km != nullptr);
    const auto soft = km->cell(60, 30);
    const auto hard = km->cell(60, 100);
    REQUIRE(soft.size() == 1);
    REQUIRE(hard.size() == 1);
    CHECK(soft[0] == 0);
    CHECK(hard[0] == 1);
    CHECK(km->cell(40, 100).empty()); // outside the key range
}

TEST_CASE("dspreset import maps S/E and loops", "[platform][import]")
{
    TempFolder dir;
    REQUIRE(write_sample(dir.path / "a.wav", 2000));
    REQUIRE(write_sample(dir.path / "half.wav", 2000, 24000.0));
    REQUIRE(write_sample(dir.path / "smpl.wav", 2000, 48000.0, 1,
                         {{"NumSampleLoops", "1"}, {"Loop0Start", "300"}, {"Loop0End", "1299"}, {"Loop0Type", "0"}}));
    const auto r = import_text(dir, R"(<DecentSampler><groups><group>
    <sample path="a.wav" start="100" end="1899" loopEnabled="true" loopStart="200" loopEnd="1699" loopCrossfade="480"/>
    <sample path="half.wav" start="100" end="899" loopEnabled="1" loopStart="200" loopEnd="699"/>
    <sample path="smpl.wav" loopEnabled="true"/>
    <sample path="a.wav" loopEnabled="true"/>
    <sample path="a.wav" loopStart="10" loopEnd="20"/>
  </group></groups></DecentSampler>)");
    INFO(report_text(r));
    REQUIRE(r.ok);
    REQUIRE(r.zones.size() == 5);

    const auto& a = r.zones[0];
    CHECK(a.start == 100);
    CHECK(a.end == 1900); // `end` is the last frame played
    CHECK(a.loop.on);
    CHECK(a.loop.start == 200);
    CHECK(a.loop.end == 1700);
    CHECK(a.loop.crossfade_ms == Approx(10.0)); // 480 frames at 48 kHz

    // A 24 kHz file at a 48 kHz engine: the frames double with the audio.
    const auto& h = r.zones[1];
    CHECK(h.sample->sample_rate() == Approx(48000.0));
    CHECK(h.sample->frames() == 4000);
    CHECK(h.start == 200);
    CHECK(h.end == 1800);
    CHECK(h.loop.start == 400);
    CHECK(h.loop.end == 1400);

    // Loop on without points: the WAV's smpl loop.
    const auto& s = r.zones[2];
    CHECK(s.loop.on);
    CHECK(s.loop.start == 300);
    CHECK(s.loop.end == 1300);

    // Without points or a smpl chunk: all of S..E, reported.
    CHECK(r.zones[3].loop.on);
    CHECK(r.zones[3].loop.start == 0);
    CHECK(reported(r, "NO LOOP POINTS: a.wav"));

    // Points without loopEnabled: no loop.
    CHECK_FALSE(r.zones[4].loop.on);

    // The keymap resolves those loops onto the trimmed copy.
    const auto km = pun::engine::Keymap::make(r.zones);
    REQUIRE(km != nullptr);
    CHECK(km->playable(0)->frames() == 1800);
    CHECK(km->loop(0).start == 100);
    CHECK(km->loop(0).end == 1600);
}

TEST_CASE("dspreset import maps round robin to groups", "[platform][import]")
{
    TempFolder dir;
    for (const char* n : {"rr1.wav", "rr2.wav", "rr3.wav", "rr4.wav", "solo.wav", "x1.wav", "x2.wav"}) {
        REQUIRE(write_sample(dir.path / n, 1000));
    }
    const auto r = import_text(dir, R"(<DecentSampler>
  <groups seqMode="round_robin" seqLength="3" loNote="60" hiNote="60" rootNote="60">
    <group seqPosition="3"><sample path="rr3.wav"/></group>
    <group seqPosition="1"><sample path="rr1.wav"/></group>
    <group seqPosition="2"><sample path="rr2.wav"/></group>
    <group seqPosition="4"><sample path="rr4.wav"/></group>
    <group seqMode="always"><sample path="solo.wav"/></group>
    <group seqMode="random" loNote="70" hiNote="70">
      <sample path="x2.wav" seqPosition="2"/>
      <sample path="x1.wav" seqPosition="1"/>
    </group>
  </groups></DecentSampler>)");
    INFO(report_text(r));
    REQUIRE(r.ok);
    REQUIRE(r.zones.size() == 6); // rr4 is past seqLength: dropped
    CHECK(reported(r, "seqPosition PAST seqLength"));
    CHECK(reported(r, "seqMode=\"random\" PLAYS IN TURN"));

    // In play order: the one outside the round robin first, then by
    // position: solo, rr1, x1, rr2, x2, rr3.
    CHECK(r.zones[0].group == 0); // solo
    const std::uint32_t g = r.zones[1].group;
    CHECK(g != 0);
    CHECK(r.zones[3].group == g); // rr1 / x1 at position 1, rr2 / x2 at 2, rr3 at 3
    CHECK(r.zones[5].group == g);
    CHECK(r.zones[1].key_lo != r.zones[2].key_lo); // rr1 and x1: two groups
    CHECK(r.zones[1].group != r.zones[2].group);
    CHECK(r.zones[2].group == r.zones[4].group);

    // On note 60 the three alternate as one group in position order.
    const auto km = pun::engine::Keymap::make(r.zones);
    REQUIRE(km != nullptr);
    const auto cell = km->cell(60, 100);
    REQUIRE(cell.size() == 4); // solo + rr1, rr2, rr3
    CHECK(km->group_index(cell[1]) == km->group_index(cell[2]));
    CHECK(km->group_index(cell[2]) == km->group_index(cell[3]));
    CHECK(km->group_index(cell[0]) == 0);
    CHECK(r.zones[cell[1]].sample->frames() == 1000);
}

TEST_CASE("dspreset import reads the AMP envelope", "[platform][import]")
{
    TempFolder dir;
    REQUIRE(write_sample(dir.path / "a.wav", 1000));
    SECTION("from the groups")
    {
        const auto r = import_text(dir, R"(<DecentSampler><groups attack="0.01" decay="0.5" sustain="0.25" release="1.5">
      <group><sample path="a.wav"/><sample path="a.wav" loNote="0" hiNote="1"/></group></groups></DecentSampler>)");
        INFO(report_text(r));
        REQUIRE(r.ok);
        REQUIRE(r.envelope.has_value());
        CHECK(r.envelope->attack_seconds == Approx(0.01));
        CHECK(r.envelope->decay_seconds == Approx(0.5));
        CHECK(r.envelope->sustain_level == Approx(0.25f));
        CHECK(r.envelope->release_seconds == Approx(1.5));
        CHECK(r.report.empty());
    }
    SECTION("partly set: the rest keeps the defaults; zones that differ are reported")
    {
        const auto r = import_text(dir, R"(<DecentSampler><groups>
      <group release="99"><sample path="a.wav"/><sample path="a.wav" release="0.1"/></group></groups></DecentSampler>)");
        REQUIRE(r.ok);
        REQUIRE(r.envelope.has_value());
        const pun::engine::AmpEnvelopeSettings defaults;
        CHECK(r.envelope->attack_seconds == defaults.attack_seconds);
        CHECK(r.envelope->sustain_level == defaults.sustain_level);
        CHECK(r.envelope->release_seconds == Approx(pun::engine::AmpEnvelopeSettings::max_seconds)); // clamped
        CHECK(reported(r, "DIFFERENT ENVELOPES"));
    }
}

TEST_CASE("dspreset import reports a missing sample", "[platform][import]")
{
    TempFolder dir;
    REQUIRE(write_sample(dir.path / "here.wav", 1000));
    write_text(dir.path / "broken.wav", "not audio at all");
    write_text(dir.path / "tune.mp3", "not read");
    SECTION("the others still import")
    {
        const auto r = import_text(dir, R"(<DecentSampler><groups><group>
      <sample path="here.wav"/><sample path="gone.wav"/><sample path="gone.wav" loNote="1"/>
      <sample path="broken.wav"/><sample/><sample path="tune.mp3"/>
    </group></groups></DecentSampler>)");
        INFO(report_text(r));
        REQUIRE(r.ok);
        CHECK(r.zones.size() == 1);
        CHECK(r.samples == 1);
        CHECK(reported(r, "MISSING SAMPLE: gone.wav"));
        CHECK(std::count_if(r.report.begin(), r.report.end(),
                            [](const std::string& l) { return l.find("gone.wav") != std::string::npos; }) == 1);
        CHECK(reported(r, "BROKEN FILE: broken.wav"));
        CHECK(reported(r, "WITHOUT A path"));
        CHECK(reported(r, "UNSUPPORTED FILE: tune.mp3"));
    }
    SECTION("none left: an error")
    {
        const auto r = import_text(dir, R"(<DecentSampler><groups><group><sample path="gone.wav"/></group></groups></DecentSampler>)");
        CHECK_FALSE(r.ok);
        CHECK(r.zones.empty());
        CHECK(r.error.find("NO PLAYABLE SAMPLES") != std::string::npos);
        CHECK(reported(r, "MISSING SAMPLE: gone.wav"));
    }
}

TEST_CASE("dspreset import reports skipped elements and attributes", "[platform][import]")
{
    TempFolder dir;
    REQUIRE(write_sample(dir.path / "a.wav", 1000));
    const auto r = import_text(dir, R"(<DecentSampler pluginVersion="1">
  <ui width="812" height="375"><tab><labeled-knob parameterName="Tone"/></tab></ui>
  <groups ampVelTrack="1">
    <group name="main" tags="x" ampVelTrack="0.5">
      <sample path="a.wav" attackCurve="-100"/>
      <sample path="a.wav" trigger="release"/>
      <sample path="a.wav" trigger="first" loNote="Z9"/>
      <effects><effect type="lowpass"/></effects>
    </group>
    <group enabled="false"><sample path="a.wav"/></group>
  </groups>
  <effects><effect type="reverb"/></effects>
  <modulators><lfo/></modulators>
  <midi><cc number="1"/></midi>
  <noteSequences/>
</DecentSampler>)");
    INFO(report_text(r));
    REQUIRE(r.ok);
    CHECK(r.zones.size() == 2);
    CHECK(reported(r, "SKIPPED <ui>"));
    CHECK(reported(r, "SKIPPED <effects>"));
    CHECK(reported(r, "SKIPPED <modulators>"));
    CHECK(reported(r, "SKIPPED <midi>"));
    CHECK(reported(r, "SKIPPED <noteSequences>"));
    CHECK(reported(r, "SKIPPED <effects> IN A <group>"));
    CHECK(reported(r, "SKIPPED A DISABLED <group>"));
    CHECK(reported(r, "SKIPPED RELEASE-TRIGGERED SAMPLES"));
    CHECK(reported(r, "trigger=\"first\""));
    CHECK(reported(r, "BAD VALUE: loNote=\"Z9\""));
    CHECK(reported(r, "IGNORED ATTRIBUTE ampVelTrack (2)"));
    CHECK(reported(r, "IGNORED ATTRIBUTE attackCurve"));
    CHECK(reported(r, "IGNORED ATTRIBUTE tags"));
    CHECK(reported(r, "IGNORED ATTRIBUTE pluginVersion") == false); // the root's own attributes say nothing
    CHECK_FALSE(reported(r, "IGNORED ATTRIBUTE name"));
    CHECK(r.zones[1].key_lo == 0); // the bad note reads as the default
}

TEST_CASE("dspreset import refuses bad files with a reason", "[platform][import]")
{
    TempFolder dir;
    const auto refused = [&](const std::string& text, const std::string& why) {
        const auto r = import_text(dir, text);
        INFO(text << " -> " << r.error);
        CHECK_FALSE(r.ok);
        CHECK(r.zones.empty());
        CHECK(r.error.find(why) != std::string::npos);
    };
    refused("<DecentSampler><groups><group><sample path=\"a.wav\"></group>", "BAD XML");
    refused("<DecentSampler", "NO PLAYABLE SAMPLES"); // JUCE's parser is lenient: an open root reads as empty
    refused(std::string("\x00\xff\xfe garbage \x01", 13), "BAD XML");
    refused("", "EMPTY FILE");
    refused("<sfz><region/></sfz>", "NOT A DECENT SAMPLER PRESET");
    refused("<DecentSampler/>", "NO PLAYABLE SAMPLES");

    const auto missing = import_dspreset(dir.path / "nope.dspreset", 48000.0);
    CHECK_FALSE(missing.ok);
    CHECK(missing.error.find("FILE MISSING") != std::string::npos);
    CHECK(pun::platform::is_dspreset_file("x/Piano.DSPRESET"));
    CHECK_FALSE(pun::platform::is_dspreset_file("x/piano.sfz"));
}

TEST_CASE("dspreset import survives mangled presets", "[platform][import]")
{
    TempFolder dir;
    REQUIRE(write_sample(dir.path / "a.wav", 500));
    const std::string good = R"(<DecentSampler><groups attack="0.1" seqMode="round_robin" seqLength="2">
  <group volume="-3dB" seqPosition="1" tuning="0.3"><sample path="a.wav" loNote="10" hiNote="C4" rootNote="60" start="5" end="400" loopEnabled="true" loopStart="20" loopEnd="300" loopCrossfade="50" pan="20" loVel="5" hiVel="90"/></group>
  <group seqPosition="2"><sample path="a.wav" volume="0.7"/></group>
</groups></DecentSampler>)";
    const auto r = import_text(dir, good);
    REQUIRE(r.ok);

    // Deterministic mangling: cuts, byte flips, wild numbers.
    std::uint32_t seed = 12345;
    const auto next = [&] {
        seed = seed * 1664525u + 1013904223u;
        return seed >> 8;
    };
    const char* wild[] = {"1e308", "-1e308", "nan", "inf", "-0", "99999999999999999999", "", "0x10", "C#-9",
                          "Bb99", "-dB", "1e-320", "\"", "&amp;", "<"};
    int ok = 0;
    for (int i = 0; i < 300; ++i) {
        std::string text = good;
        switch (i % 3) {
        case 0: text.resize(next() % text.size()); break;
        case 1:
            for (int k = 0; k < 4; ++k) {
                text[next() % text.size()] = static_cast<char>(next() & 0xff);
            }
            break;
        default: {
            // Replace one quoted value with a wild one.
            std::vector<std::size_t> quotes;
            for (std::size_t q = 0; q < text.size(); ++q) {
                if (text[q] == '"') {
                    quotes.push_back(q);
                }
            }
            const std::size_t pair = (next() % (quotes.size() / 2)) * 2;
            text.replace(quotes[pair] + 1, quotes[pair + 1] - quotes[pair] - 1,
                         wild[next() % (sizeof(wild) / sizeof(wild[0]))]);
            break;
        }
        }
        const auto m = import_text(dir, text);
        CHECK((m.ok || !m.error.empty()));
        if (m.ok) {
            ++ok;
            CHECK(m.zones.size() <= pun::engine::Keymap::max_zones);
            for (const auto& z : m.zones) {
                CHECK(z.key_lo <= z.key_hi);
                CHECK(z.vel_lo >= 1);
                CHECK(std::isfinite(z.gain_db));
                CHECK(std::isfinite(z.fine_tune_cents));
                CHECK(std::isfinite(z.loop.crossfade_ms));
            }
            CHECK(pun::engine::Keymap::make(m.zones) != nullptr);
        }
    }
    CHECK(ok > 0);
}

TEST_CASE("dspreset import drops zones past 256", "[platform][import]")
{
    TempFolder dir;
    REQUIRE(write_sample(dir.path / "a.wav", 200));
    std::string xml = "<DecentSampler><groups><group>";
    for (int i = 0; i < 300; ++i) {
        xml += "<sample path=\"a.wav\" loNote=\"" + std::to_string(i % 128) + "\" hiNote=\"" +
               std::to_string(i % 128) + "\"/>";
    }
    xml += "</group></groups></DecentSampler>";
    const auto r = import_text(dir, xml);
    REQUIRE(r.ok);
    CHECK(r.zones.size() == 256);
    CHECK(reported(r, "OVER 256 ZONES: 44 DROPPED"));
    CHECK(r.samples == 1);
}

TEST_CASE("dspreset import reads Ogg Vorbis samples", "[platform][import]")
{
    TempFolder dir;
    REQUIRE(write_sample(dir.path / "tone.ogg", 4800, 44100.0, 2, {}, true));
    const auto r = import_text(dir, R"(<DecentSampler><groups><group><sample path="tone.ogg" rootNote="57"/></group></groups></DecentSampler>)");
    INFO(report_text(r));
    REQUIRE(r.ok);
    REQUIRE(r.zones.size() == 1);
    CHECK(r.zones[0].sample->channel_count() == 2);
    CHECK(r.zones[0].sample->sample_rate() == Approx(48000.0));
    CHECK(r.zones[0].root_key == 57);

    // A track's OPEN FILE... still takes WAV, AIFF and FLAC only.
    const auto direct = pun::platform::load_sample_file(dir.path / "tone.ogg", 0.0);
    CHECK(direct.ok);
    CHECK(direct.format == "OGG");
    CHECK(pun::platform::is_sample_file(dir.path / "tone.ogg"));
    CHECK_FALSE(pun::platform::is_sound_file(dir.path / "tone.ogg"));
    CHECK_FALSE(pun::platform::load_sound_file(dir.path / "tone.ogg", 48000.0).ok);
}
