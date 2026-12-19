// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Set-wide UNDO, TRACK FX and the channel (issue #452, ADR 0477): every
// TRACK FX edit (add, replace, remove, duplicate, move, ON, Mix, a
// parameter, Rate MOD, BYPASS) and the channel's Level, Pan, VARI and COMP
// are steps, undone and redone; a drag and a CC sweep are one step; a run of
// moves folds; PASTE is one step with its assignments; MUTE / SOLO are never
// put back; one track's step leaves the others alone; nothing that plays
// stops; the guard sees nothing outside a step.

#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/ui/fx_clipboard.hpp>
#include <pun/ui/set_history.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace e = pun::engine;
namespace u = pun::ui;
using u::SetHistory;
using e::EffectType;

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
    [[nodiscard]] e::SetChannel channel(std::size_t t = 0) const { return engine.capture_channel(t); }
    [[nodiscard]] std::string label() { return std::string(history().undo_label()); }
};

} // namespace

TEST_CASE("set history: every TRACK FX and channel edit is a step, undone and redone (issue 452)",
          "[ui][undo][track_fx]")
{
    Rig r;
    auto& h = r.history();
    auto& m = r.model;
    struct Action {
        const char* label;
        std::function<bool()> run;
    };
    const std::vector<Action> actions{
        {"ADD REVERB T01 FX1", [&] { return m.set_track_fx(0, 0, EffectType::reverb); }},
        {"ADD DELAY T01 FX2", [&] { return m.set_track_fx(0, 1, EffectType::delay); }},
        {"REPLACE WITH TREMOLO T01 FX2", [&] { return m.set_track_fx(0, 1, EffectType::tremolo); }},
        {"T01 FX1 REVERB OFF", [&] { return m.set_track_fx_on(0, 0, false); }},
        {"T01 FX1 MIX", [&] { return m.set_track_fx_mix(0, 0, 0.3f); }},
        {"", [&] { return m.set_track_fx_param(0, 1, 0, 0.8f); }}, // TREMOLO's first parameter
        {"T01 FX2 RATE MOD M03", [&] { return m.set_track_fx_rate_source(0, 1, 2); }},
        {"DUPLICATE TREMOLO T01 FX2", [&] { return m.duplicate_track_fx(0, 1); }},
        {"MOVE REVERB T01 TO FX2", [&] { return m.move_track_fx(0, 0, +1); }},
        {"REMOVE TREMOLO T01 FX3", [&] { return m.remove_track_fx(0, 2); }},
        {"T01 TRACK FX BYPASS ON", [&] { return m.set_track_fx_bypass(0, true); }},
        {"T01 COMP ON", [&] { return m.set_track_comp_on(0, true); }},
        {"T01 COMP AUTO ON", [&] { return m.set_track_comp_auto(0, true); }},
        {"T01 COMP THRESHOLD", [&] { return m.set_track_comp_param(0, e::CompParam::threshold, -30.0f); }},
        {"T01 LEVEL", [&] { return m.set_track_level(0, -9.0f); }},
        {"T01 PAN", [&] { return m.set_track_pan(0, 0.4f); }},
        {"T01 VARI", [&] { return m.set_track_vari(0, 2.0f); }},
    };
    std::vector<e::SetChannel> states{r.channel()};
    for (const auto& a : actions) {
        INFO(a.label);
        r.clock += 1000.0; // each its own step
        const std::size_t steps = h.size();
        REQUIRE(a.run());
        CHECK(h.size() == steps + 1);
        if (std::string(a.label).empty()) {
            CHECK(r.label().rfind("T01 FX2 ", 0) == 0);
        } else {
            CHECK(r.label() == a.label);
        }
        REQUIRE_FALSE(r.channel() == states.back());
        states.push_back(r.channel());
    }
    // Undone, each back to the state before it; redone, each forward again.
    for (std::size_t i = actions.size(); i > 0; --i) {
        INFO(actions[i - 1].label);
        REQUIRE(h.undo() == SetHistory::Outcome::done);
        CHECK(r.channel() == states[i - 1]);
    }
    CHECK_FALSE(h.can_undo());
    for (std::size_t i = 1; i <= actions.size(); ++i) {
        INFO(actions[i - 1].label);
        REQUIRE(h.redo() == SetHistory::Outcome::done);
        CHECK(r.channel() == states[i]);
    }
    CHECK(r.violations.empty());
    // What shows follows: the TRACK FX view after an undo.
    REQUIRE(m.select_track(0));
    r.frame();
    REQUIRE(h.undo() == SetHistory::Outcome::done); // VARI
    REQUIRE(h.undo() == SetHistory::Outcome::done); // PAN
    REQUIRE(h.undo() == SetHistory::Outcome::done); // LEVEL
    CHECK(m.track_fx().channel.level_db == states[actions.size() - 3].level_db);
}

