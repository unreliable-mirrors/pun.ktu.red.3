// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// STOP keeps the take (issue #14, ADR 0021, 0009): offline, with a click
// track and a frame ramp fed through render()'s inputs. Input channel 0 is
// the click (1.0 on a bar line, 0.5 on another beat, 0 elsewhere); channel 1
// is a ramp carrying the frame number it was played at (exact in a float up
// to 2^24), so the take's first and last frames show exactly where it was
// cut.

#include "support/live_note.hpp"
#include "support/realtime_stress.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/engine/take.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::TakeInfo;
using pun::engine::TakeResult;
using pun::engine::TrackSource;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 512;

EngineConfig manual_config()
{
    EngineConfig config;
    config.sound_shaper.background = false; // shaping and key detection only when the test asks
    config.key_analyzer.background = false;
    config.take_copier_background = false; // the feeder runs the copier after each block
    return config;
}

// The grid's beat k at a constant tempo from frame 0 (ADR 0036).
std::int64_t beat_frame(std::int64_t k, double bpm)
{
    return std::llround(static_cast<double>(k) * 60.0 * rate / bpm);
}
std::int64_t bar_frame(std::int64_t bar, double bpm) { return beat_frame(bar * 4, bpm); }

// What was played at frame f, on input channel c: a click at `bpm` and the ramp.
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

// Renders engine frames [start, start + frames) with `signal` on two input
// channels, arriving `latency` frames after it was played, in blocks of
// varying size; runs the take copier after each block (an offline render
// outruns real time) and collects the events.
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

    // Pushes STOP on `track` so it is due at engine frame `at` (> now).
    void stop_at(std::size_t track, std::int64_t at)
    {
        run_to(at - 1);
        REQUIRE(engine.push_command(Command::make_stop_take(static_cast<std::uint32_t>(track), 1)));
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

void set_tempo_now(Engine& engine, double bpm) { REQUIRE(engine.push_command(Command::make_set_tempo(bpm))); }

} // namespace

TEST_CASE("take: STOP keeps the last N bars, cut on the bar lines to the frame", "[take][engine]")
{
    const double bpm = GENERATE(120.0, 97.0, 133.7, 175.0);
    const std::uint32_t bars = GENERATE(1u, 2u, 4u, 8u);
    CAPTURE(bpm, bars);
    Engine engine(manual_config());
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
    set_tempo_now(engine, bpm); // due at frame 0: the grid starts at this tempo
    REQUIRE(engine.set_take_length(0, bars).fits);
    REQUIRE(engine.take_length(0) == bars);

    Feeder feed{engine, [bpm](std::uint32_t c, std::int64_t f) { return click_and_ramp(c, f, bpm); }};
    // STOP in beat 1 of bar `bars + 1` (0-based): three boundaries to the bar line.
    const std::int64_t bar = bars + 2; // the bar line it keeps at
    const std::int64_t press = beat_frame((bar - 1) * 4 + 1, bpm) + 100;
    feed.stop_at(0, press);
    feed.run_to(bar_frame(bar, bpm) + 2 * block);

    const TakeInfo take = engine.last_take(0);
    REQUIRE(take.taken);
    REQUIRE(take.result == TakeResult::kept);
    CHECK_FALSE(take.at_press);
    CHECK(take.bars == bars);
    CHECK(take.start == bar_frame(bar - bars, bpm));
    CHECK(take.end == bar_frame(bar, bpm));
    CHECK(take.padded_frames == 0);
    REQUIRE(take.sound != nullptr);
    REQUIRE(take.sound->channel_count() == 2);
    REQUIRE(take.sound->frames() == take.end - take.start);
    // The first frame is the bar line's click; the last is the frame before the next bar line.
    CHECK(take.sound->channel(0)[0] == 1.0f);
    CHECK(take.sound->channel(1)[0] == static_cast<float>(bar_frame(bar - bars, bpm)));
    CHECK(take.sound->channel(1)[take.sound->frames() - 1] == static_cast<float>(bar_frame(bar, bpm) - 1));
    // Every beat of the take is in it, at its frame.
    int clicks = 0;
    for (std::int64_t i = 0; i < take.sound->frames(); ++i) {
        clicks += take.sound->channel(0)[i] > 0.0f ? 1 : 0;
    }
    CHECK(clicks == static_cast<int>(bars * 4));

    // Armed, counted down beat by beat, disarmed at the bar line.
    const auto armed = feed.of(EventType::take_armed);
    REQUIRE(armed.size() == 4);
    CHECK(armed[0].sample_time == press);
    CHECK(armed[0].payload.take_armed.armed);
    CHECK(armed[0].payload.take_armed.beats_left == 3);
    CHECK(armed[0].payload.take_armed.bars == bars);
    CHECK(armed[1].sample_time == beat_frame((bar - 1) * 4 + 2, bpm));
    CHECK(armed[1].payload.take_armed.beats_left == 2);
    CHECK(armed[2].sample_time == beat_frame((bar - 1) * 4 + 3, bpm));
    CHECK(armed[2].payload.take_armed.beats_left == 1);
    CHECK(armed[3].sample_time == bar_frame(bar, bpm));
    CHECK_FALSE(armed[3].payload.take_armed.armed);
    CHECK(armed[3].payload.take_armed.beats_left == 0);
    const auto kept = feed.of(EventType::take);
    REQUIRE(kept.size() == 1);
    CHECK(kept[0].payload.take.result == TakeResult::kept);
    CHECK(kept[0].payload.take.bars == bars);
    CHECK(kept[0].payload.take.frames == static_cast<std::uint32_t>(take.end - take.start));
    CHECK(kept[0].sample_time == take.end);
}

