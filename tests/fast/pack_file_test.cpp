// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The instruments pack (issue #244, ADR 0285): Ogg Vorbis in a saved
// sound's samples/, the .punk3pack's reader (its sounds, one read on
// demand, the bad-pack reasons) and the installer (copy, replace, refuse).
// Packs are made here: a small keymap, its samples encoded as Ogg by the
// test. Platform test.

#include "support/temp_path.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/set_state.hpp>
#include <pun/platform/pack_file.hpp>
#include <pun/platform/set_file.hpp>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace pun::engine;
using pun::platform::InstalledPack;
using pun::platform::PackFile;
using pun::platform::PackInfo;
using pun::platform::PackSound;
using pun::platform::SetFile;
namespace pack_reason = pun::platform::pack_reason;
namespace set_reason = pun::platform::set_reason;

namespace {

juce::File to_juce(const fs::path& p) { return juce::File(juce::String(p.wstring().c_str())); }

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("pack-file");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    [[nodiscard]] fs::path operator/(const char* name) const { return dir / name; }
};

constexpr double rate = 44100.0;

std::shared_ptr<const Sample> tone(double note, bool stereo)
{
    const auto frames = static_cast<std::size_t>(rate * 0.25);
    const auto l = pun::test::sine_wave(pun::test::note_frequency(note), rate, frames, 0.5);
    if (!stereo) {
        return Sample::make_mono(rate, l);
    }
    const auto r = pun::test::sine_wave(pun::test::note_frequency(note), rate, frames, 0.3, 0.7);
    return Sample::make_stereo(rate, l, r);
}

// A tiny keymap: three zones an octave apart, the middle one stereo.
SetState keymap_sound()
{
    SetState s;
    s.tracks.resize(1);
    s.channels.resize(1);
    for (int i = 0; i < 3; ++i) {
        KeymapZone z;
        z.sample = tone(48.0 + 12.0 * i, i == 1);
        z.key_lo = static_cast<std::uint8_t>(42 + 12 * i);
        z.key_hi = static_cast<std::uint8_t>(53 + 12 * i);
        z.root_key = static_cast<std::uint8_t>(48 + 12 * i);
        s.tracks[0].a.keymap.push_back(z);
    }
    s.tracks[0].amp.release_seconds = 0.4;
    clamp_set_state(s);
    return s;
}

std::string entry_text(juce::ZipFile& zip, const char* name)
{
    const auto* e = zip.getEntry(name);
    REQUIRE(e != nullptr);
    std::unique_ptr<juce::InputStream> in(zip.createStreamForEntry(*e));
    REQUIRE(in != nullptr);
    return in->readEntireStreamAsString().toStdString();
}

void replace_all(std::string& s, const std::string& from, const std::string& to)
{
    for (auto at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size())) {
        s.replace(at, from.size(), to);
    }
}

void write_zip(const fs::path& path, juce::ZipFile::Builder& zip)
{
    std::error_code ec;
    fs::remove(path, ec);
    juce::FileOutputStream out(to_juce(path));
    REQUIRE(out.openedOk());
    REQUIRE(zip.writeToStream(out, nullptr));
}