TEST_CASE("set history: a channel drag and a TRACK FX CC sweep are one step each (issue 452)", "[ui][undo][track_fx]")
{
    Rig r;
    auto& h = r.history();
    REQUIRE(r.model.set_track_fx(0, 0, EffectType::distortion));
    r.clock += 1000.0;
    const auto before = r.channel();
    // A Level drag: press to release.
    r.pointer = true;
    for (int i = 1; i <= 20; ++i) {
        REQUIRE(r.model.set_track_level(0, -0.5f * static_cast<float>(i)));
        r.clock += 50.0;
    }
    r.pointer = false;
    h.pointer_released();
    CHECK(h.size() == 2);
    CHECK(r.label() == "T01 LEVEL");
    // A CC sweep on the Mix: one step until 500 ms idle.
    for (int i = 1; i <= 10; ++i) {
        REQUIRE(r.model.set_track_fx_mix(0, 0, 0.05f * static_cast<float>(i)));
        r.clock += 100.0;
    }
    CHECK(h.size() == 3);
    CHECK(r.label() == "T01 FX1 MIX");
    r.clock += 600.0;
    REQUIRE(r.model.set_track_fx_mix(0, 0, 0.2f));
    CHECK(h.size() == 4);
    // Another track's Level, at once: its own step.
    REQUIRE(r.model.set_track_level(1, -3.0f));
    CHECK(h.size() == 5);
    CHECK(r.label() == "T02 LEVEL");
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.channel(1).level_db == 0.0f);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.channel() == before);
    CHECK(r.violations.empty());
}

TEST_CASE("set history: a run of moves folds into one step (issue 452)", "[ui][undo][track_fx]")
{
    Rig r;
    auto& h = r.history();
    REQUIRE(r.model.set_track_fx(0, 0, EffectType::reverb));
    REQUIRE(r.model.set_track_fx(0, 1, EffectType::delay));
    REQUIRE(r.model.set_track_fx_param(0, 0, 0, 0.7f));
    r.clock += 1000.0;
    const auto before = r.channel();
    const std::size_t steps = h.size();
    for (std::size_t s = 0; s < 5; ++s) {
        REQUIRE(r.model.move_track_fx(0, s, +1));
        r.clock += 200.0;
    }
    CHECK(h.size() == steps + 1);
    CHECK(r.label() == "MOVE REVERB T01 TO FX6");
    CHECK(r.engine.track_fx(0).slots[5].type == EffectType::reverb);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.channel() == before);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(r.engine.track_fx(0).slots[5].type == EffectType::reverb);
    CHECK(r.engine.track_fx(0).slots[5].params.values[0] == before.fx.slots[0].params[0]);
}

