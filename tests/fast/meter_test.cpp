// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// 3/4 time (issue #281, ADR 0323): the clock's meter. A set_beats_per_bar
// command (3 or 4) lands on the grid's next bar line in the old meter,
// playing or not; bar lines, bar numbers and the beat in the bar count from
// the meter anchor, so the launch quantize, the scenes, the click and its
// count-in, the beat events, ADD LAST's bars while stopped and AUTOPAN's bar
// rates follow it. A set saves its meter and opens with it. Clips keep their
// beats (issue #282): lengths are beats, a new clip whole bars of the meter.
//
// 48 kHz, 120 BPM: a beat is 24000 frames; a 3/4 bar 72000, a 4/4 bar 96000.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/add_last.hpp>
#include <pun/engine/clip.hpp>
#include <pun/engine/clip_edit.hpp>
#include <pun/engine/clock.hpp>
#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/scene.hpp>
#include <pun/engine/set_state.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <tuple>
#include <vector>

using pun::engine::AddLastOptions;
using pun::engine::AddLastResult;
using pun::engine::AddLastWindow;
using pun::engine::AutopanEffect;
using pun::engine::ClipContents;
using pun::engine::ClipId;
using pun::engine::ClipLaunchKind;
using pun::engine::ClipNote;
using pun::engine::Command;
using pun::engine::EffectParams;
using pun::engine::EffectTime;
using pun::engine::EffectType;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::GridState;
using pun::engine::InternalClock;
using pun::engine::LaunchQuantize;
using pun::engine::SceneContents;
using pun::engine::SceneId;
using pun::engine::SceneLaunchKind;
using pun::engine::SetState;
using pun::engine::TransportAction;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;

namespace {

constexpr double rate = 48000.0;
constexpr std::int64_t beat = 24000;
constexpr std::int64_t bar3 = 3 * beat;
constexpr std::int64_t bar4 = 4 * beat;

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

std::unique_ptr<Engine> make_engine(std::uint32_t max_block = 512)
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->set_master_limit_on(false);
    engine->prepare(rate, max_block);
    return engine;
}

// Advances `clock` to the frame of grid beat `b` (the next frame is that beat).
void to_beat(InternalClock& clock, std::int64_t b)
{
    while (clock.grid().next_beat < b || clock.grid().frames_to_next_beat > 0) {
        const GridState g = clock.grid();
        const std::int64_t step = g.frames_to_next_beat > 0 ? g.frames_to_next_beat : 1;
        clock.advance(static_cast<std::uint32_t>(step));
    }
}

struct Beat {
    std::int64_t frame;
    std::uint32_t bar;
    std::uint32_t beat;
    std::uint32_t beats_per_bar;

    bool operator==(const Beat&) const = default;
};

std::vector<Beat> beats_of(const std::vector<Event>& events)
{
    std::vector<Beat> out;
    for (const Event& e : events) {
        if (e.type == EventType::beat) {
            const auto& b = e.payload.beat;
            out.push_back({e.sample_time, b.bar, b.beat, b.beats_per_bar});
        }
    }
    return out;
}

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

std::vector<Event> render(Engine& engine, std::int64_t frames, BlockSizes blocks, Script script = {})
{
    std::vector<Event> events;
    OfflineRenderOptions options;
    options.channels = 1;
    options.blocks = std::move(blocks);
    options.events = &events;
    options.script = std::move(script);
    (void)pun::test::render_offline(engine, frames, options);
    REQUIRE(engine.dropped_events() == 0);
    return events;
}

ClipContents one_bar_clip(std::uint8_t pitch)
{
    ClipContents c;
    c.beats = 4;
    ClipNote n;
    n.pitch = pitch;
    n.start = 0;
    n.length = 240;
    n.velocity = 127;
    c.notes = {n};
    return c;
}

void dc_instrument(Engine& engine, std::size_t track = 0)
{
    engine.publish(track, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 480000), 60,
                                                      pun::test::instant_envelope()));
}

} // namespace

// ---- The clock -------------------------------------------------------------

TEST_CASE("meter: the clock takes 3 or 4 beats a bar, refuses others, and starts 4/4", "[clock][meter]")
{
    InternalClock clock;
    clock.prepare(rate);
    CHECK(clock.grid().beats_per_bar == 4);
    CHECK(clock.grid().next_beats_per_bar == 4);
    for (const std::uint32_t bad : {0u, 1u, 2u, 5u, 6u, 7u, 16u}) {
        CAPTURE(bad);
        CHECK_FALSE(clock.set_beats_per_bar(bad));
        CHECK(clock.grid().next_beats_per_bar == 4);
    }
    CHECK(clock.set_beats_per_bar(3));
    CHECK(clock.grid().next_beats_per_bar == 3);
    CHECK(clock.set_beats_per_bar(4));
    CHECK(clock.grid().next_beats_per_bar == 4);
    CHECK(pun::engine::valid_beats_per_bar(3));
    CHECK(pun::engine::valid_beats_per_bar(4));
    CHECK_FALSE(pun::engine::valid_beats_per_bar(5));
}

