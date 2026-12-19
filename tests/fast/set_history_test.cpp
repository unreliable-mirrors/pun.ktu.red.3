// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Set-wide UNDO / REDO, the core (issue #451, ADR 0477): SetHistory through
// the view model. MASTER (COMP, LIMIT, level, the spectrum overlay) and the
// transport (typed and - / + tempo, meter, launch quantize, + ADD LAST's
// length) as steps, undone and redone; TAP, MUTE / SOLO and MACRO values
// not steps; merging (a drag held by the pointer, a - / + run and a MIDI CC
// sweep closed 500 ms after their last edit, on an injected clock); 200
// steps and the byte budget; the saved marker; opening clears, saving
// doesn't; a transaction that changes nothing makes no step; a full queue
// makes an undo wait and land whole; nothing playing stops; the guard
// (a change outside a step, or outside its scope, counted); Ctrl+Z's
// routing while areas move.

#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/ui/master_tab.hpp>
#include <pun/ui/set_history.hpp>
#include <pun/ui/tracks_row.hpp>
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
using TempoBy = u::ViewModel::TempoBy;

namespace {

e::EngineConfig config(std::size_t command_capacity = 1024)
{
    e::EngineConfig c = pun::test::manual_pitch_cache({}, 0);
    c.sound_shaper.background = false;
    c.key_analyzer.background = false;
    c.take_copier_background = false;
    c.command_capacity = command_capacity;
    return c;
}

struct Rig {
    e::Engine engine;
    u::ViewModel model;
    u::TrackList row{u::max_tracks, 4};
    u::SpectrumOverlay overlay;
    double clock = 1000.0;
    bool pointer = false;
    std::vector<SetHistory::Violation> violations;

