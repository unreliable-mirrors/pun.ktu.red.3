// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// + ADD LAST (issue #35, ADR 0056, 0068): the notes played over the last
// clip length, aligned to the clip's bars (its own loop while it plays, the
// grid's bars otherwise), quantized to its step length (nearest step, a half
// step rounds up), are added to the clip as one new version; with no clip a
// new one is made; nothing played changes nothing.

#include "support/offline_render.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/add_last.hpp>
#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/played_notes.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <vector>

using pun::engine::AddLastOptions;
using pun::engine::AddLastResult;
using pun::engine::AddLastWindow;
using pun::engine::ClipContents;
using pun::engine::ClipId;
using pun::engine::ClipNote;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::PlayedNote;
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

void render(Engine& engine, std::int64_t frames, BlockSizes blocks, Script script = {})
{
    OfflineRenderOptions options;
    options.channels = 1;
    options.blocks = std::move(blocks);
    options.script = std::move(script);
    (void)pun::test::render_offline(engine, frames, options);
}

PlayedNote played(std::uint8_t pitch, double on_beat, double off_beat, float velocity = 1.0f)
{
    PlayedNote n;
    n.pitch = pitch;
    n.velocity = velocity;
    n.on_beat = on_beat;
    n.off_beat = off_beat;
    return n;
}

std::int64_t frame(double beat)
{
    return static_cast<std::int64_t>(beat * static_cast<double>(frames_per_beat));
}

// A note on at `on_beat` and its off at `off_beat` (grid beats), to the selected track.
void play(Script& script, std::uint8_t pitch, double on_beat, double off_beat, float velocity)
{
    script.push_back({frame(on_beat), Command::make_note_on(pitch, velocity)});
    script.push_back({frame(off_beat), Command::make_note_off(pitch)});
}

const ClipNote* find(const std::vector<ClipNote>& notes, std::uint8_t pitch, std::uint32_t start)
{
    for (const ClipNote& n : notes) {
        if (n.pitch == pitch && n.start == start) {
            return &n;
        }
    }
    return nullptr;
}

} // namespace

TEST_CASE("add last: the window ends at the bar line just passed, on the clip's bars or the grid's",
          "[add-last]")
{
    // Stopped (grid bars): a 2-bar clip, pressed a little after beat 8.
    AddLastWindow w = pun::engine::add_last_window(8.3, 8, false, 0.0);
    CHECK(w.to_beat == 8.0);
    CHECK(w.from_beat == 0.0);
    CHECK(w.anchor_beat == 0.0);
    // Exactly on a bar line: that one has passed.
    CHECK(pun::engine::add_last_window(8.0, 4, false, 0.0).to_beat == 8.0);
    CHECK(pun::engine::add_last_window(6.999, 4, false, 0.0).to_beat == 4.0);
    // Playing, launched on beat 1: its bars are 1, 5, 9, ...
    w = pun::engine::add_last_window(11.5, 8, true, 1.0);
    CHECK(w.to_beat == 9.0);
    CHECK(w.from_beat == 1.0);
    CHECK(w.anchor_beat == 1.0);
}

TEST_CASE("add last: a press in the last beat of a bar ends the window at the coming bar line", "[add-last]")
{
    // Grid bars: beat 4.3 of bar 2 is grid beat 7.5.
    AddLastWindow w = pun::engine::add_last_window(7.5, 8, false, 0.0);
    CHECK(w.to_beat == 8.0);
    CHECK(w.from_beat == 0.0);
    CHECK(w.anchor_beat == 0.0);
    CHECK(w.press_beat == 7.5);
    // The last beat starts on beat 4 itself; just before it, the bar line passed.
    CHECK(pun::engine::add_last_window(7.0, 4, false, 0.0).to_beat == 8.0);
    CHECK(pun::engine::add_last_window(7.999, 4, false, 0.0).to_beat == 8.0);
    CHECK(pun::engine::add_last_window(6.99, 4, false, 0.0).to_beat == 4.0);
    CHECK(pun::engine::add_last_window(8.0, 4, false, 0.0).to_beat == 8.0); // the bar line itself: passed
    // The clip's own bars while it plays (bars at 1, 5, 9, 13...).
    w = pun::engine::add_last_window(12.5, 8, true, 1.0);
    CHECK(w.to_beat == 13.0);
    CHECK(w.from_beat == 5.0);
    CHECK(w.anchor_beat == 1.0);
    CHECK(pun::engine::add_last_window(11.9, 8, true, 1.0).to_beat == 9.0);

    // Only the notes played up to the press are there; they land whole, the
    // last bar's included, and a note held at the press ends there.
    PlayedNote held = played(67, 7.25, 0.0);
    held.held = true;
    const std::vector<PlayedNote> in = {played(60, 0.0, 0.5), played(64, 4.0, 4.5), held};
    const std::vector<ClipNote> out = pun::engine::place_played_notes(in, pun::engine::add_last_window(7.5, 8, false, 0.0),
                                                                      2 * 3840, StepLength::sixteenth);
    REQUIRE(out.size() == 3);
    CHECK(find(out, 60, 0) != nullptr);
    CHECK(find(out, 64, 4 * 960) != nullptr);
    const ClipNote* n = find(out, 67, 7 * 960 + 240);
    REQUIRE(n != nullptr);
    CHECK(n->length == 240); // to the press at 7.5
}

