// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Scene launch (issue #59, ADR 0065, 0074, 0098): launching a scene sets
// every track at one quantize point (the scene's own, else the project's): a
// slot with a clip launches it, an empty slot stops its track. One pending
// scene launch; a second replaces it; relaunching the playing scene restarts
// it; STOP ALL is a quantized scene launch of no scene. scene_launch events
// report pending, started, stopped and cancelled. A cell edit of the scene
// playing moves the track playing that clip from it to the copy.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/clip_edit.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/scene.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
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

// 4 bars, one long note from tick 0 (sounds over any quantize point).
ClipContents clip_long(std::uint8_t pitch)
{
    ClipContents c;
    c.beats = 16;
    c.notes = {note(pitch, 0, 4 * 3840)};
    return c;
}

// 1 bar, a short note on each beat.
ClipContents clip_beats(std::uint8_t pitch)
{
    ClipContents c;
    c.beats = 4;
    for (ClipTick s = 0; s < 3840; s += 960) {
        c.notes.push_back(note(pitch, s, 240));
    }
    return c;
}

SceneContents scene_of(std::vector<ClipId> slots, LaunchQuantize q = LaunchQuantize::project)
{
    SceneContents s;
    s.slots = std::move(slots);
    s.quantize = q;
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

Command stop_all(LaunchQuantize q = LaunchQuantize::project)
{
    return Command::make_launch_scene(no_scene, 0, q);
}

using NoteAt = std::tuple<std::int64_t, int, std::uint8_t>; // frame, 0 off / 1 on, pitch

std::vector<NoteAt> clip_notes(const std::vector<Event>& events)
{
    std::vector<NoteAt> out;
    for (const Event& e : events) {
        if (e.type == EventType::clip_note) {
            out.emplace_back(e.sample_time, e.payload.clip_note.on ? 1 : 0, e.payload.clip_note.pitch);
        }
    }
    return out;
}

// (frame, kind, track, clip)
using LaunchAt = std::tuple<std::int64_t, ClipLaunchKind, int, ClipId>;

std::vector<LaunchAt> launches(const std::vector<Event>& events, std::int64_t from = 0)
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

// (frame, kind, scene)
using SceneAt = std::tuple<std::int64_t, SceneLaunchKind, SceneId>;

std::vector<SceneAt> scene_events(const std::vector<Event>& events)
{
    std::vector<SceneAt> out;
    for (const Event& e : events) {
        if (e.type == EventType::scene_launch) {
            out.emplace_back(e.sample_time, e.payload.scene_launch.kind, e.payload.scene_launch.scene);
        }
    }
    return out;
}

void check_balanced(const std::vector<NoteAt>& notes, bool all_off)
{
    std::map<int, int> sounding;
    for (const auto& [frame, on, pitch] : notes) {
        auto& n = sounding[pitch];
        if (on == 1) {
            CHECK(n == 0);
            ++n;
        } else {
            CHECK(n == 1);
            --n;
        }
    }
    if (all_off) {
        for (const auto& [pitch, n] : sounding) {
            INFO("pitch " << pitch);
            CHECK(n == 0);
        }
    }
}

std::size_t sounding_voices(const Engine& engine)
{
    std::size_t n = 0;
    for (std::size_t s = 0; s < engine.voices().voice_count(); ++s) {
        n += engine.voices().info(s).stage != AmpEnvelope::Stage::idle ? 1u : 0u;
    }
    return n;
}

// The grid's beat frames from the beat events.
std::map<std::int64_t, std::int64_t> beat_frames(const std::vector<Event>& events)
{
    std::map<std::int64_t, std::int64_t> frames;
    for (const Event& e : events) {
        if (e.type == EventType::beat) {
            const auto& b = e.payload.beat;
            frames[static_cast<std::int64_t>(b.bar) * b.beats_per_bar + b.beat] = e.sample_time;
        }
    }
    return frames;
}

} // namespace