// `sound` as a .punk3sound whose samples are Ogg Vorbis: write_sound's
// file, each WAV encoded as Ogg (stored, as write_sound stores) and
// sound.json naming the .ogg files.
void write_ogg_sound(const fs::path& path, const SetState& sound)
{
    fs::path wav_version = path;
    wav_version += ".wav.punk3sound";
    REQUIRE(SetFile::write_sound(wav_version, sound));
    juce::ZipFile::Builder out;
    {
        juce::ZipFile in(to_juce(wav_version));
        std::string json = entry_text(in, "sound.json");
        replace_all(json, ".wav\"", ".ogg\"");
        out.addEntry(std::make_unique<juce::MemoryInputStream>(json.data(), json.size(), true), 6, "sound.json",
                     juce::Time::getCurrentTime());
        for (int i = 0; i < in.getNumEntries(); ++i) {
            const auto* e = in.getEntry(i);
            if (!e->filename.startsWith("samples/") || !e->filename.endsWith(".wav")) {
                continue;
            }
            juce::WavAudioFormat wav;
            std::unique_ptr<juce::AudioFormatReader> reader(wav.createReaderFor(in.createStreamForEntry(i), true));
            REQUIRE(reader != nullptr);
            juce::AudioBuffer<float> audio(static_cast<int>(reader->numChannels),
                                           static_cast<int>(reader->lengthInSamples));
            REQUIRE(reader->read(&audio, 0, audio.getNumSamples(), 0, true, true));
            const juce::String ogg_name = e->filename.upToLastOccurrenceOf(".", false, false) + ".ogg";
            const fs::path ogg_file = path.parent_path() / (path.filename().string() + "-" +
                                                            ogg_name.fromLastOccurrenceOf("/", false, false).toStdString());
            {
                std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::FileOutputStream>(to_juce(ogg_file));
                auto options = juce::AudioFormatWriterOptions{}
                                   .withSampleRate(reader->sampleRate)
                                   .withNumChannels(static_cast<int>(reader->numChannels))
                                   .withBitsPerSample(32)
                                   .withQualityOptionIndex(6);
                juce::OggVorbisAudioFormat ogg;
                auto writer = ogg.createWriterFor(stream, options);
                REQUIRE(writer != nullptr);
                REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()));
            }
            out.addFile(to_juce(ogg_file), 0, ogg_name);
        }
    }
    write_zip(path, out);
}

// A pack of `count` Ogg sounds (copies of the keymap), named and grouped.
struct MadePack {
    fs::path path;
    PackInfo info;
};
MadePack make_pack(const fs::path& dir, const std::string& file, const std::string& name, const std::string& version)
{
    const std::vector<std::pair<std::string, std::string>> sounds{
        {"GRAND PIANO", "piano"}, {"PIPE ORGAN", "organs"}, {"STRINGS", "strings"}};
    MadePack p;
    p.path = dir / file;
    p.info.name = name;
    p.info.version = version;
    p.info.credits = "Recordings: Versilian Studios (CC0)";
    std::vector<fs::path> sources;
    for (const auto& [sound_name, group] : sounds) {
        std::string stem = sound_name;
        replace_all(stem, " ", "-");
        const fs::path source = dir / (file + "-" + stem + ".punk3sound");
        write_ogg_sound(source, keymap_sound());
        sources.push_back(source);
        p.info.sounds.push_back({sound_name, group, stem + ".punk3sound"});
    }
    REQUIRE(PackFile::write(p.path, p.info, sources));
    return p;
}

// A zip of named entries, each `compression` (0: stored).
void zip_of(const fs::path& path, const std::vector<std::pair<std::string, std::string>>& entries,
            int compression = 0)
{
    juce::ZipFile::Builder zip;
    for (const auto& [name, bytes] : entries) {
        zip.addEntry(std::make_unique<juce::MemoryInputStream>(bytes.data(), bytes.size(), true), compression,
                     juce::String(name), juce::Time::getCurrentTime());
    }
    write_zip(path, zip);
}

std::string file_bytes(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// The RMS of a - b over the RMS of a.
double relative_error(const Sample& a, const Sample& b, std::uint32_t c)
{
    double err = 0.0;
    double sig = 0.0;
    for (std::int64_t i = 0; i < a.frames(); ++i) {
        const double x = a.channel(c)[i];
        const double d = x - b.channel(c)[i];
        err += d * d;
        sig += x * x;
    }
    return std::sqrt(err / sig);
}

} // namespace

