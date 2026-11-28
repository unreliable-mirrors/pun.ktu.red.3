// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Start/stop takes (issue #98, ADR 0121): REC keeps exactly what was played
// between two presses, at their frames; it stops by itself at the take limit
// (30 s), keeping what it has; KEEP N BARS is STOP with its length given.
// Offline, with a click track and a frame ramp on the inputs (as take_test):
// channel 1 carries the frame each sample was played at, so the take's first
// and last samples show where it was cut.

#include "support/realtime_stress.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/take.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::SoundSlot;
using pun::engine::TakeInfo;
using pun::engine::TakeResult;
using pun::engine::TrackSource;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 512;
constexpr std::int64_t limit = 30 * 48000; // the take limit, in frames

EngineConfig manual_config()
{
    EngineConfig config;
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false; // the feeder runs the copier after each block
    return config;
}

std::int64_t beat_frame(std::int64_t k, double bpm)
{
    return std::llround(static_cast<double>(k) * 60.0 * rate / bpm);
}
std::int64_t bar_frame(std::int64_t bar, double bpm) { return beat_frame(bar * 4, bpm); }

// Channel 0: a click (1.0 on a bar line, 0.5 on a beat); channel 1: the frame it was played at.
float click_and_ramp(std::uint32_t c, std::int64_t f, double bpm)
{
    if (c == 1) {
        return static_cast<float>(f);
    }
    if (f < 0) {
        return 0.0f;
    }
    const std::int64_t k = std::llround(static_cast<double>(f) * bpm / (60.0 * rate));
    if (beat_frame(k, bpm) != f) {
        return 0.0f;
    }
    return k % 4 == 0 ? 1.0f : 0.5f;
}

using Signal = std::function<float(std::uint32_t channel, std::int64_t played_frame)>;

struct Feeder {
    Engine& engine;
    Signal signal;
    std::int64_t latency = 0;
    std::int64_t now = 0;
    std::vector<Event> events;
    std::uint32_t k = 0;

    void run_to(std::int64_t end)
    {
        std::vector<float> in[2] = {std::vector<float>(block), std::vector<float>(block)};
        std::vector<float> l(block), r(block);
        while (now < end) {
            const std::uint32_t sizes[] = {block, 37, 256, 1, block, 500};
            const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(sizes[k++ % 6], end - now));
            for (std::uint32_t c = 0; c < 2; ++c) {
                for (std::uint32_t i = 0; i < n; ++i) {
                    in[c][i] = signal(c, now + i - latency);
                }
            }
            const float* inputs[] = {in[0].data(), in[1].data()};
            float* outputs[] = {l.data(), r.data()};
            engine.render(inputs, 2, outputs, 2, n);
            now += n;
            (void)engine.copy_takes();
            Event e{};
            while (engine.pop_event(e)) {
                events.push_back(e);
            }
        }
    }

    // A command due at engine frame `at` (> now): pushed one frame before, offset 1.
    void rec_at(std::size_t track, std::int64_t at, SoundSlot into = SoundSlot::a)
    {
        run_to(at - 1);
        REQUIRE(engine.push_command(
            Command::make_take_rec(static_cast<std::uint32_t>(track), 1, static_cast<std::uint8_t>(into))));
    }
    void keep_at(std::size_t track, std::uint32_t bars, std::int64_t at)
    {
        run_to(at - 1);
        REQUIRE(engine.push_command(
            Command::make_stop_take(static_cast<std::uint32_t>(track), 1, 0, static_cast<std::uint8_t>(bars))));
    }

    [[nodiscard]] std::vector<Event> of(EventType type) const
    {
        std::vector<Event> out;
        for (const Event& e : events) {
            if (e.type == type) {
                out.push_back(e);
            }
        }
        return out;
    }
};

Feeder feeder(Engine& engine, double bpm = 120.0)
{
    return Feeder{engine, [bpm](std::uint32_t c, std::int64_t f) { return click_and_ramp(c, f, bpm); }};
}

} // namespace

