// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Set-wide UNDO / REDO: SCENES and the SONG CHAIN (issue #460, ADR 0477).
// The scenes and chain scopes (immutable scene versions, the chain's
// contents) undone and redone; + SCENE, CAPTURE, DUP (with the SCENE
// modulator values it copies), MOVE, delete (with its chain steps and SCENE
// values), every scene edit and every chain edit a step with its label; a
// new scene undone is taken out and redone comes back under its id; runs
// and drags one step; nothing that plays stops; the parts off the
// exemption list and off the old Ctrl+Z routes.

#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/scene_clip_list.hpp>
#include <pun/ui/scenes_view.hpp>
#include <pun/ui/set_history.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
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

e::ClipContents a_clip(const char* name)
{
    e::ClipContents c;
    c.name = name;
    c.beats = 4;
    e::ClipNote n;
    n.pitch = 60;
    n.start = 0;
    n.length = 120;
    c.notes.push_back(n);
    return c;
}

struct Rig {
    e::Engine engine;
    u::ViewModel model;
    double clock = 1000.0;
    bool pointer = false;
    std::vector<SetHistory::Violation> violations;
    std::vector<float> buffer = std::vector<float>(512);

    Rig() : engine(config()), model(engine, [this](const e::Command& c) { return engine.push_command(c); })
    {
        engine.prepare(48000.0, 512);
        auto& h = history();
        h.set_clock([this] { return clock; });
        h.set_pointer_probe([this] { return pointer; });
        h.set_violation_handler([this](const SetHistory::Violation& v) { violations.push_back(v); });
        h.opened();
    }
    SetHistory& history() { return model.history(); }
    // Time passes (the open step closes), the audio thread runs.
    void frame(double ms = 600.0)
    {
        clock += ms;
        float* out = buffer.data();
        engine.render(&out, 1, 512);
        (void)model.update(clock);
    }
    [[nodiscard]] std::vector<e::SceneId> order() const { return engine.scene_store().order(); }
    [[nodiscard]] e::SceneContents contents(e::SceneId id) const
    {
        const auto s = engine.scene_store().get(id);
        return s != nullptr ? s->contents() : e::SceneContents{};
    }
    void undo()
    {
        REQUIRE(history().undo() == SetHistory::Outcome::done);
    }
    void redo()
    {
        REQUIRE(history().redo() == SetHistory::Outcome::done);
    }
};

e::SceneContents named(const char* name)
{
    e::SceneContents c;
    c.name = name;
    return c;
}

} // namespace

TEST_CASE("set history scenes: + SCENE and CAPTURE are steps; undone the scene goes, redone it is back under its id "
          "(issue 460)",
          "[ui][undo][scenes]")
{
    Rig r;
    auto& h = r.history();
    const auto intro = r.model.create_scene(named("INTRO"));
    REQUIRE(intro != e::no_scene);
    CHECK(h.size() == 1);
    CHECK(h.undo_label() == "NEW INTRO");
    r.frame();
    const auto drop = r.model.create_scene(named("DROP"), 0); // at the top
    CHECK(r.order() == std::vector<e::SceneId>{drop, intro});
    r.frame();

    r.undo();
    CHECK(r.order() == std::vector<e::SceneId>{intro});
    CHECK(r.engine.scene_store().get(drop) == nullptr);
    r.redo();
    CHECK(r.order() == std::vector<e::SceneId>{drop, intro}); // the same id, at its place
    CHECK(r.contents(drop).name == "DROP");
    r.undo();
    r.undo();
    CHECK(r.order().empty());
    CHECK_FALSE(h.can_undo());
    r.redo();
    r.redo();
    CHECK(r.order() == std::vector<e::SceneId>{drop, intro});

    // Ids aren't reused: a new scene after an undone one gets a new id.
    r.undo();
    r.frame();
    const auto fresh = r.model.create_scene(named("FRESH"));
    CHECK(fresh != drop);
    CHECK(fresh > drop);
    CHECK_FALSE(h.can_redo());

    // CAPTURE: what every track plays now (here nothing), one step.
    r.frame();
    const auto captured = r.model.capture_scene();
    REQUIRE(captured != e::no_scene);
    CHECK(h.undo_label().substr(0, 8) == "CAPTURE ");
    const auto steps = h.size();
    r.undo();
    CHECK(r.engine.scene_store().get(captured) == nullptr);
    CHECK(h.size() == steps - 1);
    CHECK(r.violations.empty());
}