TEST_CASE("packs: a sound's samples may be Ogg Vorbis, decoded on read", "[platform][pack]")
{
    TempDir t;
    const SetState original = keymap_sound();
    const fs::path path = t / "OGG KEYMAP.punk3sound";
    write_ogg_sound(path, original);

    const auto r = SetFile::read_sound(path);
    INFO(r.reason);
    REQUIRE(r.state);
    const auto& zones = r.state->tracks.at(0).a.keymap;
    const auto& made = original.tracks[0].a.keymap;
    REQUIRE(zones.size() == made.size());
    for (std::size_t i = 0; i < zones.size(); ++i) {
        REQUIRE(zones[i].sample != nullptr);
        CHECK(zones[i].key_lo == made[i].key_lo);
        CHECK(zones[i].root_key == made[i].root_key);
        CHECK(zones[i].sample->sample_rate() == rate);
        CHECK(zones[i].sample->frames() == made[i].sample->frames());
        CHECK(zones[i].sample->channel_count() == made[i].sample->channel_count());
        for (std::uint32_t c = 0; c < zones[i].sample->channel_count(); ++c) {
            // Lossy, but the same tone: within -30 dB.
            CHECK(relative_error(*made[i].sample, *zones[i].sample, c) < 0.03);
        }
    }
    CHECK(r.state->tracks[0].amp.release_seconds == original.tracks[0].amp.release_seconds);

    SECTION("saved again, it is WAV")
    {
        const fs::path again = t / "AGAIN.punk3sound";
        REQUIRE(SetFile::write_sound(again, *r.state));
        juce::ZipFile zip(to_juce(again));
        for (int i = 0; i < zip.getNumEntries(); ++i) {
            CHECK_FALSE(zip.getEntry(i)->filename.endsWithIgnoreCase(".ogg"));
        }
        const auto back = SetFile::read_sound(again);
        REQUIRE(back.state);
        CHECK(*back.state == *r.state);
    }
}

TEST_CASE("packs: an Ogg sample that can't be decoded fails the sound's read", "[platform][pack]")
{
    TempDir t;
    const fs::path good = t / "GOOD.punk3sound";
    write_ogg_sound(good, keymap_sound());
    juce::ZipFile in(to_juce(good));
    std::vector<std::pair<std::string, std::string>> entries;
    const fs::path bad = t / "BAD.punk3sound";
    for (int i = 0; i < in.getNumEntries(); ++i) {
        const auto name = in.getEntry(i)->filename.toStdString();
        juce::MemoryBlock block;
        std::unique_ptr<juce::InputStream> s(in.createStreamForEntry(i));
        s->readIntoMemoryBlock(block);
        std::string bytes(static_cast<const char*>(block.getData()), block.getSize());
        if (name == "samples/0002.ogg") {
            bytes = "OggS but not really a Vorbis stream at all";
        }
        entries.emplace_back(name, bytes);
    }
    zip_of(bad, entries);
    const auto r = SetFile::read_sound(bad);
    CHECK_FALSE(r.state);
    CHECK(r.reason == set_reason::bad_sample);
}

TEST_CASE("packs: a pack lists its sounds with their groups, and reads one on demand", "[platform][pack]")
{
    TempDir t;
    const auto made = make_pack(t.dir, "pun-instruments-1.0.0.punk3pack", "INSTRUMENTS", "1.0.0");

    const auto r = PackFile::read(made.path);
    INFO(r.reason << " " << r.detail);
    REQUIRE(r);
    CHECK(*r.pack == made.info);
    REQUIRE(r.pack->sounds.size() == 3);
    CHECK(r.pack->sounds[0].name == "GRAND PIANO");
    CHECK(r.pack->sounds[0].group == "piano");
    CHECK(r.pack->sounds[1].group == "organs");
    CHECK(r.pack->credits == "Recordings: Versilian Studios (CC0)");

    // The sounds are stored, so each reads straight from the pack.
    {
        juce::ZipFile zip(to_juce(made.path));
        const auto* e = zip.getEntry("GRAND-PIANO.punk3sound");
        REQUIRE(e != nullptr);
        std::unique_ptr<juce::InputStream> s(zip.createStreamForEntry(*e));
        CHECK(dynamic_cast<juce::BufferedInputStream*>(s.get()) == nullptr);
    }

    const auto s = PackFile::read_sound(made.path, r.pack->sounds[1]);
    INFO(s.reason << " " << s.detail);
    REQUIRE(s);
    CHECK(s.name == "PIPE ORGAN");
    REQUIRE(s.state->tracks.size() == 1);
    CHECK(s.state->tracks[0].a.keymap.size() == 3);
    CHECK(s.state->tracks[0].a.keymap[1].sample->channel_count() == 2);

    const auto checked = PackFile::check(made.path);
    CHECK(checked);

    SECTION("a sound's name defaults to its file's, upper case")
    {
        const auto j = PackFile::from_json(
            R"({ "format": 1, "name": "X", "version": 2, "sounds": [ { "file": "sub/upright-piano.punk3sound", "group": "Piano" } ] })");
        REQUIRE(j);
        CHECK(j.pack->version == "2");
        CHECK(j.pack->sounds[0].name == "UPRIGHT-PIANO");
        CHECK(j.pack->sounds[0].group == "piano");
    }
}

