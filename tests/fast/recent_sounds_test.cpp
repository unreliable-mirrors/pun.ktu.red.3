// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// RECENT SOUNDS (issue #20, ADR 0021, 0039, 0040): the index over the take
// library (platform/recent_sounds.hpp), and loading an entry back as the
// zone's source. Temporary folders only, never the real app data.

#include "support/realtime_stress.hpp"
#include "support/temp_path.hpp"

#include <pun/engine/engine.hpp>
#include <pun/platform/recent_sounds.hpp>
#include <pun/platform/take_library.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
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
using pun::platform::LoadedSound;
using pun::platform::RecentSound;
using pun::platform::RecentSounds;
using pun::platform::RecentSoundsSettings;
using pun::platform::TakeLibrary;
using pun::platform::TakeLibrarySettings;
using pun::platform::TakeWrite;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 512;

struct TempFolder {
    fs::path path;
    TempFolder()
    {
        path = pun::test::unique_temp_path("pun-recent-sounds-test");
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempFolder()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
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
    s.free_space = [](const fs::path&) -> std::optional<std::uintmax_t> { return std::uintmax_t{1} << 40; };
    return s;
}

RecentSoundsSettings manual_index(const fs::path& folder)
{
    RecentSoundsSettings s;
    s.folder = folder;
    s.background = false;
    return s;
}

std::int64_t bar_frame(std::int64_t bar, double bpm) { return std::llround(static_cast<double>(bar * 4) * 60.0 * rate / bpm); }

// A 220 Hz tone (A2, note 57).
float tone(std::uint32_t c, std::int64_t f)
{
    const double phase = c == 0 ? 0.0 : 1.0;
    return (c == 0 ? 0.5f : 0.3f) * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 220.0 * static_cast<double>(f) / rate + phase));
}

// Renders to `end` with the tone on two inputs; presses STOP on track 0 at `stop_at`.
void render_to(Engine& engine, std::int64_t& now, std::int64_t end, std::int64_t stop_at = -1)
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
        (void)engine.copy_takes();
    }
}

// Keeps one 2-bar take at 130 BPM on track 0 (the tone, A2).
TakeInfo keep_a_take(Engine& engine)
{
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
    REQUIRE(engine.set_take_length(0, 2).fits);
    REQUIRE(engine.push_command(pun::engine::Command::make_set_tempo(130.0)));
    std::int64_t now = 0;
    render_to(engine, now, bar_frame(3, 130.0) + block, bar_frame(2, 130.0) + 777);
    const TakeInfo take = engine.last_take(0);
    REQUIRE(take.result == TakeResult::kept);
    return take;
}

// A take made directly (no engine), kept at `ms` (Unix ms).
pun::engine::KeptTake fake_take(std::uint64_t id, std::int64_t ms, std::int64_t frames = 64)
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
    k.kept_at = std::chrono::system_clock::time_point(std::chrono::milliseconds(ms));
    return k;
}

constexpr std::int64_t t0 = 1795443901123; // 2026-11-23T14:25:01.123Z

