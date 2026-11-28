// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Each track has its own instrument (issue #29, ADR 0058): one zone per
// track in one shared voice pool. Live input plays the selected track; a note
// off goes to the track its note on went to; a take lands in its own track's
// zone; only the selected track may play un-cached keys live; the shared
// background threads serve every track.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/worker_pool.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::KeySource;
using pun::engine::ProjectSnapshot;
using pun::engine::SoundSlot;
using pun::engine::TakeResult;
using pun::engine::TrackSource;
using pun::engine::WorkerPool;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 64;

// A DC sound at `value`, rooted at `root`, with no attack or release: a root
// note outputs exactly `value` from its first frame.
std::unique_ptr<ProjectSnapshot> dc_instrument(float value, std::uint8_t root)
{
    return pun::test::sampler_snapshot(pun::test::dc_sample(value, 48000), root, pun::test::instant_envelope());
}

std::unique_ptr<ProjectSnapshot> sine_instrument()
{
    return pun::test::sampler_snapshot(pun::test::sine_sample(440.0, rate, 1.0, 0.5), 60,
                                       pun::test::instant_envelope());
}

// Renders one block (mono output) and returns its last frame; collects events.
float render_block(Engine& engine, std::vector<Event>* events = nullptr)
{
    std::vector<float> out(block);
    float* outputs[] = {out.data()};
    engine.render(outputs, 1, block);
    Event e{};
    while (engine.pop_event(e)) {
        if (events != nullptr) {
            events->push_back(e);
        }
    }
    return out.back();
}

std::size_t voices_in(const Engine& engine, std::uint8_t zone)
{
    std::size_t n = 0;
    for (std::size_t s = 0; s < engine.voices().voice_count(); ++s) {
        const auto v = engine.voices().info(s);
        n += v.stage != pun::engine::AmpEnvelope::Stage::idle && v.zone == zone ? 1u : 0u;
    }
    return n;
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

TEST_CASE("instruments: two tracks with different sounds play at once, each from its own zone", "[instruments][engine]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(rate, block);
    engine.publish(0, dc_instrument(0.25f, 60));
    engine.publish(1, dc_instrument(0.5f, 62));
    CHECK(engine.selected_track() == 0);

    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f)));
    CHECK(render_block(engine) == Catch::Approx(0.25f));
    REQUIRE(engine.select_track(1));
    REQUIRE(engine.push_command(Command::make_note_on(62, 1.0f)));
    CHECK(render_block(engine) == Catch::Approx(0.75f)); // both sound
    CHECK(engine.voices().active_voices() == 2);
    CHECK(voices_in(engine, 0) == 1);
    CHECK(voices_in(engine, 1) == 1);

    // Track 0's note off, sent while track 1 is selected, still releases it.
    REQUIRE(engine.push_command(Command::make_note_off(60)));
    CHECK(render_block(engine) == Catch::Approx(0.5f));
    CHECK(voices_in(engine, 0) == 0);
    REQUIRE(engine.push_command(Command::make_note_off(62)));
    CHECK(render_block(engine) == 0.0f);
    CHECK(engine.voices().active_voices() == 0);
}

TEST_CASE("instruments: keys play only the selected track; switching never hangs a note", "[instruments][engine]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(rate, block);
    engine.publish(0, dc_instrument(0.25f, 60));
    engine.publish(1, dc_instrument(0.5f, 60));

    SECTION("a key plays the selected track's sound only")
    {
        REQUIRE(engine.select_track(1));
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f)));
        CHECK(render_block(engine) == Catch::Approx(0.5f));
        CHECK(voices_in(engine, 1) == 1);
        CHECK(voices_in(engine, 0) == 0);
    }
    SECTION("select, press, select another, release: the note stops")
    {
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f))); // track 0
        CHECK(render_block(engine) == Catch::Approx(0.25f));
        REQUIRE(engine.select_track(1));
        REQUIRE(engine.push_command(Command::make_note_off(60)));
        CHECK(render_block(engine) == 0.0f);
        CHECK(engine.voices().active_voices() == 0);
    }
    SECTION("a velocity-0 note on is a note off and follows its note on too")
    {
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f)));
        (void)render_block(engine);
        REQUIRE(engine.select_track(1));
        REQUIRE(engine.push_command(Command::make_note_on(60, 0.0f)));
        CHECK(render_block(engine) == 0.0f);
        CHECK(engine.voices().active_voices() == 0);
    }
    SECTION("the same key held on two tracks: a note off for one releases that one only")
    {
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 1)));
        CHECK(render_block(engine) == Catch::Approx(0.75f));
        REQUIRE(engine.push_command(Command::make_note_off(60, 0, 1)));
        CHECK(render_block(engine) == Catch::Approx(0.25f));
        CHECK(voices_in(engine, 0) == 1);
        CHECK(voices_in(engine, 1) == 0);
    }
    SECTION("a track nothing was published for plays nothing; out of range is refused")
    {
        REQUIRE(engine.select_track(7));
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f)));
        CHECK(render_block(engine) == 0.0f);
        CHECK(engine.voices().active_voices() == 0);
        CHECK_FALSE(engine.select_track(engine.track_count()));
        CHECK(engine.selected_track() == 7);
    }
}

