// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Set-wide UNDO: the CLIP BAR (issue #459, ADR 0477): the clips scope
// (Engine::capture_clips / restore_clips / let_go_clip) through the view
// model. Edits, a drag (one step), SHARE, NEW, a RECENT load, + ADD LAST are
// steps, undone and redone; copy-on-edit undone points the track back to
// the shared clip and the copy goes, redone it comes back under its id; a
// creation undone: a launch still waiting is cancelled and the clip goes, a
// clip that plays plays on and goes when the track lets go of it, a redo
// brings it back under its id (never relaunched); ids are never reused;
// nothing playing stops; no change outside a step; keep_changes and
// fold_changes; the restore under the audio-thread guard.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/clips_part.hpp>
#include <pun/engine/engine.hpp>
#include <pun/ui/set_history.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace e = pun::engine;
namespace u = pun::ui;
using u::SetHistory;
using u::UndoScope;

namespace {

e::EngineConfig config()
{
    e::EngineConfig c = pun::test::manual_pitch_cache({}, 0);
    c.sound_shaper.background = false;
    c.key_analyzer.background = false;
    c.take_copier_background = false;
    return c;
}

struct Rig {
    e::Engine engine;
    u::ViewModel model;
    double clock = 1000.0;
    bool pointer = false;
    std::vector<SetHistory::Violation> violations;

    explicit Rig(const e::EngineConfig& c = config())
        : engine(c),
          model(engine, [this](const e::Command& cmd) { return engine.push_command(cmd); })
    {
        engine.prepare(48000.0, 512);
        engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.3f, 480000), 60,
                                                      pun::test::instant_envelope()));
        auto& h = history();
        h.set_clock([this] { return clock; });
        h.set_pointer_probe([this] { return pointer; });
        h.set_violation_handler([this](const SetHistory::Violation& v) { violations.push_back(v); });
        h.opened();
        frame();
    }
    SetHistory& history() { return model.history(); }
    void frame(double ms = 20.0)
    {
        clock += ms;
        (void)model.update(clock);
    }
    // Renders a block (the audio thread takes the commands), then a frame.
    float block()
    {
        std::vector<float> left(512), right(512);
        float* outputs[] = {left.data(), right.data()};
        engine.render(outputs, 2, 512);
        frame();
        float peak = 0.0f;
        for (const float v : left) {
            peak = std::max(peak, std::abs(v));
        }
        return peak;
    }
    void blocks(int n)
    {
        for (int i = 0; i < n; ++i) {
            (void)block();
        }
    }
    [[nodiscard]] std::string label() { return std::string(history().undo_label()); }
    [[nodiscard]] std::shared_ptr<const e::Clip> clip(e::ClipId id) const { return engine.clip_store().get(id); }
};

e::ClipContents held_note(std::uint32_t beats = 4)
{
    e::ClipContents c;
    c.beats = beats;
    e::ClipNote n;
    n.pitch = 60;
    n.length = c.length_ticks();
    n.velocity = 127;
    c.notes = {n};
    return c;
}

} // namespace

TEST_CASE("clip undo: edits, a drag, SHARE and NEW are steps, undone and redone (issue 459)", "[ui][undo][clip]")
{
    Rig r;
    auto& h = r.history();
    const e::ClipId id = r.model.new_clip();
    REQUIRE(id != e::no_clip);
    CHECK(h.size() == 1);
    CHECK(r.label() == "NEW CLIP");
    r.blocks(3);
    const auto made = r.clip(id);

    // A tap: one step, named with the clip.
    REQUIRE(r.model.edit_clip(e::ClipEdit::toggle(64, 2), false, "TAP E3 1.3"));
    CHECK(h.size() == 2);
    CHECK(r.label() == "TAP E3 1.3 " + made->name());
    const auto tapped = r.clip(id);
    // A drag held by the pointer, slow: one step.
    r.pointer = true;
    REQUIRE(r.model.edit_clip(e::ClipEdit::length(64, 2, 2), false, "LENGTH E3"));
    r.clock += 2000.0;
    r.frame();
    REQUIRE(r.model.edit_clip(e::ClipEdit::length(64, 2, 4), true, "LENGTH E3"));
    r.pointer = false;
    h.pointer_released();
    CHECK(h.size() == 3);
    // Two taps: two steps (each its own gesture).
    REQUIRE(r.model.edit_clip(e::ClipEdit::toggle(67, 0), false, "TAP G3 1.1"));
    REQUIRE(r.model.edit_clip(e::ClipEdit::toggle(67, 1), false, "TAP G3 1.2"));
    CHECK(h.size() == 5);
    // SHARE.
    REQUIRE(r.model.set_clip_linked(true));
    CHECK(r.label() == "SHARE LINKED " + made->name());
    CHECK(h.size() == 6);

    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK_FALSE(r.engine.clip_store().linked(id));
    CHECK(r.model.clip_bar().clip == id);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    REQUIRE(h.undo() == SetHistory::Outcome::done); // the drag
    CHECK(r.clip(id)->contents() == tapped->contents());
    CHECK(r.model.clip_bar().shown->contents() == tapped->contents());
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.clip(id)->contents() == made->contents());
    while (h.redo() == SetHistory::Outcome::done) {
    }
    CHECK(r.engine.clip_store().linked(id));
    CHECK(r.clip(id)->notes().size() == 3);
    CHECK(r.violations.empty());
}

