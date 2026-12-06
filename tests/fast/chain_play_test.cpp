// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Playing the SONG CHAIN (issue #145, ADR 0170, 0171): each step's scene
// launches through the scene launch path (source chain) on the bar line
// where the step before it ends; steps are counted on the grid's bar lines;
// the end STOPs the transport (or LOOPs); jumps, HELD and RESUME land on the
// next bar line; chain_position events say where it is. Offline renders.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/chain.hpp>
#include <pun/engine/clip.hpp>
#include <pun/engine/clock.hpp>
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
constexpr std::int64_t bar = 96'000; // 120 BPM, 4/4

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

SceneContents scene_of(std::vector<ClipId> slots, std::uint32_t bars = 1)
{
    SceneContents s;
    s.slots = std::move(slots);
    s.beats = bars * 4;
    return s;
}

Command chain_cmd(ChainAction action, std::uint16_t step = 0)
{
    return Command::make_chain(action, step);
}

// (frame, kind, scene, source)
using SceneAt = std::tuple<std::int64_t, SceneLaunchKind, SceneId, SceneLaunchSource>;

std::vector<SceneAt> scene_events(const std::vector<Event>& events, SceneLaunchKind kind)
{
    std::vector<SceneAt> out;
    for (const Event& e : events) {
        if (e.type == EventType::scene_launch && e.payload.scene_launch.kind == kind) {
            const auto& s = e.payload.scene_launch;
            out.emplace_back(e.sample_time, s.kind, s.scene, static_cast<SceneLaunchSource>(s.source));
        }
    }
    return out;
}

// (frame, scene) of every scene start.
std::vector<std::pair<std::int64_t, SceneId>> starts(const std::vector<Event>& events)
{
    std::vector<std::pair<std::int64_t, SceneId>> out;
    for (const auto& [frame, kind, scene, source] : scene_events(events, SceneLaunchKind::started)) {
        out.emplace_back(frame, scene);
    }
    return out;
}

// (frame, step, bar, pass, flags & 7)
using ChainAt = std::tuple<std::int64_t, int, int, int, int>;

std::vector<ChainAt> chain_events(const std::vector<Event>& events)
{
    std::vector<ChainAt> out;
    for (const Event& e : events) {
        if (e.type == EventType::chain_position) {
            const ChainPositionEvent& c = e.payload.chain_position;
            out.emplace_back(e.sample_time, c.step, c.bar, c.pass, c.flags & 7);
        }
    }
    return out;
}

// (frame, next kind, next, elapsed, total)
using ChainTimeAt = std::tuple<std::int64_t, ChainPositionEvent::Next, int, int, int>;

std::vector<ChainTimeAt> chain_times(const std::vector<Event>& events)
{
    std::vector<ChainTimeAt> out;
    for (const Event& e : events) {
        if (e.type == EventType::chain_position) {
            const ChainPositionEvent& c = e.payload.chain_position;
            out.emplace_back(e.sample_time, c.next_kind(), c.next, c.elapsed, c.total);
        }
    }
    return out;
}