TEST_CASE("add last: notes land on the nearest step with their velocities; lengths are whole steps", "[add-last]")
{
    const AddLastWindow w = pun::engine::add_last_window(8.1, 8, false, 0.0); // [0, 8)
    const std::vector<PlayedNote> in = {
        played(60, 0.02, 0.5, 0.5f),     // just late: step 0, 2 steps
        played(62, 1.0 - 0.06, 1.2, 1.0f), // a bit early: step 4 (beat 1), length 1 step (0.2 -> 0.25)
        played(64, 2.125, 2.13, 0.25f),  // exactly half a step: rounds up to step 9; at least one step
        played(65, -0.1, 0.4, 0.8f),     // less than half a step before the window: step 0
        played(67, -0.13, 0.4, 0.8f),    // more than half a step before it: left out
        played(71, 7.9, 8.4, 0.6f),      // in the last half step: wraps to step 0
        played(72, 7.5, 9.0, 0.7f),      // runs past the clip's end: cut there
    };
    const std::vector<ClipNote> out = pun::engine::place_played_notes(in, w, 2 * 3840, StepLength::sixteenth);
    REQUIRE(out.size() == 6);
    CHECK(find(out, 65, 0) != nullptr);
    CHECK(find(out, 67, 0) == nullptr);
    const ClipNote* n = find(out, 60, 0);
    REQUIRE(n != nullptr);
    CHECK(n->length == 480);
    CHECK(n->velocity == 64); // 0.5 * 127 = 63.5, rounded
    n = find(out, 62, 960);
    REQUIRE(n != nullptr);
    CHECK(n->length == 240);
    CHECK(n->velocity == 127);
    n = find(out, 64, 9 * 240);
    REQUIRE(n != nullptr);
    CHECK(n->length == 240);
    CHECK(n->velocity == 32);
    n = find(out, 71, 0);
    REQUIRE(n != nullptr);
    CHECK(n->length == 480); // 7.9 -> 8.0, 8.4 -> 8.5: 2 steps
    n = find(out, 72, 7 * 960 + 480);
    REQUIRE(n != nullptr);
    CHECK(n->length == 1440); // 1.5 beats; the clip cuts it at its end (normalize)
    ClipContents c;
    c.beats = 8;
    c.notes = out;
    c = pun::engine::normalize(c);
    CHECK(find(c.notes, 72, 7 * 960 + 480)->length == 480);

    // A held note ends at the press; a note of another step length rounds to it.
    PlayedNote held = played(48, 6.0, 0.0);
    held.held = true;
    const std::vector<ClipNote> h = pun::engine::place_played_notes(std::vector<PlayedNote>{held}, w, 2 * 3840,
                                                                    StepLength::eighth);
    REQUIRE(h.size() == 1);
    CHECK(h[0].start == 6 * 960);
    CHECK(h[0].length == 2 * 960); // to the press at 8.1, rounded to 8.0
    const std::vector<ClipNote> t = pun::engine::place_played_notes(std::vector<PlayedNote>{played(50, 0.3, 0.4)}, w,
                                                                    2 * 3840, StepLength::eighth_triplet);
    REQUIRE(t.size() == 1);
    CHECK(t[0].start == 320); // 0.3 beats is nearest the 1/8T line at 1/3
    CHECK(t[0].length == 320);
}

