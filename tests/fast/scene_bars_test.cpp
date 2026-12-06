// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// A playing scene's bars (issue #60, ADR 0170): scenes have no follow
// action (THEN, GO TO and repeat went with ADR 0170), so a scene launched by
// hand plays until something else is launched, its clips looping. It counts
// its bar lines on the grid's bar lines (a start off a bar line has an
// uncounted lead-in; AUTO is its longest clip), and scene_position events
// say where it is in its length. The SONG CHAIN (#145) counts its steps on
// the same bar lines.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/scene.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <map>
#include <tuple>
#include <vector>

using namespace pun::engine;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;

namespace {

constexpr double rate = 48000.0;

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

void dc_instrument(Engine& engine, std::size_t track)
{
    engine.publish(track, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 480000), 60,
                                                      pun::test::instant_envelope()));
}

ClipNote note(std::uint8_t pitch, ClipTick start, ClipTick length)
{
    ClipNote n;
    n.pitch = pitch;
    n.start = start;
    n.length = length;
    n.velocity = 127;
    return n;
}

// `bars` bars, a short note on each beat.
ClipContents clip_beats(std::uint8_t pitch, std::uint32_t bars = 1)
{
    ClipContents c;
    c.beats = bars * 4;
    for (ClipTick s = 0; s < bars * 3840; s += 960) {
        c.notes.push_back(note(pitch, s, 240));
    }
    return c;
}

SceneContents scene_of(std::vector<ClipId> slots, std::uint32_t bars)
{
    SceneContents s;
    s.slots = std::move(slots);
    s.beats = bars * 4;
    return s;
}

struct Rendered {
    std::vector<float> out;
    std::vector<Event> events;
};

Rendered render(Engine& engine, std::int64_t frames, BlockSizes blocks, Script script)
{
    Rendered r;
    OfflineRenderOptions options;
    options.channels = 1;
    options.blocks = std::move(blocks);
    options.events = &r.events;
    options.script = std::move(script);
    r.out = pun::test::render_offline(engine, frames, options).channels[0];
    REQUIRE(engine.dropped_events() == 0);
    return r;
}

Command launch_scene(const Engine& engine, SceneId scene, LaunchQuantize q = LaunchQuantize::project)
{
    return Command::make_launch_scene(scene, engine.scene_store().generation(), q);
}

// (frame, kind, scene, source)
using SceneAt = std::tuple<std::int64_t, SceneLaunchKind, SceneId, SceneLaunchSource>;

std::vector<SceneAt> scene_events(const std::vector<Event>& events)
{
    std::vector<SceneAt> out;
    for (const Event& e : events) {
        if (e.type == EventType::scene_launch) {
            const auto& s = e.payload.scene_launch;
            out.emplace_back(e.sample_time, s.kind, s.scene, static_cast<SceneLaunchSource>(s.source));
        }
    }
    return out;
}

// (frame, scene, bar, bars)
using PositionAt = std::tuple<std::int64_t, SceneId, int, int>;

std::vector<PositionAt> positions(const std::vector<Event>& events)
{
    std::vector<PositionAt> out;
    for (const Event& e : events) {
        if (e.type == EventType::scene_position) {
            const auto& p = e.payload.scene_position;
            out.emplace_back(e.sample_time, p.scene, p.bar, p.bars);
        }
    }
    return out;
}

// (frame, kind, track, clip)
using LaunchAt = std::tuple<std::int64_t, ClipLaunchKind, int, ClipId>;

std::vector<LaunchAt> launches(const std::vector<Event>& events, std::int64_t from)
{
    std::vector<LaunchAt> out;
    for (const Event& e : events) {
        if (e.type == EventType::clip_launch && e.sample_time >= from) {
            out.emplace_back(e.sample_time, e.payload.clip_launch.kind, e.payload.clip_launch.track,
                             e.payload.clip_launch.clip);
        }
    }
    return out;
}

// The frames of the grid's bar lines, bar 0 first, from the beat events.
std::vector<std::int64_t> bar_frames(const std::vector<Event>& events)
{
    std::map<std::int64_t, std::int64_t> frames;
    for (const Event& e : events) {
        if (e.type == EventType::beat && e.payload.beat.beat == 0) {
            frames[e.payload.beat.bar] = e.sample_time;
        }
    }
    std::vector<std::int64_t> out;
    for (const auto& [bar, frame] : frames) {
        out.push_back(frame);
    }
    return out;
}

