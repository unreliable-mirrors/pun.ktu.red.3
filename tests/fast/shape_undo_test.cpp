// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Set-wide UNDO: SHAPE (issue #455, ADR 0477): the tracks scope (a track's
// instrument, Engine::capture_track / restore_track) through the view
// model. A SHAPE knob, a handle, slice and warp markers, OSC replacing a
// sample, the root by hand (- / +, Fine, back to the detected root) and SET
// ROOT by the next note (a step when it lands) are steps, undone and redone;
// a drag or a CC sweep is one step, a drag back to where it started none;
// labels ("CUTOFF 01", "START 01 A"); an undo puts back only the fields its
// step changed; the bytes a replaced sample keeps alive; nothing playing
// stops; no change outside a step; the restore under the audio-thread guard.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/ui/set_history.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/slice_edit.hpp>
#include <pun/ui/view_model.hpp>
#include <pun/ui/warp_edit.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <vector>

namespace e = pun::engine;
namespace u = pun::ui;
using e::SoundSlot;
using u::SetHistory;
using u::ShapeCtl;
using u::UndoScope;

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

// A shaped sound: 4 s of A3 (220 Hz, note 57), S 0.5 s, E 3.5 s.
e::SamplerZone shaped_zone()
{
    e::SamplerZone z;
    z.source = pun::test::sine_sample(220.0, rate, 4.0, 0.5);
    z.sample = z.source;
    z.shape.start = 24000;
    z.shape.end = 168000;
    z.amp = pun::test::instant_envelope();
    return z;
}

struct Rig {
    e::Engine engine;
    u::ViewModel model;
    double clock = 1000.0;
    bool pointer = false;
    std::vector<SetHistory::Violation> violations;

    explicit Rig(const e::SamplerZone& zone = shaped_zone(), e::EngineConfig c = config())
        : engine(c), model(engine, [this](const e::Command& cmd) { return engine.push_command(cmd); })
    {
        engine.prepare(rate, 512);
        auto& h = history();
        h.set_clock([this] { return clock; });
        h.set_pointer_probe([this] { return pointer; });
        h.set_violation_handler([this](const SetHistory::Violation& v) { violations.push_back(v); });
        REQUIRE(model.publish_zone(0, zone));
        while (engine.render_shape_next()) {
        }
        while (engine.analyze_key_next()) {
        }
        frame();
        h.opened(); // the set as opened: its sound is no step
    }
    SetHistory& history() { return model.history(); }
    [[nodiscard]] e::SamplerZone zone() const { return model.track_zone(0).value(); }
    [[nodiscard]] std::string label() { return std::string(history().undo_label()); }
    // An edit as SHAPE publishes it (ShapeComponent::publish_pending): the
    // zone changed, in a transaction of the track's instrument named by `tag`.
    bool edit(const u::UndoTag& tag, const std::function<void(e::SamplerZone&)>& change)
    {
        auto z = zone();
        change(z);
        SetHistory::Transaction step(history(), tag.label, UndoScope::of_track(0), tag.merge);
        return model.publish_zone(0, z);
    }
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
};

u::UndoTag tag_of(ShapeCtl ctl, SoundSlot slot = SoundSlot::a) { return u::shape_undo_tag(ctl, 0, slot); }

} // namespace

