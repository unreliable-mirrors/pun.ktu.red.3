// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Kept takes written to disk (issue #15, ADR 0021, 0039): the take library
// (platform/take_library.hpp) as the engine's take sink, in a temporary
// folder (never the real app data).

#include "support/realtime_stress.hpp"
#include "support/temp_path.hpp"
#include "support/wav_file.hpp"

#include <pun/engine/engine.hpp>
#include <pun/platform/take_library.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::TakeInfo;
using pun::engine::TakeResult;
using pun::engine::TrackSource;
using pun::platform::TakeLibrary;
using pun::platform::TakeLibrarySettings;
using pun::platform::TakeWrite;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 512;

// A fresh, empty folder under the system temp folder, removed afterwards.
struct TempFolder {
    fs::path path;
    TempFolder()
    {
        path = pun::test::unique_temp_path("pun-take-library-test");
        fs::remove_all(path);
    }
    ~TempFolder()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    [[nodiscard]] std::vector<fs::path> files() const
    {
        std::vector<fs::path> out;
        std::error_code ec;
        if (fs::is_directory(path, ec)) {
            for (const auto& e : fs::directory_iterator(path)) {
                out.push_back(e.path());
            }
        }
        return out;
    }
};

EngineConfig manual_config()
{
    EngineConfig config;
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

TakeLibrarySettings manual_library(const fs::path& folder)
{
    TakeLibrarySettings s;
    s.folder = folder;
    s.background = false;
    return s;
}

std::int64_t bar_frame(std::int64_t bar, double bpm) { return std::llround(static_cast<double>(bar * 4) * 60.0 * rate / bpm); }

// A 220 Hz tone (A2, note 57): full on input 0, quieter and phase-shifted on input 1.
float tone(std::uint32_t c, std::int64_t f)
{
    const double phase = c == 0 ? 0.0 : 1.0;
    return (c == 0 ? 0.5f : 0.3f) * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 220.0 * static_cast<double>(f) / rate + phase));
}

// Renders to `end` with the tone on two inputs; presses STOP on track 0 at `stop_at`.
void render_to(Engine& engine, std::int64_t& now, std::int64_t end, std::int64_t stop_at = -1, bool copy = true)
{
    std::vector<float> in[2] = {std::vector<float>(block), std::vector<float>(block)};
    std::vector<float> l(block), r(block);
    while (now < end) {
        auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(block, end - now));
        if (stop_at > now && stop_at < now + n) {
            n = static_cast<std::uint32_t>(stop_at - now);
        }
        if (now == stop_at) {
            REQUIRE(engine.press_stop(0));
        }
        for (std::uint32_t c = 0; c < 2; ++c) {
            for (std::uint32_t i = 0; i < n; ++i) {
                in[c][i] = tone(c, now + i);
            }
        }
        const float* inputs[] = {in[0].data(), in[1].data()};
        float* outputs[] = {l.data(), r.data()};
        engine.render(inputs, 2, outputs, 2, n);
        now += n;
        if (copy) {
            (void)engine.copy_takes();
        }
    }
}

// One kept take, made directly (no engine).
pun::engine::KeptTake fake_take(std::uint64_t id, std::int64_t frames = 4800)
{
    std::vector<float> a(static_cast<std::size_t>(frames));
    for (std::size_t i = 0; i < a.size(); ++i) {
        a[i] = static_cast<float>(i) / static_cast<float>(frames) - 0.5f;
    }
    pun::engine::KeptTake k;
    k.id = id;
    k.sound = pun::engine::Sample::make_mono(rate, a);
    k.take_bars = 4;
    k.bars = 4.0;
    k.tempo_bpm = 120.0;
    k.kept_at = std::chrono::system_clock::time_point(std::chrono::milliseconds(1795443901123)); // 2026-11-23T14:25:01.123Z
    return k;
}

} // namespace

