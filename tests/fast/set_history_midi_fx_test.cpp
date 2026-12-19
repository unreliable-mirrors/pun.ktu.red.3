// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Set-wide UNDO, MIDI FX (issue #453, ADR 0477, 0485): every MIDI FX edit
// (add, replace, remove with its slots packed after it, duplicate, move, ON,
// a parameter, BYPASS, PASTE) is a step, undone and redone; a CC sweep is
// one step; a run of moves folds; PASTE is one step with its assignments;
// PRINT FX's effects OFF are the clip history's (its UNDO puts them back ON
// with the original), not a step yet (#459); the channels' part is off the
// exemption list; nothing that plays stops.

#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/midi_fx.hpp>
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
using e::MidiFxType;
using u::SetHistory;

namespace {

e::EngineConfig midi_fx_config()
{
    e::EngineConfig c = pun::test::manual_pitch_cache({}, 0);
    c.sound_shaper.background = false;
    c.key_analyzer.background = false;
    c.take_copier_background = false;
    return c;
}

struct MidiFxRig {
    e::Engine engine;
    u::ViewModel model;
    double clock = 1000.0;
    std::vector<SetHistory::Violation> violations;

    MidiFxRig()
        : engine(midi_fx_config()), model(engine, [this](const e::Command& c) { return engine.push_command(c); })
    {
        engine.prepare(48000.0, 512);
        auto& h = history();
        h.set_clock([this] { return clock; });
        h.set_pointer_probe([] { return false; });
        h.set_violation_handler([this](const SetHistory::Violation& v) { violations.push_back(v); });
        h.opened();
    }
    SetHistory& history() { return model.history(); }
    float block()
    {
        std::vector<float> left(512), right(512);
        float* outputs[] = {left.data(), right.data()};
        engine.render(outputs, 2, 512);
        clock += 20.0; // the view model reads the engine's events
        (void)model.update(clock);
        float peak = 0.0f;
        for (const float v : left) {
            peak = std::max(peak, std::abs(v));
        }
        return peak;
    }
    [[nodiscard]] e::SetChannel channel(std::size_t t = 0) const { return engine.capture_channel(t); }
    [[nodiscard]] e::MidiFxChainStatus mfx(std::size_t t = 0) const { return engine.track_midi_fx(t); }
    [[nodiscard]] std::string label() { return std::string(history().undo_label()); }
};

e::ClipContents chord_riff()
{
    e::ClipContents c;
    c.name = "RIFF";
    c.beats = 4;
    for (const std::uint8_t p : {std::uint8_t{60}, std::uint8_t{64}, std::uint8_t{67}}) {
        e::ClipNote n;
        n.pitch = p;
        n.start = 0;
        n.length = 4 * e::ticks_per_beat;
        n.velocity = 127;
        c.notes.push_back(n);
    }
    return c;
}

} // namespace

TEST_CASE("set history: every MIDI FX edit is a step, undone and redone (issue 453)", "[ui][undo][midi_fx]")
{
    MidiFxRig r;
    auto& h = r.history();
    auto& m = r.model;
    struct Action {
        const char* label;
        std::function<bool()> run;
    };
    const std::vector<Action> actions{
        {"ADD ARP T01 MFX1", [&] { return m.add_midi_fx(0, MidiFxType::arp).has_value(); }},
        {"ADD CHORD T01 MFX2", [&] { return m.add_midi_fx(0, MidiFxType::chord).has_value(); }},
        {"ADD GLIDE T01 MFX3", [&] { return m.add_midi_fx(0, MidiFxType::glide).has_value(); }},
        {"REPLACE WITH OFFSET T01 MFX2", [&] { return m.replace_midi_fx(0, 1, MidiFxType::offset); }},
        {"T01 MFX1 ARP OFF", [&] { return m.set_midi_fx_on(0, 0, false); }},
        {"T01 MFX1 GATE", [&] { return m.set_midi_fx_param(0, 0, e::ArpMidiEffect::gate, 0.3f); }},
        {"DUPLICATE ARP T01 MFX1", [&] { return m.duplicate_midi_fx(0, 0); }},
        {"MOVE OFFSET T01 TO MFX4", [&] { return m.move_midi_fx(0, 2, +1); }},
        {"REMOVE ARP T01 MFX1", [&] { return m.remove_midi_fx(0, 0); }}, // the others pack left
        {"T01 MIDI FX BYPASS ON", [&] { return m.set_midi_fx_bypass(0, true); }},
    };
    std::vector<e::SetChannel> states{r.channel()};
    for (const auto& a : actions) {
        INFO(a.label);
        r.clock += 1000.0; // each its own step
        const std::size_t steps = h.size();
        REQUIRE(a.run());
        CHECK(h.size() == steps + 1);
        CHECK(r.label() == a.label);
        REQUIRE_FALSE(r.channel() == states.back());
        states.push_back(r.channel());
    }
    // The remove packed the chain: ARP (the copy), GLIDE, OFFSET.
    CHECK(r.mfx().slots[0].type == MidiFxType::arp);
    CHECK(r.mfx().slots[1].type == MidiFxType::glide);
    CHECK(r.mfx().slots[2].type == MidiFxType::offset);
    CHECK(r.mfx().slots[3].type == MidiFxType::none);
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
    // What shows follows: the MIDI FX view after an undo.
    REQUIRE(m.select_track(0));
    (void)r.block();
    REQUIRE(h.undo() == SetHistory::Outcome::done); // BYPASS
    REQUIRE(h.undo() == SetHistory::Outcome::done); // REMOVE
    (void)r.block();
    CHECK_FALSE(m.midi_fx().chain.bypass);
    CHECK(m.midi_fx().chain.slots[3].type == MidiFxType::offset);
}

