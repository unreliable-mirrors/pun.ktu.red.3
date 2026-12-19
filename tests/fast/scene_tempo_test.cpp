// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// A tempo per scene (issue #339, ADR 0370): the tempo jumps, or ramps, from
// the scene's first frame, whatever launched it; beats against arithmetic;
// the same in any block size; a hand tempo, STOP and PLAY, relaunches; a
// clock that refuses; what the set keeps; KEEP PITCH copies made ahead;
// EXPORT's and the chain's time. Offline renders.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/chain.hpp>
#include <pun/engine/clip.hpp>
#include <pun/engine/clock.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/export_render.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/scene.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/engine/tempo_map.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <span>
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

ClipContents clip_of(std::uint8_t pitch, ClipTick length = 240, ClipTick every = 960)
{
    ClipContents c;
    c.beats = 4;
    for (ClipTick s = 0; s < 3840; s += every) {
        ClipNote n;
        n.pitch = pitch;
        n.start = s;
        n.length = length;
        n.velocity = 127;
        c.notes.push_back(n);
    }
    return c;
}

// Frames from a ramp's start to `beat` beats on: the integral of 60 * rate
// / tempo, the tempo going linearly from `from` to `to` over `beats`, and
// staying there.
std::int64_t ramp_frames(double beat, double from, double to, double beats)
{
    const double in = std::min(beat, beats);
    const double k = (to - from) / beats;
    return std::llround(60.0 * rate * (std::log((from + k * in) / from) / k + (beat - in) / to));
}

// Track 0: a DC sound, so a note's edges are exact. Scenes 0.. as given,
// each a bar of its own clip (a note on every beat).
struct Rig {
    explicit Rig(EngineConfig config = manual_config()) : engine(config)
    {
        engine.set_master_limit_on(false);
        engine.prepare(rate, 1024);
        engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 480000), 60,
                                                      pun::test::instant_envelope()));
        clip = engine.clip_store().create(clip_of(60));
    }

    SceneId scene(double bpm = SceneContents::no_tempo, std::uint32_t ramp = 0, std::uint32_t bars = 1)
    {
        SceneContents s;
        s.slots = {clip};
        s.beats = bars * 4;
        s.tempo_bpm = bpm;
        s.ramp_bars = ramp;
        return engine.create_scene(s);
    }

    void run_to(std::int64_t to, BlockSizes blocks = BlockSizes::fixed(256), Script script = {})
    {
        std::vector<Event> got;
        OfflineRenderOptions options;
        options.channels = 1;
        options.blocks = std::move(blocks);
        options.events = &got;
        options.script = std::move(script);
        const auto out = pun::test::render_offline(engine, to - engine.sample_time(), options);
        REQUIRE(engine.dropped_events() == 0);
        events.insert(events.end(), got.begin(), got.end());
        audio.insert(audio.end(), out.channels[0].begin(), out.channels[0].end());
    }

    void play() { REQUIRE(engine.push_command(Command::make_transport(TransportAction::start))); }
    void stop() { REQUIRE(engine.push_command(Command::make_transport(TransportAction::stop))); }

    [[nodiscard]] std::vector<std::int64_t> beats(std::int64_t from = 0) const
    {
        std::vector<std::int64_t> out;
        for (const Event& e : events) {
            if (e.type == EventType::beat && e.sample_time >= from) {
                out.push_back(e.sample_time);
            }
        }
        return out;
    }
    [[nodiscard]] std::vector<std::int64_t> starts() const
    {
        std::vector<std::int64_t> out;
        for (const Event& e : events) {
            if (e.type == EventType::scene_launch && e.payload.scene_launch.kind == SceneLaunchKind::started) {
                out.push_back(e.sample_time);
            }
        }
        return out;
    }
    // The frames a note starts at (the DC sound's edges up).
    [[nodiscard]] std::vector<std::int64_t> edges(std::int64_t from = 0) const
    {
        std::vector<std::int64_t> out;
        for (std::size_t i = static_cast<std::size_t>(from); i < audio.size(); ++i) {
            if (std::abs(audio[i]) > 1e-3f && (i == 0 || std::abs(audio[i - 1]) <= 1e-3f)) {
                out.push_back(static_cast<std::int64_t>(i));
            }
        }
        return out;
    }

    Engine engine;
    ClipId clip = no_clip;
    std::vector<Event> events;
    std::vector<float> audio;
};