TEST_CASE("take rec: REC keeps exactly what was played between the two presses, to the frame", "[take][engine]")
{
    const std::int64_t latency = GENERATE(0, 64);
    const std::int64_t start = GENERATE(std::int64_t{70001}, std::int64_t{96000}); // mid beat, on a bar line
    CAPTURE(latency, start);
    Engine engine(manual_config());
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
    engine.set_input_latency(latency);
    Feeder feed = feeder(engine);
    feed.latency = latency;
    const std::int64_t stop = start + 123457; // 2.57 s: free length, not on a beat
    feed.rec_at(0, start);
    feed.rec_at(0, stop);
    feed.run_to(stop + latency + 2 * block);

    const TakeInfo take = engine.last_take(0);
    REQUIRE(take.taken);
    REQUIRE(take.result == TakeResult::kept);
    CHECK(take.at_press);
    CHECK(take.bars == 0);
    CHECK(take.start == start);
    CHECK(take.end == stop);
    CHECK(take.frames == stop - start);
    CHECK(take.padded_frames == 0);
    CHECK(take.into == SoundSlot::a);
    REQUIRE(take.sound != nullptr);
    REQUIRE(take.sound->frames() == stop - start);
    // What was played at the first press's frame, up to the frame before the second's.
    CHECK(take.sound->channel(1)[0] == static_cast<float>(start));
    CHECK(take.sound->channel(1)[take.sound->frames() - 1] == static_cast<float>(stop - 1));
    // Its shape: the take as is, its length in bars at the tempo.
    CHECK(take.shape.bars == Catch::Approx(static_cast<double>(stop - start) / 96000.0));

    // REC started and stopped at the presses' frames; then the take.
    const auto rec = feed.of(EventType::take_rec);
    REQUIRE(rec.size() == 2);
    CHECK(rec[0].sample_time == start);
    CHECK(rec[0].payload.take_rec.recording);
    CHECK(rec[1].sample_time == stop);
    CHECK_FALSE(rec[1].payload.take_rec.recording);
    CHECK_FALSE(rec[1].payload.take_rec.capped);
    const auto kept = feed.of(EventType::take);
    REQUIRE(kept.size() == 1);
    CHECK(kept[0].payload.take.result == TakeResult::kept);
    CHECK(kept[0].payload.take.bars == 0);
    CHECK(kept[0].payload.take.frames == static_cast<std::uint32_t>(stop - start));
    // Nothing armed: REC is not STOP.
    CHECK(feed.of(EventType::take_armed).empty());
}

TEST_CASE("take rec: REC into B; REC on silence or without a source keeps nothing; a source change loses it",
          "[take][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
    REQUIRE(engine.set_track_source(2, TrackSource::stereo(0)));
    Feeder feed = feeder(engine);
    // Into B: the press that started it says where.
    feed.rec_at(0, 10000, SoundSlot::b);
    feed.rec_at(0, 30000);
    feed.run_to(31000 + block);
    CHECK(engine.last_take(0).result == TakeResult::kept);
    CHECK(engine.last_take(0).into == SoundSlot::b);

    // No source.
    feed.rec_at(1, feed.now + 10);
    feed.rec_at(1, feed.now + 1000);
    feed.run_to(feed.now + block);
    CHECK(engine.last_take(1).result == TakeResult::nothing_to_keep);
    CHECK(feed.of(EventType::take).back().payload.take.result == TakeResult::nothing_to_keep);

    // The source changes while REC runs: lost.
    feed.rec_at(2, feed.now + 10);
    feed.run_to(feed.now + 4000);
    REQUIRE(engine.set_track_source(2, TrackSource::mono(1)));
    feed.run_to(feed.now + block);
    feed.rec_at(2, feed.now + 1000);
    feed.run_to(feed.now + block);
    const auto takes = feed.of(EventType::take);
    CHECK(takes.back().payload.take.track == 2);
    CHECK(takes.back().payload.take.result == TakeResult::lost);
}

