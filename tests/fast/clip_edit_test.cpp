// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Clip editing with undo / redo (issue #37, ADR 0056, 0072): the edit
// gestures (toggle, length, velocity, accent, + ROW, clear row, ×2, SHIFT,
// TRANS, CLEAR ALL) as pure functions and as Engine::edit_clip; undo / redo
// per clip, the last 50 gestures, restoring exact contents; + ADD LAST and a
// REC pass are one step each; edits while the clip plays take effect at once.

#include "support/offline_render.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/clip_edit.hpp>
#include <pun/engine/clip_history.hpp>
#include <pun/engine/engine.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <vector>

using pun::engine::ClipContents;
using pun::engine::ClipEdit;
using pun::engine::ClipEditStatus;
using pun::engine::ClipHistory;
using pun::engine::ClipId;
using pun::engine::ClipNote;
using pun::engine::ClipTick;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::StepLength;
using pun::engine::TransportAction;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;

namespace {

constexpr double rate = 48000.0;
constexpr std::int64_t frames_per_beat = 24000; // 120 BPM at 48 kHz
constexpr ClipTick step = 240;                  // 1/16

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

ClipNote note(std::uint8_t pitch, ClipTick start, ClipTick length, std::uint8_t velocity = 100, bool accent = false)
{
    return ClipNote{pitch, start, length, velocity, accent};
}

ClipContents one_bar(std::vector<ClipNote> notes)
{
    ClipContents c;
    c.beats = 4;
    c.notes = std::move(notes);
    return pun::engine::normalize(std::move(c));
}

std::vector<ClipNote> notes_of(const ClipContents& c)
{
    return c.notes;
}

// Renders on to grid beat `to` (the transport started at frame 0).
void render_to(Engine& engine, double to, Script script = {}, std::vector<Event>* events = nullptr)
{
    OfflineRenderOptions options;
    options.channels = 1;
    options.blocks = BlockSizes::fixed(128);
    options.script = std::move(script);
    options.events = events;
    (void)pun::test::render_offline(engine, frame(to) - engine.sample_time(), options);
}

} // namespace

TEST_CASE("clip edit: step gestures toggle, set length, velocity and accent", "[clip-edit]")
{
    ClipContents c = one_bar({note(60, 0, step)});
    c = apply_edit(c, ClipEdit::toggle(64, 4, 90, true));
    CHECK(notes_of(c) == std::vector<ClipNote>{note(60, 0, step), note(64, 4 * step, step, 90, true)});
    c = apply_edit(c, ClipEdit::length(64, 4, 3));
    CHECK(c.notes[1].length == 3 * step);
    c = apply_edit(c, ClipEdit::velocity_of(64, 4, 40));
    CHECK(c.notes[1].velocity == 40);
    c = apply_edit(c, ClipEdit::accent_of(64, 4, false));
    CHECK_FALSE(c.notes[1].accent);
    c = apply_edit(c, ClipEdit::toggle(60, 0));
    CHECK(notes_of(c) == std::vector<ClipNote>{note(64, 4 * step, 3 * step, 40)});
}

TEST_CASE("clip edit: + ROW adds an empty row; clearing a row removes its notes and the row", "[clip-edit]")
{
    ClipContents c = one_bar({note(60, 0, step), note(60, 8 * step, step), note(67, 2 * step, step)});
    CHECK(pun::engine::row_pitches(c) == std::vector<std::uint8_t>{67, 60});
    c = pun::engine::add_row(c, 72);
    c = pun::engine::add_row(c, 72); // once
    c = pun::engine::add_row(c, 200); // not a pitch
    CHECK(c.rows == std::vector<std::uint8_t>{72});
    CHECK(pun::engine::row_pitches(c) == std::vector<std::uint8_t>{72, 67, 60});
    CHECK(c.notes.size() == 3);

    c = pun::engine::clear_row(c, 60);
    CHECK(notes_of(c) == std::vector<ClipNote>{note(67, 2 * step, step)});
    CHECK(pun::engine::row_pitches(c) == std::vector<std::uint8_t>{72, 67});
    c = pun::engine::clear_row(c, 72);
    CHECK(c.rows.empty());
    CHECK(pun::engine::row_pitches(c) == std::vector<std::uint8_t>{67});
}