TEST_CASE("instruments: the controls without a track act on the selected track's instrument", "[instruments][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    REQUIRE(engine.select_track(4));
    engine.publish(dc_instrument(0.5f, 62)); // the selected track's
    (void)render_block(engine);
    CHECK(engine.playing_sound() != nullptr);
    CHECK(engine.playing_sound(4, SoundSlot::a) == engine.playing_sound());
    CHECK(engine.playing_sound(0, SoundSlot::a) == nullptr);
    REQUIRE(engine.select_track(0));
    CHECK(engine.playing_sound() == nullptr);
    // A track without a sound costs (almost) nothing: no RESUME paths either.
    CHECK(engine.voices().zone_reserved(4));
    for (std::size_t t = 1; t < engine.track_count(); ++t) {
        if (t != 4) {
            CHECK_FALSE(engine.voices().zone_reserved(t));
        }
    }
}

TEST_CASE("instruments: a take on track 3 lands in track 3's zone", "[instruments][engine][take]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    engine.publish(0, dc_instrument(0.25f, 60));
    const auto track0_sound = engine.playing_sound(0, SoundSlot::a);
    REQUIRE(engine.set_track_source(3, TrackSource::mono(0)));
    REQUIRE(engine.set_take_length(3, 1).fits);
    const SoundSlot into = GENERATE(SoundSlot::a, SoundSlot::b);

    // A 0.5 input for one bar at 120 BPM (2 s); STOP in it, the bar line keeps it.
    std::vector<float> in(block, 0.5f);
    std::vector<float> out(block);
    const float* inputs[] = {in.data()};
    float* outputs[] = {out.data()};
    for (std::int64_t f = 0; f < 96000 + 4 * block; f += block) {
        if (f == 64 * block) {
            REQUIRE(engine.press_stop(3, into));
        }
        engine.render(inputs, 1, outputs, 1, block);
        (void)engine.copy_takes();
    }
    const auto take = engine.last_take(3);
    REQUIRE(take.result == TakeResult::kept);
    CHECK(engine.playing_sound(3, into) == take.sound);
    CHECK(engine.playing_sound(0, SoundSlot::a) == track0_sound); // track 0 is as it was
    CHECK(engine.playing_sound(0, SoundSlot::b) == nullptr);
    CHECK(engine.key_status(3, into).keyed);
    CHECK_FALSE(engine.key_status(0, into).keyed);

    // Track 3 plays it; track 0 still plays its own.
    REQUIRE(engine.select_track(3));
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f)));
    (void)render_block(engine);
    CHECK(voices_in(engine, 3) == 1);
    CHECK(voices_in(engine, 0) == 0);
}

TEST_CASE("instruments: a take into an empty track and a reset track start with a 200 ms Release (ADR 0195)",
          "[instruments][engine][take]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(3, TrackSource::mono(0)));
    REQUIRE(engine.set_take_length(3, 1).fits);
    std::vector<float> in(block, 0.5f);
    std::vector<float> out(block);
    const float* inputs[] = {in.data()};
    float* outputs[] = {out.data()};
    for (std::int64_t f = 0; f < 96000 + 4 * block; f += block) {
        if (f == 64 * block) {
            REQUIRE(engine.press_stop(3, SoundSlot::a));
        }
        engine.render(inputs, 1, outputs, 1, block);
        (void)engine.copy_takes();
    }
    REQUIRE(engine.last_take(3).result == TakeResult::kept);
    REQUIRE(engine.track_zone(3).has_value());
    CHECK(engine.track_zone(3)->amp.release_seconds == 0.2);
    CHECK(engine.track_zone(3)->filter.envelope.release_seconds == 0.3); // unchanged (0174)

    // A track with a Release of its own, reset (#172): 200 ms again.
    engine.publish(0, dc_instrument(0.25f, 60)); // instant envelope: Release 0
    REQUIRE(engine.track_zone(0)->amp.release_seconds == 0.0);
    REQUIRE(engine.reset_track(0));
    REQUIRE(engine.track_zone(0).has_value());
    CHECK(engine.track_zone(0)->amp.release_seconds == 0.2);
}

