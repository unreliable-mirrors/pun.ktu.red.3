// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SHAPE's waveform as a JUCE component (issue #82): it takes no keyboard
// focus; the wave image comes from the peaks worker; outside S..E is drawn
// at 40%; dragging the S tab moves the engine's S live, free (SHIFT: the
// 1/16 snap, also when pressed mid-drag; ADR 0126), dragging E and the
// envelope's A as well; a tap on a tab changes nothing. Driven through a real window's peer, like SOUND IN's.

#include "Shape.h"
#include "Theme.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <utility>
#include <vector>

using Catch::Approx;
using pun::app::ShapeComponent;
using pun::engine::SoundSlot;

TEST_CASE("shape ui: the wave, 40% outside S..E, dragging S / E / A moves the engine live; no focus",
          "[ui][shape][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    constexpr double rate = 48000.0;
    pun::engine::Engine engine;
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // A 4-bar take at 120 BPM (a bar = 96000 frames), trimmed to bars 2-4.
    std::vector<float> v(384000);
    for (std::size_t i = 0; i < v.size(); ++i) {
        v[i] = static_cast<float>(0.8 * std::sin(2.0 * 3.14159265358979 * 100.0 * static_cast<double>(i) / rate));
    }
    pun::engine::SamplerZone z;
    z.source = pun::engine::Sample::make_mono(rate, v);
    z.sample = z.source;
    z.shape.mode = pun::engine::TimeMode::bars;
    z.shape.bars = 3.0;
    z.shape.start = 96000;
    z.amp.attack_seconds = 0.5;
    REQUIRE(model.publish_zone(0, z));

    juce::Component window;
    ShapeComponent shape(model);
    shape.setSize(960, 372);
    window.setSize(960, 372);
    window.addAndMakeVisible(shape);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    CHECK_FALSE(shape.getWantsKeyboardFocus());

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        const auto dirty = model.update(now);
        shape.tick(dirty, now);
    };
    frame();
    REQUIRE(shape.sounds()[0].present);
    REQUIRE(shape.sounds()[0].shapeable);
    REQUIRE(pun::test::pump_messages_until(
        [&] {
            frame();
            return shape.wave_ready(0);
        },
        std::chrono::seconds(10)));
    // Issue #97: the take arrives fitted to S..E; this case draws and drags
    // over the whole sound.
    shape.set_view(0, pun::ui::whole_view(384000));

    // Painted: the wave in green inside S..E, at 40% outside.
    const auto& strip = shape.shape_layout().strips[0];
    const auto x_of = [&](double f) {
        return static_cast<int>(std::lround(pun::ui::frame_x(strip.wave, 384000, f)));
    };
    {
        juce::Image img(juce::Image::ARGB, 960, 372, true, juce::SoftwareImageType());
        juce::Graphics g(img);
        shape.paintEntireComponent(g, false);
        const int mid = strip.wave.y + strip.wave.h / 2;
        const auto inside = img.getPixelAt(x_of(200000), mid);
        const auto outside = img.getPixelAt(x_of(40000), mid);
        CHECK(inside.getGreen() > 200);
        CHECK(outside.getGreen() < 140);
        CHECK(outside.getGreen() > 60);
    }

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, bool down, juce::ModifierKeys extra = {}) {
        time += 20;
        const auto mods = down ? extra.withFlags(juce::ModifierKeys::leftButtonModifier) : extra;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                              time);
    };
    // The keys held come from JUCE's current modifiers (a real SHIFT sets them).
    const auto drag = [&](juce::Point<int> from, juce::Point<int> to, juce::ModifierKeys extra = {}) {
        juce::ModifierKeys::currentModifiers = extra;
        mouse(from, true, extra);
        frame();
        for (int k = 1; k <= 8; ++k) {
            mouse(from + (to - from) * k / 8, true, extra);
            frame();
        }
        mouse(to, false, extra);
        juce::ModifierKeys::currentModifiers = juce::ModifierKeys();
        frame();
    };
    const int tabs_y = strip.top_tabs.y + 22;

    // A tap on S: nothing moves.
    mouse({x_of(96000), tabs_y}, true);
    mouse({x_of(96000), tabs_y}, false);
    frame();
    CHECK(engine.track_zone(0)->shape.start == 96000);

    // S dragged left by most of a bar: free (ADR 0126), under the pointer
    // (400 frames a px here).
    drag({x_of(96000), tabs_y}, {x_of(10000), tabs_y});
    const auto s = engine.track_zone(0)->shape.start;
    CHECK(std::llabs(s - 10000) <= 1000);
    CHECK(model.shape().zone.shape.start == s);
    CHECK(shape.dragging().handle == pun::ui::Handle::none);

    // With SHIFT: the nearest 1/16 (6000 frames at 120 BPM), not the bar line.
    const juce::ModifierKeys shift(juce::ModifierKeys::shiftModifier);
    drag({x_of(static_cast<double>(s)), tabs_y}, {x_of(31000), tabs_y}, shift);
    CHECK(engine.track_zone(0)->shape.start == 30000);

    // E: from the end (whole sound) towards bar 3, free; SHIFT pressed while
    // the handle is held still snaps it at once (to 288000), and let go
    // frees it again.
    {
        const juce::Point<int> from{x_of(384000) - 2, tabs_y};
        const juce::Point<int> to{x_of(290000), tabs_y};
        mouse(from, true);
        frame();
        for (int k = 1; k <= 8; ++k) {
            mouse(from + (to - from) * k / 8, true);
            frame();
        }
        const auto free_end = model.shape().zone.shape.end;
        CHECK(std::llabs(free_end - 290000) <= 2000); // a few px off: the press's offset, the rounding
        CHECK(free_end != 288000);
        juce::ModifierKeys::currentModifiers = shift;
        frame();
        CHECK(model.shape().zone.shape.end == 288000);
        juce::ModifierKeys::currentModifiers = juce::ModifierKeys();
        frame();
        CHECK(model.shape().zone.shape.end == free_end);
        juce::ModifierKeys::currentModifiers = shift;
        frame();
        mouse(to, false, shift);
        juce::ModifierKeys::currentModifiers = juce::ModifierKeys();
        frame();
    }
    CHECK(engine.track_zone(0)->shape.end == 288000);

    // The envelope's A, to the right by about half a second.
    const auto a = shape.sounds()[0];
    const auto geo = pun::ui::envelope_geometry(model.shape().zone.amp, a);
    const juce::Point<int> a_at(x_of(geo.a[0]), static_cast<int>(std::lround(pun::ui::level_y(strip.wave, 1.0))));
    drag(a_at, a_at + juce::Point<int>(x_of(geo.a[0] + 0.5 * rate * a.readout.speed) - a_at.x, 0));
    CHECK(engine.track_zone(0)->amp.attack_seconds == Approx(1.0).margin(0.05));

    CHECK_FALSE(shape.hasKeyboardFocus(true));
    window.removeFromDesktop();
}