TEST_CASE("clip edit: x2 doubles the length and copies the notes into the new half", "[clip-edit]")
{
    ClipContents c = one_bar({note(60, 0, step), note(62, 14 * step, 2 * step), note(64, 5, 7)});
    c.rows = {72};
    const ClipContents d = pun::engine::double_length(c);
    CHECK(d.beats == 8);
    const ClipTick bar = pun::engine::ticks_per_bar;
    CHECK(notes_of(d) == std::vector<ClipNote>{note(60, 0, step), note(64, 5, 7), note(62, 14 * step, 2 * step),
                                               note(60, bar, step), note(64, bar + 5, 7),
                                               note(62, bar + 14 * step, 2 * step)});
    CHECK(d.rows == c.rows);

    // At the longest a clip can be doubled: 32 -> 64 bars; 64 stays 64.
    c.beats = 128;
    CHECK(pun::engine::double_length(c).beats == 256);
    c.beats = 256;
    const ClipContents same = pun::engine::double_length(c);
    CHECK(same == pun::engine::normalize(c));
    c.beats = 132;
    CHECK(pun::engine::double_length(c).beats == 132);
}

TEST_CASE("clip edit: SHIFT moves by whole steps and wraps across the end", "[clip-edit]")
{
    const ClipTick end = pun::engine::ticks_per_bar; // 16 steps
    const ClipContents c =
        one_bar({note(60, 0, step), note(62, 15 * step, step, 90, true), note(64, 3 * step + 7, 30)});

    SECTION("right: the last step wraps to the first")
    {
        const ClipContents r = pun::engine::shift_steps(c, 1);
        CHECK(notes_of(r) == std::vector<ClipNote>{note(62, 0, step, 90, true), note(60, step, step),
                                                   note(64, 4 * step + 7, 30)});
    }
    SECTION("left: the first step wraps to the last")
    {
        const ClipContents l = pun::engine::shift_steps(c, -1);
        CHECK(notes_of(l) == std::vector<ClipNote>{note(64, 2 * step + 7, 30), note(62, 14 * step, step, 90, true),
                                                   note(60, 15 * step, step)});
    }
    SECTION("a whole clip length round, or right then left, is where it started")
    {
        CHECK(pun::engine::shift_steps(c, 16) == c);
        CHECK(pun::engine::shift_steps(c, -32) == c);
        CHECK(pun::engine::shift_steps(pun::engine::shift_steps(c, 5), -5) == c);
        CHECK(pun::engine::shift_steps(c, 17) == pun::engine::shift_steps(c, 1));
    }
    SECTION("a note now running past the end is split: the rest sounds from the start")
    {
        const ClipContents held = one_bar({note(60, 12 * step, 4 * step, 80, true)}); // to the end
        const ClipContents r = pun::engine::shift_steps(held, 2);
        CHECK(notes_of(r) ==
              std::vector<ClipNote>{note(60, 0, 2 * step, 80, true), note(60, 14 * step, 2 * step, 80, true)});
        CHECK(r.notes[1].end() == end);
    }
    SECTION("step length is the clip's: 1/8 moves by 480 ticks")
    {
        ClipContents e = c;
        e.step = StepLength::eighth;
        const ClipContents r = pun::engine::shift_steps(e, 1);
        CHECK(notes_of(r) == std::vector<ClipNote>{note(62, 240, step, 90, true), note(60, 480, step),
                                                   note(64, 3 * step + 7 + 480, 30)});
    }
}