    explicit Rig(std::size_t command_capacity = 1024)
        : engine(config(command_capacity)),
          model(engine, [this](const e::Command& c) { return engine.push_command(c); })
    {
        engine.prepare(48000.0, 512);
        auto& h = history();
        h.attach(&row, &overlay);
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
    [[nodiscard]] e::SetTransport transport() const { return engine.capture_transport(); }
    [[nodiscard]] e::SetMaster master() const { return engine.capture_master(); }
    [[nodiscard]] std::string label() { return std::string(history().undo_label()); }
};

} // namespace

TEST_CASE("set history: MASTER's edits are steps, undone and redone (issue 451)", "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    const e::SetMaster start = r.master();
    REQUIRE(h.size() == 0);

    REQUIRE(r.model.set_master_limit_on(false));
    CHECK(h.size() == 1);
    CHECK(r.label() == "MASTER LIMIT OFF");
    REQUIRE(r.model.set_master_comp_on(true));
    CHECK(r.label() == "MASTER COMP ON");
    REQUIRE(r.model.set_master_comp_auto(true));
    CHECK(r.label() == "MASTER COMP AUTO ON");
    REQUIRE(r.model.set_master_comp_param(e::CompParam::threshold, -20.0f));
    CHECK(r.label() == "MASTER COMP THRESHOLD");
    r.clock += 1000.0; // the next edit is no run of it
    REQUIRE(r.model.set_master_limit_true_peak(false));
    CHECK(r.label() == "MASTER LIMIT TRUE PEAK OFF");
    REQUIRE(r.model.set_master_limit_param(e::LimitParam::ceiling, -2.0f));
    CHECK(r.label() == "MASTER LIMIT CEILING");
    r.clock += 1000.0;
    REQUIRE(r.model.set_master_level(-6.0f));
    CHECK(r.label() == "MASTER LEVEL");
    CHECK(h.size() == 7);
    const e::SetMaster end = r.master();

    // Undo all the way: the master as it was, the view model's tab too.
    for (int i = 0; i < 7; ++i) {
        CHECK(h.undo() == SetHistory::Outcome::done);
    }
    CHECK(h.undo() == SetHistory::Outcome::nothing);
    CHECK(r.master() == start);
    CHECK(r.model.master_tab().limit.on == start.limit_on);
    CHECK(h.redo_size() == 7);
    CHECK(h.redo_label() == "MASTER LIMIT OFF");

    // One redo, then all.
    CHECK(h.redo() == SetHistory::Outcome::done);
    CHECK_FALSE(r.master().limit_on);
    CHECK(r.master().comp.on == start.comp.on);
    while (h.redo() == SetHistory::Outcome::done) {
    }
    CHECK(r.master() == end);
    const auto landed = h.take_landed();
    REQUIRE(landed.has_value());
    CHECK(landed->redo);
    CHECK(landed->label == "MASTER LEVEL");
    CHECK_FALSE(h.take_landed().has_value());

    // A new step after an undo drops what was undone.
    CHECK(h.undo() == SetHistory::Outcome::done);
    REQUIRE(r.model.set_master_comp_on(false));
    CHECK(h.redo_size() == 0);
    CHECK(r.violations.empty());
}

TEST_CASE("set history: the transport's edits are steps; TAP isn't (issue 451)", "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    const e::SetTransport start = r.transport();

    REQUIRE(r.model.set_tempo(133.0)); // typed
    CHECK(r.label() == "TEMPO 133.00");
    REQUIRE(r.model.set_beats_per_bar(3));
    CHECK(r.label() == "METER 3/4");
    r.model.set_launch_quantize(e::LaunchQuantize::beat);
    CHECK(r.label() == "LAUNCH Q BEAT");
    r.model.set_add_last_bars(8);
    CHECK(r.label() == "ADD LAST 8 BARS");
    r.model.set_add_last_bars(1);
    CHECK(r.label() == "ADD LAST 1 BAR");
    CHECK(h.size() == 5);

    // TAP is played live: no step, no violation.
    REQUIRE(r.model.set_tempo(127.0, TempoBy::tap));
    CHECK(h.size() == 5);
    CHECK(r.transport().tempo_bpm == 127.0);

    // Undoing the meter leaves the tempo TAPped since; undoing the typed
    // tempo puts it back.
    CHECK(h.undo() == SetHistory::Outcome::done); // ADD LAST 1 BAR
    CHECK(r.transport().add_last_bars == 8);
    CHECK(h.undo() == SetHistory::Outcome::done);
    CHECK(h.undo() == SetHistory::Outcome::done);
    CHECK(r.transport().launch_quantize == start.launch_quantize);
    CHECK(r.model.state().transport.launch_quantize == start.launch_quantize);
    CHECK(h.undo() == SetHistory::Outcome::done); // METER 3/4
    CHECK(r.transport().beats_per_bar == 4);
    CHECK(r.model.state().transport.set_beats_per_bar == 4);
    CHECK(r.transport().tempo_bpm == 127.0);
    CHECK(h.undo() == SetHistory::Outcome::done); // TEMPO 133.00
    CHECK(r.transport() == start);
    CHECK(r.model.state().transport.own_tempo_bpm == start.tempo_bpm);
    CHECK(h.redo() == SetHistory::Outcome::done);
    CHECK(r.transport().tempo_bpm == 133.0);
    CHECK(r.violations.empty());
}

TEST_CASE("set history: MUTE / SOLO and MACRO values are not steps, nor violations (issue 451)", "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    REQUIRE(r.model.set_track_mute(0, true));
    REQUIRE(r.model.set_track_solo(1, true));
    auto macro = e::default_modulator_settings(e::ModType::macro);
    REQUIRE(r.model.set_modulator(0, macro)); // a step (issue #454); its value isn't
    r.frame();
    const auto changes = h.violations();
    REQUIRE(r.model.set_modulator_setting(0, static_cast<std::size_t>(e::MacroSetting::value), 0.7f));
    r.frame();
    CHECK(h.size() == 1);
    CHECK(h.violations() == changes);
    CHECK(r.violations.empty());
}

TEST_CASE("set history: a transaction that changes nothing makes no step (issue 451)", "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    const bool on = r.master().limit_on;
    REQUIRE(r.model.set_master_limit_on(on));
    r.model.set_launch_quantize(r.transport().launch_quantize);
    REQUIRE(r.model.set_tempo(r.transport().tempo_bpm));
    {
        SetHistory::Transaction t(h, "NOTHING", UndoScope::of_master());
    }
    CHECK(h.size() == 0);
    CHECK_FALSE(h.can_undo());
    CHECK(h.undo() == SetHistory::Outcome::nothing);

    // Nested: one step, the outer label, both parts.
    {
        SetHistory::Transaction outer(h, "BOTH", UndoScope::of_master());
        REQUIRE(r.model.set_master_level(-3.0f));
        REQUIRE(r.model.set_tempo(99.0));
    }
    REQUIRE(h.size() == 1);
    CHECK(r.label() == "BOTH");
    CHECK(h.top()->scope.master);
    CHECK(h.top()->scope.transport);
    CHECK(h.undo() == SetHistory::Outcome::done);
    CHECK(r.master().level_db == 0.0f);
    CHECK(r.transport().tempo_bpm == 120.0);
    CHECK(r.violations.empty());
}

TEST_CASE("set history: a drag held by the pointer is one step (issue 451)", "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    r.pointer = true; // pressed
    for (int i = 1; i <= 10; ++i) {
        REQUIRE(r.model.set_master_level(-static_cast<float>(i)));
        r.clock += 900.0; // a slow drag: no idle run ends it while held
        r.frame();
    }
    CHECK(h.size() == 1);
    CHECK(h.top()->after.master->level_db == -10.0f);
    CHECK(h.top()->before.master->level_db == 0.0f);
    r.pointer = false; // released
    h.pointer_released();
    CHECK_FALSE(h.step_open());
    REQUIRE(r.model.set_master_level(-11.0f));
    CHECK(h.size() == 2);

    // A drag back to where it started is no step.
    r.clock += 1000.0;
    r.frame();
    r.pointer = true;
    REQUIRE(r.model.set_master_comp_param(e::CompParam::ratio, 6.0f));
    const float ratio = h.top()->before.master->comp.params[static_cast<std::size_t>(e::CompParam::ratio)];
    REQUIRE(r.model.set_master_comp_param(e::CompParam::ratio, ratio));
    CHECK(h.size() == 2);
    r.pointer = false;
    r.frame(); // the release unseen: the tick closes it
    CHECK_FALSE(h.step_open());
    CHECK(r.violations.empty());
}

TEST_CASE("set history: a - / + run and a MIDI CC sweep merge until 500 ms idle (issue 451)", "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    // - / + : five presses 100 ms apart, one step.
    for (int i = 1; i <= 5; ++i) {
        REQUIRE(r.model.set_tempo(120.0 + i, TempoBy::plus_minus));
        r.clock += 100.0;
        r.frame(0.0);
    }
    CHECK(h.size() == 1);
    CHECK(r.label() == "TEMPO 125.00");
    // 499 ms later: still the run.
    r.clock += 399.0;
    REQUIRE(r.model.set_tempo(126.0, TempoBy::plus_minus));
    CHECK(h.size() == 1);
    // Idle 500 ms: closed by the tick; the next press is a new step.
    r.clock += 501.0;
    r.frame(0.0);
    CHECK_FALSE(h.step_open());
    REQUIRE(r.model.set_tempo(127.0, TempoBy::plus_minus));
    CHECK(h.size() == 2);
    // Typed tempos never merge.
    REQUIRE(r.model.set_tempo(90.0));
    REQUIRE(r.model.set_tempo(91.0));
    CHECK(h.size() == 4);

    // A CC sweep on the master level: messages 30 ms apart, one step; a
    // sweep on another target closes it.
    for (int i = 0; i < 20; ++i) {
        REQUIRE(r.model.set_master_level(-0.5f * static_cast<float>(i + 1)));
        r.clock += 30.0;
        r.frame(0.0);
    }
    CHECK(h.size() == 5);
    CHECK(r.label() == "MASTER LEVEL");
    REQUIRE(r.model.set_master_comp_param(e::CompParam::threshold, -10.0f));
    REQUIRE(r.model.set_master_level(-12.0f)); // the level again: a new step
    CHECK(h.size() == 7);
    // The same value again keeps the sweep open (a CC resending it).
    r.clock += 400.0;
    REQUIRE(r.model.set_master_level(-12.0f));
    r.clock += 400.0;
    REQUIRE(r.model.set_master_level(-13.0f));
    CHECK(h.size() == 7);
    // One undo takes the whole sweep back.
    CHECK(h.undo() == SetHistory::Outcome::done);
    CHECK(r.master().level_db == -10.0f);
    CHECK(r.violations.empty());
}

TEST_CASE("set history: 200 steps, 512 MB of audio, the oldest dropped first (issue 451)", "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    for (int i = 0; i < 250; ++i) {
        REQUIRE(r.model.set_master_limit_on(i % 2 == 0 ? false : true));
    }
    CHECK(h.size() == SetHistory::max_steps);
    int undone = 0;
    while (h.undo() == SetHistory::Outcome::done) {
        ++undone;
    }
    CHECK(undone == 200);
    CHECK(r.master().limit_on); // as step 50 left it (i = 49): the oldest kept, undone