TEST_CASE("add last: stopped, a phrase over the last 2 bars makes a new 2-bar clip on the right steps",
          "[add-last][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    Script script;
    play(script, 60, 0.0, 0.5, 0.75f);
    play(script, 63, 1.98, 2.5, 0.5f);  // a little early: beat 2
    play(script, 67, 4.26, 4.5, 1.0f);  // a little late: beat 4.25
    play(script, 70, 7.5, 7.75, 0.25f);
    render(engine, frame(8.2), BlockSizes::fixed(128), script);
    CHECK(engine.track_clip(0).current() == pun::engine::no_clip);

    const std::size_t clips_before = engine.clip_store().size();
    AddLastOptions options;
    options.new_bars = 2;
    const AddLastResult r = engine.add_last(0, options);
    REQUIRE(r.clip != pun::engine::no_clip);
    CHECK(r.created);
    CHECK(r.version == 1);
    CHECK(r.previous_version == 0);
    CHECK(r.added == 4);
    CHECK(r.from_beat == 0.0);
    CHECK(r.to_beat == 8.0);
    CHECK(engine.clip_store().size() == clips_before + 1);

    const auto clip = engine.clip_store().get(r.clip);
    REQUIRE(clip != nullptr);
    CHECK(clip->beats() == 8);
    CHECK(clip->step() == StepLength::sixteenth);
    const std::vector<ClipNote> notes(clip->notes().begin(), clip->notes().end());
    REQUIRE(notes.size() == 4);
    CHECK(notes[0] == ClipNote{60, 0, 480, 95, false}); // 0.75 * 127 = 95.25
    CHECK(notes[1] == ClipNote{63, 2 * 960, 480, 64, false});
    CHECK(notes[2] == ClipNote{67, 4 * 960 + 240, 240, 127, false});
    CHECK(notes[3] == ClipNote{70, 7 * 960 + 480, 240, 32, false});
}

TEST_CASE("add last: nothing played adds nothing", "[add-last][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    const ClipId id = engine.clip_store().create(ClipContents{});
    render(engine, frame(9.0), BlockSizes::fixed(256));
    AddLastOptions options;
    CHECK(engine.add_last(0, options).clip == pun::engine::no_clip);
    CHECK(engine.clip_store().size() == 1); // no new clip
    options.clip = id;
    const AddLastResult r = engine.add_last(0, options);
    CHECK(r.clip == pun::engine::no_clip);
    CHECK(r.added == 0);
    CHECK(engine.clip_store().get(id)->version() == 1); // no new version

    // Notes on another track, or before the window, don't count either.
    Script script;
    script.push_back({frame(9.5), Command::make_note_on(60, 1.0f, 0, 2)});
    script.push_back({frame(9.6), Command::make_note_off(60, 0, 2)});
    render(engine, frame(14.0) - frame(9.0), BlockSizes::fixed(256), script); // to beat 14: window [8, 12)
    CHECK(engine.add_last(0, options).clip == pun::engine::no_clip);
    CHECK(engine.add_last(1).clip == pun::engine::no_clip);
    CHECK(engine.add_last(2, options).added == 1); // where it was played
}

