// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Set-wide UNDO: SOUND IN, loads and takes (issue #456, ADR 0477): a loaded
// sound (ViewModel::publish_sound) is a step, undone and redone; a REC take
// is a step when it lands (the copier leaves it for the view model, which
// lands it in update()), not before; a factory or own sound set on a track
// (apply_track_sound) is one step of the track's instrument, its TRACK FX
// and MIDI FX chains and the modulator bank, named by an outer transaction
// as the picker names it;
// SPEECH replacing a sample keeps it alive and the set's UNDO brings it
// back; the audio budget (512 MB): big loads count and the oldest steps go;
// nothing playing stops; no change outside a step; the restores under the
// audio-thread guard.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/ui/factory_sounds.hpp>
#include <pun/ui/set_history.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <vector>

namespace e = pun::engine;
namespace u = pun::ui;
using e::SoundSlot;
using u::SetHistory;
using u::UndoScope;

namespace {

constexpr double undo_rate = 48000.0;
constexpr std::uint32_t undo_block = 512;

e::EngineConfig undo_config()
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
    std::int64_t frames = 0; // rendered so far
    std::vector<SetHistory::Violation> violations;

    explicit Rig(e::EngineConfig c = undo_config())
        : engine(c), model(engine, [this](const e::Command& cmd) { return engine.push_command(cmd); })
    {
        engine.prepare(undo_rate, undo_block);
        auto& h = history();
        h.set_clock([this] { return clock; });
        h.set_pointer_probe([] { return false; });
        h.set_violation_handler([this](const SetHistory::Violation& v) { violations.push_back(v); });
        frame();
        h.opened(); // the set as opened
    }
    SetHistory& history() { return model.history(); }
    [[nodiscard]] e::SamplerZone zone(std::size_t track = 0) const
    {
        return model.track_zone(track).value_or(e::SamplerZone{});
    }
    [[nodiscard]] std::string label() { return std::string(history().undo_label()); }
    void frame(double ms = 20.0)
    {
        clock += ms;
        (void)model.update(clock);
    }
    // A sound loaded as SOUND IN's LOAD does (SoundLoader: publish_sound).
    bool load(std::size_t track, std::shared_ptr<const e::Sample> sample)
    {
        auto snapshot = std::make_unique<e::ProjectSnapshot>();
        snapshot->master_gain = engine.master_gain();
        snapshot->zone.source = sample;
        snapshot->zone.sample = std::move(sample);
        snapshot->zone.amp = pun::test::instant_envelope();
        clock += 1000.0;
        return model.publish_sound(track, std::move(snapshot));
    }
    // One block with a tone on the two inputs; the copier runs after it.
    float block()
    {
        std::vector<float> in_l(undo_block), in_r(undo_block), left(undo_block), right(undo_block);
        for (std::uint32_t i = 0; i < undo_block; ++i) {
            const double t = static_cast<double>(frames + i) / undo_rate;
            in_l[i] = static_cast<float>(0.5 * std::sin(2.0 * 3.14159265358979 * 220.0 * t));
            in_r[i] = in_l[i];
        }
        const float* inputs[] = {in_l.data(), in_r.data()};
        float* outputs[] = {left.data(), right.data()};
        engine.render(inputs, 2, outputs, 2, undo_block);
        frames += undo_block;
        (void)engine.copy_takes();
        float peak = 0.0f;
        for (const float v : left) {
            peak = std::max(peak, std::abs(v));
        }
        return peak;
    }
};

std::size_t bytes_of(const e::Sample& s)
{
    return static_cast<std::size_t>(s.frames()) * s.channel_count() * sizeof(float);
}

} // namespace

TEST_CASE("sound undo: a loaded sound is a step, undone and redone (issue 456)", "[ui][undo][sound-in]")
{
    Rig r;
    auto& h = r.history();
    const auto first = pun::test::sine_sample(220.0, undo_rate, 1.0, 0.5);
    const auto second = pun::test::sine_sample(330.0, undo_rate, 0.5, 0.5);
    REQUIRE(r.load(0, first));
    CHECK(r.label() == "LOAD 01");
    REQUIRE(r.load(0, second));
    CHECK(h.size() == 2);
    CHECK(r.zone().source == second);
    // The step keeps both sounds alive: the one it replaced and its own.
    CHECK(h.top()->bytes == bytes_of(*first) + bytes_of(*second));

    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.zone().source == first);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.zone().source == nullptr);
    CHECK_FALSE(r.model.state().tracks[0].has_sound);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(r.zone().source == first);
    CHECK(r.model.state().tracks[0].has_sound);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(r.zone().source == second);
    r.frame();
    CHECK(r.violations.empty());
    CHECK(h.mark().outside == 0); // every change was a step
}

