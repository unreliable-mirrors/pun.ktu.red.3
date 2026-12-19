// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Set-wide UNDO's engine side (issue #451, ADR 0477): the transport and the
// master captured and restored on their own, only what differs, nothing
// stopped; restores all or nothing (a full command queue: false and nothing
// changed); every change naming its part (take_set_changes); the queue's
// free slots; and the restore paths under the audio-thread guard.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/engine/spsc_queue.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

using pun::engine::ClipContents;
using pun::engine::ClipNote;
using pun::engine::Command;
using pun::engine::CompParam;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::LaunchQuantize;
using pun::engine::LimitParam;
using pun::engine::SetMaster;
using pun::engine::SetTransport;

namespace {

EngineConfig manual_config(std::size_t command_capacity = 1024)
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    config.command_capacity = command_capacity;
    return config;
}

float render_block(Engine& engine, std::vector<float>& left, std::vector<float>& right)
{
    float* outputs[] = {left.data(), right.data()};
    engine.render(outputs, 2, static_cast<std::uint32_t>(left.size()));
    pun::engine::Event e{};
    while (engine.pop_event(e)) {
    }
    float peak = 0.0f;
    for (const float v : left) {
        peak = std::max(peak, std::abs(v));
    }
    return peak;
}

} // namespace

TEST_CASE("spsc queue: free_slots counts what try_push would take (issue 451)", "[engine][queue]")
{
    pun::engine::SpscQueue<int> q(4);
    CHECK(q.free_slots() == 4);
    REQUIRE(q.try_push(1));
    REQUIRE(q.try_push(2));
    CHECK(q.free_slots() == 2);
    int out = 0;
    REQUIRE(q.try_pop(out));
    CHECK(q.free_slots() == 3);
    REQUIRE(q.try_push(3));
    REQUIRE(q.try_push(4));
    REQUIRE(q.try_push(5));
    CHECK(q.free_slots() == 0);
    CHECK_FALSE(q.try_push(6));
}

TEST_CASE("set undo engine: the master and the transport captured and restored (issue 451)", "[engine][sets][undo]")
{
    Engine engine(manual_config());
    engine.prepare(48000.0, 512);
    const SetMaster master = engine.capture_master();
    const SetTransport transport = engine.capture_transport();
    CHECK(transport == engine.capture_set().transport);
    CHECK(master == engine.capture_set().master);

    engine.set_master_limit_on(false);
    (void)engine.set_master_comp_param(CompParam::ratio, 8.0f);
    (void)engine.set_master_level_db(-6.0f);
    REQUIRE(engine.push_command(Command::make_set_tempo(133.0)));
    REQUIRE(engine.push_command(Command::make_set_beats_per_bar(3)));
    engine.set_launch_quantize(LaunchQuantize::beat);
    engine.set_add_last_bars(8);
    CHECK_FALSE(engine.capture_master() == master);
    CHECK(engine.capture_transport().tempo_bpm == 133.0);
    CHECK(engine.capture_transport().beats_per_bar == 3);

    const auto before = engine.set_revision();
    REQUIRE(engine.restore_master(master));
    CHECK(engine.capture_master() == master);
    REQUIRE(engine.restore_transport(transport));
    CHECK(engine.capture_transport() == transport);
    CHECK(engine.set_revision() > before);

    // The same again changes nothing (no revision, no command).
    const auto after = engine.set_revision();
    REQUIRE(engine.restore_master(master));
    REQUIRE(engine.restore_transport(transport));
    CHECK(engine.set_revision() == after);

    // Clamped as a set is.
    SetTransport odd = transport;
    odd.launch_quantize = LaunchQuantize::project;
    odd.add_last_bars = 3;
    REQUIRE(engine.restore_transport(odd));
    CHECK(engine.capture_transport().launch_quantize == LaunchQuantize::bar);
    CHECK(engine.capture_transport().add_last_bars == 2);
}

