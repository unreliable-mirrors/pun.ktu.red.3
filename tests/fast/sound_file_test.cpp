// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Loading sound files (issue #21, ADR 0025, 0031, 0040, 0041): WAV, AIFF and
// FLAC through JUCE (platform/sound_file.hpp), converted to the engine's
// rate, ZERO-X snap, analysed like a take; broken, truncated and
// unsupported files refused with the track unchanged. The test files are
// written here with JUCE's writers, into temporary folders.

#include "support/live_note.hpp"
#include "support/realtime_stress.hpp"
#include "support/temp_path.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/engine/trim_snap.hpp>
#include <pun/platform/recent_sounds.hpp>
#include <pun/platform/sound_file.hpp>

#include <juce_audio_formats/juce_audio_formats.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::platform::LoadedSound;
using pun::platform::load_sound_file;
using pun::platform::SoundOrigin;

namespace {

constexpr double engine_rate = 48000.0;
constexpr std::uint32_t block = 512;

struct TempFolder {
    fs::path path;
    TempFolder()
    {
        path = pun::test::unique_temp_path("pun-sound-file-test");
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempFolder()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

enum class Format { wav, aiff, flac };

std::unique_ptr<juce::AudioFormat> make_format(Format f)
{
    switch (f) {
    case Format::wav: return std::make_unique<juce::WavAudioFormat>();
    case Format::aiff: return std::make_unique<juce::AiffAudioFormat>();
    case Format::flac: return std::make_unique<juce::FlacAudioFormat>();
    }
    return nullptr;
}

const char* extension(Format f) { return f == Format::wav ? ".wav" : f == Format::aiff ? ".aiff" : ".flac"; }
const char* format_name(Format f) { return f == Format::wav ? "WAV" : f == Format::aiff ? "AIFF" : "FLAC"; }

// A 220 Hz tone (A2, note 57) with two harmonics, at `rate`.
std::vector<float> tone(double rate, std::int64_t frames, double gain)
{
    std::vector<float> a(static_cast<std::size_t>(frames));
    for (std::size_t i = 0; i < a.size(); ++i) {
        const double p = 2.0 * 3.14159265358979 * 220.0 * static_cast<double>(i) / rate;
        a[i] = static_cast<float>(gain * (std::sin(p) + 0.3 * std::sin(2.0 * p) + 0.1 * std::sin(3.0 * p)));
    }
    return a;
}

// Writes `channels` of the tone with JUCE's writer; true if written.
bool write_file(const fs::path& path, Format f, double rate, int channels, int bits, std::int64_t frames,
                bool floating = false)
{
    const juce::File file(path.wstring().c_str());
    (void)file.deleteFile();
    std::unique_ptr<juce::OutputStream> out = std::make_unique<juce::FileOutputStream>(file);
    auto options = juce::AudioFormatWriterOptions{}
                       .withSampleRate(rate)
                       .withNumChannels(channels)
                       .withBitsPerSample(bits)
                       .withSampleFormat(floating ? juce::AudioFormatWriterOptions::SampleFormat::floatingPoint
                                                  : juce::AudioFormatWriterOptions::SampleFormat::automatic);
    auto writer = make_format(f)->createWriterFor(out, options);
    if (writer == nullptr) {
        return false;
    }
    std::vector<std::vector<float>> data;
    std::vector<const float*> ptrs;
    for (int c = 0; c < channels; ++c) {
        data.push_back(tone(rate, frames, c == 0 ? 0.4 : 0.25));
    }
    for (auto& d : data) {
        ptrs.push_back(d.data());
    }
    const bool ok = writer->writeFromFloatArrays(ptrs.data(), channels, static_cast<int>(frames));
    writer.reset(); // flushes, finishes the header
    return ok;
}

std::string slurp(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void spit(const fs::path& p, const std::string& bytes)
{
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << bytes;
}

// Rising zero crossings per second of channel c: the fundamental (the
// harmonics here never add crossings), away from the edges (the onset rings
// a little after conversion).
double frequency(const pun::engine::Sample& s, std::uint32_t c)
{
    const float* x = s.channel(c);
    std::int64_t first = -1, last = -1, count = 0;
    for (std::int64_t i = 2048; i < s.frames() - 2048; ++i) {
        if (x[i - 1] < 0.0f && x[i] >= 0.0f) {
            if (first < 0) {
                first = i;
            }
            last = i;
            ++count;
        }
    }
    return count > 1 ? static_cast<double>(count - 1) * s.sample_rate() / static_cast<double>(last - first) : 0.0;
}

EngineConfig manual_config()
{
    EngineConfig config;
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// Expected frame count after conversion (resample()'s count, within 1).
std::int64_t converted_frames(std::int64_t frames, double from, double to)
{
    return from == to ? frames : static_cast<std::int64_t>(std::ceil(static_cast<double>(frames) * to / from - 1e-9));
}

} // namespace

TEST_CASE("sound files: WAV, AIFF and FLAC, mono and stereo, 44.1 and 48 kHz load with the right length and pitch",
          "[soundfile][platform]")
{
    TempFolder folder;
    struct Case {
        Format format;
        int bits;
        bool floating;
    };
    const Case cases[] = {{Format::wav, 16, false}, {Format::wav, 24, false}, {Format::wav, 32, true},
                          {Format::aiff, 16, false}, {Format::aiff, 24, false}, {Format::flac, 16, false},
                          {Format::flac, 24, false}};
    int loaded_count = 0;
    for (const auto& k : cases) {
        for (const int channels : {1, 2}) {
            for (const double file_rate : {44100.0, 48000.0}) {
                const auto frames = static_cast<std::int64_t>(1.5 * file_rate) + 17;
                const fs::path path = folder.path / ("tone-" + std::to_string(k.bits) + "-" + std::to_string(channels) +
                                                     "ch-" + std::to_string(static_cast<int>(file_rate)) +
                                                     extension(k.format));
                REQUIRE(write_file(path, k.format, file_rate, channels, k.bits, frames, k.floating));
                const LoadedSound loaded = load_sound_file(path, engine_rate, 130.0, 4);
                INFO(path.filename().string() << ": " << loaded.error);
                REQUIRE(loaded.ok);
                CHECK(loaded.error.empty());
                CHECK(loaded.origin == SoundOrigin::file);
                CHECK(loaded.format == format_name(k.format));
                CHECK(loaded.bits == static_cast<std::uint32_t>(k.bits));
                CHECK(loaded.file_rate == file_rate);
                CHECK(loaded.resampled == (file_rate != engine_rate));
                REQUIRE(loaded.original != nullptr);
                CHECK(loaded.original->frames() == frames);
                CHECK(loaded.original->sample_rate() == file_rate);
                REQUIRE(loaded.sound != nullptr);
                CHECK(loaded.sound->sample_rate() == engine_rate);
                CHECK(loaded.sound->channel_count() == static_cast<std::uint32_t>(channels));
                CHECK(std::abs(loaded.sound->frames() - converted_frames(frames, file_rate, engine_rate)) <= 1);
                // Not a take: the whole file, as is, at SPEED 1x with the song tempo;
                // the snap follows the mode: 1/16 (ADR 0149).
                CHECK(loaded.snap == pun::engine::TrimSnap::sixteenth);
                CHECK(loaded.shape.mode == pun::engine::TimeMode::speed);
                CHECK(loaded.shape.speed == 1.0);
                CHECK(loaded.shape.start == 0);
                CHECK(loaded.shape.end == -1);
                CHECK(loaded.shape.seconds == Catch::Approx(static_cast<double>(frames) / file_rate).margin(1e-4));
                CHECK(loaded.shape.tempo_bpm == 130.0);
                CHECK(loaded.shape.bars == Catch::Approx(loaded.shape.seconds * 130.0 / 240.0));
                // Pitch: still 220 Hz at the engine's rate (within 0.1%).
                for (std::uint32_t c = 0; c < loaded.sound->channel_count(); ++c) {
                    CHECK(frequency(*loaded.sound, c) == Catch::Approx(220.0).epsilon(0.001));
                }
                // The samples themselves: the original matches what was written, to the bit depth.
                const auto expected = tone(file_rate, frames, 0.4);
                const double tolerance = k.bits == 16 ? 1.0 / 16384.0 : 1.0 / 2'000'000.0;
                double worst = 0.0;
                for (std::int64_t i = 0; i < frames; ++i) {
                    worst = std::max(worst, std::abs(static_cast<double>(loaded.original->channel(0)[i]) -
                                                     static_cast<double>(expected[static_cast<std::size_t>(i)])));
                }
                CHECK(worst <= tolerance);
                ++loaded_count;
            }
        }
    }
    CHECK(loaded_count == 28);
}

TEST_CASE("sound files: a loaded file plays as is and is analysed like a take", "[soundfile][platform]")
{
    TempFolder folder;
    const fs::path path = folder.path / "a2.flac";
    REQUIRE(write_file(path, Format::flac, 44100.0, 2, 24, 66150));
    const LoadedSound loaded = load_sound_file(path, engine_rate, 120.0, 4);
    INFO(loaded.error);
    REQUIRE(loaded.ok);
    std::printf("sound files: a 1.5 s stereo 24-bit FLAC loaded and converted to 48 kHz in %.1f ms\n",
                loaded.milliseconds);

    Engine player(manual_config());
    player.prepare(engine_rate, block);
    auto snapshot = std::make_unique<pun::engine::ProjectSnapshot>();
    loaded.apply_to(snapshot->zone);
    CHECK(snapshot->zone.source == loaded.sound);
    CHECK(snapshot->zone.root_key == 60); // given until detection lands
    player.publish(std::move(snapshot));
    REQUIRE(player.track_zone(0).has_value());
    CHECK(player.track_zone(0)->amp.release_seconds == 0.2); // a new sound's Release (ADR 0195)
    const auto shape = player.shape_status();
    CHECK(shape.shaping);
    CHECK(shape.playing.as_is);
    CHECK(shape.playing.seconds == Catch::Approx(1.5).margin(1e-4));
    CHECK(shape.playing.bars == Catch::Approx(0.75).margin(1e-4)); // at 120 BPM, the tempo at load
    CHECK(player.playing_sound() == loaded.sound);
    auto key = player.key_status();
    CHECK(key.analyzing);
    REQUIRE(player.analyze_key_next());
    key = player.key_status();
    CHECK(key.detected);
    CHECK(key.origin == pun::engine::RootOrigin::detected);
    CHECK(key.root_note == 57); // A2
    CHECK(std::abs(key.root_cents) <= 5.0);
}

TEST_CASE("sound files: a recorded note loaded from a file lands as its detected root (issue #161)", "[soundfile][platform]")
{
    // A quiet voice with a slow attack and vibrato in room noise, as a
    // 24-bit 44.1 kHz WAV; loaded and converted to 48 kHz, then analysed on
    // the engine's own threads as the app does.
    TempFolder folder;
    const fs::path path = folder.path / "voice.wav";
    pun::test::LiveNote n;
    n.note = 57.0;
    n.seconds = 2.5;
    n.start_seconds = 0.3;
    n.attack_seconds = 0.25;
    n.vibrato_cents = 40.0;
    n.peak = 0.03;
    n.noise_dbfs = -55.0;
    const std::vector<float> voice = pun::test::live_note(44100.0, n);
    {
        const juce::File file(path.wstring().c_str());
        std::unique_ptr<juce::OutputStream> out = std::make_unique<juce::FileOutputStream>(file);
        auto options = juce::AudioFormatWriterOptions{}.withSampleRate(44100.0).withNumChannels(1).withBitsPerSample(24);
        auto writer = juce::WavAudioFormat{}.createWriterFor(out, options);
        REQUIRE(writer != nullptr);
        const float* ptrs[] = {voice.data()};
        REQUIRE(writer->writeFromFloatArrays(ptrs, 1, static_cast<int>(voice.size())));
    }
    const LoadedSound loaded = load_sound_file(path, engine_rate, 120.0, 4);
    INFO(loaded.error);
    REQUIRE(loaded.ok);

    Engine player; // the app's config: background shaping and analysis
    player.prepare(engine_rate, block);
    auto snapshot = std::make_unique<pun::engine::ProjectSnapshot>();
    loaded.apply_to(snapshot->zone);
    player.publish(std::move(snapshot));
    REQUIRE(player.wait_for_shape(std::chrono::seconds(10)));
    REQUIRE(player.wait_for_key(std::chrono::seconds(10)));
    const auto key = player.key_status();
    CHECK_FALSE(key.analyzing);
    CHECK(key.origin == pun::engine::RootOrigin::detected);
    CHECK(key.root_note == 57);
    CHECK(std::abs(key.root_cents) <= 10.0);
}

TEST_CASE("sound files: a loaded file is SPEED 1x: a trim changes the duration, never the pitch", "[soundfile][platform]")
{
    // ADR 0149.
    TempFolder folder;
    const fs::path path = folder.path / "tone.wav";
    REQUIRE(write_file(path, Format::wav, engine_rate, 1, 24, 96000));
    const LoadedSound loaded = load_sound_file(path, engine_rate, 100.0, 4);
    INFO(loaded.error);
    REQUIRE(loaded.ok);
    CHECK(loaded.shape.mode == pun::engine::TimeMode::speed);
    CHECK(loaded.shape.speed == 1.0);
    CHECK(loaded.shape.tempo_bpm == 100.0); // the song tempo at load, for the 1/16 snap and the bars
    CHECK(loaded.snap == pun::engine::TrimSnap::sixteenth);
    auto shape = loaded.shape;
    CHECK(pun::engine::read_shape(*loaded.sound, shape).as_is);
    // Trimmed to its middle half: half as long, same speed, same pitch.
    shape.start = 24000;
    shape.end = 72000;
    const auto r = pun::engine::read_shape(*loaded.sound, shape);
    CHECK(r.speed == 1.0);
    CHECK(r.semitones == 0.0);
    CHECK(r.seconds == Catch::Approx(1.0).margin(1e-9));
    CHECK(r.bars == Catch::Approx(100.0 / 240.0).margin(1e-9));
    CHECK_FALSE(r.as_is);
}

TEST_CASE("sound files: broken, truncated and unsupported files report an error and leave the track unchanged",
          "[soundfile][platform]")
{
    TempFolder folder;
    const fs::path wav = folder.path / "good.wav";
    const fs::path aiff = folder.path / "good.aiff";
    const fs::path flac = folder.path / "good.flac";
    REQUIRE(write_file(wav, Format::wav, 48000.0, 2, 24, 48000));
    REQUIRE(write_file(aiff, Format::aiff, 48000.0, 2, 24, 48000));
    REQUIRE(write_file(flac, Format::flac, 48000.0, 2, 24, 48000));
    const std::string wav_bytes = slurp(wav);
    const std::string aiff_bytes = slurp(aiff);
    const std::string flac_bytes = slurp(flac);

    // The track has a sound; a failed load must not touch it.
    Engine engine(manual_config());
    engine.prepare(engine_rate, block);
    const LoadedSound good = load_sound_file(wav, engine_rate);
    REQUIRE(good.ok);
    pun::engine::ProjectSnapshot zone_owner;
    good.apply_to(zone_owner.zone);
    const auto before = zone_owner.zone.source;
    const auto shape_before = zone_owner.zone.shape;

    struct Bad {
        std::string file;
        std::string bytes;
        std::string error_starts;
    };
    const auto data_at = wav_bytes.find("data");
    REQUIRE(data_at != std::string::npos);
    std::vector<Bad> bad = {
        {"garbage.wav", std::string("\x00\xff\xfe garbage, not a RIFF header at all", 38), "BROKEN FILE"},
        {"empty.wav", "", "BROKEN FILE"},
        {"header-only.wav", wav_bytes.substr(0, data_at + 8), "TRUNCATED FILE"},
        {"cut-60.wav", wav_bytes.substr(0, wav_bytes.size() * 6 / 10), "TRUNCATED FILE"},
        {"cut-tail.wav", wav_bytes.substr(0, wav_bytes.size() - 5), "TRUNCATED FILE"},
        {"cut-60.aiff", aiff_bytes.substr(0, aiff_bytes.size() * 6 / 10), "TRUNCATED FILE"},
        {"cut-tail.aiff", aiff_bytes.substr(0, aiff_bytes.size() - 5), "TRUNCATED FILE"},
        {"cut-50.flac", flac_bytes.substr(0, flac_bytes.size() / 2), "TRUNCATED FILE"},
        {"cut-tail.flac", flac_bytes.substr(0, flac_bytes.size() - 10), "TRUNCATED FILE"},
        {"garbage.flac", std::string("fLaC") + std::string(200, '\x7f'), "BROKEN FILE"},
        {"garbage.aiff", std::string(300, 'x'), "BROKEN FILE"},
        {"song.mp3", wav_bytes, "UNSUPPORTED FILE"},
        {"notes.txt", "hello", "UNSUPPORTED FILE"},
    };
    // A corrupt FLAC body (the header intact): bytes flipped in the middle.
    {
        std::string flipped = flac_bytes;
        for (std::size_t i = flipped.size() / 3; i < flipped.size() / 3 + 400; ++i) {
            flipped[i] = static_cast<char>(flipped[i] ^ 0x5a);
        }
        bad.push_back({"flipped.flac", flipped, ""}); // loads or refuses, but never crashes
    }
    for (const auto& b : bad) {
        const fs::path path = folder.path / b.file;
        spit(path, b.bytes);
        const LoadedSound loaded = load_sound_file(path, engine_rate);
        INFO(b.file << ": " << loaded.error);
        if (b.error_starts.empty()) {
            continue;
        }
        CHECK_FALSE(loaded.ok);
        CHECK(loaded.error.rfind(b.error_starts, 0) == 0);
        CHECK(loaded.error.find(b.file) != std::string::npos);
        CHECK(loaded.sound == nullptr);
        loaded.apply_to(zone_owner.zone);
        CHECK(zone_owner.zone.source == before);
        CHECK(zone_owner.zone.shape == shape_before);
    }

    // Missing, and too many channels.
    {
        const LoadedSound missing = load_sound_file(folder.path / "gone.wav", engine_rate);
        CHECK_FALSE(missing.ok);
        CHECK(missing.error == "FILE MISSING: gone.wav");
    }
    {
        const fs::path six = folder.path / "surround.wav";
        REQUIRE(write_file(six, Format::wav, 48000.0, 6, 16, 4800));
        const LoadedSound loaded = load_sound_file(six, engine_rate);
        CHECK_FALSE(loaded.ok);
        CHECK(loaded.error == "UNSUPPORTED: surround.wav HAS 6 CHANNELS (MONO OR STEREO ONLY)");
    }
    // A FLAC named .wav is still read (the content decides once the extension is one of ours).
    {
        const fs::path misnamed = folder.path / "really-flac.wav";
        spit(misnamed, flac_bytes);
        const LoadedSound loaded = load_sound_file(misnamed, engine_rate);
        INFO(loaded.error);
        CHECK(loaded.ok);
        CHECK(loaded.format == "FLAC");
    }
    CHECK(pun::platform::is_sound_file("a.WAV"));
    CHECK(pun::platform::is_sound_file("a.aif"));
    CHECK(pun::platform::is_sound_file("a.Flac"));
    CHECK_FALSE(pun::platform::is_sound_file("a.mp3"));
    CHECK_FALSE(pun::platform::is_sound_file("wav"));
}

TEST_CASE("sound files: a device rate change converts again from the original", "[soundfile][platform]")
{
    TempFolder folder;
    const fs::path path = folder.path / "tone-44k.wav";
    REQUIRE(write_file(path, Format::wav, 44100.0, 1, 24, 44100));
    const LoadedSound at48 = load_sound_file(path, 48000.0);
    REQUIRE(at48.ok);
    REQUIRE(at48.resampled);
    CHECK(at48.sound->frames() == 48000);

    // The user trimmed it at 48 kHz: S..E = 4800..24000.
    pun::engine::SoundShape trimmed = at48.shape;
    trimmed.start = 4800;
    trimmed.end = 24000;

    // To 96 kHz: converted from the 44.1 kHz original, not from the 48 kHz copy.
    const LoadedSound at96 = pun::platform::reconvert_sound(at48, trimmed, 96000.0);
    INFO(at96.error);
    REQUIRE(at96.ok);
    CHECK(at96.original == at48.original);
    CHECK(at96.sound->sample_rate() == 96000.0);
    CHECK(at96.sound->frames() == 96000);
    CHECK(at96.shape.start == 9600);
    CHECK(at96.shape.end == 48000);
    CHECK(at96.shape.mode == trimmed.mode);
    CHECK(frequency(*at96.sound, 0) == Catch::Approx(220.0).epsilon(0.001));

    // Back to the file's own rate: the original itself, bit-exact.
    const LoadedSound back = pun::platform::reconvert_sound(at96, at96.shape, 44100.0);
    REQUIRE(back.ok);
    CHECK_FALSE(back.resampled);
    CHECK(back.sound == at48.original);
    CHECK(back.shape.start == 4410);
    CHECK(back.shape.end == 22050);

    // Nothing to convert from.
    const LoadedSound none = pun::platform::reconvert_sound(LoadedSound{}, trimmed, 48000.0);
    CHECK_FALSE(none.ok);
    CHECK_FALSE(none.error.empty());
}

TEST_CASE("sound files: decoding runs on the loader's thread, never on the audio thread",
          "[soundfile][platform][realtime][rt-guard]")
{
    TempFolder folder;
    const fs::path path = folder.path / "tone.aiff";
    REQUIRE(write_file(path, Format::aiff, 44100.0, 2, 24, 44100 * 3));

    pun::test::ViolationLog log;
    EngineConfig config;
    config.sound_shaper.background = true;
    config.key_analyzer.background = true;
    config.violation_handler = &pun::test::ViolationLog::record;
    config.violation_context = &log;
    Engine engine(config);
    engine.prepare(engine_rate, block);

    pun::platform::RecentSoundsSettings rs;
    rs.folder = folder.path; // no takes there: an empty list
    pun::platform::RecentSounds loader(rs);

    std::atomic<bool> done{false};
    std::thread::id loaded_on;
    LoadedSound result;
    loader.load_file(path, engine.sample_rate(), engine.tempo_bpm(), engine.beats_per_bar(),
                     [&](const LoadedSound& loaded) {
                         loaded_on = std::this_thread::get_id();
                         result = loaded;
                         done = true;
                     });
    // The audio thread keeps rendering while the file decodes. Issue #173:
    // the waits are for a state, with a deadline far beyond a debug build
    // under a parallel load (they end as soon as it is reached).
    constexpr auto patience = std::chrono::seconds(60);
    std::vector<float> l(block), r(block);
    float* outputs[] = {l.data(), r.data()};
    auto deadline = std::chrono::steady_clock::now() + patience;
    while (!done && std::chrono::steady_clock::now() < deadline) {
        engine.render(outputs, 2, block);
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    REQUIRE(loader.wait_until_idle(std::chrono::milliseconds(5000)));
    REQUIRE(done);
    CHECK(loaded_on != std::this_thread::get_id());
    INFO(result.error);
    REQUIRE(result.ok);
    CHECK(result.resampled);

    // Published and played: shaped and analysed off the audio thread too.
    auto snapshot = std::make_unique<pun::engine::ProjectSnapshot>();
    result.apply_to(snapshot->zone);
    engine.publish(std::move(snapshot));
    // The analysis is asked for once the shape is rendered and published, so
    // an idle analyser alone (wait_for_key) can come before it: wait until
    // the detection has landed, rendering all the while.
    for (int i = 0; i < 200; ++i) {
        engine.render(outputs, 2, block);
    }
    deadline = std::chrono::steady_clock::now() + patience;
    while (!engine.key_status().detected && std::chrono::steady_clock::now() < deadline) {
        engine.render(outputs, 2, block);
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    REQUIRE(engine.wait_for_key(std::chrono::milliseconds(5000)));
    REQUIRE(engine.key_status().detected);
    CHECK(engine.key_status().root_note == 57);
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        CHECK(log.total() == 0);
    }
}