std::string slurp(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void spit(const fs::path& p, const std::string& text)
{
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << text;
}

double ms_since(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

} // namespace

TEST_CASE("recent sounds: a kept take appears at the top, follows its root, and is still there after a restart",
          "[recent][library][platform]")
{
    TempFolder folder;
    TakeLibrary library(manual_library(folder.path));
    constexpr std::int64_t days10 = 10LL * 24 * 3600 * 1000;
    library.take_kept(fake_take(100, t0 - days10)); // two older takes from "another session"
    library.take_kept(fake_take(101, t0 - days10 + 60'000));
    REQUIRE(library.process());

    std::optional<RecentSounds> recent(std::in_place, manual_index(folder.path));
    library.set_listener([&](const TakeWrite& w) { recent->take_written(w); });
    REQUIRE(recent->process());
    REQUIRE(recent->size() == 2);
    CHECK(recent->last_open().rebuilt); // no index yet
    CHECK(recent->last_open().why == "NO INDEX");
    CHECK(recent->last_open().index_written);
    CHECK(fs::exists(recent->index_path()));
    CHECK(recent->entries()[0].name == "take-20261113-142601-123-t1"); // newest first
    CHECK(recent->entries()[1].name == "take-20261113-142501-123-t1");

    Engine engine(manual_config());
    engine.set_take_sink(&library);
    const TakeInfo take = keep_a_take(engine);
    const std::uint64_t before = recent->revision();
    REQUIRE(library.process()); // written; the listener queues the update
    REQUIRE(recent->process());
    CHECK(recent->revision() > before);
    auto rows = recent->entries();
    REQUIRE(rows.size() == 3);
    const RecentSound top = rows[0]; // a copy: rows is read again below
    CHECK(top.metadata == library.files(take.id).metadata);
    CHECK(top.audio == library.files(take.id).audio);
    CHECK(top.name == top.metadata.stem().string());
    CHECK_FALSE(top.audio_missing);
    CHECK(top.take.bars == take.shape.bars);
    CHECK(top.take.root_state == "analyzing");
    CHECK(top.take.root_name == "C3");

    // The key lands: the sidecar is rewritten, and the row follows.
    REQUIRE(engine.analyze_key_next());
    REQUIRE(library.process());
    REQUIRE(recent->process());
    rows = recent->entries();
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].take.root_state == "detected");
    CHECK(rows[0].take.root_name == "A2");
    engine.set_take_sink(nullptr);
    library.set_listener({});

    // A restart: the index is read, nothing is rebuilt or re-read.
    recent.reset();
    recent.emplace(manual_index(folder.path));
    REQUIRE(recent->process());
    const auto open = recent->last_open();
    CHECK(open.done);
    CHECK(open.index_found);
    CHECK_FALSE(open.rebuilt);
    CHECK(open.sidecars_read == 0);
    CHECK_FALSE(open.index_written);
    REQUIRE(recent->size() == 3);
    CHECK(recent->entries()[0].name == top.name);
    CHECK(recent->entries()[0].take.root_name == "A2");
    CHECK(recent->entries()[0].take.bars == take.shape.bars);
}

TEST_CASE("recent sounds: a deleted or corrupt index is rebuilt from the files; missing audio is flagged",
          "[recent][library][platform]")
{
    TempFolder folder;
    {
        TakeLibrary library(manual_library(folder.path));
        for (std::uint64_t i = 0; i < 4; ++i) {
            library.take_kept(fake_take(i + 1, t0 + static_cast<std::int64_t>(i) * 1000));
        }
        REQUIRE(library.process());
    }
    const auto open_now = [&] {
        RecentSounds recent(manual_index(folder.path));
        REQUIRE(recent.process());
        return std::make_pair(recent.last_open(), recent.entries());
    };
    {
        const auto [open, rows] = open_now();
        CHECK(open.rebuilt);
        CHECK(rows.size() == 4);
    }
    const fs::path index = folder.path / RecentSounds::index_file_name;
    REQUIRE(fs::exists(index));
    const std::string good = slurp(index);

    SECTION("deleted")
    {
        fs::remove(index);
        const auto [open, rows] = open_now();
        CHECK(open.rebuilt);
        CHECK(open.why == "NO INDEX");
        CHECK(open.sidecars_read == 4);
        CHECK(rows.size() == 4);
        CHECK(open.index_written);
        CHECK(slurp(index) == good);
    }
    SECTION("not JSON")
    {
        spit(index, good.substr(0, good.size() / 2)); // cut off mid-write
        const auto [open, rows] = open_now();
        CHECK(open.rebuilt);
        CHECK(open.why == "INDEX BROKEN: NOT JSON");
        CHECK(rows.size() == 4);
        CHECK(slurp(index) == good);
    }
    SECTION("garbage bytes")
    {
        spit(index, std::string("\x00\xff\xfe garbage {[", 14));
        const auto [open, rows] = open_now();
        CHECK(open.rebuilt);
        CHECK(rows.size() == 4);
    }
    SECTION("another format")
    {
        spit(index, "{\"format\": \"something else\", \"version\": 1, \"entries\": []}");
        const auto [open, rows] = open_now();
        CHECK(open.rebuilt);
        CHECK(open.why == "INDEX BROKEN: WRONG FORMAT");
        CHECK(rows.size() == 4);
    }
    SECTION("a bad entry")
    {
        std::string bad = good;
        const auto at = bad.find("\"sample_rate\": 48000");
        REQUIRE(at != std::string::npos);
        bad.replace(at, 20, "\"sample_rate\": 0    ");
        spit(index, bad);
        const auto [open, rows] = open_now();
        CHECK(open.rebuilt);
        CHECK(open.why == "INDEX BROKEN: BAD ENTRY");
        CHECK(rows.size() == 4);
        CHECK(rows[0].take.sample_rate == 48000.0);
    }
    SECTION("a sidecar gone, a broken sidecar, a WAV gone, a sidecar rewritten")
    {
        fs::remove(folder.path / "take-20261123-142501-123-t1.json");              // its row goes
        spit(folder.path / "take-20261123-142502-123-t1.json", "{ not json");    // skipped
        fs::remove(folder.path / "take-20261123-142503-123-t1.wav");               // flagged
        const fs::path rewritten = folder.path / "take-20261123-142504-123-t1.json";
        std::string text = slurp(rewritten);
        const auto at = text.find("\"name\": \"C3\"");
        REQUIRE(at != std::string::npos);
        text.replace(at, 12, "\"name\": \"D3\"");
        spit(rewritten, text);
        fs::last_write_time(rewritten, fs::last_write_time(rewritten) + std::chrono::seconds(2)); // surely newer
        const auto [open, rows] = open_now();
        CHECK(open.index_found);
        CHECK_FALSE(open.rebuilt);
        CHECK(open.sidecars_read == 2); // the broken one and the rewritten one
        CHECK(open.sidecars_skipped == 1);
        CHECK(open.audio_missing == 1);
        CHECK(open.index_written);
        REQUIRE(rows.size() == 2);
        CHECK(rows[0].name == "take-20261123-142504-123-t1");
        CHECK(rows[0].take.root_name == "D3");
        CHECK_FALSE(rows[0].audio_missing);
        CHECK(rows[1].name == "take-20261123-142503-123-t1");
        CHECK(rows[1].audio_missing);
        const LoadedSound loaded = pun::platform::load_recent_sound(rows[1], rate);
        CHECK_FALSE(loaded.ok);
        CHECK(loaded.error == "AUDIO MISSING: take-20261123-142503-123-t1.wav");
        // A truncated WAV refuses too, and never crashes.
        const fs::path wav = rows[0].audio;
        const std::string bytes = slurp(wav);
        spit(wav, bytes.substr(0, bytes.size() - 8));
        const LoadedSound truncated = pun::platform::load_recent_sound(rows[0], rate);
        CHECK_FALSE(truncated.ok);
        CHECK(truncated.error == "BROKEN WAV: TRUNCATED");
        spit(wav, "RIFF");
        CHECK(pun::platform::load_recent_sound(rows[0], rate).error == "BROKEN WAV: NOT A WAV FILE");
        LoadedSound none;
        pun::engine::SamplerZone zone;
        none.apply_to(zone); // not ok: nothing
        CHECK(zone.source == nullptr);
    }
    SECTION("a folder that doesn't exist")
    {
        RecentSounds recent(manual_index(folder.path / "nowhere"));
        REQUIRE(recent.process());
        CHECK(recent.size() == 0);
        CHECK(recent.last_open().rebuilt);
        CHECK_FALSE(recent.last_open().index_written); // the folder is not made
        CHECK_FALSE(fs::exists(folder.path / "nowhere"));
    }
}

TEST_CASE("recent sounds: picking an entry makes it the zone's source, shaped and analysed like a fresh take",
          "[recent][library][platform]")
{
    TempFolder folder;
    TakeLibrary library(manual_library(folder.path));
    Engine engine(manual_config());
    engine.set_take_sink(&library);
    const TakeInfo take = keep_a_take(engine);
    REQUIRE(library.process());
    REQUIRE(engine.analyze_key_next()); // A2 detected and stored
    REQUIRE(library.process());
    engine.set_take_sink(nullptr);

    RecentSounds recent(manual_index(folder.path));
    REQUIRE(recent.process());
    REQUIRE(recent.size() == 1);
    const RecentSound entry = recent.entries()[0];
    CHECK(entry.take.root_note == 57);

    SECTION("at the take's rate: as kept, bit-exact")
    {
        const LoadedSound loaded = pun::platform::load_recent_sound(entry, rate);
        INFO(loaded.error);
        REQUIRE(loaded.ok);
        CHECK_FALSE(loaded.resampled);
        REQUIRE(loaded.sound->frames() == take.sound->frames());
        REQUIRE(loaded.sound->channel_count() == 2);
        std::int64_t mismatches = 0;
        for (std::uint32_t c = 0; c < 2; ++c) {
            mismatches += std::memcmp(loaded.sound->channel(c), take.sound->channel(c),
                                      static_cast<std::size_t>(take.sound->frames()) * sizeof(float)) != 0;
        }
        CHECK(mismatches == 0);
        CHECK(loaded.shape == take.shape); // BAR, at the take's tempo: exactly what the take was published with
        CHECK(loaded.root_note == 57);
        CHECK(loaded.root_state == "detected");
        std::printf("recent sounds: a %.2f s stereo take loaded in %.1f ms\n",
                    static_cast<double>(loaded.sound->frames()) / rate, loaded.milliseconds);

        // Onto the track of a fresh engine: plays as is, the stored root
        // until detection lands, then detected again.
        Engine player(manual_config());
        player.prepare(rate, block);
        auto snapshot = std::make_unique<pun::engine::ProjectSnapshot>();
        loaded.apply_to(snapshot->zone);
        CHECK(snapshot->zone.source == loaded.sound);
        player.publish(std::move(snapshot));
        const auto shape = player.shape_status();
        CHECK(shape.shaping);
        CHECK(shape.playing.as_is);
        CHECK(shape.playing.bars == Catch::Approx(take.shape.bars));
        CHECK(player.playing_sound() == loaded.sound);
        auto key = player.key_status();
        CHECK(key.analyzing);
        CHECK(key.root_note == 57); // the stored root, given
        CHECK(key.origin == pun::engine::RootOrigin::given);
        REQUIRE(player.analyze_key_next());
        key = player.key_status();
        CHECK(key.detected);
        CHECK(key.origin == pun::engine::RootOrigin::detected);
        CHECK(key.root_note == 57);
    }
    SECTION("into B (issue #17): B's source, shaped and analysed on its own; A stays")
    {
        const LoadedSound loaded = pun::platform::load_recent_sound(entry, rate);
        REQUIRE(loaded.ok);
        Engine player(manual_config());
        player.prepare(rate, block);
        auto snapshot = std::make_unique<pun::engine::ProjectSnapshot>();
        const auto a = pun::engine::Sample::make_mono(rate, std::vector<float>(4800, 0.1f));
        snapshot->zone.sample = a;
        loaded.apply_to(snapshot->zone, pun::engine::SoundSlot::b);
        CHECK(snapshot->zone.sample == a);
        CHECK(snapshot->zone.source == nullptr);
        CHECK(snapshot->zone.b.source == loaded.sound);
        CHECK(snapshot->zone.b.root_key == 57);
        player.publish(std::move(snapshot));
        CHECK(player.playing_sound(pun::engine::SoundSlot::a) == a);
        CHECK(player.playing_sound(pun::engine::SoundSlot::b) == loaded.sound);
        CHECK_FALSE(player.key_status().keyed);
        auto key = player.key_status(pun::engine::SoundSlot::b);
        CHECK(key.keyed);
        CHECK(key.root_note == 57); // the stored root, given
        REQUIRE(player.analyze_key_next(pun::engine::SoundSlot::b));
        key = player.key_status(pun::engine::SoundSlot::b);
        CHECK(key.origin == pun::engine::RootOrigin::detected);
        CHECK(key.root_note == 57);
    }
    SECTION("at another engine rate: converted with the sinc resampler")
    {
        const LoadedSound loaded = pun::platform::load_recent_sound(entry, 44100.0);
        INFO(loaded.error);
        REQUIRE(loaded.ok);
        CHECK(loaded.resampled);
        CHECK(loaded.file_rate == 48000.0);
        CHECK(loaded.sound->sample_rate() == 44100.0);
        const auto expected = static_cast<std::int64_t>(
            std::ceil(static_cast<double>(take.sound->frames()) * 44100.0 / 48000.0 - 1e-9));
        CHECK(std::abs(loaded.sound->frames() - expected) <= 1);
        CHECK(loaded.shape.mode == pun::engine::TimeMode::speed); // SPEED 1x like a new take (ADR 0148)
        CHECK(loaded.shape.speed == 1.0);
        CHECK(loaded.snap == pun::engine::TrimSnap::sixteenth);
        CHECK(loaded.shape.bars == Catch::Approx(take.shape.bars).margin(1e-4));
        CHECK(loaded.shape.tempo_bpm == 130.0);
        std::printf("recent sounds: a %.2f s stereo take loaded and converted to 44.1 kHz in %.1f ms\n",
                    static_cast<double>(take.sound->frames()) / rate, loaded.milliseconds);

        Engine player(manual_config());
        player.prepare(44100.0, block);
        auto snapshot = std::make_unique<pun::engine::ProjectSnapshot>();
        loaded.apply_to(snapshot->zone);
        player.publish(std::move(snapshot));
        CHECK(player.shape_status().playing.as_is);
        REQUIRE(player.analyze_key_next());
        const auto key = player.key_status();
        CHECK(key.detected);
        CHECK(key.root_note == 57); // still A2: the pitch survived the conversion
        CHECK(std::abs(key.root_cents) <= 5.0);
    }
}

namespace {

std::size_t count_files(const fs::path& folder, const std::string& extension)
{
    std::size_t n = 0;
    for (const auto& f : fs::directory_iterator(folder)) {
        n += f.path().extension() == extension;
    }
    return n;
}

} // namespace

TEST_CASE("recent sounds: a root set by hand survives a reload and a restart; later roots rewrite the same sidecar",
          "[recent][library][platform]")
{
    TempFolder folder;
    fs::path sidecar;
    {
        // Session 1: a take, detected A2, then set by hand to D3 +12.5 ct.
        TakeLibrary library(manual_library(folder.path));
        Engine engine(manual_config());
        engine.set_take_sink(&library);
        const TakeInfo take = keep_a_take(engine);
        REQUIRE(library.process());
        REQUIRE(engine.analyze_key_next());
        REQUIRE(engine.set_root(62, 12.5));
        REQUIRE(library.process());
        sidecar = library.files(take.id).metadata;
        engine.set_take_sink(nullptr);
    }
    const auto stored = pun::platform::read_take_metadata(sidecar);
    REQUIRE(stored);
    CHECK(stored->root_state == "by hand");
    CHECK(stored->root_note == 62);
    CHECK(stored->root_cents == 12.5);

    // A restart: a new library, index and engine.
    TakeLibrary library(manual_library(folder.path));
    RecentSounds recent(manual_index(folder.path));
    library.set_listener([&](const TakeWrite& w) { recent.take_written(w); });
    REQUIRE(recent.process());
    REQUIRE(recent.size() == 1);
    const RecentSound entry = recent.entries()[0];
    CHECK(entry.take.root_state == "by hand");
    Engine engine(manual_config());
    engine.prepare(rate, block);
    engine.set_take_sink(&library);

    const LoadedSound loaded = pun::platform::load_recent_sound(entry, rate);
    REQUIRE(loaded.ok);
    CHECK(loaded.root_by_hand());
    CHECK(loaded.metadata == sidecar);
    const std::uint64_t id = pun::platform::expect_reloaded_take(engine, &library, loaded);
    CHECK(id != 0);
    pun::engine::ProjectSnapshot zone;
    loaded.apply_to(zone.zone);
    engine.publish(std::make_unique<pun::engine::ProjectSnapshot>(zone));

    // Plays with the root by hand; detection still runs, and is reported, but does not replace it.
    auto key = engine.key_status();
    CHECK(key.origin == pun::engine::RootOrigin::by_hand);
    CHECK(key.root_note == 62);
    CHECK(key.root_cents == Catch::Approx(12.5));
    CHECK(key.analyzing);
    REQUIRE(engine.analyze_key_next());
    key = engine.key_status();
    CHECK(key.detected);
    CHECK(key.detection.known);
    CHECK(key.detection.note == 57); // A2, shown beside the root by hand
    CHECK(key.origin == pun::engine::RootOrigin::by_hand);
    CHECK(key.root_note == 62);
    (void)library.process();
    CHECK(library.stats().takes_written == 0); // never a new take
    CHECK(library.stats().roots_written == 0); // the sidecar holds that root already
    CHECK(count_files(folder.path, ".wav") == 1);

    // A root by hand on the reloaded take: its sidecar and index entry follow.
    REQUIRE(engine.nudge_root(+1));
    REQUIRE(library.process());
    CHECK(library.stats().roots_written == 1);
    CHECK(library.stats().takes_written == 0);
    auto now = pun::platform::read_take_metadata(sidecar);
    REQUIRE(now);
    CHECK(now->root_state == "by hand");
    CHECK(now->root_note == 63);
    CHECK(now->root_cents == 12.5);
    REQUIRE(recent.process());
    REQUIRE(recent.size() == 1);
    CHECK(recent.entries()[0].take.root_note == 63);
    CHECK(recent.entries()[0].take.root_state == "by hand");

    // Converted after a device rate change: still linked, the root by hand kept.
    const LoadedSound converted = pun::platform::reconvert_sound(loaded, loaded.shape, 44100.0);
    REQUIRE(converted.ok);
    const std::uint64_t id2 = pun::platform::expect_reloaded_take(engine, &library, converted, id);
    CHECK(id2 != id);
    zone.zone.source = converted.sound;
    zone.zone.sample = converted.sound;
    engine.publish(std::make_unique<pun::engine::ProjectSnapshot>(zone));
    key = engine.key_status();
    CHECK(key.origin == pun::engine::RootOrigin::by_hand);
    CHECK(key.root_note == 63);

    // Back to the detected root: the sidecar says so.
    while (engine.render_shape_next()) {
    }
    REQUIRE(engine.analyze_key_next());
    REQUIRE(engine.clear_root());
    REQUIRE(library.process());
    now = pun::platform::read_take_metadata(sidecar);
    REQUIRE(now);
    CHECK(now->root_state == "detected");
    CHECK(now->root_note == 57);
    REQUIRE(recent.process());
    CHECK(recent.entries()[0].take.root_state == "detected");
    CHECK(library.stats().takes_written == 0);
    CHECK(count_files(folder.path, ".wav") == 1);
    CHECK(count_files(folder.path, ".json") == 2); // the sidecar and the index
    engine.set_take_sink(nullptr);
    library.set_listener({});

    // A detected root reloads and is detected again; the sidecar is not
    // rewritten to "analyzing" in between.
    {
        TakeLibrary again(manual_library(folder.path));
        RecentSounds index(manual_index(folder.path));
        REQUIRE(index.process());
        Engine player(manual_config());
        player.prepare(rate, block);
        player.set_take_sink(&again);
        const LoadedSound detected = pun::platform::load_recent_sound(index.entries()[0], rate);
        REQUIRE(detected.ok);
        CHECK_FALSE(detected.root_by_hand());
        REQUIRE(pun::platform::expect_reloaded_take(player, &again, detected) != 0);
        auto snapshot = std::make_unique<pun::engine::ProjectSnapshot>();
        detected.apply_to(snapshot->zone);
        player.publish(std::move(snapshot));
        CHECK(player.key_status().origin == pun::engine::RootOrigin::given);
        (void)again.process();
        CHECK(again.stats().roots_written == 0);
        CHECK(pun::platform::read_take_metadata(sidecar)->root_state == "detected");
        REQUIRE(player.analyze_key_next());
        CHECK(player.key_status().origin == pun::engine::RootOrigin::detected);
        CHECK(player.key_status().root_note == 57);
        (void)again.process();
        CHECK(again.stats().takes_written == 0);
        CHECK(pun::platform::read_take_metadata(sidecar)->root_state == "detected");
        player.set_take_sink(nullptr);
    }

    // Announced after it was published: taken up at once.
    pun::engine::ReloadedTake late;
    late.source = converted.sound;
    late.root_by_hand = true;
    late.note = 70;
    REQUIRE(engine.expect_reloaded_take(late) != 0);
    CHECK(engine.key_status().origin == pun::engine::RootOrigin::by_hand);
    CHECK(engine.key_status().root_note == 70);
    CHECK(engine.expect_reloaded_take(pun::engine::ReloadedTake{}) == 0);

    // A file is not a take: nothing to restore or link.
    LoadedSound file = loaded;
    file.origin = pun::platform::SoundOrigin::file;
    CHECK(pun::platform::expect_reloaded_take(engine, &library, file) == 0);
}

TEST_CASE("recent sounds: the index and loads run on their own thread, off the audio thread",
          "[recent][library][platform][realtime][rt-guard]")
{
    TempFolder folder;
    pun::test::ViolationLog log;
    EngineConfig config;
    config.sound_shaper.background = false;
    config.key_analyzer.background = true;
    config.violation_handler = &pun::test::ViolationLog::record;
    config.violation_context = &log;
    RecentSoundsSettings rs;
    rs.folder = folder.path;
    RecentSounds recent(rs); // background
    TakeLibrarySettings ls;
    ls.folder = folder.path;
    TakeLibrary library(ls); // background
    library.set_listener([&](const TakeWrite& w) { recent.take_written(w); });
    {
        Engine engine(config); // the housekeeping thread copies the take
        engine.set_take_sink(&library);
        engine.prepare(rate, block);
        REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
        REQUIRE(engine.set_take_length(0, 1).fits);
        std::vector<float> in[2] = {std::vector<float>(block), std::vector<float>(block)};
        std::vector<float> l(block), r(block);
        std::int64_t now = 0;
        // Rendering goes on, as a device would, until the index holds the
        // take with its detected root. The take reaches the index before the
        // copier asks for its key, so waiting for the take alone (then for
        // the analyser, idle with nothing asked yet) could end the test
        // before the root was posted (issue #72). The deadline is only there so that a
        // root that never comes fails: 30 s, far beyond what a loaded
        // machine needs.
        const auto rooted = [&] {
            return recent.size() == 1 && recent.entries()[0].take.root_state == "detected";
        };
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!rooted() && std::chrono::steady_clock::now() < deadline) {
            if (now == bar_frame(1, 120.0) / block * block) {
                REQUIRE(engine.press_stop(0));
            }
            for (std::uint32_t c = 0; c < 2; ++c) {
                for (std::uint32_t k = 0; k < block; ++k) {
                    in[c][k] = tone(c, now + k);
                }
            }
            const float* inputs[] = {in[0].data(), in[1].data()};
            float* outputs[] = {l.data(), r.data()};
            engine.render(inputs, 2, outputs, 2, block);
            now += block;
            if (now > bar_frame(2, 120.0)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }
        REQUIRE(rooted());
        CHECK(library.stats().failures == 0); // a sidecar being read is replaced all the same
        REQUIRE(engine.wait_for_key(std::chrono::milliseconds(5000)));
        REQUIRE(library.wait_until_idle(std::chrono::milliseconds(5000)));
        engine.set_take_sink(nullptr);
        if constexpr (pun::engine::audio_thread_guard_enabled) {
            CHECK(log.total() == 0);
        }
    }
    library.set_listener({});
    REQUIRE(recent.wait_until_idle(std::chrono::milliseconds(5000)));
    REQUIRE(recent.size() == 1);
    CHECK(recent.entries()[0].take.root_name == "A2");

    std::atomic<bool> done{false};
    std::thread::id loaded_on;
    LoadedSound result;
    recent.load(recent.entries()[0], rate, [&](const LoadedSound& loaded) {
        loaded_on = std::this_thread::get_id();
        result = loaded;
        done = true;
    });
    REQUIRE(recent.wait_until_idle(std::chrono::milliseconds(5000)));
    REQUIRE(done);
    CHECK(loaded_on != std::this_thread::get_id());
    CHECK(result.ok);
    CHECK(result.shape.bars == Catch::Approx(1.0).margin(1e-4));
}

namespace {

struct OpenTimes {
    double index_ms = 0.0;   // open from the index (best of 3)
    double rebuild_ms = 0.0; // open rebuilt from the sidecars
    double update_ms = 0.0;  // a new take while open
};

// 1000 takes in a library: opened rebuilt from the sidecars, then from the
// index, then one more take while open. Checks what each open found; returns
// how long each took.
OpenTimes open_1000_entries()
{
    TempFolder folder;
    constexpr int count = 1000;
    {
        TakeLibrary library(manual_library(folder.path));
        for (int i = 0; i < count; ++i) {
            library.take_kept(fake_take(static_cast<std::uint64_t>(i + 1), t0 + i * 1000LL, 16));
        }
        REQUIRE(library.process());
        REQUIRE(library.stats().takes_written == count);
    }

    auto start = std::chrono::steady_clock::now();
    std::optional<RecentSounds> recent(std::in_place, manual_index(folder.path));
    REQUIRE(recent->process());
    const double rebuild_ms = ms_since(start);
    CHECK(recent->last_open().rebuilt);
    CHECK(recent->last_open().sidecars_read == count);
    REQUIRE(recent->size() == count);

    double index_ms = 1e9;
    for (int run = 0; run < 3; ++run) { // the best of three: a busy machine is not the index's fault
        recent.reset();
        start = std::chrono::steady_clock::now();
        recent.emplace(manual_index(folder.path));
        REQUIRE(recent->process());
        index_ms = std::min(index_ms, ms_since(start));
        CHECK(recent->last_open().index_found);
        CHECK(recent->last_open().sidecars_read == 0);
        REQUIRE(recent->size() == count);
    }
    const auto rows = recent->entries();
    CHECK(rows.front().take.kept_at_unix_ms == t0 + (count - 1) * 1000LL); // newest first
    CHECK(rows.back().take.kept_at_unix_ms == t0);
    const double entries_ms = [&] {
        const auto s = std::chrono::steady_clock::now();
        for (int i = 0; i < 10; ++i) {
            (void)recent->entries();
        }
        return ms_since(s) / 10.0;
    }();

    // One more take while open: one sidecar read and an index rewrite.
    TakeLibrary library(manual_library(folder.path));
    library.set_listener([&](const TakeWrite& w) { recent->take_written(w); });
    library.take_kept(fake_take(5000, t0 + 10'000'000LL, 16));
    REQUIRE(library.process());
    start = std::chrono::steady_clock::now();
    REQUIRE(recent->process());
    const double update_ms = ms_since(start);
    library.set_listener({});
    REQUIRE(recent->size() == count + 1);
    CHECK(recent->entries().front().take.kept_at_unix_ms == t0 + 10'000'000LL);

    std::printf("recent sounds, %d entries: open from the index %.1f ms (best of 3), rebuilt from the sidecars %.1f ms, "
                "a new take %.1f ms, entries() copy %.2f ms, index %.0f KB\n",
                count, index_ms, rebuild_ms, update_ms, entries_ms,
                static_cast<double>(fs::file_size(folder.path / RecentSounds::index_file_name)) / 1024.0);
    return {index_ms, rebuild_ms, update_ms};
}

} // namespace

// Issue #173: the fast suite checks what the opens find, with limits ten
// times the budget (a parallel build is not the index's fault); the budget
// itself is the slow suite's, which runs one test at a time.
TEST_CASE("recent sounds: 1000 entries open from the index, rebuilt from the sidecars, and take a new one",
          "[recent][library][platform]")
{
    const OpenTimes t = open_1000_entries();
    CHECK(t.index_ms < 5000.0);
    CHECK(t.rebuild_ms < 30000.0);
    CHECK(t.update_ms < 5000.0);
}

TEST_CASE("recent sounds: 1000 entries open in under 500 ms from the index, 3 s rebuilt from the sidecars",
          "[recent][library][platform][slow]")
{
    const OpenTimes t = open_1000_entries();
    CHECK(t.index_ms < 500.0);
    CHECK(t.rebuild_ms < 3000.0);
    CHECK(t.update_ms < 500.0);
}

// ---- B follows device rate changes (issue #27, ADR 0041, 0049) ---------------

namespace {

// A file at 44.1 kHz (one second of A2), loaded at the engine's 48 kHz.
LoadedSound file_at_48k()
{
    std::vector<float> a(44100);
    for (std::size_t i = 0; i < a.size(); ++i) {
        a[i] = 0.5f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 220.0 * static_cast<double>(i) / 44100.0));
    }
    LoadedSound loaded;
    loaded.ok = true;
    loaded.name = "tone-44k.wav";
    loaded.origin = pun::platform::SoundOrigin::file;
    loaded.format = "WAV";
    loaded.bits = 24;
    loaded.original = pun::engine::Sample::make_mono(44100.0, a);
    loaded.file_rate = 44100.0;
    loaded.sound = pun::platform::detail::convert_to_rate(loaded.original, rate);
    loaded.resampled = true;
    loaded.snap = pun::engine::TrimSnap::zero_x;
    return loaded;
}

} // namespace

