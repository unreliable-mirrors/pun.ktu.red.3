// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The view model (issue #76): engine events folded into plain state, meters
// falling, the CPU window, and the engine drained by update() with each
// event passed on to the event tap.

#include <pun/engine/engine.hpp>
#include <pun/ui/view_model.hpp>
#include <pun/ui/view_state.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <vector>

using pun::engine::ClipLaunchEvent;
using pun::engine::ClipLaunchKind;
using pun::engine::ClipStepEvent;
using pun::engine::Engine;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::KeyEvent;
using pun::engine::MeterEvent;
using pun::engine::RecEvent;
using pun::engine::SceneLaunchEvent;
using pun::engine::ScenePositionEvent;
using pun::ui::ViewModel;
using pun::ui::ViewState;

TEST_CASE("view state: transport and beat events fold into the transport")
{
    ViewState s;
    auto dirty = fold_event(s, Event::make_transport(133.5, 3, false, true));
    REQUIRE((dirty & pun::ui::dirty_transport) != 0);
    REQUIRE(s.transport.armed);
    REQUIRE_FALSE(s.transport.playing);
    REQUIRE(s.transport.tempo_bpm == 133.5);
    REQUIRE(s.transport.beats_per_bar == 3);
    (void)fold_event(s, Event::make_beat(7, 2, 3, 133.5f));
    REQUIRE(s.transport.bar == 7);
    REQUIRE(s.transport.beat == 2);
    (void)fold_event(s, Event::make_transport(133.5, 3, true, false));
    REQUIRE(s.transport.playing);
    REQUIRE_FALSE(s.transport.armed);
}

TEST_CASE("view state: meters hold the largest peak and fall at 24 dB a second")
{
    ViewState s;
    REQUIRE((fold_event(s, Event::make_meter(2, 0.5f, 0.25f)) & pun::ui::dirty_meters) != 0);
    (void)fold_event(s, Event::make_meter(2, 0.3f, 0.4f));
    REQUIRE(s.tracks[2].out_peak[0] == 0.5f);
    REQUIRE(s.tracks[2].out_peak[1] == 0.4f);
    REQUIRE(decay_meters(s, 0.5) == pun::ui::dirty_meters); // -12 dB
    REQUIRE(s.tracks[2].out_peak[0] == Catch::Approx(0.5f * 0.251189f).epsilon(1e-4));
    // Down to nothing: one last dirty step, then quiet.
    REQUIRE(decay_meters(s, 10.0) == pun::ui::dirty_meters);
    REQUIRE(s.tracks[2].out_peak[0] == 0.0f);
    REQUIRE(decay_meters(s, 0.016) == pun::ui::dirty_none);
}

TEST_CASE("view state: MAIN, its CLIP latch, GR, returns and an FX slot meter")
{
    ViewState s;
    (void)fold_event(s, Event::make_meter(MeterEvent::main_channel, 0.8f, 0.9f));
    REQUIRE(s.master.peak[1] == 0.9f);
    REQUIRE_FALSE(s.master.clip);
    REQUIRE((fold_event(s, Event::make_meter(MeterEvent::main_channel, 1.2f, 0.9f)) & pun::ui::dirty_master) != 0);
    REQUIRE(s.master.clip);
    (void)fold_event(s, Event::make_meter(MeterEvent::main_channel, 3.0f, 2.0f, 0, MeterEvent::limiter_gr));
    REQUIRE(s.master.limit_gr_db == 3.0f);
    REQUIRE(s.master.peak[0] == 1.2f); // GR is not a peak
    (void)fold_event(s, Event::make_meter(MeterEvent::return_b_channel, 0.1f, 0.2f));
    REQUIRE(s.master.return_peak[1][1] == 0.2f);
    REQUIRE(fold_event(s, Event::make_meter(1, 0.7f, 0.7f, 0, 2)) == pun::ui::dirty_meters); // FX slot 2 (issue #86)
    REQUIRE(s.tracks[1].fx_peak[2][0] == 0.7f);
    REQUIRE(s.tracks[1].out_peak[0] == 0.0f);
    (void)fold_event(s, Event::make_meter(1, 4.5f, 1.0f, 0, MeterEvent::compressor_gr));
    REQUIRE(s.tracks[1].comp_gr_db == 4.5f);
}