TEST_CASE("packs: text entries (the README) are written beside the sounds, and the reader leaves them alone",
          "[platform][pack]")
{
    // Issue #247: the pack builder adds a README.txt crediting the sources.
    TempDir t;
    const fs::path sound = t / "piano.punk3sound";
    write_ogg_sound(sound, keymap_sound());
    PackInfo info;
    info.name = "INSTRUMENTS";
    info.version = "1.0.0";
    info.sounds.push_back({"GRAND PIANO", "piano", "grand-piano.punk3sound"});
    const std::string readme = "pun.ktu.red.3 INSTRUMENTS pack\r\nRecordings: Versilian Studios (CC0-1.0)\r\n";
    const fs::path pack = t / "pun-instruments-1.0.0.punk3pack";
    REQUIRE(PackFile::write(pack, info, {sound}, {{"README.txt", readme}}));
    {
        juce::ZipFile zip(to_juce(pack));
        CHECK(entry_text(zip, "README.txt") == readme);
        CHECK(zip.getEntry("grand-piano.punk3sound") != nullptr);
    }
    const auto r = PackFile::check(pack);
    INFO(r.reason << " " << r.detail);
    REQUIRE(r);
    CHECK(*r.pack == info);

    // An entry can't take pack.json's name, or none.
    const fs::path bad = t / "bad.punk3pack";
    CHECK_FALSE(PackFile::write(bad, info, {sound}, {{"pack.json", "{}"}}));
    CHECK_FALSE(PackFile::write(bad, info, {sound}, {{"", "x"}}));
    CHECK_FALSE(fs::exists(bad));
}

TEST_CASE("packs: a pack installs into the packs folder, checked, and is listed", "[platform][pack]")
{
    TempDir t;
    const auto made = make_pack(t.dir, "download (1).punk3pack", "INSTRUMENTS", "1.0.0");
    const fs::path folder = t / "Documents" / "pun.ktu.red.3" / "packs"; // made by the install

    CHECK(pun::platform::installed_packs(folder).empty());
    std::vector<std::pair<std::size_t, std::size_t>> steps;
    const auto r = pun::platform::install_pack(made.path, folder, [&](std::size_t done, std::size_t total) {
        steps.emplace_back(done, total);
    });
    INFO(r.reason << " " << r.detail);
    REQUIRE(r);
    CHECK(steps == std::vector<std::pair<std::size_t, std::size_t>>{{1, 3}, {2, 3}, {3, 3}});
    REQUIRE(r.installed);
    CHECK(r.installed->path == folder / "instruments-1.0.0.punk3pack");
    CHECK(r.installed->info == made.info);
    CHECK(r.replaced.empty());
    CHECK(file_bytes(r.installed->path) == file_bytes(made.path));
    CHECK(fs::exists(made.path)); // the download is left where it was

    const auto list = pun::platform::installed_packs(folder);
    REQUIRE(list.size() == 1);
    CHECK(list[0].path == r.installed->path);
    CHECK(list[0].info.sounds.size() == 3);
    const auto s = PackFile::read_sound(list[0].path, list[0].info.sounds[2]);
    REQUIRE(s);
    CHECK(s.name == "STRINGS");

    SECTION("installing the installed file only checks it")
    {
        const auto again = pun::platform::install_pack(list[0].path, folder);
        CHECK(again);
        CHECK(again.replaced.empty());
        CHECK(pun::platform::installed_packs(folder).size() == 1);
    }
    SECTION("another pack is listed beside it, by name")
    {
        const auto other = make_pack(t.dir, "drums.punk3pack", "DRUMS", "3");
        REQUIRE(pun::platform::install_pack(other.path, folder));
        const auto both = pun::platform::installed_packs(folder);
        REQUIRE(both.size() == 2);
        CHECK(both[0].info.name == "DRUMS");
        CHECK(both[1].info.name == "INSTRUMENTS");
    }
    SECTION("a file in the folder that isn't a pack is left out of the list")
    {
        std::ofstream(folder / "notes.punk3pack") << "not a pack";
        CHECK(pun::platform::installed_packs(folder).size() == 1);
    }
}