TEST_CASE("shape ui: the controls drive the engine through a real window; MIDI learn picks a control; no focus",
          "[ui][shape][desktop]")
{
    using pun::ui::ShapeCtl;
    juce::ScopedJuceInitialiser_GUI juce_init;
    constexpr double rate = 48000.0;
    pun::engine::Engine engine;
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    std::vector<float> v(384000);
    for (std::size_t i = 0; i < v.size(); ++i) {
        v[i] = static_cast<float>(0.8 * std::sin(2.0 * 3.14159265358979 * 100.0 * static_cast<double>(i) / rate));
    }
    pun::engine::SamplerZone z;
    z.source = pun::engine::Sample::make_mono(rate, v);
    z.sample = z.source;
    z.shape.mode = pun::engine::TimeMode::bars;
    z.shape.bars = 4.0;
    REQUIRE(model.publish_zone(0, z));

    // 1920's SOUND block: every control on one page.
    juce::Component window;
    ShapeComponent shape(model);
    shape.setSize(1440, 652);
    window.setSize(1440, 652);
    window.addAndMakeVisible(shape);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        shape.tick(model.update(now), now);
    };
    frame();
    REQUIRE(shape.controls().pages() == 1);

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, bool down) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(),
                              down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                              time);
    };
    const auto centre = [&](ShapeCtl c) {
        auto* control = shape.controls().control(c);
        REQUIRE(control != nullptr);
        REQUIRE(control->isShowing());
        CHECK_FALSE(control->getWantsKeyboardFocus());
        return window.getLocalPoint(control, control->getLocalBounds().getCentre());
    };
    const auto tap = [&](ShapeCtl c) {
        const auto at = centre(c);
        mouse(at, true);
        mouse(at, false);
        frame();
        frame();
    };

    // The loop on: the engine's zone loops (the last bar), P-P then plays.
    tap(ShapeCtl::loop_on);
    REQUIRE(engine.track_zone(0)->loop.on);
    CHECK(engine.track_zone(0)->loop.start == 288000);
    // Direction: FWD -> REV -> P-P.
    tap(ShapeCtl::direction);
    tap(ShapeCtl::direction);
    CHECK(engine.track_zone(0)->direction == pun::engine::PlayDirection::ping_pong);
    CHECK(shape.controls().states()[static_cast<std::size_t>(ShapeCtl::direction)].struck.empty());
    // The filter on (LP), its cutoff dragged down.
    tap(ShapeCtl::filter_type);
    CHECK(engine.track_zone(0)->filter.type == pun::engine::FilterType::low_pass);
    {
        const auto from = centre(ShapeCtl::cutoff);
        mouse(from, true);
        for (int k = 1; k <= 10; ++k) {
            mouse(from + juce::Point<int>(0, 10 * k), true);
            frame();
        }
        mouse(from + juce::Point<int>(0, 100), false);
        frame();
    }
    const double cutoff = engine.track_zone(0)->filter.cutoff_hz;
    CHECK(cutoff < 2000.0);
    CHECK(cutoff > 100.0);
    // TIME to S: the snap is ZERO-X now (it follows the mode).
    tap(ShapeCtl::time_mode);
    CHECK(engine.track_zone(0)->shape.mode == pun::engine::TimeMode::seconds);
    CHECK(shape.sounds()[0].snap == pun::engine::TrimSnap::zero_x);
    // The tape on.
    tap(ShapeCtl::tape_on);
    CHECK(engine.track_zone(0)->tape.on);

    // MIDI learn: a tap picks the control (and changes nothing).
    pun::ui::LearnSession learn;
    shape.set_learn(&learn);
    learn.start();
    frame();
    tap(ShapeCtl::reso);
    CHECK(learn.target() == "shape_reso");
    CHECK(engine.track_zone(0)->filter.resonance == 0.0f);
    // A learned CC (a value action) sets the knob from its value.
    pun::engine::AppAction cc;
    cc.name = "shape_reso";
    cc.continuous = true;
    cc.value = 0.5f;
    shape.perform(cc);
    frame();
    CHECK(engine.track_zone(0)->filter.resonance == Approx(0.5f));
    learn.stop();

    CHECK_FALSE(shape.hasKeyboardFocus(true));
    window.removeFromDesktop();
}