TEST_CASE("take: STOP again while armed keeps at once, cut at the press", "[take][engine]")
{
    const double bpm = GENERATE(120.0, 111.0);
    CAPTURE(bpm);
    Engine engine(manual_config());
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
    set_tempo_now(engine, bpm);
    Feeder feed{engine, [bpm](std::uint32_t c, std::int64_t f) { return click_and_ramp(c, f, bpm); }};
    const std::int64_t first = beat_frame(6 * 4 + 1, bpm) + 333;
    const std::int64_t second = beat_frame(6 * 4 + 2, bpm) + 4321; // before the bar line
    feed.stop_at(0, first);
    feed.stop_at(0, second);
    feed.run_to(second + 3 * block);

    const TakeInfo take = engine.last_take(0);
    REQUIRE(take.result == TakeResult::kept);
    CHECK(take.at_press);
    CHECK(take.bars == 4);
    CHECK(take.end == second);
    // 4 bars long: the length of the last 4 whole bars.
    CHECK(take.end - take.start == bar_frame(6, bpm) - bar_frame(2, bpm));
    REQUIRE(take.sound != nullptr);
    CHECK(take.sound->channel(1)[take.sound->frames() - 1] == static_cast<float>(second - 1));
    CHECK(take.sound->channel(1)[0] == static_cast<float>(take.start));
    const auto armed = feed.of(EventType::take_armed);
    REQUIRE_FALSE(armed.empty());
    CHECK(armed.back().sample_time == second);
    CHECK_FALSE(armed.back().payload.take_armed.armed);
    // Nothing more at the bar line.
    feed.run_to(bar_frame(8, bpm) + block);
    CHECK(feed.of(EventType::take).size() == 1);
}

TEST_CASE("take: silence keeps nothing and says so", "[take][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::mono(0)));
    REQUIRE(engine.set_take_length(0, 1).fits);
    Feeder feed{engine, [](std::uint32_t, std::int64_t) { return 0.0005f; }}; // -66 dBFS hum
    feed.stop_at(0, bar_frame(2, 120.0) + 1000);
    feed.run_to(bar_frame(3, 120.0) + block);
    const TakeInfo take = engine.last_take(0);
    REQUIRE(take.taken);
    CHECK(take.result == TakeResult::nothing_to_keep);
    CHECK(take.sound == nullptr);
    const auto results = feed.of(EventType::take);
    REQUIRE(results.size() == 1);
    CHECK(results[0].payload.take.result == TakeResult::nothing_to_keep);
    CHECK_FALSE(engine.shape_status().shaping); // the zone was not given a sound
    // It keeps listening.
    CHECK(engine.track_status(0).buffer->written() == feed.now);

    // STOP on a track without a live source: nothing to keep either.
    feed.stop_at(1, feed.now + 10);
    feed.stop_at(1, feed.now + 10); // the second press keeps at once
    feed.run_to(feed.now + block);
    const auto none = feed.of(EventType::take);
    REQUIRE(none.size() == 2);
    CHECK(none[1].payload.take.track == 1);
    CHECK(none[1].payload.take.result == TakeResult::nothing_to_keep);
}