TEST_CASE("clip edit: TRANS moves every note and row, clamped to 0..127", "[clip-edit]")
{
    ClipContents c = one_bar({note(60, 0, step), note(120, step, step), note(125, 2 * step, step)});
    c.rows = {72};
    const ClipContents up = pun::engine::transposed(c, 5);
    CHECK(notes_of(up) == std::vector<ClipNote>{note(65, 0, step), note(125, step, step), note(127, 2 * step, step)});
    CHECK(up.rows == std::vector<std::uint8_t>{77});
    CHECK(pun::engine::transposed(up, -5).notes == std::vector<ClipNote>{note(60, 0, step), note(120, step, step),
                                                                        note(122, 2 * step, step)});

    // Clamped onto one pitch on one tick: the one nearest the edge wins.
    const ClipContents same_tick = one_bar({note(126, 0, step, 10), note(120, 0, step, 20), note(127, 0, step, 30)});
    const ClipContents top = pun::engine::transposed(same_tick, 12);
    REQUIRE(top.notes.size() == 1);
    CHECK(top.notes[0] == note(127, 0, step, 30));
    const ClipContents low = pun::engine::transposed(one_bar({note(3, 0, step, 10), note(5, 0, step, 20)}), -10);
    REQUIRE(low.notes.size() == 1);
    CHECK(low.notes[0] == note(0, 0, step, 10));
}

TEST_CASE("clip edit: CLEAR ALL removes every note and row and keeps the rest", "[clip-edit]")
{
    ClipContents c = one_bar({note(60, 0, step), note(67, 2 * step, step)});
    c.beats = 8;
    c.step = StepLength::eighth;
    c.name = "CLIP_009";
    c.rows = {72};
    const ClipContents cleared = pun::engine::clear_all(c);
    CHECK(cleared.notes.empty());
    CHECK(cleared.rows.empty());
    CHECK(cleared.beats == 8);
    CHECK(cleared.step == StepLength::eighth);
    CHECK(cleared.name == "CLIP_009");
}

TEST_CASE("clip edit: every edit is a new version; undo and redo restore exact contents", "[clip-edit][engine]")
{
    Engine engine(manual_config());
    const ClipId id = engine.clip_store().create(one_bar({note(60, 0, step)}));
    const ClipId other = engine.clip_store().create(one_bar({note(48, 0, step)}));
    std::vector<ClipContents> seen{engine.clip_store().get(id)->contents()};
    const std::vector<ClipEdit> edits = {ClipEdit::toggle(64, 4),   ClipEdit::length(64, 4, 2),
                                         ClipEdit::velocity_of(60, 0, 30), ClipEdit::accent_of(60, 0, true),
                                         ClipEdit::row_add(72),     ClipEdit::times_two(),
                                         ClipEdit::shift_by(-1),    ClipEdit::transpose_by(3),
                                         ClipEdit::row_clear(63),   ClipEdit::clear()};
    std::uint64_t version = 1;
    for (const ClipEdit& e : edits) {
        const auto r = engine.edit_clip(id, e);
        REQUIRE(r.status == ClipEditStatus::done);
        CHECK(r.version == ++version);
        CHECK(engine.clip_store().get(id)->version() == version);
        seen.push_back(engine.clip_store().get(id)->contents());
    }
    CHECK(seen.back().notes.empty());
    CHECK(engine.clip_history().undo_count(id) == edits.size());
    CHECK(engine.clip_history().undo_count(other) == 0);

    // An edit that changes nothing: no version, no step.
    CHECK(engine.edit_clip(id, ClipEdit::clear()).status == ClipEditStatus::unchanged);
    CHECK(engine.clip_store().get(id)->version() == version);

    // Undo all the way back, each step exact; then redo all the way.
    for (std::size_t i = edits.size(); i-- > 0;) {
        const auto r = engine.undo_clip(id);
        REQUIRE(r.status == ClipEditStatus::done);
        CHECK(r.version == ++version); // republished as a new version
        CHECK(engine.clip_store().get(id)->contents() == seen[i]);
    }
    CHECK(engine.undo_clip(id).status == ClipEditStatus::nothing);
    CHECK(engine.clip_history().redo_count(id) == edits.size());
    for (std::size_t i = 1; i <= edits.size(); ++i) {
        REQUIRE(engine.redo_clip(id).status == ClipEditStatus::done);
        CHECK(engine.clip_store().get(id)->contents() == seen[i]);
    }
    CHECK(engine.redo_clip(id).status == ClipEditStatus::nothing);

    // A new edit after an undo clears redo.
    REQUIRE(engine.undo_clip(id));
    REQUIRE(engine.undo_clip(id));
    CHECK(engine.clip_history().redo_count(id) == 2);
    REQUIRE(engine.edit_clip(id, ClipEdit::toggle(50, 1)));
    CHECK(engine.clip_history().redo_count(id) == 0);
    CHECK(engine.redo_clip(id).status == ClipEditStatus::nothing);

    // The other clip is untouched; a missing clip is refused.
    CHECK(engine.clip_store().get(other)->version() == 1);
    CHECK(engine.edit_clip(999, ClipEdit::clear()).status == ClipEditStatus::no_such_clip);
    CHECK(engine.undo_clip(999).status == ClipEditStatus::no_such_clip);
}