TEST_CASE("scene launch: every track lands on the same frame, empty slots stop, at any block size",
          "[scene-launch][engine]")
{
    for (const LaunchQuantize q : {LaunchQuantize::bar, LaunchQuantize::beat, LaunchQuantize::immediate}) {
        std::vector<std::vector<NoteAt>> runs;
        for (int kind = 0; kind < 3; ++kind) {
            INFO("quantize " << static_cast<int>(q) << " blocks " << kind);
            const BlockSizes blocks = kind == 0   ? BlockSizes::fixed(512)
                                      : kind == 1 ? BlockSizes::random(1, 512, 31)
                                                  : BlockSizes::cycle({7, 333, 64, 2, 511});
            Engine engine(manual_config());
            engine.set_master_limit_on(false);
            engine.prepare(rate, 512);
            for (std::size_t t = 0; t < 4; ++t) {
                dc_instrument(engine, t);
            }
            const ClipId p0 = engine.clip_store().create(clip_long(60));
            const ClipId p1 = engine.clip_store().create(clip_long(62));
            const ClipId p3 = engine.clip_store().create(clip_long(65));
            const ClipId q0 = engine.clip_store().create(clip_long(61));
            const ClipId q2 = engine.clip_store().create(clip_beats(64));
            // T1: P1 again (restarts), T2: a clip on an idle track, T3: empty (stops).
            const SceneId s = engine.create_scene(scene_of({q0, p1, q2, no_clip}, q));
            const std::int64_t launch_at = 150'123; // mid bar 2, off any beat, at 133.7 BPM
            const Rendered r = render(engine, 480'000, blocks,
                                      {{0, Command::make_set_tempo(133.7)},
                                       {0, Command::make_transport(TransportAction::start)},
                                       {0, Command::make_launch_clip(0, p0)},
                                       {0, Command::make_launch_clip(1, p1)},
                                       {0, Command::make_launch_clip(3, p3)},
                                       {launch_at, launch_scene(engine, s)}});
            const auto beats = beat_frames(r.events);
            std::int64_t point = launch_at;
            if (q != LaunchQuantize::immediate) {
                point = -1;
                for (const auto& [beat, frame] : beats) {
                    if (frame > launch_at && (q == LaunchQuantize::beat || beat % 4 == 0)) {
                        point = frame;
                        break;
                    }
                }
                REQUIRE(point > launch_at);
            }

            CHECK(scene_events(r.events) ==
                  std::vector<SceneAt>{{launch_at, SceneLaunchKind::pending, s}, {point, SceneLaunchKind::started, s}});
            for (const Event& e : r.events) {
                if (e.type == EventType::scene_launch && e.payload.scene_launch.kind == SceneLaunchKind::pending) {
                    CHECK(e.payload.scene_launch.quantize == static_cast<std::uint8_t>(q));
                }
            }
            // Each track's pending at the press, every change at the one point.
            std::set<int> pending, started, stopped;
            for (const auto& [frame, k, track, clip] : launches(r.events, 1)) {
                if (k == ClipLaunchKind::pending) {
                    CHECK(frame == launch_at);
                    pending.insert(track);
                } else {
                    CHECK(frame == point);
                    (k == ClipLaunchKind::started ? started : stopped).insert(track);
                }
            }
            CHECK(pending == std::set<int>{0, 1, 2, 3});
            CHECK(started == std::set<int>{0, 1, 2});
            CHECK(stopped == std::set<int>{0, 1, 3});

            const std::vector<NoteAt> notes = clip_notes(r.events);
            check_balanced(notes, false);
            // The offs at the point; the ons at their tick 0's frame: the point
            // (launched at once off the tick grid: the first tick after it,
            // ADR 0065), the same frame on every track.
            std::int64_t on_at = -1;
            for (const NoteAt& n : notes) {
                if (std::get<0>(n) >= point && std::get<1>(n) == 1) {
                    on_at = std::get<0>(n);
                    break;
                }
            }
            if (q != LaunchQuantize::immediate) {
                CHECK(on_at == point);
            } else {
                CHECK(on_at >= point);
                CHECK(on_at < point + 30); // a tick is ~22 frames at 133.7 BPM
            }
            std::vector<NoteAt> at_point;
            for (const NoteAt& n : notes) {
                if (std::get<0>(n) == point || std::get<0>(n) == on_at) {
                    at_point.push_back(n);
                }
            }
            std::sort(at_point.begin(), at_point.end());
            CHECK(at_point == std::vector<NoteAt>{{point, 0, 60}, {point, 0, 62}, {point, 0, 65}, {on_at, 1, 61},
                                                  {on_at, 1, 62}, {on_at, 1, 64}});
            const SceneLaunchState st = engine.scene_launch_state();
            CHECK(st.playing == s);
            CHECK_FALSE(st.waiting());
            CHECK(engine.track_clip(0).scene == s);
            CHECK(engine.track_clip(2).playing == q2);
            CHECK(engine.track_clip(3).playing == no_clip);
            runs.push_back(notes);
        }
        for (const auto& g : runs) {
            CHECK(g == runs.front());
        }
    }
}

