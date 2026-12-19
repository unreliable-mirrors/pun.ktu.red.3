// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Set-wide UNDO: the keymap editor (issue #457, ADR 0477, 0482): every edit
// the editor makes is a step of the track's instrument, named by the edit
// ("KEYMAP GAIN 01 A"): a knob (a CC sweep one step), LOOP, VARISPEED, SET
// ROOT by the next key played (a step when it lands), SPLIT KEY, MERGE,
// DELETE, REPLACE and ADD AS RR (steps when the file lands) and SHAPE's
// shared row ("CUTOFF 01"). Each is undone and redone through the set's
// stack, the editor following; nothing playing stops; no change to a track's
// instrument outside a step (the tracks part is off the exemption list).

#include "KeymapEditor.h"

#include "support/temp_path.hpp"
#include "support/test_samples.hpp"
#include "support/wav_file.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/ui/keymap_edit.hpp>
#include <pun/ui/set_history.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace e = pun::engine;
namespace u = pun::ui;
using pun::app::KeymapEditorComponent;
using u::KeymapCtl;
using u::SetHistory;

namespace {

constexpr double rate = 48000.0;

e::EngineConfig config()
{
    e::EngineConfig c = pun::test::manual_pitch_cache({}, 0);
    c.sound_shaper.background = false;
    c.key_analyzer.background = false;
    c.take_copier_background = false;
    return c;
}

// A VARISPEED zone of 10 s of DC (it plays without pitch-cache copies).
e::KeymapZone key_zone(int lo, int hi, int root)
{
    e::KeymapZone z;
    z.sample = pun::test::dc_sample(0.3f, 480000);
    z.key_lo = static_cast<std::uint8_t>(lo);
    z.key_hi = static_cast<std::uint8_t>(hi);
    z.root_key = static_cast<std::uint8_t>(root);
    z.varispeed = true;
    return z;
}

// Three zones side by side, C3 up.
e::SamplerZone keymap_sound()
{
    e::SamplerZone z;
    z.keymap = e::Keymap::make({key_zone(48, 59, 54), key_zone(60, 71, 66), key_zone(72, 83, 78)});
    z.amp = pun::test::instant_envelope();
    return z;
}

// The editor open on track 1's keymap, the set as opened (its keymap no step).
struct Rig {
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    u::ViewModel model;
    KeymapEditorComponent editor;
    double clock = 1000.0;
    std::vector<SetHistory::Violation> violations;
    std::vector<std::string> messages;

    Rig()
        : engine(config()), model(engine, [this](const e::Command& c) { return engine.push_command(c); }),
          editor(model)
    {
        engine.prepare(rate, 512);
        auto& h = history();
        h.set_clock([this] { return clock; });
        h.set_pointer_probe([] { return false; });
        h.set_violation_handler([this](const SetHistory::Violation& v) { violations.push_back(v); });
        REQUIRE(model.publish_zone(0, keymap_sound()));
        frame();
        h.opened();
        editor.post_message = [this](const juce::String& t, u::MessageKind) { messages.push_back(t.toStdString()); };
        editor.setBounds(0, 0, 1440, 652);
        REQUIRE(editor.open(0));
        frame();
    }
    SetHistory& history() { return model.history(); }
    [[nodiscard]] std::string label() { return std::string(history().undo_label()); }
    void frame(double ms = 20.0)
    {
        clock += ms;
        const auto dirty = model.update(clock);
        editor.tick(dirty, clock);
    }
    // A learned control: a press (a tap, a toggle), or a CC's value.
    void press(const std::string& name)
    {
        e::AppAction a;
        a.name = name;
        a.pressed = true;
        editor.perform(a);
        frame();
    }
    void turn(const std::string& name, float value)
    {
        e::AppAction a;
        a.name = name;
        a.value = value;
        a.continuous = true;
        editor.perform(a);
        frame();
    }
    [[nodiscard]] std::vector<e::KeymapZone> zones() const
    {
        const auto z = engine.track_zone(0);
        REQUIRE(z);
        const auto* k = e::keymap_of(*z, e::SoundSlot::a);
        REQUIRE(k != nullptr);
        return {k->zones().begin(), k->zones().end()};
    }
    [[nodiscard]] double cutoff() const { return engine.track_zone(0).value().filter.cutoff_hz; }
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
};

std::filesystem::path write_tone(float value)
{
    const auto path = pun::test::unique_temp_path("keymap_undo", ".wav");
    pun::test::AudioBuffer b(rate, 1, 4800);
    std::fill(b.channels[0].begin(), b.channels[0].end(), value);
    pun::test::write_wav(path, b);
    return path;
}

// What a step left: the keymap's zones and the shared row's cutoff.
struct State {
    std::string label;
    std::vector<e::KeymapZone> zones;
    double cutoff = 0.0;
};

} // namespace