TEST_CASE("instruments: only the selected track plays un-cached keys live", "[instruments][engine][pitch]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    engine.publish(0, sine_instrument());
    engine.publish(1, sine_instrument());
    REQUIRE(engine.select_track(1));
    (void)render_block(engine);

    std::vector<Event> events;
    // Track 0 is not selected: its un-cached key is not sounded, and reported.
    REQUIRE(engine.push_command(Command::make_note_on(64, 1.0f, 0, 0)));
    (void)render_block(engine, &events);
    CHECK(engine.voices().active_voices() == 0);
    CHECK(engine.voices().live_shifters_in_use() == 0);
    const auto not_cached = std::count_if(events.begin(), events.end(), [](const Event& e) {
        return e.type == EventType::key_not_cached && e.payload.key_not_cached.note == 64 &&
               e.payload.key_not_cached.track == 0;
    });
    CHECK(not_cached == 1);
    // The selected track plays it live.
    REQUIRE(engine.push_command(Command::make_note_on(64, 1.0f)));
    (void)render_block(engine);
    CHECK(engine.voices().info(0).source == KeySource::live);
    CHECK(engine.voices().info(0).zone == 1);

    // Selecting track 0 moves the flag: now track 1's un-cached key is not sounded.
    REQUIRE(engine.select_track(0));
    events.clear();
    REQUIRE(engine.push_command(Command::make_note_on(67, 1.0f, 0, 1)));
    (void)render_block(engine, &events);
    CHECK(engine.voices().active_voices() == 1);
    REQUIRE(engine.push_command(Command::make_note_on(67, 1.0f)));
    (void)render_block(engine);
    CHECK(engine.voices().active_voices() == 2);
    CHECK(engine.voices().live_shifters_in_use() == 2);

    // A cached key plays from the cache on a track that is not selected.
    engine.request_pitch_keys(1, std::vector<std::uint8_t>{65});
    REQUIRE(engine.pitch_cache(1, SoundSlot::a).render_all() >= 1); // the keys played, then 65
    (void)render_block(engine); // picks up the set
    REQUIRE(engine.push_command(Command::make_note_on(65, 1.0f, 0, 1)));
    (void)render_block(engine);
    bool cached = false;
    for (std::size_t s = 0; s < engine.voices().voice_count(); ++s) {
        const auto v = engine.voices().info(s);
        cached = cached || (v.note == 65 && v.zone == 1 && v.source == KeySource::cached);
    }
    CHECK(cached);
}

TEST_CASE("instruments: playheads say which track they play", "[instruments][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    engine.publish(2, dc_instrument(0.25f, 60));
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 2)));
    std::vector<Event> events;
    for (int i = 0; i < 20; ++i) {
        (void)render_block(engine, &events);
    }
    bool seen = false;
    for (const Event& e : events) {
        if (e.type == EventType::voice_position && e.payload.voice_position.count > 0) {
            CHECK(e.payload.voice_position.track() == 2);
            CHECK(e.payload.voice_position.slot() == 0);
            CHECK_FALSE(e.payload.voice_position.is_b());
            seen = true;
        }
    }
    CHECK(seen);
}

TEST_CASE("instruments: many tracks at once don't allocate or lock on the audio thread", "[instruments][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            engine.publish(t, sine_instrument());
        }
        for (int round = 0; round < 6; ++round) {
            for (std::size_t t = 0; t < engine.track_count(); ++t) {
                REQUIRE(engine.select_track(t));
                REQUIRE(engine.push_command(Command::make_note_on(62, 1.0f))); // live: the selected track
                REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, // the root, held, on the next track
                                                                  static_cast<std::uint8_t>((t + 1) % 16))));
                (void)render_block(engine);
                REQUIRE(engine.select_track((t + 5) % engine.track_count()));
                REQUIRE(engine.push_command(Command::make_note_off(62))); // to track t
                (void)render_block(engine);
            }
            engine.publish(static_cast<std::size_t>(round), dc_instrument(0.1f, 60)); // a new zone under the voices
        }
        CHECK(log.total() == 0);
        CHECK(engine.voices().steals() > 0); // stealing across tracks
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}