TEST_CASE("set history: a MIDI FX remove and its packing are one step with its slots' settings (issue 453)",
          "[ui][undo][midi_fx]")
{
    MidiFxRig r;
    auto& h = r.history();
    REQUIRE(r.model.add_midi_fx(0, MidiFxType::chord));
    REQUIRE(r.model.add_midi_fx(0, MidiFxType::arp));
    REQUIRE(r.model.add_midi_fx(0, MidiFxType::offset));
    REQUIRE(r.model.set_midi_fx_param(0, 1, e::ArpMidiEffect::gate, 0.8f));
    REQUIRE(r.model.set_midi_fx_param(0, 2, e::OffsetMidiEffect::offset, 5.0f));
    REQUIRE(r.model.set_midi_fx_on(0, 2, false));
    r.clock += 1000.0;
    const auto before = r.channel();
    const std::size_t steps = h.size();
    REQUIRE(r.model.remove_midi_fx(0, 0));
    CHECK(h.size() == steps + 1);
    CHECK(r.label() == "REMOVE CHORD T01 MFX1");
    CHECK(r.mfx().slots[0].type == MidiFxType::arp);
    CHECK(r.mfx().slots[1].type == MidiFxType::offset);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.channel() == before);
    CHECK(r.mfx().slots[1].params.values[e::ArpMidiEffect::gate] == 0.8f);
    CHECK(r.mfx().slots[2].params.values[e::OffsetMidiEffect::offset] == 5.0f);
    CHECK_FALSE(r.mfx().slots[2].on);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(r.mfx().slots[0].type == MidiFxType::arp);
    CHECK(r.mfx().slots[1].type == MidiFxType::offset);
    CHECK(r.mfx().slots[2].type == MidiFxType::none);
    CHECK(r.violations.empty());
}

TEST_CASE("set history: a MIDI FX CC sweep is one step, a run of moves folds (issue 453)", "[ui][undo][midi_fx]")
{
    MidiFxRig r;
    auto& h = r.history();
    REQUIRE(r.model.add_midi_fx(0, MidiFxType::arp));
    REQUIRE(r.model.add_midi_fx(0, MidiFxType::chord));
    REQUIRE(r.model.add_midi_fx(0, MidiFxType::offset));
    r.clock += 1000.0;
    const auto before = r.channel();
    // A CC sweep on the ARP's Gate (not ending at its 0.5): one step until
    // 500 ms idle.
    for (int i = 1; i <= 10; ++i) {
        REQUIRE(r.model.set_midi_fx_param(0, 0, e::ArpMidiEffect::gate, 0.04f * static_cast<float>(i)));
        r.clock += 100.0;
    }
    CHECK(h.size() == 4);
    CHECK(r.label() == "T01 MFX1 GATE");
    r.clock += 600.0;
    REQUIRE(r.model.set_midi_fx_param(0, 0, e::ArpMidiEffect::gate, 0.2f));
    CHECK(h.size() == 5);
    // A run of moves of the ARP to the end: one step, its label the last place.
    r.clock += 1000.0;
    REQUIRE(r.model.move_midi_fx(0, 0, +1));
    r.clock += 200.0;
    REQUIRE(r.model.move_midi_fx(0, 1, +1));
    CHECK(h.size() == 6);
    CHECK(r.label() == "MOVE ARP T01 TO MFX3");
    CHECK(r.mfx().slots[2].type == MidiFxType::arp);
    // Not into the empty slot at the end: refused, no step.
    CHECK_FALSE(r.model.move_midi_fx(0, 2, +1));
    CHECK(h.size() == 6);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.mfx().slots[0].type == MidiFxType::arp);
    CHECK(r.mfx().slots[0].params.values[e::ArpMidiEffect::gate] == 0.2f);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.channel() == before);
    CHECK(r.violations.empty());
}

