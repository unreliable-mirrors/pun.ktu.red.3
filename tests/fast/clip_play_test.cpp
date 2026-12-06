// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// A track plays a clip (issue #32, ADR 0062, 0063): looping, in phase with
// the transport's bars; its notes go to the track's instrument at their
// exact frames, at any block size and through tempo changes; every note on
// gets its note off (loop seam, clip stop or change, clip removed, transport
// stop, edits); clip_note and clip_step events report what plays.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <tuple>
#include <vector>

using pun::engine::ClipContents;
using pun::engine::ClipId;
using pun::engine::ClipNote;
using pun::engine::ClipStepEvent;
using pun::engine::ClipTick;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::ProjectSnapshot;
using pun::engine::StepLength;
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

// A DC sound rooted at 60 with no attack or release: the output is non-zero
// exactly while a note of 60 sounds.
std::unique_ptr<ProjectSnapshot> dc_instrument(float value)
{
    return pun::test::sampler_snapshot(pun::test::dc_sample(value, 480000), 60, pun::test::instant_envelope());
}

ClipNote note(std::uint8_t pitch, ClipTick start, ClipTick length, std::uint8_t velocity = 127)
{
    ClipNote n;
    n.pitch = pitch;
    n.start = start;
    n.length = length;
    n.velocity = velocity;
    return n;
}

// 4 bars of pitch 60 only (the DC sound's root), on and off the grid:
// triplets, odd ticks, a 1-tick note, a note ending on the clip's end and
// one starting on tick 0 (the loop seam), back-to-back notes.
ClipContents four_bar_clip()
{
    ClipContents c;
    c.beats = 16;
    c.notes = {
        note(60, 0, 240),           // bar 1 on the line
        note(60, 240, 240),         // back to back with it
        note(60, 961, 7),           // off the grid
        note(60, 1280, 160),        // 1/16T
        note(60, 3839, 1),          // 1 tick, just before bar 2
        note(60, 3840 + 320, 960),  // 1/8T, over a beat line
        note(60, 2 * 3840 + 1, 3000),
        note(60, 4 * 3840 - 480, 480), // ends on the clip's end: the seam
    };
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

using NoteAt = std::tuple<std::int64_t, int, std::uint8_t, int>; // frame, 0 off / 1 on, pitch, track

std::vector<NoteAt> clip_notes(const std::vector<Event>& events)
{
    std::vector<NoteAt> out;
    for (const Event& e : of_type(events, EventType::clip_note)) {
        out.emplace_back(e.sample_time, e.payload.clip_note.on ? 1 : 0, e.payload.clip_note.pitch,
                         e.payload.clip_note.track);
    }
    return out;
}

// Where the engine's own beat events put each grid beat, and the grid beat
// the transport started on: the reference for where clip ticks must fall.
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

    // The frame song tick `tick` must sound at (-1 if past what was rendered):
    // B + ceil(q L / 960) in the beat holding it.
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
        const std::int64_t length = next->second - b->second;
        return b->second + (q * length + tpb - 1) / tpb;
    }
};

// The note ons and offs a clip must send from the transport's start, every
// loop, up to `frames` (the ons and offs whose frame is known), sorted as the
// engine posts them: by frame, offs first.
std::vector<NoteAt> expected_notes(const BeatMap& beats, const ClipContents& clip, std::int64_t frames, int track = 0)
{
    std::vector<NoteAt> out;
    const auto contents = pun::engine::normalize(clip);
    const std::int64_t len = contents.length_ticks();
    for (std::int64_t loop = 0;; ++loop) {
        bool any = false;
        for (const ClipNote& n : contents.notes) {
            const std::int64_t on = beats.frame(loop * len + n.start);
            if (on < 0 || on >= frames) {
                continue;
            }
            any = true;
            out.emplace_back(on, 1, n.pitch, track);
            const std::int64_t off = beats.frame(loop * len + n.end());
            if (off >= 0 && off < frames) {
                out.emplace_back(off, 0, n.pitch, track);
            }
        }
        if (!any) {
            break;
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const NoteAt& a, const NoteAt& b) {
        return std::tie(std::get<0>(a), std::get<1>(a)) < std::tie(std::get<0>(b), std::get<1>(b));
    });
    return out;
}