TEST_CASE("view state: clip launch, step and stop per track")
{
    ViewState s;
    (void)fold_event(s, Event::make_clip_launch(ClipLaunchEvent{5, 3, ClipLaunchKind::pending, 2}));
    REQUIRE(s.tracks[3].launch_pending);
    REQUIRE_FALSE(s.tracks[3].stop_pending);
    (void)fold_event(s, Event::make_clip_launch(ClipLaunchEvent{5, 3, ClipLaunchKind::started, 0}));
    REQUIRE_FALSE(s.tracks[3].launch_pending);
    REQUIRE(s.tracks[3].clip == 5);
    (void)fold_event(s, Event::make_clip_step(ClipStepEvent{5, 6, 16, 3, 2, true}));
    REQUIRE(s.tracks[3].clip_playing);
    REQUIRE(s.tracks[3].step == 6);
    REQUIRE(s.tracks[3].steps == 16);
    REQUIRE(s.tracks[3].sounding == 2);
    // A pending stop, then the stop.
    (void)fold_event(s, Event::make_clip_launch(ClipLaunchEvent{0, 3, ClipLaunchKind::pending, 2}));
    REQUIRE(s.tracks[3].stop_pending);
    (void)fold_event(s, Event::make_clip_launch(ClipLaunchEvent{5, 3, ClipLaunchKind::stopped, 0}));
    REQUIRE_FALSE(s.tracks[3].launch_pending);
    REQUIRE_FALSE(s.tracks[3].clip_playing);
    REQUIRE(s.tracks[3].clip == 0);
    // Out of range: ignored.
    REQUIRE(fold_event(s, Event::make_clip_launch(ClipLaunchEvent{5, 200, ClipLaunchKind::pending, 2})) ==
            pun::ui::dirty_none);
}

TEST_CASE("view state: REC armed, started, stopped; STOP armed and a kept take")
{
    ViewState s;
    (void)fold_event(s, Event::make_rec(EventType::rec_armed, RecEvent{1, 4, 0, true, false}));
    REQUIRE(s.tracks[0].rec_armed);
    REQUIRE(s.tracks[0].rec_beats_left == 4);
    (void)fold_event(s, Event::make_rec(EventType::rec_armed, RecEvent{1, 0, 0, false, false}));
    (void)fold_event(s, Event::make_rec(EventType::rec_started, RecEvent{1, 0, 0, false, false}));
    REQUIRE(s.tracks[0].recording);
    REQUIRE_FALSE(s.tracks[0].rec_armed);
    (void)fold_event(s, Event::make_rec(EventType::rec_stopped, RecEvent{1, 0, 0, false, false}));
    REQUIRE_FALSE(s.tracks[0].recording);

    (void)fold_event(s, Event::make_take_armed(4, true, 3, 2));
    REQUIRE(s.tracks[4].take_armed);
    REQUIRE(s.tracks[4].take_beats_left == 3);
    (void)fold_event(s, Event::make_take(4, pun::engine::TakeResult::kept, 2, 96000, 0));
    REQUIRE_FALSE(s.tracks[4].take_armed);
    REQUIRE(s.tracks[4].has_sound);
    REQUIRE(s.tracks[4].takes_kept == 1);
}

TEST_CASE("view state: key, voices and the CPU's running worst")
{
    ViewState s;
    KeyEvent k{};
    k.root_note = 57;
    k.origin = pun::engine::RootOrigin::detected;
    k.detected = true;
    k.track = 2;
    (void)fold_event(s, Event::make_key(k));
    REQUIRE(s.tracks[2].root_note == 57);
    REQUIRE(s.tracks[2].key_detected);
    k.sound = 1; // sound B: not shown yet
    k.root_note = 40;
    (void)fold_event(s, Event::make_key(k));
    REQUIRE(s.tracks[2].root_note == 57);

    REQUIRE(fold_event(s, Event::make_voice_count(7)) == pun::ui::dirty_cpu);
    REQUIRE(fold_event(s, Event::make_voice_count(7)) == pun::ui::dirty_none);
    (void)fold_event(s, Event::make_cpu_load(0.3f));
    (void)fold_event(s, Event::make_cpu_load(0.6f));
    (void)fold_event(s, Event::make_cpu_load(0.2f));
    REQUIRE(s.cpu.last == 0.2f);
    REQUIRE(s.cpu.window_worst == 0.6f);
}

