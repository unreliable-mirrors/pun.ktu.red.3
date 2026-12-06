// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// ● REC into a clip (issue #36, ADR 0056, 0069): REC arms and starts on the
// grid's next bar line (rec_armed countdown, rec_started); played notes go
// into the clip as it loops (ODUB adds, REPL clears the steps the playhead
// passes); REC again stops at the bar line, twice at once; a pass is one
// undo step; notes are quantized to the step (or not).

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/record.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <map>
#include <vector>

using pun::engine::ClipContents;
using pun::engine::ClipId;
using pun::engine::ClipNote;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::RecordMode;
using pun::engine::RecordOptions;
using pun::engine::RecordResult;
using pun::engine::RecPhase;
using pun::engine::StepLength;
using pun::engine::TransportAction;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;

namespace {

constexpr double rate = 48000.0;
constexpr std::int64_t frames_per_beat = 24000; // 120 BPM at 48 kHz

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

std::int64_t frame(double beat)
{
    return static_cast<std::int64_t>(beat * static_cast<double>(frames_per_beat));
}

void play(Script& script, std::uint8_t pitch, double on_beat, double off_beat, float velocity = 1.0f)
{
    script.push_back({frame(on_beat), Command::make_note_on(pitch, velocity)});
    script.push_back({frame(off_beat), Command::make_note_off(pitch)});
}

ClipNote note(std::uint8_t pitch, double beat, double beats, std::uint8_t velocity = 100)
{
    return ClipNote{pitch, static_cast<pun::engine::ClipTick>(beat * 960.0),
                    static_cast<pun::engine::ClipTick>(beats * 960.0), velocity, false};
}

// Renders on to grid beat `to`, `chunk` beats at a time, calling
// update_recording() after each chunk (the app's UI timer). Script commands
// go to the chunk they fall in. Collects events and finished passes.
struct Run {
    Engine& engine;
    std::vector<Event> events;
    std::vector<RecordResult> results;
    double chunk = 0.05;
    std::uint32_t seed = 0; // 0: fixed blocks of 128