TEST_CASE("take rec: REC stops by itself at 30 s, keeping all of it; a press just after does nothing",
          "[take][engine]")
{
    const std::int64_t latency = GENERATE(0, 64);
    CAPTURE(latency);
    Engine engine(manual_config());
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
    engine.set_input_latency(latency);
    Feeder feed = feeder(engine);
    feed.latency = latency;
    const std::int64_t start = 54321;
    feed.rec_at(0, start);
    feed.run_to(start + limit + latency + 3 * block);

    // Stopped at the limit, before the ring overwrote its start: all 30 s kept.
    const TakeInfo take = engine.last_take(0);
    REQUIRE(take.taken);
    REQUIRE(take.result == TakeResult::kept);
    CHECK(take.start == start);
    CHECK(take.end == start + limit);
    CHECK(take.frames == limit);
    CHECK(take.padded_frames == 0);
    REQUIRE(take.sound != nullptr);
    CHECK(take.sound->channel(1)[0] == static_cast<float>(start));
    CHECK(take.sound->channel(1)[limit - 1] == static_cast<float>(start + limit - 1));
    const auto rec = feed.of(EventType::take_rec);
    REQUIRE(rec.size() == 2);
    CHECK(rec[1].sample_time == start + limit);
    CHECK_FALSE(rec[1].payload.take_rec.recording);
    CHECK(rec[1].payload.take_rec.capped);

    // A press a moment after the cap was meant to stop it: nothing starts.
    feed.rec_at(0, start + limit + 10000);
    feed.run_to(feed.now + block);
    CHECK(feed.of(EventType::take_rec).size() == 2);
    // Later, a press starts a new take.
    feed.rec_at(0, start + limit + 48000);
    feed.rec_at(0, start + limit + 60000);
    feed.run_to(feed.now + block);
    CHECK(feed.of(EventType::take_rec).size() == 4);
    CHECK(engine.last_take(0).frames == 12000);
    CHECK(feed.of(EventType::take).size() == 2);
}

TEST_CASE("take rec: KEEP N BARS keeps the last N bars as STOP did; a second press keeps at once",
          "[take][engine]")
{
    const double bpm = GENERATE(120.0, 133.7);
    const std::uint32_t bars = GENERATE(1u, 2u, 4u);
    CAPTURE(bpm, bars);
    Engine engine(manual_config());
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
    REQUIRE(engine.push_command(Command::make_set_tempo(bpm)));
    REQUIRE(engine.set_take_length(0, 8).fits); // the track's own length is not used
    Feeder feed = feeder(engine, bpm);
    const std::int64_t bar = 6;
    const std::int64_t press = beat_frame((bar - 1) * 4 + 1, bpm) + 100;
    feed.keep_at(0, bars, press);
    feed.run_to(bar_frame(bar, bpm) + 2 * block);

    TakeInfo take = engine.last_take(0);
    REQUIRE(take.result == TakeResult::kept);
    CHECK_FALSE(take.at_press);
    CHECK(take.bars == bars);
    CHECK(take.start == bar_frame(bar - bars, bpm));
    CHECK(take.end == bar_frame(bar, bpm));
    CHECK(take.sound->channel(1)[0] == static_cast<float>(bar_frame(bar - bars, bpm)));
    const auto armed = feed.of(EventType::take_armed);
    REQUIRE(armed.size() == 4);
    CHECK(armed[0].payload.take_armed.bars == bars);
    CHECK(armed[0].payload.take_armed.beats_left == 3);

    // Armed again; a second press keeps at once, cut there, with that press's length.
    const std::int64_t first = beat_frame((bar + 1) * 4 + 1, bpm) + 7;
    const std::int64_t second = beat_frame((bar + 1) * 4 + 2, bpm) + 999;
    feed.keep_at(0, 4, first);
    feed.keep_at(0, 1, second);
    feed.run_to(second + 2 * block);
    take = engine.last_take(0);
    REQUIRE(take.result == TakeResult::kept);
    CHECK(take.at_press);
    CHECK(take.bars == 1);
    CHECK(take.end == second);
    CHECK(take.end - take.start == bar_frame(bar + 1, bpm) - bar_frame(bar, bpm));
    feed.run_to(bar_frame(bar + 3, bpm));
    CHECK(feed.of(EventType::take).size() == 2);
}