TEST_CASE("set history: a MIDI FX PASTE is one step with its assignments (issue 453)", "[ui][undo][midi_fx]")
{
    MidiFxRig r;
    auto& h = r.history();
    REQUIRE(r.model.add_midi_fx(0, MidiFxType::arp));
    REQUIRE(r.model.add_midi_fx(0, MidiFxType::chord));
    REQUIRE(r.model.set_modulator(0, e::default_modulator_settings(e::ModType::lfo)));
    REQUIRE(r.model.set_modulator(1, e::default_modulator_settings(e::ModType::lfo)));
    const e::ModAssignment arp_gate{0, e::midi_fx_address(0, 0, e::ArpMidiEffect::gate), 0.0f, 0.25f, false};
    const e::ModAssignment strum{1, e::midi_fx_address(0, 1, e::ChorderMidiEffect::strum), 0.0f, 0.5f, false};
    REQUIRE(r.model.assign_modulation(arp_gate));
    REQUIRE(r.model.assign_modulation(strum));
    const auto clip = u::fx_copy<u::MidiFxClipOps>(r.model, 0, 0);
    REQUIRE(clip);
    r.clock += 1000.0;
    const auto channel_before = r.channel();
    const auto bank_before = r.engine.capture_modulators();
    const std::size_t steps = h.size();
    // Over the CHORD: its assignment goes, the ARP's Gate one comes, aimed at slot 2.
    REQUIRE(u::fx_paste<u::MidiFxClipOps>(r.model, 0, 1, *clip));
    CHECK(h.size() == steps + 1);
    CHECK(r.label() == "PASTE ARP T01 MFX2");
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
    // Into the empty slot at the chain's end (an add inside the paste): one step.
    r.clock += 1000.0;
    REQUIRE(u::fx_paste<u::MidiFxClipOps>(r.model, 0, 2, *clip));
    CHECK(h.size() == steps + 2);
    CHECK(r.label() == "PASTE ARP T01 MFX3");
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.mfx().slots[2].type == MidiFxType::none);
    CHECK(r.violations.empty());
}

TEST_CASE("set history: PRINT FX is one step of the set's, the clip and the effects together (issue 453, 459)",
          "[ui][undo][midi_fx][print-fx]")
{
    MidiFxRig r;
    auto& h = r.history();
    auto& m = r.model;
    REQUIRE(m.add_midi_fx(0, MidiFxType::arp));
    const auto original = m.add_clip(chord_riff());
    REQUIRE(original != e::no_clip);
    for (int i = 0; i < 4; ++i) {
        (void)r.block();
    }
    REQUIRE(m.clip_bar().clip == original);
    const std::size_t steps = h.size();
    // Stopped: the print lands at once, the ARP goes OFF; one step.
    const auto printed = m.print_midi_fx();
    REQUIRE(printed);
    for (int i = 0; i < 4; ++i) {
        (void)r.block();
    }
    CHECK_FALSE(r.mfx().slots[0].on);
    CHECK(m.clip_bar().clip == printed.printed);
    CHECK(h.size() == steps + 1);
    CHECK(r.label().starts_with("PRINT FX "));
    CHECK(r.violations.empty());
    // UNDO: the original back and the ARP ON, together.
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    for (int i = 0; i < 4; ++i) {
        (void)r.block();
    }
    CHECK(m.clip_bar().clip == original);
    CHECK(r.mfx().slots[0].on);
    // REDO: the print back under its id, the ARP OFF.
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    for (int i = 0; i < 4; ++i) {
        (void)r.block();
    }
    CHECK(m.clip_bar().clip == printed.printed);
    CHECK_FALSE(r.mfx().slots[0].on);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    for (int i = 0; i < 4; ++i) {
        (void)r.block();
    }
    CHECK(r.mfx().slots[0].on);
    CHECK(r.engine.clip_store().get(printed.printed) == nullptr); // the print went
    CHECK(r.violations.empty());
    // The set's UNDO goes on: the RECENT load, then the ADD.
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.mfx().slots[0].type == MidiFxType::none);
    CHECK(r.violations.empty());
}