TEST_CASE("packs: a newer version replaces the older; the same version installs again", "[platform][pack]")
{
    TempDir t;
    const fs::path folder = t / "packs";
    const auto v1 = make_pack(t.dir, "pun-instruments-1.0.punk3pack", "INSTRUMENTS", "1.0");
    const auto v1_1 = make_pack(t.dir, "pun-instruments-1.1.punk3pack", "instruments", "1.1");
    REQUIRE(pun::platform::install_pack(v1.path, folder));

    const auto r = pun::platform::install_pack(v1_1.path, folder);
    INFO(r.reason << " " << r.detail);
    REQUIRE(r);
    REQUIRE(r.replaced.size() == 1);
    CHECK(r.replaced[0] == folder / "instruments-1.0.punk3pack");
    CHECK_FALSE(fs::exists(folder / "instruments-1.0.punk3pack"));
    const auto list = pun::platform::installed_packs(folder);
    REQUIRE(list.size() == 1);
    CHECK(list[0].info.version == "1.1");

    // The same version again: installed over itself (a repair).
    const auto same = pun::platform::install_pack(v1_1.path, folder);
    CHECK(same);
    CHECK(same.replaced.empty());
    CHECK(pun::platform::installed_packs(folder).size() == 1);
}

TEST_CASE("packs: an older version is refused while a newer one is installed", "[platform][pack]")
{
    TempDir t;
    const fs::path folder = t / "packs";
    const auto v2 = make_pack(t.dir, "v2.punk3pack", "INSTRUMENTS", "2.0.0");
    const auto v1 = make_pack(t.dir, "v1.punk3pack", "INSTRUMENTS", "1.9.9");
    REQUIRE(pun::platform::install_pack(v2.path, folder));

    const auto r = pun::platform::install_pack(v1.path, folder);
    CHECK_FALSE(r);
    CHECK(r.reason == pack_reason::newer_installed);
    CHECK(r.detail == "2.0.0");
    CHECK_FALSE(fs::exists(folder / "instruments-1.9.9.punk3pack"));
    const auto list = pun::platform::installed_packs(folder);
    REQUIRE(list.size() == 1);
    CHECK(list[0].info.version == "2.0.0");
}

