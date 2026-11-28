// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SHAPE's waveform zoom through a real window (issue #97): the view fits
// S..E when the sound arrives, the wheel zooms about the pointer, Shift +
// wheel scrolls, a double-click on the empty wave toggles the fit and the
// whole sound, the overview strip scrolls, a pinned handle comes to the
// pointer and, dragged past the edge, scrolls the view; MIDI zoom. Driven
// through the window's peer, in a 220 px tall window (0120).

#include "Shape.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <chrono>
#include <cmath>
#include <vector>

using Catch::Approx;
using pun::app::ShapeComponent;

TEST_CASE("shape zoom ui: fit after a take, wheel about the pointer, double-click, overview, edge scroll, MIDI",
          "[ui][shape][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    constexpr double rate = 48000.0;
    pun::engine::Engine engine;
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // A 4-bar take at 120 BPM, trimmed to bars 2-4 (S 96000, E 384000). The
    // envelope's handles sit at S and E, leaving the middle empty.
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
    z.amp.attack_seconds = 0.0;
    z.amp.decay_seconds = 0.0;
    z.amp.release_seconds = 0.0;
    REQUIRE(model.publish_zone(0, z));

    juce::Component window;
    ShapeComponent shape(model);
    shape.setSize(960, 220);
    window.setSize(960, 220);
    window.addAndMakeVisible(shape);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        const auto dirty = model.update(now);
        shape.tick(dirty, now);
    };
    frame();
    REQUIRE(shape.sounds()[0].present);
    REQUIRE(pun::test::pump_messages_until(
        [&] {
            frame();
            return shape.wave_ready(0);
        },
        std::chrono::seconds(10)));

    // The take arrives fitted to S..E (a 16th either side).
    const auto fit = pun::ui::fit_view(shape.sounds()[0]);
    CHECK(shape.view(0) == fit);
    CHECK(fit.from == Approx(78000.0));

    const auto& strip = shape.shape_layout().strips[0];
    const int wave_y = strip.wave.y + strip.wave.h / 2;
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, bool down) {
        time += 20;
        const auto mods = down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys();
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                              time);
    };
    const auto wheel = [&](juce::Point<int> at, float dy, juce::ModifierKeys mods = {}) {
        juce::ModifierKeys::currentModifiers = mods;
        time += 20;
        juce::MouseWheelDetails d{};
        d.deltaY = dy;
        pun::test::send_wheel(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), time, d);
        juce::ModifierKeys::currentModifiers = juce::ModifierKeys();
        frame();
    };

    // Two notches up at x = 600: closer, the frame under the pointer stays.
    const double under = pun::ui::x_frame(strip.wave, shape.view(0), 600.0);
    wheel({600, wave_y}, 0.234f);
    wheel({600, wave_y}, 0.234f);
    CHECK(shape.view(0).span() < fit.span() * 0.7);
    CHECK(pun::ui::x_frame(strip.wave, shape.view(0), 600.0) == Approx(under).margin(2.0));
    CHECK(shape.wave_ready(0)); // the zoomed image drawn at once from the pyramid
    // Shift + wheel down: scrolls right, same span.
    const auto before = shape.view(0);
    wheel({600, wave_y}, -0.234f, juce::ModifierKeys(juce::ModifierKeys::shiftModifier));
    CHECK(shape.view(0).from > before.from);
    CHECK(shape.view(0).span() == Approx(before.span()));

    // A double-click on the empty wave: a zoomed view goes to the fit, the
    // fit to the whole sound, the whole sound to the fit.
    const juce::Point<int> mid{480, wave_y};
    const auto double_click = [&] {
        mouse(mid, true);
        mouse(mid, false);
        mouse(mid, true);
        mouse(mid, false);
        frame();
        time += 1000; // the next clicks are not a triple
    };
    double_click();
    CHECK(shape.view(0) == fit);
    double_click();
    CHECK(shape.view(0) == pun::ui::whole_view(384000));
    double_click();
    CHECK(shape.view(0) == fit);

    // The overview strip: zoomed in, a press at its quarter centres the view there.
    wheel({480, wave_y}, 1.0f);
    wheel({480, wave_y}, 1.0f);
    const auto span = shape.view(0).span();
    REQUIRE(span < 100000.0);
    const auto& o = strip.overview;
    mouse({o.x + o.w / 4, o.y + o.h / 2}, true);
    mouse({o.x + o.w / 4, o.y + o.h / 2}, false);
    frame();
    CHECK((shape.view(0).from + shape.view(0).to) * 0.5 == Approx(96000.0).margin(800.0));
    CHECK(shape.view(0).span() == Approx(span));
    time += 1000;

    // E (384000) is off to the right: its tab pinned at the edge. Pressed, the
    // view moves so E is under the pointer; E is unchanged.
    REQUIRE_FALSE(pun::ui::in_view(shape.view(0), 384000.0));
    const auto e_tab = pun::ui::tab_rect(strip, shape.view(0), 384000.0, true,
                                         {pun::ui::shape::pad, 0, 960 - 2 * pun::ui::shape::pad, 220});
    const juce::Point<int> e_at{e_tab.x + 22, e_tab.y + 22};
    mouse(e_at, true);
    frame();
    CHECK(pun::ui::in_view(shape.view(0), 384000.0));
    CHECK(pun::ui::shape_sound(*engine.track_zone(0), pun::engine::SoundSlot::a).end == 384000);
    // Dragged past the wave's left edge and held: the view scrolls left and
    // E follows, past where the view began.
    const double from_before = shape.view(0).from;
    for (int k = 1; k <= 6; ++k) {
        mouse(e_at + (juce::Point<int>(-200, e_at.y) - e_at) * k / 6, true);
        frame();
    }
    for (int k = 0; k < 40; ++k) {
        frame(); // held still: the edge keeps scrolling
    }
    CHECK(shape.view(0).from < from_before - 10000.0);
    mouse({-200, e_at.y}, false);
    frame();
    const auto e_now = pun::ui::shape_sound(*engine.track_zone(0), pun::engine::SoundSlot::a).end;
    CHECK(e_now < static_cast<std::int64_t>(from_before));
    CHECK(e_now > 96000);

    // MIDI: the zoom value action, 1 = the closest, 0 = the whole sound.
    pun::engine::AppAction a;
    a.name = "shape_zoom";
    a.continuous = true;
    a.value = 1.0f;
    shape.perform(a);
    CHECK(shape.view(0).span() == Approx(pun::ui::min_view_span(384000)));
    a.value = 0.0f;
    shape.perform(a);
    CHECK(shape.view(0) == pun::ui::whole_view(384000));

    window.removeFromDesktop();
}