TEST_CASE("instruments: clearing a track's sound leaves the master and the other tracks; the old sound is freed on "
          "housekeeping",
          "[instruments][engine]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false); // bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(rate, block);
    auto first = dc_instrument(0.25f, 60);
    first->master_gain = 0.5f;
    engine.publish(0, std::move(first));
    auto second = dc_instrument(0.5f, 62);
    second->master_gain = 0.5f;
    engine.publish(1, std::move(second));
    REQUIRE(engine.set_track_level(1, -6.0f));
    const auto sound0 = engine.playing_sound(0, SoundSlot::a);
    std::weak_ptr<const pun::engine::Sample> sound1 = engine.playing_sound(1, SoundSlot::a);
    REQUIRE(sound0 != nullptr);
    REQUIRE_FALSE(sound1.expired());
    const float gain = engine.master_gain();

    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    REQUIRE(engine.push_command(Command::make_note_on(62, 1.0f, 0, 1)));
    (void)render_block(engine);
    REQUIRE(voices_in(engine, 0) == 1);
    REQUIRE(voices_in(engine, 1) == 1);

    REQUIRE(engine.clear_track_sound(1));
    CHECK_FALSE(engine.clear_track_sound(engine.track_count()));
    CHECK(engine.master_gain() == gain); // publish() with an empty zone would have set it (issue #92)
    CHECK(engine.playing_sound(1, SoundSlot::a) == nullptr);
    CHECK(engine.playing_sound(1, SoundSlot::b) == nullptr);
    CHECK_FALSE(engine.last_take(1).taken);
    CHECK(engine.playing_sound(0, SoundSlot::a) == sound0); // the other track keeps its sound
    CHECK(engine.track_channel(1).level_db == Catch::Approx(-6.0f)); // the cleared track keeps its channel

    // Track 1's voice ends (no release: at once); track 0's plays on, at the same master gain.
    const float only0 = render_block(engine);
    CHECK(voices_in(engine, 1) == 0);
    CHECK(voices_in(engine, 0) == 1);
    CHECK(only0 == Catch::Approx(0.25f * gain));
    // A new note on the cleared track sounds nothing.
    REQUIRE(engine.push_command(Command::make_note_off(62, 0, 1)));
    REQUIRE(engine.push_command(Command::make_note_on(62, 1.0f, 0, 1)));
    CHECK(render_block(engine) == Catch::Approx(0.25f * gain));
    CHECK(voices_in(engine, 1) == 0);

    // Housekeeping frees the old sound (the audio thread only hands it over).
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!sound1.expired() && std::chrono::steady_clock::now() < deadline) {
        (void)render_block(engine);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(sound1.expired());
    CHECK(engine.playing_sound(0, SoundSlot::a) == sound0);
    CHECK(render_block(engine) == Catch::Approx(0.25f * gain));

    // A new sound on the cleared track plays again.
    engine.publish(1, dc_instrument(0.5f, 62));
    REQUIRE(engine.push_command(Command::make_note_on(62, 1.0f, 0, 1)));
    CHECK(render_block(engine) > 0.25f * gain);
}

TEST_CASE("instruments: a cleared track's voices fade out within PANIC's release, its STOP disarms",
          "[instruments][engine]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, block);
    pun::engine::AmpEnvelopeSettings slow = pun::test::instant_envelope();
    slow.release_seconds = 2.0; // far longer than the cap
    engine.publish(3, pun::test::sampler_snapshot(pun::test::dc_sample(0.5f, 96000), 60, slow));
    REQUIRE(engine.set_track_source(3, TrackSource::stereo(0)));
    for (int b = 0; b < 10; ++b) {
        (void)render_block(engine); // past the grid's first bar line: STOP stays armed
    }
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 3)));
    REQUIRE(engine.push_command(Command::make_stop_take(3)));
    std::vector<Event> events;
    (void)render_block(engine, &events);
    REQUIRE(voices_in(engine, 3) == 1);
    bool armed = false;
    for (const Event& e : events) {
        armed = armed || (e.type == EventType::take_armed && e.payload.take_armed.armed);
    }
    REQUIRE(armed);

    REQUIRE(engine.clear_track_sound(3));
    events.clear();
    const float first = render_block(engine, &events);
    CHECK(first > 0.0f); // a fade, not a cut
    bool disarmed = false;
    for (const Event& e : events) {
        disarmed = disarmed || (e.type == EventType::take_armed && !e.payload.take_armed.armed);
    }
    CHECK(disarmed);
    const auto cap = static_cast<std::uint32_t>(Engine::panic_release_ms * rate / 1000.0);
    for (std::uint32_t f = block; f < cap + block; f += block) {
        (void)render_block(engine);
    }
    CHECK(voices_in(engine, 3) == 0);
    CHECK(render_block(engine) == 0.0f);
}

