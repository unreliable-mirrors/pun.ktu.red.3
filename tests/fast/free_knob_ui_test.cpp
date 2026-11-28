// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// A free knob turns the control touched last (issue #131, ADR 0151), through
// a real window's peer at the 220 px bottom row: a click on TRACK FX's Drive
// tile makes it the target; unlearned CCs then move it relatively (the first
// only sets where the knob is), with the KNOB tag on it; a learned CC still
// does its own job; a tap on a choice keeps the target; MIDI learn pauses
// it; removing the effect clears it.

#include "FreeKnob.h"
#include "TrackFx.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using Catch::Approx;
using pun::app::FreeKnobController;
using pun::app::TfxPart;
using pun::app::TrackFxComponent;
using pun::engine::ControlEvent;
using pun::engine::DistortionEffect;
using pun::engine::EffectType;

TEST_CASE("free knob ui: a clicked TRACK FX tile follows unlearned CCs; a learned CC keeps its job",
          "[ui][free_knob][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    juce::Component window;
    TrackFxComponent tab(model);
    window.setSize(1096, 220);
    tab.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(tab);
    FreeKnobController knob(window);
    pun::ui::LearnSession learn;
    tab.set_learn(&learn);
    knob.read = [&](const std::string& action) -> std::optional<float> {
        const auto a = pun::ui::parse_track_fx_action(action);
        return a ? tab.knob_normal(*a) : std::nullopt;
    };
    knob.perform = [&](const pun::engine::AppAction& a) {
        if (const auto t = pun::ui::parse_track_fx_action(a.name)) {
            tab.perform(*t, a);
        }
    };
    knob.paused = [&] { return learn.on(); };
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        tab.tick(model.update(now), now);
        knob.tick(now);
    };
    frame();

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, juce::ModifierKeys mods) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto tap = [&](juce::Component& c) {
        REQUIRE(c.isShowing());
        const auto p = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto chain = [&] { return engine.track_fx(0); };

    // The mapping: CC 74 learned onto the track's Level; the rest are free.
    auto mapping = pun::engine::default_mapping();
    mapping.bindings.insert(mapping.bindings.begin(),
                            {"midi:ch1:cc:74", pun::engine::app_value_action("trackfx_level")});
    pun::engine::InputMapper mapper(mapping);
    const auto cc = [&](int number, int value) {
        std::vector<pun::engine::Command> out;
        std::vector<pun::engine::AppAction> app;
        mapper.handle(ControlEvent::axis("midi:ch1:cc:" + std::to_string(number), static_cast<float>(value) / 127.0f),
                      out, &app);
        for (const auto& a : app) {
            if (a.name == pun::engine::free_knob_action) {
                knob.turn(a, now);
            } else {
                knob.perform(a);
            }
        }
    };

    // DISTORTION into slot 2.
    tap(tab.part(TfxPart::Kind::slot, 1));
    tap(tab.part(TfxPart::Kind::pick, 1));
    REQUIRE(chain().slots[1].type == EffectType::distortion);
    const auto drive_index = *pun::ui::track_fx_control_index(EffectType::distortion, "drive");
    const auto spec = pun::ui::track_fx_ctl_value_spec(chain().slots[1], drive_index);
    const float drive0 = chain().slots[1].params.values[DistortionEffect::drive];

    // A CC before anything is touched: nothing moves (and it sets where CC 20 is).
    cc(20, 60);
    CHECK_FALSE(knob.model().has_target());

    // A click on Drive: the target. No tag until a knob turns.
    auto* drive = tab.slot_control(1, drive_index);
    REQUIRE(drive != nullptr);
    tap(*drive);
    CHECK(knob.model().target() == "trackfx_fx2_drive");
    CHECK(chain().slots[1].params.values[DistortionEffect::drive] == Approx(drive0));
    CHECK_FALSE(knob.tag().isVisible());

    // CC 20 turns 60 -> 70 -> 80 (two messages before the next frame): +20 / 127.
    cc(20, 70);
    cc(20, 80);
    frame();
    const float step = (spec.max - spec.min) / 127.0f;
    CHECK(chain().slots[1].params.values[DistortionEffect::drive] == Approx(drive0 + 20.0f * step).margin(0.05));
    // The KNOB tag, on the tile's top right.
    REQUIRE(knob.tag().isVisible());
    const auto tile = window.getLocalArea(drive, drive->getLocalBounds());
    CHECK(knob.tag().getRight() == tile.getRight());
    CHECK(knob.tag().getY() == tile.getY());
    // Another knob's first message only sets where it is; then it moves too.
    cc(21, 100);
    frame();
    CHECK(chain().slots[1].params.values[DistortionEffect::drive] == Approx(drive0 + 20.0f * step).margin(0.05));
    cc(21, 90);
    frame();
    CHECK(chain().slots[1].params.values[DistortionEffect::drive] == Approx(drive0 + 10.0f * step).margin(0.05));

    // A learned CC does its own job: the Level, not Drive.
    const float level0 = engine.track_channel(0).level_db;
    cc(74, 127);
    frame();
    CHECK(engine.track_channel(0).level_db != Approx(level0));
    CHECK(chain().slots[1].params.values[DistortionEffect::drive] == Approx(drive0 + 10.0f * step).margin(0.05));
    CHECK(knob.model().target() == "trackfx_fx2_drive");

    // A choice (Type) tapped: the target stays.
    tap(*tab.slot_control(1, *pun::ui::track_fx_control_index(EffectType::distortion, "type")));
    CHECK(knob.model().target() == "trackfx_fx2_drive");
    // Turned up to its end and past it: Drive stops at its maximum; back frees it.
    for (int v = 91; v <= 127; ++v) {
        cc(21, v);
    }
    cc(20, 127);
    frame();
    for (int v = 0; v <= 127; v += 8) {
        cc(22, v); // a third knob, all the way up
    }
    frame();
    CHECK(chain().slots[1].params.values[DistortionEffect::drive] == Approx(spec.max));
    cc(22, 117);
    frame();
    CHECK(chain().slots[1].params.values[DistortionEffect::drive] < spec.max);

    // The tag goes after a few seconds.
    for (int k = 0; k < 160; ++k) {
        frame();
    }
    CHECK_FALSE(knob.tag().isVisible());

    // MIDI learn: turns move nothing.
    learn.start();
    frame();
    const float before = chain().slots[1].params.values[DistortionEffect::drive];
    cc(22, 60);
    frame();
    CHECK(chain().slots[1].params.values[DistortionEffect::drive] == Approx(before));
    learn.stop();
    frame();

    // The effect removed: the target is cleared.
    REQUIRE(model.remove_track_fx(0, 1));
    frame();
    frame();
    CHECK(chain().slots[1].type == EffectType::none);
    CHECK_FALSE(knob.model().has_target());
    CHECK_FALSE(knob.tag().isVisible());

    window.removeFromDesktop();
}
