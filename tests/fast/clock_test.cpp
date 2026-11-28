// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"

#include <pun/engine/clock.hpp>
#include <pun/engine/engine.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <random>
#include <vector>

using pun::engine::Clock;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::InternalClock;
using pun::engine::TransportAction;
using pun::engine::TransportState;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;

namespace {

// Stands in for a host or external sync clock: starts at a position of its
// own, moves at its own rate, and refuses the engine's transport requests.
class FakeClock final : public Clock {
public:
    void prepare(double rate) override { sample_rate = rate; }

    void begin_block(std::uint32_t frames) noexcept override
    {
        ++blocks;
        last_block = frames;
        all_on_audio_thread = all_on_audio_thread && (pun::engine::is_audio_thread() ||
                                                      !pun::engine::audio_thread_guard_enabled);
    }

    [[nodiscard]] TransportState state() const noexcept override
    {
        TransportState s;
        s.sample_position = position;
        s.beat_position = static_cast<double>(position) / 1000.0;
        s.tempo_bpm = 133.0;
        s.beats_per_bar = 3;
        s.playing = true;
        return s;
    }

    // Its own bar grid: a beat every 500 frames, 3 beats to the bar.
    [[nodiscard]] pun::engine::GridState grid() const noexcept override
    {
        pun::engine::GridState g;
        g.beats_per_bar = 3;
        g.tempo_bpm = g.next_tempo_bpm = 133.0;
        g.next_beat = (grid_frame + 499) / 500;
        g.frames_to_next_beat = g.next_beat * 500 - grid_frame;
        g.beat_position = static_cast<double>(grid_frame) / 500.0;
        return g;
    }

    void advance(std::uint32_t frames) noexcept override
    {
        position += 2 * static_cast<std::int64_t>(frames); // runs at double speed
        grid_frame += frames;
        ++advances;
        if (allocate_in_advance) {
            // Deliberate real-time violation, to prove the engine's guard is live.
            volatile auto* leak = new int(1);
            delete leak;
        }
    }

    bool start() noexcept override { return false; }
    bool stop() noexcept override { return false; }
    bool set_tempo(double) noexcept override { return false; }

    double sample_rate = 0.0;
    std::int64_t position = 1'000'000;
    std::int64_t grid_frame = 0;
    int advances = 0;
    int blocks = 0;
    std::uint32_t last_block = 0;
    bool all_on_audio_thread = true;
    bool allocate_in_advance = false;
};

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

} // namespace

TEST_CASE("internal clock starts stopped at zero, 120 BPM, 4/4", "[clock]")
{
    InternalClock clock;
    clock.prepare(48000.0);
    const TransportState s = clock.state();
    CHECK(s.sample_position == 0);
    CHECK(s.beat_position == 0.0);
    CHECK(s.tempo_bpm == 120.0);
    CHECK(s.beats_per_bar == 4);
    CHECK_FALSE(s.playing);

    clock.advance(48000);
    CHECK(clock.state().sample_position == 0); // stopped: time does not move
}

TEST_CASE("internal clock turns sample position and tempo into beats and bars", "[clock]")
{
    for (double rate : {44100.0, 48000.0, 96000.0}) {
        INFO("rate " << rate);
        InternalClock clock;
        clock.prepare(rate);
        REQUIRE(clock.start());
        const auto one_second = static_cast<std::uint32_t>(rate);
        clock.advance(one_second); // 1 s at 120 BPM = 2 beats
        CHECK(clock.state().sample_position == one_second);
        CHECK(clock.state().beat_position == Catch::Approx(2.0).margin(1e-12));
        clock.advance(one_second);
        CHECK(clock.state().bar_position() == Catch::Approx(1.0).margin(1e-12)); // 4 beats = 1 bar

        REQUIRE(clock.set_tempo(60.0));
        clock.advance(one_second); // 1 more beat at 60 BPM
        CHECK(clock.state().beat_position == Catch::Approx(5.0).margin(1e-12));
        CHECK(clock.state().tempo_bpm == 60.0);
    }
}