TEST_CASE("packs: a bad pack says why, and isn't installed", "[platform][pack]")
{
    TempDir t;
    const fs::path folder = t / "packs";
    const auto good = make_pack(t.dir, "good.punk3pack", "INSTRUMENTS", "1.0.0");
    const std::string sound = file_bytes(t.dir / "good.punk3pack-GRAND-PIANO.punk3sound");
    const std::string ok_json = PackFile::to_json(good.info);
    const fs::path path = t / "bad.punk3pack";

    // What reading and installing the pack at `path` say.
    const auto expect = [&](std::string_view reason, bool by_read) {
        const auto r = by_read ? PackFile::read(path) : PackFile::check(path);
        INFO(r.reason << " " << r.detail);
        CHECK_FALSE(r);
        CHECK(r.reason == reason);
        const auto i = pun::platform::install_pack(path, folder);
        CHECK_FALSE(i);
        CHECK(i.reason == reason);
        CHECK(pun::platform::installed_packs(folder).empty());
        CHECK_FALSE(fs::exists(folder / "instruments-1.0.0.punk3pack"));
        return r;
    };
    const auto with_sounds = [&](std::string json) {
        return std::vector<std::pair<std::string, std::string>>{{"pack.json", std::move(json)},
                                                                {"GRAND-PIANO.punk3sound", sound},
                                                                {"PIPE-ORGAN.punk3sound", sound},
                                                                {"STRINGS.punk3sound", sound}};
    };

    SECTION("PACK NOT FOUND")
    {
        expect(pack_reason::not_found, true);
    }
    SECTION("NOT A PACK: not a zip")
    {
        std::ofstream(path) << "hello";
        expect(pack_reason::not_a_pack, true);
    }
    SECTION("NOT A PACK: a zip without pack.json (a saved sound, say)")
    {
        zip_of(path, {{"sound.json", "{}"}});
        expect(pack_reason::not_a_pack, true);
    }
    SECTION("BROKEN PACK.JSON: not JSON")
    {
        zip_of(path, with_sounds("{ not json"));
        expect(pack_reason::broken_pack_json, true);
    }
    SECTION("BROKEN PACK.JSON: no name, no version, a bad version, no sounds, a sound without a group")
    {
        for (const char* json :
             {R"({ "format": 1, "version": "1", "sounds": [ { "file": "STRINGS.punk3sound", "group": "strings" } ] })",
              R"({ "format": 1, "name": "I", "sounds": [ { "file": "STRINGS.punk3sound", "group": "strings" } ] })",
              R"({ "format": 1, "name": "I", "version": "1.x", "sounds": [ { "file": "STRINGS.punk3sound", "group": "strings" } ] })",
              R"({ "format": 1, "name": "I", "version": "1", "sounds": [] })",
              R"({ "format": 1, "name": "I", "version": "1", "sounds": [ { "file": "STRINGS.punk3sound" } ] })",
              R"({ "name": "I", "version": "1", "sounds": [ { "file": "STRINGS.punk3sound", "group": "strings" } ] })"}) {
            INFO(json);
            zip_of(path, with_sounds(json));
            expect(pack_reason::broken_pack_json, true);
        }
    }
    SECTION("MADE BY A NEWER VERSION: pack.json's format")
    {
        std::string json = ok_json;
        replace_all(json, "\"format\": 1", "\"format\": 2");
        REQUIRE(json != ok_json);
        zip_of(path, with_sounds(json));
        expect(pack_reason::newer_version, true);
    }
    SECTION("MADE BY A NEWER VERSION: a sound's format")
    {
        auto entries = with_sounds(ok_json);
        {
            juce::ZipFile in(to_juce(t.dir / "good.punk3pack-GRAND-PIANO.punk3sound"));
            std::vector<std::pair<std::string, std::string>> inner;
            for (int i = 0; i < in.getNumEntries(); ++i) {
                juce::MemoryBlock block;
                std::unique_ptr<juce::InputStream> s(in.createStreamForEntry(i));
                s->readIntoMemoryBlock(block);
                std::string bytes(static_cast<const char*>(block.getData()), block.getSize());
                if (in.getEntry(i)->filename == "sound.json") {
                    replace_all(bytes, "\"format\": 1", "\"format\": 99");
                }
                inner.emplace_back(in.getEntry(i)->filename.toStdString(), bytes);
            }
            zip_of(t / "newer.punk3sound", inner);
        }
        entries[2].second = file_bytes(t / "newer.punk3sound");
        zip_of(path, entries);
        CHECK(PackFile::read(path)); // pack.json is fine
        const auto r = expect(pack_reason::newer_version, false);
        CHECK(r.detail == "PIPE ORGAN: " + std::string(set_reason::newer_version));
    }
    SECTION("A SOUND IS MISSING")
    {
        auto entries = with_sounds(ok_json);
        entries.pop_back(); // no STRINGS
        zip_of(path, entries);
        const auto r = expect(pack_reason::missing_sound, true);
        CHECK(r.detail == "STRINGS");
        const auto s = PackFile::read_sound(path, good.info.sounds[2]);
        CHECK(s.reason == pack_reason::missing_sound);
    }
    SECTION("A SOUND IS DAMAGED: not a zip")
    {
        auto entries = with_sounds(ok_json);
        entries[3].second = "garbage";
        zip_of(path, entries);
        CHECK(PackFile::read(path)); // listed, not decoded
        const auto r = expect(pack_reason::bad_sound, false);
        CHECK(r.detail == "STRINGS: " + std::string(set_reason::not_a_zip));
        const auto s = PackFile::read_sound(path, good.info.sounds[2]);
        CHECK(s.reason == pack_reason::bad_sound);
        CHECK(s.detail == set_reason::not_a_zip);
    }
    SECTION("A SOUND IS DAMAGED: a sample cut short")
    {
        auto entries = with_sounds(ok_json);
        juce::ZipFile in(to_juce(t.dir / "good.punk3pack-GRAND-PIANO.punk3sound"));
        std::vector<std::pair<std::string, std::string>> inner;
        for (int i = 0; i < in.getNumEntries(); ++i) {
            juce::MemoryBlock block;
            std::unique_ptr<juce::InputStream> s(in.createStreamForEntry(i));
            s->readIntoMemoryBlock(block);
            std::string bytes(static_cast<const char*>(block.getData()), block.getSize());
            if (in.getEntry(i)->filename == "samples/0001.ogg") {
                bytes.resize(bytes.size() / 3);
            }
            inner.emplace_back(in.getEntry(i)->filename.toStdString(), bytes);
        }
        zip_of(t / "cut.punk3sound", inner);
        entries[1].second = file_bytes(t / "cut.punk3sound");
        zip_of(path, entries);
        const auto r = expect(pack_reason::bad_sound, false);
        CHECK(r.detail == "GRAND PIANO: " + std::string(set_reason::bad_sample));
    }
}