TEST_CASE("set history: PASTE is one step with its assignments (issue 452)", "[ui][undo][track_fx]")
{
    Rig r;
    auto& h = r.history();
    REQUIRE(r.model.set_track_fx(0, 0, EffectType::distortion));
    REQUIRE(r.model.set_track_fx(0, 2, EffectType::tremolo));
    REQUIRE(r.model.set_modulator(0, e::default_modulator_settings(e::ModType::lfo)));
    REQUIRE(r.model.set_modulator(1, e::default_modulator_settings(e::ModType::lfo)));
    const e::ModAssignment dist_mix{0, e::track_fx_address(0, 0, e::track_fx_mix_param), 0.0f, 0.25f, false};
    const e::ModAssignment trem{1, e::track_fx_address(0, 2, 0), 0.0f, -0.3f, false};
    REQUIRE(r.model.assign_modulation(dist_mix));
    REQUIRE(r.model.assign_modulation(trem));
    const auto clip = u::fx_copy<u::TrackFxClipOps>(r.model, 0, 0);
    REQUIRE(clip);
    r.clock += 1000.0;
    const auto channel_before = r.channel();
    const auto bank_before = r.engine.capture_modulators();
    const std::size_t steps = h.size();
    // Over TREMOLO: its assignment goes, DISTORTION's Mix one comes, aimed at slot 3.
    REQUIRE(u::fx_paste<u::TrackFxClipOps>(r.model, 0, 2, *clip));
    CHECK(h.size() == steps + 1);
    CHECK(r.label() == "PASTE DISTORTION T01 FX3");
    REQUIRE(h.top() != nullptr);
    CHECK(h.top()->scope.modulators);
    const auto channel_after = r.channel();
    const auto bank_after = r.engine.capture_modulators();
    REQUIRE_FALSE(bank_after == bank_before);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.channel() == channel_before);
    CHECK(r.engine.capture_modulators() == bank_before);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(r.channel() == channel_after);
    CHECK(r.engine.capture_modulators() == bank_after);
    CHECK(r.violations.empty());
}

TEST_CASE("set history: MUTE / SOLO in a channel step are never put back (issue 452)", "[ui][undo][track_fx]")
{
    Rig r;
    auto& h = r.history();
    r.pointer = true;
    REQUIRE(r.model.set_track_level(0, -3.0f));
    REQUIRE(r.model.set_track_mute(0, true)); // played live, mid-drag
    REQUIRE(r.model.set_track_level(0, -6.0f));
    r.pointer = false;
    h.pointer_released();
    REQUIRE(h.size() == 1);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.channel().level_db == 0.0f);
    CHECK(r.channel().mute);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(r.channel().level_db == -6.0f);
    CHECK(r.channel().mute);
    CHECK(r.violations.empty());
}

TEST_CASE("set history: undoing TRACK FX and the channel stops nothing that plays (issue 452)",
          "[ui][undo][track_fx]")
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
        SetHistory::NotAStep setup(r.history()); // the rig's clip, not a step
        clip = r.engine.clip_store().create(contents);
    }
    REQUIRE(r.model.play());
    REQUIRE(r.engine.play_clip(0, clip));
    for (int i = 0; i < 30; ++i) {
        (void)r.block();
    }
    REQUIRE(r.engine.track_clip(0).playing == clip);

    REQUIRE(r.model.set_track_fx(0, 0, EffectType::filter));
    r.clock += 1000.0;
    REQUIRE(r.model.set_track_level(0, -6.0f));
    r.clock += 1000.0;
    REQUIRE(r.model.set_track_comp_on(0, true));
    r.clock += 1000.0;
    REQUIRE(r.model.move_track_fx(0, 0, +1));
    for (int i = 0; i < 10; ++i) {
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

TEST_CASE("set history: a channel edit outside a step is caught once its part leaves the list (issue 452)",
          "[ui][undo][track_fx]")
{
    // The channels' bit left the exemption list with MIDI FX (#453): every
    // TRACK FX, MIDI FX and channel path makes a step (MUTE / SOLO are played
    // live), so none of them reaches the guard. Behind the history's back,
    // the change is caught, and counted as outside a step (the saved marker
    // sees it).
    Rig r;
    auto& h = r.history();
    const auto saved = h.mark();
    h.mark_saved(saved);
    REQUIRE(h.at_saved());
    REQUIRE(r.model.set_track_level(0, -3.0f));
    CHECK_FALSE(h.at_saved());
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    h.observe();
    CHECK(h.at_saved()); // back at the saved state: every change was the step's
    (void)r.engine.set_track_level(0, -5.0f);
    h.observe();
    CHECK_FALSE(h.at_saved());
    REQUIRE(r.violations.size() == 1); // no longer exempt (#453)
    CHECK(r.violations[0].changes == e::set_change_channels);
}