TEST_CASE("shape undo: labels and merge keys of SHAPE's controls and handles (issue 455)", "[ui][undo][shape]")
{
    CHECK(u::shape_undo_tag(ShapeCtl::cutoff, 1, SoundSlot::a).label == "CUTOFF 02");
    CHECK(u::shape_undo_tag(ShapeCtl::attack, 0, SoundSlot::a).label == "AMP ATTACK 01");
    CHECK(u::shape_undo_tag(ShapeCtl::filter_attack, 0, SoundSlot::a).label == "FILTER ATTACK 01");
    CHECK(u::shape_undo_tag(ShapeCtl::crossfade, 9, SoundSlot::b).label == "CROSSFADE 10 B");
    CHECK(u::shape_undo_tag(ShapeCtl::direction, 0, SoundSlot::a).label == "DIRECTION 01 A");
    CHECK(u::shape_undo_tag(ShapeCtl::b_offset, 0, SoundSlot::a).label == "B OFFSET 01");
    // Knobs merge per track, sound and control; choices and ON squares never.
    CHECK(u::shape_undo_tag(ShapeCtl::cutoff, 0, SoundSlot::a).merge != 0);
    CHECK(u::shape_undo_tag(ShapeCtl::cutoff, 0, SoundSlot::a).merge !=
          u::shape_undo_tag(ShapeCtl::cutoff, 1, SoundSlot::a).merge);
    CHECK(u::shape_undo_tag(ShapeCtl::cutoff, 0, SoundSlot::a).merge !=
          u::shape_undo_tag(ShapeCtl::reso, 0, SoundSlot::a).merge);
    CHECK(u::shape_undo_tag(ShapeCtl::crossfade, 0, SoundSlot::a).merge !=
          u::shape_undo_tag(ShapeCtl::crossfade, 0, SoundSlot::b).merge);
    CHECK(u::shape_undo_tag(ShapeCtl::filter_type, 0, SoundSlot::a).merge == 0);
    CHECK(u::shape_undo_tag(ShapeCtl::loop_on, 0, SoundSlot::a).merge == 0);
    CHECK(u::shape_handle_undo_tag(u::Handle::start, 0, SoundSlot::a).label == "START 01 A");
    CHECK(u::shape_handle_undo_tag(u::Handle::loop_end, 2, SoundSlot::b).label == "LOOP END 03 B");
    CHECK(u::shape_handle_undo_tag(u::Handle::attack, 0, SoundSlot::a).label == "ATTACK 01");
    CHECK(u::shape_handle_undo_tag(u::Handle::start, 0, SoundSlot::a).merge !=
          u::shape_handle_undo_tag(u::Handle::end, 0, SoundSlot::a).merge);
}

TEST_CASE("shape undo: a SHAPE knob, a choice and a handle are steps, undone and redone (issue 455)",
          "[ui][undo][shape]")
{
    Rig r;
    auto& h = r.history();
    const auto start = r.zone();
    REQUIRE(h.size() == 0);

    REQUIRE(r.edit(tag_of(ShapeCtl::cutoff), [](e::SamplerZone& z) { z.filter.cutoff_hz = 800.0; }));
    CHECK(h.size() == 1);
    CHECK(r.label() == "CUTOFF 01");
    REQUIRE(r.edit(tag_of(ShapeCtl::direction), [](e::SamplerZone& z) { z.direction = e::PlayDirection::reverse; }));
    CHECK(r.label() == "DIRECTION 01 A");
    REQUIRE(r.edit(u::shape_handle_undo_tag(u::Handle::start, 0, SoundSlot::a),
                   [](e::SamplerZone& z) { z.shape.start = 48000; }));
    CHECK(r.label() == "START 01 A");
    CHECK(h.size() == 3);
    CHECK(r.zone().shape.start == 48000);

    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.zone().shape.start == start.shape.start);
    CHECK(r.zone().direction == e::PlayDirection::reverse);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.zone().direction == start.direction);
    CHECK(r.zone().filter.cutoff_hz == 800.0);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.zone().filter.cutoff_hz == start.filter.cutoff_hz);
    CHECK(h.undo() == SetHistory::Outcome::nothing);

    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(r.zone().filter.cutoff_hz == 800.0);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(r.zone().direction == e::PlayDirection::reverse);
    CHECK(r.zone().shape.start == 48000);
    // SHAPE's view follows (the zone's serial moved).
    r.frame();
    CHECK(r.model.shape().zone.shape.start == 48000);
    CHECK(r.violations.empty());
    CHECK(h.mark().outside == 0); // every change was a step
}