TEST_CASE("add last: while the clip plays, a phrase crossing the loop seam wraps into it; one press, one version",
          "[add-last][engine]")
{
    for (const std::uint32_t seed : {1u, 2u}) {
        Engine engine(manual_config());
        engine.prepare(rate, 512);
        ClipContents c;
        c.beats = 8;
        c.notes.push_back(ClipNote{48, 0, 240, 100, false}); // already in it: kept (overdub)
        const ClipId id = engine.clip_store().create(c);

        // PLAY at once (frame 0 is a bar line); the clip launches on the next
        // bar line: beat 4. It loops every 8 beats: its tick 0 at 4, 12, 20...
        Script script = {{0, Command::make_transport(TransportAction::start)}};
        render(engine, 1000, BlockSizes::fixed(100), script);
        REQUIRE(engine.launch_clip(0, id));
        // A phrase from beat 9 to beat 15, across the seam at 12.
        script.clear();
        play(script, 60, 9.0, 9.5, 0.5f);    // clip beat 5
        play(script, 62, 11.52, 12.4, 1.0f); // clip beat 7.5, cut at the clip's end
        play(script, 64, 12.0, 12.25, 0.8f); // clip beat 0: wraps
        play(script, 65, 14.74, 15.0, 0.6f); // clip beat 2.75
        play(script, 66, 16.5, 16.75, 0.6f); // after the bar line just passed (16): not in it
        render(engine, frame(17.1) - 1000, BlockSizes::random(1, 512, seed), script);

        const pun::engine::TrackClip tc = engine.track_clip(0);
        CHECK(tc.playing == id);
        CHECK(tc.current() == id);
        CHECK(tc.origin_beat == Catch::Approx(4.0).margin(1e-6));

        const AddLastResult r = engine.add_last(0);
        REQUIRE(r.clip == id);
        CHECK_FALSE(r.created);
        CHECK(r.previous_version == 1);
        CHECK(r.version == 2);
        REQUIRE(r.previous != nullptr);
        CHECK(r.previous->notes().size() == 1);
        CHECK(r.from_beat == Catch::Approx(8.0));
        CHECK(r.to_beat == Catch::Approx(16.0));
        CHECK(r.added == 4);

        const auto clip = engine.clip_store().get(id);
        REQUIRE(clip->version() == 2);
        const std::vector<ClipNote> notes(clip->notes().begin(), clip->notes().end());
        REQUIRE(notes.size() == 5);
        CHECK(find(notes, 48, 0) != nullptr);
        CHECK(find(notes, 64, 0)->velocity == 102); // 0.8 * 127 = 101.6
        CHECK(find(notes, 65, 2 * 960 + 720)->velocity == 76);
        CHECK(find(notes, 60, 5 * 960)->velocity == 64);
        const ClipNote* seam = find(notes, 62, 7 * 960 + 480);
        REQUIRE(seam != nullptr);
        CHECK(seam->length == 480); // played to 12.4 (12.5 rounded): cut at the clip's end
        CHECK(seam->velocity == 127);

        // The same press again adds the same notes on top: a new version, same notes.
        const AddLastResult again = engine.add_last(0);
        CHECK(again.version == 3);
        CHECK(engine.clip_store().get(id)->notes().size() == 5);
    }
}

TEST_CASE("add last: with the transport stopped the clip waiting on the track takes the grid's bars",
          "[add-last][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    const ClipId id = engine.clip_store().create(ClipContents{}); // 1 bar
    render(engine, 1000, BlockSizes::fixed(100));
    REQUIRE(engine.launch_clip(0, id)); // waits for the transport
    Script script;
    play(script, 60, 5.0, 5.25, 1.0f); // grid bar 2: clip beat 1
    render(engine, frame(8.05) - 1000, BlockSizes::fixed(64), script);
    const pun::engine::TrackClip tc = engine.track_clip(0);
    CHECK(tc.playing == pun::engine::no_clip);
    CHECK(tc.pending == id);
    const AddLastResult r = engine.add_last(0);
    REQUIRE(r.clip == id);
    CHECK(r.from_beat == 4.0);
    CHECK(r.to_beat == 8.0);
    const auto clip = engine.clip_store().get(id);
    REQUIRE(clip->notes().size() == 1);
    CHECK(clip->notes()[0].start == 960);
}