// Follows an outside source: 120 BPM, refuses every tempo.
class OutsideClock final : public Clock {
public:
    void prepare(double r) override { inner_.prepare(r); }
    [[nodiscard]] TransportState state() const noexcept override { return inner_.state(); }
    [[nodiscard]] GridState grid() const noexcept override { return inner_.grid(); }
    void advance(std::uint32_t frames) noexcept override { inner_.advance(frames); }
    bool start() noexcept override { return inner_.start(); }
    bool stop() noexcept override { return inner_.stop(); }
    bool set_tempo(double) noexcept override { return false; }

private:
    InternalClock inner_;
};

} // namespace

TEST_CASE("scene tempo: a jump lands on the scene's first frame, in the chain too", "[scene-tempo][engine]")
{
    Rig r;
    const SceneId plain = r.scene();
    const SceneId slow = r.scene(90.0);
    const SceneId fast = r.scene(160.0);
    for (const SceneId s : {plain, slow, plain, fast}) {
        REQUIRE(r.engine.append_chain_step(s));
    }
    REQUIRE(r.engine.play_chain());
    r.run_to(bar + 128'000 * 2 + 72'000 + 10'000, BlockSizes::fixed(1000));

    // 120, 90, 90 (no TEMPO: it stays), 160.
    CHECK(r.starts() == std::vector<std::int64_t>{0, bar, bar + 128'000, bar + 256'000});
    std::vector<std::int64_t> want;
    for (std::int64_t b = 0; b < 4; ++b) {
        want.push_back(b * 24'000);
    }
    for (std::int64_t b = 0; b < 8; ++b) {
        want.push_back(bar + b * 32'000);
    }
    for (std::int64_t b = 0; b < 4; ++b) {
        want.push_back(bar + 256'000 + b * 18'000);
    }
    // The chain's end is the bar line after (the grid runs on).
    auto beats = r.beats();
    REQUIRE(beats.size() >= want.size());
    beats.resize(want.size());
    CHECK(beats == want);
    auto edges = r.edges();
    edges.resize(std::min(edges.size(), want.size()));
    CHECK(edges == want);
}

TEST_CASE("scene tempo: a ramp runs linearly in beats and ends exactly on its target", "[scene-tempo][engine]")
{
    Rig r;
    const SceneId up = r.scene(180.0, 2, 4);
    REQUIRE(r.engine.launch_scene(r.scene()));
    r.play();
    r.run_to(1000);
    REQUIRE(r.engine.launch_scene(up));
    r.run_to(bar + 400'000, BlockSizes::random(1, 700, 7));

    const auto beats = r.beats(bar);
    REQUIRE(beats.size() >= 16);
    for (std::size_t b = 0; b < 16; ++b) {
        INFO("beat " << b);
        CHECK(beats[b] == bar + ramp_frames(static_cast<double>(b), 120.0, 180.0, 8.0));
    }
    CHECK(beats[9] - beats[8] == 16'000); // 180 BPM from the ramp's last beat on
    CHECK(r.engine.tempo_bpm() == 180.0);
    // The read-out climbs on every beat, and stops at the target.
    double last = 0.0;
    std::size_t moves = 0;
    for (const Event& e : r.events) {
        if (e.type == EventType::transport && e.sample_time >= bar) {
            const auto now = static_cast<double>(e.payload.transport.tempo_bpm);
            CHECK(now >= last);
            moves += now > last ? 1u : 0u;
            last = now;
        }
    }
    CHECK(moves == 9);
    CHECK(last == 180.0);
}

TEST_CASE("scene tempo: the same in every block size", "[scene-tempo][engine]")
{
    const auto render = [](BlockSizes blocks) {
        Rig r;
        const SceneId a = r.scene(100.0, 1);
        const SceneId b = r.scene(170.0, 2, 2);
        const SceneId c = r.scene();
        for (const SceneId s : {a, b, c}) {
            REQUIRE(r.engine.append_chain_step(s));
        }
        REQUIRE(r.engine.play_chain());
        r.run_to(400'000, std::move(blocks),
                 {{310'123, Command::make_set_tempo(140.0)}});
        return std::pair(r.beats(), r.edges());
    };
    const auto want = render(BlockSizes::fixed(1));
    CHECK(want.first.size() > 10);
    CHECK(render(BlockSizes::fixed(64)) == want);
    CHECK(render(BlockSizes::fixed(1024)) == want);
    CHECK(render(BlockSizes::random(1, 1024, 3)) == want);
}

TEST_CASE("scene tempo: launched at once, it changes inside the beat, inside the block", "[scene-tempo][engine]")
{
    Rig r;
    const SceneId fast = r.scene(240.0);
    const SceneId slowing = r.scene(60.0, 1);
    REQUIRE(r.engine.launch_scene(r.scene()));
    r.play();
    // The command launch_scene pushes, at frame 30000: inside a 1024 block.
    r.run_to(70'000, BlockSizes::fixed(1024),
             {{30'000, Command::make_launch_scene(fast, r.engine.scene_store().generation(), LaunchQuantize::immediate)}});
    REQUIRE(r.starts().size() == 2);
    const std::int64_t at = r.starts()[1];
    CHECK(at == 30'000);
    // A quarter of the beat had played (6000 of 24000 frames): the rest of it
    // at 240 BPM (12000 a beat), then whole beats.
    const std::int64_t next = at + std::llround(0.75 * 12'000.0);
    const auto beats = r.beats(at);
    REQUIRE(beats.size() >= 3);
    CHECK(beats[0] == next);
    CHECK(beats[1] == next + 12'000);
    CHECK(beats[2] == next + 24'000);

    // A ramp from the middle of a beat: never back, and on the target a bar on.
    const std::int64_t from = r.engine.sample_time();
    REQUIRE(r.engine.launch_scene(slowing, LaunchQuantize::immediate));
    r.run_to(from + 400'000, BlockSizes::random(1, 900, 11));
    const auto late = r.beats(from);
    REQUIRE(late.size() >= 7);
    for (std::size_t b = 1; b < 5; ++b) {
        CHECK(late[b + 1] - late[b] >= late[b] - late[b - 1]);
    }
    CHECK(late[6] - late[5] == 48'000);
    CHECK(r.engine.tempo_bpm() == 60.0);
}

TEST_CASE("scene tempo: an arpeggio and the clip's notes follow a tempo that lands inside a beat",
          "[scene-tempo][engine][midi-fx]")
{
    Rig r;
    const ClipId held = r.engine.clip_store().create(clip_of(60, 3840, 3840));
    SceneContents s;
    s.slots = {held};
    s.beats = 4;
    const SceneId first = r.engine.create_scene(s);
    s.tempo_bpm = 60.0;
    const SceneId half = r.engine.create_scene(s);
    REQUIRE(r.engine.set_track_midi_fx(0, 0, MidiFxType::arp)); // 1/16, its default
    REQUIRE(r.engine.launch_scene(first));
    r.play();
    r.run_to(bar + 25'600); // inside beat 2 of bar 2, 1600 frames in
    REQUIRE(r.engine.launch_scene(half, LaunchQuantize::immediate));
    r.run_to(bar + 200'000, BlockSizes::fixed(1000));
    const auto beats = r.beats(bar + 25'600);
    REQUIRE(beats.size() >= 3);
    CHECK(beats[1] - beats[0] == 48'000);
    // On the new beat, a 16th is 12000 frames.
    const auto edges = r.edges(beats[0] - 100);
    REQUIRE(edges.size() >= 5);
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK(edges[i] == beats[0] + static_cast<std::int64_t>(i) * 12'000);
    }
}

TEST_CASE("scene tempo: a tempo by hand ends the ramp", "[scene-tempo][engine]")
{
    Rig r;
    const SceneId up = r.scene(180.0, 4, 8);
    REQUIRE(r.engine.launch_scene(up));
    r.play();
    r.run_to(50'000);
    CHECK(r.engine.song_tempo_bpm() == 180.0);
    CHECK(r.engine.set_tempo_bpm() == 120.0); // a launch is no change to the set
    REQUIRE(r.engine.push_command(Command::make_set_tempo(100.0)));
    CHECK(r.engine.song_tempo_bpm() == 100.0); // at once, before the audio thread took it
    r.run_to(400'000);
    const auto beats = r.beats(50'000);
    REQUIRE(beats.size() > 5);
    for (std::size_t b = 1; b < beats.size(); ++b) {
        CHECK(beats[b] - beats[b - 1] == 28'800);
    }
    CHECK(r.engine.set_tempo_bpm() == 100.0);

    // Launched again: its ramp, from here.
    REQUIRE(r.engine.launch_scene(up));
    r.run_to(900'000);
    CHECK(r.engine.tempo_bpm() > 100.0);
    CHECK(r.engine.song_tempo_bpm() == 180.0);
}

TEST_CASE("scene tempo: launched again where it already is, nothing moves; without a TEMPO a ramp runs on",
          "[scene-tempo][engine]")
{
    Rig r;
    const SceneId at_90 = r.scene(90.0);
    REQUIRE(r.engine.launch_scene(at_90));
    r.play();
    r.run_to(1000);
    REQUIRE(r.engine.launch_scene(at_90));
    r.run_to(300'000);
    CHECK(r.starts() == std::vector<std::int64_t>{0, 128'000});
    const auto beats = r.beats();
    for (std::size_t b = 0; b < beats.size(); ++b) {
        CHECK(beats[b] == static_cast<std::int64_t>(b) * 32'000);
    }

    Rig q;
    const SceneId up = q.scene(180.0, 2);
    const SceneId plain = q.scene();
    REQUIRE(q.engine.append_chain_step(up));
    REQUIRE(q.engine.append_chain_step(plain, 4));
    REQUIRE(q.engine.play_chain());
    q.run_to(300'000);
    const auto ramp = q.beats();
    REQUIRE(ramp.size() > 12);
    for (std::size_t b = 0; b < 12; ++b) {
        CHECK(ramp[b] == ramp_frames(static_cast<double>(b), 120.0, 180.0, 8.0));
    }
}

TEST_CASE("scene tempo: STOP holds it, PLAY goes on with the scene's unless a hand moved it", "[scene-tempo][engine]")
{
    Rig r;
    const SceneId up = r.scene(180.0, 4, 8);
    REQUIRE(r.engine.launch_scene(up));
    r.play();
    r.run_to(100'000);
    r.stop();
    r.run_to(120'000);
    const double held = r.engine.tempo_bpm();
    CHECK(held > 120.0);
    CHECK(held < 180.0);
    r.run_to(400'000);
    CHECK(r.engine.tempo_bpm() == held);

    SECTION("PLAY: the scene's ramp again, from there")
    {
        r.play();
        r.run_to(1'200'000);
        CHECK(r.engine.tempo_bpm() == 180.0);
    }
    SECTION("a tempo by hand while stopped stays")
    {
        REQUIRE(r.engine.push_command(Command::make_set_tempo(96.0)));
        r.run_to(401'000);
        r.play();
        r.run_to(1'200'000);
        CHECK(r.starts().size() == 2);
        CHECK(r.engine.tempo_bpm() == 96.0);
    }
}

TEST_CASE("scene tempo: a clock that follows an outside source ignores it", "[scene-tempo][engine]")
{
    OutsideClock clock;
    EngineConfig config = manual_config();
    config.clock = &clock;
    Rig r(config);
    REQUIRE(r.engine.launch_scene(r.scene(90.0)));
    r.play();
    r.run_to(1000);
    REQUIRE(r.engine.launch_scene(r.scene(200.0, 2)));
    r.run_to(300'000);
    CHECK(r.starts() == std::vector<std::int64_t>{0, bar});
    const auto beats = r.beats();
    for (std::size_t b = 0; b < beats.size(); ++b) {
        CHECK(beats[b] == static_cast<std::int64_t>(b) * 24'000);
    }
    CHECK(r.engine.song_tempo_bpm() == 120.0);
}

TEST_CASE("scene tempo: edits, copies, undo and the set", "[scene-tempo][engine][sets]")
{
    Rig r;
    SceneContents odd;
    odd.tempo_bpm = 1000.0;
    odd.ramp_bars = 99;
    const SceneId a = r.engine.create_scene(odd);
    const auto of = [&](SceneId s) { return r.engine.scene_store().get(s)->contents(); };
    CHECK(of(a).tempo_bpm == 300.0);
    CHECK(of(a).ramp_bars == 16);
    SceneContents c = of(a);
    c.tempo_bpm = 5.0;
    c.ramp_bars = 2;
    REQUIRE(r.engine.edit_scene(a, c));
    CHECK(of(a).tempo_bpm == 20.0);
    const auto with_tempo = r.engine.capture_scenes();
    c.tempo_bpm = std::numeric_limits<double>::quiet_NaN();
    REQUIRE(r.engine.edit_scene(a, c));
    CHECK_FALSE(of(a).has_tempo());
    CHECK(of(a).ramp_bars == 2);
    REQUIRE(r.engine.restore_scenes(with_tempo)); // the set's UNDO
    CHECK(of(a).tempo_bpm == 20.0);
    const SceneId copy = r.engine.duplicate_scene(a);
    CHECK(of(copy).tempo_bpm == 20.0);
    CHECK(of(copy).ramp_bars == 2);

    // Launched: the set keeps its own tempo; opened again, it plays at that.
    REQUIRE(r.engine.launch_scene(a));
    r.play();
    r.run_to(500'000);
    CHECK(r.engine.tempo_bpm() != 120.0);
    const SetState set = r.engine.capture_set();
    CHECK(set.transport.tempo_bpm == 120.0);
    CHECK(set.scenes.front().contents.tempo_bpm == 20.0);
    r.stop();
    r.run_to(501'000);
    REQUIRE(r.engine.restore_set(set));
    r.run_to(900'000);
    CHECK(r.engine.tempo_bpm() == 120.0);
    CHECK(r.engine.capture_set() == set);
}

TEST_CASE("scene tempo: the chain's bar lines in seconds", "[scene-tempo][engine]")
{
    Rig r;
    const SceneId plain = r.scene();
    const SceneId slow = r.scene(60.0);
    const SceneId up = r.scene(120.0, 2, 4);
    REQUIRE(r.engine.append_chain_step(plain, 0, 2)); // 2 bars at 120: 4 s
    REQUIRE(r.engine.append_chain_step(slow));        // 1 at 60: 4 s
    REQUIRE(r.engine.append_chain_step(up));          // 2 of ramp, 2 at 120
    REQUIRE(r.engine.append_chain_step(plain));       // 1 at 120
    const SongTimeline t = r.engine.chain_timeline();
    const double ramp = 8.0 * std::log(2.0); // 8 beats, 60 to 120 BPM
    CHECK(t.beats() == 32);
    CHECK(t.seconds_at(8.0) == 4.0);
    CHECK(t.seconds_at(12.0) == 8.0);
    CHECK(std::abs(t.seconds_at(20.0) - (8.0 + ramp)) < 1e-4);
    CHECK(std::abs(t.seconds() - (8.0 + ramp + 6.0)) < 1e-4);

    // As played.
    REQUIRE(r.engine.play_chain());
    r.run_to(t.frames() + 100, BlockSizes::fixed(997));
    const auto starts = r.starts();
    REQUIRE(starts.size() == 4);
    CHECK(starts[1] == t.frame_at(8.0));
    CHECK(starts[2] == t.frame_at(12.0));
    CHECK(starts[3] == t.frame_at(28.0));
    // The chain stops on its last bar line: no scene starts there.
    CHECK_FALSE(r.engine.chain_position().is_playing());
}

namespace {

struct CountSink final : ExportSink {
    bool begin(const ExportStart& s) override
    {
        start = s;
        return true;
    }
    bool write(const ExportBlock& b) override
    {
        left.insert(left.end(), b.master.left, b.master.left + b.frames);
        return true;
    }
    ExportStart start;
    std::vector<float> left;
};

// A KEEP PITCH tone, a bar long at 120 BPM.
std::unique_ptr<ProjectSnapshot> kept_tone()
{
    auto s = pun::test::sampler_snapshot(nullptr, 60, pun::test::instant_envelope());
    s->zone.source = pun::test::sine_sample(220.0, rate, 2.0, 0.5);
    s->zone.shape.mode = TimeMode::bars;
    s->zone.shape.bars = 1.0;
    s->zone.shape.keep_pitch = true;
    return s;
}

double peak_hz(const std::vector<float>& audio, std::int64_t from, std::int64_t frames)
{
    return pun::test::peak_frequency(
        std::span<const float>(audio).subspan(static_cast<std::size_t>(from), static_cast<std::size_t>(frames)), rate,
        50.0, 2000.0);
}

} // namespace

TEST_CASE("scene tempo: EXPORT is as long as the chain plays, from any step", "[scene-tempo][engine][export]")
{
    Rig r;
    const SceneId plain = r.scene();
    const SceneId up = r.scene(180.0, 2);
    REQUIRE(r.engine.append_chain_step(plain));
    REQUIRE(r.engine.append_chain_step(up));
    REQUIRE(r.engine.append_chain_step(plain, 2));
    const SetState set = r.engine.capture_set();
    const auto run = [&](ExportRange range) {
        ExportSettings settings;
        settings.range = range;
        settings.pitch_range_semitones = 0; // the keys the clips play
        ExportRender e(set, settings);
        CountSink sink;
        const ExportResult result = e.run(sink);
        REQUIRE(result.status == ExportStatus::done);
        CHECK(result.frames == result.music_frames);
        CHECK(sink.start.music_frames == result.frames);
        CHECK(e.progress().frames_total == result.frames);
        return sink.left;
    };
    const auto all = run(ExportRange::song());
    REQUIRE(static_cast<std::int64_t>(all.size()) == bar + ramp_frames(12.0, 120.0, 180.0, 8.0));
    CHECK(static_cast<std::int64_t>(all.size()) == r.engine.chain_timeline().frames());
    CHECK(run(ExportRange::song()) == all);

    // From step 3, half way up the ramp: the rest of it. Its notes fall as in
    // the song (to the frame: each grid rounds its own beats).
    const auto tail = run(ExportRange::from_step(2));
    const std::int64_t from = bar + ramp_frames(4.0, 120.0, 180.0, 8.0);
    CHECK(std::abs(static_cast<std::int64_t>(tail.size()) - (static_cast<std::int64_t>(all.size()) - from)) <= 1);
    CHECK(static_cast<std::int64_t>(run(ExportRange::step_alone(0)).size()) == bar);
    // A scene by hand starts at the set's tempo.
    CHECK(static_cast<std::int64_t>(run(ExportRange::scene_bars(up, 3)).size()) ==
          ramp_frames(12.0, 120.0, 180.0, 8.0));
}

TEST_CASE("scene tempo: KEEP PITCH plays the scene's tempo from its first note", "[scene-tempo][engine][stretch]")
{
    Rig r;
    r.engine.publish(0, kept_tone());
    const ClipId root = r.engine.clip_store().create(clip_of(60, 3000, 3840));
    const ClipId third = r.engine.clip_store().create(clip_of(64, 3000, 3840));
    SceneContents s;
    s.beats = 4;
    s.slots = {root};
    const SceneId first = r.engine.create_scene(s);
    s.tempo_bpm = 80.0;
    const SceneId slow = r.engine.create_scene(s);
    s.tempo_bpm = 160.0;
    s.slots = {third};
    const SceneId fast = r.engine.create_scene(s);
    CHECK_FALSE(r.engine.tempo_copies_ready());
    while (r.engine.render_shape_next()) {
    }
    CHECK(r.engine.tempo_copies_ready());
    for (const SceneId id : {first, slow, fast}) {
        REQUIRE(r.engine.append_chain_step(id));
    }
    REQUIRE(r.engine.play_chain());
    const std::int64_t bar_2 = bar;
    const std::int64_t bar_3 = bar + 144'000;
    r.run_to(bar_3 + 70'000);
    CHECK(r.starts() == std::vector<std::int64_t>{0, bar_2, bar_3});
    // Nothing was rendered meanwhile: the copies were there, at their pitch.
    const auto cents = [](double hz, double want) { return std::abs(pun::test::cents_between(hz, want)); };
    CHECK(cents(peak_hz(r.audio, 4'000, 12'000), 220.0) < 5.0);
    CHECK(cents(peak_hz(r.audio, bar_2 + 4'000, 12'000), 220.0) < 5.0);
    // The bar is longer than the sound at 120: only a copy at 80 still sounds.
    CHECK(cents(peak_hz(r.audio, bar_2 + 98'000, 8'000), 220.0) < 10.0);
    CHECK(*std::max_element(r.audio.begin() + bar_2 + 98'000, r.audio.begin() + bar_2 + 106'000) > 0.1f);
    CHECK(cents(peak_hz(r.audio, bar_3 + 4'000, 12'000), 220.0 * std::pow(2.0, 4.0 / 12.0)) < 5.0);

    // The song's tempo reaches the sound itself too; the set holds its own.
    (void)r.engine.follow_tempo();
    CHECK(r.engine.track_zone(0)->shape.tempo_bpm == 160.0);
    CHECK(r.engine.capture_set().tracks[0].a.shape.tempo_bpm == 120.0);

    // Without any scene's tempo: no copies, as before.
    REQUIRE(r.engine.delete_scene(slow));
    REQUIRE(r.engine.delete_scene(fast));
    CHECK(r.engine.tempo_copies_ready());
}

TEST_CASE("scene tempo: KEEP PITCH exports the same twice, over a ramp", "[scene-tempo][engine][stretch][export]")
{
    Rig r;
    r.engine.publish(0, kept_tone());
    REQUIRE(r.engine.append_chain_step(r.scene()));
    REQUIRE(r.engine.append_chain_step(r.scene(90.0, 1, 2)));
    const SetState set = r.engine.capture_set();
    const auto run = [&] {
        ExportSettings settings;
        settings.pitch_range_semitones = 0;
        ExportRender e(set, settings);
        CountSink sink;
        REQUIRE(e.run(sink).status == ExportStatus::done);
        return sink.left;
    };
    const auto a = run();
    const auto b = run();
    REQUIRE(a.size() == b.size());
    CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
    // The export detects the tone's root (A3, 220 Hz): key 60 is C4.
    CHECK(std::abs(pun::test::cents_between(peak_hz(a, 4'000, 10'000), 261.63)) < 30.0);
}

TEST_CASE("scene tempo: jumps and ramps don't allocate or lock on the audio thread",
          "[scene-tempo][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Rig r(config);
        r.engine.publish(0, kept_tone());
        REQUIRE(r.engine.set_track_midi_fx(0, 0, MidiFxType::arp));
        const SceneId a = r.scene(240.0);
        const SceneId b = r.scene(150.0, 2, 2);
        const SceneId c = r.scene();
        const SceneId d = r.scene(290.0, 1);
        while (r.engine.render_shape_next()) {
        }
        for (const SceneId s : {a, b, c, d}) {
            REQUIRE(r.engine.append_chain_step(s));
        }
        REQUIRE(r.engine.set_chain_loop(true));
        REQUIRE(r.engine.play_chain());
        r.run_to(500'000);
        REQUIRE(r.engine.launch_scene(b, LaunchQuantize::immediate));
        r.run_to(530'000);
        REQUIRE(r.engine.push_command(Command::make_set_tempo(133.0)));
        r.run_to(700'000);
        REQUIRE(r.engine.launch_scene(d, LaunchQuantize::immediate));
        r.run_to(710'000);
        r.stop();
        r.run_to(720'000);
        r.play();
        r.run_to(1'000'000);
        CHECK(log.total() == 0);
        CHECK(r.starts().size() >= 8);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