TEST_CASE("sound undo: a REC take is a step when it lands, not before (issue 456)", "[ui][undo][sound-in]")
{
    Rig r;
    auto& h = r.history();
    const auto old = pun::test::sine_sample(440.0, undo_rate, 1.0, 0.5);
    REQUIRE(r.load(0, old));
    REQUIRE(r.model.set_track_source(0, e::TrackSource::stereo(0)));
    for (int i = 0; i < 10; ++i) {
        (void)r.block();
    }
    r.frame();
    const std::size_t steps = h.size();

    // REC, half a second, REC: the copier copies it and leaves it to land.
    REQUIRE(r.model.press_take_rec(0));
    for (int i = 0; i < 48; ++i) {
        (void)r.block();
    }
    REQUIRE(r.model.press_take_rec(0));
    for (int i = 0; i < 4; ++i) {
        (void)r.block();
    }
    const auto waiting = r.engine.pending_take();
    REQUIRE(waiting.has_value());
    CHECK(waiting->track == 0);
    CHECK(waiting->into == SoundSlot::a);
    CHECK(r.zone().source == old); // not landed yet
    CHECK(h.size() == steps);

    // It lands in the view model's frame, as a step, its event read then.
    r.frame();
    CHECK_FALSE(r.engine.pending_take().has_value());
    const auto take = r.zone().source;
    REQUIRE(take != nullptr);
    CHECK(take != old);
    CHECK(r.engine.last_take(0).result == e::TakeResult::kept);
    CHECK(h.size() == steps + 1);
    CHECK(r.label() == "TAKE 01 A");
    CHECK(h.top()->bytes == bytes_of(*old) + bytes_of(*take));
    CHECK(r.violations.empty());
    CHECK(h.mark().outside == 0);

    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.zone().source == old);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(r.zone().source == take);
    CHECK(r.violations.empty());
}

TEST_CASE("sound undo: a take into B lands as its own step; a track cleared drops what waits (issue 456)",
          "[ui][undo][sound-in]")
{
    Rig r;
    auto& h = r.history();
    REQUIRE(r.load(1, pun::test::sine_sample(440.0, undo_rate, 1.0, 0.5)));
    REQUIRE(r.model.set_track_source(1, e::TrackSource::stereo(0)));
    REQUIRE(r.model.set_track_source(2, e::TrackSource::stereo(0)));
    for (int i = 0; i < 10; ++i) {
        (void)r.block();
    }
    REQUIRE(r.model.press_take_rec(1, SoundSlot::b));
    REQUIRE(r.model.press_take_rec(2));
    for (int i = 0; i < 24; ++i) {
        (void)r.block();
    }
    REQUIRE(r.model.press_take_rec(1, SoundSlot::b));
    REQUIRE(r.model.press_take_rec(2));
    for (int i = 0; i < 4; ++i) {
        (void)r.block();
    }
    REQUIRE(r.engine.pending_take().has_value());
    // Track 3 is cleared before its take lands: it never does.
    REQUIRE(r.engine.clear_track_sound(2));
    CHECK(r.model.land_takes() == 1);
    CHECK(r.label() == "TAKE 02 B");
    CHECK(r.zone(1).b.source != nullptr);
    CHECK(r.zone(2).source == nullptr);
    CHECK_FALSE(r.engine.pending_take().has_value());
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(r.zone(1).b.source == nullptr);
    CHECK(r.zone(1).source != nullptr); // A stays
}