TEST_CASE("take: a buffer not full yet is padded with silence at the start", "[take][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    Feeder feed{engine, [](std::uint32_t c, std::int64_t f) { return click_and_ramp(c, f, 120.0); }};
    feed.run_to(bar_frame(5, 120.0) + 12345); // the source is set mid bar 5
    const std::int64_t source_set = feed.now;
    REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
    feed.stop_at(0, bar_frame(6, 120.0) + 500);
    feed.run_to(bar_frame(7, 120.0) + block);

    const TakeInfo take = engine.last_take(0);
    REQUIRE(take.result == TakeResult::kept);
    CHECK(take.start == bar_frame(3, 120.0));
    CHECK(take.end == bar_frame(7, 120.0));
    REQUIRE(take.sound->frames() == 4 * 96000); // 4 bars, padded
    CHECK(take.padded_frames == source_set - bar_frame(3, 120.0));
    const auto* ramp = take.sound->channel(1);
    for (std::int64_t i = 0; i < take.padded_frames; i += 997) {
        REQUIRE(ramp[i] == 0.0f);
    }
    CHECK(ramp[take.padded_frames - 1] == 0.0f);
    CHECK(ramp[take.padded_frames] == static_cast<float>(source_set));
    CHECK(ramp[take.sound->frames() - 1] == static_cast<float>(bar_frame(7, 120.0) - 1));
    const auto results = feed.of(EventType::take);
    REQUIRE(results.size() == 1);
    CHECK(results[0].payload.take.padded_frames == static_cast<std::uint32_t>(take.padded_frames));
}

TEST_CASE("take: lengths that don't fit are refused with the reason; fallback and return", "[take][engine]")
{
    using pun::engine::check_take_length;
    const auto c = check_take_length(8, 60.0, 4, 30.0);
    CHECK_FALSE(c.fits);
    CHECK(c.reason() == "8 BARS = 32.00 S > 30.00 S BUFFER");
    CHECK(check_take_length(8, 64.0, 4, 30.0).fits); // exactly 30 s
    CHECK(check_take_length(4, 60.0, 4, 30.0).fits);
    CHECK_FALSE(check_take_length(3, 120.0, 4, 30.0).fits);
    CHECK(pun::engine::fitting_take_bars(8, 60.0, 4, 30.0) == 4);
    CHECK(pun::engine::fitting_take_bars(8, 10.0, 4, 30.0) == 1);
    CHECK(pun::engine::fitting_take_bars(2, 200.0, 4, 30.0) == 2);

    Engine engine(manual_config());
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
    CHECK(engine.take_length(0) == 4); // the default
    Feeder feed{engine, [](std::uint32_t ch, std::int64_t f) { return ch == 1 ? static_cast<float>(f) : 0.5f; }};

    set_tempo_now(engine, 60.0);
    feed.run_to(2 * block); // tempo_bpm() shows it from the next block
    const auto refused = engine.set_take_length(0, 8);
    CHECK_FALSE(refused.fits);
    CHECK(refused.reason() == "8 BARS = 32.00 S > 30.00 S BUFFER");
    CHECK(engine.take_length(0) == 4); // unchanged

    set_tempo_now(engine, 120.0);
    feed.run_to(feed.now + 2 * block);
    REQUIRE(engine.set_take_length(0, 8).fits);
    CHECK(engine.effective_take_length(0) == 8);

    // The tempo drops: 8 bars no longer fit, STOP keeps 4, the choice stays 8.
    set_tempo_now(engine, 60.0);
    feed.run_to(feed.now + 9 * 4 * 48000); // 9 bars at 60
    CHECK(engine.take_length(0) == 8);
    CHECK(engine.effective_take_length(0) == 4);
    feed.stop_at(0, feed.now + 100);
    feed.run_to(feed.now + 5 * 4 * 48000);
    TakeInfo take = engine.last_take(0);
    REQUIRE(take.result == TakeResult::kept);
    CHECK(take.bars == 4);
    CHECK(take.end - take.start == 4 * 4 * 48000); // 16 s
    auto armed = feed.of(EventType::take_armed);
    REQUIRE_FALSE(armed.empty());
    CHECK(armed.front().payload.take_armed.bars == 4);

    // The tempo returns: 8 again.
    set_tempo_now(engine, 120.0);
    feed.run_to(feed.now + 10 * 96000); // the tempo lands at the next beat: 8 whole bars at 120 and more
    CHECK(engine.effective_take_length(0) == 8);
    feed.events.clear();
    feed.stop_at(0, feed.now + 100);
    feed.run_to(feed.now + 2 * 96000);
    take = engine.last_take(0);
    REQUIRE(take.result == TakeResult::kept);
    CHECK(take.bars == 8);
    CHECK(take.end - take.start == 8 * 96000); // 16 s
}