TEST_CASE("shape undo: a drag and a CC sweep are one step each; a drag back where it started is none (issue 455)",
          "[ui][undo][shape]")
{
    Rig r;
    auto& h = r.history();
    const double cutoff0 = r.zone().filter.cutoff_hz;

    // A CC sweep: messages 20 ms apart fold into one step.
    for (int i = 1; i <= 10; ++i) {
        r.clock += 20.0;
        REQUIRE(r.edit(tag_of(ShapeCtl::cutoff), [i](e::SamplerZone& z) { z.filter.cutoff_hz = 1000.0 + 100.0 * i; }));
    }
    CHECK(h.size() == 1);
    CHECK(h.top()->before.tracks.at(0).second.filter.cutoff_hz == cutoff0);
    CHECK(h.top()->after.tracks.at(0).second.filter.cutoff_hz == 2000.0);
    // 500 ms quiet: the next is a step of its own.
    r.clock += 600.0;
    REQUIRE(r.edit(tag_of(ShapeCtl::cutoff), [](e::SamplerZone& z) { z.filter.cutoff_hz = 3000.0; }));
    CHECK(h.size() == 2);
    // Another knob: a step of its own.
    REQUIRE(r.edit(tag_of(ShapeCtl::reso), [](e::SamplerZone& z) { z.filter.resonance = 0.5f; }));
    CHECK(h.size() == 3);

    // A drag held by the pointer, slow: one step until it comes up.
    r.pointer = true;
    const auto drag = u::shape_handle_undo_tag(u::Handle::end, 0, SoundSlot::a);
    for (int i = 1; i <= 5; ++i) {
        r.clock += 1000.0;
        REQUIRE(r.edit(drag, [i](e::SamplerZone& z) { z.shape.end = 168000 - 4800 * i; }));
    }
    CHECK(h.size() == 4);
    CHECK(r.label() == "END 01 A");
    r.pointer = false;
    h.pointer_released();
    CHECK_FALSE(h.step_open());

    // A drag that comes back where it started: no step.
    r.pointer = true;
    const auto end_now = r.zone().shape.end;
    REQUIRE(r.edit(drag, [](e::SamplerZone& z) { z.shape.end = 100000; }));
    CHECK(h.size() == 5);
    REQUIRE(r.edit(drag, [end_now](e::SamplerZone& z) { z.shape.end = end_now; }));
    CHECK(h.size() == 4);
    r.pointer = false;
    h.pointer_released();

    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.zone().shape.end == 168000);
    CHECK(r.violations.empty());
}