TEST_CASE("sound undo: a sound set on a track is one step with its chains and modulators, named by the picker "
          "(issue 456)",
          "[ui][undo][sounds]")
{
    Rig r;
    auto& h = r.history();
    REQUIRE(r.model.set_track_level(0, -6.0f)); // the player's: a sound leaves it
    r.clock += 1000.0;
    const auto before = r.model.track_sound(0);
    u::TrackSound sound = before;
    sound.track.a.osc.wave = e::OscWave::saw;
    sound.channel.fx.slots[0].type = e::EffectType::bitcrusher;
    sound.modulators.slots[3] = e::default_modulator_settings(e::ModType::lfo);
    e::ModAssignment a;
    a.modulator = 3;
    a.target = e::channel_address(0, e::ChannelParam::pan);
    sound.modulators.assignments.push_back(a);

    // Alone: "SOUND 01", the track's instrument, its chains and the bank.
    REQUIRE(r.model.apply_track_sound(0, sound));
    REQUIRE(h.top() != nullptr);
    CHECK(r.label() == "SOUND 01");
    CHECK(h.top()->scope.tracks == 1u);
    CHECK(h.top()->scope.channels == 1u);
    CHECK(h.top()->scope.modulators);
    CHECK(r.engine.capture_track(0).a.osc.wave == e::OscWave::saw);
    CHECK(r.engine.capture_channel(0).fx.slots[0].type == e::EffectType::bitcrusher);
    CHECK(r.engine.capture_channel(0).level_db == -6.0f);
    CHECK(r.engine.capture_modulators().slots[3].type == e::ModType::lfo);
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    r.frame();
    CHECK(r.engine.capture_track(0) == before.track);
    CHECK(r.engine.capture_channel(0) == before.channel);
    CHECK(r.engine.capture_modulators() == before.modulators);
    CHECK(r.model.track_sound(0) == before);
    CHECK_FALSE(r.model.state().tracks[0].has_sound);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    r.frame();
    CHECK(r.engine.capture_track(0).a.osc.wave == e::OscWave::saw);
    CHECK(r.engine.capture_channel(0).fx.slots[0].type == e::EffectType::bitcrusher);
    CHECK(r.engine.capture_modulators().assignments.size() == before.modulators.assignments.size() + 1);

    // In the picker's outer transaction: one step, its name.
    u::TrackSound other = before;
    other.track.a.osc.wave = e::OscWave::square;
    r.clock += 1000.0;
    {
        SetHistory::Transaction step(h, u::track_undo_label("SOUND VELVET HAZE", 0), UndoScope::of_track(0));
        REQUIRE(r.model.apply_track_sound(0, other));
    }
    CHECK(r.label() == "SOUND VELVET HAZE 01");
    CHECK(h.top()->scope.modulators); // the inner's scope joined
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    r.frame();
    CHECK(r.engine.capture_track(0).a.osc.wave == e::OscWave::saw);
    CHECK(r.engine.capture_modulators().slots[3].type == e::ModType::lfo);
    CHECK(r.violations.empty());
    CHECK(h.mark().outside == 0);
}

TEST_CASE("sound undo: SPEECH over a sample keeps it alive; the set's UNDO brings it back (issue 456)",
          "[ui][undo][speech]")
{
    Rig r;
    auto& h = r.history();
    const auto sample = pun::test::sine_sample(220.0, undo_rate, 1.0, 0.5);
    REQUIRE(r.load(0, sample));
    r.clock += 1000.0;
    REQUIRE(r.model.make_speech(0, SoundSlot::a));
    CHECK(r.label() == "SPEECH 01 A");
    CHECK(e::speech_of(r.zone(), SoundSlot::a) != nullptr);
    CHECK(r.zone().source == nullptr);
    CHECK(h.top()->bytes == bytes_of(*sample));
    REQUIRE(h.undo() == SetHistory::Outcome::done);
    CHECK(e::speech_of(r.zone(), SoundSlot::a) == nullptr);
    CHECK(r.zone().source == sample);
    CHECK_FALSE(r.model.state().tracks[0].speech);
    REQUIRE(h.redo() == SetHistory::Outcome::done);
    CHECK(e::speech_of(r.zone(), SoundSlot::a) != nullptr);
    CHECK(r.model.state().tracks[0].speech);
    CHECK(r.violations.empty());
}

