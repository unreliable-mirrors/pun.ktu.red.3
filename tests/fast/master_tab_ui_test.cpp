// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The MASTER tab (issue #87; relaid by issue #221, ADR 0248) through a real
// window's peer: the heads' ON squares, a knob dragged, COMP ON and AUTO,
// the master fader, CLIP tapped clear; the CUE output picker (a pair picked
// through the app's callback), NEEDS 4 OUTS on a 2-output device, the cue
// list and ALL TO MAIN; PANIC; HEIGHT and at 400 True Peak and the click
// under the cue list (1280); at 64 a tap on a head unfolds, CUE MIX
// horizontal; MIDI learn picks a part and a learned CC sets a
// knob; nothing takes the keyboard focus. Issue #226: VIEW: SPECTRUM (the
// chips, a 5th refused, CLEAR, the readout, the scroll, learn, the taps
// only while it shows).

#include "MasterTab.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using Catch::Approx;
using pun::app::MasterPart;
using pun::app::MasterTabComponent;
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
    click(tab.part(MasterPart::Kind::comp_head), {22, 22});
    CHECK(engine.master_comp().on);
    click(tab.part(MasterPart::Kind::limit_head), {22, 22});
    CHECK_FALSE(engine.master_limit().on);
    click(tab.part(MasterPart::Kind::limit_head), {22, 22});

    // Thresh dragged up; AUTO.
    drag_up(tab.knob(MasterCtl::comp_thresh), 50);
    CHECK(engine.master_comp().params[static_cast<std::size_t>(pun::engine::CompParam::threshold)] > -18.0f);
    tap(*tab.choice(MasterSwitch::comp_auto));
    CHECK(engine.master_comp().auto_makeup);
    // The master level goes above 0 dB, up to +6 (ADR 0372).
    drag_up(tab.knob(MasterCtl::level), 200);
    CHECK(engine.master_level_db() > 0.0f);
    CHECK(engine.master_level_db() <= 6.0f);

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
    CHECK_FALSE(tab.part(MasterPart::Kind::comp_head).isVisible());
    tap(tab.part(MasterPart::Kind::pick, 2));
    CHECK(picked == 2);
    CHECK(model.state().outputs.cue_pair == 2);
    CHECK(tab.tab_ui().mode() == Mode::controls);
    // MAIN's picker shows the first pair; CANCEL.
    tap(tab.part(MasterPart::Kind::main_out));
    CHECK(tab.tab_ui().mode() == Mode::pick_main);
    tap(tab.part(MasterPart::Kind::pick_cancel));
    CHECK(tab.tab_ui().mode() == Mode::controls);
    // CUE MIX dragged; ALL TO MAIN (and a tap on the cue list) sends every
    // cued track back to MAIN.
    drag_up(tab.knob(MasterCtl::cue_mix), 40);
    CHECK(engine.cue_mix() > 0.35f);
    (void)model.set_track_cue(0, true);
    (void)model.set_track_cue(2, true);
    frame();
    tap(tab.part(MasterPart::Kind::cue_clear));
    CHECK_FALSE(engine.track_cue(0));
    CHECK_FALSE(engine.track_cue(2));
    (void)model.set_track_cue(1, true);
    frame();
    tap(tab.part(MasterPart::Kind::cue_list));
    CHECK_FALSE(engine.track_cue(1));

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

    // HEIGHT; at 400 True Peak and the click (a row under the cue list at 1280).
    tap(tab.part(MasterPart::Kind::height));
    CHECK(heights == 1);
    tab.setBounds(0, -170, 1096, 400);
    tab.set_height(pun::ui::BottomHeight::grown);
    frame();
    tap(*tab.choice(MasterSwitch::limit_tp));
    CHECK_FALSE(engine.master_limit().true_peak);
    tap(*tab.choice(MasterSwitch::count_in));
    CHECK(engine.count_in_bars() == 1);
    tap(*tab.choice(MasterSwitch::click_on));
    CHECK(engine.click_on());
    CHECK(tab.choice(MasterSwitch::click_on)->getY() > tab.part(MasterPart::Kind::cue_clear).getBottom());

    tab.setBounds(0, 0, 1096, 220);
    tab.set_height(pun::ui::BottomHeight::normal);
    frame();

    // MIDI learn: a tap picks a part (and changes nothing); a learned CC sets
    // Thresh, a press COMP ON.
    pun::ui::LearnSession learn;
    tab.set_learn(&learn);
    learn.start();
    frame();
    const bool comp_on = engine.master_comp().on;
    click(tab.part(MasterPart::Kind::comp_head), {22, 22});
    CHECK(learn.target() == "master_comp_on");
    CHECK(engine.master_comp().on == comp_on);
    tap(tab.knob(MasterCtl::comp_ratio));
    CHECK(learn.target() == "master_comp_ratio");
    tap(tab.part(MasterPart::Kind::cue_clear));
    CHECK(learn.target() == "master_cue_clear");
    tap(tab.part(MasterPart::Kind::panic));
    CHECK(learn.target() == "panic");
    pun::engine::AppAction cc;
    cc.name = "master_comp_thresh";
    cc.continuous = true;
    cc.value = 0.0f;
    tab.perform(*pun::ui::parse_master_action(cc.name), cc);
    CHECK(engine.master_comp().params[static_cast<std::size_t>(pun::engine::CompParam::threshold)] == -60.0f);
    pun::engine::AppAction press;
    press.name = "master_comp_on";
    press.pressed = true;
    tab.perform(*pun::ui::parse_master_action(press.name), press);
    CHECK(engine.master_comp().on != comp_on);
    learn.stop();
    frame();

    // Folded: a tap on a head's name unfolds; the level and CUE MIX are horizontal.
    tab.setBounds(0, 0, 1096, 64);
    tab.set_height(pun::ui::BottomHeight::folded);
    frame();
    click(tab.part(MasterPart::Kind::limit_head), {100, 22});
    CHECK(unfolds == 1);
    CHECK(tab.knob(MasterCtl::level).isShowing());
    CHECK(tab.knob(MasterCtl::level).getWidth() > tab.knob(MasterCtl::level).getHeight());
    CHECK(tab.knob(MasterCtl::cue_mix).isShowing());
    CHECK(tab.knob(MasterCtl::cue_mix).getWidth() > tab.knob(MasterCtl::cue_mix).getHeight());

    CHECK_FALSE(tab.hasKeyboardFocus(true));
    window.removeFromDesktop();
}