TEST_CASE("take: input takes are shifted by the input latency, master takes are not", "[take][engine]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
    REQUIRE(engine.set_track_monitor(0, true)); // so the master carries the input too
    REQUIRE(engine.set_track_source(1, TrackSource::master()));
    REQUIRE(engine.set_take_length(0, 2).fits);
    REQUIRE(engine.set_take_length(1, 2).fits);
    constexpr std::int64_t latency = 437;
    Feeder feed{engine, [](std::uint32_t c, std::int64_t f) { return click_and_ramp(c, f, 120.0); }, latency};

    SECTION("known latency")
    {
        engine.set_input_latency(latency);
        feed.stop_at(0, bar_frame(3, 120.0) + 10);
        feed.stop_at(1, bar_frame(3, 120.0) + 20);
        feed.run_to(bar_frame(4, 120.0) + latency + 2 * block);
        const TakeInfo in = engine.last_take(0);
        REQUIRE(in.result == TakeResult::kept);
        CHECK(in.latency_known);
        CHECK(in.latency_frames == latency);
        CHECK(in.sound->channel(0)[0] == 1.0f); // the bar line's click, as played
        CHECK(in.sound->channel(1)[0] == static_cast<float>(bar_frame(2, 120.0)));
        CHECK(in.sound->channel(1)[in.sound->frames() - 1] == static_cast<float>(bar_frame(4, 120.0) - 1));
        const TakeInfo master = engine.last_take(1);
        REQUIRE(master.result == TakeResult::kept);
        CHECK(master.latency_frames == 0);
        CHECK(master.sound->channel(1)[0] == static_cast<float>(bar_frame(2, 120.0) - latency));
    }
    SECTION("unknown latency: 0, and the take says so")
    {
        engine.set_input_latency(-1);
        feed.stop_at(0, bar_frame(3, 120.0) + 10);
        feed.run_to(bar_frame(4, 120.0) + 2 * block);
        const TakeInfo in = engine.last_take(0);
        REQUIRE(in.result == TakeResult::kept);
        CHECK_FALSE(in.latency_known);
        CHECK(in.latency_frames == 0);
        CHECK(in.sound->channel(1)[0] == static_cast<float>(bar_frame(2, 120.0) - latency));
    }
}

TEST_CASE("take: master takes are shifted back by the engine's output latency (the limiter, issue #51)",
          "[take][engine][master]")
{
    Engine engine(manual_config()); // LIMIT on, the default: MAIN is late by its lookahead and True Peak delay
    engine.prepare(rate, block);
    REQUIRE(engine.output_latency() > 0);
    REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
    REQUIRE(engine.set_track_monitor(0, true)); // the master carries the input
    REQUIRE(engine.set_track_source(1, TrackSource::master()));
    REQUIRE(engine.set_take_length(1, 2).fits);
    // A quiet saw (under the ceiling: the limiter only delays it).
    const auto quiet = [](std::uint32_t, std::int64_t f) {
        return static_cast<float>(((f % 1000) + 1000) % 1000) * 0.0005f;
    };
    Feeder feed{engine, quiet};
    feed.stop_at(1, bar_frame(3, 120.0) + 20);
    feed.run_to(bar_frame(4, 120.0) + 2 * block + 512);
    const TakeInfo master = engine.last_take(1);
    REQUIRE(master.result == TakeResult::kept);
    CHECK(master.latency_frames == static_cast<std::int64_t>(engine.output_latency()));
    bool same = true;
    for (std::int64_t i = 0; i < master.frames; ++i) {
        same = same && master.sound->channel(0)[static_cast<std::size_t>(i)] == quiet(0, master.start + i);
    }
    CHECK(same); // as played, bit for bit
}