TEST_CASE("view state: scene launch and position")
{
    ViewState s;
    (void)fold_event(s, Event::make_scene_launch(SceneLaunchEvent{4, ClipLaunchKind::pending, 2, 0}));
    REQUIRE(s.scene.launch_pending);
    REQUIRE(s.scene.pending == 4);
    (void)fold_event(s, Event::make_scene_launch(SceneLaunchEvent{4, ClipLaunchKind::started, 0, 0}));
    REQUIRE(s.scene.playing == 4);
    REQUIRE_FALSE(s.scene.launch_pending);
    (void)fold_event(s, Event::make_scene_position(ScenePositionEvent{4, 3, 8}));
    REQUIRE(s.scene.bar == 3);
    REQUIRE(s.scene.bars == 8);
    (void)fold_event(s, Event::make_scene_launch(SceneLaunchEvent{0, ClipLaunchKind::pending, 2, 0}));
    REQUIRE(s.scene.stop_all_pending);
    (void)fold_event(s, Event::make_scene_launch(SceneLaunchEvent{4, ClipLaunchKind::stopped, 0, 0}));
    REQUIRE(s.scene.playing == 0);
    REQUIRE_FALSE(s.scene.launch_pending);
}

TEST_CASE("view model: drains the engine, passes each event to the tap, sends commands")
{
    Engine engine;
    engine.prepare(48000.0, 512);
    std::vector<pun::engine::Command> sent;
    ViewModel model(engine, [&](const pun::engine::Command& c) {
        sent.push_back(c);
        return engine.push_command(c);
    });
    std::size_t tapped = 0;
    model.set_event_tap([&](const Event&) { ++tapped; });

    REQUIRE(model.play());
    REQUIRE(sent.size() == 1);
    REQUIRE(sent[0].type == pun::engine::CommandType::transport);

    // Two seconds of audio: the transport arms, then plays on the bar line.
    std::array<float, 512> left{};
    std::array<float, 512> right{};
    float* outputs[] = {left.data(), right.data()};
    for (int block = 0; block < 2 * 48000 / 512; ++block) {
        engine.render(outputs, 2, 512);
    }
    engine.post_cpu_load(0.25f, 0);
    const auto dirty = model.update(0.0);
    REQUIRE((dirty & pun::ui::dirty_transport) != 0);
    REQUIRE(model.last_drained() > 0);
    REQUIRE(tapped == model.last_drained());
    REQUIRE(model.state().events == tapped);
    REQUIRE(model.state().transport.playing);
    REQUIRE(model.state().track_count == std::min(engine.track_count(), pun::ui::max_tracks));
    REQUIRE(model.state().cpu.last == 0.25f);
    REQUIRE(model.state().cpu.worst == 0.0f); // the first second is still running

    // The CPU readout is the worst of each second.
    REQUIRE(model.update(1000.0) & pun::ui::dirty_cpu);
    REQUIRE(model.state().cpu.worst == 0.25f);

    // Nothing new: nothing drained, nothing dirty.
    REQUIRE(model.update(1016.0) == pun::ui::dirty_none);
    REQUIRE(model.last_drained() == 0);

    // Selection is polled.
    if (engine.track_count() > 1) {
        REQUIRE(model.select_track(1));
        REQUIRE((model.update(1032.0) & pun::ui::dirty_selection) != 0);
        REQUIRE(model.state().selected == 1);
    }

    REQUIRE(model.toggle_play()); // playing: STOP
    REQUIRE(sent.back().type == pun::engine::CommandType::transport);
    REQUIRE(model.set_tempo(500.0));
    REQUIRE(sent.back().payload.set_tempo.bpm == 300.0); // 0070's range
}

TEST_CASE("view model: the CLICK settings and the count-in are polled into state().click")
{
    Engine engine;
    engine.prepare(48000.0, 512);
    ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    REQUIRE_FALSE(model.state().click.on);
    REQUIRE(model.state().click.level_db == -6.0f);
    REQUIRE_FALSE(model.state().click.route_main);
    REQUIRE(model.state().click.count_in_bars == 0);

    model.toggle_click();
    REQUIRE(model.set_click_level_db(-12.0f));
    model.set_click_route_main(true);
    REQUIRE(model.set_count_in_bars(1));
    REQUIRE_FALSE(model.set_count_in_bars(3));
    REQUIRE((model.update(16.0) & pun::ui::dirty_click) != 0);
    REQUIRE(model.state().click.on);
    REQUIRE(model.state().click.level_db == -12.0f);
    REQUIRE(model.state().click.route_main);
    REQUIRE_FALSE(model.state().click.on_cue);
    REQUIRE(model.state().click.count_in_bars == 1);
    REQUIRE(model.update(32.0) == pun::ui::dirty_none);

    // PLAY: the count-in runs (armed), its clicks counting down.
    REQUIRE(model.play());
    std::array<float, 512> left{};
    std::array<float, 512> right{};
    float* outputs[] = {left.data(), right.data()};
    for (int block = 0; block < 3; ++block) {
        engine.render(outputs, 2, 512);
    }
    (void)model.update(48.0);
    REQUIRE(model.state().transport.armed);
    REQUIRE(model.state().click.count_in_left > 0);
}