TEST_CASE("recent sounds: a rate change converts B again from its original, S/E and loop scaled, root by hand kept",
          "[recent][platform][ab]")
{
    using pun::engine::SoundSlot;
    Engine engine(manual_config());
    engine.prepare(rate, block);

    // A: a plain sound, untouched by B's conversions.
    std::vector<float> plain(4800, 0.25f);
    pun::engine::ProjectSnapshot project;
    project.zone.sample = pun::engine::Sample::make_mono(rate, plain);
    const auto a_sample = project.zone.sample;

    // B: the file, trimmed and looped at 48 kHz.
    const LoadedSound at48 = file_at_48k();
    REQUIRE(at48.sound->frames() == 48000);
    at48.apply_to(project.zone, SoundSlot::b);
    project.zone.b.shape.start = 4800;
    project.zone.b.shape.end = 24000;
    project.zone.b.loop.on = true;
    project.zone.b.loop.start = 9600;
    project.zone.b.loop.end = 19200;
    project.zone.b.loop.crossfade_ms = 25.0;
    engine.publish(std::make_unique<pun::engine::ProjectSnapshot>(project));
    while (engine.render_shape_next(SoundSlot::b)) {
    }
    REQUIRE(engine.analyze_key_next());
    REQUIRE(engine.set_root(62, 25.0, SoundSlot::b)); // B's root by hand
    REQUIRE(engine.key_status(SoundSlot::b).origin == pun::engine::RootOrigin::by_hand);

    // The device goes to 96 kHz: B converted from the 44.1 kHz original.
    const LoadedSound at96 = pun::platform::reconvert_sound(at48, project.zone.b.shape, 96000.0);
    REQUIRE(at96.ok);
    CHECK(pun::platform::publish_reconverted(engine, nullptr, project, SoundSlot::b, at96) == 0); // a file
    CHECK(project.zone.b.source == at96.sound);
    CHECK(project.zone.b.sample == at96.sound);
    CHECK(project.zone.b.source->frames() == 96000);
    CHECK(project.zone.b.shape.start == 9600);
    CHECK(project.zone.b.shape.end == 48000);
    CHECK(project.zone.b.loop.on);
    CHECK(project.zone.b.loop.start == 19200);
    CHECK(project.zone.b.loop.end == 38400);
    CHECK(project.zone.b.loop.crossfade_ms == 25.0);
    CHECK(project.zone.sample == a_sample); // A stays
    CHECK(project.zone.source == nullptr);
    auto key = engine.key_status(SoundSlot::b);
    CHECK(key.origin == pun::engine::RootOrigin::by_hand);
    CHECK(key.root_note == 62);
    CHECK(key.root_cents == Catch::Approx(25.0));
    while (engine.render_shape_next(SoundSlot::b)) {
    }
    const auto playing = engine.playing_sound(SoundSlot::b);
    REQUIRE(playing != nullptr);
    CHECK(playing->frames() == 48000 - 9600); // S..E of the 96 kHz sound
    CHECK(playing->sample_rate() == 96000.0);
    (void)engine.analyze_key_next(); // detection lands; the root by hand stays
    key = engine.key_status(SoundSlot::b);
    CHECK(key.origin == pun::engine::RootOrigin::by_hand);
    CHECK(key.root_note == 62);

    // Back to the file's own rate: the original itself, bit-exact; the points as at 44.1 kHz.
    const LoadedSound back = pun::platform::reconvert_sound(at96, project.zone.b.shape, 44100.0);
    REQUIRE(back.ok);
    CHECK_FALSE(back.resampled);
    (void)pun::platform::publish_reconverted(engine, nullptr, project, SoundSlot::b, back);
    CHECK(project.zone.b.source == at48.original);
    CHECK(project.zone.b.shape.start == 4410);
    CHECK(project.zone.b.shape.end == 22050);
    CHECK(project.zone.b.loop.start == 8820);
    CHECK(project.zone.b.loop.end == 17640);
    CHECK(engine.key_status(SoundSlot::b).origin == pun::engine::RootOrigin::by_hand);
    CHECK(engine.key_status(SoundSlot::b).root_note == 62);

    // And to 48 kHz again: the same samples and points as the first load
    // (converted from the original each time, never from a copy).
    const LoadedSound again = pun::platform::reconvert_sound(back, project.zone.b.shape, rate);
    REQUIRE(again.ok);
    (void)pun::platform::publish_reconverted(engine, nullptr, project, SoundSlot::b, again);
    REQUIRE(project.zone.b.source->frames() == at48.sound->frames());
    CHECK(std::memcmp(project.zone.b.source->channel(0), at48.sound->channel(0),
                      static_cast<std::size_t>(at48.sound->frames()) * sizeof(float)) == 0);
    CHECK(project.zone.b.shape.start == 4800);
    CHECK(project.zone.b.shape.end == 24000);
    CHECK(project.zone.b.loop.start == 9600);
    CHECK(project.zone.b.loop.end == 19200);

    // Not ok: nothing changes.
    const auto before = project.zone.b.source;
    CHECK(pun::platform::publish_reconverted(engine, nullptr, project, SoundSlot::b, LoadedSound{}) == 0);
    CHECK(project.zone.b.source == before);
}

