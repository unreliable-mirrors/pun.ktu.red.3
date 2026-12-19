// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Set-wide UNDO / REDO: MODULATORS (issue #454, ADR 0477). The modulators
// scope (the bank, the assignments, SCENE values) undone and redone,
// restoring only what the step changed; a MACRO's value is played live, so
// an undo leaves it where the knob is.

#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/set_history.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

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