TEST_CASE("scene launch: the scene's quantize, else the project's; a relaunch restarts; a second launch replaces",
          "[scene-launch][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    for (std::size_t t = 0; t < 2; ++t) {
        dc_instrument(engine, t);
    }
    const ClipId a = engine.clip_store().create(clip_long(60));
    const ClipId b = engine.clip_store().create(clip_long(67));
    const SceneId sa = engine.create_scene(scene_of({a, b}));
    const SceneId sb = engine.create_scene(scene_of({b, no_clip}, LaunchQuantize::beat));
    // 120 BPM: a bar is 96000 frames, a beat 24000.
    Script script = {{0, Command::make_transport(TransportAction::start)}};

    SECTION("project quantize (bar), then relaunching the playing scene restarts every track")
    {
        script.push_back({10'000, launch_scene(engine, sa)});
        script.push_back({130'000, launch_scene(engine, sa)});
        const Rendered r = render(engine, 250'000, BlockSizes::random(1, 400, 3), script);
        CHECK(scene_events(r.events) == std::vector<SceneAt>{{10'000, SceneLaunchKind::pending, sa},
                                                             {96'000, SceneLaunchKind::started, sa},
                                                             {130'000, SceneLaunchKind::pending, sa},
                                                             {192'000, SceneLaunchKind::stopped, sa},
                                                             {192'000, SceneLaunchKind::started, sa}});
        CHECK(clip_notes(r.events) == std::vector<NoteAt>{{96'000, 1, 60},
                                                          {96'000, 1, 67},
                                                          {192'000, 0, 60},
                                                          {192'000, 1, 60},
                                                          {192'000, 0, 67},
                                                          {192'000, 1, 67}});
    }
    SECTION("the scene's own quantize (beat); a launch before the point replaces the pending one")
    {
        script.push_back({10'000, launch_scene(engine, sa)});
        script.push_back({20'000, launch_scene(engine, sb)});
        const Rendered r = render(engine, 100'000, BlockSizes::random(1, 400, 4), script);
        CHECK(scene_events(r.events) == std::vector<SceneAt>{{10'000, SceneLaunchKind::pending, sa},
                                                             {20'000, SceneLaunchKind::cancelled, sa},
                                                             {20'000, SceneLaunchKind::pending, sb},
                                                             {24'000, SceneLaunchKind::started, sb}});
        CHECK(clip_notes(r.events) == std::vector<NoteAt>{{24'000, 1, 67}});
        CHECK(engine.scene_launch_state().playing == sb);
    }
    SECTION("a quantize given with the launch wins")
    {
        script.push_back({10'000, launch_scene(engine, sa, LaunchQuantize::immediate)});
        const Rendered r = render(engine, 50'000, BlockSizes::fixed(256), script);
        CHECK(scene_events(r.events) == std::vector<SceneAt>{{10'000, SceneLaunchKind::pending, sa},
                                                             {10'000, SceneLaunchKind::started, sa}});
    }
    SECTION("a launch of one track after the scene's takes that track out of it")
    {
        script.push_back({10'000, launch_scene(engine, sa)});
        script.push_back({20'000, Command::make_launch_clip(1, a, LaunchQuantize::beat)});
        const Rendered r = render(engine, 100'000, BlockSizes::random(1, 400, 5), script);
        CHECK(clip_notes(r.events) == std::vector<NoteAt>{{24'000, 1, 60}, {96'000, 1, 60}});
        CHECK(engine.track_clip(0).scene == sa);
        CHECK(engine.track_clip(1).scene == no_scene);
        CHECK(engine.track_clip(1).playing == a);
    }
}

TEST_CASE("scene launch: STOP ALL is quantized and leaves no hanging notes; with nothing playing it cancels",
          "[scene-launch][engine]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false);
    engine.prepare(rate, 512);
    for (std::size_t t = 0; t < 3; ++t) {
        dc_instrument(engine, t);
    }
    const ClipId a = engine.clip_store().create(clip_long(60));
    const ClipId b = engine.clip_store().create(clip_beats(64));
    const ClipId c = engine.clip_store().create(clip_long(67));
    const SceneId s = engine.create_scene(scene_of({a, b, no_clip}));
    Script script = {{0, Command::make_transport(TransportAction::start)}};

    SECTION("every track and the scene stop on the beat")
    {
        script.push_back({0, launch_scene(engine, s)});
        script.push_back({0, Command::make_launch_clip(2, c)}); // a track outside the scene stops too
        script.push_back({100'000, stop_all(LaunchQuantize::beat)});
        const Rendered r = render(engine, 200'000, BlockSizes::random(1, 512, 9), script);
        CHECK(scene_events(r.events) == std::vector<SceneAt>{{0, SceneLaunchKind::pending, s},
                                                             {0, SceneLaunchKind::started, s},
                                                             {100'000, SceneLaunchKind::pending, no_scene},
                                                             {120'000, SceneLaunchKind::stopped, s}});
        const std::vector<NoteAt> notes = clip_notes(r.events);
        check_balanced(notes, true);
        CHECK(std::get<0>(notes.back()) == 120'000);
        CHECK(sounding_voices(engine) == 0);
        CHECK(r.out.back() == 0.0f);
        CHECK(*std::max_element(r.out.begin() + 120'000, r.out.end()) == 0.0f);
        const SceneLaunchState st = engine.scene_launch_state();
        CHECK(st.playing == no_scene);
        CHECK_FALSE(st.waiting());
    }
    SECTION("pending: STOP ALL waits; then a scene replaces it")
    {
        script.push_back({0, launch_scene(engine, s)});
        script.push_back({100'000, stop_all()});
        (void)render(engine, 110'000, BlockSizes::fixed(128), script);
        SceneLaunchState st = engine.scene_launch_state();
        CHECK(st.playing == s);
        CHECK(st.stop_pending);
        const Rendered r = render(engine, 100'000, BlockSizes::fixed(128), {{120'000, launch_scene(engine, s)}});
        CHECK(scene_events(r.events) == std::vector<SceneAt>{{120'000, SceneLaunchKind::cancelled, no_scene},
                                                             {120'000, SceneLaunchKind::pending, s},
                                                             {192'000, SceneLaunchKind::stopped, s},
                                                             {192'000, SceneLaunchKind::started, s}});
    }
    SECTION("nothing playing: pending launches are cancelled at once")
    {
        script.push_back({10'000, Command::make_launch_clip(0, a)});
        script.push_back({20'000, stop_all()});
        const Rendered r = render(engine, 200'000, BlockSizes::fixed(256), script);
        CHECK(launches(r.events) == std::vector<LaunchAt>{{10'000, ClipLaunchKind::pending, 0, a},
                                                          {20'000, ClipLaunchKind::cancelled, 0, a}});
        CHECK(clip_notes(r.events).empty());
        CHECK_FALSE(engine.scene_launch_state().waiting());
    }
}

TEST_CASE("scene launch: the transport's stop parks the scene; it starts again with the transport",
          "[scene-launch][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    dc_instrument(engine, 0);
    dc_instrument(engine, 1);
    const ClipId a = engine.clip_store().create(clip_long(60));
    const ClipId b = engine.clip_store().create(clip_long(67));
    const SceneId s = engine.create_scene(scene_of({a, no_clip}));

    SECTION("launched while stopped: waits for PLAY's bar line")
    {
        const Rendered r = render(engine, 200'000, BlockSizes::random(1, 300, 2),
                                  {{5'000, launch_scene(engine, s, LaunchQuantize::immediate)},
                                   {50'000, Command::make_transport(TransportAction::start)}});
        const auto beats = beat_frames(r.events);
        std::int64_t start = -1;
        for (const auto& [beat, frame] : beats) {
            if (frame >= 50'000 && beat % 4 == 0) {
                start = frame;
                break;
            }
        }
        REQUIRE(start > 0);
        CHECK(scene_events(r.events) == std::vector<SceneAt>{{5'000, SceneLaunchKind::pending, s},
                                                             {start, SceneLaunchKind::started, s}});
        CHECK(clip_notes(r.events) == std::vector<NoteAt>{{start, 1, 60}});
    }
    SECTION("STOP: the scene stops and waits; PLAY starts it again; a track launched alone stays its own")
    {
        const Rendered r = render(engine, 400'000, BlockSizes::random(1, 300, 8),
                                  {{0, Command::make_transport(TransportAction::start)},
                                   {0, launch_scene(engine, s)},
                                   {0, Command::make_launch_clip(1, b)},
                                   {150'000, Command::make_transport(TransportAction::stop)}});
        CHECK(scene_events(r.events) == std::vector<SceneAt>{{0, SceneLaunchKind::pending, s},
                                                             {0, SceneLaunchKind::started, s},
                                                             {150'000, SceneLaunchKind::stopped, s},
                                                             {150'000, SceneLaunchKind::pending, s}});
        CHECK(engine.scene_launch_state().pending == s);
        CHECK(engine.track_clip(0).pending_scene == s);
        CHECK(engine.track_clip(1).pending_scene == no_scene);
        const Rendered r2 = render(engine, 300'000, BlockSizes::random(1, 300, 9),
                                   {{420'000, Command::make_transport(TransportAction::start)}});
        const auto events = scene_events(r2.events);
        REQUIRE(events.size() == 1);
        CHECK(std::get<1>(events[0]) == SceneLaunchKind::started);
        const auto notes = clip_notes(r2.events);
        REQUIRE(notes.size() == 2);
        CHECK(std::get<0>(notes[0]) == std::get<0>(events[0]));
        CHECK(std::get<0>(notes[1]) == std::get<0>(events[0]));
        CHECK(engine.scene_launch_state().playing == s);
        CHECK(engine.track_clip(0).scene == s);
        CHECK(engine.track_clip(1).scene == no_scene);
    }
}

TEST_CASE("scene launch: a scene not in the snapshot yet is waited for; one deleted cancels the launch",
          "[scene-launch][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    dc_instrument(engine, 0);
    const ClipId a = engine.clip_store().create(clip_long(60));
    const SceneId first = engine.create_scene(scene_of({a}));
    REQUIRE(first == 1);
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    std::vector<float> out(256);
    float* outputs[] = {out.data()};
    std::vector<Event> events;
    const auto run = [&](int blocks) {
        for (int i = 0; i < blocks; ++i) {
            engine.render(outputs, 1, 256);
            Event e{};
            while (engine.pop_event(e)) {
                events.push_back(e);
            }
        }
    };
    run(4);

    SECTION("not there yet: waits, and launches once it is")
    {
        // As if the command overtook the snapshot: scene 2, which the next publish makes.
        REQUIRE(engine.push_command(Command::make_launch_scene(2, engine.scene_store().generation() + 1,
                                                               LaunchQuantize::immediate)));
        run(4);
        CHECK(scene_events(events).empty());
        CHECK(engine.scene_launch_state().pending == 2);
        REQUIRE(engine.create_scene(scene_of({a})) == 2);
        run(2);
        const auto s = scene_events(events);
        REQUIRE(s.size() == 2);
        CHECK(std::get<1>(s[0]) == SceneLaunchKind::pending);
        CHECK(std::get<1>(s[1]) == SceneLaunchKind::started);
        CHECK(engine.scene_launch_state().playing == 2);
        CHECK(engine.track_clip(0).playing == a);
    }
    SECTION("deleted: the launch is cancelled")
    {
        const SceneId gone = engine.create_scene(scene_of({a}));
        const std::uint32_t generation = engine.scene_store().generation();
        REQUIRE(engine.delete_scene(gone));
        REQUIRE(engine.push_command(Command::make_launch_scene(gone, generation, LaunchQuantize::immediate)));
        run(2);
        CHECK(scene_events(events) == std::vector<SceneAt>{{std::get<0>(scene_events(events).at(0)),
                                                            SceneLaunchKind::cancelled, gone}});
        CHECK_FALSE(engine.scene_launch_state().waiting());
        CHECK_FALSE(engine.launch_scene(gone)); // the control thread refuses it outright
    }
}

TEST_CASE("scene launch: a cell edit of the scene playing moves its track to the copy, seamlessly; undo moves back",
          "[scene-launch][engine][shared-clip]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    dc_instrument(engine, 0);
    dc_instrument(engine, 1);
    const ClipId x = engine.clip_store().create(clip_beats(60));
    const SceneId s = engine.create_scene(scene_of({x, no_clip}));
    const SceneId other = engine.create_scene(scene_of({x, no_clip}));
    std::vector<Event> events;
    const auto run = [&](std::int64_t frames) {
        const Rendered r = render(engine, frames, BlockSizes::fixed(256), {});
        events.insert(events.end(), r.events.begin(), r.events.end());
    };
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    REQUIRE(engine.launch_scene(s, LaunchQuantize::immediate));
    run(31'000); // past the first beat's note: nothing sounding at the edit
    REQUIRE(engine.track_clip(0).playing == x);
    REQUIRE(engine.track_clip(0).scene == s);

    SECTION("used by another slot: copy; the slot and the track playing it from the scene move")
    {
        const ClipsPart before = engine.capture_clips();
        const ClipEditResult r = engine.edit_scene_clip(s, 0, ClipEdit::transpose_by(5));
        REQUIRE(r);
        CHECK(r.copied);
        const ClipId copy = r.clip;
        CHECK(r.kept_by.empty()); // the track went with the slot
        CHECK(r.kept_in == std::vector<SceneSlot>{{other, 0}});
        CHECK(engine.scene_store().get(s)->slot(0) == copy);
        CHECK(engine.clip_usage(copy).tracks == std::vector<std::uint32_t>{0}); // at once (in flight)
        events.clear();
        run(48'000);
        CHECK(engine.track_clip(0).playing == copy);
        CHECK(engine.track_clip(0).scene == s);
        // Seamless: no restart, the next beat's note is the copy's.
        for (const Event& e : events) {
            CHECK_FALSE(e.type == EventType::clip_launch);
            if (e.type == EventType::clip_note && e.payload.clip_note.on) {
                CHECK(e.payload.clip_note.pitch == 65);
                CHECK(e.payload.clip_note.clip == copy);
            }
        }
        check_balanced(clip_notes(events), false);

        // The set's UNDO (its clips part): the slot and the track go back,
        // the copy goes.
        std::vector<ClipId> let_go;
        REQUIRE(engine.restore_clips(engine.capture_clips(), before, let_go));
        CHECK(let_go == std::vector<ClipId>{copy});
        CHECK(engine.scene_store().get(s)->slot(0) == x);
        run(48'000);
        CHECK(engine.track_clip(0).playing == x);
        CHECK(engine.let_go_clip(copy) == Engine::ClipLetGo::gone);
        CHECK(engine.clip_store().get(copy) == nullptr);
    }
    SECTION("used by this slot and its track alone: edited in place")
    {
        REQUIRE(engine.set_scene_slot(other, 0, no_clip));
        const ClipEditResult r = engine.edit_scene_clip(s, 0, ClipEdit::transpose_by(2));
        REQUIRE(r);
        CHECK_FALSE(r.copied);
        CHECK(r.clip == x);
        CHECK(engine.clip_store().get(x)->notes()[0].pitch == 62);
    }
    SECTION("a track playing the clip by its own launch keeps the original")
    {
        REQUIRE(engine.launch_clip(1, x, LaunchQuantize::immediate));
        run(1'000);
        const ClipEditResult r = engine.edit_scene_clip(s, 0, ClipEdit::transpose_by(5));
        REQUIRE(r.copied);
        CHECK(r.kept_by == std::vector<std::uint32_t>{1});
        run(1'000);
        CHECK(engine.track_clip(0).playing == r.clip);
        CHECK(engine.track_clip(1).playing == x);
    }
    SECTION("a track no longer playing it from this scene isn't moved")
    {
        REQUIRE(engine.launch_clip(0, x, LaunchQuantize::immediate)); // the same clip, launched alone
        run(1'000);
        REQUIRE(engine.track_clip(0).scene == no_scene);
        const ClipEditResult r = engine.edit_scene_clip(s, 0, ClipEdit::transpose_by(5));
        REQUIRE(r.copied);
        CHECK(r.kept_by == std::vector<std::uint32_t>{0});
        run(1'000);
        CHECK(engine.track_clip(0).playing == x);
    }
}

TEST_CASE("scene launch: a launched cell carries its scene, so an edit from the cell moves its track; undo moves back",
          "[scene-launch][engine][shared-clip]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    dc_instrument(engine, 0);
    dc_instrument(engine, 1);
    const ClipId x = engine.clip_store().create(clip_beats(60));
    const ClipId y = engine.clip_store().create(clip_beats(64));
    const SceneId s = engine.create_scene(scene_of({x, no_clip}));
    const SceneId other = engine.create_scene(scene_of({x, no_clip}));
    std::vector<Event> events;
    const auto run = [&](std::int64_t frames) {
        const Rendered r = render(engine, frames, BlockSizes::fixed(256), {});
        events.insert(events.end(), r.events.begin(), r.events.end());
    };
    CHECK_FALSE(engine.launch_cell(no_scene, 0));
    CHECK_FALSE(engine.launch_cell(s, engine.track_count()));
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    run(30'000);
    REQUIRE(engine.launch_cell(s, 0)); // bar quantize: at 96000
    run(1'000);
    CHECK(engine.track_clip(0).pending == x);
    CHECK(engine.track_clip(0).pending_scene == s);
    run(96'000);
    // Launched as launch_clip: its own clip_launch events, no scene launch.
    CHECK(launches(events) == std::vector<LaunchAt>{{30'000, ClipLaunchKind::pending, 0, x},
                                                    {96'000, ClipLaunchKind::started, 0, x}});
    CHECK(scene_events(events).empty());
    CHECK(engine.scene_launch_state().playing == no_scene);
    REQUIRE(engine.track_clip(0).playing == x);
    CHECK(engine.track_clip(0).scene == s);

    SECTION("an edit from the cell: the slot and the track move to the copy seamlessly; undo moves both back")
    {
        run(10'000); // past the beat's note: nothing sounding at the edit
        const ClipsPart before = engine.capture_clips();
        const ClipEditResult r = engine.edit_scene_clip(s, 0, ClipEdit::transpose_by(5));
        REQUIRE(r);
        REQUIRE(r.copied);
        const ClipId copy = r.clip;
        CHECK(r.kept_by.empty()); // the track went with the slot
        CHECK(r.kept_in == std::vector<SceneSlot>{{other, 0}});
        events.clear();
        run(48'000);
        CHECK(engine.track_clip(0).playing == copy);
        CHECK(engine.track_clip(0).scene == s);
        bool heard = false;
        for (const Event& e : events) {
            CHECK_FALSE(e.type == EventType::clip_launch); // no restart
            if (e.type == EventType::clip_note && e.payload.clip_note.on) {
                CHECK(e.payload.clip_note.pitch == 65);
                heard = true;
            }
        }
        CHECK(heard);
        check_balanced(clip_notes(events), false);

        // The set's UNDO (its clips part) moves both back.
        std::vector<ClipId> let_go;
        REQUIRE(engine.restore_clips(engine.capture_clips(), before, let_go));
        CHECK(engine.scene_store().get(s)->slot(0) == x);
        run(48'000);
        CHECK(engine.track_clip(0).playing == x);
        CHECK(engine.let_go_clip(copy) == Engine::ClipLetGo::gone);
        CHECK(engine.clip_store().get(copy) == nullptr);
    }
    SECTION("the tag survives the transport's stop and start")
    {
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::stop)));
        run(1'000);
        CHECK(engine.track_clip(0).pending == x);
        CHECK(engine.track_clip(0).pending_scene == s);
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        run(100'000);
        CHECK(engine.track_clip(0).playing == x);
        CHECK(engine.track_clip(0).scene == s);
        const ClipEditResult r = engine.edit_scene_clip(s, 0, ClipEdit::transpose_by(5));
        REQUIRE(r.copied);
        CHECK(r.kept_by.empty());
    }
    SECTION("a clip launch replaces the tag; an empty cell stops its track")
    {
        REQUIRE(engine.launch_clip(0, y, LaunchQuantize::immediate));
        run(1'000);
        CHECK(engine.track_clip(0).scene == no_scene);
        REQUIRE(engine.launch_cell(other, 0, LaunchQuantize::immediate));
        run(1'000);
        CHECK(engine.track_clip(0).playing == x);
        CHECK(engine.track_clip(0).scene == other);
        REQUIRE(engine.set_scene_slot(other, 0, no_clip));
        REQUIRE(engine.launch_cell(other, 0, LaunchQuantize::immediate));
        run(1'000);
        CHECK(engine.track_clip(0).playing == no_clip);
        CHECK(engine.track_clip(0).scene == no_scene);
    }
}

TEST_CASE("scene launch: scenes and STOP ALL on 16 tracks don't allocate or lock on the audio thread",
          "[scene-launch][engine][realtime][rt-guard]")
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
            c.beats = 4;
            for (ClipTick s = 0; s < 3840; s += 240) {
                c.notes.push_back(note(static_cast<std::uint8_t>(48 + (s / 240 + t) % 24), s, 300));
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
            scenes.push_back(engine.create_scene(scene_of(slots, static_cast<LaunchQuantize>(k % 4))));
        }
        REQUIRE(engine.push_command(Command::make_set_tempo(240.0)));
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        std::vector<float> l(128), r(128);
        float* outputs[] = {l.data(), r.data()};
        Event e{};
        std::size_t started = 0;
        for (int b = 0; b < 3000; ++b) {
            if (b % 41 == 0) {
                const int k = b / 41;
                const bool pushed = k % 7 == 6 ? engine.stop_all()
                                    : k % 5 == 4 ? engine.launch_clip(static_cast<std::size_t>(k) % 16, ids[0])
                                    : k % 5 == 3 ? engine.launch_cell(scenes[static_cast<std::size_t>(k) % scenes.size()],
                                                                      static_cast<std::size_t>(k) % 16)
                                                 : engine.launch_scene(scenes[static_cast<std::size_t>(k) % scenes.size()]);
                REQUIRE(pushed);
            }
            if (b == 1000) {
                REQUIRE(engine.push_command(Command::make_transport(TransportAction::stop)));
            }
            if (b == 1100) {
                REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
            }
            engine.render(outputs, 2, 128);
            while (engine.pop_event(e)) {
                started += e.type == EventType::scene_launch && e.payload.scene_launch.kind == SceneLaunchKind::started
                               ? 1u
                               : 0u;
            }
        }
        CHECK(log.total() == 0);
        CHECK(started > 10); // most launches are replaced before their bar line
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
