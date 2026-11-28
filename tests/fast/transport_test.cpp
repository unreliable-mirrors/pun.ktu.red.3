// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Transport PLAY / STOP on the bar grid (issue #30, ADR 0061): PLAY starts on
// the grid's next bar line, frame-exact at any block size; STOP stops at
// once; the song position is the grid's, counted from the bar line PLAY
// started on, through tempo changes.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"

#include <pun/engine/clock.hpp>
#include <pun/engine/engine.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <random>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::InternalClock;
using pun::engine::TransportAction;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;

namespace {

std::vector<Event> of_type(const std::vector<Event>& events, EventType type)
{
    std::vector<Event> out;
    for (const Event& e : events) {
        if (e.type == type) {
            out.push_back(e);
        }
    }
    return out;
}

struct Rendered {
    std::vector<Event> events;
    pun::engine::TransportState end;
};

Rendered render(std::int64_t frames, BlockSizes blocks, Script script, std::uint32_t max_block = 512)
{
    Engine engine;
    engine.prepare(48000.0, max_block);
    Rendered r;
    OfflineRenderOptions options;
    options.channels = 1;
    options.blocks = std::move(blocks);
    options.events = &r.events;
    options.script = std::move(script);
    (void)pun::test::render_offline(engine, frames, options);
    REQUIRE(engine.dropped_events() == 0);
    r.end = engine.clock().state();
    return r;
}

} // namespace