    // The byte budget: three steps keeping 200 MB alive each; the oldest goes.
    Rig b;
    auto& hb = b.history();
    for (int i = 0; i < 3; ++i) {
        SetHistory::Transaction t(hb, "BIG", UndoScope::of_master());
        t.keep_alive(std::size_t{200} << 20);
        REQUIRE(b.model.set_master_level(-static_cast<float>(i + 1) * 3.0f));
        b.clock += 1000.0;
    }
    CHECK(hb.size() == 2);
    CHECK(hb.bytes() == std::size_t{400} << 20);
    // The newest stays, whatever it holds.
    {
        SetHistory::Transaction t(hb, "HUGE", UndoScope::of_master());
        t.keep_alive(std::size_t{600} << 20);
        REQUIRE(b.model.set_master_level(-20.0f));
    }
    CHECK(hb.size() == 1);
    CHECK(hb.bytes() == std::size_t{600} << 20);
}

TEST_CASE("set history: the saved marker; opening clears the stack, saving doesn't (issue 451)", "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    CHECK(h.at_saved()); // the opened set
    REQUIRE(r.model.set_master_limit_on(false));
    CHECK_FALSE(h.at_saved());
    CHECK(h.undo() == SetHistory::Outcome::done);
    CHECK(h.at_saved());
    CHECK(h.redo() == SetHistory::Outcome::done);
    CHECK_FALSE(h.at_saved());

    // Saved here: the stack stays.
    h.mark_saved(h.mark());
    CHECK(h.at_saved());
    CHECK(h.size() == 1);
    REQUIRE(r.model.set_tempo(100.0));
    CHECK_FALSE(h.at_saved());
    CHECK(h.undo() == SetHistory::Outcome::done);
    CHECK(h.at_saved());
    CHECK(h.undo() == SetHistory::Outcome::done);
    CHECK_FALSE(h.at_saved()); // before the save
    CHECK(h.redo() == SetHistory::Outcome::done);
    CHECK(h.at_saved());

    // A change outside a step (MUTE) leaves the saved state for good.
    REQUIRE(r.model.set_track_mute(2, true));
    r.frame();
    CHECK_FALSE(h.at_saved());

    // Opening: empty, at the saved state; a recovered set has none.
    h.opened();
    CHECK(h.size() == 0);
    CHECK(h.redo_size() == 0);
    CHECK(h.at_saved());
    REQUIRE(r.model.set_master_level(-1.0f));
    h.opened(false);
    CHECK(h.size() == 0);
    CHECK_FALSE(h.at_saved());
}