TEST_CASE("meter: 3/4 from the first bar line: bars of 3 beats while stopped", "[clock][grid][meter]")
{
    InternalClock clock;
    clock.prepare(rate);
    REQUIRE(clock.set_beats_per_bar(3)); // at beat 0's own frame: from there
    CHECK(clock.grid().beats_per_bar == 4); // lands when that frame is rendered
    clock.advance(1);
    GridState g = clock.grid();
    CHECK(g.beats_per_bar == 3);
    CHECK(g.meter_beat == 0);
    CHECK(g.meter_bar == 0);
    to_beat(clock, 3);
    g = clock.grid();
    CHECK(g.next_bar() == 1);
    CHECK(g.next_beat_in_bar() == 0);
    to_beat(clock, 5);
    g = clock.grid();
    CHECK(g.next_bar() == 1);
    CHECK(g.next_beat_in_bar() == 2);
    CHECK(g.bar_position() == Catch::Approx(5.0 / 3.0).margin(1e-12));
    to_beat(clock, 12);
    CHECK(clock.grid().next_bar() == 4);
    CHECK(clock.grid().next_beat_in_bar() == 0);
    CHECK_FALSE(clock.state().playing);
}

TEST_CASE("meter: in 3/4 PLAY arms for the next 3-beat bar line; the transport counts bars of 3",
          "[clock][meter]")
{
    InternalClock clock;
    clock.prepare(rate);
    REQUIRE(clock.set_beats_per_bar(3));
    clock.advance(30000); // in beat 1
    REQUIRE(clock.start());
    CHECK(clock.state().armed);
    clock.advance(static_cast<std::uint32_t>(bar3 - 30000)); // to beat 3's frame: not rendered yet
    CHECK(clock.state().armed);
    clock.advance(1);
    CHECK(clock.state().playing);
    CHECK(clock.state().beats_per_bar == 3);
    clock.advance(static_cast<std::uint32_t>(4 * beat + beat / 2 - 1)); // 4.5 beats in
    CHECK(clock.state().beat_position == Catch::Approx(4.5).margin(1e-9));
    CHECK(clock.state().bar_position() == Catch::Approx(1.5).margin(1e-9));

    // On a 3/4 bar line, PLAY starts at once.
    InternalClock at_line;
    at_line.prepare(rate);
    REQUIRE(at_line.set_beats_per_bar(3));
    at_line.advance(1);
    to_beat(at_line, 6);
    REQUIRE(at_line.start());
    CHECK(at_line.state().playing);
    // ... but not on a 4/4 bar line that isn't one.
    InternalClock off_line;
    off_line.prepare(rate);
    REQUIRE(off_line.set_beats_per_bar(3));
    off_line.advance(1);
    to_beat(off_line, 4);
    REQUIRE(off_line.start());
    CHECK(off_line.state().armed);
}

TEST_CASE("meter: a change while playing lands on the next bar line; bar numbers carry on", "[clock][meter]")
{
    InternalClock clock;
    clock.prepare(rate);
    REQUIRE(clock.start()); // on beat 0: plays at once
    clock.advance(static_cast<std::uint32_t>(5 * beat + beat / 2)); // bar 1, beat 1.5 (4/4)
    REQUIRE(clock.set_beats_per_bar(3));
    GridState g = clock.grid();
    CHECK(g.beats_per_bar == 4); // the bar in progress finishes in 4/4
    CHECK(g.next_beats_per_bar == 3);
    CHECK(clock.state().beats_per_bar == 4);
    to_beat(clock, 8);
    CHECK(clock.grid().beats_per_bar == 4); // beat 8's frame not rendered yet
    clock.advance(1);
    g = clock.grid();
    CHECK(g.beats_per_bar == 3);
    CHECK(g.meter_beat == 8);
    CHECK(g.meter_bar == 2);
    CHECK(clock.state().beats_per_bar == 3);
    // Bar 2 is 8..10, bar 3 11..13, bar 4 from 14.
    to_beat(clock, 10);
    CHECK(clock.grid().next_bar() == 2);
    CHECK(clock.grid().next_beat_in_bar() == 2);
    to_beat(clock, 11);
    CHECK(clock.grid().next_bar() == 3);
    CHECK(clock.grid().next_beat_in_bar() == 0);
    // The transport too (it started on beat 0).
    CHECK(clock.state().bar_position() == Catch::Approx(3.0).margin(1e-9));
    clock.advance(static_cast<std::uint32_t>(beat / 2));
    CHECK(clock.grid().bar_position() == Catch::Approx(3.0 + 0.5 / 3.0).margin(1e-9));
    CHECK(clock.state().bar_position() == Catch::Approx(3.0 + 0.5 / 3.0).margin(1e-9));

    // Back to 4/4 from the next 3/4 bar line (beat 14, bar 4).
    REQUIRE(clock.set_beats_per_bar(4));
    to_beat(clock, 14);
    clock.advance(1);
    g = clock.grid();
    CHECK(g.beats_per_bar == 4);
    CHECK(g.meter_beat == 14);
    CHECK(g.meter_bar == 4);
    to_beat(clock, 18);
    CHECK(clock.grid().next_bar() == 5);
    CHECK(clock.grid().next_beat_in_bar() == 0);

    // STOP holds the transport's bar position, the anchor with it.
    clock.advance(static_cast<std::uint32_t>(beat));
    const double held = clock.state().bar_position();
    CHECK(held == Catch::Approx(5.25).margin(1e-9));
    REQUIRE(clock.stop());
    CHECK(clock.state().bar_position() == Catch::Approx(held).margin(1e-12));
}

