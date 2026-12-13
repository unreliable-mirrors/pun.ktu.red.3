// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The MIDI FX row (issue #84) through a real window's peer: + ADD and the
// add strip put an ARP on the engine's track, on and open; the detail's Gate
// is dragged and Latch tapped; the ON square turns it off; CHAIN BYPASS; a
// right-click opens the edit strip: DUPLICATE, MOVE, REPLACE with OFFSET,
// the two-step delete (the chain stays packed); MIDI learn picks a part and a
// learned CC sets a knob; nothing takes the keyboard focus. GLIDE (issue
// #180): added from the add strip, its Time dragged, Hold tapped, learned
// actions, and the hint with an ARP after it.

#include "MidiFxRow.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

using Catch::Approx;
using pun::app::FxPart;
using pun::app::MidiFxRowComponent;
using pun::engine::ArpMidiEffect;
using pun::engine::MidiFxType;

TEST_CASE("midi fx row ui: add, edit, the detail and learn drive the engine through a real window; no focus",
          "[ui][midi_fx][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // The 1280 column: the row, and the detail under it.
    juce::Component window;
    MidiFxRowComponent row(model);
    window.setSize(960, 72 + 160);
    row.setBounds(0, 0, 960, 72);
    row.detail().setBounds(0, 72, 960, 160);
    window.addAndMakeVisible(row);
    window.addAndMakeVisible(row.detail());
    int detail_changes = 0;
    row.on_detail_changed = [&] { ++detail_changes; };
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        row.tick(model.update(now), now);
    };
    frame();

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, juce::ModifierKeys mods) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto click = [&](juce::Component& c, juce::Point<int> at) {
        REQUIRE(c.isShowing());
        CHECK_FALSE(c.getWantsKeyboardFocus());
        const auto p = window.getLocalPoint(&c, at);
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto tap = [&](juce::Component& c) { click(c, c.getLocalBounds().getCentre()); };
    const auto right_click = [&](juce::Component& c) {
        const auto p = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::rightButtonModifier | juce::ModifierKeys::popupMenuClickModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto chain = [&] { return engine.track_midi_fx(0); };

    // + ADD, ARP: at the end, on and open.
    tap(row.part(FxPart::Kind::add));
    REQUIRE(row.row_ui().mode() == pun::ui::MidiFxRowUi::Mode::add);
    tap(row.part(FxPart::Kind::pick, 0));
    REQUIRE(chain().slots[0].type == MidiFxType::arp);
    CHECK(chain().slots[0].on);
    CHECK(row.detail_open());
    CHECK(detail_changes == 1);
    CHECK(row.tile_look(0).open);
    REQUIRE(row.detail().type() == MidiFxType::arp);

    // The detail: Gate dragged down, Latch tapped.
    auto* gate = row.detail().control(*pun::ui::midi_fx_control_index(MidiFxType::arp, "gate"));
    REQUIRE(gate != nullptr);
    {
        const auto from = window.getLocalPoint(gate, gate->getLocalBounds().getCentre());
        mouse(from, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        for (int k = 1; k <= 5; ++k) {
            mouse(from + juce::Point<int>(0, 10 * k), juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
            frame();
        }
        mouse(from + juce::Point<int>(0, 50), juce::ModifierKeys());
        frame();
    }
    const float gate_now = chain().slots[0].params.values[ArpMidiEffect::gate];
    CHECK(gate_now < 0.4f);
    CHECK(gate_now > 0.1f);
    tap(*row.detail().control(*pun::ui::midi_fx_control_index(MidiFxType::arp, "latch")));
    CHECK(chain().slots[0].params.values[ArpMidiEffect::latch] == 1.0f);
    CHECK(row.tile_look(0).latch);

    // The ON square (the tile's left 44 px) turns it off; again on.
    click(row.part(FxPart::Kind::tile, 0), {22, 32});
    CHECK_FALSE(chain().slots[0].on);
    CHECK(row.detail_open()); // the ON square does not close the detail
    click(row.part(FxPart::Kind::tile, 0), {22, 32});
    CHECK(chain().slots[0].on);
    // A tap on the body closes the detail.
    tap(row.part(FxPart::Kind::tile, 0));
    CHECK_FALSE(row.detail_open());
    CHECK(detail_changes == 2);

    // CHAIN BYPASS and back.
    tap(row.part(FxPart::Kind::chain));
    CHECK(chain().bypass);
    CHECK(row.tile_look(0).bypassed);
    tap(row.part(FxPart::Kind::chain));
    CHECK_FALSE(chain().bypass);

    // A CHORD at the end, then the edit strip on the ARP.
    tap(row.part(FxPart::Kind::add));
    tap(row.part(FxPart::Kind::pick, 1));
    REQUIRE(chain().slots[1].type == MidiFxType::chord);
    right_click(row.part(FxPart::Kind::tile, 0));
    REQUIRE(row.row_ui().mode() == pun::ui::MidiFxRowUi::Mode::edit);
    auto& strip = row.edit_strip();
    REQUIRE(strip.isShowing());
    CHECK(strip.action(0)->unavailable()); // MOVE left at the start
    tap(*strip.action(2));                 // DUPLICATE
    CHECK(chain().slots[1].type == MidiFxType::arp);
    CHECK(chain().slots[1].params.values[ArpMidiEffect::latch] == 1.0f);
    CHECK(chain().slots[2].type == MidiFxType::chord);
    tap(*strip.action(1)); // MOVE right: the ARP to slot 1 (it is a copy of itself)
    CHECK(row.row_ui().strip_slot() == 1);
    tap(*strip.action(1)); // and past the CHORD
    CHECK(chain().slots[1].type == MidiFxType::chord);
    CHECK(chain().slots[2].type == MidiFxType::arp);
    CHECK(row.row_ui().strip_slot() == 2);
    tap(*strip.action(3)); // REPLACE ... with OFFSET
    REQUIRE(row.row_ui().mode() == pun::ui::MidiFxRowUi::Mode::replace);
    tap(row.part(FxPart::Kind::pick, 2));
    CHECK(chain().slots[2].type == MidiFxType::offset);
    CHECK(row.row_ui().open() == std::optional<std::size_t>{2});
    // The two-step delete on the first: the others move left.
    right_click(row.part(FxPart::Kind::tile, 0));
    auto& bin = strip.delete_button();
    click(bin, {22, bin.getHeight() / 2}); // the bin
    REQUIRE(bin.state() == pun::ui::TwoStepDelete::State::armed);
    click(bin, {bin.getWidth() - 22, bin.getHeight() / 2}); // the check
    auto c = chain();
    CHECK(c.slots[0].type == MidiFxType::chord);
    CHECK(c.slots[1].type == MidiFxType::offset);
    CHECK(c.slots[2].type == MidiFxType::none);
    CHECK(row.row_ui().mode() == pun::ui::MidiFxRowUi::Mode::row);
    CHECK(row.row_ui().open() == std::optional<std::size_t>{1}); // OFFSET's detail followed it

    // MIDI learn: a tap picks a part (and changes nothing); a learned CC sets
    // the OFFSET knob.
    pun::ui::LearnSession learn;
    row.set_learn(&learn);
    learn.start();
    frame();
    tap(row.part(FxPart::Kind::chain));
    CHECK(learn.target() == "midifx_bypass");
    CHECK_FALSE(chain().bypass);
    auto* offset = row.detail().control(0);
    REQUIRE(offset != nullptr);
    tap(*offset);
    CHECK(learn.target() == "midifx_fx2_offset");
    pun::engine::AppAction cc;
    cc.name = "midifx_fx2_offset";
    cc.continuous = true;
    cc.value = 1.0f;
    row.perform(*pun::ui::parse_midi_fx_action(cc.name), cc);
    CHECK(chain().slots[1].params.values[pun::engine::OffsetMidiEffect::offset] == 24.0f);
    // SLIDE beside it (ADR 0358): learned the same way; a CC sets its ms.
    auto* slide = row.detail().control(1);
    REQUIRE(slide != nullptr);
    tap(*slide);
    CHECK(learn.target() == "midifx_fx2_slide");
    cc.name = "midifx_fx2_slide";
    cc.value = 0.25f;
    row.perform(*pun::ui::parse_midi_fx_action(cc.name), cc);
    CHECK(chain().slots[1].params.values[pun::engine::OffsetMidiEffect::slide] == 500.0f);
    frame();
    CHECK(row.tile_look(1).settings.ends_with(" \xc2\xb7 500 MS"));
    // A press: the ON of FX 1; a pinned mapping on another track's empty chain does nothing.
    pun::engine::AppAction press;
    press.name = "midifx_fx1_on";
    press.pressed = true;
    row.perform(*pun::ui::parse_midi_fx_action(press.name), press);
    CHECK_FALSE(chain().slots[0].on);
    press.name = "midifx_t02_fx1_on";
    row.perform(*pun::ui::parse_midi_fx_action(press.name), press);
    CHECK(engine.track_midi_fx(1).slots[0].type == MidiFxType::none);
    learn.stop();
    frame();

    CHECK_FALSE(row.hasKeyboardFocus(true));
    CHECK_FALSE(row.detail().hasKeyboardFocus(true));
    window.removeFromDesktop();
}

TEST_CASE("midi fx row ui: GLIDE added, its Time dragged and Hold turned on through a real window",
          "[ui][midi_fx][glide][desktop]")
{
    using pun::engine::GlideMidiEffect;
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
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        row.tick(model.update(now), now);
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
        CHECK_FALSE(c.getWantsKeyboardFocus());
        const auto p = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto chain = [&] { return engine.track_midi_fx(0); };

    // + ADD, GLIDE (the add strip's fourth): at the end, on and open, at its defaults.
    tap(row.part(FxPart::Kind::add));
    REQUIRE(row.row_ui().mode() == pun::ui::MidiFxRowUi::Mode::add);
    tap(row.part(FxPart::Kind::pick, 3));
    REQUIRE(chain().slots[0].type == MidiFxType::glide);
    CHECK(chain().slots[0].on);
    REQUIRE(row.detail_open());
    REQUIRE(row.detail().type() == MidiFxType::glide);
    CHECK(chain().slots[0].params.values[GlideMidiEffect::time] == 80.0f);
    CHECK(row.tile_look(0).settings == "80 MS");

    // Time dragged up: the engine's TIME grows (whole ms, within 0-2000).
    auto* knob = row.detail().control(*pun::ui::midi_fx_control_index(MidiFxType::glide, "glide_time"));
    REQUIRE(knob != nullptr);
    {
        const auto from = window.getLocalPoint(knob, knob->getLocalBounds().getCentre());
        mouse(from, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        for (int k = 1; k <= 5; ++k) {
            mouse(from - juce::Point<int>(0, 10 * k), juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
            frame();
        }
        mouse(from - juce::Point<int>(0, 50), juce::ModifierKeys());
        frame();
    }
    const float ms = chain().slots[0].params.values[GlideMidiEffect::time];
    CHECK(ms > 80.0f);
    CHECK(ms <= 2000.0f);
    CHECK(ms == std::round(ms));
    // The knob is the free knob's target, and a value action.
    auto* value_knob = dynamic_cast<pun::app::ValueControl*>(knob);
    REQUIRE(value_knob != nullptr);
    CHECK(value_knob->knob_action() == "midifx_fx1_glide_time");

    // Hold tapped: ON in the engine, the HOLD tag on the tile.
    tap(*row.detail().control(*pun::ui::midi_fx_control_index(MidiFxType::glide, "glide_hold")));
    CHECK(chain().slots[0].params.values[GlideMidiEffect::hold] == 1.0f);
    CHECK(row.tile_look(0).latch);
    CHECK(row.tile_look(0).tag == "HOLD");

    // A learned CC sets Time (a value action); a press steps Sync.
    pun::engine::AppAction cc;
    cc.name = "midifx_fx1_glide_time";
    cc.continuous = true;
    cc.value = 0.25f;
    row.perform(*pun::ui::parse_midi_fx_action(cc.name), cc);
    CHECK(chain().slots[0].params.values[GlideMidiEffect::time] == 500.0f);
    pun::engine::AppAction press;
    press.name = "midifx_fx1_glide_sync";
    press.pressed = true;
    row.perform(*pun::ui::parse_midi_fx_action(press.name), press);
    CHECK(chain().slots[0].params.values[GlideMidiEffect::sync] == 1.0f);
    CHECK(row.tile_look(0).settings == "1/64 \xc2\xb7 HOLD");

    // An ARP after it: the hint on GLIDE's tile.
    tap(row.part(FxPart::Kind::add));
    tap(row.part(FxPart::Kind::pick, 0));
    REQUIRE(chain().slots[1].type == MidiFxType::arp);
    CHECK(row.tile_look(0).now == "ARP AFTER: NO GLIDE");

    CHECK_FALSE(row.hasKeyboardFocus(true));
    CHECK_FALSE(row.detail().hasKeyboardFocus(true));
    window.removeFromDesktop();
}