// Frames the transport started (true) or stopped (false) at.
std::vector<std::pair<std::int64_t, bool>> transports(const std::vector<Event>& events)
{
    std::vector<std::pair<std::int64_t, bool>> out;
    bool playing = false;
    for (const Event& e : events) {
        if (e.type == EventType::transport && e.payload.transport.playing != playing) {
            playing = e.payload.transport.playing;
            out.emplace_back(e.sample_time, playing);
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
    for (const auto& [b, frame] : frames) {
        out.push_back(frame);
    }
    return out;
}

constexpr int P = ChainPositionEvent::playing;
constexpr int H = ChainPositionEvent::held;
constexpr int Q = ChainPositionEvent::cued;

// An engine with two tracks of sound, three scenes (one clip each on track
// 0) and one more for hand launches; renders in chunks, collecting events.
struct Rig {
    explicit Rig(EngineConfig config = manual_config()) : engine(config)
    {
        engine.set_master_limit_on(false);
        engine.prepare(rate, 256);
        dc_instrument(engine, 0);
        dc_instrument(engine, 1);
        clips = {engine.clip_store().create(clip_beats(60)), engine.clip_store().create(clip_beats(62)),
                 engine.clip_store().create(clip_beats(64)), engine.clip_store().create(clip_beats(67))};
        for (const ClipId c : clips) {
            scenes.push_back(engine.create_scene(scene_of({c, no_clip})));
        }
    }

    // Renders up to engine frame `to` (fixed 256-frame blocks unless given).
    void run_to(std::int64_t to, BlockSizes blocks = BlockSizes::fixed(256), Script script = {})
    {
        std::vector<Event> got;
        OfflineRenderOptions options;
        options.channels = 1;
        options.blocks = std::move(blocks);
        options.events = &got;
        options.script = std::move(script);
        (void)pun::test::render_offline(engine, to - at, options);
        REQUIRE(engine.dropped_events() == 0);
        events.insert(events.end(), got.begin(), got.end());
        at = to;
    }

    void steps(std::initializer_list<std::tuple<std::size_t, std::uint32_t, std::uint32_t>> list)
    {
        for (const auto& [scene, length, repeat] : list) {
            REQUIRE(engine.append_chain_step(scenes[scene], length, repeat));
        }
    }

    Engine engine;
    std::vector<ClipId> clips;
    std::vector<SceneId> scenes;
    std::vector<Event> events;
    std::int64_t at = 0;
};

// A transport that starts at once, off the grid's bar line (an outside
// clock joining mid-bar): beats every 24000 frames (120 BPM), 4 to the bar.
class InstantClock final : public Clock {
public:
    void prepare(double) override {}
    [[nodiscard]] TransportState state() const noexcept override
    {
        TransportState s;
        s.sample_position = frame_;
        s.beat_position = playing_ ? static_cast<double>(frame_) / 24000.0 : 0.0;
        s.playing = playing_;
        return s;
    }
    [[nodiscard]] GridState grid() const noexcept override
    {
        GridState g;
        g.next_beat = (frame_ + 23999) / 24000;
        g.frames_to_next_beat = g.next_beat * 24000 - frame_;
        g.beat_position = static_cast<double>(frame_) / 24000.0;
        g.beat_frames = 24000;
        return g;
    }
    void advance(std::uint32_t frames) noexcept override { frame_ += frames; }
    bool start() noexcept override
    {
        const bool was = playing_;
        playing_ = true;
        return !was;
    }
    bool stop() noexcept override
    {
        const bool was = playing_;
        playing_ = false;
        return was;
    }
    bool set_tempo(double) noexcept override { return false; }

private:
    std::int64_t frame_ = 0;
    bool playing_ = false;
};

} // namespace

TEST_CASE("chain play: each step launches on the bar line where the one before ends, at any block size",
          "[chain-play][engine]")
{
    for (int kind = 0; kind < 3; ++kind) {
        INFO("blocks " << kind);
        Rig rig;
        // A for 2 bars, B 1 bar x2, A again for 1: 5 bars, then STOP.
        rig.steps({{0, 2, 1}, {1, 1, 2}, {0, 1, 1}});
        const SceneId a = rig.scenes[0];
        const SceneId b = rig.scenes[1];
        const BlockSizes blocks = kind == 0   ? BlockSizes::random(1, 512, 17)
                                  : kind == 1 ? BlockSizes::cycle({7, 333, 64, 2, 511})
                                              : BlockSizes::fixed(256);
        rig.run_to(1'000'000, blocks,
                   {{0, Command::make_set_tempo(133.7)},
                    {0, Command::make_transport(TransportAction::start)},
                    {10'000, chain_cmd(ChainAction::play, 0)}});
        const std::vector<std::int64_t> bars = bar_frames(rig.events);
        REQUIRE(bars.size() >= 7);

        CHECK(scene_events(rig.events, SceneLaunchKind::started) ==
              std::vector<SceneAt>{{bars[1], SceneLaunchKind::started, a, SceneLaunchSource::chain},
                                   {bars[3], SceneLaunchKind::started, b, SceneLaunchSource::chain},
                                   {bars[5], SceneLaunchKind::started, a, SceneLaunchSource::chain}});
        CHECK(chain_events(rig.events) == std::vector<ChainAt>{{10'000, 0, 0, 0, P | Q},
                                                               {bars[1], 0, 0, 0, P},
                                                               {bars[2], 0, 1, 0, P},
                                                               {bars[3], 1, 0, 0, P},
                                                               {bars[4], 1, 0, 1, P},
                                                               {bars[5], 2, 0, 0, P},
                                                               {bars[6], 0, 0, 0, 0}});
        using N = ChainPositionEvent::Next;
        CHECK(chain_times(rig.events) == std::vector<ChainTimeAt>{{10'000, N::step, 0, 0, 5},
                                                                  {bars[1], N::step, 1, 0, 5},
                                                                  {bars[2], N::step, 1, 1, 5},
                                                                  {bars[3], N::step, 2, 2, 5},
                                                                  {bars[4], N::step, 2, 3, 5},
                                                                  {bars[5], N::end, 0, 4, 5},
                                                                  {bars[6], N::none, 0, 0, 0}});
        // The end: the transport STOPs on the last step's bar line.
        CHECK(transports(rig.events) == std::vector<std::pair<std::int64_t, bool>>{{0, true}, {bars[6], false}});
        CHECK_FALSE(rig.engine.clock().state().playing);
        CHECK(rig.engine.chain_position().flags == 0);
        // Clip notes stop there.
        for (const Event& e : rig.events) {
            if (e.type == EventType::clip_note && e.payload.clip_note.on) {
                CHECK(e.sample_time < bars[6]);
            }
        }
    }
}

TEST_CASE("chain play: with the transport stopped, the transport starts and step 1 launches at its start",
          "[chain-play][engine]")
{
    Rig rig;
    rig.steps({{0, 1, 1}, {1, 1, 1}});
    const SceneId a = rig.scenes[0];
    const SceneId b = rig.scenes[1];

    SECTION("on a bar line: at once")
    {
        REQUIRE(rig.engine.play_chain());
        rig.run_to(4 * bar);
        CHECK(starts(rig.events) == std::vector<std::pair<std::int64_t, SceneId>>{{0, a}, {bar, b}});
        CHECK(transports(rig.events) == std::vector<std::pair<std::int64_t, bool>>{{0, true}, {2 * bar, false}});
    }
    SECTION("mid-bar: with the transport, on the next bar line (001.1)")
    {
        rig.run_to(50'000);
        REQUIRE(rig.engine.play_chain());
        rig.run_to(5 * bar);
        CHECK(starts(rig.events) == std::vector<std::pair<std::int64_t, SceneId>>{{bar, a}, {2 * bar, b}});
        CHECK(transports(rig.events) == std::vector<std::pair<std::int64_t, bool>>{{bar, true}, {3 * bar, false}});
    }
    SECTION("with a count-in: after it, as PLAY")
    {
        REQUIRE(rig.engine.set_count_in_bars(1));
        rig.run_to(50'000);
        REQUIRE(rig.engine.play_chain());
        rig.run_to(5 * bar);
        CHECK(starts(rig.events) == std::vector<std::pair<std::int64_t, SceneId>>{{2 * bar, a}, {3 * bar, b}});
        CHECK(transports(rig.events) == std::vector<std::pair<std::int64_t, bool>>{{2 * bar, true}, {4 * bar, false}});
    }
    SECTION("an empty chain, or a step past the end: nothing")
    {
        CHECK_FALSE(rig.engine.play_chain(2));
        REQUIRE(rig.engine.push_command(chain_cmd(ChainAction::play, 7)));
        rig.run_to(2 * bar);
        CHECK(starts(rig.events).empty());
        CHECK(chain_events(rig.events).empty());
        CHECK_FALSE(rig.engine.clock().state().playing);
    }
}

TEST_CASE("chain play: a step started off a bar line has an uncounted lead-in", "[chain-play][engine]")
{
    InstantClock clock;
    EngineConfig config = manual_config();
    config.clock = &clock;
    Rig rig(config);
    rig.steps({{0, 1, 1}, {1, 1, 1}});
    // The transport starts at 30000, mid-bar: A at once, its lead-in to
    // 96000 not counted, then its bar; B at 192000; the end at 288000.
    rig.run_to(4 * bar, BlockSizes::random(1, 300, 3), {{30'000, chain_cmd(ChainAction::play, 0)}});
    CHECK(starts(rig.events) ==
          std::vector<std::pair<std::int64_t, SceneId>>{{30'000, rig.scenes[0]}, {2 * bar, rig.scenes[1]}});
    CHECK(chain_events(rig.events) == std::vector<ChainAt>{{30'000, 0, 0, 0, P | Q},
                                                           {30'000, 0, 0, 0, P},
                                                           {bar, 0, 0, 0, P},
                                                           {2 * bar, 1, 0, 0, P},
                                                           {3 * bar, 0, 0, 0, 0}});
    CHECK_FALSE(clock.state().playing);
}

TEST_CASE("chain play: an AUTO step's length is taken when it starts", "[chain-play][engine]")
{
    Rig rig;
    const ClipId one = rig.engine.clip_store().create(clip_beats(60, 1));
    const ClipId three = rig.engine.clip_store().create(clip_beats(62, 3));
    const SceneId s = rig.engine.create_scene(scene_of({one, three}, SceneContents::auto_beats));
    REQUIRE(rig.engine.append_chain_step(s));
    REQUIRE(rig.engine.append_chain_step(rig.scenes[1]));
    REQUIRE(rig.engine.play_chain());
    rig.run_to(150'000);
    // The 3-bar clip grows to 4 while the step plays: the step stays 3 bars.
    REQUIRE(rig.engine.edit_clip_contents(three, clip_beats(62, 4)));
    REQUIRE(rig.engine.scene_length_bars(s) == 4);
    rig.run_to(6 * bar);
    CHECK(starts(rig.events) == std::vector<std::pair<std::int64_t, SceneId>>{{0, s}, {3 * bar, rig.scenes[1]}});
    for (const Event& e : rig.events) {
        if (e.type == EventType::chain_position && e.sample_time < 3 * bar && e.payload.chain_position.step_id != no_chain_step) {
            CHECK(e.payload.chain_position.bars == 3);
        }
    }
}

TEST_CASE("chain play: LOOP goes back to step 1; the same scene twice relaunches it", "[chain-play][engine]")
{
    Rig rig;
    const SceneId a = rig.scenes[0];
    const SceneId b = rig.scenes[1];

    SECTION("LOOP")
    {
        rig.steps({{0, 1, 1}, {1, 2, 1}});
        REQUIRE(rig.engine.set_chain_loop(true));
        REQUIRE(rig.engine.play_chain());
        rig.run_to(7 * bar + 1000);
        CHECK(starts(rig.events) == std::vector<std::pair<std::int64_t, SceneId>>{
                                        {0, a}, {bar, b}, {3 * bar, a}, {4 * bar, b}, {6 * bar, a}, {7 * bar, b}});
        CHECK(transports(rig.events) == std::vector<std::pair<std::int64_t, bool>>{{0, true}});
        const ChainPositionEvent st = rig.engine.chain_position();
        CHECK(st.is_playing());
        CHECK(st.step == 1);
        CHECK(st.next_kind() == ChainPositionEvent::Next::loop);
        CHECK(st.next == 0);
        CHECK(st.total == 3);
        CHECK(st.elapsed == 1);
    }
    SECTION("the same scene in two steps: it restarts on the bar line between them")
    {
        rig.steps({{0, 1, 1}, {0, 1, 1}});
        REQUIRE(rig.engine.play_chain());
        rig.run_to(3 * bar);
        CHECK(starts(rig.events) == std::vector<std::pair<std::int64_t, SceneId>>{{0, a}, {bar, a}});
        CHECK(scene_events(rig.events, SceneLaunchKind::stopped).front() ==
              SceneAt{bar, SceneLaunchKind::stopped, a, SceneLaunchSource::chain});
        int relaunched = 0;
        for (const Event& e : rig.events) {
            relaunched += e.type == EventType::clip_launch && e.sample_time == bar &&
                                  e.payload.clip_launch.kind == ClipLaunchKind::started &&
                                  e.payload.clip_launch.track == 0 && e.payload.clip_launch.clip == rig.clips[0]
                              ? 1
                              : 0;
        }
        CHECK(relaunched == 1);
        CHECK(transports(rig.events) == std::vector<std::pair<std::int64_t, bool>>{{0, true}, {2 * bar, false}});
    }
}

TEST_CASE("chain play: jump, next and previous land on the next bar line", "[chain-play][engine]")
{
    Rig rig;
    rig.steps({{0, 4, 1}, {1, 4, 1}, {2, 4, 1}});
    const SceneId a = rig.scenes[0];
    const SceneId b = rig.scenes[1];
    const SceneId c = rig.scenes[2];
    REQUIRE(rig.engine.play_chain());
    rig.run_to(130'000);
    REQUIRE(rig.engine.chain_jump(2));
    rig.run_to(140'000);
    ChainPositionEvent st = rig.engine.chain_position();
    CHECK(st.is_cued());
    CHECK(st.next == 2);
    CHECK(st.step == 0);
    rig.run_to(200'000);
    // NEXT on the last step without LOOP: nothing.
    REQUIRE(rig.engine.chain_next());
    rig.run_to(300'000);
    // PREVIOUS: B on the next bar line.
    REQUIRE(rig.engine.chain_previous());
    rig.run_to(400'000);
    // PREVIOUS (B -> A, cued) then NEXT from the cued step (A -> B).
    REQUIRE(rig.engine.chain_previous());
    REQUIRE(rig.engine.chain_next());
    rig.run_to(500'000);
    CHECK(starts(rig.events) ==
          std::vector<std::pair<std::int64_t, SceneId>>{{0, a}, {2 * bar, c}, {4 * bar, b}, {5 * bar, b}});
    st = rig.engine.chain_position();
    CHECK(st.step == 1);
    CHECK(st.bar == 0);
    CHECK(st.elapsed == 4);
    CHECK(st.total == 12);

    SECTION("with LOOP, NEXT on the last step goes to step 1, PREVIOUS on step 1 to the last")
    {
        REQUIRE(rig.engine.set_chain_loop(true));
        REQUIRE(rig.engine.chain_jump(2));
        rig.run_to(6 * bar + 1000);
        REQUIRE(rig.engine.chain_next());
        rig.run_to(7 * bar + 1000);
        REQUIRE(rig.engine.chain_previous());
        rig.run_to(8 * bar + 1000);
        const auto s = starts(rig.events);
        REQUIRE(s.size() == 7);
        CHECK(s[4] == std::pair<std::int64_t, SceneId>{6 * bar, c});
        CHECK(s[5] == std::pair<std::int64_t, SceneId>{7 * bar, a});
        CHECK(s[6] == std::pair<std::int64_t, SceneId>{8 * bar, c});
    }
}

TEST_CASE("chain play: a hand scene launch HOLDs the chain; RESUME rejoins at the step after", "[chain-play][engine]")
{
    Rig rig;
    rig.steps({{0, 2, 1}, {1, 2, 1}, {2, 2, 1}});
    const SceneId a = rig.scenes[0];
    const SceneId b = rig.scenes[1];
    const SceneId c = rig.scenes[2];
    const SceneId h = rig.scenes[3];
    REQUIRE(rig.engine.play_chain());
    rig.run_to(150'000);
    REQUIRE(rig.engine.launch_scene(h));
    rig.run_to(500'000);
    // A's end (192000) launched nothing: H, by hand, loops.
    CHECK(scene_events(rig.events, SceneLaunchKind::started) ==
          std::vector<SceneAt>{{0, SceneLaunchKind::started, a, SceneLaunchSource::chain},
                               {2 * bar, SceneLaunchKind::started, h, SceneLaunchSource::hand}});
    ChainPositionEvent st = rig.engine.chain_position();
    CHECK(st.is_playing());
    CHECK(st.is_held());
    CHECK(st.step == 0);
    CHECK(st.next == 1);
    std::vector<ChainAt> held;
    for (const ChainAt& p : chain_events(rig.events)) {
        if (std::get<0>(p) >= 150'000) {
            held.push_back(p);
        }
    }
    CHECK(held == std::vector<ChainAt>{{150'000, 0, 1, 0, P | H}}); // nothing counted while HELD

    SECTION("RESUME: B on the next bar line, then on")
    {
        REQUIRE(rig.engine.chain_resume());
        rig.run_to(9 * bar);
        const auto s = starts(rig.events);
        CHECK(s == std::vector<std::pair<std::int64_t, SceneId>>{{0, a}, {2 * bar, h}, {6 * bar, b}, {8 * bar, c}});
        CHECK(scene_events(rig.events, SceneLaunchKind::started).back() ==
              SceneAt{8 * bar, SceneLaunchKind::started, c, SceneLaunchSource::chain});
        CHECK_FALSE(rig.engine.chain_position().is_held());
    }
    SECTION("a jump while HELD rejoins there")
    {
        REQUIRE(rig.engine.chain_jump(2));
        rig.run_to(7 * bar);
        CHECK(starts(rig.events).back() == std::pair<std::int64_t, SceneId>{6 * bar, c});
        CHECK_FALSE(rig.engine.chain_position().is_held());
    }
    SECTION("STOP ALL while HELD stops the chain")
    {
        REQUIRE(rig.engine.stop_all());
        rig.run_to(9 * bar);
        CHECK(starts(rig.events).size() == 2);
        CHECK(rig.engine.chain_position().flags == 0);
        REQUIRE(rig.engine.chain_resume()); // nothing to resume
        rig.run_to(11 * bar);
        CHECK(starts(rig.events).size() == 2);
    }
}

TEST_CASE("chain play: a single cell launch doesn't hold; the next step replaces it", "[chain-play][engine]")
{
    Rig rig;
    rig.steps({{0, 2, 1}, {1, 2, 1}});
    REQUIRE(rig.engine.play_chain());
    rig.run_to(50'000);
    REQUIRE(rig.engine.launch_cell(rig.scenes[3], 0)); // its clip on track 0 at 96000
    rig.run_to(100'000);
    CHECK(rig.engine.track_clip(0).playing == rig.clips[3]);
    CHECK_FALSE(rig.engine.chain_position().is_held());
    rig.run_to(200'000);
    CHECK(starts(rig.events) == std::vector<std::pair<std::int64_t, SceneId>>{{0, rig.scenes[0]}, {2 * bar, rig.scenes[1]}});
    CHECK(rig.engine.track_clip(0).playing == rig.clips[1]);
}

TEST_CASE("chain play: edits while it plays count from the next bar line", "[chain-play][engine]")
{
    Rig rig;
    const SceneId a = rig.scenes[0];
    const SceneId b = rig.scenes[1];

    SECTION("the playing step deleted: it ends on the next bar line, the step now at its place plays")
    {
        rig.steps({{0, 4, 1}, {1, 4, 1}, {2, 4, 1}});
        const ChainStepId b_id = rig.engine.chain().steps[1].id;
        REQUIRE(rig.engine.play_chain());
        rig.run_to(150'000);
        REQUIRE(rig.engine.delete_chain_step(0));
        rig.run_to(300'000);
        CHECK(starts(rig.events) == std::vector<std::pair<std::int64_t, SceneId>>{{0, a}, {2 * bar, b}});
        const ChainPositionEvent st = rig.engine.chain_position();
        CHECK(st.step == 0);
        CHECK(st.step_id == b_id);
        CHECK(st.bar == 1);
    }
    SECTION("shortened below the bars it has played: it ends on the next bar line")
    {
        rig.steps({{0, 8, 1}, {1, 1, 1}});
        REQUIRE(rig.engine.play_chain());
        rig.run_to(350'000); // 3 bars played
        REQUIRE(rig.engine.set_chain_step_length(0, 2));
        rig.run_to(5 * bar);
        CHECK(starts(rig.events) == std::vector<std::pair<std::int64_t, SceneId>>{{0, a}, {4 * bar, b}});
    }
    SECTION("lengthened: it plays on to its new length")
    {
        rig.steps({{0, 2, 1}, {1, 1, 1}});
        REQUIRE(rig.engine.play_chain());
        rig.run_to(150'000);
        REQUIRE(rig.engine.set_chain_step_length(0, 4));
        rig.run_to(5 * bar);
        CHECK(starts(rig.events) == std::vector<std::pair<std::int64_t, SceneId>>{{0, a}, {4 * bar, b}});
    }
    SECTION("a repeat added: the step plays its passes")
    {
        rig.steps({{0, 1, 1}, {1, 1, 1}});
        REQUIRE(rig.engine.play_chain());
        rig.run_to(50'000);
        REQUIRE(rig.engine.set_chain_step_repeat(0, 3));
        rig.run_to(4 * bar);
        CHECK(starts(rig.events) == std::vector<std::pair<std::int64_t, SceneId>>{{0, a}, {3 * bar, b}});
        CHECK(chain_events(rig.events)[3] == ChainAt{2 * bar, 0, 0, 2, P});
    }
}

TEST_CASE("chain play: transport STOP and STOP ALL stop the chain", "[chain-play][engine]")
{
    Rig rig;
    rig.steps({{0, 1, 1}, {1, 1, 1}, {2, 1, 1}});
    const SceneId a = rig.scenes[0];
    REQUIRE(rig.engine.play_chain());
    rig.run_to(50'000);

    SECTION("STOP; a plain PLAY starts the transport without the chain")
    {
        REQUIRE(rig.engine.push_command(Command::make_transport(TransportAction::stop)));
        rig.run_to(60'000);
        CHECK(chain_events(rig.events).back() == ChainAt{50'000, 0, 0, 0, 0});
        REQUIRE(rig.engine.push_command(Command::make_transport(TransportAction::start)));
        rig.run_to(8 * bar);
        // A starts again with the transport (as a scene does) and loops: no step follows.
        CHECK(starts(rig.events) == std::vector<std::pair<std::int64_t, SceneId>>{{0, a}, {bar, a}});
        CHECK(rig.engine.clock().state().playing);
        CHECK(rig.engine.chain_position().flags == 0);
    }
    SECTION("STOP ALL")
    {
        REQUIRE(rig.engine.stop_all());
        rig.run_to(8 * bar);
        CHECK(chain_events(rig.events).back() == ChainAt{50'000, 0, 0, 0, 0});
        CHECK(starts(rig.events) == std::vector<std::pair<std::int64_t, SceneId>>{{0, a}});
        CHECK(rig.engine.track_clip(0).playing == no_clip);
        CHECK(rig.engine.clock().state().playing);
    }
}

TEST_CASE("chain play: a tempo change mid-step still lands on the bar lines", "[chain-play][engine]")
{
    Rig rig;
    rig.steps({{0, 2, 1}, {1, 2, 1}, {2, 1, 1}});
    rig.run_to(900'000, BlockSizes::random(1, 400, 9),
               {{0, chain_cmd(ChainAction::play, 0)},
                {130'000, Command::make_set_tempo(97.0)},
                {300'000, Command::make_set_tempo(151.0)}});
    const std::vector<std::int64_t> bars = bar_frames(rig.events);
    REQUIRE(bars.size() >= 6);
    CHECK(starts(rig.events) == std::vector<std::pair<std::int64_t, SceneId>>{
                                    {bars[0], rig.scenes[0]}, {bars[2], rig.scenes[1]}, {bars[4], rig.scenes[2]}});
    CHECK(transports(rig.events).back() == std::pair<std::int64_t, bool>{bars[5], false});
    CHECK(bars[2] - bars[1] != bar); // the tempo did change
}

TEST_CASE("chain play: the chain on 16 tracks doesn't allocate or lock on the audio thread",
          "[chain-play][engine][realtime][rt-guard]")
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
        for (std::size_t k = 0; k < 5; ++k) {
            std::vector<ClipId> slots(engine.track_count(), no_clip);
            for (std::size_t t = 0; t < slots.size(); ++t) {
                if ((t + k) % 3 != 0) {
                    slots[t] = ids[(t + k) % ids.size()];
                }
            }
            scenes.push_back(engine.create_scene(scene_of(slots, k % 2 == 0 ? SceneContents::auto_beats : 1)));
        }
        for (std::size_t i = 0; i < 12; ++i) {
            REQUIRE(engine.append_chain_step(scenes[i % scenes.size()], static_cast<std::uint32_t>(i % 3),
                                             1 + static_cast<std::uint32_t>(i % 2)));
        }
        REQUIRE(engine.set_chain_loop(true));
        REQUIRE(engine.push_command(Command::make_set_tempo(240.0)));
        REQUIRE(engine.play_chain());
        std::vector<float> l(128), r(128);
        float* outputs[] = {l.data(), r.data()};
        Event e{};
        std::size_t started = 0;
        std::size_t counted = 0;
        for (int b = 0; b < 12000; ++b) {
            switch (b) {
            case 1500: REQUIRE(engine.chain_jump(7)); break;
            case 2500: REQUIRE(engine.chain_next()); break;
            case 3000: REQUIRE(engine.chain_previous()); break;
            case 4000: REQUIRE(engine.launch_scene(scenes[1])); break; // HELD
            case 5000: REQUIRE(engine.chain_resume()); break;
            case 6000: REQUIRE(engine.launch_cell(scenes[2], 3)); break;
            case 7000: (void)engine.delete_chain_step(engine.chain_position().step); break;
            case 8000: REQUIRE(engine.push_command(Command::make_transport(TransportAction::stop))); break;
            case 8100: REQUIRE(engine.play_chain(3)); break;
            case 10000: REQUIRE(engine.set_chain_loop(false)); break;
            default: break;
            }
            engine.render(outputs, 2, 128);
            while (engine.pop_event(e)) {
                started += e.type == EventType::scene_launch && e.payload.scene_launch.kind == SceneLaunchKind::started
                               ? 1u
                               : 0u;
                counted += e.type == EventType::chain_position ? 1u : 0u;
            }
        }
        CHECK(log.total() == 0);
        CHECK(started >= 10);
        CHECK(counted > 20);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