// Note ons and offs balance (none hanging when `all_off`).
void check_balanced(const std::vector<Event>& events, bool all_off)
{
    std::map<int, int> sounding;
    for (const Event& e : events) {
        if (e.type != EventType::clip_note) {
            continue;
        }
        auto& n = sounding[e.payload.clip_note.pitch];
        n += e.payload.clip_note.on ? 1 : -1;
        CHECK(n >= 0);
        CHECK(n <= 1);
    }
    if (all_off) {
        for (const auto& [pitch, n] : sounding) {
            INFO("pitch " << pitch);
            CHECK(n == 0);
        }
    }
}

// The first clip note on at or after `from`: (frame, pitch).
std::pair<std::int64_t, int> first_on(const std::vector<Event>& events, std::int64_t from)
{
    for (const Event& e : events) {
        if (e.type == EventType::clip_note && e.payload.clip_note.on && e.sample_time >= from) {
            return {e.sample_time, e.payload.clip_note.pitch};
        }
    }
    return {-1, -1};
}

} // namespace

TEST_CASE("scene bars: a hand-launched scene loops, counting its bars on the grid's bar lines, at any block size",
          "[scene-bars][engine]")
{
    for (int kind = 0; kind < 2; ++kind) {
        INFO("blocks " << kind);
        Engine engine(manual_config());
        engine.set_master_limit_on(false);
        engine.prepare(rate, 512);
        dc_instrument(engine, 0);
        dc_instrument(engine, 1);
        const ClipId a0 = engine.clip_store().create(clip_beats(60));
        const ClipId a1 = engine.clip_store().create(clip_beats(62));
        const ClipId b0 = engine.clip_store().create(clip_beats(64));
        // A: 2 bars; B after it, never launched: nothing follows A.
        const SceneId a = engine.create_scene(scene_of({a0, a1}, 2));
        (void)engine.create_scene(scene_of({b0, no_clip}, 1));

        const BlockSizes blocks = kind == 0 ? BlockSizes::random(1, 512, 17) : BlockSizes::cycle({7, 333, 64, 2, 511});
        const Rendered r = render(engine, 720'000, blocks,
                                  {{0, Command::make_set_tempo(133.7)},
                                   {0, Command::make_transport(TransportAction::start)},
                                   {10'000, launch_scene(engine, a)}});
        const std::vector<std::int64_t> bars = bar_frames(r.events);
        REQUIRE(bars.size() >= 8);
        const std::int64_t start = bars[1];

        // Bar 0, 1, 0, 1 ...: A goes round its 2 bars.
        std::vector<PositionAt> want;
        for (std::size_t i = 1; i < 8; ++i) {
            want.emplace_back(bars[i], a, static_cast<int>((i - 1) % 2), 2);
        }
        std::vector<PositionAt> got_until;
        for (const PositionAt& p : positions(r.events)) {
            if (std::get<0>(p) <= bars[7]) {
                got_until.push_back(p);
            }
        }
        CHECK(got_until == want);
        CHECK(scene_events(r.events) == std::vector<SceneAt>{
                                            {10'000, SceneLaunchKind::pending, a, SceneLaunchSource::hand},
                                            {start, SceneLaunchKind::started, a, SceneLaunchSource::hand}});
        // No launch after the start: its clips loop on.
        CHECK(launches(r.events, start + 1).empty());
        CHECK(first_on(r.events, bars[7]).first == bars[7]);
        check_balanced(r.events, false);
        const SceneLaunchState st = engine.scene_launch_state();
        CHECK(st.playing == a);
        CHECK_FALSE(st.waiting());
        CHECK(engine.track_clip(0).playing == a0);
        CHECK(engine.track_clip(1).playing == a1);
    }
}

TEST_CASE("scene bars: AUTO is the longest clip; an empty scene counts 1 bar", "[scene-bars][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    dc_instrument(engine, 0);
    dc_instrument(engine, 1);
    const ClipId one = engine.clip_store().create(clip_beats(60, 1));
    const ClipId three = engine.clip_store().create(clip_beats(62, 3));
    const SceneId a = engine.create_scene(scene_of({one, three}, SceneContents::auto_beats));
    const SceneId e = engine.create_scene(scene_of({no_clip, no_clip}, SceneContents::auto_beats));
    REQUIRE(engine.scene_length_bars(a) == 3);
    REQUIRE(engine.scene_length_bars(e) == 1);
    // 120 BPM: a bar is 96000 frames. A (AUTO: 3 bars) for 6 bars, then E by hand.
    const Rendered r = render(engine, 9 * 96'000 + 1000, BlockSizes::random(1, 256, 5),
                              {{0, Command::make_transport(TransportAction::start)},
                               {0, launch_scene(engine, a)},
                               {6 * 96'000 - 1000, launch_scene(engine, e)}});
    std::vector<std::tuple<std::int64_t, SceneLaunchKind, SceneId>> landed;
    for (const auto& [frame, kind, scene, source] : scene_events(r.events)) {
        if (kind != SceneLaunchKind::pending) {
            landed.emplace_back(frame, kind, scene);
        }
    }
    CHECK(landed == std::vector<std::tuple<std::int64_t, SceneLaunchKind, SceneId>>{
                        {0, SceneLaunchKind::started, a},
                        {6 * 96'000, SceneLaunchKind::stopped, a},
                        {6 * 96'000, SceneLaunchKind::started, e}});
    std::vector<PositionAt> want;
    for (int i = 0; i < 6; ++i) {
        want.emplace_back(i * 96'000, a, i % 3, 3);
    }
    for (int i = 6; i < 10; ++i) {
        want.emplace_back(i * 96'000, e, 0, 1);
    }
    CHECK(positions(r.events) == want);
    check_balanced(r.events, true);
    CHECK(engine.scene_launch_state().playing == e);
}

TEST_CASE("scene bars: a launch landing on a bar line ends the count; a start off the bar line has a lead-in",
          "[scene-bars][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    dc_instrument(engine, 0);
    const ClipId x = engine.clip_store().create(clip_beats(60));
    const ClipId z = engine.clip_store().create(clip_beats(67));
    const SceneId a = engine.create_scene(scene_of({x}, 2));
    const SceneId c = engine.create_scene(scene_of({z}, 1));
    Script script = {{0, Command::make_transport(TransportAction::start)}, {0, launch_scene(engine, a)}};

    SECTION("a hand launch landing on A's bar line: C counts from there")
    {
        script.push_back({150'000, launch_scene(engine, c)}); // bar quantize: bar 2
        const Rendered r = render(engine, 400'000, BlockSizes::fixed(256), script);
        CHECK(scene_events(r.events) == std::vector<SceneAt>{
                                            {0, SceneLaunchKind::pending, a, SceneLaunchSource::hand},
                                            {0, SceneLaunchKind::started, a, SceneLaunchSource::hand},
                                            {150'000, SceneLaunchKind::pending, c, SceneLaunchSource::hand},
                                            {192'000, SceneLaunchKind::stopped, a, SceneLaunchSource::hand},
                                            {192'000, SceneLaunchKind::started, c, SceneLaunchSource::hand}});
        CHECK(positions(r.events) == std::vector<PositionAt>{{0, a, 0, 2},
                                                             {96'000, a, 1, 2},
                                                             {192'000, c, 0, 1},
                                                             {288'000, c, 0, 1},
                                                             {384'000, c, 0, 1}});
        CHECK(engine.scene_launch_state().playing == c);
    }
    SECTION("a hand launch mid-bar: a lead-in to the next bar line, not counted")
    {
        script.push_back({100'000, launch_scene(engine, c, LaunchQuantize::beat)}); // beat 5: bar 1, beat 1
        const Rendered r = render(engine, 400'000, BlockSizes::fixed(256), script);
        CHECK(scene_events(r.events) == std::vector<SceneAt>{
                                            {0, SceneLaunchKind::pending, a, SceneLaunchSource::hand},
                                            {0, SceneLaunchKind::started, a, SceneLaunchSource::hand},
                                            {100'000, SceneLaunchKind::pending, c, SceneLaunchSource::hand},
                                            {120'000, SceneLaunchKind::stopped, a, SceneLaunchSource::hand},
                                            {120'000, SceneLaunchKind::started, c, SceneLaunchSource::hand}});
        // C started off the bar line: a lead-in to bar 2 (192000, not
        // counted), then its 1 bar from there.
        CHECK(positions(r.events) == std::vector<PositionAt>{{0, a, 0, 2},
                                                             {96'000, a, 1, 2},
                                                             {120'000, c, 0, 1},
                                                             {288'000, c, 0, 1},
                                                             {384'000, c, 0, 1}});
    }
    SECTION("a 2-bar scene started off the bar line: the lead-in, then bar 1, 0, 1")
    {
        script = {{0, Command::make_transport(TransportAction::start)},
                  {30'000, launch_scene(engine, a, LaunchQuantize::beat)}}; // starts at 48000 (beat 2)
        const Rendered r = render(engine, 400'000, BlockSizes::fixed(256), script);
        CHECK(scene_events(r.events).size() == 2);
        CHECK(positions(r.events) == std::vector<PositionAt>{{48'000, a, 0, 2},
                                                             {192'000, a, 1, 2},
                                                             {288'000, a, 0, 2},
                                                             {384'000, a, 1, 2}});
    }
}

TEST_CASE("scene bars: edits count from the next bar line; the transport's stop starts the count again",
          "[scene-bars][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    dc_instrument(engine, 0);
    const ClipId x = engine.clip_store().create(clip_beats(60));
    const SceneId a = engine.create_scene(scene_of({x}, 8));
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    REQUIRE(engine.launch_scene(a));
    std::vector<Event> events;
    const auto run = [&](std::int64_t frames) {
        const Rendered r = render(engine, frames, BlockSizes::fixed(256), {});
        events.insert(events.end(), r.events.begin(), r.events.end());
    };
    run(250'000); // bar 2 of 8
    CHECK(engine.scene_launch_state().playing == a);

    SECTION("shortened to 2 bars while past them: bar 0 on the next bar line")
    {
        SceneContents c = engine.scene_store().get(a)->contents();
        c.beats = 8;
        REQUIRE(engine.edit_scene(a, c));
        events.clear();
        run(150'000); // to 400000: bar lines at 288000 and 384000
        CHECK(positions(events) == std::vector<PositionAt>{{288'000, a, 0, 2}, {384'000, a, 1, 2}});
        CHECK(scene_events(events).empty());
        CHECK(engine.scene_launch_state().playing == a);
    }
    SECTION("STOP and PLAY: the scene starts again on PLAY's bar line and counts from there")
    {
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::stop)));
        run(10'000);
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        events.clear();
        run(10 * 96'000);
        const std::vector<SceneAt> s = scene_events(events);
        REQUIRE(s.size() == 1);
        const std::int64_t play = std::get<0>(s.front());
        CHECK(s.front() == SceneAt{play, SceneLaunchKind::started, a, SceneLaunchSource::hand});
        const std::vector<PositionAt> p = positions(events);
        REQUIRE(p.size() >= 10);
        for (std::size_t i = 0; i < 10; ++i) {
            CHECK(p[i] == PositionAt{play + static_cast<std::int64_t>(i) * 96'000, a, static_cast<int>(i % 8), 8});
        }
    }
    SECTION("a scene deleted while it plays plays on, uncounted")
    {
        REQUIRE(engine.delete_scene(a));
        events.clear();
        run(8 * 96'000);
        CHECK(scene_events(events).empty());
        CHECK(positions(events).empty());
        CHECK(engine.scene_launch_state().playing == a);
        CHECK(engine.track_clip(0).playing == x);
    }
}

TEST_CASE("scene bars: scenes launched by hand on 16 tracks don't allocate or lock on the audio thread",
          "[scene-bars][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 128);
        std::vector<ClipId> ids;
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            dc_instrument(engine, t);
            ClipContents c;
            c.beats = (1 + static_cast<std::uint32_t>(t % 2)) * 4;
            for (ClipTick s = 0; s < c.beats * 960; s += 480) {
                c.notes.push_back(note(static_cast<std::uint8_t>(48 + (s / 480 + t) % 24), s, 300));
            }
            ids.push_back(engine.clip_store().create(c));
        }
        std::vector<SceneId> scenes;
        for (std::size_t k = 0; k < 6; ++k) {
            std::vector<ClipId> slots(engine.track_count(), no_clip);
            for (std::size_t t = 0; t < slots.size(); ++t) {
                if ((t + k) % 3 != 0) {
                    slots[t] = ids[(t + k) % ids.size()];
                }
            }
            scenes.push_back(engine.create_scene(scene_of(slots, k % 2 == 0 ? SceneContents::auto_beats : 1)));
        }
        REQUIRE(engine.push_command(Command::make_set_tempo(240.0)));
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        REQUIRE(engine.launch_scene(scenes[0]));
        std::vector<float> l(128), r(128);
        float* outputs[] = {l.data(), r.data()};
        Event e{};
        std::size_t started = 0;
        std::size_t counted = 0;
        for (int b = 0; b < 12000; ++b) {
            if (b % 1999 == 500) {
                REQUIRE(engine.launch_scene(scenes[static_cast<std::size_t>(b) % scenes.size()]));
            }
            if (b == 6000) {
                REQUIRE(engine.push_command(Command::make_transport(TransportAction::stop)));
            }
            if (b == 6100) {
                REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
            }
            engine.render(outputs, 2, 128);
            while (engine.pop_event(e)) {
                started += e.type == EventType::scene_launch && e.payload.scene_launch.kind == SceneLaunchKind::started
                               ? 1u
                               : 0u;
                counted += e.type == EventType::scene_position ? 1u : 0u;
            }
        }
        CHECK(log.total() == 0);
        CHECK(started >= 7);
        CHECK(counted > 20); // 32 s at 240 BPM: a bar line a second
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
