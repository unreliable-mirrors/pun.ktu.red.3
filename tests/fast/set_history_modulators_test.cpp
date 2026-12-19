// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Set-wide UNDO / REDO: MODULATORS (issue #454, ADR 0477). The modulators
// scope (the bank, the assignments, SCENE values) undone and redone,
// restoring only what the step changed; a MACRO's value is played live, so
// an undo leaves it where the knob is. The view model's edits (TYPE, ON,
// settings, STEP values, MACRO's inputs, CLEAR, ASSIGN, the target list,
// SCENE values) each a step with its label; drags, paints and CC sweeps one
// step; the part off the exemption list.

#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/mod_targets.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/set_history.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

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

struct Rig {
    e::Engine engine;
    u::ViewModel model;
    double clock = 1000.0;
    bool pointer = false;
    std::vector<SetHistory::Violation> violations;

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
    void frame(double ms = 20.0)
    {
        clock += ms;
        (void)model.update(clock);
    }
    [[nodiscard]] const e::ModulatorSettings& slot(std::size_t m) const { return engine.modulation().modulator(m); }
};

constexpr auto macro_value = static_cast<std::size_t>(e::MacroSetting::value);
constexpr auto macro_op = static_cast<std::size_t>(e::MacroSetting::op);

} // namespace

TEST_CASE("set history: the modulators scope undoes and redoes the bank (issue 454)", "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    const auto lfo = e::default_modulator_settings(e::ModType::lfo);
    {
        SetHistory::Transaction t(h, "M1 LFO", UndoScope::of_modulators());
        REQUIRE(r.engine.set_modulator(0, lfo) == e::ModResult::ok);
    }
    REQUIRE(h.size() == 1);
    CHECK(h.top()->scope == UndoScope::of_modulators());
    CHECK(UndoScope::of_modulators().changes() == e::set_change_modulators);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.slot(0).type == e::ModType::none);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(r.slot(0) == lfo);
    r.frame();
    CHECK(r.violations.empty());
}

TEST_CASE("set history: undoing a MACRO's settings leaves its value where the knob is (issue 454)", "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    auto macro = e::default_modulator_settings(e::ModType::macro);
    {
        SetHistory::Transaction t(h, "M1 MACRO", UndoScope::of_modulators());
        REQUIRE(r.engine.set_modulator(0, macro) == e::ModResult::ok);
    }
    const float op_before = r.slot(0).values[macro_op];
    {
        SetHistory::Transaction t(h, "M1 MACRO OP", UndoScope::of_modulators());
        REQUIRE(r.engine.set_modulator_setting(0, macro_op, 0.0f) == e::ModResult::ok); // A+B
    }
    REQUIRE(h.size() == 2);
    {
        SetHistory::NotAStep live(h);
        REQUIRE(r.engine.set_modulator_setting(0, macro_value, 0.8f) == e::ModResult::ok);
    }
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.slot(0).values[macro_op] == op_before);
    CHECK(r.slot(0).values[macro_value] == 0.8f);
    // Undoing the MACRO itself takes it away, value and all.
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.slot(0).type == e::ModType::none);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(r.slot(0).type == e::ModType::macro);
    r.frame();
    CHECK(r.violations.empty());
}

TEST_CASE("set history: undoing the modulators keeps what the step didn't change (issue 454)", "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    {
        SetHistory::Transaction t(h, "M1 LFO", UndoScope::of_modulators());
        REQUIRE(r.engine.set_modulator(0, e::default_modulator_settings(e::ModType::lfo)) == e::ModResult::ok);
    }
    // A change outside the step (as another set's area would, before it moved).
    const auto env = e::default_modulator_settings(e::ModType::env);
    {
        SetHistory::NotAStep live(h);
        REQUIRE(r.engine.set_modulator(1, env) == e::ModResult::ok);
    }
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.slot(0).type == e::ModType::none);
    CHECK(r.slot(1) == env);
}

// ---- the view model's edits (the editor, ASSIGN, the target list) ----------------

namespace {

e::ModAssignment level_of(std::size_t track, float to)
{
    e::ModAssignment a;
    a.modulator = 0;
    a.target = e::channel_address(track, e::ChannelParam::level);
    a.from = 0.0f;
    a.to = to;
    return a;
}

// Undo then redo of the top step: `before` back, then the state after it.
template <class Read>
void undo_redo(Rig& r, const Read& read)
{
    auto& h = r.history();
    const auto after = read();
    const auto before_label = std::string(h.undo_label());
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK_FALSE(read() == after);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(read() == after);
    CHECK(std::string(h.undo_label()) == before_label);
}

} // namespace