TEST_CASE("shape ui: REC A, KEEP A and LOAD A drive the take into A through a real window (issue #102)",
          "[ui][shape][desktop]")
{
    using pun::ui::ShapeCtl;
    juce::ScopedJuceInitialiser_GUI juce_init;
    constexpr double rate = 48000.0;
    pun::engine::Engine engine;
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    std::vector<float> v(96000);
    for (std::size_t i = 0; i < v.size(); ++i) {
        v[i] = static_cast<float>(0.8 * std::sin(2.0 * 3.14159265358979 * 100.0 * static_cast<double>(i) / rate));
    }
    pun::engine::SamplerZone z;
    z.source = pun::engine::Sample::make_mono(rate, v);
    z.sample = z.source;
    REQUIRE(model.publish_zone(0, z));

    // The controls alone, over 1920's SHAPE block (1440 x 652): all on one page.
    juce::Component window;
    pun::app::ShapeControls controls(model);
    controls.setSize(1440, 652);
    window.setSize(1440, 652);
    window.addAndMakeVisible(controls);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    std::vector<pun::engine::SoundSlot> loads;
    controls.on_load_into = [&](pun::engine::SoundSlot into) { loads.push_back(into); };

    double now = 0.0;
    std::vector<float> l(512), r(512);
    const auto frame = [&] {
        float* out[] = {l.data(), r.data()};
        engine.render(out, 2, 512); // the commands reach the audio side
        now += 20.0;
        (void)model.update(now);
        controls.update(*model.track_zone(0), true, 0, {});
    };
    frame();
    REQUIRE(controls.pages() == 1);
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto tap = [&](ShapeCtl c) {
        auto* control = controls.control(c);
        REQUIRE(control != nullptr);
        REQUIRE(control->isShowing());
        CHECK_FALSE(control->getWantsKeyboardFocus());
        const auto at = window.getLocalPoint(control, control->getLocalBounds().getCentre()).toFloat();
        for (const bool down : {true, false}) {
            time += 20;
            pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at,
                                  down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier)
                                       : juce::ModifierKeys(),
                                  juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                                  time);
        }
        frame();
        frame();
    };
    const auto state = [&](ShapeCtl c) { return controls.states()[static_cast<std::size_t>(c)]; };

    // REC A: a take into A runs; its tile is lit, B's reads STOP.
    tap(ShapeCtl::rec_into_a);
    CHECK(model.state().tracks[0].take_recording);
    CHECK(model.state().tracks[0].take_rec_into == 0);
    CHECK(state(ShapeCtl::rec_into_a).active);
    CHECK(state(ShapeCtl::rec_into_a).text.rfind("STOP ", 0) == 0);
    CHECK(state(ShapeCtl::rec_into_b).text == "STOP");
    // Again: it stops; no source here, so nothing is kept and A stays.
    const auto takes_nothing = model.state().tracks[0].takes_nothing;
    tap(ShapeCtl::rec_into_a);
    CHECK_FALSE(model.state().tracks[0].take_recording);
    CHECK(model.state().tracks[0].takes_nothing == takes_nothing + 1);
    CHECK(engine.track_zone(0)->source == z.source);
    CHECK(state(ShapeCtl::rec_into_a).text == "REC");

    // KEEP A 2: armed for A, the A tile lit, not B's.
    tap(ShapeCtl::keep_into_a_2);
    CHECK(model.state().tracks[0].take_armed);
    CHECK(model.state().tracks[0].take_keep_into == 0);
    CHECK(state(ShapeCtl::keep_into_a_2).active);
    CHECK_FALSE(state(ShapeCtl::keep_into_b_2).active);

    // LOAD A: the frame is asked for RECENT SOUNDS into A.
    tap(ShapeCtl::load_into_a);
    REQUIRE(loads.size() == 1);
    CHECK(loads[0] == pun::engine::SoundSlot::a);

    // MIDI learn: a tap picks the control.
    pun::ui::LearnSession learn;
    controls.set_learn(&learn);
    learn.start();
    frame();
    tap(ShapeCtl::keep_into_a_4);
    CHECK(learn.target() == "shape_keep_into_a_4");
    learn.stop();
    CHECK_FALSE(controls.hasKeyboardFocus(true));
    window.removeFromDesktop();
}

