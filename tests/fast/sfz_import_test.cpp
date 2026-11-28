// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SFZ import (issue #197, ADR 0223): .sfz text into keymap zones
// (platform/sfz_import.hpp), samples decoded through JUCE (WAV, AIFF, FLAC,
// Ogg Vorbis), one AMP envelope per sound, and a report of what couldn't be
// mapped. The .sfz files and their samples are written here, into temporary
// folders.

#include "support/temp_path.hpp"

#include <pun/engine/keymap.hpp>
#include <pun/platform/sfz_import.hpp>

#include <juce_audio_formats/juce_audio_formats.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;
using Catch::Approx;
using pun::engine::Keymap;
using pun::engine::KeymapZone;
using pun::platform::import_sfz;
using pun::platform::parse_sfz;
using pun::platform::sfz_note;
using pun::platform::ImportResult;
using pun::platform::SfzReport;

namespace {

constexpr double rate = 48000.0;

struct TempFolder {
    fs::path path;
    TempFolder()
    {
        path = pun::test::unique_temp_path("pun-sfz-test");
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempFolder()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    TempFolder(const TempFolder&) = delete;
    TempFolder& operator=(const TempFolder&) = delete;
};

enum class Format { wav, aiff, flac, ogg };

std::unique_ptr<juce::AudioFormat> make_format(Format f)
{
    switch (f) {
    case Format::wav: return std::make_unique<juce::WavAudioFormat>();
    case Format::aiff: return std::make_unique<juce::AiffAudioFormat>();
    case Format::flac: return std::make_unique<juce::FlacAudioFormat>();
    case Format::ogg: return std::make_unique<juce::OggVorbisAudioFormat>();
    }
    return nullptr;
}

// A short sine (mono, or stereo), written with JUCE's writer. `loop`: a
// WAV smpl loop [ls, le] (inclusive) and unity note.
bool write_sample(const fs::path& path, Format f, std::int64_t frames = 4800, double file_rate = rate,
                  int channels = 1, int loop_start = -1, int loop_end = -1, int unity = -1)
{
    fs::create_directories(path.parent_path());
    const juce::File file(path.wstring().c_str());
    (void)file.deleteFile();
    std::unique_ptr<juce::OutputStream> out = std::make_unique<juce::FileOutputStream>(file);
    std::unordered_map<juce::String, juce::String> meta;
    if (loop_start >= 0) {
        meta["NumSampleLoops"] = "1";
        meta["Loop0Identifier"] = "0";
        meta["Loop0Type"] = "0";
        meta["Loop0Start"] = juce::String(loop_start);
        meta["Loop0End"] = juce::String(loop_end);
        meta["Loop0Fraction"] = "0";
        meta["Loop0PlayCount"] = "0";
        meta["MidiUnityNote"] = juce::String(unity >= 0 ? unity : 60);
        meta["MidiPitchFraction"] = "0";
        meta["NumCueLoops"] = "0";
    }
    auto options = juce::AudioFormatWriterOptions{}
                       .withSampleRate(file_rate)
                       .withNumChannels(channels)
                       .withBitsPerSample(f == Format::ogg ? 32 : 16)
                       .withMetadataValues(meta);
    if (f == Format::ogg) {
        options = options.withQualityOptionIndex(4);
    }
    auto writer = make_format(f)->createWriterFor(out, options);
    if (writer == nullptr) {
        return false;
    }
    std::vector<std::vector<float>> data(static_cast<std::size_t>(channels),
                                         std::vector<float>(static_cast<std::size_t>(frames)));
    for (std::size_t c = 0; c < data.size(); ++c) {
        for (std::size_t i = 0; i < data[c].size(); ++i) {
            data[c][i] = static_cast<float>(0.4 * std::sin(2.0 * 3.14159265358979 * 440.0 * static_cast<double>(i) /
                                                           file_rate));
        }
    }
    std::vector<const float*> ptrs;
    for (auto& d : data) {
        ptrs.push_back(d.data());
    }
    const bool ok = writer->writeFromFloatArrays(ptrs.data(), channels, static_cast<int>(frames));
    writer.reset();
    return ok;
}

void write_text(const fs::path& path, const std::string& text)
{
    fs::create_directories(path.parent_path());
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f << text;
}

int dropped(const std::vector<std::string>& report)
{
    return static_cast<int>(std::count_if(report.begin(), report.end(), [](const std::string& s) { return s.rfind("DROPPED ", 0) == 0; }));
}

bool any_contains(const std::vector<std::string>& list, const std::string& part)
{
    return std::any_of(list.begin(), list.end(), [&](const std::string& s) { return s.find(part) != std::string::npos; });
}

} // namespace

TEST_CASE("sfz: note names and numbers use SFZ octaves, c4 is 60", "[sfz][import]")
{
    CHECK(sfz_note("c4") == 60);
    CHECK(sfz_note("C4") == 60);
    CHECK(sfz_note("c#4") == 61);
    CHECK(sfz_note("db4") == 61);
    CHECK(sfz_note("a4") == 69);
    CHECK(sfz_note("b3") == 59);
    CHECK(sfz_note("cb4") == 59);
    CHECK(sfz_note("c-1") == 0);
    CHECK(sfz_note("g9") == 127);
    CHECK(sfz_note("60") == 60);
    CHECK(sfz_note(" 61 ") == 61);
    CHECK(sfz_note("60.0") == 60);
    CHECK(sfz_note("128") == -1);
    CHECK(sfz_note("-1") == -1);
    CHECK(sfz_note("h4") == -1);
    CHECK(sfz_note("c") == -1);
    CHECK(sfz_note("g#9") == -1);
    CHECK(sfz_note("") == -1);
    CHECK(sfz_note("c4x") == -1);
}

TEST_CASE("sfz: regions inherit from control, global, master and group, the nearest wins", "[sfz][import]")
{
    TempFolder t;
    REQUIRE(write_sample(t.path / "samples" / "low.wav", Format::wav));
    REQUIRE(write_sample(t.path / "samples" / "sub dir" / "high.wav", Format::wav, 2400));
    write_text(t.path / "piano.sfz", R"(// a comment line
<control> default_path=samples/
<global> volume=-6 /* a block
comment over lines */ lovel=1 hivel=127
<master> pan=-50
<group> lokey=c3 hikey=b3 pitch_keycenter=c3
<region> sample=low.wav
<region> sample=sub dir\high.wav lokey=c4 hikey=c5 pitch_keycenter=62 volume=-3 // the second
<group>
<region> sample=low.wav key=c6 pan=100
)");
    const ImportResult r = import_sfz(t.path / "piano.sfz", rate);
    REQUIRE(r.ok);
    CHECK(r.name == "piano");
    CHECK(r.samples == 2); // low.wav decoded once for two regions
    REQUIRE(r.zones.size() == 3);
    const KeymapZone& a = r.zones[0];
    CHECK(a.key_lo == 48);
    CHECK(a.key_hi == 59);
    CHECK(a.root_key == 48);
    CHECK(a.gain_db == Approx(-6.0));
    CHECK(a.pan == Approx(-0.5));
    const KeymapZone& b = r.zones[1];
    CHECK(b.key_lo == 60);
    CHECK(b.key_hi == 72);
    CHECK(b.root_key == 62);
    CHECK(b.gain_db == Approx(-3.0));
    CHECK(b.sample->frames() == 2400); // high.wav, in its folder with a space, through a backslash
    const KeymapZone& c = r.zones[2];
    CHECK(c.key_lo == 84); // the new <group> cleared the old one's keys; key= sets the centre too
    CHECK(c.key_hi == 84);
    CHECK(c.root_key == 84);
    CHECK(c.gain_db == Approx(-6.0)); // still the <global>'s
    CHECK(c.pan == Approx(1.0));
    CHECK(a.sample == c.sample);
    CHECK(r.report.empty());
    const auto km = Keymap::make(r.zones);
    REQUIRE(km != nullptr);
    CHECK(km->size() == 3);
}

TEST_CASE("sfz: velocity layers keep their ranges", "[sfz][import]")
{
    TempFolder t;
    REQUIRE(write_sample(t.path / "soft.wav", Format::wav));
    REQUIRE(write_sample(t.path / "hard.wav", Format::wav));
    write_text(t.path / "vel.sfz", "<group> lokey=36 hikey=48 pitch_keycenter=42\n"
                                   "<region> sample=soft.wav lovel=0 hivel=63\n"
                                   "<region> sample=hard.wav lovel=64 hivel=127\n");
    const ImportResult r = import_sfz(t.path / "vel.sfz", rate);
    REQUIRE(r.zones.size() == 2);
    CHECK(r.zones[0].vel_lo == 1); // 0 reads as 1
    CHECK(r.zones[0].vel_hi == 63);
    CHECK(r.zones[1].vel_lo == 64);
    CHECK(r.zones[1].vel_hi == 127);
    const auto km = Keymap::make(r.zones);
    REQUIRE(km != nullptr);
    CHECK(km->cell(40, 30).size() == 1);
    CHECK(km->cell(40, 30)[0] == 0);
    CHECK(km->cell(40, 100)[0] == 1);
}

TEST_CASE("sfz: seq_length and seq_position become round-robin groups in sequence order", "[sfz][import]")
{
    TempFolder t;
    // Each sample's length names it: 1000 + 100 x its place in play order.
    const std::vector<std::string> names{"solo.wav", "a1.wav", "a2.wav", "a3.wav", "b1.wav", "b2.wav"};
    for (std::size_t k = 0; k < names.size(); ++k) {
        REQUIRE(write_sample(t.path / names[k], Format::wav, 1000 + 100 * static_cast<std::int64_t>(k)));
    }
    write_text(t.path / "rr.sfz", "<region> sample=solo.wav key=30\n"
                                  "<group> seq_length=3 lokey=60 hikey=64\n"
                                  "<region> sample=a3.wav seq_position=3\n"
                                  "<region> sample=a1.wav seq_position=1\n"
                                  "<region> sample=a2.wav seq_position=2\n"
                                  "<group> seq_length=2 lokey=65 hikey=70\n"
                                  "<region> sample=b2.wav seq_position=2\n"
                                  "<region> sample=b1.wav seq_position=1\n");
    const ImportResult r = import_sfz(t.path / "rr.sfz", rate);
    REQUIRE(r.zones.size() == 6);
    for (std::size_t k = 0; k < r.zones.size(); ++k) {
        CHECK(r.zones[k].sample->frames() == 1000 + 100 * static_cast<std::int64_t>(k));
    }
    CHECK(r.zones[0].group == 0);
    CHECK(r.zones[1].group == 1);
    CHECK(r.zones[3].group == 1);
    CHECK(r.zones[4].group == 2);
    CHECK(r.zones[5].group == 2);
    const auto km = Keymap::make(r.zones);
    REQUIRE(km != nullptr);
    CHECK(km->group_count() == 2);
    CHECK(km->cell(62, 100).size() == 3);
}

TEST_CASE("sfz: offset, end and loops map to S / E and the zone loop", "[sfz][import]")
{
    TempFolder t;
    REQUIRE(write_sample(t.path / "plain.wav", Format::wav, 4800));
    REQUIRE(write_sample(t.path / "looped.wav", Format::wav, 4800, rate, 1, 1000, 3999, 57));
    write_text(t.path / "loops.sfz",
               "<region> sample=plain.wav offset=100 end=3999 loop_mode=loop_continuous loop_start=200 loop_end=2199 "
               "loop_crossfade=0.02\n"
               "<region> sample=plain.wav loop_mode=no_loop loop_start=200 loop_end=2199\n"
               "<region> sample=looped.wav pitch_keycenter=sample\n"
               "<region> sample=looped.wav loop_mode=no_loop\n"
               "<region> sample=plain.wav loopmode=loop_sustain\n"
               "<region> sample=plain.wav loop_mode=one_shot\n"
               "<region> sample=plain.wav end=0\n");
    const ImportResult r = import_sfz(t.path / "loops.sfz", rate);
    REQUIRE(r.zones.size() == 6);
    const KeymapZone& a = r.zones[0];
    CHECK(a.start == 100);
    CHECK(a.end == 4000); // SFZ's end is the last frame
    CHECK(a.loop.on);
    CHECK(a.loop.start == 200);
    CHECK(a.loop.end == 2200);
    CHECK(a.loop.crossfade_ms == Approx(20.0));
    CHECK_FALSE(r.zones[1].loop.on);
    CHECK(r.zones[1].start == 0);
    CHECK(r.zones[1].end == -1);
    const KeymapZone& c = r.zones[2]; // no loop_mode: the file's own loop
    CHECK(c.loop.on);
    CHECK(c.loop.start == 1000);
    CHECK(c.loop.end == 4000);
    CHECK(c.loop.crossfade_ms == 0.0); // a hard seam, as SFZ plays
    CHECK(c.root_key == 57);           // the file's unity note
    CHECK_FALSE(r.zones[3].loop.on);
    CHECK(r.zones[4].loop.on); // loop_sustain: on, the whole sample
    CHECK(r.zones[4].loop.start == 0);
    CHECK(r.zones[4].loop.end == -1);
    CHECK_FALSE(r.zones[5].loop.on);
    CHECK(any_contains(r.report, "loop_sustain"));
    CHECK(any_contains(r.report, "one_shot"));
    CHECK(any_contains(r.report, "silent"));
}

TEST_CASE("sfz: offsets and loops are scaled when a sample is converted to the engine's rate", "[sfz][import]")
{
    TempFolder t;
    REQUIRE(write_sample(t.path / "s.wav", Format::wav, 4410, 44100.0));
    write_text(t.path / "rate.sfz", "<region> sample=s.wav offset=441 end=4409 loop_mode=loop_continuous "
                                    "loop_start=882 loop_end=2204\n");
    const ImportResult r = import_sfz(t.path / "rate.sfz", rate);
    REQUIRE(r.zones.size() == 1);
    CHECK(r.zones[0].sample->sample_rate() == rate);
    CHECK(r.zones[0].start == 480);
    CHECK(r.zones[0].end == r.zones[0].sample->frames());
    CHECK(r.zones[0].loop.start == 960);
    CHECK(r.zones[0].loop.end == 2400);
    const ImportResult kept = import_sfz(t.path / "rate.sfz", 0.0);
    REQUIRE(kept.zones.size() == 1);
    CHECK(kept.zones[0].sample->sample_rate() == 44100.0);
    CHECK(kept.zones[0].start == 441);
}

TEST_CASE("sfz: the AMP envelope is the regions' shared value, else the most common, reported", "[sfz][import]")
{
    TempFolder t;
    REQUIRE(write_sample(t.path / "s.wav", Format::wav));
    {
        write_text(t.path / "same.sfz", "<global> ampeg_attack=0.01 ampeg_decay=0.5 ampeg_sustain=50 ampeg_release=1.5\n"
                                        "<region> sample=s.wav key=60\n<region> sample=s.wav key=61\n");
        const ImportResult r = import_sfz(t.path / "same.sfz", rate);
        REQUIRE(r.ok);
        REQUIRE(r.envelope.has_value());
        CHECK(r.envelope->attack_seconds == Approx(0.01));
        CHECK(r.envelope->decay_seconds == Approx(0.5));
        CHECK(r.envelope->sustain_level == Approx(0.5f));
        CHECK(r.envelope->release_seconds == Approx(1.5));
        CHECK(r.report.empty());
    }
    {
        write_text(t.path / "differ.sfz", "<global> ampeg_release=0.8\n"
                                          "<region> sample=s.wav key=60\n<region> sample=s.wav key=61\n"
                                          "<region> sample=s.wav key=62 ampeg_release=2\n");
        const ImportResult r = import_sfz(t.path / "differ.sfz", rate);
        REQUIRE(r.ok);
        REQUIRE(r.envelope.has_value());
        CHECK(r.envelope->release_seconds == Approx(0.8));
        CHECK(r.envelope->attack_seconds == 0.0); // unset stages: SFZ's defaults
        CHECK(r.envelope->decay_seconds == 0.0);
        CHECK(r.envelope->sustain_level == 1.0f);
        CHECK(any_contains(r.report, "ampeg_release differs"));
    }
    {
        write_text(t.path / "none.sfz", "<region> sample=s.wav\n");
        const ImportResult r = import_sfz(t.path / "none.sfz", rate);
        REQUIRE(r.ok);
        CHECK_FALSE(r.envelope.has_value()); // the track's stays
    }
}

TEST_CASE("sfz: tune and transpose fold into the root and fine tune", "[sfz][import]")
{
    TempFolder t;
    REQUIRE(write_sample(t.path / "s.wav", Format::wav));
    write_text(t.path / "pitch.sfz", "<region> sample=s.wav pitch_keycenter=60 transpose=2\n"
                                     "<region> sample=s.wav pitch_keycenter=60 tune=30\n"
                                     "<region> sample=s.wav pitch_keycenter=60 tune=-70\n"
                                     "<region> sample=s.wav pitch_keycenter=60 transpose=-12 tune=125\n");
    const ImportResult r = import_sfz(t.path / "pitch.sfz", rate);
    REQUIRE(r.zones.size() == 4);
    CHECK(r.zones[0].root_key == 58); // 2 semitones up: the root 2 lower
    CHECK(r.zones[0].fine_tune_cents == 0.0);
    CHECK(r.zones[1].root_key == 60);
    CHECK(r.zones[1].fine_tune_cents == Approx(30.0));
    CHECK(r.zones[2].root_key == 61); // -70 cents: a semitone down, +30
    CHECK(r.zones[2].fine_tune_cents == Approx(30.0));
    CHECK(r.zones[3].root_key == 71); // -1075 cents: 11 semitones down, then +25
    CHECK(r.zones[3].fine_tune_cents == Approx(25.0));
}

TEST_CASE("sfz: WAV, AIFF, FLAC and Ogg Vorbis samples load, mono and stereo", "[sfz][import]")
{
    TempFolder t;
    REQUIRE(write_sample(t.path / "a.wav", Format::wav, 2400, rate, 2));
    REQUIRE(write_sample(t.path / "b.aiff", Format::aiff, 2400));
    REQUIRE(write_sample(t.path / "c.flac", Format::flac, 2400, 44100.0));
    REQUIRE(write_sample(t.path / "d.ogg", Format::ogg, 9600, rate, 2));
    write_text(t.path / "formats.sfz", "<region> sample=a.wav key=60\n<region> sample=b.aiff key=61\n"
                                       "<region> sample=c.flac key=62\n<region> sample=d.ogg key=63\n");
    const ImportResult r = import_sfz(t.path / "formats.sfz", rate);
    REQUIRE(r.zones.size() == 4);
    CHECK(r.report.empty());
    CHECK(r.zones[0].sample->channel_count() == 2);
    CHECK(r.zones[1].sample->channel_count() == 1);
    CHECK(r.zones[2].sample->sample_rate() == rate);
    CHECK(r.zones[3].sample->channel_count() == 2);
    CHECK(r.zones[3].sample->frames() > 9000);
    // The Ogg decodes to the sine, not silence.
    float peak = 0.0f;
    for (std::int64_t i = 0; i < r.zones[3].sample->frames(); ++i) {
        peak = std::max(peak, std::abs(r.zones[3].sample->channel(0)[i]));
    }
    CHECK(peak > 0.3f);
    CHECK(r.audio_bytes > 0);
}

TEST_CASE("sfz: a missing sample is reported and its regions dropped, the rest load", "[sfz][import]")
{
    TempFolder t;
    REQUIRE(write_sample(t.path / "here.wav", Format::wav));
    write_text(t.path / "broken.wav", "not audio");
    write_text(t.path / "m.sfz", "<region> sample=here.wav key=60\n<region> sample=gone.wav key=61\n"
                                 "<region> sample=gone.wav key=62\n<region> sample=broken.wav key=63\n"
                                 "<region> key=64\n");
    const ImportResult r = import_sfz(t.path / "m.sfz", rate);
    REQUIRE(r.ok);
    CHECK(r.zones.size() == 1);
    CHECK(any_contains(r.report, "SAMPLE MISSING: gone.wav"));
    CHECK(dropped(r.report) == 4);
    CHECK(any_contains(r.report, "sample missing: gone.wav"));
    CHECK(any_contains(r.report, "broken.wav"));
    CHECK(any_contains(r.report, "no sample"));

    write_text(t.path / "none.sfz", "<region> sample=gone.wav\n");
    const ImportResult none = import_sfz(t.path / "none.sfz", rate);
    CHECK_FALSE(none.ok);
    CHECK(none.error.find("NO PLAYABLE REGIONS") != std::string::npos);
    CHECK(none.zones.empty());
    const ImportResult no_file = import_sfz(t.path / "nowhere.sfz", rate);
    CHECK_FALSE(no_file.ok);
    CHECK(no_file.error.find("FILE MISSING") != std::string::npos);
}

TEST_CASE("sfz: unsupported opcodes and headers are counted, other triggers dropped", "[sfz][import]")
{
    TempFolder t;
    REQUIRE(write_sample(t.path / "s.wav", Format::wav));
    write_text(t.path / "u.sfz", "<control> set_cc1=64 default_path=./\n"
                                 "<global> lorand=0 hirand=0.5 ampeg_hold=1\n"
                                 "<effect> type=reverb\n"
                                 "<curve> v000=0 v127=1\n"
                                 "<group> fil_type=lpf_2p cutoff=500\n"
                                 "<region> sample=s.wav lorand=0.5 hirand=1\n"
                                 "<region> sample=s.wav trigger=release\n"
                                 "<region> sample=*sine\n"
                                 "<region> sample=s.wav hikey=-1\n");
    const ImportResult r = import_sfz(t.path / "u.sfz", rate);
    REQUIRE(r.ok);
    CHECK(r.zones.size() == 1);
    CHECK(any_contains(r.report, "SKIPPED OPCODE: lorand (2)"));
    CHECK(any_contains(r.report, "SKIPPED OPCODE: hirand (2)"));
    CHECK(any_contains(r.report, "SKIPPED OPCODE: set_cc1 (1)"));
    CHECK(any_contains(r.report, "SKIPPED OPCODE: cutoff (1)"));
    CHECK(any_contains(r.report, "SKIPPED OPCODE: ampeg_hold (1)"));
    CHECK_FALSE(any_contains(r.report, "SKIPPED OPCODE: type"));  // inside <effect>: counted with the header
    CHECK(any_contains(r.report, "SKIPPED HEADER: <effect> (1)"));
    CHECK(any_contains(r.report, "SKIPPED HEADER: <curve> (1)"));
    CHECK(any_contains(r.report, "trigger=release"));
    CHECK(any_contains(r.report, "generated sample"));
    CHECK(any_contains(r.report, "not played by keys"));
}

TEST_CASE("sfz: #define and #include are followed, problems reported", "[sfz][import]")
{
    TempFolder t;
    REQUIRE(write_sample(t.path / "s.wav", Format::wav));
    write_text(t.path / "parts" / "regions.sfz", "<region> sample=s.wav key=$KEY\n#include \"parts/loop.sfz\"\n");
    write_text(t.path / "parts" / "loop.sfz", "#include \"parts/loop.sfz\"\n<region> sample=s.wav key=$KEY2\n");
    write_text(t.path / "main.sfz", "#define $KEY 40\n#define $KEY2 41\n#define $VOL -12\n"
                                    "<global> volume=$VOL\n"
                                    "#include \"parts\\regions.sfz\"\n"
                                    "#include \"parts/absent.sfz\"\n"
                                    "#include broken\n");
    const ImportResult r = import_sfz(t.path / "main.sfz", rate);
    REQUIRE(r.zones.size() == 2);
    CHECK(r.zones[0].key_lo == 40);
    CHECK(r.zones[0].gain_db == Approx(-12.0));
    CHECK(r.zones[1].key_lo == 41);
    CHECK(any_contains(r.report, "includes itself"));
    CHECK(any_contains(r.report, "absent.sfz\" not found"));
    CHECK(any_contains(r.report, "bad #include"));
}

TEST_CASE("sfz: note_offset and octave_offset shift the keys", "[sfz][import]")
{
    TempFolder t;
    REQUIRE(write_sample(t.path / "s.wav", Format::wav));
    write_text(t.path / "o.sfz", "<control> octave_offset=1 note_offset=-2\n<region> sample=s.wav key=72\n");
    const ImportResult r = import_sfz(t.path / "o.sfz", rate);
    REQUIRE(r.zones.size() == 1);
    CHECK(r.zones[0].key_lo == 62); // a played 62 sounds as 72
    CHECK(r.zones[0].root_key == 62);
}

TEST_CASE("sfz: bad syntax is skipped and reported, the good regions still load", "[sfz][import]")
{
    TempFolder t;
    REQUIRE(write_sample(t.path / "s.wav", Format::wav));
    write_text(t.path / "bad.sfz", "lokey=10\n"
                                   "<region sample=s.wav\n"
                                   "<region> sample=s.wav key=60 garbage lovel=abc =5 hikey=zz\n"
                                   "<region> sample=s.wav key=61 tune=lots seq_length=0\n"
                                   "#pragma whatever\n"
                                   "<region> sample=s.wav key=62 /* never closed\n");
    const ImportResult r = import_sfz(t.path / "bad.sfz", rate);
    REQUIRE(r.ok);
    CHECK(r.zones.size() == 3);
    CHECK(r.zones[0].vel_lo == 1);
    CHECK(any_contains(r.report, "header not closed"));
    CHECK(any_contains(r.report, "not an opcode"));
    CHECK(any_contains(r.report, "bad value lovel=abc"));
    CHECK(any_contains(r.report, "bad value hikey=zz"));
    CHECK(any_contains(r.report, "bad value tune=lots"));
    CHECK(any_contains(r.report, "unknown directive"));
    CHECK(any_contains(r.report, "never closed"));
    CHECK(any_contains(r.report, "before any header"));
}

TEST_CASE("sfz: over 256 regions the rest are dropped and reported", "[sfz][import]")
{
    TempFolder t;
    REQUIRE(write_sample(t.path / "s.wav", Format::wav, 480));
    std::string text = "<group> sample=s.wav\n";
    for (int k = 0; k < 300; ++k) {
        text += "<region> key=" + std::to_string(k % 128) + "\n";
    }
    write_text(t.path / "many.sfz", text);
    const ImportResult r = import_sfz(t.path / "many.sfz", rate);
    CHECK(r.zones.size() == Keymap::max_zones);
    CHECK(r.samples == 1);
    CHECK(dropped(r.report) == 300 - Keymap::max_zones);
    CHECK(any_contains(r.report, "over 256 zones"));
}

TEST_CASE("sfz: fuzzed text never crashes the parser or the import", "[sfz][import][fuzz]")
{
    TempFolder t;
    REQUIRE(write_sample(t.path / "s.wav", Format::wav, 480));
    const std::string seed = "<control> default_path=./\n#define $K 60\n<global> volume=-3 ampeg_release=0.5\n"
                             "<group> seq_length=2 lokey=c3 hikey=c#4\n"
                             "<region> sample=s.wav seq_position=1 offset=10 end=400 loop_mode=loop_continuous "
                             "loop_start=20 loop_end=300 tune=-20 transpose=1 pan=30\n"
                             "<region> sample=s.wav seq_position=2 key=$K lovel=64 hivel=127 /* c */ // d\n"
                             "#include \"s.wav\"\n";
    const std::string alphabet = "<>=/*#\"$ \n\t\\abcdefgklmnoprstuvxyz_0123456789-.";
    std::mt19937 rng(197);
    SfzReport report;
    for (int round = 0; round < 400; ++round) {
        std::string text = seed;
        const int edits = 1 + static_cast<int>(rng() % 12);
        for (int e = 0; e < edits; ++e) {
            const std::size_t at = text.empty() ? 0 : rng() % text.size();
            switch (rng() % 4) {
            case 0: // replace a byte, sometimes with any byte
                if (!text.empty()) {
                    text[at] = rng() % 3 == 0 ? static_cast<char>(rng() % 256) : alphabet[rng() % alphabet.size()];
                }
                break;
            case 1: text.insert(at, 1, alphabet[rng() % alphabet.size()]); break;
            case 2:
                if (!text.empty()) {
                    text.erase(at, 1 + rng() % 8);
                }
                break;
            default: text.insert(at, text.substr(rng() % text.size(), rng() % 20)); break;
            }
        }
        report = SfzReport{};
        CHECK_NOTHROW((void)parse_sfz(text, t.path, report));
        if (round % 20 == 0) {
            write_text(t.path / "fuzz.sfz", text);
            const ImportResult r = import_sfz(t.path / "fuzz.sfz", rate);
            CHECK((r.ok || !r.error.empty()));
            if (r.ok) {
                CHECK(Keymap::make(r.zones) != nullptr);
            }
        }
    }
    // Random bytes.
    for (int round = 0; round < 50; ++round) {
        std::string text(static_cast<std::size_t>(rng() % 2000), '\0');
        for (char& c : text) {
            c = static_cast<char>(rng() % 256);
        }
        report = SfzReport{};
        CHECK_NOTHROW((void)parse_sfz(text, {}, report));
        CHECK(report.notes.size() <= SfzReport::max_notes + 1);
    }
}
