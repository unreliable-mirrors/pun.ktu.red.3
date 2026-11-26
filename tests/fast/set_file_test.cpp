// SETS (issues #135, #136, ADR 0166): the .punset file. A zip with set.json
// and samples/, written atomically; reading refuses what it can't open with
// a reason, ignores unknown fields and clamps. Each track's sounds and their
// audio (32-bit float WAVs, each sample once) round-trip exactly. Platform
// test.

#include "support/temp_path.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/platform/set_file.hpp>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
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
        write_zip(p, "set.json", "{ \"format\": 2, \"transport\": { \"tempo_bpm\": 100 } }");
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
    t.amp.attack_seconds = 0.0021;
    t.amp.decay_seconds = 1.0e-7;
    t.amp.sustain_level = 0.123456789f;
    t.amp.release_seconds = 29.5;
    t.filter.type = pun::engine::FilterType::band_pass;
    t.filter.cutoff_hz = 1234.5678;
    t.filter.resonance = 0.987654321f;
    t.filter.env_octaves = -2.25;
    t.resampler = pun::engine::ResamplerKind::linear;
    t.may_play_uncached = false;
    t.direction = pun::engine::PlayDirection::ping_pong;
    t.tape.on = true;
    t.tape.length_seconds = 3.25;
    t.tape.rewind_seconds = 0.75;
    t.tape.mode = pun::engine::TapeMode::resume;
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
        CHECK(x.resampler == y.resampler);
        CHECK(x.direction == y.direction);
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

    REQUIRE(SetFile::write(path, original.capture_set()).ok);
    const auto read = SetFile::read(path);
    REQUIRE(read.state.has_value());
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
        t.a.shape.bars = std::pow(10.0, -4.0 + 9.0 * next());
        t.a.shape.seconds = next();
        t.balance = static_cast<float>(next());
    }
    pun::engine::clamp_set_state(s);
    const auto r = SetFile::from_json(SetFile::to_json(s));
    REQUIRE(r.state.has_value());
    CHECK(*r.state == s);
}