TEST_CASE("set history: the spectrum overlay is a step (issue 451)", "[ui][undo][spectrum]")
{
    Rig r;
    auto& h = r.history();
    {
        SetHistory::Transaction t(h, "SPECTRUM T02 ON", UndoScope::of_spectrum());
        CHECK(r.overlay.toggle(1) == u::SpectrumOverlay::Toggle::added);
    }
    {
        SetHistory::Transaction t(h, "SPECTRUM T03 ON", UndoScope::of_spectrum());
        CHECK(r.overlay.toggle(2) == u::SpectrumOverlay::Toggle::added);
    }
    CHECK(h.size() == 2);
    CHECK(h.undo() == SetHistory::Outcome::done);
    CHECK(r.overlay.tracks() == std::vector<std::size_t>{1});
    CHECK(h.undo() == SetHistory::Outcome::done);
    CHECK(r.overlay.empty());
    CHECK(h.redo() == SetHistory::Outcome::done);
    CHECK(r.overlay.tracks() == std::vector<std::size_t>{1});
    // Taken off the row: the overlay follows outside a step, allowed.
    {
        SetHistory::NotAStep follows(h);
        (void)r.overlay.retain([](std::size_t) { return false; });
    }
    r.frame();
    CHECK(r.violations.empty());
}