TEST_CASE("shape ui: holding S, E or a loop marker auditions its region through the engine (issue #106)",
          "[ui][shape][audition][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    constexpr double rate = 48000.0;
    constexpr std::int64_t frames = 192000;
    pun::engine::Engine engine;
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // Distinct values frame by frame, so the block's first frame tells where
    // the audition reads.
    std::vector<float> v(static_cast<std::size_t>(frames));
    for (std::size_t i = 0; i < v.size(); ++i) {
        v[i] = static_cast<float>(0.5 * std::sin(0.0123 * static_cast<double>(i)) +
                                  0.2 * std::sin(0.71 * static_cast<double>(i)));
    }
    pun::engine::SamplerZone z;
    z.source = pun::engine::Sample::make_mono(rate, v);
    z.sample = z.source;
    z.shape.mode = pun::engine::TimeMode::seconds;
    z.shape.start = 24000;
    z.shape.end = 168000;
    z.loop.on = true;
    z.loop.start = 48000;
    z.loop.end = 96000;
    z.loop.crossfade_ms = 10.0;
    z.amp.attack_seconds = 1.0; // A at frame 72000, clear of the tabs
    REQUIRE(model.publish_zone(0, z));
    REQUIRE(engine.wait_for_shape(std::chrono::seconds(10))); // the shaped sound is live

    juce::Component window;
    ShapeComponent shape(model);
    shape.setSize(960, 220);
    window.setSize(960, 220);
    window.addAndMakeVisible(shape);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    // A frame: the view model, SHAPE's tick (it pushes the audition), then a
    // block, so the commands reach the audio side.
    double now = 0.0;
    std::vector<float> l(512), r(512);
    const auto frame = [&] {
        now += 20.0;
        shape.tick(model.update(now), now);
        float* out[] = {l.data(), r.data()};
        engine.render(out, 2, 512);
    };
    frame();
    frame();
    REQUIRE(shape.sounds()[0].shapeable);
    shape.set_view(0, pun::ui::whole_view(frames));
    const auto& strip = shape.shape_layout().strips[0];
    const auto x_of = [&](double f) {
        return static_cast<int>(std::lround(pun::ui::frame_x(strip.wave, frames, f)));
    };
    const int tabs_y = strip.top_tabs.y + strip.top_tabs.h / 2;
    const int loop_y = strip.bottom_tabs.y + strip.bottom_tabs.h / 2;
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, bool down) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(),
                              down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                              time);
    };
    const auto& audition = model.trim_audition();
    CHECK_FALSE(engine.audition_playing());
    CHECK(shape.hearing().isEmpty());

    // S grabbed: S..E loops from S, raw; the SNAP line reads HEARING ON MAIN.
    const juce::Point<int> s_at{x_of(24000), tabs_y};
    mouse(s_at, true);
    CHECK(audition.held());
    CHECK_FALSE(audition.sent()); // pushed at the tick, not on the event
    frame();
    REQUIRE(audition.sent());
    CHECK(audition.sent()->region.start == 24000);
    CHECK(audition.sent()->region.end == 168000);
    CHECK(audition.sent()->region.crossfade == 0.0);
    CHECK(engine.audition_playing());
    CHECK(l[0] == v[24000]);
    frame();
    CHECK(shape.hearing() == "HEARING ON MAIN");

    // Dragged left: each frame moves the region to the zone's newest S, and
    // the read jumps there.
    const juce::Point<int> s_to{x_of(12000), tabs_y};
    for (int k = 1; k <= 6; ++k) {
        mouse(s_at + (s_to - s_at) * k / 6, true);
        mouse(s_at + (s_to - s_at) * k / 6 + juce::Point<int>(0, 1), true); // two events, one push
        frame();
        CHECK(audition.in_sync());
        CHECK(audition.sent()->region.start == model.shape().zone.shape.start);
    }
    const auto s = model.shape().zone.shape.start;
    CHECK(std::llabs(s - 12000) <= 1000);
    CHECK(l[0] == v[static_cast<std::size_t>(s)]);
    // Let go: it stops (a 5 ms fade), the line goes.
    mouse(s_to, false);
    CHECK_FALSE(audition.held());
    frame();
    frame();
    CHECK_FALSE(audition.sent());
    CHECK_FALSE(engine.audition_playing());
    CHECK(shape.hearing().isEmpty());

    // E grabbed: S..E too.
    mouse({x_of(168000), tabs_y}, true);
    frame();
    REQUIRE(audition.sent());
    CHECK(audition.sent()->region.start == s);
    CHECK(audition.sent()->region.end == 168000);
    mouse({x_of(168000), tabs_y}, false);
    frame();
    frame();
    CHECK_FALSE(engine.audition_playing());

    // A loop marker: the loop region with its X-Fade (10 ms: 480 frames).
    mouse({x_of(48000), loop_y}, true);
    frame();
    REQUIRE(audition.sent());
    CHECK(audition.sent()->region.start == 48000);
    CHECK(audition.sent()->region.end == 96000);
    CHECK(audition.sent()->region.crossfade == Approx(480.0));
    CHECK(engine.audition_playing());
    CHECK(l[0] == v[48000]);
    // Another track selected mid-drag: the drag ends, the audition stops.
    REQUIRE(model.select_track(1));
    frame();
    frame();
    CHECK(shape.dragging().handle == pun::ui::Handle::none);
    CHECK_FALSE(audition.held());
    frame();
    CHECK_FALSE(audition.sent());
    CHECK_FALSE(engine.audition_playing());
    mouse({x_of(48000), loop_y}, false);
    REQUIRE(model.select_track(0));
    frame();
    frame();
    shape.set_view(0, pun::ui::whole_view(frames));

    // SHAPE hidden mid-drag: it stops too.
    mouse({x_of(168000), tabs_y}, true);
    frame();
    CHECK(engine.audition_playing());
    shape.setVisible(false);
    CHECK_FALSE(audition.held());
    frame();
    frame();
    CHECK_FALSE(engine.audition_playing());
    mouse({x_of(168000), tabs_y}, false);
    shape.setVisible(true);
    frame();

    // The envelope's A and a MIDI CC on S: no audition.
    const auto geo = pun::ui::envelope_geometry(model.shape().zone.amp, shape.sounds()[0]);
    mouse({x_of(geo.a[0]), static_cast<int>(std::lround(pun::ui::level_y(strip.wave, 1.0)))}, true);
    CHECK(shape.dragging().handle == pun::ui::Handle::attack);
    frame();
    CHECK_FALSE(audition.held());
    CHECK_FALSE(engine.audition_playing());
    mouse({x_of(geo.a[0]), static_cast<int>(std::lround(pun::ui::level_y(strip.wave, 1.0)))}, false);
    frame();
    pun::engine::AppAction cc;
    cc.name = pun::ui::shape_handle_action_name(pun::ui::Handle::start, SoundSlot::a);
    cc.continuous = true;
    cc.value = 0.05f;
    shape.perform(cc);
    frame();
    CHECK(model.shape().zone.shape.start != s); // it moved
    CHECK_FALSE(audition.held());
    CHECK_FALSE(engine.audition_playing());
    window.removeFromDesktop();
}