TEST_CASE("take rec: REC and KEEP side by side: a KEEP while REC runs, and REC then KEEP", "[take][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
    Feeder feed = feeder(engine);
    // REC from bar 2 + 1000; KEEP 1 pressed in bar 3 keeps bar 3 at bar 4's line; REC stops in bar 5.
    const std::int64_t rec_start = bar_frame(2, 120.0) + 1000;
    const std::int64_t rec_stop = bar_frame(5, 120.0) + 5555;
    feed.rec_at(0, rec_start);
    feed.keep_at(0, 1, bar_frame(3, 120.0) + 20000);
    feed.rec_at(0, rec_stop);
    feed.run_to(rec_stop + 2 * block);
    auto takes = feed.of(EventType::take);
    REQUIRE(takes.size() == 2);
    CHECK(takes[0].payload.take.result == TakeResult::kept);
    CHECK(takes[0].payload.take.bars == 1);
    CHECK(takes[0].sample_time == bar_frame(4, 120.0));
    CHECK(takes[0].payload.take.frames == 96000u);
    CHECK(takes[1].payload.take.result == TakeResult::kept);
    CHECK(takes[1].payload.take.bars == 0);
    CHECK(takes[1].sample_time == rec_stop);
    CHECK(takes[1].payload.take.frames == static_cast<std::uint32_t>(rec_stop - rec_start));
    CHECK(engine.last_take(0).start == rec_start);

    // Then KEEP 2: the last 2 bars, the REC take's time included (always listening).
    feed.keep_at(0, 2, bar_frame(6, 120.0) + 300);
    feed.run_to(bar_frame(7, 120.0) + 2 * block);
    takes = feed.of(EventType::take);
    REQUIRE(takes.size() == 3);
    const TakeInfo take = engine.last_take(0);
    CHECK(take.bars == 2);
    CHECK(take.start == bar_frame(5, 120.0));
    CHECK(take.end == bar_frame(7, 120.0));
}

TEST_CASE("take rec: a deleted track's REC ends with nothing kept", "[take][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
    Feeder feed = feeder(engine);
    feed.rec_at(0, 5000);
    feed.run_to(9000);
    REQUIRE(engine.clear_track_sound(0));
    feed.run_to(9000 + 4 * block);
    const auto rec = feed.of(EventType::take_rec);
    REQUIRE(rec.size() == 2);
    CHECK_FALSE(rec[1].payload.take_rec.recording);
    // The next press starts a new take.
    feed.rec_at(0, feed.now + 100);
    feed.run_to(feed.now + block);
    CHECK(feed.of(EventType::take_rec).size() == 3);
    CHECK(feed.of(EventType::take).empty());
}

TEST_CASE("take rec: REC start, stop, the cap and KEEP don't allocate or lock on the audio thread",
          "[take][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
        REQUIRE(engine.set_track_monitor(0, true)); // the master hears the input
        REQUIRE(engine.set_track_source(1, TrackSource::master()));
        REQUIRE(engine.set_track_source(2, TrackSource::mono(0)));
        engine.set_input_latency(64);
        Feeder feed = feeder(engine);
        feed.rec_at(0, 1000);                           // REC, then the cap
        feed.rec_at(1, 3000, SoundSlot::b);             // REC into B, stopped by a press
        feed.rec_at(5, 4000);                           // no source
        feed.rec_at(5, 9000);
        feed.keep_at(2, 2, bar_frame(1, 120.0) + 100);  // KEEP 2 while REC runs
        feed.rec_at(1, bar_frame(2, 120.0) + 77);
        feed.run_to(1000 + limit + 3 * block);
        CHECK(log.total() == 0);
        CHECK(engine.last_take(0).result == TakeResult::kept);
        CHECK(engine.last_take(0).frames == limit);
        CHECK(engine.last_take(1).result == TakeResult::kept);
        CHECK(engine.last_take(2).result == TakeResult::kept);
        CHECK(engine.last_take(5).result == TakeResult::nothing_to_keep);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