TEST_CASE("internal clock start and stop: from bar 1 on a bar line, stopped at once", "[clock]")
{
    InternalClock clock;
    clock.prepare(48000.0);
    CHECK_FALSE(clock.stop()); // already stopped
    CHECK(clock.start());      // the next frame is bar 0's bar line: plays at once
    CHECK(clock.state().playing);
    CHECK_FALSE(clock.start());
    clock.advance(1000);
    CHECK(clock.stop());
    clock.advance(5000);
    CHECK(clock.state().sample_position == 1000); // held while stopped
    CHECK(clock.state().beat_position == Catch::Approx(1000.0 / 24000.0).margin(1e-12));
    CHECK(clock.start()); // mid-bar: armed until the next bar line (frame 96000)
    CHECK(clock.state().armed);
    clock.advance(96000 - 6000 + 24);
    CHECK(clock.state().playing);
    CHECK(clock.state().sample_position == 24); // from 0 again
}

TEST_CASE("internal clock beats do not depend on how time is split into blocks", "[clock]")
{
    InternalClock whole;
    InternalClock split;
    for (InternalClock* c : {&whole, &split}) {
        c->prepare(44100.0);
        c->start();
        c->set_tempo(123.456);
    }
    whole.advance(441000);
    std::mt19937 rng(5);
    std::uint32_t left = 441000;
    while (left > 0) {
        const std::uint32_t n = std::min(left, std::uniform_int_distribution<std::uint32_t>(1, 777)(rng));
        split.advance(n);
        left -= n;
    }
    CHECK(whole.state().beat_position == split.state().beat_position); // bit-identical
    CHECK(whole.state().sample_position == split.state().sample_position);
}

TEST_CASE("internal clock refuses tempos it cannot follow", "[clock]")
{
    InternalClock clock;
    clock.prepare(48000.0);
    CHECK_FALSE(clock.set_tempo(0.0));
    CHECK_FALSE(clock.set_tempo(-10.0));
    CHECK_FALSE(clock.set_tempo(1000.0));
    CHECK_FALSE(clock.set_tempo(std::numeric_limits<double>::quiet_NaN()));
    CHECK_FALSE(clock.set_tempo(std::numeric_limits<double>::infinity()));
    CHECK(clock.state().tempo_bpm == 120.0);
    CHECK(clock.set_tempo(InternalClock::min_tempo_bpm));
    CHECK(clock.set_tempo(InternalClock::max_tempo_bpm));
}

TEST_CASE("internal clock keeps beats and seconds across a sample-rate change", "[clock]")
{
    InternalClock clock;
    clock.prepare(48000.0);
    clock.start();
    clock.advance(48000 * 3); // 3 s = 6 beats
    clock.prepare(96000.0);
    CHECK(clock.state().sample_position == 96000 * 3);
    CHECK(clock.state().beat_position == Catch::Approx(6.0).margin(1e-12));
    CHECK(clock.state().playing);
    clock.advance(96000); // +1 s = +2 beats at the new rate
    CHECK(clock.state().beat_position == Catch::Approx(8.0).margin(1e-12));
}

TEST_CASE("transport commands move the engine's clock at their exact sample", "[clock][engine]")
{
    Engine engine;
    engine.prepare(48000.0, 128);
    std::vector<Event> events;
    OfflineRenderOptions options;
    options.channels = 1;
    options.events = &events;
    options.script = {
        {0, Command::make_transport(TransportAction::start)}, // on bar 0's bar line: at once
        {1000, Command::make_transport(TransportAction::stop)},
        {1100, Command::make_set_tempo(90.0)},
        {1280, Command::make_transport(TransportAction::start)}, // armed
    };
    (void)pun::test::render_offline(engine, 128 * 20, options);

    const auto changes = of_type(events, EventType::transport);
    REQUIRE(changes.size() == 4);
    CHECK(changes[0].sample_time == 0);
    CHECK(changes[0].payload.transport.playing);
    CHECK(changes[1].sample_time == 1000);
    CHECK_FALSE(changes[1].payload.transport.playing);
    CHECK(changes[2].sample_time == 1100);
    CHECK(changes[2].payload.transport.tempo_bpm == 90.0);
    CHECK(changes[3].sample_time == 1280);
    CHECK(changes[3].payload.transport.armed);
    CHECK_FALSE(changes[3].payload.transport.playing);

    const auto playheads = of_type(events, EventType::playhead);
    REQUIRE(playheads.size() == 20);
    CHECK(playheads[0].sample_time == 0);
    CHECK(playheads[0].payload.playhead.sample_position == 0);
    CHECK(playheads[1].sample_time == 128);
    CHECK(playheads[1].payload.playhead.sample_position == 128);
    CHECK(playheads[8].payload.playhead.sample_position == 1000); // stopped at 1000
    CHECK(playheads[11].payload.playhead.sample_position == 1000); // armed: held until the bar line
    CHECK(playheads[11].payload.playhead.beat_position == Catch::Approx(1000.0 / 24000.0).margin(1e-12));
}