TEST_CASE("set history: PRINT FX of a clip that plays lands at its loop start; its undo puts the effects back ON "
          "(issue 459)",
          "[ui][undo][midi_fx][print-fx]")
{
    MidiFxRig r;
    auto& h = r.history();
    auto& m = r.model;
    REQUIRE(m.add_midi_fx(0, MidiFxType::arp));
    REQUIRE(m.play());
    const auto original = m.add_clip(chord_riff());
    REQUIRE(original != e::no_clip);
    for (int i = 0; i < 20; ++i) {
        (void)r.block();
    }
    REQUIRE(r.engine.track_clip(0).playing == original);
    for (const bool before_it_lands : {true, false}) {
        CAPTURE(before_it_lands);
        const auto printed = m.print_midi_fx();
        REQUIRE(printed);
        CHECK(r.mfx().slots[0].on); // until the loop start
        const int blocks = before_it_lands ? 2 : 400; // a 4-beat loop: 188 blocks
        for (int i = 0; i < blocks; ++i) {
            (void)r.block();
        }
        CHECK(r.mfx().slots[0].on != !before_it_lands);
        REQUIRE(h.undo() == SetHistory::Outcome::done);
        for (int i = 0; i < 400; ++i) {
            (void)r.block();
            REQUIRE(r.engine.track_clip(0).playing != e::no_clip); // nothing stops
        }
        CHECK(r.engine.track_clip(0).playing == original);
        CHECK(r.mfx().slots[0].on);
        CHECK(r.engine.clip_store().get(printed.printed) == nullptr);
    }
    CHECK(r.violations.empty());
}

TEST_CASE("set history: undoing MIDI FX stops nothing that plays (issue 453)", "[ui][undo][midi_fx]")
{
    MidiFxRig r;
    auto& h = r.history();
    {
        SetHistory::NotAStep setup(h); // the sound the test plays (issue #457: tracks are steps)
        r.engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.3f, 480000), 60,
                                                        pun::test::instant_envelope()));
    }
    e::ClipId clip = e::no_clip;
    {
        SetHistory::NotAStep setup(r.history()); // the rig's clip, not a step
        clip = r.engine.clip_store().create(chord_riff());
    }
    REQUIRE(r.model.play());
    REQUIRE(r.engine.play_clip(0, clip));
    for (int i = 0; i < 30; ++i) {
        (void)r.block();
    }
    REQUIRE(r.engine.track_clip(0).playing == clip);

    REQUIRE(r.model.add_midi_fx(0, MidiFxType::offset));
    r.clock += 1000.0;
    REQUIRE(r.model.set_midi_fx_param(0, 0, e::OffsetMidiEffect::offset, 7.0f));
    r.clock += 1000.0;
    REQUIRE(r.model.add_midi_fx(0, MidiFxType::chord));
    r.clock += 1000.0;
    REQUIRE(r.model.move_midi_fx(0, 0, +1));
    r.clock += 1000.0;
    REQUIRE(r.model.set_midi_fx_bypass(0, true));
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

TEST_CASE("set history: the channels part is off the exemption list (issue 453)", "[ui][undo][midi_fx]")
{
    CHECK((u::set_changes_not_yet_steps & e::set_change_channels) == 0u);
    MidiFxRig r;
    // MIDI FX behind the history's back: caught.
    (void)r.engine.set_track_midi_fx(0, 0, MidiFxType::arp);
    r.history().observe();
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].changes == e::set_change_channels);
    // MUTE / SOLO are played live: not caught. FROM SET's whole channel is
    // a step since its issue (#461): one step, undone whole.
    REQUIRE(r.model.set_track_mute(0, true));
    REQUIRE(r.model.set_track_solo(1, true));
    const e::SetChannel was = r.channel(2);
    e::SetChannel ch = was;
    ch.level_db = -6.0f;
    ch.midi_fx.slots[0].type = MidiFxType::chord;
    const auto steps = r.history().size();
    REQUIRE(r.model.apply_track_channel(2, ch));
    r.history().observe();
    CHECK(r.violations.size() == 1);
    CHECK(r.history().size() == steps + 1);
    CHECK(r.history().undo_label() == "CHANNEL 03");
    REQUIRE(r.history().undo() == u::SetHistory::Outcome::done);
    CHECK(r.channel(2).level_db == was.level_db);
    CHECK(r.channel(2).midi_fx == was.midi_fx);
}