TEST_CASE("shape undo: slice and warp markers are steps of the set's UNDO (issue 455)", "[ui][undo][shape]")
{
    SECTION("slices")
    {
        Rig r;
        auto& h = r.history();
        REQUIRE(r.edit(tag_of(ShapeCtl::play), [](e::SamplerZone& z) { z.slices.play = e::PlayMode::slices; }));
        const std::vector<std::int64_t> detected{24000, 60000, 96000, 132000};
        REQUIRE(r.edit({u::sound_undo_label("SLICE", 0, SoundSlot::a), 0},
                       [&](e::SamplerZone& z) { z = u::with_markers(z, SoundSlot::a, detected); }));
        CHECK(r.label() == "SLICE 01 A");
        const e::SamplerZone sliced = r.zone(); // kept: markers() points into it
        const auto m = sliced.slices.markers();
        REQUIRE(std::vector<std::int64_t>(m.begin(), m.end()) == detected);
        // A marker dragged (one step), then one added.
        r.pointer = true;
        const u::UndoTag drag{u::sound_undo_label("SLICE MARKER", 0, SoundSlot::a), u::merge_key("t.drag", 1)};
        for (const std::int64_t at : {62000, 64000, 66000}) {
            REQUIRE(r.edit(drag, [&](e::SamplerZone& z) {
                auto ms = detected;
                ms[1] = at;
                z = u::with_markers(z, SoundSlot::a, ms);
            }));
        }
        r.pointer = false;
        h.pointer_released();
        REQUIRE(r.edit({u::sound_undo_label("SLICE ADD", 0, SoundSlot::a), 0}, [](e::SamplerZone& z) {
            const std::vector<std::int64_t> ms{24000, 66000, 80000, 96000, 132000};
            z = u::with_markers(z, SoundSlot::a, ms);
        }));
        CHECK(h.size() == 4);
        CHECK(r.zone().slices.count == 5);
        REQUIRE(h.undo() == SetHistory::Outcome::done);
        CHECK(r.zone().slices.count == 4);
        CHECK(r.zone().slices.starts[1] == 66000);
        REQUIRE(h.undo() == SetHistory::Outcome::done);
        CHECK(r.zone().slices.starts[1] == 60000);
        REQUIRE(h.undo() == SetHistory::Outcome::done);
        CHECK(r.zone().slices.count == 0);
        CHECK(r.zone().slices.play == e::PlayMode::slices);
        REQUIRE(h.redo() == SetHistory::Outcome::done);
        CHECK(r.zone().slices.count == 4);
        CHECK(r.violations.empty());
    }
    SECTION("warp")
    {
        // 2 bars (8 beats) at 120 BPM: 4 s, a beat 24000 frames.
        e::SamplerZone z = shaped_zone();
        z.shape.start = 0;
        z.shape.end = 192000;
        z.shape.mode = e::TimeMode::bars;
        z.shape.bars = 2.0;
        z.shape.tempo_bpm = 120.0;
        z.shape.beats_per_bar = 4;
        z.shape.keep_pitch = true;
        Rig r(z);
        auto& h = r.history();
        const std::vector<e::WarpMarker> markers{{48000, 2.0}, {96000, 4.0}, {144000, 6.0}};
        REQUIRE(r.edit({u::sound_undo_label("AUTO WARP", 0, SoundSlot::a), 0},
                       [&](e::SamplerZone& zone) { zone = u::with_warp_markers(zone, SoundSlot::a, markers); }));
        REQUIRE(u::warp_of(r.zone(), SoundSlot::a) == markers);
        CHECK(r.label() == "AUTO WARP 01 A");
        REQUIRE(r.edit({u::sound_undo_label("WARP CLEAR", 0, SoundSlot::a), 0},
                       [](e::SamplerZone& zone) { zone = u::with_warp_markers(zone, SoundSlot::a, {}); }));
        CHECK(u::warp_of(r.zone(), SoundSlot::a).empty());
        REQUIRE(h.undo() == SetHistory::Outcome::done);
        CHECK(u::warp_of(r.zone(), SoundSlot::a) == markers);
        REQUIRE(h.undo() == SetHistory::Outcome::done);
        CHECK(u::warp_of(r.zone(), SoundSlot::a).empty());
        REQUIRE(h.redo() == SetHistory::Outcome::done);
        CHECK(u::warp_of(r.zone(), SoundSlot::a) == markers);
        CHECK(r.violations.empty());
    }
}