TEST_CASE("meter: a change while stopped lands on the next bar line too; PLAY then starts in it",
          "[clock][meter]")
{
    InternalClock clock;
    clock.prepare(rate);
    clock.advance(static_cast<std::uint32_t>(2 * beat)); // bar 0, beat 2 (4/4)
    REQUIRE(clock.set_beats_per_bar(3));
    REQUIRE(clock.start()); // armed: the next bar line (beat 4) is the new meter's first
    to_beat(clock, 4);
    clock.advance(1);
    CHECK(clock.state().playing);
    CHECK(clock.grid().beats_per_bar == 3);
    CHECK(clock.grid().meter_beat == 4);
    to_beat(clock, 7);
    CHECK(clock.grid().next_bar() == 2);
    CHECK(clock.grid().next_beat_in_bar() == 0);
    CHECK(clock.state().bar_position() == Catch::Approx(1.0).margin(1e-9));
}

TEST_CASE("meter: a request at a bar line's own frame starts there; the latest request wins", "[clock][meter]")
{
    {
        InternalClock clock;
        clock.prepare(rate);
        to_beat(clock, 4); // beat 4's frame is next: a bar line
        REQUIRE(clock.set_beats_per_bar(3));
        clock.advance(1);
        CHECK(clock.grid().beats_per_bar == 3);
        CHECK(clock.grid().meter_beat == 4);
        CHECK(clock.grid().meter_bar == 1);
    }
    {
        // 3, then 4 again before the bar line: nothing changes.
        InternalClock clock;
        clock.prepare(rate);
        clock.advance(static_cast<std::uint32_t>(beat + 7));
        REQUIRE(clock.set_beats_per_bar(3));
        REQUIRE(clock.set_beats_per_bar(4));
        to_beat(clock, 4);
        clock.advance(1);
        CHECK(clock.grid().beats_per_bar == 4);
        CHECK(clock.grid().meter_beat == 0);
    }
    {
        // 3, 4, 3: 3 wins.
        InternalClock clock;
        clock.prepare(rate);
        clock.advance(static_cast<std::uint32_t>(beat + 7));
        REQUIRE(clock.set_beats_per_bar(3));
        REQUIRE(clock.set_beats_per_bar(4));
        REQUIRE(clock.set_beats_per_bar(3));
        to_beat(clock, 4);
        clock.advance(1);
        CHECK(clock.grid().beats_per_bar == 3);
        CHECK(clock.grid().meter_beat == 4);
    }
}

TEST_CASE("meter: a tempo change and a meter change on the same bar line", "[clock][meter]")
{
    InternalClock clock;
    clock.prepare(rate);
    clock.advance(static_cast<std::uint32_t>(beat + 100));
    REQUIRE(clock.set_beats_per_bar(3));
    REQUIRE(clock.set_tempo(90.0));
    to_beat(clock, 2); // the tempo lands on beat 2, the meter on beat 4
    clock.advance(1);
    CHECK(clock.grid().tempo_bpm == 90.0);
    CHECK(clock.grid().beats_per_bar == 4);
    to_beat(clock, 4);
    clock.advance(1);
    CHECK(clock.grid().beats_per_bar == 3);
    to_beat(clock, 7);
    CHECK(clock.grid().next_bar() == 2);
    CHECK(clock.grid().next_beat_in_bar() == 0);
}

// ---- The engine: beat events, readouts, transport events -------------------

