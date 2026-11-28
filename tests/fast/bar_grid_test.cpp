// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The bar grid while stopped (issue #19, ADR 0021): bars and beats at their
// exact frame, playing or not, at any block size; a tempo change lands on the
// next beat with no jump in the bar count.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"

#include <pun/engine/clock.hpp>
#include <pun/engine/engine.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::GridState;
using pun::engine::InternalClock;
using pun::engine::TransportAction;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;

namespace {

struct Beat {
    std::int64_t frame;
    std::uint32_t bar;
    std::uint32_t beat;
    float tempo;

    bool operator==(const Beat&) const = default;
};

std::vector<Beat> beats_of(const std::vector<Event>& events)
{
    std::vector<Beat> out;
    for (const Event& e : events) {
        if (e.type == EventType::beat) {
            out.push_back({e.sample_time, e.payload.beat.bar, e.payload.beat.beat, e.payload.beat.tempo_bpm});
        }
    }
    return out;
}

std::vector<Beat> render_beats(double rate, std::int64_t frames, BlockSizes blocks, Script script = {},
                               std::uint32_t max_block = 512)
{
    Engine engine;
    engine.prepare(rate, max_block);
    std::vector<Event> events;
    OfflineRenderOptions options;
    options.channels = 1;
    options.blocks = std::move(blocks);
    options.events = &events;
    options.script = std::move(script);
    (void)pun::test::render_offline(engine, frames, options);
    REQUIRE(engine.dropped_events() == 0);
    return beats_of(events);
}

std::int64_t frames_per_beats(double beats, double rate, double bpm)
{
    return std::llround(beats * 60.0 * rate / bpm);
}

} // namespace

TEST_CASE("the bar grid starts at bar 0, beat 0 and runs while stopped, 120 BPM in 4/4", "[clock][grid]")
{
    InternalClock clock;
    clock.prepare(48000.0);
    GridState g = clock.grid();
    CHECK(g.next_beat == 0);
    CHECK(g.frames_to_next_beat == 0); // the first frame is bar 0's bar line
    CHECK(g.tempo_bpm == 120.0);
    CHECK(g.beats_per_bar == 4);
    CHECK(g.beat_position == 0.0);

    clock.advance(1);
    g = clock.grid();
    CHECK(g.next_beat == 1);
    CHECK(g.frames_to_next_beat == 23999); // 24000 frames to a beat at 120 BPM, 48 kHz
    clock.advance(12000 - 1);
    CHECK(clock.grid().beat_position == Catch::Approx(0.5).margin(1e-12));
    clock.advance(24000 * 4 + 12000); // to beat 5: bar 1, beat 1
    g = clock.grid();
    CHECK(g.beat_position == 5.0);
    CHECK(g.bar_position() == Catch::Approx(1.25).margin(1e-12));
    CHECK(g.frames_to_next_beat == 0);
    CHECK(g.next_bar() == 1);
    CHECK(g.next_beat_in_bar() == 1);

    CHECK_FALSE(clock.state().playing);
    CHECK(clock.state().sample_position == 0); // the transport did not move
}

TEST_CASE("bar and beat boundaries go out at their exact frame for several tempos while stopped", "[clock][grid][engine]")
{
    for (const double rate : {44100.0, 48000.0}) {
        for (const double bpm : {120.0, 90.0, 137.5, 61.7, 999.0}) {
            INFO("rate " << rate << ", " << bpm << " BPM");
            const std::int64_t frames = std::llround(rate * 4.0);
            const Script script = {{0, Command::make_set_tempo(bpm)}};
            const auto beats = render_beats(rate, frames, BlockSizes::fixed(512), script);

            // Every boundary in [0, frames), in order, at the frame nearest k beats.
            REQUIRE(beats.size() >= 4);
            for (std::size_t k = 0; k < beats.size(); ++k) {
                INFO("beat " << k);
                CHECK(beats[k].frame == frames_per_beats(static_cast<double>(k), rate, bpm));
                CHECK(beats[k].bar == k / 4);
                CHECK(beats[k].beat == k % 4);
                CHECK(beats[k].tempo == static_cast<float>(bpm));
            }
            CHECK(beats.back().frame < frames);
            CHECK(frames_per_beats(static_cast<double>(beats.size()), rate, bpm) >= frames); // none missed

            // The same boundaries at any block size.
            CHECK(render_beats(rate, frames, BlockSizes::fixed(64), script) == beats);
            CHECK(render_beats(rate, frames, BlockSizes::random(1, 512, 11), script) == beats);
            CHECK(render_beats(rate, frames, BlockSizes::cycle({1, 3, 500, 7, 129}), script) == beats);
        }
    }
}