TEST_CASE("shape undo: the root by hand (- / +, Fine, back to the detected) is a step (issue 455)",
          "[ui][undo][shape]")
{
    Rig r;
    auto& h = r.history();
    REQUIRE(r.engine.key_status(0, SoundSlot::a).keyed);
    const int detected = r.engine.key_status(0, SoundSlot::a).root_note;

    // A + run (taps 100 ms apart): one step.
    for (int i = 0; i < 3; ++i) {
        r.clock += 100.0;
        REQUIRE(r.model.nudge_root(0, SoundSlot::a, +1));
    }
    CHECK(h.size() == 1);
    CHECK(r.label() == "ROOT 01 A");
    CHECK(r.engine.key_status(0, SoundSlot::a).root_note == detected + 3);
    CHECK(r.engine.key_status(0, SoundSlot::a).origin == e::RootOrigin::by_hand);
    r.clock += 1000.0;
    REQUIRE(r.model.set_root_cents(0, SoundSlot::a, 20.0));
    CHECK(r.label() == "ROOT FINE 01 A");
    CHECK(h.size() == 2);

    REQUIRE(h.undo() == SetHistory::Outcome::done);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.engine.key_status(0, SoundSlot::a).root_note == detected);
    CHECK(r.engine.key_status(0, SoundSlot::a).origin != e::RootOrigin::by_hand);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(r.engine.key_status(0, SoundSlot::a).root_note == detected + 3);
    CHECK(r.engine.key_status(0, SoundSlot::a).origin == e::RootOrigin::by_hand);

    r.clock += 1000.0;
    REQUIRE(r.model.clear_root(0, SoundSlot::a));
    CHECK(r.label() == "ROOT DETECTED 01 A");
    CHECK(r.engine.key_status(0, SoundSlot::a).root_note == detected);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.engine.key_status(0, SoundSlot::a).root_note == detected + 3);
    CHECK(r.violations.empty());
    CHECK(h.mark().outside == 0);
}

TEST_CASE("shape undo: SET ROOT by the next note is a step when it lands (issue 455)", "[ui][undo][shape]")
{
    Rig r;
    auto& h = r.history();
    const int detected = r.engine.key_status(0, SoundSlot::a).root_note;
    r.model.arm_set_root(SoundSlot::a, true);
    CHECK(h.size() == 0); // arming is no step
    REQUIRE(r.engine.push_command(e::Command::make_note_on(64, 1.0f, 0, 0)));
    (void)r.block(); // the note is taken; it lands at the next update
    r.frame();
    CHECK_FALSE(r.engine.pending_root().has_value());
    CHECK(r.engine.key_status(0, SoundSlot::a).root_note == 64);
    REQUIRE(h.size() == 1);
    CHECK(r.label() == "SET ROOT 01 A");
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.engine.key_status(0, SoundSlot::a).root_note == detected);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(r.engine.key_status(0, SoundSlot::a).root_note == 64);
    CHECK(r.violations.empty());
    CHECK(h.mark().outside == 0);
}

TEST_CASE("shape undo: an undo puts back only the fields its step changed (issue 455)", "[ui][undo][shape]")
{
    Rig r;
    auto& h = r.history();
    const double cutoff0 = r.zone().filter.cutoff_hz;
    REQUIRE(r.edit(tag_of(ShapeCtl::cutoff), [](e::SamplerZone& z) { z.filter.cutoff_hz = 900.0; }));
    // A change since that is no step (straight to the engine, in a NotAStep:
    // the tracks part is off the exemption list, #457): it stays when CUTOFF
    // is undone.
    auto z = r.zone();
    z.amp.attack_seconds = 0.25;
    auto snap = std::make_unique<e::ProjectSnapshot>();
    snap->zone = z;
    {
        SetHistory::NotAStep not_a_step(h);
        r.engine.publish(0, std::move(snap));
    }
    r.frame();
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.zone().filter.cutoff_hz == cutoff0);
    CHECK(r.zone().amp.attack_seconds == 0.25);
    CHECK(r.violations.empty());
}

TEST_CASE("shape undo: OSC replacing a sample keeps it alive in the step; undo brings it back (issue 455)",
          "[ui][undo][shape]")
{
    Rig r;
    auto& h = r.history();
    const auto source = r.zone().source;
    REQUIRE(r.edit({u::sound_undo_label("OSC", 0, SoundSlot::a), 0},
                   [](e::SamplerZone& z) { z = u::with_osc(z, SoundSlot::a); }));
    CHECK(r.zone().osc.on());
    CHECK(r.zone().source == nullptr);
    REQUIRE(h.top() != nullptr);
    CHECK(h.top()->bytes == static_cast<std::size_t>(source->frames()) * sizeof(float)); // mono
    CHECK(h.bytes() == h.top()->bytes);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK_FALSE(r.zone().osc.on());
    CHECK(r.zone().source == source);
    CHECK(r.model.state().tracks[0].has_sound);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(r.zone().osc.on());
    CHECK(r.model.state().tracks[0].osc_wave != e::OscWave::none);
    // A knob's step holds no audio of its own.
    REQUIRE(r.edit(tag_of(ShapeCtl::reso), [](e::SamplerZone& z) { z.filter.resonance = 0.3f; }));
    CHECK(h.top()->bytes == 0);
}