TEST_CASE("set history: every modulator edit is a step, undone and redone (issue 454)", "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    const auto bank = [&r] { return r.engine.capture_modulators(); };

    REQUIRE(u::set_mod_type(r.model, 2, e::ModType::lfo));
    CHECK(std::string(h.undo_label()) == "M3 LFO");
    undo_redo(r, bank);

    REQUIRE(r.model.set_modulator_on(2, false));
    CHECK(std::string(h.undo_label()) == "M3 LFO OFF");
    undo_redo(r, bank);

    r.clock += 1000.0;
    REQUIRE(u::set_mod_ctl(r.model, 2, u::ModCtl::lfo_phase, 0.5f));
    CHECK(std::string(h.undo_label()) == "M3 LFO PHASE");
    undo_redo(r, bank);

    REQUIRE(u::set_mod_choice(r.model, 2, u::ModCtl::lfo_shape, 2));
    CHECK(std::string(h.undo_label()) == "M3 LFO SHAPE");
    undo_redo(r, bank);

    r.clock += 1000.0;
    REQUIRE(u::set_mod_ctl(r.model, 2, u::ModCtl::gate_smooth, 0.5f));
    CHECK(std::string(h.undo_label()) == "M3 LFO GATE SMOOTH");
    undo_redo(r, bank);

    // STEP's values.
    REQUIRE(u::set_mod_type(r.model, 3, e::ModType::step));
    r.clock += 1000.0;
    REQUIRE(u::set_mod_step(r.model, 3, 4, 0.9f));
    CHECK(std::string(h.undo_label()) == "M4 STEP STEP 05");
    undo_redo(r, bank);

    // MACRO: A, its INV, the op, B.
    REQUIRE(u::set_mod_type(r.model, 4, e::ModType::macro));
    r.clock += 1000.0;
    REQUIRE(u::set_mod_ctl(r.model, 4, u::ModCtl::macro_a, 0.5f));
    CHECK(std::string(h.undo_label()) == "M5 MACRO A");
    undo_redo(r, bank);
    REQUIRE(u::set_mod_choice(r.model, 4, u::ModCtl::macro_a_inv, 1));
    CHECK(std::string(h.undo_label()) == "M5 MACRO A INV");
    undo_redo(r, bank);
    REQUIRE(u::set_mod_choice(r.model, 4, u::ModCtl::macro_op, 0));
    CHECK(std::string(h.undo_label()) == "M5 MACRO OP");
    undo_redo(r, bank);
    r.clock += 1000.0;
    REQUIRE(u::set_mod_ctl(r.model, 4, u::ModCtl::macro_b, 0.5f));
    CHECK(std::string(h.undo_label()) == "M5 MACRO B");
    undo_redo(r, bank);

    // ASSIGN and the target list's bin.
    REQUIRE(r.model.assign_modulation(level_of(1, 0.5f)));
    CHECK(std::string(h.undo_label()) == "M1 ASSIGN");
    undo_redo(r, bank);
    r.clock += 1000.0;
    r.frame();
    REQUIRE(u::remove_mod_target(r.model, 0, 0));
    CHECK(std::string(h.undo_label()) == "M1 UNASSIGN");
    undo_redo(r, bank);

    // CLEAR.
    REQUIRE(r.model.clear_modulator(2));
    CHECK(std::string(h.undo_label()) == "M3 CLEAR");
    undo_redo(r, bank);

    r.frame();
    CHECK(r.violations.empty());
}

TEST_CASE("set history: a MACRO's value is no step; its settings are (issue 454)", "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    REQUIRE(u::set_mod_type(r.model, 0, e::ModType::macro));
    const std::size_t steps = h.size();
    for (int i = 0; i < 10; ++i) {
        REQUIRE(u::set_mod_ctl(r.model, 0, u::ModCtl::macro_value, 0.1f * static_cast<float>(i)));
        r.frame();
    }
    CHECK(h.size() == steps);

    REQUIRE(u::set_mod_choice(r.model, 0, u::ModCtl::macro_op, 0));
    REQUIRE(u::set_mod_ctl(r.model, 0, u::ModCtl::macro_value, 25.0f)); // played after the step (tile units: %)
    r.frame();
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.slot(0).values[macro_value] == 0.25f); // where the knob is
    CHECK(r.violations.empty());
}