TEST_CASE("set history scenes: every edit of a scene is a step named by what changed; runs fold (issue 460)",
          "[ui][undo][scenes]")
{
    Rig r;
    auto& h = r.history();
    const auto clip = r.model.create_clip(a_clip("KICK"));
    const auto drop = r.model.create_scene(named("DROP"));
    r.frame();

    // PUT and REMOVE a slot.
    REQUIRE(r.model.set_scene_slot(drop, 2, clip));
    CHECK(h.undo_label() == "PUT T03 DROP");
    r.frame();
    REQUIRE(r.model.set_scene_slot(drop, 2, e::no_clip));
    CHECK(h.undo_label() == "REMOVE T03 DROP");
    r.undo();
    CHECK(r.contents(drop).slots[2] == clip);
    r.undo();
    CHECK(r.contents(drop).slots[2] == e::no_clip);
    r.redo();
    CHECK(r.contents(drop).slots[2] == clip);
    r.frame();

    // LENGTH off AUTO: a step of its own; then a - / + run: one step.
    REQUIRE(r.model.edit_scene(drop, u::with_length(r.contents(drop), 1, 1)));
    CHECK(h.undo_label() == "LENGTH AUTO DROP");
    r.frame(50.0);
    const auto before = h.size();
    for (int i = 0; i < 3; ++i) {
        auto c = r.contents(drop);
        c.beats += 4;
        REQUIRE(r.model.edit_scene(drop, c));
        r.frame(50.0);
    }
    CHECK(h.size() == before + 1);
    CHECK(h.undo_label() == "LENGTH DROP");
    const auto run_end = r.contents(drop).beats;
    r.undo();
    CHECK(r.contents(drop).beats == run_end - 12);
    r.redo();
    CHECK(r.contents(drop).beats == run_end);
    r.frame();

    // TEMPO: USE NOW, then a - / + run folds; OFF.
    REQUIRE(r.model.edit_scene(drop, u::with_tempo(r.contents(drop), 120.0)));
    CHECK(h.undo_label() == "TEMPO DROP");
    r.frame();
    const auto tempo_steps = h.size();
    REQUIRE(r.model.edit_scene(drop, u::with_tempo_step(r.contents(drop), 120.0, 1, false)));
    r.frame(50.0);
    REQUIRE(r.model.edit_scene(drop, u::with_tempo_step(r.contents(drop), 120.0, 1, false)));
    CHECK(h.size() == tempo_steps + 1);
    r.frame();
    REQUIRE(r.model.edit_scene(drop, u::with_ramp_step(r.contents(drop), 1)));
    CHECK(h.undo_label() == "RAMP DROP");
    r.frame();
    REQUIRE(r.model.edit_scene(drop, u::with_next_quantize(r.contents(drop))));
    CHECK(h.undo_label() == "LAUNCH Q DROP");
    r.frame();
    REQUIRE(r.model.edit_scene(drop, u::without_tempo(r.contents(drop))));
    CHECK_FALSE(r.contents(drop).has_tempo());
    r.undo();
    CHECK(r.contents(drop).has_tempo());

    // Rename: the step is named by the new name.
    r.frame();
    auto c = r.contents(drop);
    c.name = "BIG DROP";
    REQUIRE(r.model.edit_scene(drop, c));
    CHECK(h.undo_label() == "RENAME BIG DROP");
    r.undo();
    CHECK(r.contents(drop).name == "DROP");
    CHECK(r.model.scenes().find(drop)->contents.name == "DROP"); // the view follows
    r.redo();
    CHECK(r.contents(drop).name == "BIG DROP");
    CHECK(r.violations.empty());
}

