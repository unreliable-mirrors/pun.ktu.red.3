// Follow actions (issue #60, ADR 0004, 0074, 0099): the playing scene counts
// its bar lines; after its length (AUTO: its longest clip) x repeat, its THEN
// applies on that bar line: LOOP counts again, NEXT launches the next scene
// (on the last scene: STOP), GO TO launches its scene (deleted: STOP), STOP
// stops every track. The follow launch goes through the pending scene launch
// (source follow), so every track switches on that frame. A hand launch
// overrides it. scene_position events say where the scene is.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/scene.hpp>

#include <catch2/catch_test_macros.hpp>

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

// `bars` bars, a short note on each beat.
ClipContents clip_beats(std::uint8_t pitch, std::uint32_t bars = 1)
{
    ClipContents c;
    c.bars = bars;
    for (ClipTick s = 0; s < bars * 3840; s += 960) {
        c.notes.push_back(note(pitch, s, 240));
    }
    return c;
}

SceneContents scene_of(std::vector<ClipId> slots, std::uint32_t bars, SceneThen then, std::uint32_t repeat = 1,
                       SceneId go_to = no_scene)
{
    SceneContents s;
    s.slots = std::move(slots);
    s.bars = bars;
    s.then = then;
    s.repeat = repeat;
    s.go_to = go_to;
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

// (frame, scene, bar, bars, pass, repeats, then_scene)
using PositionAt = std::tuple<std::int64_t, SceneId, int, int, int, int, SceneId>;

std::vector<PositionAt> positions(const std::vector<Event>& events)
{
    std::vector<PositionAt> out;
    for (const Event& e : events) {
        if (e.type == EventType::scene_position) {
            const auto& p = e.payload.scene_position;
            out.emplace_back(e.sample_time, p.scene, p.bar, p.bars, p.pass, p.repeats, p.then_scene);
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

TEST_CASE("follow actions: every THEN lands on the exact bar line after length x repeat, at any block size",
          "[scene-follow][engine]")
{
    enum class Case { loop, next, next_last, go_to, go_to_deleted, stop };
    for (const Case k : {Case::loop, Case::next, Case::next_last, Case::go_to, Case::go_to_deleted, Case::stop}) {
        for (int kind = 0; kind < 2; ++kind) {
            INFO("case " << static_cast<int>(k) << " blocks " << kind);
            Engine engine(manual_config());
            engine.set_master_limit_on(false);
            engine.prepare(rate, 512);
            dc_instrument(engine, 0);
            dc_instrument(engine, 1);
            const ClipId a0 = engine.clip_store().create(clip_beats(60));
            const ClipId a1 = engine.clip_store().create(clip_beats(62));
            const ClipId b0 = engine.clip_store().create(clip_beats(64));
            const ClipId c1 = engine.clip_store().create(clip_beats(67));
            // A: 2 bars x2, then as the case. B after A, C last.
            const SceneId a = engine.create_scene(scene_of({a0, a1}, 2, SceneThen::loop, 2));
            const SceneId b = engine.create_scene(scene_of({b0, no_clip}, 1, SceneThen::loop));
            const SceneId c = engine.create_scene(scene_of({no_clip, c1}, 1, SceneThen::loop));
            SceneContents ac = engine.scene_store().get(a)->contents();
            SceneId expect = no_scene; // where THEN goes
            switch (k) {
            case Case::loop:
                expect = a;
                break;
            case Case::next:
                ac.then = SceneThen::next;
                expect = b;
                break;
            case Case::next_last:
                REQUIRE(engine.move_scene(a, 2)); // A is the last scene: NEXT is STOP
                ac.then = SceneThen::next;
                break;
            case Case::go_to:
                ac.then = SceneThen::go_to;
                ac.go_to = c;
                expect = c;
                break;
            case Case::go_to_deleted:
                ac.then = SceneThen::go_to;
                ac.go_to = c;
                REQUIRE(engine.delete_scene(c)); // GO TO a deleted scene: STOP
                break;
            case Case::stop:
                ac.then = SceneThen::stop;
                break;
            }
            if (k != Case::loop) {
                REQUIRE(engine.edit_scene(a, ac));
            }

            const BlockSizes blocks = kind == 0 ? BlockSizes::random(1, 512, 17) : BlockSizes::cycle({7, 333, 64, 2, 511});
            const Rendered r = render(engine, 720'000, blocks,
                                      {{0, Command::make_set_tempo(133.7)},
                                       {0, Command::make_transport(TransportAction::start)},
                                       {10'000, launch_scene(engine, a)}});
            const std::vector<std::int64_t> bars = bar_frames(r.events);
            REQUIRE(bars.size() >= 7);
            const std::int64_t start = bars[1];
            const std::int64_t end = bars[5]; // 2 bars x 2

            // Where A is: bar 0..1, pass 0..1, at each bar line; then THEN.
            std::vector<PositionAt> want = {{bars[1], a, 0, 2, 0, 2, expect},
                                            {bars[2], a, 1, 2, 0, 2, expect},
                                            {bars[3], a, 0, 2, 1, 2, expect},
                                            {bars[4], a, 1, 2, 1, 2, expect}};
            std::vector<SceneAt> scenes = {{10'000, SceneLaunchKind::pending, a, SceneLaunchSource::hand},
                                           {start, SceneLaunchKind::started, a, SceneLaunchSource::hand}};
            if (k == Case::loop) {
                want.push_back({bars[5], a, 0, 2, 0, 2, a}); // counts again
                want.push_back({bars[6], a, 1, 2, 0, 2, a});
            } else {
                scenes.push_back({end, SceneLaunchKind::pending, expect, SceneLaunchSource::follow});
                scenes.push_back({end, SceneLaunchKind::stopped, a, SceneLaunchSource::hand});
                if (expect != no_scene) {
                    scenes.push_back({end, SceneLaunchKind::started, expect, SceneLaunchSource::follow});
                    want.push_back({end, expect, 0, 1, 0, 1, expect});
                    want.push_back({bars[6], expect, 0, 1, 0, 1, expect}); // B and C loop: 1 bar
                }
            }
            std::vector<PositionAt> got = positions(r.events);
            std::vector<PositionAt> got_until;
            for (const PositionAt& p : got) {
                if (std::get<0>(p) <= bars[6]) {
                    got_until.push_back(p);
                }
            }
            CHECK(got_until == want);
            CHECK(scene_events(r.events) == scenes);

            // The tracks switch on the end's frame, together.
            std::set<std::tuple<ClipLaunchKind, int, ClipId>> at_end;
            for (const auto& [frame, kind2, track, clip] : launches(r.events, start + 1)) {
                CHECK(frame == end);
                at_end.insert({kind2, track, clip});
            }
            using L = std::set<std::tuple<ClipLaunchKind, int, ClipId>>;
            switch (k) {
            case Case::loop:
                CHECK(at_end.empty()); // LOOP stays: no launch at all
                CHECK(first_on(r.events, end).first == end);
                break;
            case Case::next:
                CHECK(at_end == L{{ClipLaunchKind::pending, 0, b0},
                                  {ClipLaunchKind::pending, 1, no_clip},
                                  {ClipLaunchKind::stopped, 0, a0},
                                  {ClipLaunchKind::stopped, 1, a1},
                                  {ClipLaunchKind::started, 0, b0}});
                CHECK(first_on(r.events, end) == std::pair<std::int64_t, int>{end, 64});
                break;
            case Case::go_to:
                CHECK(at_end == L{{ClipLaunchKind::pending, 0, no_clip},
                                  {ClipLaunchKind::pending, 1, c1},
                                  {ClipLaunchKind::stopped, 0, a0},
                                  {ClipLaunchKind::stopped, 1, a1},
                                  {ClipLaunchKind::started, 1, c1}});
                CHECK(first_on(r.events, end) == std::pair<std::int64_t, int>{end, 67});
                break;
            case Case::next_last:
            case Case::go_to_deleted:
            case Case::stop:
                CHECK(at_end == L{{ClipLaunchKind::pending, 0, no_clip},
                                  {ClipLaunchKind::pending, 1, no_clip},
                                  {ClipLaunchKind::stopped, 0, a0},
                                  {ClipLaunchKind::stopped, 1, a1}});
                CHECK(first_on(r.events, end).first == -1); // silence after
                CHECK(engine.track_clip(0).playing == no_clip);
                CHECK(engine.track_clip(1).playing == no_clip);
                break;
            }
            check_balanced(r.events, expect == no_scene);
            const SceneLaunchState st = engine.scene_launch_state();
            CHECK(st.playing == expect);
            CHECK_FALSE(st.waiting());
        }
    }
}

TEST_CASE("follow actions: AUTO is the longest clip; an empty scene counts 1 bar; repeat counts",
          "[scene-follow][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    dc_instrument(engine, 0);
    dc_instrument(engine, 1);
    const ClipId one = engine.clip_store().create(clip_beats(60, 1));
    const ClipId three = engine.clip_store().create(clip_beats(62, 3));
    // AUTO (3 bars, the longest) x2 -> EMPTY (AUTO: 1 bar) x3 -> LAST (1 bar, STOP).
    const SceneId a = engine.create_scene(scene_of({one, three}, SceneContents::auto_bars, SceneThen::next, 2));
    const SceneId e = engine.create_scene(scene_of({no_clip, no_clip}, SceneContents::auto_bars, SceneThen::next, 3));
    const SceneId last = engine.create_scene(scene_of({one, no_clip}, 1, SceneThen::stop));
    REQUIRE(engine.scene_length_bars(a) == 3);
    REQUIRE(engine.scene_length_bars(e) == 1);
    // 120 BPM: a bar is 96000 frames.
    const Rendered r = render(engine, 12 * 96'000 + 1000, BlockSizes::random(1, 256, 5),
                              {{0, Command::make_transport(TransportAction::start)}, {0, launch_scene(engine, a)}});
    const std::vector<SceneAt> scenes = scene_events(r.events);
    std::vector<std::tuple<std::int64_t, SceneLaunchKind, SceneId>> started;
    for (const auto& [frame, kind, scene, source] : scenes) {
        if (kind != SceneLaunchKind::pending) {
            started.emplace_back(frame, kind, scene);
        }
    }
    CHECK(started == std::vector<std::tuple<std::int64_t, SceneLaunchKind, SceneId>>{
                         {0, SceneLaunchKind::started, a},
                         {6 * 96'000, SceneLaunchKind::stopped, a},
                         {6 * 96'000, SceneLaunchKind::started, e},
                         {9 * 96'000, SceneLaunchKind::stopped, e},
                         {9 * 96'000, SceneLaunchKind::started, last},
                         {10 * 96'000, SceneLaunchKind::stopped, last}});
    std::vector<PositionAt> want;
    for (int i = 0; i < 6; ++i) {
        want.emplace_back(i * 96'000, a, i % 3, 3, i / 3, 2, e);
    }
    for (int i = 0; i < 3; ++i) {
        want.emplace_back((6 + i) * 96'000, e, 0, 1, i, 3, last);
    }
    want.emplace_back(9 * 96'000, last, 0, 1, 0, 1, no_scene);
    CHECK(positions(r.events) == want);
    check_balanced(r.events, true);
    CHECK(engine.scene_launch_state().playing == no_scene);
}

TEST_CASE("follow actions: a hand launch overrides THEN; a start off the bar line has a lead-in",
          "[scene-follow][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    dc_instrument(engine, 0);
    const ClipId x = engine.clip_store().create(clip_beats(60));
    const ClipId y = engine.clip_store().create(clip_beats(64));
    const ClipId z = engine.clip_store().create(clip_beats(67));
    const SceneId a = engine.create_scene(scene_of({x}, 2, SceneThen::next));
    const SceneId b = engine.create_scene(scene_of({y}, 1, SceneThen::loop));
    const SceneId c = engine.create_scene(scene_of({z}, 1, SceneThen::loop));
    Script script = {{0, Command::make_transport(TransportAction::start)}, {0, launch_scene(engine, a)}};

    SECTION("a hand launch landing on the end's bar line: it, not THEN")
    {
        script.push_back({150'000, launch_scene(engine, c)}); // bar quantize: bar 2, A's end
        const Rendered r = render(engine, 400'000, BlockSizes::fixed(256), script);
        CHECK(scene_events(r.events) == std::vector<SceneAt>{
                                            {0, SceneLaunchKind::pending, a, SceneLaunchSource::hand},
                                            {0, SceneLaunchKind::started, a, SceneLaunchSource::hand},
                                            {150'000, SceneLaunchKind::pending, c, SceneLaunchSource::hand},
                                            {192'000, SceneLaunchKind::stopped, a, SceneLaunchSource::hand},
                                            {192'000, SceneLaunchKind::started, c, SceneLaunchSource::hand}});
        CHECK(engine.scene_launch_state().playing == c);
    }
    SECTION("a hand launch mid-scene: the new scene counts from its start")
    {
        script.push_back({100'000, launch_scene(engine, c, LaunchQuantize::beat)}); // beat 5: bar 1, beat 1
        const Rendered r = render(engine, 400'000, BlockSizes::fixed(256), script);
        CHECK(scene_events(r.events) == std::vector<SceneAt>{
                                            {0, SceneLaunchKind::pending, a, SceneLaunchSource::hand},
                                            {0, SceneLaunchKind::started, a, SceneLaunchSource::hand},
                                            {100'000, SceneLaunchKind::pending, c, SceneLaunchSource::hand},
                                            {120'000, SceneLaunchKind::stopped, a, SceneLaunchSource::hand},
                                            {120'000, SceneLaunchKind::started, c, SceneLaunchSource::hand}});
        // C started off the bar line: a lead-in to bar 2 (not counted), then
        // its 1 bar from there: LOOP at bar 3.
        const std::vector<PositionAt> p = positions(r.events);
        CHECK(p == std::vector<PositionAt>{{0, a, 0, 2, 0, 1, b},
                                           {96'000, a, 1, 2, 0, 1, b},
                                           {120'000, c, 0, 1, 0, 1, c},
                                           {288'000, c, 0, 1, 0, 1, c},
                                           {384'000, c, 0, 1, 0, 1, c}});
    }
    SECTION("a follow launch to a scene launched off the bar line: NEXT after the lead-in and its length")
    {
        script = {{0, Command::make_transport(TransportAction::start)},
                  {30'000, launch_scene(engine, a, LaunchQuantize::beat)}}; // starts at 48000 (beat 2)
        const Rendered r = render(engine, 400'000, BlockSizes::fixed(256), script);
        // Lead-in to 96000, then 2 bars: B at 288000.
        const std::vector<SceneAt> s = scene_events(r.events);
        REQUIRE(s.size() == 5);
        CHECK(s[1] == SceneAt{48'000, SceneLaunchKind::started, a, SceneLaunchSource::hand});
        CHECK(s[4] == SceneAt{288'000, SceneLaunchKind::started, b, SceneLaunchSource::follow});
        CHECK(first_on(r.events, 288'000) == std::pair<std::int64_t, int>{288'000, 64});
    }
}

TEST_CASE("follow actions: edits count from the next bar line; the transport's stop starts the count again",
          "[scene-follow][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    dc_instrument(engine, 0);
    const ClipId x = engine.clip_store().create(clip_beats(60));
    const ClipId y = engine.clip_store().create(clip_beats(64));
    const SceneId a = engine.create_scene(scene_of({x}, 8, SceneThen::next));
    const SceneId b = engine.create_scene(scene_of({y}, 1, SceneThen::loop));
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    REQUIRE(engine.launch_scene(a));
    std::vector<Event> events;
    const auto run = [&](std::int64_t frames) {
        const Rendered r = render(engine, frames, BlockSizes::fixed(256), {});
        events.insert(events.end(), r.events.begin(), r.events.end());
    };
    run(250'000); // bar 2 of 8
    CHECK(engine.scene_launch_state().playing == a);

    SECTION("shortened to 2 bars while past them: THEN on the next bar line")
    {
        SceneContents c = engine.scene_store().get(a)->contents();
        c.bars = 2;
        REQUIRE(engine.edit_scene(a, c));
        events.clear();
        run(50'000); // past bar 3 (288000)
        CHECK(engine.scene_launch_state().playing == b);
        CHECK(std::get<0>(scene_events(events).back()) == 288'000);
    }
    SECTION("STOP and PLAY: the scene starts again on PLAY's bar line and counts from there")
    {
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::stop)));
        run(10'000);
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        events.clear();
        run(10 * 96'000);
        const std::vector<SceneAt> s = scene_events(events);
        REQUIRE(s.size() >= 2);
        const std::int64_t play = std::get<0>(s.front());
        CHECK(s.front() == SceneAt{play, SceneLaunchKind::started, a, SceneLaunchSource::hand});
        CHECK(s.back() == SceneAt{play + 8 * 96'000, SceneLaunchKind::started, b, SceneLaunchSource::follow});
    }
    SECTION("a scene deleted while it plays has no follow action: it plays on")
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

TEST_CASE("follow actions: scenes following each other on 16 tracks don't allocate or lock on the audio thread",
          "[scene-follow][engine][realtime][rt-guard]")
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
            c.bars = 1 + static_cast<std::uint32_t>(t % 2);
            for (ClipTick s = 0; s < c.bars * 3840; s += 480) {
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
            const SceneThen then = k == 5 ? SceneThen::go_to : SceneThen::next;
            scenes.push_back(engine.create_scene(
                scene_of(slots, k % 2 == 0 ? SceneContents::auto_bars : 1, then, 1 + static_cast<std::uint32_t>(k % 2))));
        }
        SceneContents last = engine.scene_store().get(scenes[5])->contents();
        last.go_to = scenes[0]; // the six go round
        REQUIRE(engine.edit_scene(scenes[5], last));
        REQUIRE(engine.push_command(Command::make_set_tempo(240.0)));
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        REQUIRE(engine.launch_scene(scenes[0]));
        std::vector<float> l(128), r(128);
        float* outputs[] = {l.data(), r.data()};
        Event e{};
        std::size_t follows = 0;
        for (int b = 0; b < 12000; ++b) {
            if (b % 1999 == 500) {
                REQUIRE(engine.launch_scene(scenes[static_cast<std::size_t>(b) % scenes.size()])); // by hand
            }
            if (b == 6000) {
                REQUIRE(engine.push_command(Command::make_transport(TransportAction::stop)));
            }
            if (b == 6100) {
                REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
            }
            engine.render(outputs, 2, 128);
            while (engine.pop_event(e)) {
                follows += e.type == EventType::scene_launch &&
                                   e.payload.scene_launch.kind == SceneLaunchKind::started &&
                                   e.payload.scene_launch.source == static_cast<std::uint8_t>(SceneLaunchSource::follow)
                               ? 1u
                               : 0u;
            }
        }
        CHECK(log.total() == 0);
        CHECK(follows > 8);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