TEST_CASE("instruments: clearing a track's sound under sounding voices doesn't allocate or lock on the audio thread",
          "[instruments][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        for (std::size_t t = 0; t < 4; ++t) {
            engine.publish(t, sine_instrument());
        }
        for (int round = 0; round < 8; ++round) {
            for (std::uint8_t t = 0; t < 4; ++t) {
                REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, t)));
                REQUIRE(engine.push_command(Command::make_stop_take(t)));
            }
            (void)render_block(engine);
            const std::size_t cleared = static_cast<std::size_t>(round) % 4;
            REQUIRE(engine.clear_track_sound(cleared)); // its voices end, its STOP disarms, its snapshot is held
            for (int b = 0; b < 50; ++b) {               // past the release cap: the old snapshot is handed over
                (void)render_block(engine);
            }
            engine.publish(cleared, sine_instrument());
        }
        CHECK(log.total() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}

TEST_CASE("instruments: 16 tracks' shapers and analysers share a few threads", "[instruments][engine][shape]")
{
    EngineConfig config; // background shaping, key detection and pitch cache
    config.sound_workers = 2;
    config.pitch_workers = 1;
    config.pitch_cache.range_semitones = 1;
    Engine engine(config);
    engine.prepare(rate, block);
    for (std::size_t t = 0; t < engine.track_count(); ++t) {
        auto s = std::make_unique<ProjectSnapshot>();
        s->zone.source = pun::test::sine_sample(220.0 * static_cast<double>(t + 1) / 4.0, rate, 0.25, 0.5);
        s->zone.shape.speed = 1.0 + 0.05 * static_cast<double>(t + 1); // needs a render
        engine.publish(t, std::move(s));
    }
    REQUIRE(engine.wait_for_shape(std::chrono::seconds(30)));
    REQUIRE(engine.wait_for_key(std::chrono::seconds(30)));
    for (std::size_t t = 0; t < engine.track_count(); ++t) {
        CAPTURE(t);
        const auto shape = engine.shape_status(t, SoundSlot::a);
        CHECK(shape.up_to_date);
        CHECK(engine.playing_sound(t, SoundSlot::a) != nullptr);
        CHECK(engine.key_status(t, SoundSlot::a).detected);
    }
    // The pitch caches render on the shared thread too.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (engine.pitch_cache(15, SoundSlot::a).stats().cached_keys < 2 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(engine.pitch_cache(15, SoundSlot::a).stats().cached_keys >= 2);
}

TEST_CASE("worker pool: every client gets its turns, each on one thread at a time", "[instruments][worker]")
{
    WorkerPool pool(3, std::chrono::milliseconds(1));
    struct Counter {
        std::atomic<int> left{50};
        std::atomic<int> inside{0};
        std::atomic<bool> overlapped{false};
    };
    std::vector<std::unique_ptr<Counter>> counters;
    for (int i = 0; i < 20; ++i) {
        counters.push_back(std::make_unique<Counter>());
        Counter* c = counters.back().get();
        pool.add([c] {
            if (c->left.load() == 0) {
                return false;
            }
            if (c->inside.fetch_add(1) != 0) {
                c->overlapped = true;
            }
            c->left.fetch_sub(1);
            c->inside.fetch_sub(1);
            return true;
        });
    }
    CHECK(pool.client_count() == 20);
    CHECK(pool.thread_count() == 3);
    pool.start();
    pool.wake();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    const auto done = [&] {
        return std::all_of(counters.begin(), counters.end(), [](const auto& c) { return c->left.load() == 0; });
    };
    while (!done() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    pool.stop();
    CHECK(done());
    for (const auto& c : counters) {
        CHECK_FALSE(c->overlapped.load());
    }
}