TEST_CASE("set history: a full command queue makes an undo wait and land whole (issue 451)", "[ui][undo]")
{
    Rig r(4);
    auto& h = r.history();
    {
        SetHistory::Transaction t(h, "TEMPO AND METER", UndoScope::of_transport());
        REQUIRE(r.model.set_tempo(140.0));
        REQUIRE(r.model.set_beats_per_bar(3));
        r.model.set_launch_quantize(e::LaunchQuantize::immediate);
    }
    // Two slots taken, one free: the undo needs two.
    REQUIRE(r.engine.push_command(e::Command::make_note_on(60, 1.0f, 0, 0)));
    CHECK(h.undo() == SetHistory::Outcome::waiting);
    CHECK(h.waiting());
    CHECK(r.transport().tempo_bpm == 140.0);
    CHECK(r.transport().launch_quantize == e::LaunchQuantize::immediate); // nothing half done
    CHECK(h.size() == 1);
    CHECK(h.undo() == SetHistory::Outcome::waiting); // pressed again: still the one
    // The audio thread empties the queue; the next frame lands it whole.
    (void)r.block();
    CHECK_FALSE(h.waiting());
    CHECK(h.size() == 0);
    CHECK(r.transport().tempo_bpm == 120.0);
    CHECK(r.transport().beats_per_bar == 4);
    CHECK(r.transport().launch_quantize == e::LaunchQuantize::bar);
    const auto landed = h.take_landed();
    REQUIRE(landed.has_value());
    CHECK(landed->label == "TEMPO AND METER");
    CHECK_FALSE(landed->redo);
    CHECK(r.violations.empty());
}

TEST_CASE("set history: undo and redo stop nothing that plays (issue 451)", "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    {
        SetHistory::NotAStep setup(h); // the sound the test plays (issue #457: tracks are steps)
        r.engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.3f, 480000), 60,
                                                        pun::test::instant_envelope()));
    }
    e::ClipContents contents;
    contents.beats = 4;
    e::ClipNote n;
    n.pitch = 60;
    n.length = contents.length_ticks();
    n.velocity = 127;
    contents.notes = {n};
    e::ClipId clip = e::no_clip;
    {
        SetHistory::NotAStep setup(h); // the rig's clip, not a step
        clip = r.engine.clip_store().create(contents);
    }
    REQUIRE(r.model.play());
    REQUIRE(r.engine.play_clip(0, clip));
    for (int i = 0; i < 30; ++i) {
        (void)r.block();
    }
    REQUIRE(r.engine.track_clip(0).playing == clip);
    REQUIRE(r.model.state().transport.playing);

    REQUIRE(r.model.set_master_level(-12.0f));
    r.clock += 1000.0;
    REQUIRE(r.model.set_tempo(100.0));
    REQUIRE(r.model.set_beats_per_bar(3));
    for (int i = 0; i < 30; ++i) {
        (void)r.block();
    }
    float peak = 0.0f;
    for (int round = 0; round < 2; ++round) {
        while (h.undo() == SetHistory::Outcome::done) {
            peak = r.block();
            CHECK(r.engine.track_clip(0).playing == clip);
        }
        while (h.redo() == SetHistory::Outcome::done) {
            peak = r.block();
            CHECK(r.engine.track_clip(0).playing == clip);
        }
    }
    for (int i = 0; i < 100; ++i) {
        peak = std::max(peak, r.block());
        REQUIRE(r.engine.track_clip(0).playing == clip);
    }
    CHECK(r.model.state().transport.playing);
    CHECK(peak > 0.01f);
    CHECK(r.violations.empty());
}