TEST_CASE("shape ui: the AMP | FILTER switch shows and edits the filter's envelope and VEL; learn; free knob (issue #152)",
          "[ui][shape][desktop]")
{
    using pun::app::ShapeControls;
    using pun::ui::EnvView;
    using pun::ui::ShapeCtl;
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    std::vector<float> v(96000, 0.25f);
    pun::engine::SamplerZone zone;
    zone.source = pun::engine::Sample::make_mono(48000.0, v);
    zone.sample = zone.source;
    zone.filter.type = pun::engine::FilterType::low_pass;
    zone.amp = {0.08, 0.6, 0.6f, 1.2};

    // The controls alone, over 1920's SHAPE block (ADR 0466: TRACK beside SOURCE).
    juce::Component window;
    ShapeControls controls(model);
    const int h = 652;
    controls.setSize(1440, h);
    window.setSize(1440, h);
    window.addAndMakeVisible(controls);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    int edits = 0;
    controls.on_edit = [&](const pun::engine::SamplerZone& z, const pun::ui::UndoTag&) {
        zone = z;
        ++edits;
    };
    std::vector<EnvView> views;
    controls.on_env_view = [&](EnvView e) { views.push_back(e); };
    const auto update = [&] { controls.update(zone, true, 0, {}); };
    update();

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, bool down) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(),
                              down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                              time);
    };
    const auto showing = [&](ShapeCtl c) { return controls.control(c)->isShowing(); };
    const auto centre = [&](ShapeCtl c) {
        auto* control = controls.control(c);
        REQUIRE(control != nullptr);
        REQUIRE(control->isShowing());
        CHECK_FALSE(control->getWantsKeyboardFocus());
        return window.getLocalPoint(control, control->getLocalBounds().getCentre());
    };
    const auto tap = [&](ShapeCtl c) {
        const auto at = centre(c);
        mouse(at, true);
        mouse(at, false);
        update();
    };

    // AMP first: the amp's tiles, no VEL.
    CHECK(controls.env_view() == EnvView::amp);
    CHECK(showing(ShapeCtl::envelope));
    CHECK(showing(ShapeCtl::attack));
    CHECK_FALSE(showing(ShapeCtl::filter_attack));
    CHECK_FALSE(showing(ShapeCtl::filter_vel));
    const auto attack_bounds = controls.control(ShapeCtl::attack)->getBounds();

    // A tap on the switch: FILTER, its tiles in the same places, VEL beside.
    tap(ShapeCtl::envelope);
    CHECK(controls.env_view() == EnvView::filter);
    CHECK(views == std::vector<EnvView>{EnvView::filter});
    CHECK(edits == 0); // no zone edit
    CHECK(controls.states()[static_cast<std::size_t>(ShapeCtl::envelope)].index == 1);
    CHECK_FALSE(showing(ShapeCtl::attack));
    CHECK(showing(ShapeCtl::filter_attack));
    CHECK(showing(ShapeCtl::filter_vel));
    CHECK(controls.control(ShapeCtl::filter_attack)->getBounds() == attack_bounds);

    // Dragging the filter's Attack up lengthens it; the amp's stays.
    {
        const auto from = centre(ShapeCtl::filter_attack);
        mouse(from, true);
        for (int k = 1; k <= 8; ++k) {
            mouse(from - juce::Point<int>(0, 8 * k), true);
        }
        mouse(from - juce::Point<int>(0, 64), false);
        update();
    }
    CHECK(edits > 0);
    CHECK(zone.filter.envelope.attack_seconds > pun::engine::FilterSettings::default_envelope.attack_seconds);
    CHECK(zone.amp.attack_seconds == Approx(0.08));

    // A learned CC on VEL sets it (0-100%), in either view; the free knob
    // reads it back.
    pun::engine::AppAction cc;
    cc.name = "shape_filter_vel";
    cc.continuous = true;
    cc.value = 0.5f;
    controls.perform(*pun::ui::parse_shape_action(cc.name), cc);
    update();
    CHECK(zone.filter.env_velocity == Approx(0.5f));
    REQUIRE(controls.knob_normal(ShapeCtl::filter_vel).has_value());
    CHECK(*controls.knob_normal(ShapeCtl::filter_vel) == Approx(0.5f));
    auto* vel = dynamic_cast<pun::app::ValueControl*>(controls.control(ShapeCtl::filter_vel));
    REQUIRE(vel != nullptr);
    CHECK(vel->knob_action() == "shape_filter_vel"); // a free-knob, assign and bracket target

    // MIDI learn: a tap picks the filter's tile (it changes nothing).
    pun::ui::LearnSession learn;
    controls.set_learn(&learn);
    learn.start();
    update();
    const auto before = zone.filter.envelope;
    tap(ShapeCtl::filter_decay);
    CHECK(learn.target() == "shape_filter_decay");
    tap(ShapeCtl::envelope);
    CHECK(learn.target() == "shape_envelope");
    CHECK(controls.env_view() == EnvView::filter); // picked, not flipped
    CHECK(zone.filter.envelope == before);
    learn.stop();
    update();

    // The learned switch: a press goes on to FM (issue #171), the next to
    // PITCH (issue #358), the next back to AMP.
    pun::engine::AppAction press;
    press.name = "shape_envelope";
    press.pressed = true;
    controls.perform(*pun::ui::parse_shape_action(press.name), press);
    update();
    CHECK(controls.env_view() == EnvView::fm);
    controls.perform(*pun::ui::parse_shape_action(press.name), press);
    update();
    CHECK(controls.env_view() == EnvView::pitch); // issue #358
    controls.perform(*pun::ui::parse_shape_action(press.name), press);
    update();
    CHECK(controls.env_view() == EnvView::amp);
    CHECK(showing(ShapeCtl::attack));
    CHECK_FALSE(showing(ShapeCtl::filter_vel));
    CHECK(views == std::vector<EnvView>{EnvView::filter, EnvView::fm, EnvView::pitch, EnvView::amp});

    CHECK_FALSE(controls.hasKeyboardFocus(true));
    window.removeFromDesktop();
}