TEST_CASE("shape undo: undo and redo of SHAPE steps stop nothing that plays (issue 455)", "[ui][undo][shape]")
{
    e::SamplerZone z;
    z.sample = pun::test::dc_sample(0.3f, 480000);
    z.amp = pun::test::instant_envelope();
    Rig r(z);
    auto& h = r.history();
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
    REQUIRE(r.edit(tag_of(ShapeCtl::cutoff), [](e::SamplerZone& zone) {
        zone.filter.type = e::FilterType::low_pass;
        zone.filter.cutoff_hz = 2000.0;
    }));
    r.clock += 1000.0;
    REQUIRE(r.edit(tag_of(ShapeCtl::b_offset), [](e::SamplerZone& zone) { zone.balance = 0.4f; }));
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
    for (int i = 0; i < 30; ++i) {
        peak = std::max(peak, r.block());
        REQUIRE(r.engine.track_clip(0).playing == clip);
    }
    CHECK(r.model.state().transport.playing);
    CHECK(peak > 0.01f);
    CHECK(r.violations.empty());
}

TEST_CASE("shape undo: SLICE TO CLIP is one step of the set's, the clip and its notes (issue 455, 459)",
          "[ui][undo][shape]")
{
    Rig r;
    auto& h = r.history();
    e::ClipContents contents;
    contents.beats = 4;
    contents.notes = {e::ClipNote{60, 0, 240, 100, false}};
    const auto id = r.model.add_clip_as_edit(contents, u::track_undo_label("SLICE TO CLIP", 0));
    CHECK(id != e::no_clip);
    CHECK(h.size() == 1);
    CHECK(h.undo_label() == "SLICE TO CLIP 01");
    CHECK(r.violations.empty());
}

TEST_CASE("shape undo: a track's instrument restored while the audio thread renders, under the guard (issue 455)",
          "[ui][undo][shape][realtime][rt-guard]")
{
    if constexpr (e::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        e::EngineConfig c = config();
        c.violation_handler = &pun::test::ViolationLog::record;
        c.violation_context = &log;
        e::SamplerZone z;
        z.sample = pun::test::dc_sample(0.2f, 96000);
        z.amp = pun::test::instant_envelope();
        Rig r(z, c);
        auto& h = r.history();
        for (std::uint8_t note = 60; note < 68; ++note) {
            REQUIRE(r.engine.push_command(e::Command::make_note_on(note, 1.0f, 0, 0)));
        }
        REQUIRE(r.engine.push_command(e::Command::make_transport(e::TransportAction::start)));
        (void)r.block();
        REQUIRE(r.edit(tag_of(ShapeCtl::cutoff), [](e::SamplerZone& zone) {
            zone.filter.type = e::FilterType::low_pass;
            zone.filter.cutoff_hz = 1500.0;
        }));
        r.clock += 1000.0;
        REQUIRE(r.edit(tag_of(ShapeCtl::direction), [](e::SamplerZone& zone) { zone.direction = e::PlayDirection::reverse; }));
        for (int round = 0; round < 20; ++round) {
            const bool undo = round % 4 < 2;
            CHECK((undo ? h.undo() : h.redo()) == SetHistory::Outcome::done);
            for (int k = 0; k < 3; ++k) {
                (void)r.block();
            }
        }
        CHECK(log.total() == 0);
    } else {
        SUCCEED("the guard is compiled out of release builds");
    }
}