TEST_CASE("set history: the guard catches a change outside a step or outside its scope (issue 451)", "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    // The master changed behind the history's back.
    (void)r.engine.set_master_level_db(-4.0f);
    r.frame();
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].changes == e::set_change_master);
    CHECK_FALSE(r.violations[0].outside_scope);
    CHECK(h.violations() == 1);
    REQUIRE(h.last_violation().has_value());

    // The overlay too (the app's part).
    (void)r.overlay.toggle(0);
    r.frame();
    REQUIRE(r.violations.size() == 2);
    CHECK(r.violations[1].changes == u::set_change_spectrum);

    // The TRACKS row is a step now too (issue #458): the exemption list is
    // empty, a rename behind its back is caught.
    STATIC_CHECK(u::set_changes_not_yet_steps == 0u);
    r.row.rename(0, "LEAD");
    r.frame();
    REQUIRE(r.violations.size() == 3);
    CHECK(r.violations[2].changes == u::set_change_row);

    // Scenes are steps now (issue #460): a scene made behind its back is caught.
    (void)r.engine.create_scene();
    r.frame();
    REQUIRE(r.violations.size() == 4);
    CHECK(r.violations[3].changes == e::set_change_scenes);

    // Clips are steps now (issue #459): a clip made behind its back is caught.
    (void)r.engine.clip_store().create({});
    r.frame();
    REQUIRE(r.violations.size() == 5);
    CHECK(r.violations[4].changes == e::set_change_clips);

    // A transaction changing more than its scope says.
    {
        SetHistory::Transaction t(h, "TEMPO ONLY", UndoScope::of_transport());
        REQUIRE(r.model.set_tempo(110.0));
        (void)r.engine.set_master_level_db(-5.0f);
    }
    REQUIRE(r.violations.size() == 6);
    CHECK(r.violations[5].outside_scope);
    CHECK(r.violations[5].label == "TEMPO ONLY");
    CHECK(r.violations[5].changes == e::set_change_master);

    // Not armed before a set opens: nothing is caught.
    e::Engine engine(config());
    u::ViewModel model(engine, [&engine](const e::Command& c) { return engine.push_command(c); });
    std::size_t seen = 0;
    model.history().set_violation_handler([&seen](const SetHistory::Violation&) { ++seen; });
    CHECK_FALSE(model.history().armed());
    (void)engine.set_master_level_db(-4.0f);
    (void)model.update(10.0);
    CHECK(seen == 0);
}

TEST_CASE("set history: Ctrl+Z goes to the stack unless a part with its own undo changed since (issue 451)",
          "[ui][undo]")
{
    Rig r;
    auto& h = r.history();
    CHECK_FALSE(h.owns_undo()); // nothing to undo: the old routes
    REQUIRE(r.model.set_master_limit_on(false));
    CHECK(h.owns_undo());
    CHECK_FALSE(h.owns_redo());
    // A scene made by SCENES is a step since #460: the stack keeps Ctrl+Z.
    (void)r.model.create_scene();
    CHECK(h.owns_undo());
    // A channel change outside a step (played live; the channels part is off
    // the exemption list since #453) has no Ctrl+Z of its own: the stack
    // keeps it.
    REQUIRE(r.model.set_master_comp_on(true));
    CHECK(h.owns_undo());
    {
        SetHistory::NotAStep live(h);
        REQUIRE(r.engine.set_track_level(0, -2.0f));
    }
    CHECK(h.owns_undo());
    CHECK(h.undo() == SetHistory::Outcome::done);
    CHECK(h.owns_redo());
    (void)r.model.create_scene();
    CHECK_FALSE(h.owns_redo()); // a new step clears the redo side
    CHECK(r.violations.empty());
}

TEST_CASE("set history: merge keys", "[ui][undo]")
{
    CHECK(u::merge_key("master.level") != 0);
    CHECK(u::merge_key("master.level") == u::merge_key("master.level"));
    CHECK(u::merge_key("master.comp", 0) != u::merge_key("master.comp", 1));
    CHECK(u::merge_key("trackfx", 1, 2, 3) != u::merge_key("trackfx", 1, 3, 2));
    STATIC_REQUIRE(u::merge_key("tempo") == u::merge_key("tempo"));
}