TEST_CASE("PLAY mid-bar starts on the next bar line, frame-exact, at any block size", "[transport][engine]")
{
    // 120 BPM at 48 kHz: a bar is 96000 frames. PLAY at 30000 waits for bar 1.
    const Script script = {{30'000, Command::make_transport(TransportAction::start)}};
    const std::int64_t total = 150'000;
    for (auto blocks : {BlockSizes::fixed(512), BlockSizes::fixed(1), BlockSizes::random(1, 512, 3),
                        BlockSizes::cycle({7, 333, 64, 2, 511})}) {
        const Rendered r = render(total, blocks, script);
        const auto changes = of_type(r.events, EventType::transport);
        REQUIRE(changes.size() == 2);
        CHECK(changes[0].sample_time == 30'000);
        CHECK(changes[0].payload.transport.armed);
        CHECK_FALSE(changes[0].payload.transport.playing);
        CHECK(changes[1].sample_time == 96'000);
        CHECK(changes[1].payload.transport.playing);
        CHECK_FALSE(changes[1].payload.transport.armed);

        // The start comes right after bar 1's beat event, at the same frame.
        const auto it = std::find_if(r.events.begin(), r.events.end(), [](const Event& e) {
            return e.type == EventType::beat && e.sample_time == 96'000;
        });
        REQUIRE(it != r.events.end());
        CHECK(it->payload.beat.bar == 1);
        CHECK(it->payload.beat.beat == 0);
        REQUIRE(std::next(it) != r.events.end());
        CHECK(std::next(it)->type == EventType::transport);

        CHECK(r.end.playing);
        CHECK(r.end.sample_position == total - 96'000);
        CHECK(r.end.beat_position == Catch::Approx(static_cast<double>(total - 96'000) / 24'000.0).margin(1e-9));
        for (const Event& p : of_type(r.events, EventType::playhead)) {
            if (p.sample_time <= 96'000) {
                CHECK(p.payload.playhead.sample_position == 0);
            } else {
                CHECK(p.payload.playhead.sample_position == p.sample_time - 96'000);
            }
        }
    }
}

TEST_CASE("PLAY on a bar line's own frame starts there, with no armed event", "[transport][engine]")
{
    const Rendered r =
        render(100'000, BlockSizes::random(1, 512, 8), {{96'000, Command::make_transport(TransportAction::start)}});
    const auto changes = of_type(r.events, EventType::transport);
    REQUIRE(changes.size() == 1);
    CHECK(changes[0].sample_time == 96'000);
    CHECK(changes[0].payload.transport.playing);
    CHECK(r.end.sample_position == 4'000);
}

TEST_CASE("PLAY while armed stays armed; STOP while armed disarms", "[transport][clock]")
{
    InternalClock clock;
    clock.prepare(48000.0);
    clock.advance(10);
    REQUIRE(clock.start());
    CHECK(clock.state().armed);
    clock.advance(50'000);
    CHECK_FALSE(clock.start()); // still armed for bar 1, not started at once
    CHECK(clock.state().armed);
    CHECK_FALSE(clock.state().playing);
    clock.advance(96'000 - 50'010 + 100);
    CHECK(clock.state().playing);
    CHECK(clock.state().sample_position == 100);

    InternalClock other;
    other.prepare(48000.0);
    other.advance(10);
    REQUIRE(other.start());
    CHECK(other.stop()); // disarms
    CHECK_FALSE(other.state().armed);
    CHECK_FALSE(other.stop());
    other.advance(200'000);
    CHECK_FALSE(other.state().playing); // never started
    CHECK(other.state().sample_position == 0);
}

TEST_CASE("STOP stops at once and holds the song position; PLAY starts again from bar 1", "[transport][clock]")
{
    InternalClock clock;
    clock.prepare(48000.0);
    REQUIRE(clock.start());             // at once: bar 0's bar line is the next frame
    clock.advance(24'000 * 6 + 12'000); // 0-based beat 6.5 (bar 2, beat 3 and a half, 1-based)
    REQUIRE(clock.stop());
    CHECK_FALSE(clock.state().playing);
    clock.advance(30'000);
    CHECK(clock.state().beat_position == Catch::Approx(6.5).margin(1e-12)); // held for the readout
    CHECK(clock.state().sample_position == 24'000 * 6 + 12'000);
    REQUIRE(clock.start()); // armed: the grid is at beat 7.75, its next bar line is beat 8
    CHECK(clock.state().armed);
    clock.advance(6'000 + 24'000);
    CHECK(clock.state().playing);
    CHECK(clock.state().beat_position == Catch::Approx(1.0).margin(1e-12));
    CHECK(clock.state().sample_position == 24'000);
}

TEST_CASE("the song position while playing matches the grid, through tempo changes", "[transport][clock]")
{
    // Random advances; tempo changes at odd frames while armed and while
    // playing. Throughout, transport beat = grid beat - the bar line it
    // started on, so its beat in the bar is the grid's.
    InternalClock clock;
    clock.prepare(44100.0);
    std::mt19937 rng(30);
    std::int64_t frame = 0;
    std::int64_t started_on = -1;
    int checked = 0;
    auto step = [&](std::int64_t until) {
        while (frame < until) {
            const auto n = static_cast<std::uint32_t>(
                std::min<std::int64_t>(until - frame, std::uniform_int_distribution<std::int64_t>(1, 900)(rng)));
            const bool was_playing = clock.state().playing;
            clock.advance(n);
            frame += n;
            const auto s = clock.state();
            const auto g = clock.grid();
            if (s.playing && !was_playing) {
                // It started on a bar line inside this advance.
                started_on = static_cast<std::int64_t>(std::llround(g.beat_position - s.beat_position));
                CHECK(started_on % 4 == 0);
            }
            if (s.playing) {
                CHECK(s.beat_position ==
                      Catch::Approx(g.beat_position - static_cast<double>(started_on)).margin(1e-9));
                ++checked;
            }
        }
    };
    step(10'001);
    REQUIRE(clock.start());         // mid-bar 0: armed for bar 1
    REQUIRE(clock.set_tempo(77.7)); // from beat 1 on
    step(40'000);
    CHECK(clock.stop()); // disarms
    step(100'000);
    REQUIRE(clock.start());
    step(250'000);
    REQUIRE(clock.state().playing);
    REQUIRE(clock.set_tempo(180.0));
    CHECK(clock.state().tempo_bpm == 180.0); // reported as asked for at once ...
    CHECK(clock.grid().tempo_bpm == 77.7);   // ... the beat in progress keeps its length
    step(400'001);
    REQUIRE(clock.set_tempo(33.3));
    step(800'000);
    CHECK(clock.grid().tempo_bpm == 33.3);
    CHECK(clock.state().playing);
    CHECK(started_on > 0);
    CHECK(checked > 100);
}

TEST_CASE("a tempo change while playing reaches the transport at the grid's next beat", "[transport][engine]")
{
    // 120 BPM from bar 0. A change to 60 BPM mid-beat 1 starts at beat 2
    // (frame 48000), for the transport too.
    const Script script = {
        {0, Command::make_transport(TransportAction::start)},
        {30'000, Command::make_set_tempo(60.0)},
    };
    const Rendered r = render(48'000 + 24'000, BlockSizes::random(1, 512, 4), script);
    CHECK(r.end.beat_position == Catch::Approx(2.5).margin(1e-12)); // 2 beats at 120, then half a beat at 60
    const auto beats = of_type(r.events, EventType::beat);
    REQUIRE(beats.size() == 3);
    CHECK(beats[2].sample_time == 48'000);
    CHECK(beats[2].payload.beat.tempo_bpm == 60.0f);
}

TEST_CASE("the engine publishes the transport for a song-position readout", "[transport][engine]")
{
    Engine engine;
    engine.prepare(48000.0, 480);
    CHECK(engine.transport_mode() == Engine::transport_stopped);
    OfflineRenderOptions options;
    options.channels = 1;
    options.blocks = BlockSizes::fixed(480);
    options.script = {{480, Command::make_transport(TransportAction::start)}};
    (void)pun::test::render_offline(engine, 960 + 480, options);
    CHECK(engine.transport_mode() == Engine::transport_armed);
    options.script = {};
    // The last block starts one beat after bar 1's bar line.
    (void)pun::test::render_offline(engine, 96'000 + 24'000 - 1440 + 480, options);
    CHECK(engine.transport_mode() == Engine::transport_playing);
    CHECK(engine.transport_beat_position() == Catch::Approx(1.0).margin(1e-12));
}

TEST_CASE("transport PLAY / STOP does not allocate or lock on the audio thread", "[transport][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config;
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(48000.0, 256);
        OfflineRenderOptions options;
        options.channels = 2;
        options.blocks = BlockSizes::random(1, 256, 30);
        options.script = {
            {1'000, Command::make_transport(TransportAction::start)},
            {1'001, Command::make_transport(TransportAction::start)},
            {50'000, Command::make_set_tempo(240.0)},
            {150'000, Command::make_transport(TransportAction::stop)},
            {150'500, Command::make_transport(TransportAction::start)},
            {160'000, Command::make_transport(TransportAction::stop)},
            {170'000, Command::make_transport(TransportAction::start)},
        };
        (void)pun::test::render_offline(engine, 250'000, options);
        CHECK(log.total() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