TEST_CASE("set undo engine: every change names its part (issue 451)", "[engine][sets][undo]")
{
    Engine engine(manual_config());
    engine.prepare(48000.0, 512);
    (void)engine.take_set_changes();
    CHECK(engine.take_set_changes() == 0);

    engine.set_master_limit_on(false);
    CHECK(engine.take_set_changes() == pun::engine::set_change_master);
    REQUIRE(engine.push_command(Command::make_set_tempo(140.0)));
    engine.set_add_last_bars(4);
    CHECK(engine.take_set_changes() == pun::engine::set_change_transport);
    REQUIRE(engine.set_track_level(0, -3.0f));
    REQUIRE(engine.set_track_mute(1, true));
    CHECK(engine.take_set_changes() == pun::engine::set_change_channels);
    auto lfo = pun::engine::default_modulator_settings(pun::engine::ModType::lfo);
    REQUIRE(engine.set_modulator(0, lfo) == pun::engine::ModResult::ok);
    CHECK(engine.take_set_changes() == pun::engine::set_change_modulators);
    (void)engine.clip_store().create({});
    CHECK(engine.take_set_changes() == pun::engine::set_change_clips);
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.3f, 4800), 60,
                                                  pun::test::instant_envelope()));
    CHECK((engine.take_set_changes() & pun::engine::set_change_tracks) != 0);

    // The same value again names nothing.
    engine.set_master_limit_on(false);
    REQUIRE(engine.push_command(Command::make_set_tempo(140.0)));
    CHECK(engine.take_set_changes() == 0);
}

TEST_CASE("set undo engine: restores are all or nothing when the queue is full (issue 451)", "[engine][sets][undo]")
{
    Engine engine(manual_config(4));
    engine.prepare(48000.0, 512);
    const SetTransport was = engine.capture_transport();
    SetTransport want = was;
    want.tempo_bpm = 150.0;
    want.beats_per_bar = 3;
    want.launch_quantize = LaunchQuantize::immediate;
    // Three of four slots taken: room for one command, the restore needs two.
    for (int i = 0; i < 3; ++i) {
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    }
    const auto revision = engine.set_revision();
    CHECK_FALSE(engine.restore_transport(want));
    CHECK(engine.capture_transport() == was); // nothing, not even the launch quantize
    CHECK(engine.set_revision() == revision);
    // A block later the queue is empty: it goes whole.
    std::vector<float> left(512), right(512);
    (void)render_block(engine, left, right);
    REQUIRE(engine.restore_transport(want));
    CHECK(engine.capture_transport() == want);

    // The modulators likewise.
    Engine mod_engine(manual_config(4));
    mod_engine.prepare(48000.0, 512);
    REQUIRE(mod_engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    REQUIRE(mod_engine.push_command(Command::make_note_on(60, 1.0f, 0, 0))); // two slots left
    pun::engine::SetModulators bank = mod_engine.capture_modulators();
    bank.slots[0] = pun::engine::default_modulator_settings(pun::engine::ModType::lfo);
    bank.slots[1] = pun::engine::default_modulator_settings(pun::engine::ModType::env);
    bank.slots[2] = pun::engine::default_modulator_settings(pun::engine::ModType::random);
    const auto empty = mod_engine.capture_modulators();
    CHECK_FALSE(mod_engine.restore_modulator_bank(bank)); // three pushes, two slots: none
    CHECK(mod_engine.capture_modulators() == empty);
    (void)render_block(mod_engine, left, right);
    REQUIRE(mod_engine.restore_modulator_bank(bank));
    CHECK(mod_engine.capture_modulators().slots[1].type == pun::engine::ModType::env);
}

TEST_CASE("set undo engine: restoring the master and the transport stops nothing that plays (issue 451)",
          "[engine][sets][undo]")
{
    Engine engine(manual_config());
    engine.prepare(48000.0, 512);
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.3f, 480000), 60,
                                                  pun::test::instant_envelope()));
    ClipContents contents;
    contents.beats = 4;
    ClipNote n;
    n.pitch = 60;
    n.start = 0;
    n.length = contents.length_ticks();
    n.velocity = 127;
    contents.notes = {n};
    const auto clip = engine.clip_store().create(contents);
    REQUIRE(engine.push_command(Command::make_transport(pun::engine::TransportAction::start)));
    REQUIRE(engine.play_clip(0, clip));
    std::vector<float> left(512), right(512);
    float peak = 0.0f;
    for (int b = 0; b < 40; ++b) {
        peak = render_block(engine, left, right);
    }
    REQUIRE(engine.track_clip(0).playing == clip);
    REQUIRE(peak > 0.1f);

    const SetMaster master = engine.capture_master();
    const SetTransport transport = engine.capture_transport();
    (void)engine.set_master_level_db(-12.0f);
    REQUIRE(engine.push_command(Command::make_set_tempo(90.0)));
    REQUIRE(engine.push_command(Command::make_set_beats_per_bar(3)));
    for (int b = 0; b < 40; ++b) {
        (void)render_block(engine, left, right);
    }
    REQUIRE(engine.restore_master(master));
    REQUIRE(engine.restore_transport(transport));
    for (int b = 0; b < 200; ++b) {
        peak = render_block(engine, left, right);
        REQUIRE(engine.track_clip(0).playing == clip);
    }
    CHECK(peak > 0.1f);
    CHECK(engine.capture_transport() == transport);
}