TEST_CASE("set history: a modulator knob's drag, a STEP paint and an ASSIGN drag are one step each (issue 454)",
          "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    REQUIRE(u::set_mod_type(r.model, 0, e::ModType::lfo));
    REQUIRE(u::set_mod_type(r.model, 1, e::ModType::step));
    std::size_t steps = h.size();

    // A knob held and dragged.
    r.pointer = true;
    for (int i = 1; i <= 10; ++i) {
        REQUIRE(u::set_mod_ctl(r.model, 0, u::ModCtl::lfo_phase, 0.05f * static_cast<float>(i)));
        r.clock += 300.0;
        r.frame();
    }
    r.pointer = false;
    h.pointer_released();
    CHECK(h.size() == ++steps);

    // A paint across STEP's grid.
    r.pointer = true;
    for (std::size_t s = 0; s < 8; ++s) {
        REQUIRE(u::set_mod_step(r.model, 1, s, 0.1f * static_cast<float>(s + 1)));
        r.frame();
    }
    r.pointer = false;
    h.pointer_released();
    CHECK(h.size() == ++steps);
    CHECK(std::string(h.undo_label()) == "M2 STEP STEP 08");

    // A CC sweep on a knob: closed 500 ms after its last message.
    for (int i = 1; i <= 10; ++i) {
        REQUIRE(u::set_mod_ctl(r.model, 0, u::ModCtl::gate_smooth, 0.05f * static_cast<float>(i)));
        r.clock += 30.0;
        r.frame(0.0);
    }
    CHECK(h.size() == ++steps);
    r.clock += 600.0;
    r.frame(0.0);
    CHECK_FALSE(h.step_open());

    // The GATE's LOW dragged past HIGH pushes it: still one step.
    r.pointer = true;
    for (int i = 1; i <= 10; ++i) {
        REQUIRE(u::set_mod_ctl(r.model, 0, u::ModCtl::gate_low, 0.1f * static_cast<float>(i)));
        r.frame();
    }
    r.pointer = false;
    h.pointer_released();
    CHECK(h.size() == ++steps);
    CHECK(std::string(h.undo_label()) == "M1 LFO GATE LOW");

    // An ASSIGN span dragged through 0 (the assignment goes and comes back).
    r.pointer = true;
    REQUIRE(r.model.assign_modulation(level_of(0, 0.3f)));
    REQUIRE(r.model.assign_modulation(level_of(0, 0.1f)));
    REQUIRE(r.model.remove_modulation(0, level_of(0, 0.0f).target, false));
    REQUIRE(r.model.assign_modulation(level_of(0, -0.2f)));
    r.pointer = false;
    h.pointer_released();
    CHECK(h.size() == ++steps);
    const auto assignments = r.engine.capture_modulators().assignments;
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.engine.capture_modulators().assignments.empty());
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(r.engine.capture_modulators().assignments == assignments);
    CHECK(r.violations.empty());
}

TEST_CASE("set history: the target list's SEL swap is one step (issue 454)", "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    REQUIRE(u::set_mod_type(r.model, 0, e::ModType::lfo));
    REQUIRE(r.model.assign_modulation(level_of(2, 0.5f)));
    r.frame();
    const std::size_t steps = h.size();
    const auto before = r.engine.capture_modulators().assignments;
    REQUIRE(u::toggle_mod_target_sel(r.model, 0, 0));
    CHECK(h.size() == steps + 1);
    CHECK(std::string(h.undo_label()) == "M1 TARGET SEL");
    REQUIRE(r.engine.capture_modulators().assignments.size() == 1);
    CHECK(r.engine.capture_modulators().assignments[0].follow_selected);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.engine.capture_modulators().assignments == before);
    CHECK(r.violations.empty());
}

TEST_CASE("set history: a SCENE modulator's values are steps (issue 454)", "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    const e::SceneId scene = r.engine.create_scene();
    REQUIRE(scene != e::no_scene);
    (void)r.engine.take_set_changes();
    h.opened();
    REQUIRE(u::set_mod_type(r.model, 0, e::ModType::scene));
    r.pointer = true;
    for (int i = 1; i <= 5; ++i) {
        REQUIRE(u::set_mod_scene(r.model, 0, scene, 0.1f * static_cast<float>(i)));
        r.frame();
    }
    r.pointer = false;
    h.pointer_released();
    CHECK(h.size() == 2);
    CHECK(std::string(h.undo_label()) == "M1 SCENE VALUE");
    REQUIRE(u::unset_mod_scene(r.model, 0, scene));
    CHECK(h.size() == 3);
    CHECK(std::string(h.undo_label()) == "M1 SCENE UNSET");
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    REQUIRE(r.engine.capture_modulators().scene_values[0].size() == 1);
    CHECK(r.engine.capture_modulators().scene_values[0][0].value == 0.5f);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.engine.capture_modulators().scene_values[0].empty());
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.slot(0).type == e::ModType::none);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(r.engine.capture_modulators().scene_values[0].size() == 1);
    CHECK(r.violations.empty());
}

TEST_CASE("set history: the modulators' part is off the exemption list; other areas' side effects pass (issue 454)",
          "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    CHECK((u::set_changes_not_yet_steps & e::set_change_modulators) == 0u);
    // Outside a step: a violation now.
    REQUIRE(r.engine.set_modulator(5, e::default_modulator_settings(e::ModType::lfo)) == e::ModResult::ok);
    h.observe();
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].changes == e::set_change_modulators);
    r.violations.clear();
    // A track deleted or duplicated drops or copies its assignments: a step
    // each since TRACKS (#458), with the modulators in it; no violation.
    REQUIRE(r.model.assign_modulation(level_of(1, 0.5f)));
    const auto steps = h.size();
    (void)r.model.duplicate_track(1, 2);
    r.frame();
    REQUIRE(r.model.delete_track(1));
    r.frame();
    CHECK(h.size() == steps + 2);
    CHECK(r.violations.empty());
}