TEST_CASE("keymap undo: every keymap edit is a step of the set's UNDO, undone and redone (issue 457)",
          "[ui][undo][keymap]")
{
    Rig r;
    auto& h = r.history();
    REQUIRE(h.size() == 0);
    std::vector<State> states{{"", r.zones(), r.cutoff()}};
    const auto took = [&](const std::string& label) {
        INFO(label);
        CHECK(r.label() == label);
        CHECK(h.size() == states.size());
        const bool same = r.zones() == states.back().zones && r.cutoff() == states.back().cutoff;
        CHECK_FALSE(same);
        CHECK(r.editor.zones() == r.zones()); // the editor shows what the engine plays
        states.push_back({label, r.zones(), r.cutoff()});
        r.clock += 1000.0; // the next edit is a step of its own
    };

    // A knob: a CC sweep is one step.
    for (int i = 1; i <= 8; ++i) {
        r.turn("keymap_gain", 0.5f + 0.04f * static_cast<float>(i));
    }
    took("KEYMAP GAIN 01 A");
    // A choice and a toggle.
    r.press("keymap_loop");
    took("KEYMAP LOOP 01 A");
    r.press("keymap_varispeed");
    took("KEYMAP VARISPEED 01 A");
    // SET ROOT: armed, then the next key played; a step when it lands.
    r.press("keymap_set_root");
    CHECK(h.size() == states.size() - 1); // armed: no step yet
    u::KeysView keys;
    u::KeyChip chip;
    chip.note = 50;
    keys.chips.push_back(chip);
    keys.velocity = 100;
    r.editor.set_keys(keys);
    r.frame();
    CHECK(r.zones()[0].root_key == 50);
    took("KEYMAP SET ROOT 01 A");
    r.editor.set_keys({});
    // SPLIT KEY, MERGE ▶, DELETE (two taps).
    r.press("keymap_split_key");
    CHECK(r.zones().size() == 4);
    took("KEYMAP SPLIT KEY 01 A");
    r.press("keymap_merge");
    CHECK(r.zones().size() == 3);
    took("KEYMAP MERGE 01 A");
    r.editor.select(2);
    r.press("keymap_delete");
    CHECK(h.size() == states.size() - 1); // armed: no step yet
    r.press("keymap_delete");
    CHECK(r.zones().size() == 2);
    took("KEYMAP DELETE 01 A");
    // REPLACE: a step when the file lands.
    r.editor.select(0);
    const auto replacing = write_tone(0.25f);
    r.editor.choose_sample = [&](std::function<void(std::filesystem::path)> chosen) { chosen(replacing); };
    r.press("keymap_replace");
    r.editor.finish_load();
    r.frame();
    CHECK(r.zones()[0].sample != states.back().zones[0].sample);
    took("KEYMAP REPLACE 01 A");
    // ADD AS RR: a file dropped onto a zone, then the question's answer.
    const auto t = u::tile_of_zone(r.editor.tiles(), 1);
    REQUIRE(t);
    r.editor.drop_file(write_tone(0.2f), r.editor.tile_bounds(*t).getCentre());
    REQUIRE(r.editor.asking_drop());
    r.editor.answer_drop(KeymapEditorComponent::DropAnswer::round_robin);
    r.editor.finish_load();
    r.frame();
    CHECK(r.zones().size() == 3);
    took("KEYMAP ADD AS RR 01 A");
    // SHAPE's shared row: named as SHAPE names it.
    {
        auto z = r.engine.track_zone(0).value();
        z.filter.type = e::FilterType::low_pass;
        z.filter.cutoff_hz = 1200.0;
        REQUIRE(r.editor.shared().on_edit);
        r.editor.shared().on_edit(z, u::shape_undo_tag(u::ShapeCtl::cutoff, 0, e::SoundSlot::a));
        r.frame();
    }
    took("CUTOFF 01");

    // Undone one by one, back to the keymap as opened; the editor follows.
    for (std::size_t i = states.size() - 1; i > 0; --i) {
        INFO(states[i].label);
        CHECK(h.undo() == SetHistory::Outcome::done);
        r.frame();
        CHECK(r.zones() == states[i - 1].zones);
        CHECK(r.cutoff() == states[i - 1].cutoff);
        CHECK(r.editor.zones() == states[i - 1].zones);
    }
    CHECK_FALSE(h.can_undo());
    // And redone.
    for (std::size_t i = 1; i < states.size(); ++i) {
        INFO(states[i].label);
        CHECK(h.redo() == SetHistory::Outcome::done);
        r.frame();
        CHECK(r.zones() == states[i].zones);
        CHECK(r.cutoff() == states[i].cutoff);
        CHECK(r.editor.zones() == states[i].zones);
    }
    CHECK_FALSE(h.can_redo());
    // An edit after an undo goes on from what the editor shows.
    CHECK(h.undo() == SetHistory::Outcome::done);
    r.frame();
    r.clock += 1000.0;
    r.turn("keymap_pan", 0.9f);
    CHECK(r.label() == "KEYMAP PAN 01 A");
    CHECK(r.zones()[r.editor.selected()].pan > 0.5);
    CHECK(r.cutoff() == states[states.size() - 2].cutoff);
    CHECK(r.violations.empty());
}

