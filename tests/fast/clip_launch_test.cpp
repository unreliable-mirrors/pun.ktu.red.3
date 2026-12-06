// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Quantized clip launch and stop (issue #33, ADR 0004, 0063, 0065): a launch
// or a stop takes effect at the next bar line, the next beat or at once, on
// the grid's beat frames at any block size; a launched clip replaces the one
// playing there (its notes off first) and starts from its tick 0; a pending
// launch can be replaced or cancelled; while the transport is stopped a
// launch waits for it; clip_launch events report pending, started, stopped
// and cancelled.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <tuple>
#include <vector>

using pun::engine::ClipContents;
using pun::engine::ClipId;
using pun::engine::ClipLaunchKind;
using pun::engine::ClipNote;
using pun::engine::ClipTick;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::LaunchQuantize;
using pun::engine::no_clip;
using pun::engine::TransportAction;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;

namespace {

constexpr double rate = 48000.0;
constexpr std::int64_t tpb = pun::engine::ticks_per_beat;

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

void dc_instrument(Engine& engine, std::size_t track = 0)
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

// 1 bar: a note on its tick 0, one off the grid, one over the half.
ClipContents clip_a()
{
    ClipContents c;
    c.beats = 4;
    c.notes = {note(60, 0, 240), note(62, 960 + 101, 240), note(64, 1700, 1000)};
    return c;
}

// 4 bars, one long note from tick 0 (sounds over any quantize point).
ClipContents clip_long(std::uint8_t pitch)
{
    ClipContents c;
    c.beats = 16;
    c.notes = {note(pitch, 0, 4 * 3840)};
    return c;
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

// A clip_launch event as (frame, kind, clip).
using LaunchAt = std::tuple<std::int64_t, ClipLaunchKind, ClipId>;

std::vector<LaunchAt> launches(const std::vector<Event>& events)
{
    std::vector<LaunchAt> out;
    for (const Event& e : events) {
        if (e.type == EventType::clip_launch) {
            out.emplace_back(e.sample_time, e.payload.clip_launch.kind, e.payload.clip_launch.clip);
        }
    }
    return out;
}

// Grid beats from the engine's beat events, and the beat the transport started on.
struct BeatMap {
    std::map<std::int64_t, std::int64_t> frame_of; // grid beat -> frame
    std::int64_t start_beat = -1;

    explicit BeatMap(const std::vector<Event>& events)
    {
        std::int64_t start_frame = -1;
        for (const Event& e : events) {
            if (e.type == EventType::beat) {
                const auto& b = e.payload.beat;
                frame_of[static_cast<std::int64_t>(b.bar) * b.beats_per_bar + b.beat] = e.sample_time;
            } else if (e.type == EventType::transport && e.payload.transport.playing && start_frame < 0) {
                start_frame = e.sample_time;
            }
        }
        for (const auto& [beat, frame] : frame_of) {
            if (frame == start_frame) {
                start_beat = beat;
            }
        }
    }

    // The frame song tick `tick` sounds at (-1: not rendered).
    [[nodiscard]] std::int64_t frame(std::int64_t tick) const
    {
        const std::int64_t k = start_beat + tick / tpb;
        const std::int64_t q = tick % tpb;
        const auto b = frame_of.find(k);
        if (b == frame_of.end()) {
            return -1;
        }
        if (q == 0) {
            return b->second;
        }
        const auto next = frame_of.find(k + 1);
        if (next == frame_of.end()) {
            return -1;
        }
        return b->second + (q * (next->second - b->second) + tpb - 1) / tpb;
    }

    // The first grid beat at or after `frame` (a bar line if `bar`).
    [[nodiscard]] std::int64_t beat_at_or_after(std::int64_t frame, bool bar) const
    {
        for (const auto& [beat, f] : frame_of) {
            if (f >= frame && (!bar || beat % 4 == 0)) {
                return beat;
            }
        }
        return -1;
    }

    // The first song tick due at `frame` (it may sound later, if no tick falls on the frame).
    [[nodiscard]] std::int64_t first_tick_at(std::int64_t frame) const
    {
        auto it = frame_of.upper_bound(start_beat);
        std::int64_t beat = start_beat;
        std::int64_t b = frame_of.at(start_beat);
        for (; it != frame_of.end() && it->second <= frame; ++it) {
            beat = it->first;
            b = it->second;
        }
        const std::int64_t into = frame - b;
        if (into == 0) {
            return (beat - start_beat) * tpb;
        }
        const std::int64_t length = frame_of.at(beat + 1) - b;
        return (beat - start_beat) * tpb + (into - 1) * tpb / length + 1;
    }
};

// The ons and offs of `clip` looping from song tick `origin` (its tick 0),
// for notes starting before song tick `until` (an off is cut at `cut_at`),
// with frames before `frames`. Sorted by frame, offs first.
std::vector<NoteAt> expected(const BeatMap& beats, const ClipContents& clip, std::int64_t origin, std::int64_t until,
                             std::int64_t cut_at, std::int64_t frames)
{
    std::vector<NoteAt> out;
    const auto contents = pun::engine::normalize(clip);
    const std::int64_t len = contents.length_ticks();
    for (std::int64_t base = origin; base < until; base += len) {
        for (const ClipNote& n : contents.notes) {
            if (base + n.start >= until) {
                continue;
            }
            const std::int64_t on = beats.frame(base + n.start);
            if (on < 0 || on >= frames) {
                continue;
            }
            out.emplace_back(on, 1, n.pitch);
            std::int64_t off = beats.frame(base + n.end());
            if (off < 0 || off > cut_at) {
                off = cut_at;
            }
            if (off >= 0 && off < frames) {
                out.emplace_back(off, 0, n.pitch);
            }
        }
    }
    std::sort(out.begin(), out.end(), [](const NoteAt& a, const NoteAt& b) {
        return std::tie(std::get<0>(a), std::get<1>(a), std::get<2>(a)) <
               std::tie(std::get<0>(b), std::get<1>(b), std::get<2>(b));
    });
    return out;
}

std::vector<NoteAt> sorted(std::vector<NoteAt> v)
{
    std::sort(v.begin(), v.end(), [](const NoteAt& a, const NoteAt& b) {
        return std::tie(std::get<0>(a), std::get<1>(a), std::get<2>(a)) <
               std::tie(std::get<0>(b), std::get<1>(b), std::get<2>(b));
    });
    return v;
}

void check_balanced(const std::vector<NoteAt>& notes)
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
    for (const auto& [pitch, n] : sounding) {
        INFO("pitch " << pitch);
        CHECK(n == 0);
    }
}

std::size_t sounding_voices(const Engine& engine)
{
    std::size_t n = 0;
    for (std::size_t s = 0; s < engine.voices().voice_count(); ++s) {
        n += engine.voices().info(s).stage != pun::engine::AmpEnvelope::Stage::idle ? 1u : 0u;
    }
    return n;
}

} // namespace

