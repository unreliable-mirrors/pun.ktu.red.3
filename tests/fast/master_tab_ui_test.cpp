// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The MASTER tab (issue #87) through a real window's peer: the heads' ON
// squares, a knob dragged, SYNC / FREE tapped, COMP ON and AUTO, the Return
// fader, CLIP tapped clear; the CUE output picker (a pair picked through the
// app's callback), NEEDS 4 OUTS on a 2-output device, the cue list's ALL TO
// MAIN; PANIC; HEIGHT and at 400 True Peak and the click's count-in; at 64 a
// tap on a head unfolds; MIDI learn picks a part and a learned CC sets a
// knob; nothing takes the keyboard focus.

#include "MasterTab.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using Catch::Approx;
using pun::app::MasterPart;
using pun::app::MasterTabComponent;
using pun::engine::DelayParam;
using pun::ui::MasterCtl;
using pun::ui::MasterSwitch;
using Mode = pun::ui::MasterUi::Mode;

TEST_CASE("master ui: heads, knobs, the picker, CUE, PANIC and learn drive the engine through a real window; no focus",
          "[ui][master][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    int commands = 0;
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) {
        ++commands;
        return engine.push_command(c);
    });

    // The 1280 bottom row at 220.
    juce::Component window;
    MasterTabComponent tab(model);
    // 220 px tall: a point another window covers is not the peer's
    // (HWNDComponentPeer::contains asks WindowFromPoint) and its mouse events
    // go nowhere; at 400 the tab is moved up so its lower part is the one shown.
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    window.setBounds(area.getX(), area.getY(), 1096, 220);
    tab.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(tab);
    int heights = 0;
    int unfolds = 0;
    int picked = -1;
    tab.on_height = [&] { ++heights; };
    tab.on_unfold = [&] { ++unfolds; };
    tab.on_pick_cue = [&](const pun::ui::OutputChoice& choice) { picked = choice.pair; };
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        tab.tick(model.update(now), now);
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
        time += 1000; // apart: never a double-click with the tap before
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto tap = [&](juce::Component& c) { click(c, c.getLocalBounds().getCentre()); };
    const auto drag_up = [&](juce::Component& c, int pixels) {
        const auto from = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        mouse(from, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        for (int k = 1; k <= 5; ++k) {
            mouse(from - juce::Point<int>(0, pixels * k / 5), juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
            frame();
        }
        mouse(from - juce::Point<int>(0, pixels), juce::ModifierKeys());
        frame();
    };

    // The heads' ON squares (their left 44 px).
    click(tab.part(MasterPart::Kind::delay_head), {22, 22});
    CHECK_FALSE(engine.return_delay_status().on);
    click(tab.part(MasterPart::Kind::delay_head), {22, 22});
    CHECK(engine.return_delay_status().on);
    click(tab.part(MasterPart::Kind::reverb_head), {22, 22});
    CHECK_FALSE(engine.return_reverb_status().on);
    click(tab.part(MasterPart::Kind::comp_head), {22, 22});
    CHECK(engine.master_comp().on);
    click(tab.part(MasterPart::Kind::limit_head), {22, 22});
    CHECK_FALSE(engine.master_limit().on);
    click(tab.part(MasterPart::Kind::limit_head), {22, 22});

    // Fdbk dragged up; SYNC -> FREE; AUTO; the Return fader dragged down.
    drag_up(tab.knob(MasterCtl::delay_fdbk), 50);
    CHECK(engine.return_delay_status().params[static_cast<std::size_t>(DelayParam::feedback)] > 0.4f);
    tap(*tab.choice(MasterSwitch::delay_sync));
    CHECK(engine.return_delay_status().params[static_cast<std::size_t>(DelayParam::time_mode)] == 1.0f);
    tap(*tab.choice(MasterSwitch::comp_auto));
    CHECK(engine.master_comp().auto_makeup);
    drag_up(tab.knob(MasterCtl::return_a), -40);
    CHECK(engine.return_level(0) < -3.0f);
    // The master fader only cuts.
    drag_up(tab.knob(MasterCtl::level), 200);
    CHECK(engine.master_level_db() == Approx(0.0f));

    // CLIP: lit until tapped (engine latch and state).
    const_cast<pun::ui::ViewState&>(model.state()).master.clip = true;
    frame();
    tap(tab.part(MasterPart::Kind::clip));
    CHECK_FALSE(engine.master_clip());
    frame();
    CHECK_FALSE(model.state().master.clip);

    // CUE on a 2-output device: dotted, NEEDS 4 OUTS; the picker won't open.
    model.report_outputs(2, 0);
    frame();
    CHECK(tab.knob(MasterCtl::cue_mix).unavailable());
    CHECK(tab.knob(MasterCtl::cue_mix).reason() == "NEEDS 4 OUTS");
    tap(tab.part(MasterPart::Kind::cue_out));
    CHECK(tab.tab_ui().mode() == Mode::controls);
    // 8 outputs: the picker across the tab; OUT 5/6 picked through the app.
    model.report_outputs(8, 0);
    frame();
    CHECK_FALSE(tab.knob(MasterCtl::cue_mix).unavailable());
    tap(tab.part(MasterPart::Kind::cue_out));
    REQUIRE(tab.tab_ui().mode() == Mode::pick_cue);
    CHECK_FALSE(tab.part(MasterPart::Kind::delay_head).isVisible());
    tap(tab.part(MasterPart::Kind::pick, 2));
    CHECK(picked == 2);
    CHECK(model.state().outputs.cue_pair == 2);
    CHECK(tab.tab_ui().mode() == Mode::controls);
    // MAIN's picker shows the first pair; CANCEL.
    tap(tab.part(MasterPart::Kind::main_out));
    CHECK(tab.tab_ui().mode() == Mode::pick_main);
    tap(tab.part(MasterPart::Kind::pick_cancel));
    CHECK(tab.tab_ui().mode() == Mode::controls);
    // CUE MIX dragged; the cue list's tap sends every cued track back to MAIN.
    drag_up(tab.knob(MasterCtl::cue_mix), 40);
    CHECK(engine.cue_mix() > 0.35f);
    (void)model.set_track_cue(0, true);
    (void)model.set_track_cue(2, true);
    frame();
    tap(tab.part(MasterPart::Kind::cue_list));
    CHECK_FALSE(engine.track_cue(0));
    CHECK_FALSE(engine.track_cue(2));

    // PANIC: a press sends it at once; held 1 s, PANIC HOLD.
    const int before = commands;
    {
        auto& panic = tab.part(MasterPart::Kind::panic);
        const auto p = window.getLocalPoint(&panic, panic.getLocalBounds().getCentre());
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        frame();
        CHECK(commands == before + 1);
        for (int k = 0; k < 60; ++k) {
            frame(); // 1.2 s of frames
        }
        CHECK(commands == before + 2); // PANIC HOLD, once
        mouse(p, juce::ModifierKeys());
        frame();
    }

    // HEIGHT; at 400 True Peak and the count-in.
    tap(tab.part(MasterPart::Kind::height));
    CHECK(heights == 1);
    tab.setBounds(0, -120, 1096, 400);
    tab.set_height(pun::ui::BottomHeight::grown);
    frame();
    tap(*tab.choice(MasterSwitch::limit_tp));
    CHECK_FALSE(engine.master_limit().true_peak);
    tap(*tab.choice(MasterSwitch::count_in));
    CHECK(engine.count_in_bars() == 1);
    tap(*tab.choice(MasterSwitch::reverb_freeze));
    CHECK(engine.return_reverb_status().params[static_cast<std::size_t>(pun::engine::ReverbParam::freeze)] == 1.0f);

    tab.setBounds(0, 0, 1096, 220);
    tab.set_height(pun::ui::BottomHeight::normal);
    frame();

    // MIDI learn: a tap picks a part (and changes nothing); a learned CC sets
    // Fdbk, a press COMP ON.
    pun::ui::LearnSession learn;
    tab.set_learn(&learn);
    learn.start();
    frame();
    const bool comp_on = engine.master_comp().on;
    click(tab.part(MasterPart::Kind::comp_head), {22, 22});
    CHECK(learn.target() == "master_comp_on");
    CHECK(engine.master_comp().on == comp_on);
    tap(tab.knob(MasterCtl::delay_mix));
    CHECK(learn.target() == "master_delay_mix");
    tap(tab.part(MasterPart::Kind::panic));
    CHECK(learn.target() == "panic");
    pun::engine::AppAction cc;
    cc.name = "master_delay_fdbk";
    cc.continuous = true;
    cc.value = 0.0f;
    tab.perform(*pun::ui::parse_master_action(cc.name), cc);
    CHECK(engine.return_delay_status().params[static_cast<std::size_t>(DelayParam::feedback)] == 0.0f);
    pun::engine::AppAction press;
    press.name = "master_comp_on";
    press.pressed = true;
    tab.perform(*pun::ui::parse_master_action(press.name), press);
    CHECK(engine.master_comp().on != comp_on);
    learn.stop();
    frame();

    // Folded: a tap on a head's name unfolds; the level is horizontal.
    tab.setBounds(0, 0, 1096, 64);
    tab.set_height(pun::ui::BottomHeight::folded);
    frame();
    click(tab.part(MasterPart::Kind::reverb_head), {100, 22});
    CHECK(unfolds == 1);
    CHECK(tab.knob(MasterCtl::level).isShowing());
    CHECK(tab.knob(MasterCtl::level).getWidth() > tab.knob(MasterCtl::level).getHeight());

    CHECK_FALSE(tab.hasKeyboardFocus(true));
    window.removeFromDesktop();
}