TEST_CASE("set undo engine: the restore paths don't allocate or lock on the audio thread (issue 451)",
          "[engine][sets][undo][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(48000.0, 512);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            engine.publish(t, pun::test::sampler_snapshot(pun::test::dc_sample(0.1f, 96000), 60,
                                                          pun::test::instant_envelope()));
            REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, static_cast<std::uint8_t>(t))));
        }
        REQUIRE(engine.push_command(Command::make_transport(pun::engine::TransportAction::start)));
        std::vector<float> left(512), right(512);
        const SetMaster master_a = engine.capture_master();
        const SetTransport transport_a = engine.capture_transport();
        const auto bank_a = engine.capture_modulators();
        SetMaster master_b = master_a;
        master_b.comp.on = true;
        master_b.limit_on = false;
        master_b.level_db = -9.0f;
        master_b.limit[static_cast<std::size_t>(LimitParam::ceiling)] = -3.0f;
        SetTransport transport_b = transport_a;
        transport_b.tempo_bpm = 97.0;
        transport_b.beats_per_bar = 3;
        transport_b.launch_quantize = LaunchQuantize::beat;
        transport_b.add_last_bars = 8;
        auto bank_b = bank_a;
        bank_b.slots[0] = pun::engine::default_modulator_settings(pun::engine::ModType::lfo);
        bank_b.assignments.push_back(
            {0, pun::engine::channel_address(0, pun::engine::ChannelParam::level), 0.0f, 0.5f, false});
        for (int round = 0; round < 40; ++round) {
            const bool b = round % 2 == 0;
            (void)engine.restore_master(b ? master_b : master_a);
            (void)engine.restore_transport(b ? transport_b : transport_a);
            (void)engine.restore_modulator_bank(b ? bank_b : bank_a);
            for (int k = 0; k < 3; ++k) {
                (void)render_block(engine, left, right);
            }
        }
        CHECK(log.total() == 0);
        for (const float v : left) {
            REQUIRE(std::isfinite(v));
        }
    } else {
        SUCCEED("the guard is compiled out of release builds");
    }
}