TEST_CASE("take: the take becomes the zone's sound, as is, then its key is detected", "[take][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::mono(0)));
    REQUIRE(engine.set_take_length(0, 1).fits);
    // A 220 Hz tone (A3, note 57).
    Feeder feed{engine, [](std::uint32_t, std::int64_t f) {
                    return 0.5f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 220.0 * static_cast<double>(f) / rate));
                }};
    feed.stop_at(0, bar_frame(1, 120.0) + 5000);
    feed.run_to(bar_frame(2, 120.0) + block);
    const TakeInfo take = engine.last_take(0);
    REQUIRE(take.result == TakeResult::kept);
    CHECK(engine.playing_sound() == take.sound);
    const auto shape = engine.shape_status();
    CHECK(shape.shaping);
    CHECK(shape.up_to_date);
    CHECK(shape.requested.as_is); // its length is exactly its bars
    CHECK(shape.requested.bars == Catch::Approx(1.0).margin(1e-9));
    CHECK(take.shape.mode == pun::engine::TimeMode::speed); // ADR 0148: SPEED 1x
    CHECK(take.shape.speed == 1.0);
    CHECK(take.shape.tempo_bpm == 120.0);
    CHECK(engine.key_status().analyzing);
    REQUIRE(engine.analyze_key_next());
    const auto key = engine.key_status();
    CHECK(key.keyed);
    CHECK(key.detected);
    CHECK(key.root_note == 57);
}

TEST_CASE("take: a played note in room noise, kept through SOUND IN, lands as its detected root (issue #161)",
          "[take][engine]")
{
    // As the app runs it: shaping and key analysis on the engine's own
    // threads. A plucked E2 half a beat into the bar, dying into the room
    // noise for the rest of it: the old detector called this unknown.
    EngineConfig config;
    config.take_copier_background = false; // the feeder runs the copier after each block
    Engine engine(config);
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::mono(0)));
    REQUIRE(engine.set_take_length(0, 1).fits);
    pun::test::LiveNote n;
    n.note = 52.0;
    n.seconds = 4.5;
    n.start_seconds = 2.25; // the take is the bar the STOP lands in: 2..4 s
    n.decay_seconds = 0.25;
    n.inharmonicity = 0.0005;
    n.peak = 0.3;
    n.noise_dbfs = -50.0;
    const std::vector<float> played = pun::test::live_note(rate, n);
    Feeder feed{engine, [&played](std::uint32_t, std::int64_t f) {
                    return f >= 0 && f < static_cast<std::int64_t>(played.size()) ? played[static_cast<std::size_t>(f)] : 0.0f;
                }};
    feed.stop_at(0, bar_frame(1, 120.0) + 5000);
    feed.run_to(bar_frame(2, 120.0) + block);
    const TakeInfo take = engine.last_take(0);
    REQUIRE(take.result == TakeResult::kept);
    REQUIRE(engine.wait_for_shape(std::chrono::seconds(10)));
    REQUIRE(engine.wait_for_key(std::chrono::seconds(10)));
    const auto key = engine.key_status();
    CHECK(key.keyed);
    CHECK(key.detected);
    CHECK_FALSE(key.analyzing);
    CHECK(key.origin == pun::engine::RootOrigin::detected);
    CHECK(key.root_note == 52);
    // The key event the app's readout folds (ROOT E2 ... (DETECTED)).
    Event e{};
    while (engine.pop_event(e)) {
        feed.events.push_back(e);
    }
    const auto keys = feed.of(EventType::key);
    REQUIRE_FALSE(keys.empty());
    CHECK(keys.back().payload.key.origin == pun::engine::RootOrigin::detected);
    CHECK(keys.back().payload.key.detected);
    CHECK(keys.back().payload.key.root_note == 52);
}