TEST_CASE("clip undo: copy-on-edit undone points the track back and the copy goes; redone it comes back under its id",
          "[ui][undo][clip]")
{
    Rig r;
    auto& h = r.history();
    REQUIRE(r.model.play());
    const e::ClipId shared = r.model.add_clip(held_note());
    REQUIRE(shared != e::no_clip);
    CHECK(r.label().starts_with("RECENT "));
    REQUIRE(r.model.launch_clip_on(1, shared));
    r.blocks(200); // past the bar line: both play it
    REQUIRE(r.engine.track_clip(0).playing == shared);
    REQUIRE(r.engine.track_clip(1).playing == shared);
    const auto original = r.clip(shared);

    REQUIRE(r.model.select_track(1));
    r.frame();
    const auto res = r.model.edit_clip(e::ClipEdit::toggle(67, 0), false, "TAP G3 1.1");
    REQUIRE(res);
    REQUIRE(res.copied);
    const e::ClipId copy = res.clip;
    r.blocks(3);
    REQUIRE(r.engine.track_clip(1).playing == copy);
    const auto copied = r.clip(copy);

    // Undo: track 1 back on the shared clip (no stop), the copy goes.
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.model.clip_bar().clip == shared);
    for (int i = 0; i < 6; ++i) {
        CHECK(r.block() > 0.01f); // plays on
    }
    CHECK(r.engine.track_clip(1).playing == shared);
    CHECK(r.engine.track_clip(0).playing == shared);
    CHECK(r.clip(copy) == nullptr);
    CHECK(h.letting_go() == 0);
    CHECK(r.clip(shared) == original); // untouched

    // Redo: the copy back under its id, track 1 on it.
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    REQUIRE(r.clip(copy) != nullptr);
    CHECK(r.clip(copy)->contents() == copied->contents());
    CHECK(r.engine.clip_store().meta(copy).origin == shared);
    r.blocks(3);
    CHECK(r.engine.track_clip(1).playing == copy);
    CHECK(r.engine.track_clip(0).playing == shared);
    CHECK(r.model.clip_bar().clip == copy);
    CHECK(r.violations.empty());
}

TEST_CASE("clip undo: a creation undone cancels a launch still waiting and the clip goes; redo brings it back, not "
          "launched; ids are never reused",
          "[ui][undo][clip]")
{
    Rig r;
    auto& h = r.history();
    REQUIRE(r.model.play());
    r.blocks(4); // past the bar line: the next launch waits a bar
    const e::ClipId id = r.model.new_clip();
    REQUIRE(id != e::no_clip);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(h.letting_go() == 1);
    r.blocks(6);
    CHECK(r.clip(id) == nullptr);
    CHECK(h.letting_go() == 0);
    CHECK(r.engine.current_track_clip(0).current() == e::no_clip);
    r.blocks(200); // past the bar line: nothing launched
    CHECK(r.engine.track_clip(0).playing == e::no_clip);

    REQUIRE(h.redo() == SetHistory::Outcome::done);
    REQUIRE(r.clip(id) != nullptr); // under its id
    r.blocks(200);
    CHECK(r.engine.track_clip(0).playing == e::no_clip); // not relaunched
    CHECK(r.engine.current_track_clip(0).current() == e::no_clip);

    REQUIRE(h.undo() == SetHistory::Outcome::done);
    r.blocks(3);
    CHECK(r.clip(id) == nullptr);
    CHECK(r.violations.empty());
    const e::ClipId next = r.model.new_clip();
    CHECK(next > id);
}

TEST_CASE("clip undo: a creation undone while it plays plays on, and goes when the track lets go of it (issue 459)",
          "[ui][undo][clip]")
{
    Rig r;
    auto& h = r.history();
    REQUIRE(r.model.play());
    const e::ClipId id = r.model.add_clip(held_note());
    REQUIRE(id != e::no_clip);
    r.blocks(4);
    REQUIRE(r.engine.track_clip(0).playing == id);

    REQUIRE(h.undo() == SetHistory::Outcome::done);
    float peak = 0.0f;
    for (int i = 0; i < 40; ++i) {
        peak = std::max(peak, r.block());
        REQUIRE(r.engine.track_clip(0).playing == id); // nothing stops
    }
    CHECK(peak > 0.01f);
    CHECK(r.clip(id) != nullptr);
    CHECK(h.letting_go() == 1);
    CHECK(h.can_redo());

    // The track lets go (STOP at its bar line): then it goes.
    REQUIRE(r.model.stop_clip());
    r.blocks(400);
    CHECK(r.engine.track_clip(0).playing == e::no_clip);
    CHECK(r.clip(id) == nullptr);
    CHECK(h.letting_go() == 0);
    // Redo: back under its id, not launched.
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(r.clip(id) != nullptr);
    r.blocks(200);
    CHECK(r.engine.track_clip(0).playing == e::no_clip);

    // A redo before it went keeps it.
    REQUIRE(r.model.launch_clip_on(0, id));
    r.blocks(200);
    REQUIRE(r.engine.track_clip(0).playing == id);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    r.blocks(3);
    REQUIRE(h.letting_go() == 1);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(h.letting_go() == 0);
    REQUIRE(r.model.stop_clip());
    r.blocks(400);
    CHECK(r.clip(id) != nullptr);
    CHECK(r.violations.empty());
}