TEST_CASE("set undo engine: a channel restored for undo doesn't allocate or lock on the audio thread (issue 452)",
          "[engine][sets][undo][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        using pun::engine::EffectType;
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(48000.0, 512);
        engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.1f, 96000), 60,
                                                      pun::test::instant_envelope()));
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
        REQUIRE(engine.push_command(Command::make_transport(pun::engine::TransportAction::start)));
        std::vector<float> left(512), right(512);
        // A: REVERB, DELAY; B: the two moved, a FILTER added, COMP on, Level,
        // Pan and VARI changed, BYPASS on (TRACK FX's undo steps both ways).
        REQUIRE(engine.set_track_fx(0, 0, EffectType::reverb));
        REQUIRE(engine.set_track_fx(0, 1, EffectType::delay));
        const auto a = engine.capture_channel(0);
        auto b = a;
        std::swap(b.fx.slots[0], b.fx.slots[1]);
        b.fx.slots[2].type = EffectType::filter;
        b.fx.slots[2].mix = 0.5f;
        b.comp.on = true;
        b.comp.params[static_cast<std::size_t>(CompParam::threshold)] = -30.0f;
        b.level_db = -9.0f;
        b.pan = 0.5f;
        b.vari = 2.0f;
        b.fx.bypass = true;
        for (int round = 0; round < 40; ++round) {
            REQUIRE(engine.restore_track_channel(0, round % 2 == 0 ? b : a));
            for (int k = 0; k < 3; ++k) {
                (void)render_block(engine, left, right);
            }
        }
        CHECK(log.total() == 0);
        for (const float v : left) {
            REQUIRE(std::isfinite(v));
        }
    } else {
        SUCCEED("the guard is compiled out of release builds");
    }
}

TEST_CASE("set undo engine: scenes and the SONG CHAIN restored while a scene and the chain play, the audio thread "
          "never allocates or locks (issue 460)",
          "[engine][sets][undo][realtime][rt-guard]")
{
    if constexpr (pun::engine::audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(48000.0, 512);
        engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.1f, 96000), 60,
                                                      pun::test::instant_envelope()));
        ClipContents notes;
        notes.beats = 4;
        ClipNote n;
        n.pitch = 60;
        n.length = 240;
        notes.notes.push_back(n);
        const auto kick = engine.clip_store().create(notes);
        pun::engine::SceneContents s;
        s.slots.assign(engine.track_count(), pun::engine::no_clip);
        s.slots[0] = kick;
        const auto verse = engine.create_scene(s);
        const auto fill = engine.create_scene();
        REQUIRE(engine.append_chain_step(verse));
        REQUIRE(engine.append_chain_step(fill));
        REQUIRE(engine.push_command(Command::make_transport(pun::engine::TransportAction::start)));
        REQUIRE(engine.play_chain(0));
        std::vector<float> left(512), right(512);
        for (int k = 0; k < 20; ++k) {
            (void)render_block(engine, left, right);
        }
        // A: as now; B: FILL gone (with its step), VERSE moved, renamed,
        // a slot emptied, the chain's LOOP on. Both ways, while it plays.
        const auto scenes_a = engine.capture_scenes();
        const auto chain_a = engine.chain();
        REQUIRE(engine.delete_scene(fill));
        auto v = engine.scene_store().get(verse)->contents();
        v.name = "VERSE 2";
        v.slots[0] = pun::engine::no_clip;
        REQUIRE(engine.edit_scene(verse, v));
        REQUIRE(engine.set_chain_loop(true));
        const auto scenes_b = engine.capture_scenes();
        const auto chain_b = engine.chain();
        for (int round = 0; round < 40; ++round) {
            const bool b = round % 2 == 0;
            (void)engine.restore_scenes(b ? scenes_b : scenes_a);
            (void)engine.restore_chain_contents(b ? chain_b : chain_a);
            for (int k = 0; k < 3; ++k) {
                (void)render_block(engine, left, right);
            }
        }
        CHECK(engine.capture_scenes() == scenes_a);
        CHECK(engine.chain() == chain_a);
        CHECK(log.total() == 0);
        for (const float x : left) {
            REQUIRE(std::isfinite(x));
        }
    } else {
        SUCCEED("the guard is compiled out of release builds");
    }
}