TEST_CASE("engine tempo gives the expected beats at several sample rates", "[clock][engine]")
{
    for (double rate : {44100.0, 48000.0, 96000.0}) {
        INFO("rate " << rate);
        Engine engine;
        engine.prepare(rate, 256);
        std::vector<Event> events;
        OfflineRenderOptions options;
        options.channels = 1;
        options.blocks = BlockSizes::random(1, 256, 3);
        options.events = &events;
        options.script = {{0, Command::make_set_tempo(150.0)}, {0, Command::make_transport(TransportAction::start)}};
        (void)pun::test::render_seconds(engine, 2.0, options);
        const TransportState s = engine.clock().state();
        CHECK(s.sample_position == static_cast<std::int64_t>(2 * rate));
        CHECK(s.beat_position == Catch::Approx(5.0).margin(1e-9)); // 2 s at 150 BPM
        CHECK(s.bar_position() == Catch::Approx(1.25).margin(1e-9));
    }
}

TEST_CASE("an injected clock drives the transport position the engine reports", "[clock][engine][rt-guard]")
{
    FakeClock fake;
    EngineConfig config;
    config.clock = &fake;
    Engine engine(config);
    engine.prepare(44100.0, 64);
    CHECK(fake.sample_rate == 44100.0);
    CHECK(&engine.clock() == &fake);

    std::vector<Event> events;
    OfflineRenderOptions options;
    options.channels = 1;
    options.blocks = BlockSizes::fixed(64);
    options.events = &events;
    options.script = {{10, Command::make_transport(TransportAction::start)}, {20, Command::make_set_tempo(90.0)}};
    (void)pun::test::render_offline(engine, 640, options);

    CHECK(fake.blocks == 10);
    CHECK(fake.last_block == 64);
    CHECK(fake.all_on_audio_thread);
    CHECK(of_type(events, EventType::transport).empty()); // the fake clock refused both
    const auto playheads = of_type(events, EventType::playhead);
    REQUIRE(playheads.size() == 10);
    for (std::size_t i = 0; i < playheads.size(); ++i) {
        const auto expected = 1'000'000 + 2 * 64 * static_cast<std::int64_t>(i);
        CHECK(playheads[i].payload.playhead.sample_position == expected);
        CHECK(playheads[i].payload.playhead.beat_position == static_cast<double>(expected) / 1000.0);
        CHECK(playheads[i].sample_time == 64 * static_cast<std::int64_t>(i));
    }
    CHECK_FALSE(engine.internal_clock().state().playing); // the internal clock was not touched
    const auto beats = of_type(events, EventType::beat); // the injected clock's grid, not the internal one
    REQUIRE(beats.size() == 2);
    CHECK(beats[0].sample_time == 0);
    CHECK(beats[1].sample_time == 500);
    CHECK(beats[1].payload.beat.beats_per_bar == 3);
    CHECK(beats[1].payload.beat.beat == 1);
    CHECK(beats[1].payload.beat.tempo_bpm == 133.0f);
}

TEST_CASE("the engine's guard catches a violation inside render", "[clock][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        FakeClock fake;
        fake.allocate_in_advance = true;
        EngineConfig config;
        config.clock = &fake;
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(48000.0, 32);
        std::vector<float> out(32);
        float* channels[] = {out.data()};
        engine.render(channels, 1, 32);
        // One advance per piece of the block: its first frame is a grid beat.
        CHECK(fake.advances == 2);
        CHECK(log.allocations == fake.advances);
        CHECK(log.deallocations == fake.advances);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