TEST_CASE("set history scenes: DUP with its SCENE values, MOVE runs, delete with its chain steps and SCENE values "
          "(issue 460)",
          "[ui][undo][scenes]")
{
    Rig r;
    auto& h = r.history();
    const auto a = r.model.create_scene(named("A"));
    const auto b = r.model.create_scene(named("B"));
    const auto c = r.model.create_scene(named("C"));
    REQUIRE(u::set_mod_type(r.model, 0, e::ModType::scene));
    REQUIRE(r.model.set_modulator_scene_value(0, b, 0.75f));
    r.frame();

    // DUP: the copy right after B, with B's SCENE value; one step.
    const auto copy = r.model.duplicate_scene(b);
    REQUIRE(copy != e::no_scene);
    CHECK(h.undo_label() == "DUPLICATE B");
    CHECK(r.order() == std::vector<e::SceneId>{a, b, copy, c});
    CHECK(r.engine.modulator_scene_value(0, copy).value_or(-1.0f) == 0.75f);
    r.undo();
    CHECK(r.order() == std::vector<e::SceneId>{a, b, c});
    CHECK_FALSE(r.engine.modulator_scene_value(0, copy).has_value());
    r.redo();
    CHECK(r.order() == std::vector<e::SceneId>{a, b, copy, c});
    CHECK(r.engine.modulator_scene_value(0, copy).value_or(-1.0f) == 0.75f);
    r.frame();

    // MOVE: a run of moves of one scene, one step.
    const auto before = h.size();
    REQUIRE(r.model.move_scene(a, +1));
    r.frame(50.0);
    REQUIRE(r.model.move_scene(a, +1));
    r.frame(50.0);
    REQUIRE(r.model.move_scene(a, +1));
    CHECK(r.order() == std::vector<e::SceneId>{b, copy, c, a});
    CHECK(h.size() == before + 1);
    CHECK(h.undo_label() == "MOVE A");
    r.undo();
    CHECK(r.order() == std::vector<e::SceneId>{a, b, copy, c});
    r.redo();
    CHECK(r.order() == std::vector<e::SceneId>{b, copy, c, a});
    r.frame();

    // Delete: B goes with its chain steps and its SCENE value, one step;
    // undone, all come back at their places, under B's id.
    REQUIRE(r.model.append_chain_step(a));
    r.frame();
    REQUIRE(r.model.append_chain_step(b));
    r.frame();
    REQUIRE(r.model.append_chain_step(c));
    r.frame();
    REQUIRE(r.model.append_chain_step(b));
    r.frame();
    const auto chain_before = r.engine.chain();
    REQUIRE(r.model.delete_scene(b));
    CHECK(h.undo_label() == "DELETE B");
    CHECK(r.order() == std::vector<e::SceneId>{copy, c, a});
    CHECK(r.engine.chain().steps.size() == 2);
    CHECK_FALSE(r.engine.modulator_scene_value(0, b).has_value());
    r.undo();
    CHECK(r.order() == std::vector<e::SceneId>{b, copy, c, a});
    CHECK(r.engine.chain() == chain_before); // the steps' ids too
    CHECK(r.engine.modulator_scene_value(0, b).value_or(-1.0f) == 0.75f);
    CHECK(r.model.chain().steps.size() == 4); // the view follows
    r.redo();
    CHECK(r.order() == std::vector<e::SceneId>{copy, c, a});
    CHECK(r.engine.chain().steps.size() == 2);
    r.undo();
    CHECK(r.order() == std::vector<e::SceneId>{b, copy, c, a});
    CHECK(r.violations.empty());
}