TEST_CASE("meter: the engine's beat events follow a change mid-play, at any block size", "[clock][meter][engine]")
{
    const Script script = {{0, Command::make_transport(TransportAction::start)},
                           {150'000, Command::make_set_beats_per_bar(3)}}; // bar 1, beat 2.25 (4/4)
    const auto run = [&](BlockSizes blocks) {
        auto engine = make_engine();
        auto events = render(*engine, 400'000, std::move(blocks), script);
        CHECK(engine->beats_per_bar() == 3);
        CHECK(engine->next_beats_per_bar() == 3);
        CHECK(engine->meter_beat() == 8);
        return events;
    };
    const auto events = run(BlockSizes::fixed(512));
    const auto beats = beats_of(events);
    REQUIRE(beats.size() == 17); // beats 0..16
    for (std::size_t k = 0; k < beats.size(); ++k) {
        CAPTURE(k);
        CHECK(beats[k].frame == static_cast<std::int64_t>(k) * beat);
        if (k < 8) {
            CHECK(beats[k] == Beat{static_cast<std::int64_t>(k) * beat, static_cast<std::uint32_t>(k / 4),
                                   static_cast<std::uint32_t>(k % 4), 4});
        } else {
            CHECK(beats[k].bar == 2 + (k - 8) / 3);
            CHECK(beats[k].beat == (k - 8) % 3);
            CHECK(beats[k].beats_per_bar == 3);
        }
    }
    // A transport event where it landed, with the new meter.
    const auto t = of_type(events, EventType::transport);
    REQUIRE(t.size() == 2);
    CHECK(t[0].sample_time == 0);
    CHECK(t[0].payload.transport.beats_per_bar == 4);
    CHECK(t[1].sample_time == 2 * bar4);
    CHECK(t[1].payload.transport.beats_per_bar == 3);
    CHECK(t[1].payload.transport.playing);

    CHECK(beats_of(run(BlockSizes::random(1, 512, 7))) == beats);
    CHECK(beats_of(run(BlockSizes::cycle({1, 3, 500, 7, 129}))) == beats);
}

TEST_CASE("meter: the readouts show the pending meter until its bar line", "[meter][engine]")
{
    auto engine = make_engine();
    (void)render(*engine, 30'000, BlockSizes::fixed(256));
    CHECK(engine->beats_per_bar() == 4);
    REQUIRE(engine->push_command(Command::make_set_beats_per_bar(3)));
    REQUIRE(engine->push_command(Command::make_set_beats_per_bar(7))); // refused: 3 stays
    (void)render(*engine, 256, BlockSizes::fixed(256));
    CHECK(engine->beats_per_bar() == 4);
    CHECK(engine->next_beats_per_bar() == 3);
    CHECK(engine->meter_beat() == 0);
    (void)render(*engine, bar4, BlockSizes::fixed(256)); // past the bar line at 96000
    CHECK(engine->beats_per_bar() == 3);
    CHECK(engine->next_beats_per_bar() == 3);
    CHECK(engine->meter_beat() == 4);
}

// ---- Launches --------------------------------------------------------------

TEST_CASE("meter: in 3/4 a clip launches and stops on 3-beat bar lines", "[clip-launch][meter][engine]")
{
    auto engine = make_engine();
    dc_instrument(*engine);
    const ClipId id = engine->clip_store().create(one_bar_clip(60));
    const auto events = render(*engine, 400'000, BlockSizes::random(1, 512, 3),
                               {{0, Command::make_set_beats_per_bar(3)},
                                {0, Command::make_transport(TransportAction::start)},
                                {100'000, Command::make_launch_clip(0, id, LaunchQuantize::bar)},
                                {150'000, Command::make_launch_clip(0, id, LaunchQuantize::beat)},
                                {230'000, Command::make_launch_clip(0, pun::engine::no_clip, LaunchQuantize::bar)}});
    std::vector<std::tuple<std::int64_t, ClipLaunchKind>> got;
    for (const Event& e : of_type(events, EventType::clip_launch)) {
        got.emplace_back(e.sample_time, e.payload.clip_launch.kind);
    }
    // 100000 -> bar 2 (144000); 150000 on the beat -> 168000 (a restart); the stop at 230000 -> bar 4 (288000).
    const std::vector<std::tuple<std::int64_t, ClipLaunchKind>> want = {
        {100'000, ClipLaunchKind::pending}, {2 * bar3, ClipLaunchKind::started},
        {150'000, ClipLaunchKind::pending}, {7 * beat, ClipLaunchKind::stopped},
        {7 * beat, ClipLaunchKind::started},
        {230'000, ClipLaunchKind::pending}, {4 * bar3, ClipLaunchKind::stopped}};
    CHECK(got == want);
}

TEST_CASE("meter: after a change mid-play a clip launches on the new meter's bar lines", "[clip-launch][meter][engine]")
{
    auto engine = make_engine();
    dc_instrument(*engine);
    const ClipId id = engine->clip_store().create(one_bar_clip(60));
    // 3/4 from beat 8 (192000): its bar lines at 8, 11, 14 beats.
    const auto events = render(*engine, 400'000, BlockSizes::fixed(333),
                               {{0, Command::make_transport(TransportAction::start)},
                                {100'000, Command::make_set_beats_per_bar(3)},
                                {200'000, Command::make_launch_clip(0, id, LaunchQuantize::bar)}});
    const auto l = of_type(events, EventType::clip_launch);
    REQUIRE(l.size() == 2);
    CHECK(l[1].payload.clip_launch.kind == ClipLaunchKind::started);
    CHECK(l[1].sample_time == 11 * beat);
}

TEST_CASE("meter: in 3/4 a scene and STOP ALL land on 3-beat bar lines", "[scene-launch][meter][engine]")
{
    auto engine = make_engine();
    dc_instrument(*engine, 0);
    dc_instrument(*engine, 1);
    const ClipId a = engine->clip_store().create(one_bar_clip(60));
    const ClipId b = engine->clip_store().create(one_bar_clip(62));
    SceneContents contents;
    contents.slots = {a, b};
    const SceneId s = engine->create_scene(contents);
    const auto gen = engine->scene_store().generation();
    const auto events =
        render(*engine, 400'000, BlockSizes::random(1, 512, 5),
               {{0, Command::make_set_beats_per_bar(3)},
                {0, Command::make_transport(TransportAction::start)},
                {100'000, Command::make_launch_scene(s, gen, LaunchQuantize::bar)},
                {230'000, Command::make_launch_scene(pun::engine::no_scene, 0, LaunchQuantize::bar)}});
    std::vector<std::tuple<std::int64_t, SceneLaunchKind>> got;
    for (const Event& e : of_type(events, EventType::scene_launch)) {
        got.emplace_back(e.sample_time, e.payload.scene_launch.kind);
    }
    REQUIRE(got.size() >= 3);
    CHECK(got[0] == std::tuple{std::int64_t{100'000}, SceneLaunchKind::pending});
    CHECK(got[1] == std::tuple{2 * bar3, SceneLaunchKind::started});
    CHECK(std::get<0>(got.back()) == 4 * bar3);
    CHECK(std::get<1>(got.back()) == SceneLaunchKind::stopped);
    // Both tracks started on the scene's bar line.
    int started = 0;
    for (const Event& e : of_type(events, EventType::clip_launch)) {
        if (e.payload.clip_launch.kind == ClipLaunchKind::started) {
            CHECK(e.sample_time == 2 * bar3);
            ++started;
        }
    }
    CHECK(started == 2);
}

// ---- The click ---------------------------------------------------------------

namespace {

struct ClickOut {
    std::vector<float> left;
    std::vector<Event> events;
};

void render_click(Engine& engine, ClickOut& out, std::int64_t frames)
{
    while (frames > 0) {
        const auto n = static_cast<std::uint32_t>(std::min<std::int64_t>(256, frames));
        const std::size_t at = out.left.size();
        out.left.resize(at + n, 0.0f);
        std::vector<float> right(n, 0.0f);
        float* outputs[] = {out.left.data() + at, right.data()};
        engine.render(nullptr, 0, outputs, 2, n);
        Event e{};
        while (engine.pop_event(e)) {
            out.events.push_back(e);
        }
        frames -= n;
    }
}

} // namespace

TEST_CASE("meter: in 3/4 the click's accent falls every 3 beats; the count-in counts 3-beat bars",
          "[click][meter][engine]")
{
    for (const std::uint32_t bars : {0u, 1u, 2u}) {
        CAPTURE(bars);
        auto engine = make_engine();
        engine->set_click_on(true);
        REQUIRE(engine->set_click_level_db(0.0f));
        engine->set_click_route(Engine::ClickRoute::main);
        REQUIRE(engine->set_count_in_bars(bars));
        REQUIRE(engine->push_command(Command::make_set_beats_per_bar(3)));
        REQUIRE(engine->push_command(Command::make_transport(TransportAction::start, 30'000)));
        ClickOut out;
        render_click(*engine, out, 30'000 + 256);
        if (bars > 0) {
            CHECK(engine->transport_mode() == Engine::transport_armed);
            CHECK(engine->count_in_beats_left() == 3 * bars);
        }
        const std::int64_t start = bar3 + static_cast<std::int64_t>(bars) * bar3;
        const std::int64_t length = start + 2 * bar3 + beat / 2;
        render_click(*engine, out, length - static_cast<std::int64_t>(out.left.size()));
        CHECK(engine->transport_mode() == Engine::transport_playing);
        // The transport starts on the 3/4 bar line `bars` bars after the next one.
        std::int64_t started = -1;
        for (const Event& e : of_type(out.events, EventType::transport)) {
            if (e.payload.transport.playing) {
                started = e.sample_time;
                break;
            }
        }
        CHECK(started == start);
        // A click on every beat from the count-in (or the start) on; the accent on 3/4 bar lines.
        for (std::int64_t f = bar3; f < length; f += beat) {
            CAPTURE(f);
            const float peak = (f % bar3 == 0) ? 1.0f : 0.5f;
            CHECK(out.left[static_cast<std::size_t>(f)] == Catch::Approx(peak).margin(1e-6));
            CHECK(out.left[static_cast<std::size_t>(f) - 1] == Catch::Approx(0.0f).margin(1e-6));
        }
    }
}

// ---- ADD LAST ------------------------------------------------------------

TEST_CASE("meter: ADD LAST's window while stopped ends on the 3/4 bar line, from the meter anchor", "[add-last][meter]")
{
    // From beat 0 in 3/4: bar lines at 0, 3, 6, 9.
    // A 3-beat clip (1 bar of 3/4).
    AddLastWindow w = pun::engine::add_last_window(7.5, 3, false, 0.0, 3, 0.0);
    CHECK(w.to_beat == 6.0);
    CHECK(w.from_beat == 3.0); // the clip's length: its 3 beats (issue #282)
    CHECK(w.anchor_beat == 3.0);
    w = pun::engine::add_last_window(8.2, 3, false, 0.0, 3, 0.0); // in the bar's last beat: the coming bar line
    CHECK(w.to_beat == 9.0);
    // A 4-beat clip in 3/4: the window is its 4 beats, to the 3/4 bar line.
    w = pun::engine::add_last_window(7.5, 4, false, 0.0, 3, 0.0);
    CHECK(w.to_beat == 6.0);
    CHECK(w.from_beat == 2.0);
    // 3/4 from beat 8 (after two 4/4 bars): bar lines at 8, 11, 14.
    w = pun::engine::add_last_window(12.5, 3, false, 0.0, 3, 8.0);
    CHECK(w.to_beat == 11.0);
    w = pun::engine::add_last_window(13.1, 3, false, 0.0, 3, 8.0);
    CHECK(w.to_beat == 14.0);
    // Playing: bars of the meter from the clip's origin (1, 4, 7).
    w = pun::engine::add_last_window(7.5, 3, true, 1.0, 3, 0.0);
    CHECK(w.to_beat == 7.0);
    CHECK(w.from_beat == 4.0);
    CHECK(w.anchor_beat == 1.0);
    // 4/4 as before.
    w = pun::engine::add_last_window(7.5, 4, false, 0.0);
    CHECK(w.to_beat == 8.0);
    CHECK(w.from_beat == 4.0);
}

TEST_CASE("meter: ADD LAST in a 3/4 engine, stopped, takes the grid's 3/4 bar line", "[add-last][meter][engine]")
{
    auto engine = make_engine(256);
    Script script = {{0, Command::make_set_beats_per_bar(3)},
                     {static_cast<std::int64_t>(2.0 * beat), Command::make_note_on(62, 1.0f)}, // before the window
                     {static_cast<std::int64_t>(2.5 * beat), Command::make_note_off(62)},
                     {static_cast<std::int64_t>(3.0 * beat), Command::make_note_on(60, 1.0f)},
                     {static_cast<std::int64_t>(3.5 * beat), Command::make_note_off(60)},
                     {static_cast<std::int64_t>(5.0 * beat), Command::make_note_on(64, 1.0f)},
                     {static_cast<std::int64_t>(5.5 * beat), Command::make_note_off(64)}};
    (void)render(*engine, static_cast<std::int64_t>(7.5 * beat), BlockSizes::fixed(128), script);
    REQUIRE(engine->beats_per_bar() == 3);
    AddLastOptions options;
    options.new_bars = 1;
    const AddLastResult r = engine->add_last(0, options);
    REQUIRE(r.clip != pun::engine::no_clip);
    CHECK(r.created);
    CHECK(r.to_beat == 6.0);
    CHECK(r.from_beat == 3.0); // a new clip: 1 bar of 3/4, 3 beats (issue #282)
    CHECK(r.added == 2);
    const auto clip = engine->clip_store().get(r.clip);
    REQUIRE(clip != nullptr);
    CHECK(clip->beats() == 3);
    const std::vector<ClipNote> notes(clip->notes().begin(), clip->notes().end());
    REQUIRE(notes.size() == 2);
    CHECK(notes[0].start == 0);       // beat 3: the window's start
    CHECK(notes[1].start == 2 * 960); // beat 5

    // 2 bars: 6 beats.
    auto two = make_engine(256);
    (void)render(*two, static_cast<std::int64_t>(7.5 * beat), BlockSizes::fixed(128), script);
    options.new_bars = 2;
    const AddLastResult r2 = two->add_last(0, options);
    REQUIRE(r2.clip != pun::engine::no_clip);
    CHECK(r2.from_beat == 0.0);
    CHECK(two->clip_store().get(r2.clip)->beats() == 6);
    CHECK(r2.added == 3);
}

// ---- AUTOPAN -----------------------------------------------------------------

namespace {

EffectParams autopan_params(int division, float depth = 1.0f)
{
    EffectParams p = pun::engine::default_effect_params(EffectType::autopan);
    p.values[AutopanEffect::division] = static_cast<float>(division);
    p.values[AutopanEffect::feel] = 0.0f;
    p.values[AutopanEffect::depth] = depth;
    p.values[AutopanEffect::shape] = static_cast<float>(AutopanEffect::sine);
    p.values[AutopanEffect::phase] = 0.0f;
    return p;
}

// AUTOPAN's position after each frame from grid beat `from` at 120 BPM, in
// `beats_per_bar` from the meter anchor `meter_beat`.
std::vector<float> autopan_positions(AutopanEffect& e, double from, std::size_t frames, std::uint32_t beats_per_bar,
                                     double meter_beat)
{
    std::vector<float> out;
    double b = from;
    const double per_frame = 2.0 / rate;
    for (std::size_t i = 0; i < frames; ++i) {
        float l = 0.5f;
        float r = 0.5f;
        EffectTime t{b, per_frame, false, beats_per_bar, meter_beat};
        e.set_time(t);
        e.process(&l, &r, 1);
        out.push_back(e.position());
        b += per_frame;
    }
    return out;
}

} // namespace

TEST_CASE("meter: AUTOPAN's 1, 2 and 4 BARS are bars of the meter", "[fx][autopan][meter]")
{
    using A = AutopanEffect;
    for (int feel = 0; feel < A::feel_count; ++feel) {
        const double f = feel == 1 ? 2.0 / 3.0 : feel == 2 ? 1.5 : 1.0;
        CHECK(A::cycle_beats(0, feel, 3) == Catch::Approx(12.0 * f));
        CHECK(A::cycle_beats(1, feel, 3) == Catch::Approx(6.0 * f));
        CHECK(A::cycle_beats(2, feel, 3) == Catch::Approx(3.0 * f));
        CHECK(A::cycle_beats(0, feel, 4) == Catch::Approx(16.0 * f));
        CHECK(A::cycle_beats(2, feel, 4) == Catch::Approx(4.0 * f));
        CHECK(A::cycle_beats(2, feel) == A::cycle_beats(2, feel, 4));
        for (int d = 3; d < A::division_count; ++d) { // the note values don't depend on it
            CHECK(A::cycle_beats(d, feel, 3) == A::cycle_beats(d, feel, 4));
        }
    }

    // 1 BAR SINE in 3/4: centred on the bar line at beat 9, hard right 3/4 of a beat later.
    {
        A e;
        e.prepare(rate, 128);
        e.set_params(autopan_params(2));
        const auto pos = autopan_positions(e, 9.0, 18001, 3, 0.0);
        CHECK(pos[0] == Catch::Approx(0.0f).margin(1e-6));
        CHECK(pos[18000] == Catch::Approx(1.0f).margin(1e-6));
    }
    // After a change to 3/4 at beat 8: the cycles count from there.
    {
        A e;
        e.prepare(rate, 128);
        e.set_params(autopan_params(2));
        const auto pos = autopan_positions(e, 11.0, 18001, 3, 8.0);
        CHECK(pos[0] == Catch::Approx(0.0f).margin(1e-6));
        CHECK(pos[18000] == Catch::Approx(1.0f).margin(1e-6));
    }
}

TEST_CASE("meter: AUTOPAN in a track's chain follows the engine's 3/4 bars", "[fx][autopan][meter][engine]")
{
    constexpr std::uint32_t block = 128;
    auto engine = make_engine(block);
    engine->publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.5f, 480000), 60,
                                                   pun::test::instant_envelope()));
    REQUIRE(engine->push_command(Command::make_set_beats_per_bar(3)));
    REQUIRE(engine->push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    std::vector<float> l(block);
    std::vector<float> r(block);
    const auto one_block = [&] {
        std::fill(l.begin(), l.end(), 0.0f);
        std::fill(r.begin(), r.end(), 0.0f);
        float* outputs[] = {l.data(), r.data()};
        engine->render(outputs, 2, block);
        Event e{};
        while (engine->pop_event(e)) {
        }
        return engine->grid_beat_position();
    };
    (void)one_block();
    const float dry = l[block / 2];
    REQUIRE(dry > 0.0f);
    REQUIRE(engine->set_track_fx(0, 1, EffectType::autopan));
    REQUIRE(engine->set_track_fx_param(0, 1, AutopanEffect::division, 2.0f)); // 1 BAR
    REQUIRE(engine->set_track_fx_param(0, 1, AutopanEffect::depth, 1.0f));
    for (int b = 0; b < 12; ++b) { // past the fade-in
        (void)one_block();
    }
    REQUIRE(engine->beats_per_bar() == 3);
    for (int b = 0; b < 300; ++b) {
        const double at0 = one_block();
        for (std::uint32_t i = 0; i < block; i += 16) {
            const double at = at0 + 2.0 / rate * static_cast<double>(i);
            const auto m = AutopanEffect::pan_matrix(AutopanEffect::shape_value(AutopanEffect::sine, at / 3.0));
            CAPTURE(b, i);
            REQUIRE(l[i] / dry == Catch::Approx(m[0] + m[1]).margin(1e-4));
            REQUIRE(r[i] / dry == Catch::Approx(m[2] + m[3]).margin(1e-4));
        }
    }
}

// ---- The set -----------------------------------------------------------------

TEST_CASE("meter: a set saved in 3/4 opens in 3/4; others open in 4/4", "[sets][meter]")
{
    auto a = make_engine();
    CHECK(a->capture_set().transport.beats_per_bar == 4); // a new set is 4/4
    const auto before = a->set_revision();
    REQUIRE(a->push_command(Command::make_set_beats_per_bar(3)));
    CHECK(a->set_revision() != before); // a change to save
    const auto changed = a->set_revision();
    REQUIRE(a->push_command(Command::make_set_beats_per_bar(5))); // refused: no change
    REQUIRE(a->push_command(Command::make_set_beats_per_bar(3))); // the same: no change
    CHECK(a->set_revision() == changed);
    // Saved as asked for, before it lands on its bar line.
    const SetState saved = a->capture_set();
    CHECK(saved.transport.beats_per_bar == 3);
    CHECK(saved.transport.beat_unit == 4);

    auto b = make_engine();
    (void)render(*b, 50'000, BlockSizes::fixed(512)); // mid bar 0
    REQUIRE(b->restore_set(saved));
    CHECK(b->capture_set().transport.beats_per_bar == 3);
    (void)render(*b, 512, BlockSizes::fixed(512));
    CHECK(b->beats_per_bar() == 4); // waits for the next bar line
    CHECK(b->next_beats_per_bar() == 3);
    (void)render(*b, bar4, BlockSizes::fixed(512));
    CHECK(b->beats_per_bar() == 3);
    CHECK(b->meter_beat() == 4);

    // A set in 4/4 (or a meter the engine doesn't take) opens in 4/4.
    SetState other = saved;
    other.transport.beats_per_bar = 4;
    REQUIRE(b->restore_set(other));
    CHECK(b->capture_set().transport.beats_per_bar == 4);
    (void)render(*b, bar4, BlockSizes::fixed(512));
    CHECK(b->beats_per_bar() == 4);
    REQUIRE(b->restore_set(saved));
    (void)render(*b, bar4, BlockSizes::fixed(512));
    CHECK(b->beats_per_bar() == 3);
    other.transport.beats_per_bar = 7;
    REQUIRE(b->restore_set(other));
    CHECK(b->capture_set().transport.beats_per_bar == 4);
}

// ---- Clip and scene lengths in beats (issue #282) -----------------------------

TEST_CASE("meter: a clip keeps its beats: a 4-beat clip in 3/4 loops every 4 beats, a 3-beat one every 3",
          "[clip-play][meter][engine]")
{
    for (const std::uint32_t beats : {4u, 3u}) {
        CAPTURE(beats);
        auto engine = make_engine();
        dc_instrument(*engine);
        ClipContents c = one_bar_clip(60);
        c.beats = beats;
        c.step = pun::engine::StepLength::quarter; // a step a beat
        const ClipId id = engine->clip_store().create(c);
        CHECK(engine->clip_store().get(id)->length_ticks() == beats * 960);
        const auto events = render(*engine, 13 * beat, BlockSizes::random(1, 512, 9),
                                   {{0, Command::make_set_beats_per_bar(3)},
                                    {0, Command::make_transport(TransportAction::start)},
                                    {0, Command::make_launch_clip(0, id, LaunchQuantize::bar)}});
        std::int64_t started = -1;
        for (const Event& e : of_type(events, EventType::clip_launch)) {
            if (e.payload.clip_launch.kind == ClipLaunchKind::started) {
                started = e.sample_time;
            }
        }
        REQUIRE(started >= 0);
        CHECK(started % bar3 == 0); // on a 3/4 bar line
        std::vector<std::int64_t> loop_starts;
        for (const Event& e : of_type(events, EventType::clip_step)) {
            if (!e.payload.clip_step.playing) {
                continue;
            }
            CHECK(e.payload.clip_step.steps == beats);
            if (e.payload.clip_step.step == 0) {
                loop_starts.push_back(e.sample_time);
            }
        }
        REQUIRE(loop_starts.size() >= 3);
        for (std::size_t k = 0; k < loop_starts.size(); ++k) {
            CHECK(loop_starts[k] == started + static_cast<std::int64_t>(k * beats) * beat);
        }
    }
}

TEST_CASE("meter: DOUBLE doubles a clip's beats, whatever the meter", "[clip-edit][meter]")
{
    ClipContents c = one_bar_clip(60);
    c.beats = 3;
    c.notes.push_back(ClipNote{62, 2 * 960, 480, 100, false});
    c = pun::engine::normalize(c);
    const ClipContents d = pun::engine::double_length(c);
    CHECK(d.beats == 6);
    REQUIRE(d.notes.size() == 4);
    CHECK(d.notes[2].start == 3 * 960); // the copy, 3 beats on
    CHECK(d.notes[3].start == 5 * 960);
    c.beats = 128;
    CHECK(pun::engine::double_length(c).beats == 256);
    c.beats = 129; // would pass 256: left as it is
    CHECK(pun::engine::double_length(c).beats == 129);
}

TEST_CASE("meter: a new clip is whole bars of the meter, as many as fit", "[clip][meter]")
{
    CHECK(pun::engine::clip_beats_for_bars(1, 3) == 3);
    CHECK(pun::engine::clip_beats_for_bars(2, 3) == 6);
    CHECK(pun::engine::clip_beats_for_bars(1, 4) == 4);
    CHECK(pun::engine::clip_beats_for_bars(0, 4) == 4);
    CHECK(pun::engine::clip_beats_for_bars(1, 0) == 4);
    CHECK(pun::engine::clip_beats_for_bars(64, 4) == 256);
    CHECK(pun::engine::clip_beats_for_bars(100, 3) == 255); // 85 bars of 3/4 fit in 256 beats
    CHECK(pun::engine::bars_holding(4, 3) == 2);
    CHECK(pun::engine::bars_holding(6, 3) == 2);
    CHECK(pun::engine::bars_holding(0, 3) == 1);
    CHECK(pun::engine::bars_holding(9, 4) == 3);
    // A 3-beat clip at the 4/4 BAR step: one step, cut at the clip's end.
    ClipContents c;
    c.beats = 3;
    c.step = pun::engine::StepLength::bar;
    CHECK(pun::engine::step_count(c) == 1);
    c = pun::engine::toggle_step(c, 60, 0);
    REQUIRE(c.notes.size() == 1);
    CHECK(c.notes[0].length == 3 * 960);
}

TEST_CASE("meter: a scene's AUTO length is its longest clip in beats; it counts bars of the meter",
          "[scene-launch][meter][engine]")
{
    auto engine = make_engine();
    dc_instrument(*engine, 0);
    dc_instrument(*engine, 1);
    ClipContents three = one_bar_clip(60);
    three.beats = 3;
    ClipContents four = one_bar_clip(62);
    four.beats = 4;
    const ClipId a = engine->clip_store().create(three);
    const ClipId b = engine->clip_store().create(four);
    SceneContents contents;
    contents.slots = {a, b};
    const SceneId s = engine->create_scene(contents); // AUTO
    SceneContents fixed;
    fixed.slots = {a, pun::engine::no_clip};
    fixed.beats = 6;
    const SceneId f = engine->create_scene(fixed);
    CHECK(engine->scene_length_beats(s) == 4);
    CHECK(engine->scene_length_bars(s) == 1); // 4/4
    CHECK(engine->scene_length_beats(f) == 6);
    CHECK(engine->scene_length_bars(f) == 2); // 1 1/2 bars of 4/4: 2
    SceneContents empty;
    const SceneId e = engine->create_scene(empty);
    CHECK(engine->scene_length_beats(e) == 0); // AUTO with no clips
    CHECK(engine->scene_length_bars(e) == 1);
    CHECK(engine->scene_length_bars(999) == 0); // no such scene

    const auto gen = engine->scene_store().generation();
    const auto events = render(*engine, 12 * bar3 + 1, BlockSizes::random(1, 512, 11),
                               {{0, Command::make_set_beats_per_bar(3)},
                                {0, Command::make_transport(TransportAction::start)},
                                {1000, Command::make_launch_scene(s, gen, LaunchQuantize::bar)}});
    CHECK(engine->scene_length_beats(s) == 4); // beats don't change with the meter
    CHECK(engine->scene_length_bars(s) == 2);  // 4 beats in 3-beat bars: 2
    CHECK(engine->scene_length_bars(f) == 2);
    CHECK(engine->scene_length_bars(e) == 1);
    const auto positions = of_type(events, EventType::scene_position);
    REQUIRE(positions.size() >= 6);
    for (std::size_t k = 0; k < positions.size(); ++k) {
        CAPTURE(k);
        const auto& p = positions[k].payload.scene_position;
        CHECK(p.scene == s);
        CHECK(p.bars == 2);
        CHECK(p.bar == k % 2);
        CHECK(positions[k].sample_time % bar3 == 0); // on 3/4 bar lines
    }
}

// ---- Real time ---------------------------------------------------------------

TEST_CASE("meter: changes while playing, launching and clicking don't allocate or lock on the audio thread",
          "[meter][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        dc_instrument(engine);
        engine.set_click_on(true);
        const ClipId id = engine.clip_store().create(one_bar_clip(60));
        REQUIRE(engine.set_track_fx(0, 1, EffectType::autopan));
        REQUIRE(engine.set_track_fx_param(0, 1, AutopanEffect::division, 1.0f)); // 2 BARS
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        ClickOut out;
        for (int round = 0; round < 24; ++round) {
            REQUIRE(engine.push_command(Command::make_set_beats_per_bar(round % 2 == 0 ? 3u : 4u)));
            REQUIRE(engine.push_command(Command::make_launch_clip(0, id, LaunchQuantize::bar)));
            render_click(engine, out, beat * 2 + 777);
            out = ClickOut{};
        }
        CHECK(log.total() == 0);
    }
}