TEST_CASE("launch: a clip starts at the next bar, the next beat or at once, at any block size",
          "[clip-launch][engine]")
{
    const ClipContents contents = clip_a();
    for (const LaunchQuantize q : {LaunchQuantize::bar, LaunchQuantize::beat, LaunchQuantize::immediate}) {
        std::vector<std::vector<NoteAt>> runs;
        for (int kind = 0; kind < 3; ++kind) {
            INFO("quantize " << static_cast<int>(q) << " blocks " << kind);
            BlockSizes blocks = kind == 0   ? BlockSizes::fixed(512)
                                : kind == 1 ? BlockSizes::random(1, 512, 17)
                                            : BlockSizes::cycle({7, 333, 64, 2, 511});
            Engine engine(manual_config());
            engine.prepare(rate, 512);
            dc_instrument(engine);
            const ClipId id = engine.clip_store().create(contents);
            // 133.7 BPM from beat 1 on (beats of uneven whole frames); the
            // launch in the middle of bar 2, off any beat.
            const std::int64_t launch_at = 150'123;
            const std::int64_t total = 480'000;
            const Rendered r = render(engine, total, blocks,
                                      {{0, Command::make_set_tempo(133.7)},
                                       {0, Command::make_transport(TransportAction::start)},
                                       {launch_at, Command::make_launch_clip(0, id, q)}});
            const BeatMap beats(r.events);
            REQUIRE(beats.start_beat == 0);

            std::int64_t point = launch_at;
            std::int64_t origin = beats.first_tick_at(launch_at);
            if (q != LaunchQuantize::immediate) {
                const std::int64_t beat = beats.beat_at_or_after(launch_at, q == LaunchQuantize::bar);
                REQUIRE(beat > 0);
                point = beats.frame_of.at(beat);
                origin = (beat - beats.start_beat) * tpb;
                CHECK(point > launch_at);
                CHECK((q == LaunchQuantize::beat || beat % 4 == 0));
            }
            const std::vector<LaunchAt> l = launches(r.events);
            REQUIRE(l.size() == 2);
            CHECK(l[0] == LaunchAt{launch_at, ClipLaunchKind::pending, id});
            CHECK(l[1] == LaunchAt{point, ClipLaunchKind::started, id});
            for (const Event& e : r.events) {
                if (e.type == EventType::clip_launch && e.payload.clip_launch.kind == ClipLaunchKind::pending) {
                    CHECK(e.payload.clip_launch.quantize == static_cast<std::uint8_t>(q));
                    CHECK(e.payload.clip_launch.track == 0);
                }
            }

            const std::int64_t known = beats.frame_of.rbegin()->second;
            std::vector<NoteAt> got = clip_notes(r.events);
            std::erase_if(got, [&](const NoteAt& n) { return std::get<0>(n) >= known; });
            const std::vector<NoteAt> want = expected(beats, contents, origin, 1'000'000, 1'000'000'000, known);
            REQUIRE(want.size() > 10);
            CHECK(sorted(got) == want);
            if (q != LaunchQuantize::immediate) {
                CHECK(std::get<0>(got.front()) == point); // its tick 0 on the point's frame
            }
            // Nothing before the point.
            for (std::int64_t f = 0; f < point; ++f) {
                if (r.out[static_cast<std::size_t>(f)] != 0.0f) {
                    FAIL("sound before the launch point at frame " << f);
                }
            }
            runs.push_back(got);
        }
        for (const auto& g : runs) {
            CHECK(g == runs.front());
        }
    }
}

TEST_CASE("launch: a launched clip replaces the playing one at the point; no hanging notes", "[clip-launch][engine]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(rate, 512);
    dc_instrument(engine);
    const ClipContents a = clip_long(60);
    const ClipContents b = clip_long(67);
    const ClipId ia = engine.clip_store().create(a);
    const ClipId ib = engine.clip_store().create(b);
    // 120 BPM: a bar is 96000 frames, a beat 24000. A plays from bar 1; B is
    // launched mid-bar 2 (A's long note sounding) for the next bar (bar 3);
    // then the track is stopped on a beat in bar 4.
    const Rendered r = render(engine, 420'000, BlockSizes::random(1, 512, 23),
                              {{0, Command::make_transport(TransportAction::start)},
                               {0, Command::make_launch_clip(0, ia)},
                               {130'000, Command::make_launch_clip(0, ib)},
                               {300'000, Command::make_launch_clip(0, no_clip, LaunchQuantize::beat)}});
    const std::vector<NoteAt> notes = clip_notes(r.events);
    check_balanced(notes);
    CHECK(notes == std::vector<NoteAt>{{0, 1, 60}, {192'000, 0, 60}, {192'000, 1, 67}, {312'000, 0, 67}});
    CHECK(launches(r.events) == std::vector<LaunchAt>{{0, ClipLaunchKind::pending, ia},
                                                      {0, ClipLaunchKind::started, ia},
                                                      {130'000, ClipLaunchKind::pending, ib},
                                                      {192'000, ClipLaunchKind::stopped, ia},
                                                      {192'000, ClipLaunchKind::started, ib},
                                                      {300'000, ClipLaunchKind::pending, no_clip},
                                                      {312'000, ClipLaunchKind::stopped, ib}});
    CHECK(sounding_voices(engine) == 0);
    CHECK(r.out[191'999] != 0.0f);
    CHECK(r.out[312'000] == 0.0f);
    CHECK(r.out.back() == 0.0f);
    // B's step events start at the point, with step 0.
    for (const Event& e : r.events) {
        if (e.type == EventType::clip_step && e.payload.clip_step.clip == ib) {
            CHECK(e.sample_time == 192'000);
            CHECK(e.payload.clip_step.step == 0);
            break;
        }
    }
}

TEST_CASE("launch: launching the playing clip restarts it from its start at the point", "[clip-launch][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    dc_instrument(engine);
    ClipContents c;
    c.beats = 8;
    c.notes = {note(60, 0, 480), note(62, 3840, 480)}; // bar 1, bar 2 of the clip
    const ClipId id = engine.clip_store().create(c);
    // The clip plays from bar 1; relaunched in its bar 1 (song bar 1, frame
    // 50000) for the next beat: it restarts at 72000 (beat 4 of bar 1), so its
    // bar 2 note comes at 72000 + 96000, not at 96000.
    const Rendered r = render(engine, 300'000, BlockSizes::fixed(256),
                              {{0, Command::make_transport(TransportAction::start)},
                               {0, Command::make_launch_clip(0, id)},
                               {50'000, Command::make_launch_clip(0, id, LaunchQuantize::beat)}});
    const std::vector<NoteAt> notes = clip_notes(r.events);
    CHECK(notes == std::vector<NoteAt>{{0, 1, 60},
                                       {12'000, 0, 60},
                                       {72'000, 1, 60},
                                       {84'000, 0, 60},
                                       {168'000, 1, 62},
                                       {180'000, 0, 62},
                                       {264'000, 1, 60},
                                       {276'000, 0, 60}});
    const auto l = launches(r.events);
    REQUIRE(l.size() == 5);
    CHECK(l[3] == LaunchAt{72'000, ClipLaunchKind::stopped, id});
    CHECK(l[4] == LaunchAt{72'000, ClipLaunchKind::started, id});
}

TEST_CASE("launch: a new launch replaces the pending one; a stop cancels it", "[clip-launch][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    dc_instrument(engine);
    const ClipId ia = engine.clip_store().create(clip_long(60));
    const ClipId ib = engine.clip_store().create(clip_long(64));
    const ClipId ic = engine.clip_store().create(clip_long(67));
    Script script = {{0, Command::make_transport(TransportAction::start)}};

    SECTION("launching again before the point: only the last one starts")
    {
        script.push_back({10'000, Command::make_launch_clip(0, ia)});
        script.push_back({20'000, Command::make_launch_clip(0, ib)});
        script.push_back({30'000, Command::make_launch_clip(0, ic)});
        const Rendered r = render(engine, 150'000, BlockSizes::random(1, 300, 5), script);
        CHECK(launches(r.events) == std::vector<LaunchAt>{{10'000, ClipLaunchKind::pending, ia},
                                                          {20'000, ClipLaunchKind::pending, ib},
                                                          {30'000, ClipLaunchKind::pending, ic},
                                                          {96'000, ClipLaunchKind::started, ic}});
        CHECK(clip_notes(r.events) == std::vector<NoteAt>{{96'000, 1, 67}});
    }
    SECTION("a stop with nothing playing cancels the pending launch")
    {
        script.push_back({10'000, Command::make_launch_clip(0, ia)});
        script.push_back({20'000, Command::make_launch_clip(0, no_clip)});
        script.push_back({25'000, Command::make_launch_clip(0, no_clip)}); // nothing to do
        const Rendered r = render(engine, 300'000, BlockSizes::random(1, 300, 6), script);
        CHECK(launches(r.events) == std::vector<LaunchAt>{{10'000, ClipLaunchKind::pending, ia},
                                                          {20'000, ClipLaunchKind::cancelled, ia}});
        CHECK(clip_notes(r.events).empty());
        CHECK(*std::max_element(r.out.begin(), r.out.end()) == 0.0f);
    }
    SECTION("a stop while a launch is pending: the playing clip stops at the point, the launch never happens")
    {
        script.push_back({0, Command::make_launch_clip(0, ia)});
        script.push_back({100'000, Command::make_launch_clip(0, ib)});
        script.push_back({110'000, Command::make_launch_clip(0, no_clip)});
        const Rendered r = render(engine, 300'000, BlockSizes::random(1, 300, 7), script);
        CHECK(launches(r.events) == std::vector<LaunchAt>{{0, ClipLaunchKind::pending, ia},
                                                          {0, ClipLaunchKind::started, ia},
                                                          {100'000, ClipLaunchKind::pending, ib},
                                                          {110'000, ClipLaunchKind::pending, no_clip},
                                                          {192'000, ClipLaunchKind::stopped, ia}});
        CHECK(clip_notes(r.events) == std::vector<NoteAt>{{0, 1, 60}, {192'000, 0, 60}});
        CHECK(sounding_voices(engine) == 0);
    }
}

TEST_CASE("launch: while the transport is stopped a launch waits and starts with it, on its bar line",
          "[clip-launch][engine]")
{
    for (const LaunchQuantize q : {LaunchQuantize::bar, LaunchQuantize::beat, LaunchQuantize::immediate}) {
        INFO("quantize " << static_cast<int>(q));
        Engine engine(manual_config());
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(rate, 512);
        dc_instrument(engine);
        const ClipId ia = engine.clip_store().create(clip_long(60));
        // Launched while stopped; PLAY mid-bar arms the transport, which
        // starts on the grid's next bar line (96000). STOP at 250000, PLAY
        // again at 260000: it starts again at 288000, the clip with it.
        const Rendered r = render(engine, 400'000, BlockSizes::random(1, 512, 8),
                                  {{5'000, Command::make_launch_clip(0, ia, q)},
                                   {30'000, Command::make_transport(TransportAction::start)},
                                   {250'000, Command::make_transport(TransportAction::stop)},
                                   {260'000, Command::make_transport(TransportAction::start)}});
        CHECK(launches(r.events) == std::vector<LaunchAt>{{5'000, ClipLaunchKind::pending, ia},
                                                          {96'000, ClipLaunchKind::started, ia},
                                                          {250'000, ClipLaunchKind::stopped, ia},
                                                          {250'000, ClipLaunchKind::pending, ia},
                                                          {288'000, ClipLaunchKind::started, ia}});
        const auto notes = clip_notes(r.events);
        CHECK(notes == std::vector<NoteAt>{{96'000, 1, 60}, {250'000, 0, 60}, {288'000, 1, 60}});
        CHECK(r.out[95'999] == 0.0f);
        CHECK(r.out[96'000] != 0.0f);
    }
    SECTION("a stop while stopped cancels the clip waiting for the transport")
    {
        Engine engine(manual_config());
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(rate, 512);
        dc_instrument(engine);
        const ClipId ia = engine.clip_store().create(clip_long(60));
        const Rendered r = render(engine, 400'000, BlockSizes::fixed(128),
                                  {{0, Command::make_transport(TransportAction::start)},
                                   {0, Command::make_launch_clip(0, ia)},
                                   {100'000, Command::make_transport(TransportAction::stop)},
                                   {110'000, Command::make_launch_clip(0, no_clip)},
                                   {120'000, Command::make_transport(TransportAction::start)}});
        CHECK(launches(r.events) == std::vector<LaunchAt>{{0, ClipLaunchKind::pending, ia},
                                                          {0, ClipLaunchKind::started, ia},
                                                          {100'000, ClipLaunchKind::stopped, ia},
                                                          {100'000, ClipLaunchKind::pending, ia},
                                                          {110'000, ClipLaunchKind::cancelled, ia}});
        CHECK(clip_notes(r.events) == std::vector<NoteAt>{{0, 1, 60}, {100'000, 0, 60}});
    }
}

TEST_CASE("launch: the quantize is the clip's own, else the project's; a stop takes the playing clip's",
          "[clip-launch][engine]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(rate, 512);
    dc_instrument(engine);
    CHECK(engine.launch_quantize() == LaunchQuantize::bar);
    ClipContents own = clip_long(60);
    own.quantize = LaunchQuantize::beat;
    const ClipId i_own = engine.clip_store().create(own);
    const ClipId i_project = engine.clip_store().create(clip_long(64));
    REQUIRE(engine.clip_store().get(i_own)->quantize() == LaunchQuantize::beat);

    SECTION("the clip's own: beat")
    {
        const Rendered r = render(engine, 150'000, BlockSizes::fixed(100),
                                  {{0, Command::make_transport(TransportAction::start)},
                                   {30'000, Command::make_launch_clip(0, i_own)},
                                   {70'000, Command::make_launch_clip(0, no_clip)}}); // the playing clip's: beat
        CHECK(clip_notes(r.events) == std::vector<NoteAt>{{48'000, 1, 60}, {72'000, 0, 60}});
    }
    SECTION("the project's: bar, then immediate")
    {
        const Rendered r = render(engine, 150'000, BlockSizes::fixed(100),
                                  {{0, Command::make_transport(TransportAction::start)},
                                   {30'000, Command::make_launch_clip(0, i_project)}});
        CHECK(clip_notes(r.events) == std::vector<NoteAt>{{96'000, 1, 64}});
        engine.set_launch_quantize(LaunchQuantize::immediate);
        CHECK(engine.launch_quantize() == LaunchQuantize::immediate);
        REQUIRE(engine.launch_stop(0));
        std::vector<float> out(64);
        float* outputs[] = {out.data()};
        engine.render(outputs, 1, 64);
        CHECK(out[0] == 0.0f); // stopped at once
        CHECK(sounding_voices(engine) == 0);
    }
}

TEST_CASE("launch: launches and stops on 16 tracks don't allocate or lock on the audio thread",
          "[clip-launch][engine][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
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
            c.quantize = static_cast<LaunchQuantize>(t % 4);
            for (ClipTick s = 0; s < 3840; s += 240) {
                c.notes.push_back(note(static_cast<std::uint8_t>(48 + (s / 240 + t) % 24), s, 300));
            }
            ids.push_back(engine.clip_store().create(c));
        }
        REQUIRE(engine.push_command(Command::make_set_tempo(240.0)));
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        std::vector<float> l(128), r(128);
        float* outputs[] = {l.data(), r.data()};
        Event e{};
        std::size_t started = 0;
        for (int b = 0; b < 3000; ++b) {
            if (b % 37 == 0) {
                const std::size_t t = static_cast<std::size_t>(b / 37) % ids.size();
                const bool stop = (b / 37) % 5 == 4;
                const bool pushed =
                    stop ? engine.launch_stop(t) : engine.launch_clip(t, ids[(t + static_cast<std::size_t>(b)) % ids.size()]);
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
                started += e.type == EventType::clip_launch &&
                                   e.payload.clip_launch.kind == ClipLaunchKind::started
                               ? 1u
                               : 0u;
            }
        }
        CHECK(log.total() == 0);
        CHECK(started > 40);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
