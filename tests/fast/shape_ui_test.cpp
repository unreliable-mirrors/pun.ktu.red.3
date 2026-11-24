// SHAPE's waveform as a JUCE component (issue #82): it takes no keyboard
// focus; the wave image comes from the peaks worker; outside S..E is drawn
// at 40%; dragging the S tab moves the engine's S live on the BAR snap
// (SHIFT: free), dragging E and the envelope's A as well; a tap on a tab
// changes nothing. Driven through a real window's peer, like SOUND IN's.

#include "Shape.h"
#include "Theme.h"

#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <chrono>
#include <cmath>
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
    window.addToDesktop(0);
    window.setVisible(true);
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
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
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

    // S dragged left by most of a bar: BAR snap puts it on bar 1.
    drag({x_of(96000), tabs_y}, {x_of(10000), tabs_y});
    CHECK(engine.track_zone(0)->shape.start == 0);
    CHECK(model.shape().zone.shape.start == 0);
    CHECK(shape.dragging().handle == pun::ui::Handle::none);

    // With SHIFT: free.
    drag({x_of(0) + 2, tabs_y}, {x_of(30000), tabs_y}, juce::ModifierKeys(juce::ModifierKeys::shiftModifier));
    const auto s = engine.track_zone(0)->shape.start;
    CHECK(s > 20000);
    CHECK(s < 40000);

    // E: from the end (whole sound) to bar 3's line.
    drag({x_of(384000) - 2, tabs_y}, {x_of(290000), tabs_y});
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