TEST_CASE("clip edit: undo keeps the last 50 gestures, dropping the oldest", "[clip-edit][engine]")
{
    Engine engine(manual_config());
    const ClipId id = engine.clip_store().create(one_bar({}));
    std::vector<ClipContents> seen{engine.clip_store().get(id)->contents()};
    for (std::uint32_t i = 0; i < 60; ++i) {
        REQUIRE(engine.edit_clip(id, ClipEdit::toggle(static_cast<std::uint8_t>(40 + i), i % 16)));
        seen.push_back(engine.clip_store().get(id)->contents());
    }
    CHECK(engine.clip_history().undo_count(id) == ClipHistory::default_depth);
    for (int i = 0; i < 50; ++i) {
        REQUIRE(engine.undo_clip(id));
    }
    CHECK(engine.undo_clip(id).status == ClipEditStatus::nothing);
    CHECK(engine.clip_store().get(id)->contents() == seen[10]); // the 10 oldest are gone
    CHECK(engine.clip_store().get(id)->notes().size() == 10);
}

TEST_CASE("clip edit: a drag is one gesture; the history shares versions, not copies", "[clip-edit][engine]")
{
    Engine engine(manual_config());
    const ClipId id = engine.clip_store().create(one_bar({note(60, 0, step)}));
    const auto v1 = engine.clip_store().get(id);
    REQUIRE(engine.edit_clip(id, ClipEdit::velocity_of(60, 0, 90)));
    for (std::uint8_t v = 80; v >= 40; v = static_cast<std::uint8_t>(v - 10)) {
        REQUIRE(engine.edit_clip(id, ClipEdit::velocity_of(60, 0, v), true));
    }
    CHECK(engine.clip_store().get(id)->version() == 7);
    CHECK(engine.clip_history().undo_count(id) == 1);
    const auto* step_back = engine.clip_history().next_undo(id);
    REQUIRE(step_back != nullptr);
    CHECK(step_back->before == v1); // the very version, shared
    CHECK(step_back->after == engine.clip_store().get(id));
    REQUIRE(engine.undo_clip(id));
    CHECK(engine.clip_store().get(id)->contents() == v1->contents());

    // After an undo a continued gesture starts a new step.
    REQUIRE(engine.edit_clip(id, ClipEdit::velocity_of(60, 0, 20), true));
    CHECK(engine.clip_history().undo_count(id) == 1);
    CHECK(engine.clip_history().redo_count(id) == 0);
}

TEST_CASE("clip edit: + ADD LAST is one undo step", "[clip-edit][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    const ClipId id = engine.clip_store().create(one_bar({note(48, 0, step)}));
    REQUIRE(engine.launch_clip(0, id)); // waits for the transport: the track's current clip
    Script script;
    script.push_back({frame(0.5), Command::make_note_on(60, 1.0f)});
    script.push_back({frame(0.75), Command::make_note_off(60)});
    script.push_back({frame(2.0), Command::make_note_on(62, 1.0f)});
    script.push_back({frame(2.25), Command::make_note_off(62)});
    render_to(engine, 4.2, script);
    REQUIRE(engine.track_clip(0).current() == id);
    const auto before = engine.clip_store().get(id);
    const auto r = engine.add_last(0);
    REQUIRE(r.clip == id);
    REQUIRE(r.added == 2);
    CHECK(engine.clip_history().undo_count(id) == 1);
    CHECK(engine.clip_history().next_undo(id)->before == r.previous);
    REQUIRE(engine.undo_clip(id));
    CHECK(engine.clip_store().get(id)->contents() == before->contents());
    REQUIRE(engine.redo_clip(id));
    CHECK(engine.clip_store().get(id)->notes().size() == 3);
}