TEST_CASE("shape ui: at 400 and 1280 the Sound toggle goes to B with no B; REC B records into B; back to A (issue #447)",
          "[ui][shape][desktop]")
{
    using pun::ui::ShapeCtl;
    juce::ScopedJuceInitialiser_GUI juce_init;
    constexpr double rate = 48000.0;
    // SHAPE's block with the bottom row at 400 (1440 x 472, one lane) and at
    // 1280 (960 x 372, pages: the A-B page first).
    for (const auto& [w, h] : {std::pair{1440, 472}, std::pair{960, 372}}) {
        INFO("SHAPE " << w << " x " << h);
        pun::engine::EngineConfig config;
        config.sound_shaper.background = false;
        config.key_analyzer.background = false;
        config.take_copier_background = false;
        pun::engine::Engine engine(config);
        engine.prepare(rate, 512);
        pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
        std::vector<float> v(48000);
        for (std::size_t i = 0; i < v.size(); ++i) {
            v[i] = static_cast<float>(0.8 * std::sin(2.0 * 3.14159265358979 * 100.0 * static_cast<double>(i) / rate));
        }
        pun::engine::SamplerZone z; // A only
        z.source = pun::engine::Sample::make_mono(rate, v);
        z.sample = z.source;
        REQUIRE(model.publish_zone(0, z));
        REQUIRE(engine.set_track_source(0, pun::engine::TrackSource::mono(0)));
        REQUIRE(engine.set_take_length(0, 1).fits);

        juce::Component window;
        pun::app::ShapeControls controls(model);
        controls.setSize(w, h);
        window.setSize(w, h);
        window.addAndMakeVisible(controls);
        pun::test::show_on_desktop(window);
        auto* peer = window.getPeer();
        REQUIRE(peer != nullptr);
        std::vector<pun::engine::SoundSlot> loads;
        controls.on_load_into = [&](pun::engine::SoundSlot into) { loads.push_back(into); };

        // A frame: a 220 Hz tone on input 0, the take copier, the model, the controls.
        double now = 0.0;
        std::int64_t played = 0;
        std::vector<float> in(512), l(512), r(512);
        const auto frame = [&] {
            for (std::size_t i = 0; i < in.size(); ++i) {
                in[i] = 0.5f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 220.0 *
                                                            static_cast<double>(played + static_cast<std::int64_t>(i)) / rate));
            }
            const float* inputs[] = {in.data()};
            float* outputs[] = {l.data(), r.data()};
            engine.render(inputs, 1, outputs, 2, 512);
            played += 512;
            (void)engine.copy_takes();
            now += 20.0;
            (void)model.update(now);
            controls.update(*model.track_zone(0), true, 0, {});
        };
        const auto run_to = [&](double seconds) {
            while (static_cast<double>(played) < seconds * rate) {
                frame();
            }
        };
        frame();
        juce::int64 time = juce::Time::currentTimeMillis();
        const auto tap = [&](ShapeCtl c) {
            auto* control = controls.control(c);
            REQUIRE(control != nullptr);
            REQUIRE(control->isShowing());
            const auto at = window.getLocalPoint(control, control->getLocalBounds().getCentre()).toFloat();
            for (const bool down : {true, false}) {
                time += 20;
                pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at,
                                      down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier)
                                           : juce::ModifierKeys(),
                                      juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                                      time);
            }
            frame();
            frame();
        };
        const auto state = [&](ShapeCtl c) { return controls.states()[static_cast<std::size_t>(c)]; };
        const auto showing = [&](ShapeCtl c) {
            const auto* control = controls.control(c);
            return control != nullptr && control->isShowing();
        };

        // A first: A's row, the toggle reading A, not dimmed.
        REQUIRE(showing(ShapeCtl::sound));
        CHECK(state(ShapeCtl::sound).index == 0);
        CHECK(state(ShapeCtl::sound).reason.empty());
        CHECK(showing(ShapeCtl::rec_into_a));
        CHECK_FALSE(showing(ShapeCtl::rec_into_b));

        // The toggle: B with no B. B's row (REC B, KEEP B, LOAD B, OSC B),
        // SOURCE's ghost, the toggle reading B.
        tap(ShapeCtl::sound);
        CHECK(controls.target() == pun::engine::SoundSlot::b);
        CHECK(controls.sound_view().empty_b);
        CHECK(state(ShapeCtl::sound).index == 1);
        CHECK(state(ShapeCtl::sound).reason.empty());
        for (const auto c : {ShapeCtl::rec_into_b, ShapeCtl::keep_into_b_1, ShapeCtl::keep_into_b_4,
                             ShapeCtl::load_into_b, ShapeCtl::osc_into_b}) {
            INFO(pun::ui::shape_ctl_spec(c).name);
            CHECK(showing(c));
        }
        CHECK_FALSE(showing(ShapeCtl::rec_into_a));
        CHECK_FALSE(showing(ShapeCtl::remove_b));
        CHECK_FALSE(showing(ShapeCtl::play));
        // Frames later it is still on B (no B doesn't send it back).
        frame();
        frame();
        CHECK(controls.target() == pun::engine::SoundSlot::b);

        // LOAD B: the frame is asked for RECENT SOUNDS into B.
        tap(ShapeCtl::load_into_b);
        REQUIRE(loads.size() == 1);
        CHECK(loads[0] == pun::engine::SoundSlot::b);

        // REC B: a take into B runs; again, past bar 1, it stops; kept at
        // the bar line, B is the take and the toggle stays on B.
        tap(ShapeCtl::rec_into_b);
        CHECK(model.state().tracks[0].take_recording);
        CHECK(model.state().tracks[0].take_rec_into == 1);
        run_to(2.5);
        tap(ShapeCtl::rec_into_b);
        run_to(4.2);
        REQUIRE(pun::engine::has_sound(*model.track_zone(0), pun::engine::SoundSlot::b));
        CHECK(engine.track_zone(0)->sample == z.sample); // A untouched
        CHECK(controls.target() == pun::engine::SoundSlot::b);
        CHECK_FALSE(controls.sound_view().empty_b);
        CHECK(controls.sound_view().b);
        CHECK(state(ShapeCtl::sound).index == 1);
        CHECK(showing(ShapeCtl::remove_b));
        CHECK(showing(ShapeCtl::rec_into_b));

        // Back to A.
        tap(ShapeCtl::sound);
        CHECK(controls.target() == pun::engine::SoundSlot::a);
        CHECK(state(ShapeCtl::sound).index == 0);
        CHECK(showing(ShapeCtl::rec_into_a));
        CHECK_FALSE(showing(ShapeCtl::rec_into_b));
        CHECK_FALSE(controls.hasKeyboardFocus(true));
        window.removeFromDesktop();
    }
}