    void to(double beat, Script script = {})
    {
        std::stable_sort(script.begin(), script.end(),
                         [](const auto& a, const auto& b) { return a.time < b.time; });
        std::size_t i = 0;
        while (i < script.size() && script[i].time < engine.sample_time()) {
            ++i; // given to an earlier call
        }
        const std::int64_t end = frame(beat);
        while (engine.sample_time() < end) {
            const std::int64_t n = std::min(end - engine.sample_time(), std::max<std::int64_t>(1, frame(chunk)));
            OfflineRenderOptions options;
            options.channels = 1;
            options.blocks = seed == 0 ? BlockSizes::fixed(128) : BlockSizes::random(1, 512, seed++);
            options.events = &events;
            while (i < script.size() && script[i].time < engine.sample_time() + n) {
                options.script.push_back(script[i++]);
            }
            (void)pun::test::render_offline(engine, n, options);
            for (RecordResult& r : engine.update_recording()) {
                results.push_back(std::move(r));
            }
        }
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

const ClipNote* find(std::span<const ClipNote> notes, std::uint8_t pitch, double beat)
{
    for (const ClipNote& n : notes) {
        if (n.pitch == pitch && n.start == static_cast<pun::engine::ClipTick>(beat * 960.0)) {
            return &n;
        }
    }
    return nullptr;
}

// A 1-bar clip playing on track 0 from grid beat 0 (the transport starts at frame 0).
ClipId playing_clip(Engine& engine, ClipContents contents = {})
{
    const ClipId id = engine.clip_store().create(std::move(contents));
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    REQUIRE(engine.play_clip(0, id));
    return id;
}

} // namespace

TEST_CASE("rec: clear_passed removes the notes starting in the steps passed and cuts those sounding into them",
          "[rec]")
{
    ClipContents c;
    c.beats = 4;
    c.notes = {note(48, 0.0, 0.25), note(50, 0.5, 1.0), note(52, 1.0, 0.25), note(53, 2.0, 0.25),
               note(55, 3.5, 0.25)};
    // Beats [1, 3): 52 and 53 go, 50 is cut at beat 1.
    ClipContents out = pun::engine::clear_passed(c, 960, 2 * 960);
    REQUIRE(out.notes.size() == 3);
    CHECK(find(out.notes, 48, 0.0) != nullptr);
    CHECK(find(out.notes, 50, 0.5)->length == 480);
    CHECK(find(out.notes, 55, 3.5) != nullptr);
    // Wrapping: beats [3, 4) and [0, 0.75).
    out = pun::engine::clear_passed(c, 3 * 960, 960 + 720);
    REQUIRE(out.notes.size() == 2);
    CHECK(find(out.notes, 52, 1.0) != nullptr);
    CHECK(find(out.notes, 53, 2.0) != nullptr);
    CHECK(find(out.notes, 48, 0.0) == nullptr);
    CHECK(find(out.notes, 55, 3.5) == nullptr);
    CHECK(find(out.notes, 50, 0.5) == nullptr);
    // A whole loop or more: all of it. Nothing passed: nothing.
    CHECK(pun::engine::clear_passed(c, 100, 3840).notes.empty());
    CHECK(pun::engine::clear_passed(c, 100, 0).notes.size() == 5);
}

TEST_CASE("rec: an armed REC counts the beats down and starts exactly on the bar line", "[rec][engine]")
{
    for (const std::uint32_t seed : {0u, 7u, 21u}) {
        Engine engine(manual_config());
        engine.prepare(rate, 512);
        const ClipId id = playing_clip(engine);
        Run run{engine};
        run.seed = seed;
        run.to(1.3);
        CHECK(engine.rec_status(0).phase == RecPhase::idle);
        REQUIRE(engine.press_rec(0));
        run.to(3.5);
        CHECK(engine.rec_status(0).phase == RecPhase::armed);
        CHECK(engine.rec_status(0).start_beat == 4.0);
        run.to(4.5);
        CHECK(engine.rec_status(0).phase == RecPhase::recording);

        const std::vector<Event> armed = run.of(EventType::rec_armed);
        REQUIRE(armed.size() == 4);
        CHECK(armed[0].sample_time >= frame(1.3));
        CHECK(armed[0].sample_time < frame(1.3) + 512 * 2);
        CHECK(armed[0].payload.rec.armed);
        CHECK(armed[0].payload.rec.beats_left == 3);
        CHECK_FALSE(armed[0].payload.rec.stopping);
        CHECK(armed[1].sample_time == frame(2.0));
        CHECK(armed[1].payload.rec.beats_left == 2);
        CHECK(armed[2].sample_time == frame(3.0));
        CHECK(armed[2].payload.rec.beats_left == 1);
        CHECK(armed[3].sample_time == frame(4.0));
        CHECK_FALSE(armed[3].payload.rec.armed);
        const std::vector<Event> started = run.of(EventType::rec_started);
        REQUIRE(started.size() == 1);
        CHECK(started[0].sample_time == frame(4.0)); // the bar line's own frame
        CHECK(started[0].payload.rec.track == 0);
        CHECK(started[0].payload.rec.pass == 1);
        CHECK(engine.clip_store().get(id)->version() == 1); // nothing played: nothing changed
    }
}

TEST_CASE("rec: with no clip and the transport stopped, REC makes a clip and starts both on the bar line; "
          "REC again stops at the bar line, one undo step",
          "[rec][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    Run run{engine};
    run.to(1.5); // the grid runs; the transport is stopped
    const std::size_t clips_before = engine.clip_store().size();
    RecordOptions options;
    options.new_bars = 1;
    REQUIRE(engine.press_rec(0, options));
    CHECK(engine.clip_store().size() == clips_before + 1);
    run.to(3.9);
    CHECK(engine.transport_mode() == Engine::transport_armed);

    Script script;
    play(script, 60, 3.92, 4.4, 0.5f); // a little early: the pass's first step
    play(script, 62, 5.26, 5.5);       // a little late: beat 1.25
    play(script, 64, 6.98, 7.2);       // beat 3
    play(script, 65, 7.9, 8.2);        // the last half step: wraps to the start
    play(script, 67, 8.3, 8.4);        // after the stop
    run.to(6.2, script);
    CHECK(engine.transport_mode() == Engine::transport_playing);
    const ClipId id = engine.track_clip(0).playing;
    REQUIRE(id != pun::engine::no_clip);
    CHECK(engine.track_clip(0).origin_beat == Catch::Approx(4.0).margin(1e-6));
    // Heard on the next loop: the notes played so far are in the clip already.
    CHECK(engine.clip_store().get(id)->notes().size() == 2);

    REQUIRE(engine.press_rec(0)); // stops at the next bar line: beat 8
    CHECK(engine.rec_status(0).phase == RecPhase::recording);
    run.to(9.0, script);
    CHECK(engine.rec_status(0).phase == RecPhase::idle);

    const std::vector<Event> stopped = run.of(EventType::rec_stopped);
    REQUIRE(stopped.size() == 1);
    CHECK(stopped[0].sample_time == frame(8.0));
    const std::vector<Event> armed = run.of(EventType::rec_armed);
    REQUIRE(armed.size() >= 3);
    CHECK(armed.back().sample_time == frame(8.0));
    CHECK(armed.back().payload.rec.stopping);
    CHECK_FALSE(armed.back().payload.rec.armed);
    CHECK(armed[armed.size() - 2].payload.rec.stopping); // the stop's countdown
    CHECK(armed[armed.size() - 2].payload.rec.beats_left == 1);
    const std::vector<Event> transport = run.of(EventType::transport);
    REQUIRE_FALSE(transport.empty());
    CHECK(transport.back().sample_time == frame(4.0));
    CHECK(run.of(EventType::rec_started).at(0).sample_time == frame(4.0));

    REQUIRE(run.results.size() == 1);
    const RecordResult& r = run.results[0];
    CHECK(r.clip == id);
    CHECK(r.created);
    CHECK(r.started);
    CHECK(r.changed);
    CHECK(r.previous_version == 1);
    REQUIRE(r.previous != nullptr);
    CHECK(r.previous->notes().empty()); // undo: back to the empty clip
    CHECK(r.version == engine.clip_store().get(id)->version());
    CHECK(r.added == 4);
    CHECK(r.from_beat == 4.0);
    CHECK(r.to_beat == 8.0);
    CHECK(engine.last_record(0).pass == r.pass);

    const auto clip = engine.clip_store().get(id);
    CHECK(clip->beats() == 4);
    const std::span<const ClipNote> notes = clip->notes();
    REQUIRE(notes.size() == 4);
    CHECK(find(notes, 60, 0.0)->length == 480);
    CHECK(find(notes, 60, 0.0)->velocity == 64);
    CHECK(find(notes, 62, 1.25) != nullptr);
    CHECK(find(notes, 64, 3.0) != nullptr);
    CHECK(find(notes, 65, 0.0) != nullptr);

    // Nothing more happens after the pass: no new versions.
    const std::uint64_t version = clip->version();
    run.to(12.0);
    CHECK(engine.clip_store().get(id)->version() == version);
}

TEST_CASE("rec: in 3/4 a new 1-bar recording is 3 beats, from a 3/4 bar line to the next",
          "[rec][engine][meter]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    REQUIRE(engine.push_command(Command::make_set_beats_per_bar(3))); // 3/4 from beat 0: bar lines 0, 3, 6, 9
    Run run{engine};
    run.to(1.5);
    REQUIRE(engine.beats_per_bar() == 3);
    RecordOptions options;
    options.new_bars = 1;
    REQUIRE(engine.press_rec(0, options));
    Script script;
    play(script, 60, 3.0, 3.5);
    play(script, 64, 5.0, 5.25);
    run.to(4.5, script);
    const ClipId id = engine.track_clip(0).playing;
    REQUIRE(id != pun::engine::no_clip);
    CHECK(engine.clip_store().get(id)->beats() == 3);
    CHECK(engine.track_clip(0).origin_beat == Catch::Approx(3.0).margin(1e-6));
    REQUIRE(engine.press_rec(0)); // stops at the next 3/4 bar line: beat 6
    run.to(6.5, script);
    CHECK(engine.rec_status(0).phase == RecPhase::idle);
    REQUIRE(run.results.size() == 1);
    CHECK(run.results[0].from_beat == 3.0);
    CHECK(run.results[0].to_beat == 6.0);
    const auto clip = engine.clip_store().get(id);
    CHECK(clip->beats() == 3);
    const std::span<const ClipNote> notes = clip->notes();
    REQUIRE(notes.size() == 2);
    CHECK(find(notes, 60, 0.0) != nullptr);
    CHECK(find(notes, 64, 2.0) != nullptr);
    CHECK(clip->length_ticks() == 3 * 960); // it loops on its 3 beats

    // 2 bars: 6 beats.
    Engine two(manual_config());
    two.prepare(rate, 256);
    REQUIRE(two.push_command(Command::make_set_beats_per_bar(3)));
    Run run2{two};
    run2.to(1.5);
    options.new_bars = 2;
    REQUIRE(two.press_rec(0, options));
    run2.to(3.5);
    REQUIRE(two.track_clip(0).playing != pun::engine::no_clip);
    CHECK(two.clip_store().get(two.track_clip(0).playing)->beats() == 6);
}

TEST_CASE("rec: overdubbing over 3 loops keeps every pass, each heard on the next loop", "[rec][engine]")
{
    for (const std::uint32_t seed : {0u, 3u}) {
        Engine engine(manual_config());
        engine.prepare(rate, 512);
        ClipContents c;
        c.beats = 4;
        c.notes = {note(48, 0.5, 0.25)};
        const ClipId id = playing_clip(engine, c);
        Run run{engine};
        run.seed = seed;
        run.to(2.0);
        REQUIRE(engine.press_rec(0)); // starts at 4
        Script script;
        play(script, 60, 4.0, 4.25);   // loop 1, beat 0
        play(script, 62, 9.0, 9.25);   // loop 2, beat 1
        play(script, 64, 14.0, 14.25); // loop 3, beat 2
        run.to(13.5, script);
        REQUIRE(engine.press_rec(0)); // stops at 16
        run.to(16.5, script);

        REQUIRE(run.results.size() == 1);
        const RecordResult& r = run.results[0];
        CHECK_FALSE(r.created);
        CHECK(r.mode == RecordMode::overdub);
        CHECK(r.previous_version == 1);
        CHECK(r.previous->notes().size() == 1);
        CHECK(r.added == 3);
        CHECK(r.cleared == 0);
        const auto clip = engine.clip_store().get(id);
        CHECK(r.version == clip->version());
        CHECK(clip->version() > 2); // versions went out as the pass went
        REQUIRE(clip->notes().size() == 4);
        CHECK(find(clip->notes(), 48, 0.5) != nullptr);
        CHECK(find(clip->notes(), 60, 0.0) != nullptr);
        CHECK(find(clip->notes(), 62, 1.0) != nullptr);
        CHECK(find(clip->notes(), 64, 2.0) != nullptr);

        // The clip played each note on the loops after it was played.
        std::map<std::uint8_t, std::vector<std::int64_t>> ons;
        for (const Event& e : run.of(EventType::clip_note)) {
            if (e.payload.clip_note.on) {
                ons[e.payload.clip_note.pitch].push_back(e.sample_time);
            }
        }
        CHECK(ons[60] == std::vector<std::int64_t>{frame(8.0), frame(12.0), frame(16.0)});
        CHECK(ons[62] == std::vector<std::int64_t>{frame(13.0)});
        CHECK(ons[64].empty()); // loop 4 hasn't reached beat 2 yet
    }
}

TEST_CASE("rec: replace clears only the steps it passed, a beat ahead while it runs", "[rec][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    // 2 bars, launched at grid beat 4: clip beat b plays at grid 4 + b (+8 per loop).
    ClipContents c;
    c.beats = 8;
    c.notes = {note(48, 0.0, 0.25), note(50, 2.0, 3.0), note(52, 4.0, 0.25), note(54, 6.0, 0.25),
               note(56, 7.0, 0.25)};
    const ClipId id = engine.clip_store().create(c);
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    Run run{engine};
    run.to(0.5);
    REQUIRE(engine.launch_clip(0, id)); // at the next bar line: 4
    run.to(5.0);
    REQUIRE(engine.track_clip(0).playing == id);
    RecordOptions options;
    options.mode = RecordMode::replace;
    REQUIRE(engine.press_rec(0, options)); // starts at grid 8: clip beat 4
    Script script;
    play(script, 60, 9.0, 9.2); // clip beat 5
    run.to(10.25, script);
    // While it runs: cleared a beat ahead of the playhead.
    const auto during = engine.clip_store().get(id);
    CHECK(find(during->notes(), 52, 4.0) == nullptr);
    CHECK(find(during->notes(), 54, 6.0) == nullptr);
    CHECK(find(during->notes(), 56, 7.0) == nullptr); // clip beat 7 is within the beat ahead
    CHECK(find(during->notes(), 60, 5.0) != nullptr);
    REQUIRE(engine.press_rec(0)); // stopping
    REQUIRE(engine.press_rec(0)); // twice: stops at once
    run.to(10.5, script);
    CHECK(engine.rec_status(0).phase == RecPhase::idle);

    REQUIRE(run.results.size() == 1);
    const RecordResult& r = run.results[0];
    CHECK(r.mode == RecordMode::replace);
    CHECK(r.from_beat == 8.0);
    CHECK(r.to_beat == Catch::Approx(10.25).margin(0.02)); // at the press
    CHECK(r.added == 1);
    CHECK(r.cleared == 2);
    const auto clip = engine.clip_store().get(id);
    const std::span<const ClipNote> notes = clip->notes();
    REQUIRE(notes.size() == 4);
    CHECK(find(notes, 48, 0.0) != nullptr);        // before the pass: kept
    CHECK(find(notes, 50, 2.0)->length == 2 * 960); // sounded into it: cut where it begins
    CHECK(find(notes, 60, 5.0) != nullptr);        // recorded
    CHECK(find(notes, 56, 7.0) != nullptr);        // cleared ahead, then back: not passed

    // The old note at clip beat 4 (grid 8) never played once the pass was armed.
    for (const Event& e : run.of(EventType::clip_note)) {
        if (e.payload.clip_note.pitch == 52) {
            CHECK(e.sample_time < frame(8.0));
        }
    }
}

TEST_CASE("rec: quantize off keeps the tick as played", "[rec][engine]")
{
    for (const bool quantize : {true, false}) {
        Engine engine(manual_config());
        engine.prepare(rate, 128);
        const ClipId id = playing_clip(engine);
        Run run{engine};
        run.to(1.0);
        RecordOptions options;
        options.quantize = quantize;
        REQUIRE(engine.press_rec(0, options));
        Script script;
        play(script, 60, 5.1, 5.3);
        run.to(6.0, script);
        REQUIRE(engine.press_rec(0));
        REQUIRE(engine.press_rec(0));
        run.to(6.5);
        const auto clip = engine.clip_store().get(id);
        REQUIRE(clip->notes().size() == 1);
        const ClipNote n = clip->notes()[0];
        if (quantize) {
            CHECK(n.start == 960);
            CHECK(n.length == 240);
        } else {
            CHECK(n.start >= 1055);
            CHECK(n.start <= 1057); // 1.1 beats
            CHECK(n.length >= 191);
            CHECK(n.length <= 193); // 0.2 beats
        }
    }
}

TEST_CASE("rec: a press while armed disarms and changes nothing; the transport stopping ends a pass",
          "[rec][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    ClipContents c;
    c.notes = {note(48, 0.0, 0.25)};
    const ClipId id = playing_clip(engine, c);
    Run run{engine};
    run.to(1.0);
    RecordOptions options;
    options.mode = RecordMode::replace;
    REQUIRE(engine.press_rec(0, options));
    run.to(3.5); // REPL has cleared ahead of the start already
    CHECK(engine.clip_store().get(id)->notes().empty());
    REQUIRE(engine.press_rec(0)); // disarm
    run.to(4.5);
    CHECK(engine.rec_status(0).phase == RecPhase::idle);
    CHECK(run.of(EventType::rec_started).empty());
    CHECK_FALSE(run.of(EventType::rec_armed).back().payload.rec.armed);
    REQUIRE(run.results.size() == 1);
    CHECK_FALSE(run.results[0].started);
    CHECK_FALSE(run.results[0].changed);
    REQUIRE(engine.clip_store().get(id)->notes().size() == 1); // back as it was
    CHECK(engine.clip_store().get(id)->notes()[0] == c.notes[0]);

    // A pass the transport stops.
    REQUIRE(engine.press_rec(0, options)); // starts at 8
    Script script;
    play(script, 60, 9.0, 9.25);
    script.push_back({frame(10.0), Command::make_transport(TransportAction::stop)});
    run.to(11.0, script);
    CHECK(engine.rec_status(0).phase == RecPhase::idle);
    REQUIRE(run.results.size() == 2);
    CHECK(run.results[1].started);
    CHECK(run.results[1].to_beat == Catch::Approx(10.0));
    CHECK(run.of(EventType::rec_stopped).back().sample_time == frame(10.0));
    CHECK(find(engine.clip_store().get(id)->notes(), 60, 1.0) != nullptr);
    CHECK(find(engine.clip_store().get(id)->notes(), 48, 0.0) == nullptr); // REPL passed it at 8
}

TEST_CASE("rec: a held note ends at the stop; no hanging notes, no allocation on the audio thread",
          "[rec][engine][realtime][rt-guard]")
{
    pun::test::ViolationLog log;
    EngineConfig config = manual_config();
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
    }
    Engine engine(config);
    engine.prepare(rate, 128);
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 480000), 60,
                                                  pun::test::instant_envelope()));
    ClipContents c;
    c.notes = {note(48, 0.0, 0.5), note(50, 1.0, 2.5)};
    const ClipId id = playing_clip(engine, c);
    Run run{engine};
    run.seed = 5;
    run.to(2.0);
    RecordOptions options;
    options.mode = RecordMode::replace;
    REQUIRE(engine.press_rec(0, options));
    Script script;
    script.push_back({frame(5.0), Command::make_note_on(60, 1.0f)});
    script.push_back({frame(9.5), Command::make_note_off(60)}); // held past the stop
    play(script, 62, 6.0, 6.5);
    run.to(7.0, script);
    REQUIRE(engine.press_rec(0)); // stops at 8
    run.to(10.0, script);
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::stop)));
    run.to(10.5);

    const auto clip = engine.clip_store().get(id);
    const ClipNote* held = find(clip->notes(), 60, 1.0);
    REQUIRE(held != nullptr);
    CHECK(held->length == 3 * 960); // to the stop at 8 (clip beat 4: the clip's end)
    CHECK(find(clip->notes(), 62, 2.0) != nullptr);
    CHECK(find(clip->notes(), 48, 0.0) == nullptr);

    std::map<std::uint8_t, int> balance;
    for (const Event& e : run.of(EventType::clip_note)) {
        balance[e.payload.clip_note.pitch] += e.payload.clip_note.on ? 1 : -1;
    }
    for (const auto& [pitch, n] : balance) {
        CHECK(n == 0);
    }
    std::size_t sounding = 0;
    for (std::size_t s = 0; s < engine.voices().voice_count(); ++s) {
        sounding += engine.voices().info(s).stage != pun::engine::AmpEnvelope::Stage::idle ? 1u : 0u;
    }
    CHECK(sounding == 0);
    CHECK(log.total() == 0);
}