TEST_CASE("add last: stopped, a 2-bar phrase pressed on beat 4.3 of its second bar lands whole",
          "[add-last][engine]")
{
    // Grid beat 7.5 is beat 4.3 of grid bar 2: the window is [0, 8), not [-4, 4).
    for (const bool waiting : {false, true}) {
        Engine engine(manual_config());
        engine.prepare(rate, 256);
        ClipId id = pun::engine::no_clip;
        render(engine, 1000, BlockSizes::fixed(100));
        if (waiting) {
            ClipContents c;
            c.beats = 8;
            id = engine.clip_store().create(c);
            REQUIRE(engine.launch_clip(0, id)); // waits for the transport
        }
        Script script;
        play(script, 60, 0.1, 0.5, 1.0f);  // beat 0
        play(script, 63, 2.0, 2.5, 1.0f);  // beat 2
        play(script, 67, 4.26, 4.5, 1.0f); // bar 2: beat 4.25
        play(script, 70, 7.0, 7.2, 1.0f);  // bar 2's last beat: beat 7
        script.push_back({frame(7.25), Command::make_note_on(72, 1.0f)}); // held at the press
        render(engine, frame(7.5) - 1000, BlockSizes::fixed(64), script);
        const pun::engine::TrackClip tc = engine.track_clip(0);
        CHECK(tc.playing == pun::engine::no_clip);
        CHECK(tc.current() == id);

        AddLastOptions options;
        options.new_bars = 2;
        const AddLastResult r = engine.add_last(0, options);
        REQUIRE(r.clip != pun::engine::no_clip);
        CHECK(r.created == !waiting);
        CHECK(r.from_beat == 0.0);
        CHECK(r.to_beat == 8.0);
        CHECK(r.added == 5);
        const auto clip = engine.clip_store().get(r.clip);
        REQUIRE(clip != nullptr);
        CHECK(clip->beats() == 8);
        const std::vector<ClipNote> notes(clip->notes().begin(), clip->notes().end());
        REQUIRE(notes.size() == 5);
        CHECK(find(notes, 60, 0) != nullptr);
        CHECK(find(notes, 63, 2 * 960) != nullptr);
        CHECK(find(notes, 67, 4 * 960 + 240) != nullptr);
        CHECK(find(notes, 70, 7 * 960) != nullptr);
        const ClipNote* held = find(notes, 72, 7 * 960 + 240);
        REQUIRE(held != nullptr);
        CHECK(held->length == 240); // ends at the press
    }
}

TEST_CASE("add last: while the clip plays, a press on beat 4.3 of a phrase's second bar takes that bar, "
          "wrapping at the seam",
          "[add-last][engine]")
{
    for (const std::uint32_t seed : {1u, 2u}) {
        Engine engine(manual_config());
        engine.prepare(rate, 512);
        ClipContents c;
        c.beats = 8;
        const ClipId id = engine.clip_store().create(c);

        // The clip launches on beat 4 and loops every 8 beats: tick 0 at 4, 12, 20...
        Script script = {{0, Command::make_transport(TransportAction::start)}};
        render(engine, 1000, BlockSizes::fixed(100), script);
        REQUIRE(engine.launch_clip(0, id));
        // A 2-bar phrase over [8, 16), across the seam at 12, pressed at 15.5:
        // beat 4.3 of its second bar.
        script.clear();
        play(script, 60, 9.0, 9.5, 1.0f);   // clip beat 5
        play(script, 62, 11.5, 11.75, 1.0f); // clip beat 7.5
        play(script, 64, 12.0, 12.25, 1.0f); // clip beat 0: wraps
        play(script, 65, 14.74, 15.0, 1.0f); // clip beat 2.75
        play(script, 67, 15.25, 15.4, 1.0f); // the last beat: clip beat 3.25
        render(engine, frame(15.5) - 1000, BlockSizes::random(1, 512, seed), script);
        REQUIRE(engine.track_clip(0).playing == id);

        const AddLastResult r = engine.add_last(0);
        REQUIRE(r.clip == id);
        CHECK(r.from_beat == Catch::Approx(8.0));
        CHECK(r.to_beat == Catch::Approx(16.0));
        CHECK(r.added == 5);
        const auto clip = engine.clip_store().get(id);
        const std::vector<ClipNote> notes(clip->notes().begin(), clip->notes().end());
        REQUIRE(notes.size() == 5);
        CHECK(find(notes, 60, 5 * 960) != nullptr);
        CHECK(find(notes, 62, 7 * 960 + 480) != nullptr);
        CHECK(find(notes, 64, 0) != nullptr);
        CHECK(find(notes, 65, 2 * 960 + 720) != nullptr);
        CHECK(find(notes, 67, 3 * 960 + 240) != nullptr);

        // A press earlier in the bar (beat 2.2 of the next one) ends at the bar line passed: [8, 16) again.
        script.clear();
        play(script, 69, 16.5, 16.75, 1.0f); // clip beat 4.5
        render(engine, frame(17.2) - frame(15.5), BlockSizes::random(1, 512, seed), script);
        const AddLastResult later = engine.add_last(0);
        CHECK(later.to_beat == Catch::Approx(16.0));
        CHECK(later.from_beat == Catch::Approx(8.0));
        const auto after = engine.clip_store().get(id);
        const std::vector<ClipNote> again(after->notes().begin(), after->notes().end());
        CHECK(find(again, 69, 4 * 960 + 480) == nullptr); // after the bar line passed: not in it
    }
}