TEST_CASE("recent sounds: a reloaded take in B stays linked to its sidecar through a rate change",
          "[recent][library][platform][ab]")
{
    using pun::engine::SoundSlot;
    TempFolder folder;
    fs::path sidecar;
    {
        // A take, set by hand to D3 +12.5 ct.
        TakeLibrary library(manual_library(folder.path));
        Engine engine(manual_config());
        engine.set_take_sink(&library);
        const TakeInfo take = keep_a_take(engine);
        REQUIRE(library.process());
        REQUIRE(engine.analyze_key_next());
        REQUIRE(engine.set_root(62, 12.5));
        REQUIRE(library.process());
        sidecar = library.files(take.id).metadata;
        engine.set_take_sink(nullptr);
    }
    TakeLibrary library(manual_library(folder.path));
    RecentSounds recent(manual_index(folder.path));
    REQUIRE(recent.process());
    REQUIRE(recent.size() == 1);
    Engine engine(manual_config());
    engine.prepare(rate, block);
    engine.set_take_sink(&library);

    // Loaded into B.
    const LoadedSound loaded = pun::platform::load_recent_sound(recent.entries()[0], rate);
    REQUIRE(loaded.ok);
    const std::uint64_t id = pun::platform::expect_reloaded_take(engine, &library, loaded);
    REQUIRE(id != 0);
    pun::engine::ProjectSnapshot project;
    loaded.apply_to(project.zone, SoundSlot::b);
    engine.publish(std::make_unique<pun::engine::ProjectSnapshot>(project));
    CHECK(engine.key_status(SoundSlot::b).origin == pun::engine::RootOrigin::by_hand);
    CHECK(engine.key_status(SoundSlot::b).root_note == 62);
    while (engine.render_shape_next()) {
    }
    REQUIRE(engine.nudge_root(+1, SoundSlot::b)); // D#3 by hand, on the 48 kHz copy
    REQUIRE(library.process());
    auto now = pun::platform::read_take_metadata(sidecar);
    REQUIRE(now);
    CHECK(now->root_note == 63);

    // The device goes to 44.1 kHz: B converted from the take as read, still linked.
    const LoadedSound converted = pun::platform::reconvert_sound(loaded, project.zone.b.shape, 44100.0);
    REQUIRE(converted.ok);
    const std::uint64_t id2 = pun::platform::publish_reconverted(engine, &library, project, SoundSlot::b, converted, id);
    CHECK(id2 != 0);
    CHECK(id2 != id);
    CHECK(project.zone.b.source == converted.sound);
    auto key = engine.key_status(SoundSlot::b);
    CHECK(key.origin == pun::engine::RootOrigin::by_hand);
    CHECK(key.root_note == 63);
    CHECK(key.root_cents == Catch::Approx(12.5));

    // A later root on the converted copy rewrites the same sidecar; never a new take.
    while (engine.render_shape_next()) {
    }
    REQUIRE(engine.nudge_root(+1, SoundSlot::b));
    REQUIRE(library.process());
    now = pun::platform::read_take_metadata(sidecar);
    REQUIRE(now);
    CHECK(now->root_state == "by hand");
    CHECK(now->root_note == 64);
    CHECK(library.stats().takes_written == 0);
    CHECK(count_files(folder.path, ".wav") == 1);
    engine.set_take_sink(nullptr);
}