TEST_CASE("one-frame blocks give the same bar grid", "[clock][grid][engine]")
{
    const Script script = {{0, Command::make_set_tempo(173.0)}, {31'000, Command::make_set_tempo(88.8)}};
    const auto big = render_beats(48000.0, 96'000, BlockSizes::fixed(512), script);
    CHECK(big.size() == 4); // 0, 16647, 33295 (88.8 BPM from here), 65727
    CHECK(render_beats(48000.0, 96'000, BlockSizes::fixed(1), script) == big);
}

TEST_CASE("a tempo change while stopped lands on the next beat with no jump in the bar count", "[clock][grid][engine]")
{
    // 120 BPM at 48 kHz: 24000 frames a beat. 60 BPM asked for mid-beat 1.
    std::vector<Event> events;
    Engine engine;
    engine.prepare(48000.0, 256);
    OfflineRenderOptions options;
    options.channels = 1;
    options.blocks = BlockSizes::random(1, 256, 4);
    options.events = &events;
    options.script = {{30'000, Command::make_set_tempo(60.0)}};
    (void)pun::test::render_offline(engine, 48000 * 6, options);

    const auto beats = beats_of(events);
    REQUIRE(beats.size() >= 6);
    // Beat 1 keeps its 120 BPM length; from beat 2 on, 48000 frames a beat.
    CHECK(beats[0] == Beat{0, 0, 0, 120.0f});
    CHECK(beats[1] == Beat{24'000, 0, 1, 120.0f});
    CHECK(beats[2] == Beat{48'000, 0, 2, 60.0f});
    CHECK(beats[3] == Beat{96'000, 0, 3, 60.0f});
    CHECK(beats[4] == Beat{144'000, 1, 0, 60.0f}); // the next bar line, counted on
    CHECK(beats[5] == Beat{192'000, 1, 1, 60.0f});
    for (std::size_t k = 0; k < beats.size(); ++k) {
        CHECK(beats[k].bar * 4 + beats[k].beat == k); // consecutive: nothing skipped or repeated
    }

    // The transport (stopped) reports the new tempo at the command's sample.
    bool saw_transport = false;
    for (const Event& e : events) {
        if (e.type == EventType::transport) {
            saw_transport = true;
            CHECK(e.sample_time == 30'000);
            CHECK(e.payload.transport.tempo_bpm == 60.0);
            CHECK_FALSE(e.payload.transport.playing);
        }
    }
    CHECK(saw_transport);

    const GridState g = engine.clock().grid();
    CHECK(g.tempo_bpm == 60.0);
    CHECK(g.beat_position == Catch::Approx(2.0 + (48000.0 * 6 - 48000.0) / 48000.0).margin(1e-12));
}

TEST_CASE("the grid's beat position never steps back or jumps across a tempo change", "[clock][grid]")
{
    InternalClock clock;
    clock.prepare(44100.0);
    double last = clock.grid().beat_position;
    for (int i = 0; i < 44100 * 3; ++i) {
        if (i == 17'777) {
            REQUIRE(clock.set_tempo(200.0));
            CHECK(clock.grid().tempo_bpm == 120.0);    // the beat in progress keeps its tempo
            CHECK(clock.grid().next_tempo_bpm == 200.0); // from the next beat on
        }
        if (i == 70'001) {
            REQUIRE(clock.set_tempo(45.5));
        }
        clock.advance(1);
        const double now = clock.grid().beat_position;
        CHECK(now > last);
        CHECK(now - last < 1.0 / 50.0); // no more than a 50th of a beat a frame at 200 BPM (one is 1/13230)
        last = now;
    }
}

TEST_CASE("a tempo change at a beat's frame starts at that beat", "[clock][grid][engine]")
{
    const Script script = {{48'000, Command::make_set_tempo(240.0)}};
    const auto beats = render_beats(48000.0, 48000 * 2, BlockSizes::random(1, 300, 9), script);
    REQUIRE(beats.size() >= 5);
    CHECK(beats[1].frame == 24'000);
    CHECK(beats[2] == Beat{48'000, 0, 2, 240.0f});
    CHECK(beats[3].frame == 60'000); // 12000 frames a beat at 240 BPM
    CHECK(beats[4] == Beat{72'000, 1, 0, 240.0f});
}

TEST_CASE("the grid runs on through start and stop; the transport still pauses", "[clock][grid][engine]")
{
    const Script script = {
        {100, Command::make_transport(TransportAction::start)},
        {30'000, Command::make_transport(TransportAction::stop)},
        {50'000, Command::make_transport(TransportAction::start)},
    };
    const auto with_transport = render_beats(48000.0, 120'000, BlockSizes::random(1, 512, 2), script);
    const auto stopped = render_beats(48000.0, 120'000, BlockSizes::fixed(512));
    CHECK(with_transport == stopped);
    REQUIRE(stopped.size() == 5);
    CHECK(stopped[4] == Beat{96'000, 1, 0, 120.0f});
}

TEST_CASE("the grid keeps its bar and beat across a sample-rate change", "[clock][grid]")
{
    InternalClock clock;
    clock.prepare(48000.0);
    clock.advance(24000 * 5 + 6000); // beat 5.25
    CHECK(clock.grid().beat_position == Catch::Approx(5.25).margin(1e-12));
    clock.prepare(96000.0);
    CHECK(clock.grid().beat_position == Catch::Approx(5.25).margin(1e-12));
    CHECK(clock.grid().frames_to_next_beat == 36'000); // 0.75 beat at 96 kHz
    CHECK(clock.grid().next_beat == 6);
}

TEST_CASE("the engine publishes the grid position for a readout", "[clock][grid][engine]")
{
    Engine engine;
    engine.prepare(48000.0, 480);
    CHECK(engine.grid_beat_position() == 0.0);
    OfflineRenderOptions options;
    options.channels = 1;
    options.blocks = BlockSizes::fixed(480);
    (void)pun::test::render_offline(engine, 48000 + 480, options); // the last block starts at 1 s
    CHECK(engine.grid_beat_position() == Catch::Approx(2.0).margin(1e-12));
}

TEST_CASE("the bar grid does not allocate or lock on the audio thread", "[clock][grid][engine][realtime][rt-guard]")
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
        options.blocks = BlockSizes::random(1, 256, 21);
        options.script = {
            {0, Command::make_set_tempo(999.0)},
            {10'000, Command::make_set_tempo(33.0)},
            {20'000, Command::make_transport(TransportAction::start)},
            {40'000, Command::make_set_tempo(140.0)},
        };
        (void)pun::test::render_offline(engine, 96'000, options);
        CHECK(log.total() == 0);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