TEST_CASE("packs: a sound deflated in the pack (zipped by hand) still reads", "[platform][pack]")
{
    TempDir t;
    const auto good = make_pack(t.dir, "good.punk3pack", "INSTRUMENTS", "1.0.0");
    const std::string sound = file_bytes(t.dir / "good.punk3pack-GRAND-PIANO.punk3sound");
    const fs::path path = t / "deflated.punk3pack";
    zip_of(path,
           {{"pack.json", PackFile::to_json(good.info)},
            {"GRAND-PIANO.punk3sound", sound},
            {"PIPE-ORGAN.punk3sound", sound},
            {"STRINGS.punk3sound", sound}},
           9);
    {
        juce::ZipFile zip(to_juce(path));
        std::unique_ptr<juce::InputStream> s(zip.createStreamForEntry(*zip.getEntry("STRINGS.punk3sound")));
        REQUIRE(dynamic_cast<juce::BufferedInputStream*>(s.get()) != nullptr);
    }
    const auto r = PackFile::check(path);
    INFO(r.reason << " " << r.detail);
    CHECK(r);
    const auto s = PackFile::read_sound(path, good.info.sounds[0]);
    REQUIRE(s);
    CHECK(s.state->tracks[0].a.keymap.size() == 3);
}

TEST_CASE("packs: versions compare part by part; the installed file's name", "[platform][pack]")
{
    CHECK(PackFile::valid_version("1"));
    CHECK(PackFile::valid_version("1.0.12"));
    CHECK_FALSE(PackFile::valid_version(""));
    CHECK_FALSE(PackFile::valid_version("1."));
    CHECK_FALSE(PackFile::valid_version(".1"));
    CHECK_FALSE(PackFile::valid_version("v1"));
    CHECK_FALSE(PackFile::valid_version("1.-2"));
    CHECK_FALSE(PackFile::valid_version("1234567890"));
    CHECK(PackFile::compare_versions("1.10", "1.9") > 0);
    CHECK(PackFile::compare_versions("1.0", "1") == 0);
    CHECK(PackFile::compare_versions("1.0.1", "1") > 0);
    CHECK(PackFile::compare_versions("2", "10") < 0);

    PackInfo info;
    info.name = "My Pack: Strings/2";
    info.version = "1.2";
    CHECK(PackFile::installed_file_name(info) == "my-pack--strings-2-1.2.punk3pack");
    CHECK(pun::platform::default_packs_folder().filename() == "packs");
    CHECK(pun::platform::default_packs_folder().parent_path().filename() == "pun.ktu.red.3");
}