TEST_CASE("clip undo: + ADD LAST and the clip text are steps; a change outside a step is caught (issue 459)",
          "[ui][undo][clip]")
{
    Rig r;
    auto& h = r.history();
    const e::ClipId id = r.model.add_clip(held_note());
    REQUIRE(id != e::no_clip);
    r.blocks(2);
    const auto steps = h.size();
    // TEXT: a visit's typing is one step, however long its pauses.
    REQUIRE(r.model.set_clip_text(0, id, "la"));
    r.clock += 5000.0;
    r.frame();
    REQUIRE(r.model.set_clip_text(0, id, "la la", true));
    CHECK(h.size() == steps + 1);
    CHECK(r.label() == "TEXT " + r.clip(id)->name());
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.clip(id)->contents().text.empty());
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(r.clip(id)->contents().text == "la la");
    CHECK(r.violations.empty());

    // A clip edited behind the history's back: caught.
    REQUIRE(r.engine.clip_store().update(id, held_note(8)));
    r.frame();
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].changes == e::set_change_clips);
}

TEST_CASE("clip undo: keep_changes keeps what a step changed, fold_changes folds a later step in (issue 459)",
          "[undo][clip]")
{
    e::ClipStore store;
    const e::ClipId a = store.create();
    const e::ClipId b = store.create();
    const auto a1 = store.get(a);
    const auto b1 = store.get(b);
    REQUIRE(store.update(a, held_note()));
    const auto a2 = store.get(a);

    e::ClipsPart before;
    before.clips = {{a, a1, {}}, {b, b1, {}}};
    before.slots = {{1, 0, a}, {1, 1, b}};
    e::ClipsPart after;
    after.clips = {{b, b1, {}}, {a, a2, {}}, {7, store.get(b), {}}}; // 7: new
    after.slots = {{1, 1, b}, {1, 0, 7}};
    e::keep_changes(before, after);
    REQUIRE(before.clips.size() == 2);
    REQUIRE(after.clips.size() == 2);
    CHECK(before.clips[0].id == a);
    CHECK(before.clips[0].clip == a1);
    CHECK(after.clips[0].clip == a2);
    CHECK(before.clips[1].id == 7);
    CHECK(before.clips[1].clip == nullptr); // it didn't exist
    REQUIRE(before.slots.size() == 1);
    CHECK(before.slots[0].clip == a);
    CHECK(after.slots[0].clip == 7);

    // A later step: a back to a1 (with the earlier: nothing), b changed.
    e::ClipsPart later_before;
    later_before.clips = {{a, a2, {}}, {b, b1, {}}};
    e::ClipsPart later_after;
    later_after.clips = {{a, a1, {}}, {b, a2, {}}};
    e::keep_changes(later_before, later_after);
    e::fold_changes(before, after, later_before, later_after);
    REQUIRE(before.clips.size() == 2);
    CHECK(before.clips[0].id == b);
    CHECK(before.clips[0].clip == b1);
    CHECK(after.clips[0].clip == a2);
    CHECK(before.clips[1].id == 7);
    CHECK(before.slots.size() == 1);
}

TEST_CASE("clip undo: clips restored while the audio thread renders, under the guard (issue 459)",
          "[ui][undo][clip][realtime][rt-guard]")
{
    if constexpr (e::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        e::EngineConfig c = config();
        c.violation_handler = &pun::test::ViolationLog::record;
        c.violation_context = &log;
        Rig r(c);
        auto& h = r.history();
        REQUIRE(r.model.play());
        const e::ClipId shared = r.model.add_clip(held_note());
        REQUIRE(r.model.launch_clip_on(1, shared));
        r.blocks(200);
        REQUIRE(r.model.select_track(1));
        r.frame();
        REQUIRE(r.model.edit_clip(e::ClipEdit::toggle(67, 0), false, "TAP G3 1.1").copied);
        REQUIRE(r.model.edit_clip(e::ClipEdit::toggle(69, 1), false, "TAP A3 1.2"));
        r.blocks(3);
        for (int round = 0; round < 24; ++round) {
            const bool undo = round % 6 < 3;
            CHECK((undo ? h.undo() : h.redo()) == SetHistory::Outcome::done);
            for (int k = 0; k < 4; ++k) {
                (void)r.block();
            }
        }
        CHECK(log.total() == 0);
        CHECK(r.violations.empty());
    } else {
        SUCCEED("the guard is compiled out of release builds");
    }
}