TEST_CASE("clip edit: a REC pass is one undo step; edits are refused while it is armed or recording",
          "[clip-edit][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    const ClipId id = engine.clip_store().create(one_bar({note(48, 0, step)}));
    const auto before = engine.clip_store().get(id);
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    REQUIRE(engine.play_clip(0, id));
    render_to(engine, 2.0);
    (void)engine.update_recording();
    REQUIRE(engine.press_rec(0)); // starts at 4
    CHECK(engine.clip_recording(id));
    CHECK(engine.edit_clip(id, ClipEdit::toggle(70, 3)).status == ClipEditStatus::recording);

    Script script;
    script.push_back({frame(5.0), Command::make_note_on(60, 1.0f)});
    script.push_back({frame(5.25), Command::make_note_off(60)});
    script.push_back({frame(10.0), Command::make_note_on(62, 1.0f)});
    script.push_back({frame(10.25), Command::make_note_off(62)});
    std::vector<pun::engine::RecordResult> done;
    const auto run_to = [&](double beat) {
        while (engine.sample_time() < frame(beat)) {
            OfflineRenderOptions options;
            options.channels = 1;
            options.blocks = BlockSizes::fixed(128);
            const std::int64_t from = engine.sample_time();
            const std::int64_t n = std::min<std::int64_t>(frame(beat) - from, frame(0.1));
            for (const auto& c : script) {
                if (c.time >= from && c.time < from + n) {
                    options.script.push_back(c);
                }
            }
            (void)pun::test::render_offline(engine, n, options);
            for (auto& r : engine.update_recording()) {
                done.push_back(std::move(r));
            }
        }
    };
    run_to(6.0);
    CHECK(engine.clip_recording(id));
    CHECK(engine.edit_clip(id, ClipEdit::toggle(70, 3)).status == ClipEditStatus::recording);
    CHECK(engine.undo_clip(id).status == ClipEditStatus::recording);
    CHECK(engine.clip_store().get(id)->version() > 1); // the pass publishes as it goes
    run_to(11.0);
    REQUIRE(engine.press_rec(0)); // stops at 12
    run_to(12.5);
    REQUIRE(done.size() == 1);
    CHECK_FALSE(engine.clip_recording(id));
    CHECK(engine.clip_store().get(id)->notes().size() == 3);

    // The whole pass is one step.
    CHECK(engine.clip_history().undo_count(id) == 1);
    CHECK(engine.clip_history().next_undo(id)->before == done[0].previous);
    REQUIRE(engine.undo_clip(id));
    CHECK(engine.clip_store().get(id)->contents() == before->contents());
    REQUIRE(engine.redo_clip(id));
    CHECK(engine.clip_store().get(id)->notes().size() == 3);
    CHECK(engine.edit_clip(id, ClipEdit::toggle(70, 3)).status == ClipEditStatus::done);
}

TEST_CASE("clip edit: an edit while the clip plays takes effect at once, undo too", "[clip-edit][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 64);
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 480000), 60,
                                                  pun::test::instant_envelope()));
    const ClipId id = engine.clip_store().create(one_bar({note(60, 0, 2 * step)}));
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start))); // frame 0: at once
    REQUIRE(engine.play_clip(0, id));
    std::vector<Event> events;
    render_to(engine, 1.0, {}, &events);
    // On beat 1: a note a step ahead (beat 2, step 8) plays this loop.
    REQUIRE(engine.edit_clip(id, ClipEdit::toggle(64, 8)));
    render_to(engine, 3.0, {}, &events);
    REQUIRE(engine.undo_clip(id)); // 64 goes before the next loop
    render_to(engine, 4.0 + 2.5, {}, &events);
    std::vector<std::pair<std::int64_t, std::uint8_t>> ons;
    for (const Event& e : events) {
        if (e.type == EventType::clip_note && e.payload.clip_note.on) {
            ons.emplace_back(e.sample_time, e.payload.clip_note.pitch);
        }
    }
    const std::vector<std::pair<std::int64_t, std::uint8_t>> want = {
        {0, 60}, {frame(2.0), 64}, {frame(4.0), 60}};
    CHECK(ons == want);
}