TEST_CASE("take: a take is SPEED 1x, as is; a trim keeps speed 1 and the pitch", "[take][engine]")
{
    // ADR 0148: a trim changes the duration, never the speed or the pitch.
    const std::vector<float> v(96000, 0.25f); // 1 bar at 120 BPM
    const auto sound = pun::engine::Sample::make_mono(rate, v);
    auto shape = pun::engine::take_shape(sound->frames(), rate, 120.0, 4);
    CHECK(shape.mode == pun::engine::TimeMode::speed);
    CHECK(shape.speed == 1.0);
    CHECK(shape.tempo_bpm == 120.0);
    CHECK(shape.beats_per_bar == 4u);
    CHECK(shape.bars == Catch::Approx(1.0).margin(1e-12));
    auto r = pun::engine::read_shape(*sound, shape);
    CHECK(r.as_is);
    CHECK(r.speed == 1.0);
    // Trimmed to its last 3 beats: 3/4 bar long, speed 1, pitch +0.00 ST.
    shape.start = 24000;
    r = pun::engine::read_shape(*sound, shape);
    CHECK_FALSE(r.as_is);
    CHECK(r.speed == 1.0);
    CHECK(r.semitones == 0.0);
    CHECK(r.seconds == Catch::Approx(1.5).margin(1e-12));
    CHECK(r.bars == Catch::Approx(0.75).margin(1e-12));
}

TEST_CASE("take: all 16 tracks listen and keep their takes; only live tracks hold a buffer", "[take][engine][track]")
{
    // Issue #28 (ADR 0052): 16 tracks by default, each able to keep a take.
    Engine engine(manual_config());
    REQUIRE(engine.track_count() == 16);
    engine.prepare(rate, block);
    // Memory grows only for tracks with a live source.
    REQUIRE(engine.set_track_source(15, TrackSource::stereo(0)));
    for (std::size_t t = 0; t < 15; ++t) {
        CHECK(engine.track_status(t).buffer == nullptr);
    }
    REQUIRE(engine.track_status(15).buffer != nullptr);
    for (std::size_t t = 0; t < 16; ++t) {
        REQUIRE(engine.set_track_source(t, TrackSource::stereo(0)));
        REQUIRE(engine.set_take_length(t, 1).fits);
    }
    Feeder feed{engine, [](std::uint32_t c, std::int64_t f) { return click_and_ramp(c, f, 120.0); }};
    const std::int64_t press = bar_frame(1, 120.0) + 100;
    for (std::size_t t = 0; t < 16; ++t) {
        feed.stop_at(t, press);
    }
    feed.run_to(bar_frame(2, 120.0) + 2 * block);

    std::vector<bool> seen(16, false);
    for (const Event& e : feed.of(EventType::take)) {
        REQUIRE(e.payload.take.track < 16);
        CHECK(e.payload.take.result == TakeResult::kept);
        seen[e.payload.take.track] = true;
    }
    for (std::size_t t = 0; t < 16; ++t) {
        CAPTURE(t);
        CHECK(seen[t]);
        const TakeInfo take = engine.last_take(t);
        REQUIRE(take.result == TakeResult::kept);
        CHECK(take.start == bar_frame(1, 120.0));
        CHECK(take.end == bar_frame(2, 120.0));
        REQUIRE(take.sound != nullptr);
        CHECK(take.sound->channel(1)[0] == static_cast<float>(bar_frame(1, 120.0)));
    }
}

TEST_CASE("take: arm, countdown, keep and copy don't allocate or lock on the audio thread", "[take][engine][realtime][rt-guard]")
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
        Feeder feed{engine, [](std::uint32_t c, std::int64_t f) { return click_and_ramp(c, f, 120.0); }};
        feed.stop_at(0, bar_frame(1, 120.0) + 1);           // at the bar line
        feed.stop_at(1, bar_frame(1, 120.0) + 3000);        // twice: at the press
        feed.stop_at(1, bar_frame(1, 120.0) + 9000);
        feed.stop_at(2, bar_frame(2, 120.0));               // on a bar line's own frame
        feed.stop_at(5, bar_frame(2, 120.0) + 7);           // no source
        REQUIRE(engine.push_command(Command::make_set_tempo(90.0)));
        feed.run_to(bar_frame(4, 120.0));
        CHECK(log.total() == 0);
        CHECK(engine.last_take(0).result == TakeResult::kept);
        CHECK(engine.last_take(1).result == TakeResult::kept);
        CHECK(engine.last_take(2).result == TakeResult::kept);
        CHECK(engine.last_take(2).end == bar_frame(2, 120.0)); // armed on the bar line: kept at it
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}