// Sorted the same way (the engine's order within a frame by pitch is the
// clip's; compare as sets per frame and kind).
std::vector<NoteAt> sorted(std::vector<NoteAt> v)
{
    std::sort(v.begin(), v.end());
    return v;
}

// Every on has its off later; nothing sounds at the end (unless `open_at_end`).
void check_balanced(const std::vector<NoteAt>& notes, bool open_at_end = false)
{
    std::map<std::pair<int, int>, int> sounding; // (track, pitch) -> count
    for (const auto& [frame, on, pitch, track] : notes) {
        auto& n = sounding[{track, pitch}];
        if (on == 1) {
            CHECK(n == 0); // never a second on over a sounding one
            ++n;
        } else {
            CHECK(n == 1); // never an off without its on
            --n;
        }
    }
    if (open_at_end) {
        return;
    }
    for (const auto& [key, n] : sounding) {
        INFO("track " << key.first << " pitch " << key.second);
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

TEST_CASE("clips: a 4-bar clip plays its notes at the exact frames, at several tempos and block sizes",
          "[clip-play][engine]")
{
    const ClipContents contents = four_bar_clip();
    for (const double bpm : {120.0, 133.7, 174.0}) {
        std::vector<std::vector<NoteAt>> per_blocks;
        for (int kind = 0; kind < 4; ++kind) {
            if (kind == 3 && bpm != 120.0) {
                continue; // one frame per block: once is enough (slow in debug)
            }
            BlockSizes blocks = kind == 0   ? BlockSizes::fixed(512)
                                : kind == 1 ? BlockSizes::random(1, 512, 5)
                                : kind == 2 ? BlockSizes::cycle({7, 333, 64, 2, 511})
                                            : BlockSizes::fixed(1);
            INFO("bpm " << bpm);
            Engine engine(manual_config());
            engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
            engine.prepare(rate, 512);
            engine.publish(0, dc_instrument(0.25f));
            const ClipId id = engine.clip_store().create(contents);
            REQUIRE(engine.push_command(Command::make_set_tempo(bpm)));
            const auto bar = static_cast<std::int64_t>(4.0 * 60.0 * rate / bpm);
            const std::int64_t total = bar + 4 * bar + bar / 2 + 1000; // the clip, its seam, and on into loop 2
            // The clip is set while the transport is stopped (idle), and PLAY
            // mid-bar starts both on the next bar line.
            const Rendered r = render(engine, total, blocks,
                                      {{100, Command::make_play_clip(0, id)},
                                       {bar / 3, Command::make_transport(TransportAction::start)}});
            const BeatMap beats(r.events);
            REQUIRE(beats.start_beat == 4); // bar 1 of the grid (the tempo changed at beat 1)

            const std::vector<NoteAt> want = expected_notes(beats, contents, total);
            const std::vector<NoteAt> got = clip_notes(r.events);
            REQUIRE(want.size() > 18); // every note of loop 1 and its off, and loop 2's first ones
            CHECK(got == want);

            // The sound follows the events, frame for frame: the DC note sounds
            // exactly from its on to its off (back-to-back notes: no gap).
            std::vector<int> sounding(static_cast<std::size_t>(total) + 1, 0);
            int level = 0;
            std::size_t next = 0;
            for (std::int64_t f = 0; f < total; ++f) {
                while (next < got.size() && std::get<0>(got[next]) == f) {
                    level += std::get<1>(got[next]) == 1 ? 1 : -1;
                    ++next;
                }
                sounding[static_cast<std::size_t>(f)] = level;
            }
            std::int64_t mismatches = 0;
            for (std::int64_t f = 0; f < total; ++f) {
                const bool heard = r.out[static_cast<std::size_t>(f)] != 0.0f;
                mismatches += heard != (sounding[static_cast<std::size_t>(f)] > 0) ? 1 : 0;
            }
            CHECK(mismatches == 0);
            per_blocks.push_back(got);
        }
        for (const auto& g : per_blocks) {
            CHECK(g == per_blocks.front()); // the same frames at every block size
        }
    }
}

TEST_CASE("clips: tempo changes mid-clip move the notes with the beats, without drift", "[clip-play][engine]")
{
    ClipContents contents;
    contents.beats = 8;
    for (ClipTick t = 0; t < 2 * pun::engine::ticks_per_bar; t += 320) { // a 1/8T line through both bars
        contents.notes.push_back(note(static_cast<std::uint8_t>(60 + (t / 320) % 3), t, 200));
    }
    std::vector<std::vector<NoteAt>> runs;
    for (auto blocks : {BlockSizes::fixed(256), BlockSizes::random(1, 400, 11), BlockSizes::cycle({3, 97, 400})}) {
        Engine engine(manual_config());
        engine.prepare(rate, 512);
        engine.publish(0, dc_instrument(0.25f));
        const ClipId id = engine.clip_store().create(contents);
        // Starts at once on grid beat 0, then tempo requests in the middle of
        // beats (each from the next beat on), up and down, odd values.
        const Script script = {{0, Command::make_transport(TransportAction::start)},
                               {0, Command::make_play_clip(0, id)},
                               {30'000, Command::make_set_tempo(97.3)},
                               {111'111, Command::make_set_tempo(181.0)},
                               {200'000, Command::make_set_tempo(60.01)},
                               {333'333, Command::make_set_tempo(140.0)}};
        const std::int64_t total = 600'000;
        const Rendered r = render(engine, total, blocks, script);
        const BeatMap beats(r.events);
        REQUIRE(beats.start_beat == 0);
        // Up to the last beat rendered (the ticks after it need its length).
        const std::int64_t known = beats.frame_of.rbegin()->second;
        std::vector<NoteAt> want = expected_notes(beats, contents, known);
        std::vector<NoteAt> got = clip_notes(r.events);
        check_balanced(got, true);
        std::erase_if(got, [&](const NoteAt& n) { return std::get<0>(n) >= known; });
        REQUIRE(want.size() > 100);
        CHECK(sorted(got) == sorted(want));
        runs.push_back(got);
    }
    for (const auto& g : runs) {
        CHECK(g == runs.front());
    }
}

TEST_CASE("clips: no hanging notes across the seam, a clip stop or change, a removed clip or a transport stop",
          "[clip-play][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    engine.publish(0, dc_instrument(0.25f));
    // 1 bar (96000 frames at 120): a long note over most of it, a note ending
    // on the clip's end and one on tick 0.
    ClipContents a;
    a.beats = 4;
    a.notes = {note(60, 0, 3840), note(62, 0, 1000), note(64, 1920, 1920)};
    const ClipId id_a = engine.clip_store().create(a);
    ClipContents b;
    b.beats = 4;
    b.notes = {note(67, 0, 3840)};
    const ClipId id_b = engine.clip_store().create(b);

    Script script = {{0, Command::make_transport(TransportAction::start)}, {0, Command::make_play_clip(0, id_a)}};
    std::int64_t frames = 0;
    SECTION("the clip stops mid-note")
    {
        script.push_back({150'000, Command::make_play_clip(0, pun::engine::no_clip)});
        frames = 200'000;
    }
    SECTION("another clip mid-note")
    {
        script.push_back({150'000, Command::make_play_clip(0, id_b)});
        script.push_back({260'000, Command::make_transport(TransportAction::stop)});
        frames = 300'000;
    }
    SECTION("the transport stops mid-note; PLAY again starts the clip on the next bar line")
    {
        script.push_back({150'000, Command::make_transport(TransportAction::stop)});
        script.push_back({160'000, Command::make_transport(TransportAction::start)});
        script.push_back({250'000, Command::make_transport(TransportAction::stop)});
        frames = 260'000;
    }
    const Rendered r = render(engine, frames, BlockSizes::random(1, 512, 3), script);
    const std::vector<NoteAt> got = clip_notes(r.events);
    check_balanced(got);
    CHECK(sounding_voices(engine) == 0);
    CHECK(r.out.back() == 0.0f);
    // The seam: at 96000 (the clip's end), the offs of 60 and 64 come before
    // the ons of 60 and 62, at the same frame.
    std::vector<NoteAt> at_seam;
    for (const NoteAt& n : got) {
        if (std::get<0>(n) == 96'000) {
            at_seam.push_back(n);
        }
    }
    REQUIRE(at_seam.size() == 4);
    CHECK(std::get<1>(at_seam[0]) == 0);
    CHECK(std::get<1>(at_seam[1]) == 0);
    CHECK(sorted(at_seam) == std::vector<NoteAt>{{96'000, 0, 60, 0}, {96'000, 0, 64, 0}, {96'000, 1, 60, 0}, {96'000, 1, 62, 0}});
    // Every off at the stop / change is at its command's frame.
    for (const NoteAt& n : got) {
        if (std::get<1>(n) == 0 && std::get<0>(n) > 96'000 && std::get<0>(n) < 192'000) {
            CHECK((std::get<0>(n) == 150'000 || std::get<0>(n) == 96'000 + 25'000)); // 62 ends after 1000 ticks
        }
    }
    const auto steps = of_type(r.events, EventType::clip_step);
    REQUIRE_FALSE(steps.empty());
    CHECK_FALSE(steps.back().payload.clip_step.playing); // the last step event says it stopped
    CHECK(steps.back().payload.clip_step.sounding == 0);
}

TEST_CASE("clips: a removed clip and its sounding notes stop at the block it is gone", "[clip-play][engine]")
{
    Engine engine(manual_config());
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(rate, 64);
    engine.publish(0, dc_instrument(0.25f));
    ClipContents a;
    a.beats = 4;
    a.notes = {note(60, 0, 3840)};
    const ClipId id = engine.clip_store().create(a);
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    REQUIRE(engine.play_clip(0, id));
    std::vector<Event> events;
    std::vector<float> out(64);
    float* outputs[] = {out.data()};
    const auto block = [&] {
        engine.render(outputs, 1, 64);
        Event e{};
        while (engine.pop_event(e)) {
            events.push_back(e);
        }
    };
    for (int i = 0; i < 10; ++i) {
        block();
    }
    CHECK(out.back() != 0.0f);
    REQUIRE(engine.clip_store().remove(id));
    block();
    CHECK(out.front() == 0.0f); // off at the block's first frame
    CHECK(sounding_voices(engine) == 0);
    const auto notes = clip_notes(events);
    check_balanced(notes);
    CHECK(std::get<0>(notes.back()) == 640);
    const auto steps = of_type(events, EventType::clip_step);
    CHECK_FALSE(steps.back().payload.clip_step.playing);
    CHECK(steps.back().payload.clip_step.clip == 0);
    for (int i = 0; i < 2000; ++i) { // over the next bar lines: nothing plays
        block();
        CHECK(out.back() == 0.0f);
    }
}

TEST_CASE("clips: two tracks play their clips at once, each on its own instrument", "[clip-play][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    engine.publish(0, dc_instrument(0.25f));
    engine.publish(1, dc_instrument(0.5f)); // not selected: its root plays as is
    ClipContents a;
    a.beats = 4;
    a.notes = {note(60, 0, 960), note(60, 1920, 960)}; // beats 1 and 3
    ClipContents b;
    b.beats = 8;
    b.notes = {note(60, 480, 960), note(60, 3840 + 2880, 960)}; // the "and" of 1, beat 4 of bar 2
    const ClipId ia = engine.clip_store().create(a);
    const ClipId ib = engine.clip_store().create(b);
    const Rendered r = render(engine, 400'000, BlockSizes::random(1, 512, 9),
                              {{0, Command::make_transport(TransportAction::start)},
                               {0, Command::make_play_clip(0, ia)},
                               {0, Command::make_play_clip(1, ib)}});
    const BeatMap beats(r.events);
    const std::int64_t known = beats.frame_of.rbegin()->second; // ticks after it need its length
    std::vector<NoteAt> want = expected_notes(beats, a, known, 0);
    const std::vector<NoteAt> want_b = expected_notes(beats, b, known, 1);
    want.insert(want.end(), want_b.begin(), want_b.end());
    std::vector<NoteAt> got = clip_notes(r.events);
    std::erase_if(got, [&](const NoteAt& n) { return std::get<0>(n) >= known; });
    REQUIRE(got.size() > 20);
    CHECK(sorted(got) == sorted(want));
    // Beat 1 (frame 0..12000): track 0 alone; the "and" of 1: both.
    CHECK(r.out[1000] == Catch::Approx(0.25f));
    CHECK(r.out[12'000 + 1000] == Catch::Approx(0.75f));
    CHECK(r.out[24'000 + 1000] == Catch::Approx(0.5f)); // beat 2: track 1 alone
    CHECK(r.out[36'000 + 1000] == 0.0f); // the "and" of 2: nothing
    CHECK(engine.keys_not_cached() == 0);
}

TEST_CASE("clips: a clip set while the transport plays joins at the transport's phase", "[clip-play][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    engine.publish(0, dc_instrument(0.25f));
    ClipContents c;
    c.beats = 8;
    for (ClipTick t = 0; t < 2 * 3840; t += 960) {
        c.notes.push_back(note(60, t, 480)); // every beat, half a beat long
    }
    const ClipId id = engine.clip_store().create(c);
    // Transport from frame 0; the clip is set in bar 4 at beat 2 + a bit:
    // the 2-bar clip is in its second bar there (bars 3-4 = its loop 2).
    const std::int64_t set_at = 3 * 96'000 + 24'000 + 5'000;
    const Rendered r = render(engine, 5 * 96'000, BlockSizes::random(1, 512, 2),
                              {{0, Command::make_transport(TransportAction::start)},
                               {set_at, Command::make_play_clip(0, id)}});
    const auto notes = clip_notes(r.events);
    REQUIRE_FALSE(notes.empty());
    // The note of beat 2 (started 5000 frames before) is not chased: the
    // first on is beat 3 of bar 4, clip tick 3840 + 1920.
    CHECK(notes.front() == NoteAt{3 * 96'000 + 48'000, 1, 60, 0});
    check_balanced(notes);
    const auto steps = of_type(r.events, EventType::clip_step);
    REQUIRE_FALSE(steps.empty());
    CHECK(steps.front().sample_time == set_at); // the step where it joined, at once
    CHECK(steps.front().payload.clip_step.step == 16 + 4); // 1/16 steps: bar 2, beat 2
    CHECK(steps.front().payload.clip_step.steps == 32);
    CHECK(steps.front().payload.clip_step.sounding == 0);
}

TEST_CASE("clips: step events come once per step, at the step's first frame, with the notes sounding",
          "[clip-play][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    engine.publish(0, dc_instrument(0.25f));
    ClipContents c;
    c.beats = 4;
    c.step = StepLength::eighth_triplet; // 12 steps of 320 ticks
    c.notes = {note(60, 0, 640), note(64, 320, 100), note(67, 330, 2000)};
    const ClipId id = engine.clip_store().create(c);
    const Rendered r = render(engine, 2 * 96'000 + 1, BlockSizes::random(1, 512, 4),
                              {{0, Command::make_transport(TransportAction::start)},
                               {0, Command::make_play_clip(0, id)}});
    const BeatMap beats(r.events);
    const auto steps = of_type(r.events, EventType::clip_step);
    REQUIRE(steps.size() == 25); // two loops, and loop 3's first step at the last frame
    for (std::size_t i = 0; i < steps.size(); ++i) {
        const auto& s = steps[i].payload.clip_step;
        CHECK(s.playing);
        CHECK(s.steps == 12);
        CHECK(s.step == i % 12);
        CHECK(s.clip == id);
        CHECK(steps[i].sample_time == beats.frame(static_cast<std::int64_t>(i) * 320));
    }
    CHECK(steps[0].payload.clip_step.sounding == 1);  // 60
    CHECK(steps[1].payload.clip_step.sounding == 2);  // 60 and 64 (67 starts 10 ticks later)
    CHECK(steps[2].payload.clip_step.sounding == 1);  // 67
    CHECK(steps[12].payload.clip_step.sounding == 1); // loop 2: 60 (67 ended at 2330)
}

TEST_CASE("clips: an edit takes effect at once; notes behind the playhead wait for the next loop",
          "[clip-play][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 64);
    engine.publish(0, dc_instrument(0.25f));
    ClipContents c;
    c.beats = 4;
    c.notes = {note(60, 0, 1920), note(62, 1920, 960)};
    const ClipId id = engine.clip_store().create(c);
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start))); // frame 0: at once
    REQUIRE(engine.play_clip(0, id));
    std::vector<Event> events;
    std::vector<float> out(64);
    float* outputs[] = {out.data()};
    std::int64_t frame = 0;
    const auto until = [&](std::int64_t f) {
        while (frame < f) {
            engine.render(outputs, 1, 64);
            frame += 64;
            Event e{};
            while (engine.pop_event(e)) {
                events.push_back(e);
            }
        }
    };
    until(12'000); // beat 1, 60 sounds (block-aligned: 12000 = 187.5 blocks -> 12032)
    const std::int64_t edit_at = frame;
    // Remove 60 (sounding), add 65 behind the playhead (tick 240), add 67 ahead (tick 1440).
    ClipContents edited = c;
    edited.notes = {note(62, 1920, 960), note(65, 240, 240), note(67, 1440, 240)};
    REQUIRE(engine.clip_store().update(id, edited));
    until(96'000 + 24'000);
    const auto notes = clip_notes(events);
    check_balanced(notes);
    const std::vector<NoteAt> want = {
        {0, 1, 60, 0},
        {edit_at, 0, 60, 0},       // removed while sounding: off at once
        {36'000, 1, 67, 0},        // ahead: plays this loop (tick 1440)
        {42'000, 0, 67, 0},
        {48'000, 1, 62, 0},
        {72'000, 0, 62, 0},
        {96'000 + 6'000, 1, 65, 0}, // behind: the next loop
        {96'000 + 12'000, 0, 65, 0},
    };
    CHECK(notes == want);

    SECTION("a shortened sounding note ends at its new end, or at once if that has passed")
    {
        ClipContents longer = edited;
        longer.notes = {note(62, 1920, 960), note(65, 240, 3000)}; // 65: ticks 240-3240
        REQUIRE(engine.clip_store().update(id, longer));
        until(2 * 96'000 + 12'000); // loop 3: 65 sounds from 198000
        ClipContents shorter = longer;
        shorter.notes = {note(62, 1920, 960), note(65, 240, 100)}; // its new end (tick 340) has passed
        REQUIRE(engine.clip_store().update(id, shorter));
        const std::int64_t cut_at = frame;
        until(3 * 96'000);
        const auto all = clip_notes(events);
        check_balanced(all);
        const auto off = std::find(all.begin(), all.end(), NoteAt{cut_at, 0, 65, 0});
        CHECK(off != all.end());
    }
}

TEST_CASE("clips: 16 tracks with clips, edits and transport changes don't allocate or lock on the audio thread",
          "[clip-play][engine][realtime][rt-guard]")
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
            engine.publish(t, dc_instrument(0.01f));
            ClipContents c;
            c.beats = (1 + static_cast<std::uint32_t>(t % 3)) * 4;
            for (ClipTick s = 0; s < c.beats * 960; s += 120) {
                c.notes.push_back(note(static_cast<std::uint8_t>(48 + (s / 120 + t) % 24), s, 200));
            }
            ids.push_back(engine.clip_store().create(c));
            REQUIRE(engine.play_clip(t, ids.back()));
        }
        REQUIRE(engine.push_command(Command::make_set_tempo(300.0)));
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        std::vector<float> l(128), r(128);
        float* outputs[] = {l.data(), r.data()};
        Event e{};
        std::size_t clip_notes_seen = 0;
        for (int b = 0; b < 3000; ++b) {
            engine.render(outputs, 2, 128);
            while (engine.pop_event(e)) {
                clip_notes_seen += e.type == EventType::clip_note ? 1u : 0u;
            }
            if (b % 50 == 7) { // an edit on some track
                const std::size_t t = static_cast<std::size_t>(b / 50) % ids.size();
                if (t == 5 && b > 2000) {
                    continue; // removed
                }
                ClipContents c = engine.clip_store().get(ids[t])->contents();
                c = pun::engine::toggle_step(std::move(c), 50, static_cast<std::uint32_t>(b % 16));
                REQUIRE(engine.clip_store().update(ids[t], std::move(c)));
            }
            if (b == 1000) {
                REQUIRE(engine.push_command(Command::make_transport(TransportAction::stop)));
            }
            if (b == 1100) {
                REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
            }
            if (b == 1500) {
                REQUIRE(engine.stop_clip(3));
                REQUIRE(engine.play_clip(4, ids[0]));
            }
            if (b == 2000) {
                REQUIRE(engine.clip_store().remove(ids[5]));
            }
        }
        CHECK(log.total() == 0);
        CHECK(clip_notes_seen > 2000);
    } else {
        SUCCEED("guard compiled out in release builds");
    }
}