TEST_CASE("set history chain: every SONG CHAIN edit is a step; a drag and a run of moves fold (issue 460)",
          "[ui][undo][chain]")
{
    Rig r;
    auto& h = r.history();
    const auto a = r.model.create_scene(named("A"));
    const auto b = r.model.create_scene(named("B"));
    r.frame();

    REQUIRE(r.model.append_chain_step(a));
    CHECK(h.undo_label() == "+ STEP 01 A");
    r.frame();
    REQUIRE(r.model.insert_chain_step(0, b));
    CHECK(h.undo_label() == "+ STEP 01 B");
    r.frame();
    const auto two = r.engine.chain();
    REQUIRE(r.model.set_chain_step_scene(0, a));
    CHECK(h.undo_label() == "STEP 01 SCENE A");
    r.undo();
    CHECK(r.engine.chain() == two);
    r.redo();
    r.frame();

    // A drag of the repeat: one step; then the length.
    const auto before = h.size();
    r.pointer = true;
    REQUIRE(r.model.set_chain_step_repeat(1, 2, false));
    r.frame(800.0); // held: still open
    REQUIRE(r.model.set_chain_step_repeat(1, 3, true));
    REQUIRE(r.model.set_chain_step_repeat(1, 4, true));
    r.pointer = false;
    r.history().pointer_released();
    CHECK(h.size() == before + 1);
    CHECK(h.undo_label() == "STEP 02 REPEAT");
    REQUIRE(r.model.set_chain_step_length(1, 3));
    CHECK(h.undo_label() == "STEP 02 LENGTH");
    r.undo();
    r.undo();
    CHECK(r.engine.chain().steps[1].repeat == 1);
    r.redo();
    r.redo();
    CHECK(r.engine.chain().steps[1].repeat == 4);
    CHECK(r.engine.chain().steps[1].length == 3);
    r.frame();

    // A run of moves of one step, one step; DUPLICATE, DELETE, LOOP.
    const auto moved_id = r.engine.chain().steps[0].id;
    const auto moves = h.size();
    REQUIRE(r.model.move_chain_step(0, 1));
    r.frame(50.0);
    REQUIRE(r.model.duplicate_chain_step(1));
    CHECK(h.size() == moves + 2);
    CHECK(h.undo_label() == "DUPLICATE STEP 02");
    r.frame();
    REQUIRE(r.model.delete_chain_step(0));
    CHECK(h.undo_label() == "DELETE STEP 01");
    r.frame();
    REQUIRE(r.model.set_chain_loop(true));
    CHECK(h.undo_label() == "CHAIN LOOP ON");
    r.undo();
    CHECK_FALSE(r.engine.chain().loop);
    r.undo();
    r.undo();
    r.undo();
    CHECK(r.engine.chain().steps[0].id == moved_id); // the move undone, its id kept
    CHECK(r.model.chain().steps.size() == 2);
    CHECK(r.violations.empty());
}

TEST_CASE("set history scenes: undo changes a playing scene in place; nothing stops or launches (issue 460)",
          "[ui][undo][scenes]")
{
    Rig r;
    auto& h = r.history();
    const auto kick = r.model.create_clip(a_clip("KICK"));
    const auto snare = r.model.create_clip(a_clip("SNARE"));
    e::SceneContents s = named("VERSE");
    s.slots.assign(r.engine.track_count(), e::no_clip);
    s.slots[0] = kick;
    const auto verse = r.model.create_scene(s);
    REQUIRE(r.engine.push_command(e::Command::make_transport(e::TransportAction::start)));
    REQUIRE(r.model.launch_scene(verse));
    for (int i = 0; i < 400; ++i) {
        r.frame(20.0);
    }
    REQUIRE(r.engine.track_clip(0).playing == kick);
    REQUIRE(r.engine.scene_launch_state().playing == verse);

    // A slot of the playing scene changed, then undone: the track plays on.
    REQUIRE(r.model.set_scene_slot(verse, 1, snare));
    r.frame();
    r.undo();
    r.frame();
    CHECK(r.contents(verse).slots[1] == e::no_clip);
    CHECK(r.engine.track_clip(0).playing == kick);
    CHECK(r.engine.track_clip(1).playing == e::no_clip);
    CHECK(r.engine.scene_launch_state().playing == verse);
    r.redo();
    r.frame();
    CHECK(r.contents(verse).slots[1] == snare);
    CHECK(r.engine.track_clip(1).playing == e::no_clip); // not launched
    CHECK(r.engine.track_clip(0).playing == kick);

    // A delete of the playing scene undone: back, and still nothing stopped.
    REQUIRE(r.model.delete_scene(verse));
    r.frame();
    CHECK(r.engine.track_clip(0).playing == kick);
    r.undo();
    r.frame();
    CHECK(r.engine.scene_store().get(verse) != nullptr);
    CHECK(r.engine.track_clip(0).playing == kick);
    CHECK(r.engine.transport_mode() == e::Engine::transport_playing);
    CHECK(h.can_redo());
    CHECK(r.violations.empty());
}