TEST_CASE("packs: licensed_to, the buyer's name, is read trimmed and capped, and written back", "[platform][pack]")
{
    // Issue #253 (ADR 0297): optional; no check of any kind.
    const auto json = [](const std::string& licensed_to) {
        return R"({ "format": 1, "name": "LO-FI", "version": "1.0.0", )" + licensed_to +
               R"( "sounds": [ { "file": "felt-piano.punk3sound", "group": "keys" } ] })";
    };
    {
        const auto r = PackFile::from_json(json(""));
        REQUIRE(r);
        CHECK(r.pack->licensed_to.empty());
        // An unstamped pack writes no licensed_to.
        CHECK(PackFile::to_json(*r.pack).find("licensed_to") == std::string::npos);
    }
    {
        const auto r = PackFile::from_json(json(R"("licensed_to": "  Ana Pérez \n",)"));
        REQUIRE(r);
        CHECK(r.pack->licensed_to == "Ana P\xc3\xa9rez");
        // Written back, and read again the same.
        const auto again = PackFile::from_json(PackFile::to_json(*r.pack));
        REQUIRE(again);
        CHECK(again.pack->licensed_to == "Ana P\xc3\xa9rez");
        CHECK(*again.pack == *r.pack);
    }
    // Not text: no name (the pack still reads).
    {
        const auto r = PackFile::from_json(json(R"("licensed_to": 42,)"));
        REQUIRE(r);
        CHECK(r.pack->licensed_to.empty());
    }
    // Control characters as spaces; at most 64 characters, never cut inside one.
    CHECK(PackFile::clean_licensed_to("Ana\tP\xc3\xa9rez\r\nStudio") == "Ana P\xc3\xa9rez  Studio");
    CHECK(PackFile::clean_licensed_to("   ").empty());
    std::string long_name;
    for (int i = 0; i < 70; ++i) {
        long_name += "\xc3\xa9"; // é: 2 bytes each
    }
    const auto capped = PackFile::clean_licensed_to(long_name);
    CHECK(capped.size() == 128);
    CHECK(juce::String::fromUTF8(capped.data(), static_cast<int>(capped.size())).length() == 64);
    CHECK(PackFile::clean_licensed_to(std::string(63, 'a') + " b") == std::string(63, 'a')); // trimmed after the cut
    CHECK(pun::platform::pack_licensed_to_max == 64);

    // A stamped pack on disk: written, read, installed and listed with the name.
    TempDir t;
    auto made = make_pack(t.dir, "lofi.punk3pack", "LO-FI", "1.0.0");
    made.info.licensed_to = "Ana P\xc3\xa9rez";
    std::vector<fs::path> sources;
    for (const auto& s : made.info.sounds) {
        const fs::path source = t.dir / ("stamped-" + s.file);
        write_ogg_sound(source, keymap_sound());
        sources.push_back(source);
    }
    REQUIRE(PackFile::write(made.path, made.info, sources));
    const auto r = PackFile::read(made.path);
    REQUIRE(r);
    CHECK(r.pack->licensed_to == "Ana P\xc3\xa9rez");
    const auto installed = pun::platform::install_pack(made.path, t.dir / "packs");
    REQUIRE(installed);
    CHECK(installed.installed->info.licensed_to == "Ana P\xc3\xa9rez");
    const auto listed = pun::platform::installed_packs(t.dir / "packs");
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].info.licensed_to == "Ana P\xc3\xa9rez");
}