TEST_CASE("take: a full 30 s take can still be copied 2 s after its end, not later", "[take][engine]")
{
    // 8 bars at 64 BPM: exactly 30 s, the longest take.
    const double bpm = 64.0;
    const double late_s = GENERATE(0.0, 1.99, 2.01);
    CAPTURE(late_s);
    Engine engine(manual_config());
    CHECK(engine.take_copy_margin_seconds() == 2.0);
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::stereo(0)));
    set_tempo_now(engine, bpm);
    Feeder feed{engine, [bpm](std::uint32_t c, std::int64_t f) { return click_and_ramp(c, f, bpm); }};
    feed.run_to(2 * block);
    REQUIRE(engine.set_take_length(0, 8).fits);
    feed.stop_at(0, bar_frame(9, bpm) - 1000);
    // Render on without the copier (Feeder runs it: render by hand here).
    std::vector<float> zeros(block, 0.25f);
    std::vector<float> l(block), r(block);
    // The bar line's frame itself is rendered, then `late_s` more.
    const std::int64_t end = bar_frame(9, bpm) + 1 + std::llround(late_s * rate);
    while (feed.now < end) {
        const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(block, end - feed.now));
        const float* inputs[] = {zeros.data(), zeros.data()};
        float* outputs[] = {l.data(), r.data()};
        engine.render(inputs, 2, outputs, 2, n);
        feed.now += n;
    }
    (void)engine.copy_takes();
    const TakeInfo take = engine.last_take(0);
    REQUIRE(take.taken);
    CHECK(take.frames == 1440000);
    CHECK(take.result == (late_s < 2.0 ? TakeResult::kept : TakeResult::lost));
}

TEST_CASE("take: the housekeeping thread copies the take on its own", "[take][engine]")
{
    EngineConfig config;
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    Engine engine(config); // take_copier_background on
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::mono(0)));
    REQUIRE(engine.set_take_length(0, 1).fits);
    std::vector<float> in(block, 0.5f), l(block), r(block);
    const float* inputs[] = {in.data()};
    float* outputs[] = {l.data(), r.data()};
    for (std::int64_t t = 0; t < 96000 + block; t += block) {
        if (t == 100 * block) {
            REQUIRE(engine.press_stop(0)); // in bar 0: kept at bar 1, frame 96000
        }
        engine.render(inputs, 1, outputs, 2, block);
    }
    for (int i = 0; i < 400 && !engine.last_take(0).taken; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const TakeInfo take = engine.last_take(0);
    REQUIRE(take.taken);
    CHECK(take.result == TakeResult::kept);
    CHECK(take.end == 96000);
    CHECK(take.padded_frames == 0);
}

// ---- Kept takes leave the engine (issue #15; take_sink.hpp) -----------------

namespace {

// Records what the engine hands its take sink.
struct RecordingSink final : pun::engine::TakeSink {
    std::vector<pun::engine::KeptTake> kept;
    std::vector<std::pair<std::uint64_t, pun::engine::TakeRoot>> roots;
    void take_kept(const pun::engine::KeptTake& take) override { kept.push_back(take); }
    void take_root(std::uint64_t id, const pun::engine::TakeRoot& root) override { roots.emplace_back(id, root); }
};

float tone_220(std::uint32_t, std::int64_t f)
{
    return 0.5f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 220.0 * static_cast<double>(f) / rate));
}

} // namespace