TEST_CASE("sound undo: the audio budget: big loads count, the oldest steps go (issue 456)", "[ui][undo][sound-in]")
{
    Rig r;
    auto& h = r.history();
    // Two 64 MB sounds, loaded in turn: a step keeps the one it replaced and
    // its own (128 MB), the first only its own.
    constexpr std::size_t big_frames = std::size_t{16} << 20;
    const auto big_a = pun::test::dc_sample(0.1f, big_frames);
    const auto big_b = pun::test::dc_sample(0.2f, big_frames);
    const std::size_t mb64 = bytes_of(*big_a);
    REQUIRE(mb64 == std::size_t{64} << 20);
    REQUIRE(r.load(0, big_a));
    CHECK(h.bytes() == mb64);
    const std::size_t sizes[] = {2, 3, 4, 4};
    const std::size_t totals[] = {3 * mb64, 5 * mb64, 7 * mb64, 8 * mb64};
    for (std::size_t i = 0; i < 4; ++i) {
        REQUIRE(r.load(0, i % 2 == 0 ? big_b : big_a));
        INFO("load " << i + 2);
        CHECK(h.top()->bytes == 2 * mb64);
        CHECK(h.bytes() <= SetHistory::max_bytes);
        CHECK(h.size() == sizes[i]);
        CHECK(h.bytes() == totals[i]);
    }
    // The first load went (the budget); the four after it undo in turn.
    CHECK(r.zone().source == big_a);
    for (int i = 0; i < 4; ++i) {
        REQUIRE(h.undo() == SetHistory::Outcome::done);
    }
    CHECK(r.zone().source == big_a); // the state the oldest kept step started from
    CHECK_FALSE(h.can_undo());
    CHECK(r.violations.empty());
}

TEST_CASE("sound undo: undo and redo of a load stop nothing that plays (issue 456)", "[ui][undo][sound-in]")
{
    Rig r;
    auto& h = r.history();
    REQUIRE(r.load(0, pun::test::dc_sample(0.3f, 480000)));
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
        r.frame();
    }
    REQUIRE(r.engine.track_clip(0).playing == clip);
    REQUIRE(r.load(0, pun::test::dc_sample(0.2f, 480000)));
    float peak = 0.0f;
    for (int round = 0; round < 2; ++round) {
        while (h.undo() == SetHistory::Outcome::done) {
            peak = std::max(peak, r.block());
            r.frame();
            CHECK(r.engine.track_clip(0).playing == clip);
        }
        while (h.redo() == SetHistory::Outcome::done) {
            peak = std::max(peak, r.block());
            r.frame();
            CHECK(r.engine.track_clip(0).playing == clip);
        }
    }
    for (int i = 0; i < 30; ++i) {
        peak = std::max(peak, r.block());
        r.frame();
    }
    CHECK(r.engine.track_clip(0).playing == clip);
    CHECK(r.model.state().transport.playing);
    CHECK(peak > 0.01f);
    CHECK(r.violations.empty());
}

TEST_CASE("sound undo: a load and a sound's modulators restored while the audio thread renders, under the guard "
          "(issue 456)",
          "[ui][undo][sound-in][realtime][rt-guard]")
{
    if constexpr (e::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        e::EngineConfig c = undo_config();
        c.violation_handler = &pun::test::ViolationLog::record;
        c.violation_context = &log;
        Rig r(c);
        auto& h = r.history();
        REQUIRE(r.load(0, pun::test::dc_sample(0.2f, 96000)));
        for (std::uint8_t note = 60; note < 68; ++note) {
            REQUIRE(r.engine.push_command(e::Command::make_note_on(note, 1.0f, 0, 0)));
        }
        REQUIRE(r.engine.push_command(e::Command::make_transport(e::TransportAction::start)));
        (void)r.block();
        REQUIRE(r.load(0, pun::test::dc_sample(0.1f, 96000)));
        u::TrackSound sound = r.model.track_sound(0);
        sound.modulators.slots[2] = e::default_modulator_settings(e::ModType::lfo);
        e::ModAssignment a;
        a.modulator = 2;
        a.target = e::channel_address(0, e::ChannelParam::level);
        sound.modulators.assignments.push_back(a);
        r.clock += 1000.0;
        REQUIRE(r.model.apply_track_sound(0, sound));
        for (int round = 0; round < 24; ++round) {
            const bool undo = round % 6 < 3;
            const auto outcome = undo ? h.undo() : h.redo();
            CHECK(outcome != SetHistory::Outcome::nothing);
            for (int k = 0; k < 3; ++k) {
                (void)r.block();
                r.frame();
            }
        }
        CHECK(log.total() == 0);
    } else {
        SUCCEED("the guard is compiled out of release builds");
    }
}
