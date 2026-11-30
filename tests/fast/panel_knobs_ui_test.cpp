// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Panel knobs (issue #236, ADR 0275) through a real window's peer: a tap on
// a TRACK FX slot (a choice in it) focuses it; unlearned CCs then turn its
// tiles by knob number (the lowest CC knob 1), relatively; knobs past its
// tiles stay free (the control touched last); a learned CC keeps its job;
// the lavender frame and the K tags (a few seconds); the focus follows the
// selected track and is cleared when the slot is empty there or its effect
// goes; MIDI learn pauses it; at 400 the second-level tile comes last. A
// MIDI FX slot: its row tile focuses it, the detail's Gate and Swing turn.

#include "FreeKnob.h"
#include "MidiFxRow.h"
#include "PanelKnobs.h"
#include "TrackFx.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/ui/panel_knobs.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using Catch::Approx;
using pun::app::FreeKnobController;
using pun::app::FxPart;
using pun::app::MidiFxRowComponent;
using pun::app::PanelKnobController;
using pun::app::TfxPart;
using pun::app::TrackFxComponent;
using pun::engine::ArpMidiEffect;
using pun::engine::ControlEvent;
using pun::engine::DistortionEffect;
using pun::engine::EffectType;
using pun::engine::MidiFxType;
using pun::engine::ReverbEffect;

namespace {

// The knobs as the frame wires them: the mapper reports unlearned CCs as
// free_knob; every CC counts in the order (one input, "TEST").
struct Knobs {
    pun::engine::InputMapper mapper;
    pun::ui::KnobOrder order;
    pun::ui::ModBank bank{};
    FreeKnobController& free;

    void cc(int number, int value, double now, const std::function<void(const pun::engine::AppAction&)>& perform)
    {
        (void)order.hear("TEST", number);
        std::vector<pun::engine::Command> out;
        std::vector<pun::engine::AppAction> app;
        mapper.handle(ControlEvent::axis("midi:ch1:cc:" + std::to_string(number), static_cast<float>(value) / 127.0f),
                      out, &app);
        for (const auto& a : app) {
            if (a.name == pun::engine::free_knob_action) {
                free.turn(a, now);
            } else {
                perform(a);
            }
        }
    }
    [[nodiscard]] std::optional<int> number(const pun::engine::AppAction& k) const
    {
        return order.knob("TEST", k.cc, [&](int c) { return pun::ui::knob_learned(mapper, bank, k.channel, c); });
    }
    [[nodiscard]] int count() const
    {
        return order.count("TEST", [&](int c) { return pun::ui::knob_learned(mapper, bank, 1, c); });
    }
};

} // namespace