TEST_CASE("set history scenes: off the exemption list and the old Ctrl+Z routes; the guard sees edits outside a "
          "step; inside an outer step a clip and a slot join it (issue 460)",
          "[ui][undo][scenes]")
{
    STATIC_CHECK((u::set_changes_not_yet_steps & e::set_change_scenes) == 0);
    STATIC_CHECK((u::set_changes_not_yet_steps & e::set_change_chain) == 0);
    STATIC_CHECK((u::set_changes_with_own_undo_key & e::set_change_scenes) == 0);
    STATIC_CHECK((u::set_changes_with_own_undo_key & e::set_change_chain) == 0);
    CHECK(UndoScope::of_scenes().changes() == e::set_change_scenes);
    CHECK(UndoScope::of_chain().changes() == e::set_change_chain);

    Rig r;
    auto& h = r.history();
    const auto a = r.model.create_scene(named("A"));
    r.frame();
    CHECK(r.violations.empty());
    // The engine called past the view model: a violation of the scenes' part.
    (void)r.engine.create_scene(named("ROGUE"));
    r.frame();
    REQUIRE(r.violations.size() == 1);
    CHECK((r.violations[0].changes & e::set_change_scenes) != 0);
    (void)r.engine.append_chain_step(a);
    r.frame();
    REQUIRE(r.violations.size() == 2);
    CHECK((r.violations[1].changes & e::set_change_chain) != 0);
    r.violations.clear();

    // Ctrl+Z after a scene or chain edit is the set's.
    REQUIRE(r.model.append_chain_step(a));
    CHECK(h.owns_undo());
    r.frame();

    // SCENES' clip list: NEW makes a clip into the cell, one step with the
    // slot; undone, the slot is empty again and the clip goes.
    {
        const auto picks = h.size();
        const u::ClipListRow row; // NEW
        const auto picked = u::pick_clip_into(r.model, a, 1, row, nullptr, 4);
        REQUIRE(picked.changed);
        CHECK(h.size() == picks + 1);
        CHECK(h.undo_label() == "PUT T02 A");
        r.undo();
        for (int i = 0; i < 4; ++i) {
            r.frame(20.0);
        }
        CHECK(r.contents(a).slots[1] == e::no_clip);
        CHECK(r.engine.clip_store().get(picked.clip) == nullptr);
        r.redo();
        CHECK(r.contents(a).slots[1] == picked.clip); // back under its id
        CHECK(r.engine.clip_store().get(picked.clip) != nullptr);
        r.frame();
    }

    // Inside an outer step (FROM SET's copy, #461) a new clip and a slot join it.
    const auto steps = h.size();
    e::ClipId clip = e::no_clip;
    {
        auto scope = UndoScope::of_clips();
        scope |= UndoScope::of_scenes();
        SetHistory::Transaction copy(h, "FROM SET CLIP 01", scope);
        clip = r.model.create_clip(a_clip("KICK"));
        REQUIRE(r.model.set_scene_slot(a, 0, clip));
    }
    r.frame();
    CHECK(h.size() == steps + 1);
    CHECK(h.undo_label() == "FROM SET CLIP 01");
    CHECK(r.contents(a).slots[0] == clip);
    r.undo();
    CHECK(r.contents(a).slots[0] != clip);
    CHECK(r.violations.empty());
}