TEST_CASE("master ui: VIEW swaps the cue block for the spectrum; chips, CLEAR, the readout, the taps only while shown",
          "[ui][master][spectrum][desktop]")
{
    // Issue #226 (ADR 0255).
    using pun::engine::AnalysisPoint;
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    auto& taps = model.spectrum();

    juce::Component window;
    MasterTabComponent tab(model);
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    window.setBounds(area.getX(), area.getY(), 1096, 220);
    tab.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(tab);
    pun::ui::TrackList list(pun::ui::max_tracks, 10); // 10 tracks on the row
    std::size_t offset = 0;
    std::vector<std::string> notes;
    tab.track_list = [&]() -> const pun::ui::TrackList& { return list; };
    tab.row_offset = [&] { return offset; };
    tab.on_note = [&](const juce::String& t) { notes.push_back(t.toStdString()); };
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        tab.tick(model.update(now), now);
    };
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
        time += 1000;
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto tap = [&](juce::Component& c) { click(c, c.getLocalBounds().getCentre()); };
    frame();

    // VIEW: CUE at first; nothing wanted.
    auto& view = tab.part(MasterPart::Kind::view);
    CHECK(view.isShowing());
    CHECK(view.getWidth() >= 44);
    CHECK(view.getHeight() >= 44);
    CHECK_FALSE(tab.spectrum_view());
    CHECK(tab.part(MasterPart::Kind::main_out).isShowing());
    CHECK(taps.points_wanted() == 0);

    // SPECTRUM: the cue block goes, the spectrum and its chips come; COMP,
    // the fader and PANIC stay; MAIN's tap wanted.
    tap(view);
    REQUIRE(tab.spectrum_view());
    CHECK(tab.spectrum_shown());
    for (const auto k : {MasterPart::Kind::main_out, MasterPart::Kind::cue_out, MasterPart::Kind::cue_list,
                         MasterPart::Kind::cue_clear}) {
        CHECK_FALSE(tab.part(k).isVisible());
    }
    CHECK_FALSE(tab.knob(MasterCtl::cue_mix).isVisible());
    CHECK_FALSE(tab.knob(MasterCtl::cue_level).isVisible());
    CHECK(tab.knob(MasterCtl::level).isShowing());
    CHECK(tab.knob(MasterCtl::comp_thresh).isShowing());
    CHECK(tab.part(MasterPart::Kind::panic).isShowing());
    CHECK(tab.spectrum().isShowing());
    CHECK(tab.part(MasterPart::Kind::spec_clear).isShowing());
    CHECK(taps.wants(AnalysisPoint::main) == 1);
    for (int i = 0; i < 8; ++i) {
        CHECK(tab.part(MasterPart::Kind::spec_chip, i).isShowing());
        CHECK(tab.chip_position(i) == static_cast<std::size_t>(i));
    }

    // Chips: on and off; a 5th refused with a note.
    for (const int i : {1, 0, 2, 3}) {
        tap(tab.part(MasterPart::Kind::spec_chip, i));
    }
    CHECK(tab.overlay().tracks() == std::vector<std::size_t>{1, 0, 2, 3});
    for (const std::size_t t : {std::size_t{0}, std::size_t{1}, std::size_t{2}, std::size_t{3}}) {
        CHECK(taps.wants(AnalysisPoint::track_post, t) == 1);
    }
    CHECK(taps.points_wanted() == 5);
    tap(tab.part(MasterPart::Kind::spec_chip, 4));
    CHECK(tab.overlay().tracks().size() == 4);
    REQUIRE(notes.size() == 1);
    CHECK(notes.back() == std::string(pun::ui::overlay_full_note));
    tap(tab.part(MasterPart::Kind::spec_chip, 0));
    CHECK_FALSE(tab.overlay().contains(0));
    CHECK(taps.wants(AnalysisPoint::track_post, 0) == 0);
    tap(tab.part(MasterPart::Kind::spec_chip, 4));
    CHECK(tab.overlay().contains(4));
    // The curves: MAIN filled first, then each overlay in its colour.
    REQUIRE(tab.spectrum().curves().size() == 5);
    CHECK(tab.spectrum().curves()[0].filled);
    CHECK(tab.spectrum().curves()[0].analyzer == taps.find(AnalysisPoint::main));
    CHECK(tab.spectrum().curves()[1].label == "T02");

    // The readout: where the plot was touched, kept there.
    CHECK_FALSE(tab.spectrum().readout());
    click(tab.spectrum(), {tab.spectrum().getWidth() / 2, tab.spectrum().getHeight() / 2});
    REQUIRE(tab.spectrum().readout().has_value());
    CHECK(*tab.spectrum().readout() == Catch::Approx(0.5).margin(0.01));
    const auto text = tab.spectrum().readout_text().toStdString();
    CHECK(text.find("HZ") != std::string::npos);
    CHECK(text.find(" CT") != std::string::npos);
    CHECK(text.find("T02 ") != std::string::npos);
    CHECK(text.find("T05 ") != std::string::npos);
    for (int k = 0; k < 5; ++k) {
        frame();
    }
    CHECK(tab.spectrum().readout().has_value());

    // The chips follow the TRACKS row's scroll (8 of the 10 at most).
    offset = 5;
    frame();
    CHECK(tab.chip_position(0) == std::size_t{2});
    CHECK(tab.chip_position(7) == std::size_t{9});
    offset = 0;
    frame();

    // MIDI learn: VIEW, a chip by its row position, CLEAR.
    pun::ui::LearnSession learn;
    tab.set_learn(&learn);
    learn.start();
    frame();
    tap(view);
    CHECK(learn.target() == "master_view");
    CHECK(tab.spectrum_view());
    tap(tab.part(MasterPart::Kind::spec_chip, 6));
    CHECK(learn.target() == "master_spectrum_t07");
    tap(tab.part(MasterPart::Kind::spec_clear));
    CHECK(learn.target() == "master_spectrum_clear");
    learn.stop();
    tab.set_learn(nullptr);
    frame();
    pun::engine::AppAction press;
    press.pressed = true;
    press.name = "master_spectrum_t08";
    tab.perform(*pun::ui::parse_master_action(press.name), press);
    CHECK_FALSE(tab.overlay().contains(7)); // 4 on already: refused
    press.name = "master_spectrum_clear";
    tab.perform(*pun::ui::parse_master_action(press.name), press);
    CHECK(tab.overlay().empty());
    CHECK(taps.points_wanted() == 1);
    press.name = "master_spectrum_t08";
    tab.perform(*pun::ui::parse_master_action(press.name), press);
    CHECK(tab.overlay().contains(7));
    // A track taken off the row leaves the overlay.
    REQUIRE(list.remove(*list.position_of(7)));
    frame();
    CHECK(tab.overlay().empty());
    tap(tab.part(MasterPart::Kind::spec_chip, 1));
    CHECK(taps.points_wanted() == 2);

    // Off screen: another tab, 64, the picker... nothing wanted.
    tab.setVisible(false);
    CHECK(taps.points_wanted() == 0);
    CHECK_FALSE(tab.spectrum().readout()); // the view changed
    tab.setVisible(true);
    frame();
    CHECK(taps.points_wanted() == 2);
    tab.setBounds(0, 0, 1096, 64);
    tab.set_height(pun::ui::BottomHeight::folded);
    frame();
    CHECK_FALSE(tab.spectrum().isVisible());
    CHECK_FALSE(view.isVisible()); // no VIEW at 64
    CHECK(taps.points_wanted() == 0);
    tab.setBounds(0, 0, 1096, 220);
    tab.set_height(pun::ui::BottomHeight::normal);
    frame();
    CHECK(taps.points_wanted() == 2);
    // VIEW: CUE again: the cue block back, the taps let go.
    tap(view);
    CHECK_FALSE(tab.spectrum_view());
    CHECK(tab.part(MasterPart::Kind::main_out).isShowing());
    CHECK(tab.knob(MasterCtl::cue_mix).isShowing());
    CHECK_FALSE(tab.spectrum().isVisible());
    CHECK(taps.points_wanted() == 0);
    CHECK(tab.overlay().tracks().size() == 1); // the overlay stays for next time

    CHECK_FALSE(tab.hasKeyboardFocus(true));
    window.removeFromDesktop();
}