TEST_CASE("panel knobs ui: a tapped TRACK FX slot's tiles on knobs 1..N; past N free; follow, clear, learn",
          "[ui][panel_knobs][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    juce::Component window;
    TrackFxComponent tab(model);
    window.setSize(1096, 400);
    tab.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(tab);
    FreeKnobController free(window);
    PanelKnobController panels(window);
    pun::ui::LearnSession learn;
    tab.set_learn(&learn);
    double now = 0.0;
    const auto read = [&](const std::string& action) -> std::optional<float> {
        const auto a = pun::ui::parse_track_fx_action(action);
        return a ? tab.knob_normal(*a) : std::nullopt;
    };
    const auto perform = [&](const pun::engine::AppAction& a) {
        if (const auto t = pun::ui::parse_track_fx_action(a.name)) {
            tab.perform(*t, a);
        }
    };
    free.read = read;
    free.perform = perform;
    free.paused = [&] { return learn.on(); };
    panels.read = read;
    panels.perform = perform;
    panels.paused = [&] { return learn.on(); };
    panels.clock = [&] { return now; };
    panels.add_source(tab, [&] { return tab.knob_panels(); });

    // CC 74 learned onto the track's Level; the rest are free.
    auto mapping = pun::engine::default_mapping();
    mapping.bindings.insert(mapping.bindings.begin(),
                            {"midi:ch1:cc:74", pun::engine::app_value_action("trackfx_level")});
    Knobs knobs{pun::engine::InputMapper(mapping), {}, {}, free};
    panels.knob_number = [&](const pun::engine::AppAction& k) { return knobs.number(k); };
    panels.knob_count = [&] { return knobs.count(); };
    free.panel_turn = [&](const pun::engine::AppAction& k, float delta, double t) { return panels.turn(k, delta, t); };
    free.tag_inset = [&](const std::string& action) { return panels.tag_inset(action); };

    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    const auto frame = [&] {
        now += 20.0;
        tab.tick(model.update(now), now);
        free.tick(now);
        panels.tick(now);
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
    const auto cc = [&](int number, int value) { knobs.cc(number, value, now, perform); };
    const auto chain = [&](std::size_t t = 0) { return engine.track_fx(t); };

    // DISTORTION into slot 2, BITCRUSHER into slot 1 (track 1).
    REQUIRE(model.set_track_fx(0, 1, EffectType::distortion));
    REQUIRE(model.set_track_fx(0, 0, EffectType::bitcrusher));
    frame();
    frame();
    const auto ctl = [&](std::string_view key) { return *pun::ui::track_fx_control_index(EffectType::distortion, key); };
    const auto drive_spec = pun::ui::track_fx_ctl_value_spec(chain().slots[1], ctl("drive"));
    const auto out_spec = pun::ui::track_fx_ctl_value_spec(chain().slots[1], ctl("out"));
    const auto value = [&](std::size_t index, std::size_t t = 0) { return chain(t).slots[1].params.values[index]; };

    // The knobs: CC 20-25 turned once each (their first messages only set where they are).
    for (int k = 20; k <= 25; ++k) {
        cc(k, 64);
    }
    CHECK(knobs.order.count("TEST", {}) == 6);
    const float drive0 = value(DistortionEffect::drive);
    CHECK_FALSE(panels.focus_model().has_focus()); // nothing tapped: nothing moved
    CHECK(value(DistortionEffect::drive) == Approx(drive0));

    // A tap on DISTORTION's Type (a choice: not the free knob's target)
    // focuses slot 2: the frame round it, K1-K4 on Drive, Tone, Mix, Out.
    tap(*tab.slot_control(1, ctl("type")));
    CHECK(panels.focus_model().id() == "trackfx_fx2");
    CHECK_FALSE(free.model().has_target());
    const auto slot = juce::Rectangle<int>(tab.tab_layout().slots[1].x, tab.tab_layout().slots[1].y,
                                           tab.tab_layout().slots[1].w, tab.tab_layout().slots[1].h);
    CHECK(panels.frame_bounds() == slot.expanded(2));
    {
        const auto tags = panels.shown_tags();
        REQUIRE(tags.size() == 4);
        CHECK(tags[0]->text() == "K1");
        CHECK(tags[3]->text() == "K4");
        auto* drive = tab.slot_control(1, ctl("drive"));
        const auto tile = window.getLocalArea(drive, drive->getLocalBounds());
        CHECK(tags[0]->getRight() == tile.getRight());
        CHECK(tags[0]->getY() == tile.getY());
        CHECK(tags[0]->getHeight() == pun::ui::knob_tag_h); // the label row: clear of the value under it
        CHECK(panels.tag_of("trackfx_fx2_drive") == 1);
        CHECK(panels.tag_of("trackfx_fx2_out") == 4);
    }

    // Knob 1 (CC 20) turns Drive, knob 2 Tone, knob 4 Out: relatively.
    cc(20, 74);
    cc(20, 84); // two messages before the next frame: +20
    frame();
    const float drive_step = (drive_spec.max - drive_spec.min) / 127.0f;
    CHECK(value(DistortionEffect::drive) == Approx(drive0 + 20.0f * drive_step).margin(0.05));
    const float tone0 = value(DistortionEffect::tone);
    cc(21, 54);
    frame();
    CHECK(value(DistortionEffect::tone) < tone0); // turned down
    const float out0 = value(DistortionEffect::output);
    cc(23, 74);
    frame();
    CHECK(value(DistortionEffect::output) ==
          Approx(out0 + 10.0f * (out_spec.max - out_spec.min) / 127.0f).margin(0.02 * (out_spec.max - out_spec.min)));
    const float mix0 = chain().slots[1].mix;
    cc(22, 54);
    frame();
    CHECK(chain().slots[1].mix < mix0); // from 100%, turned down

    // Knob 5 (past its 4 tiles) is free: no target, nothing moves.
    const float drive1 = value(DistortionEffect::drive);
    cc(24, 90);
    frame();
    CHECK(value(DistortionEffect::drive) == Approx(drive1));

    // A learned CC does its own job.
    const float level0 = engine.track_channel(0).level_db;
    cc(74, 127);
    frame();
    CHECK(engine.track_channel(0).level_db != Approx(level0));
    CHECK(value(DistortionEffect::drive) == Approx(drive1));

    // A tap on Tone: still slot 2's knobs; Tone the free knob's target, so
    // knob 5 now turns Tone too; its KNOB tag sits left of its K2 tag.
    tap(*tab.slot_control(1, ctl("tone")));
    CHECK(free.model().target() == "trackfx_fx2_tone");
    const float tone1 = value(DistortionEffect::tone);
    cc(24, 100);
    frame();
    CHECK(value(DistortionEffect::tone) > tone1);
    REQUIRE(free.tag().isVisible());
    {
        auto* tone = tab.slot_control(1, ctl("tone"));
        const auto tile = window.getLocalArea(tone, tone->getLocalBounds());
        CHECK(free.tag().getRight() == tile.getRight() - pun::ui::knob_tag_w(2) - 2);
    }
    cc(20, 94); // knob 1 is still Drive
    frame();
    CHECK(value(DistortionEffect::drive) > drive1);

    // The tags go after a few seconds; the frame stays.
    for (int k = 0; k < 170; ++k) {
        frame();
    }
    CHECK(panels.shown_tags().empty());
    CHECK(panels.frame_bounds() == slot.expanded(2));

    // A tap on the other slot's head moves the focus (and picks it, issue
    // #230; a second tap ends the pick).
    tap(tab.part(TfxPart::Kind::slot, 0));
    CHECK(panels.focus_model().id() == "trackfx_fx1");
    tap(tab.part(TfxPart::Kind::slot, 0));
    CHECK(panels.shown_tags().size() == 3); // BITCRUSHER: Bits, Rate, Mix
    tap(*tab.slot_control(1, ctl("type")));
    CHECK(panels.focus_model().id() == "trackfx_fx2");

    // MIDI learn pauses it: no turns, no taps, no frame or tags.
    learn.start();
    frame();
    const float drive2 = value(DistortionEffect::drive);
    cc(20, 40);
    frame();
    CHECK(value(DistortionEffect::drive) == Approx(drive2));
    CHECK(panels.frame_bounds().isEmpty());
    CHECK(panels.shown_tags().empty());
    learn.stop();
    frame();
    CHECK(panels.focus_model().id() == "trackfx_fx2");

    // Another track with a DISTORTION in slot 2: the knobs drive it there.
    REQUIRE(model.set_track_fx(1, 1, EffectType::distortion));
    REQUIRE(model.select_track(1));
    frame();
    frame();
    CHECK(panels.focus_model().id() == "trackfx_fx2");
    const float t2_drive0 = value(DistortionEffect::drive, 1);
    const float t1_drive = value(DistortionEffect::drive, 0);
    cc(20, 60);
    frame();
    CHECK(value(DistortionEffect::drive, 1) > t2_drive0);
    CHECK(value(DistortionEffect::drive, 0) == Approx(t1_drive));

    // A track with slot 2 empty: the focus is cleared (not kept for later).
    REQUIRE(model.select_track(2));
    frame();
    frame();
    CHECK_FALSE(panels.focus_model().has_focus());
    CHECK(panels.frame_bounds().isEmpty());

    // Back on track 1, focused again; the effect removed clears it.
    REQUIRE(model.select_track(0));
    frame();
    frame();
    tap(*tab.slot_control(1, ctl("type")));
    REQUIRE(panels.focus_model().id() == "trackfx_fx2");
    REQUIRE(model.remove_track_fx(0, 1));
    frame();
    frame();
    CHECK_FALSE(panels.focus_model().has_focus());

    // At 400, a REVERB slot: its tiles, then the second-level Width last (knob 6).
    REQUIRE(model.set_track_fx(0, 2, EffectType::reverb));
    tab.set_height(pun::ui::BottomHeight::grown);
    tab.setBounds(0, 0, 1096, 400);
    frame();
    frame();
    auto* size = tab.slot_control(2, *pun::ui::track_fx_control_index(EffectType::reverb, "size"));
    REQUIRE(size != nullptr);
    tap(*size);
    REQUIRE(panels.focus_model().id() == "trackfx_fx3");
    const auto all = panels.panels();
    const auto* panel = pun::ui::panel_by_id(all, "trackfx_fx3");
    REQUIRE(panel != nullptr);
    REQUIRE(panel->controls.size() == 6);
    CHECK(panel->controls[5] == "trackfx_fx3_width");
    CHECK(panels.shown_tags().size() == 6);
    const float width0 = chain().slots[2].params.values[ReverbEffect::width];
    cc(25, 40);
    frame();
    CHECK(chain().slots[2].params.values[ReverbEffect::width] < width0);

    window.removeFromDesktop();
}

TEST_CASE("panel knobs ui: a MIDI FX slot's row tile focuses it; its Gate and Swing on knobs 1 and 2",
          "[ui][panel_knobs][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    juce::Component window;
    MidiFxRowComponent row(model);
    window.setSize(960, 72 + 160);
    row.setBounds(0, 0, 960, 72);
    row.detail().setBounds(0, 72, 960, 160);
    window.addAndMakeVisible(row);
    window.addAndMakeVisible(row.detail());
    FreeKnobController free(window);
    PanelKnobController panels(window);
    double now = 0.0;
    const auto read = [&](const std::string& action) -> std::optional<float> {
        const auto a = pun::ui::parse_midi_fx_action(action);
        return a ? row.knob_normal(*a) : std::nullopt;
    };
    const auto perform = [&](const pun::engine::AppAction& a) {
        if (const auto m = pun::ui::parse_midi_fx_action(a.name)) {
            row.perform(*m, a);
        }
    };
    free.read = read;
    free.perform = perform;
    panels.read = read;
    panels.perform = perform;
    panels.clock = [&] { return now; };
    panels.add_source(row, [&] { return row.knob_panels(); });
    panels.add_source(row.detail(), [&] { return row.detail().knob_panels(); });
    Knobs knobs{pun::engine::InputMapper(pun::engine::default_mapping()), {}, {}, free};
    panels.knob_number = [&](const pun::engine::AppAction& k) { return knobs.number(k); };
    panels.knob_count = [&] { return knobs.count(); };
    free.panel_turn = [&](const pun::engine::AppAction& k, float delta, double t) { return panels.turn(k, delta, t); };

    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    const auto frame = [&] {
        now += 20.0;
        row.tick(model.update(now), now);
        free.tick(now);
        panels.tick(now);
    };
    frame();
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto tap_at = [&](juce::Point<int> p) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p.toFloat(),
                              juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p.toFloat(), juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        frame();
    };
    const auto cc = [&](int number, int value) { knobs.cc(number, value, now, perform); };
    const auto chain = [&] { return engine.track_midi_fx(0); };

    // Two ARPs; the knobs CC 30 and 31.
    REQUIRE(model.add_midi_fx(0, MidiFxType::arp).has_value());
    REQUIRE(model.add_midi_fx(0, MidiFxType::arp).has_value());
    frame();
    frame();
    cc(30, 64);
    cc(31, 64);

    // A tap on the second's tile body: it opens and is focused; the frame round
    // the tile and the detail; K1, K2 on Gate and Swing.
    {
        const auto& body = row.row_layout().body[1];
        tap_at({body.x + body.w / 2, body.y + body.h / 2});
    }
    frame();
    REQUIRE(row.detail_open());
    CHECK(panels.focus_model().id() == "midifx_fx2");
    const auto gate_i = *pun::ui::midi_fx_control_index(MidiFxType::arp, "gate");
    {
        const auto tags = panels.shown_tags();
        REQUIRE(tags.size() == 2);
        auto* gate = row.detail().control(gate_i);
        const auto tile = window.getLocalArea(gate, gate->getLocalBounds());
        CHECK(tags[0]->text() == "K1");
        CHECK(tags[0]->getRight() == tile.getRight());
        const auto frame_box = panels.frame_bounds();
        CHECK(frame_box.contains(window.getLocalArea(&row.detail(), row.detail().getLocalBounds())));
    }
    const float gate0 = chain().slots[1].params.values[ArpMidiEffect::gate];
    const float swing0 = chain().slots[1].params.values[ArpMidiEffect::swing];
    const float first_gate = chain().slots[0].params.values[ArpMidiEffect::gate];
    cc(30, 44);
    cc(31, 84);
    frame();
    CHECK(chain().slots[1].params.values[ArpMidiEffect::gate] < gate0);
    CHECK(chain().slots[1].params.values[ArpMidiEffect::swing] > swing0);
    CHECK(chain().slots[0].params.values[ArpMidiEffect::gate] == Approx(first_gate)); // the other slot untouched

    // The first ARP's tile: the focus moves there (its detail opens).
    {
        const auto& body = row.row_layout().body[0];
        tap_at({body.x + body.w / 2, body.y + body.h / 2});
    }
    frame();
    CHECK(panels.focus_model().id() == "midifx_fx1");
    cc(30, 60);
    frame();
    CHECK(chain().slots[0].params.values[ArpMidiEffect::gate] > first_gate);

    // Removed: cleared.
    REQUIRE(model.remove_midi_fx(0, 1));
    REQUIRE(model.remove_midi_fx(0, 0));
    frame();
    frame();
    CHECK_FALSE(panels.focus_model().has_focus());

    window.removeFromDesktop();
}