TEST_CASE("take library: a kept take is written as a float WAV with its metadata, and reads back bit-exact",
          "[take][library][platform]")
{
    TempFolder folder;
    TakeLibrary library(manual_library(folder.path / "recent-sounds")); // made on the first write
    Engine engine(manual_config());
    engine.set_take_sink(&library);
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
    REQUIRE(engine.set_take_length(0, 2).fits);
    REQUIRE(engine.push_command(pun::engine::Command::make_set_tempo(130.0)));
    std::int64_t now = 0;
    render_to(engine, now, bar_frame(3, 130.0) + block, bar_frame(2, 130.0) + 777);
    const TakeInfo take = engine.last_take(0);
    REQUIRE(take.result == TakeResult::kept);
    CHECK(library.stats().takes_written == 0); // nothing written before the library runs

    REQUIRE(library.process());
    const auto w = library.last_write();
    REQUIRE(w);
    INFO(w->describe());
    REQUIRE(w->ok);
    CHECK(w->kind == TakeWrite::Kind::take);
    CHECK(w->id == take.id);
    CHECK(fs::exists(w->audio));
    CHECK(fs::exists(w->metadata));
    CHECK(w->audio.parent_path() == folder.path / "recent-sounds");
    CHECK(w->audio.filename().string().rfind("take-", 0) == 0);
    CHECK(w->audio.filename().string().find("-t1.wav") != std::string::npos);
    CHECK(w->metadata.stem() == w->audio.stem());
    CHECK(w->describe().rfind("SAVED take-", 0) == 0);
    CHECK(folder.files().size() == 1); // just the library folder
    CHECK(pun::test::read_wav(w->audio).audio.frames() > 0);

    // The audio: 32-bit float, the take's rate and channels, bit-exact.
    const auto wav = pun::test::read_wav(w->audio);
    CHECK(wav.format_tag == 3);
    CHECK(wav.bits_per_sample == 32);
    CHECK(wav.sample_rate == 48000);
    REQUIRE(wav.channels == 2);
    CHECK(wav.fact_frames == take.sound->frames());
    REQUIRE(static_cast<std::int64_t>(wav.audio.frames()) == take.sound->frames());
    CHECK(fs::file_size(w->audio) == w->bytes);
    std::int64_t mismatches = 0;
    for (std::uint32_t c = 0; c < 2; ++c) {
        for (std::int64_t f = 0; f < take.sound->frames(); ++f) {
            const float a = wav.audio.channels[c][static_cast<std::size_t>(f)];
            const float b = take.sound->channel(c)[f];
            mismatches += std::memcmp(&a, &b, sizeof a) != 0 ? 1 : 0;
        }
    }
    CHECK(mismatches == 0);

    // The metadata: written while the key was still being analysed.
    auto meta = pun::platform::read_take_metadata(w->metadata);
    REQUIRE(meta);
    CHECK(meta->version == 1);
    CHECK(meta->audio == w->audio.filename().string());
    CHECK(meta->track == 0);
    CHECK(meta->take_bars == 2);
    CHECK(meta->bars == take.shape.bars); // exact (shortest round-trip form)
    CHECK(meta->bars == Catch::Approx(2.0).margin(1e-5));
    CHECK(meta->tempo_bpm == 130.0);
    CHECK(meta->beats_per_bar == 4);
    CHECK_FALSE(meta->at_press);
    CHECK(meta->sample_rate == 48000.0);
    CHECK(meta->channels == 2);
    CHECK(meta->frames == take.sound->frames());
    CHECK(meta->seconds == Catch::Approx(static_cast<double>(take.sound->frames()) / rate));
    CHECK(meta->root_state == "analyzing");
    CHECK(meta->kept_at.size() == 24); // 2026-11-23T14:25:01.123Z
    CHECK(meta->kept_at.back() == 'Z');
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
    CHECK(meta->kept_at_unix_ms <= now_ms);
    CHECK(meta->kept_at_unix_ms > now_ms - 60'000);

    // The key lands after the take: the sidecar is rewritten with the root.
    REQUIRE(engine.analyze_key_next());
    REQUIRE(library.process());
    REQUIRE(library.last_write()->ok);
    CHECK(library.last_write()->kind == TakeWrite::Kind::root);
    CHECK(library.last_write()->describe().find("ROOT A2 (detected)") != std::string::npos);
    meta = pun::platform::read_take_metadata(w->metadata);
    REQUIRE(meta);
    CHECK(meta->root_state == "detected");
    CHECK(meta->root_note == 57);
    CHECK(meta->root_name == "A2");
    CHECK(meta->bars == take.shape.bars); // the rest is kept

    // A root by hand rewrites it again.
    REQUIRE(engine.set_root(62));
    REQUIRE(library.process());
    meta = pun::platform::read_take_metadata(w->metadata);
    REQUIRE(meta);
    CHECK(meta->root_state == "by hand");
    CHECK(meta->root_note == 62);
    CHECK(meta->root_name == "D3");
    CHECK(library.stats().takes_written == 1);
    CHECK(library.stats().roots_written == 2);
    CHECK(library.stats().failures == 0);
    CHECK_FALSE(library.process()); // nothing left
    // No temporary files left.
    for (const auto& f : fs::directory_iterator(folder.path / "recent-sounds")) {
        CHECK(f.path().extension() != ".part");
    }
    engine.set_take_sink(nullptr);
}

TEST_CASE("take library: names are unique", "[take][library][platform]")
{
    TempFolder folder;
    TakeLibrary library(manual_library(folder.path));
    library.take_kept(fake_take(1)); // kept in the same millisecond
    library.take_kept(fake_take(2));
    library.take_kept(fake_take(3));
    REQUIRE(library.process());
    CHECK(library.stats().takes_written == 3);
    CHECK(library.files(1).audio.filename() == "take-20261123-142501-123-t1.wav");
    CHECK(library.files(2).audio.filename() == "take-20261123-142501-123-t1-2.wav");
    CHECK(library.files(3).audio.filename() == "take-20261123-142501-123-t1-3.wav");
    CHECK(library.files(3).metadata.filename() == "take-20261123-142501-123-t1-3.json");
    CHECK(folder.files().size() == 6);
    const auto meta = pun::platform::read_take_metadata(library.files(2).metadata);
    REQUIRE(meta);
    CHECK(meta->kept_at == "2026-11-23T14:25:01.123Z");
    CHECK(meta->kept_at_unix_ms == 1795443901123);
    CHECK(meta->audio == "take-20261123-142501-123-t1-2.wav");
    CHECK(meta->root_state == "analyzing");
    // A root that arrives before the take is written goes into its first sidecar.
    pun::engine::TakeRoot root;
    root.note = 45;
    root.cents = -12.5;
    root.origin = pun::engine::RootOrigin::unknown;
    library.take_kept(fake_take(4));
    library.take_root(4, root);
    REQUIRE(library.process());
    CHECK(library.stats().roots_written == 0);
    const auto m4 = pun::platform::read_take_metadata(library.files(4).metadata);
    REQUIRE(m4);
    CHECK(m4->root_state == "unknown");
    CHECK(m4->root_note == 45);
    CHECK(m4->root_cents == -12.5);
}

TEST_CASE("take library: a full disk reports an error, writes nothing and doesn't crash", "[take][library][platform]")
{
    TempFolder folder;
    TakeLibrarySettings s = manual_library(folder.path);
    s.free_space = [](const fs::path&) -> std::optional<std::uintmax_t> { return 3u * 1024u * 1024u; };
    TakeLibrary library(s);
    library.take_kept(fake_take(1, 48000 * 30)); // 30 s mono: 5.5 MB
    REQUIRE(library.process());
    const auto w = library.last_write();
    REQUIRE(w);
    CHECK_FALSE(w->ok);
    CHECK(w->error.rfind("DISK FULL", 0) == 0);
    CHECK(w->describe().rfind("NOT SAVED: DISK FULL: 5.5 MB TAKE, 3.0 MB FREE", 0) == 0);
    CHECK(library.stats().failures == 1);
    CHECK(library.stats().takes_written == 0);
    CHECK(folder.files().empty());
    library.take_root(1, pun::engine::TakeRoot{}); // for a take that was not written: dropped
    CHECK_FALSE(library.process());
    CHECK(library.files(1).audio.empty());
}

TEST_CASE("take library: a folder that can't be made reports an error", "[take][library][platform]")
{
    TempFolder folder;
    fs::create_directories(folder.path);
    { std::ofstream(folder.path / "blocker") << "a file, not a folder"; }
    TakeLibrary library(manual_library(folder.path / "blocker" / "recent-sounds"));
    library.take_kept(fake_take(1));
    REQUIRE(library.process());
    REQUIRE(library.last_write());
    CHECK_FALSE(library.last_write()->ok);
    CHECK(library.last_write()->error.rfind("CANNOT MAKE FOLDER", 0) == 0);
    CHECK(library.stats().failures == 1);
}

TEST_CASE("take library: writing runs off the audio thread, with the housekeeping copier and the library's thread",
          "[take][library][platform][realtime][rt-guard]")
{
    TempFolder folder;
    pun::test::ViolationLog log;
    EngineConfig config;
    config.sound_shaper.background = false;
    config.key_analyzer.background = true; // the root lands on its own
    config.violation_handler = &pun::test::ViolationLog::record;
    config.violation_context = &log;
    TakeLibrarySettings s;
    s.folder = folder.path;
    TakeLibrary library(s); // background thread
    {
        Engine engine(config); // the housekeeping thread copies the take
        engine.set_take_sink(&library);
        engine.prepare(rate, block);
        REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
        REQUIRE(engine.set_take_length(0, 1).fits);
        std::int64_t now = 0;
        render_to(engine, now, bar_frame(2, 120.0) + block, bar_frame(1, 120.0) + 100, false);
        // Until the detected root is on disk: the take is written before the
        // copier asks for its key, so waiting for the take alone (then for
        // the analyser, idle with nothing asked yet) could end the test
        // before the root was posted (issue #72). The deadline is only there
        // so that a root that never comes fails: 30 s, far beyond what a
        // loaded machine needs.
        const auto rooted = [&] {
            const auto w = library.last_write();
            return w && w->ok && w->root_state == "detected";
        };
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!rooted() && std::chrono::steady_clock::now() < deadline) {
            render_to(engine, now, now + block, -1, false); // keeps running, as a device would
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        REQUIRE(rooted());
        REQUIRE(engine.wait_for_key(std::chrono::milliseconds(5000)));
        REQUIRE(library.wait_until_idle(std::chrono::milliseconds(5000)));
        engine.set_take_sink(nullptr);
        if constexpr (pun::engine::audio_thread_guard_enabled) {
            CHECK(log.total() == 0);
        }
        REQUIRE(engine.last_take(0).result == TakeResult::kept);
    }
    REQUIRE(library.stats().takes_written == 1);
    CHECK(library.stats().failures == 0);
    const TakeWrite files = library.files(1);
    const auto meta = pun::platform::read_take_metadata(files.metadata);
    REQUIRE(meta);
    CHECK(meta->root_state == "detected");
    CHECK(meta->root_note == 57);
    CHECK(meta->take_bars == 1);
    CHECK(pun::test::read_wav(files.audio).audio.frames() == static_cast<std::size_t>(meta->frames));
}