TEST_CASE("take: a kept take goes to the take sink, then its root as it lands", "[take][engine][library]")
{
    using pun::engine::RootOrigin;
    Engine engine(manual_config());
    RecordingSink sink;
    engine.set_take_sink(&sink);
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::mono(0)));
    REQUIRE(engine.set_take_length(0, 1).fits);
    set_tempo_now(engine, 130.0);
    Feeder feed{engine, tone_220};
    feed.stop_at(0, bar_frame(1, 130.0) + 5000);
    feed.run_to(bar_frame(2, 130.0) + block);

    const TakeInfo take = engine.last_take(0);
    REQUIRE(take.result == TakeResult::kept);
    CHECK(take.id == 1);
    REQUIRE(sink.kept.size() == 1);
    const auto& k = sink.kept[0];
    CHECK(k.id == take.id);
    CHECK(k.track == 0);
    CHECK(k.sound == take.sound);
    CHECK(k.take_bars == 1);
    CHECK(k.bars == take.shape.bars);
    CHECK(k.bars == Catch::Approx(1.0).margin(1e-5));
    CHECK(k.tempo_bpm == 130.0);
    CHECK(k.beats_per_bar == 4);
    CHECK_FALSE(k.at_press);
    CHECK(k.kept_at.time_since_epoch().count() != 0);

    // Published as is: its root starts as given, analysing.
    REQUIRE(sink.roots.size() == 1);
    CHECK(sink.roots[0].first == take.id);
    CHECK(sink.roots[0].second.analyzing);
    CHECK(sink.roots[0].second.origin == RootOrigin::given);
    // Detection lands.
    REQUIRE(engine.analyze_key_next());
    REQUIRE(sink.roots.size() == 2);
    CHECK_FALSE(sink.roots[1].second.analyzing);
    CHECK(sink.roots[1].second.origin == RootOrigin::detected);
    CHECK(sink.roots[1].second.note == 57);
    // A root by hand.
    REQUIRE(engine.set_root(50));
    REQUIRE(sink.roots.size() == 3);
    CHECK(sink.roots[2].second.origin == RootOrigin::by_hand);
    CHECK(sink.roots[2].second.note == 50);
    REQUIRE(engine.clear_root());
    REQUIRE(sink.roots.size() == 4);
    CHECK(sink.roots[3].second.note == 57);

    // Played an octave up (speed 2): the take's own root is still A2.
    auto faster = std::make_unique<pun::engine::ProjectSnapshot>();
    faster->zone.source = take.sound;
    faster->zone.sample = take.sound;
    faster->zone.shape.mode = pun::engine::TimeMode::speed;
    faster->zone.shape.speed = 2.0;
    engine.publish(std::move(faster));
    REQUIRE(engine.render_shape_next());
    REQUIRE(engine.analyze_key_next());
    CHECK(engine.key_status().root_note == 69); // the shaped sound
    for (const auto& [id, root] : sink.roots) {
        CHECK(id == take.id);
        if (!root.analyzing) {
            CHECK(root.note == (root.origin == RootOrigin::by_hand ? 50 : 57));
        }
    }
    CHECK(sink.roots.back().second.note == 57);
    CHECK(sink.roots.back().second.cents == Catch::Approx(0.0).margin(20.0));

    // Another sound: the take's root is no longer followed.
    const std::size_t before = sink.roots.size();
    auto other = std::make_unique<pun::engine::ProjectSnapshot>();
    std::vector<float> audio(4800, 0.25f);
    other->zone.source = pun::engine::Sample::make_mono(rate, audio);
    other->zone.sample = other->zone.source;
    engine.publish(std::move(other));
    (void)engine.analyze_key_next();
    REQUIRE(engine.set_root(40));
    CHECK(sink.roots.size() == before);

    // A second take has the next id; unset, the sink hears nothing more.
    feed.stop_at(0, bar_frame(3, 130.0) + 5000);
    feed.run_to(bar_frame(4, 130.0) + block);
    REQUIRE(sink.kept.size() == 2);
    CHECK(sink.kept[1].id == 2);
    engine.set_take_sink(nullptr);
    feed.stop_at(0, bar_frame(5, 130.0) + 5000);
    feed.run_to(bar_frame(6, 130.0) + block);
    CHECK(engine.last_take(0).id == 3);
    CHECK(sink.kept.size() == 2);
}

TEST_CASE("take: silence and lost takes don't go to the take sink", "[take][engine][library]")
{
    Engine engine(manual_config());
    RecordingSink sink;
    engine.set_take_sink(&sink);
    engine.prepare(rate, block);
    REQUIRE(engine.set_track_source(0, TrackSource::mono(0)));
    REQUIRE(engine.set_take_length(0, 1).fits);
    Feeder feed{engine, [](std::uint32_t, std::int64_t) { return 0.0f; }};
    feed.stop_at(0, bar_frame(1, 120.0) + 1000);
    feed.run_to(bar_frame(2, 120.0) + block);
    CHECK(engine.last_take(0).result == TakeResult::nothing_to_keep);
    CHECK(engine.last_take(0).id == 0);
    CHECK(sink.kept.empty());
    CHECK(sink.roots.empty());
}