TEST_CASE("keymap undo: no change to a track's instrument outside a step; the keymap's UNDO is gone (issue 457)",
          "[ui][undo][keymap]")
{
    CHECK((u::set_changes_not_yet_steps & e::set_change_tracks) == 0u);
    Rig r;
    // The editor's edits: steps, no violation.
    r.turn("keymap_fine", 0.8f);
    r.press("keymap_loop");
    r.editor.close();
    r.frame();
    CHECK(r.history().size() == 2);
    CHECK(r.violations.empty());
    // A mapping that names the old keymap UNDO no longer resolves.
    CHECK_FALSE(u::parse_keymap_action("keymap_undo"));
    // The engine's track changed behind the stack: the guard sees it.
    auto snapshot = std::make_unique<e::ProjectSnapshot>();
    snapshot->zone = keymap_sound();
    r.engine.publish(0, std::move(snapshot));
    r.frame();
    REQUIRE_FALSE(r.violations.empty());
    CHECK((r.violations.back().changes & e::set_change_tracks) != 0u);
    CHECK_FALSE(r.violations.back().outside_scope);
}

TEST_CASE("keymap undo: undo and redo of keymap steps stop nothing that plays (issue 457)", "[ui][undo][keymap]")
{
    Rig r;
    auto& h = r.history();
    e::ClipContents contents;
    contents.beats = 4;
    e::ClipNote n;
    n.pitch = 64;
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
    r.turn("keymap_gain", 0.6f);
    r.clock += 1000.0;
    r.press("keymap_loop");
    r.clock += 1000.0;
    r.press("keymap_split_key");
    REQUIRE(h.size() == 3);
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
    for (int i = 0; i < 30; ++i) {
        peak = std::max(peak, r.block());
        REQUIRE(r.engine.track_clip(0).playing == clip);
    }
    CHECK(r.model.state().transport.playing);
    CHECK(peak > 0.01f);
    CHECK(r.violations.empty());
}
