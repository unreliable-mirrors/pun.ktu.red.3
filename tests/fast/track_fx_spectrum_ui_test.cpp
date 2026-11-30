// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The spectrum on TRACK FX (issue #225, ADR 0255) through a real window's
// peer: VIEW shows SPECTRUM in the slots' place with the 8 heads above it;
// POST is wanted (only) while it shows, PRE / POST swaps the tap, at 400
// both (the other dashed); a press puts the readout, which stays, and VIEW
// clears it; a head's ON works, a name goes back to SLOTS on its page; the
// selected track moves the taps; an EQ picture at 400 wants POST; hidden,
// nothing is wanted; learned presses flip VIEW and PRE / POST.

#include "TrackFx.h"

#include "support/desktop_window.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

using pun::app::TfxPart;
using pun::app::TrackFxComponent;
using pun::engine::AnalysisPoint;
using pun::engine::EffectType;
using View = pun::ui::TrackFxUi::View;

TEST_CASE("track fx ui: VIEW shows the selected track's spectrum, its taps wanted only while shown; PRE / POST, the "
          "readout, the heads, 400, an EQ picture, learn",
          "[ui][track_fx][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    REQUIRE(model.set_track_fx(0, 0, EffectType::filter));
    REQUIRE(model.set_track_fx(0, 5, EffectType::distortion));

    // The 1920 bottom row at 220.
    juce::Component window;
    TrackFxComponent tab(model);
    window.setSize(1736, 400);
    tab.setBounds(0, 0, 1736, 220);
    window.addAndMakeVisible(tab);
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
    const auto down = juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier);
    const auto click = [&](juce::Component& c, juce::Point<int> at) {
        REQUIRE(c.isShowing());
        CHECK_FALSE(c.getWantsKeyboardFocus());
        const auto p = window.getLocalPoint(&c, at);
        mouse(p, down);
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto tap = [&](juce::Component& c) { click(c, c.getLocalBounds().getCentre()); };
    const auto wants = [&](AnalysisPoint p, std::size_t t = 0) { return model.spectrum().wants(p, t); };
    auto& spectrum = tab.spectrum_view();

    // SLOTS: nothing wanted.
    CHECK(wants(AnalysisPoint::track_post) == 0);
    CHECK(wants(AnalysisPoint::track_pre) == 0);
    CHECK_FALSE(spectrum.isVisible());

    // VIEW: the spectrum in the slots' place, the heads above it, POST wanted.
    tap(tab.part(TfxPart::Kind::view));
    REQUIRE(tab.tab_ui().view() == View::spectrum);
    CHECK(spectrum.isShowing());
    CHECK_FALSE(tab.part(TfxPart::Kind::slot, 0).isVisible());
    CHECK_FALSE(tab.part(TfxPart::Kind::peek, 4).isVisible());
    for (int i = 0; i < 8; ++i) {
        CHECK(tab.part(TfxPart::Kind::spec_head, i).isShowing());
    }
    CHECK(tab.end_control(pun::ui::EndCtl::level)->isShowing()); // the channel end stays
    CHECK(wants(AnalysisPoint::track_post) == 1);
    CHECK(wants(AnalysisPoint::track_pre) == 0);
    CHECK(model.spectrum().points_wanted() == 1);
    CHECK(spectrum.getWidth() > 1200);

    // PRE / POST: the left half is PRE.
    auto& taps = tab.part(TfxPart::Kind::spec_taps);
    click(taps, {10, 22});
    CHECK(tab.tab_ui().pre());
    CHECK(wants(AnalysisPoint::track_pre) == 1);
    CHECK(wants(AnalysisPoint::track_post) == 0);
    click(taps, {taps.getWidth() - 10, 22});
    CHECK_FALSE(tab.tab_ui().pre());
    CHECK(wants(AnalysisPoint::track_post) == 1);
    CHECK(wants(AnalysisPoint::track_pre) == 0);

    // The readout: a press puts it; it stays after the release.
    CHECK_FALSE(spectrum.readout());
    click(spectrum, {spectrum.getWidth() * 2 / 3, spectrum.getHeight() / 2});
    REQUIRE(spectrum.readout());
    CHECK(std::abs(*spectrum.readout() - 2.0 / 3.0) < 0.01); // 2 kHz
    CHECK(spectrum.readout_text().startsWith("2.0K HZ"));
    frame();
    CHECK(spectrum.readout());

    // The heads: ON works (the left 44 px from 110 px); a name goes back to
    // SLOTS on its page, and the readout goes with the view.
    REQUIRE(tab.spectrum_layout().heads[5].w >= 110);
    click(tab.part(TfxPart::Kind::spec_head, 5), {20, 20});
    CHECK_FALSE(engine.track_fx(0).slots[5].on);
    click(tab.part(TfxPart::Kind::spec_head, 5), {20, 20});
    CHECK(engine.track_fx(0).slots[5].on);
    click(tab.part(TfxPart::Kind::spec_head, 5), {90, 20});
    CHECK(tab.tab_ui().view() == View::slots);
    CHECK(tab.tab_ui().page() == 1);
    CHECK(tab.part(TfxPart::Kind::slot, 5).isShowing());
    CHECK_FALSE(spectrum.readout());
    CHECK(wants(AnalysisPoint::track_post) == 0);

    // At 400: both taps, the other one dashed.
    tab.setBounds(0, 0, 1736, 400);
    tab.set_height(pun::ui::BottomHeight::grown);
    tap(tab.part(TfxPart::Kind::view));
    REQUIRE(tab.tab_ui().view() == View::spectrum);
    CHECK(wants(AnalysisPoint::track_post) == 1);
    CHECK(wants(AnalysisPoint::track_pre) == 1);
    CHECK(tab.spectrum_layout().heads[0].h == 52);

    // Another track selected: the taps move with it.
    REQUIRE(model.select_track(1));
    frame();
    CHECK(tab.spectrum_track() == 1);
    CHECK(wants(AnalysisPoint::track_post, 0) == 0);
    CHECK(wants(AnalysisPoint::track_pre, 0) == 0);
    CHECK(wants(AnalysisPoint::track_post, 1) == 1);
    CHECK(wants(AnalysisPoint::track_pre, 1) == 1);
    REQUIRE(model.select_track(0));
    frame();
    CHECK(wants(AnalysisPoint::track_post, 0) == 1);
    CHECK(wants(AnalysisPoint::track_post, 1) == 0);

    // Learned presses: PRE / POST, then VIEW.
    {
        pun::engine::AppAction press;
        press.pressed = true;
        press.name = "trackfx_spectrum_pre";
        tab.perform(*pun::ui::parse_track_fx_action(press.name), press);
        CHECK(tab.tab_ui().pre());
        press.name = "trackfx_view";
        tab.perform(*pun::ui::parse_track_fx_action(press.name), press);
        frame();
        CHECK(tab.tab_ui().view() == View::slots);
    }
    // SLOTS at 400 without an EQ: nothing; an EQ's picture: its POST (faint behind the curve).
    CHECK(model.spectrum().points_wanted() == 0);
    REQUIRE(model.set_track_fx(0, 6, EffectType::eq));
    frame();
    frame();
    CHECK(tab.part(TfxPart::Kind::picture, 6).isShowing());
    CHECK(tab.picture_under(tab.part(TfxPart::Kind::picture, 6)));
    CHECK(wants(AnalysisPoint::track_post) == 1);
    CHECK(wants(AnalysisPoint::track_pre) == 0);
    {
        // It paints (its spectrum under the curve's image) without trouble.
        juce::Image img(juce::Image::ARGB, 300, 200, true);
        juce::Graphics g(img);
        tab.part(TfxPart::Kind::picture, 6).paintEntireComponent(g, false);
        juce::Image plot(juce::Image::ARGB, 1300, 400, true);
        juce::Graphics pg(plot);
        spectrum.paintEntireComponent(pg, false);
    }

    // Hidden: every tap let go. Shown again: wanted again.
    tab.setVisible(false);
    frame();
    CHECK(model.spectrum().points_wanted() == 0);
    tab.setVisible(true);
    frame();
    CHECK(wants(AnalysisPoint::track_post) == 1);

    // At 64: no VIEW, nothing wanted.
    tab.set_height(pun::ui::BottomHeight::folded);
    tab.setBounds(0, 0, 1736, 64);
    frame();
    CHECK_FALSE(tab.part(TfxPart::Kind::view).isVisible());
    CHECK(model.spectrum().points_wanted() == 0);

    CHECK_FALSE(tab.hasKeyboardFocus(true));
    window.removeFromDesktop();
}

TEST_CASE("track fx ui: at 1280 the heads above the spectrum are whole ON toggles", "[ui][track_fx][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    REQUIRE(model.set_track_fx(0, 2, EffectType::tremolo));

    juce::Component window;
    TrackFxComponent tab(model);
    window.setSize(1096, 220);
    tab.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(tab);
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
    const auto tap_at = [&](juce::Component& c, juce::Point<int> at) {
        REQUIRE(c.isShowing());
        const auto p = window.getLocalPoint(&c, at).toFloat();
        for (const auto mods : {juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), juce::ModifierKeys()}) {
            time += 20;
            pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p, mods,
                                  juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        }
        frame();
    };

    tap_at(tab.part(TfxPart::Kind::view), {28, 22});
    REQUIRE(tab.tab_ui().view() == View::spectrum);
    auto& head = tab.part(TfxPart::Kind::spec_head, 2);
    CHECK(head.getWidth() >= 80);
    CHECK(head.getWidth() < 110);
    tap_at(head, {head.getWidth() - 10, 20}); // anywhere on it
    CHECK_FALSE(engine.track_fx(0).slots[2].on);
    CHECK(tab.tab_ui().view() == View::spectrum);
    tap_at(tab.part(TfxPart::Kind::spec_head, 4), {40, 20}); // an empty one: + ADD's page in SLOTS
    CHECK(tab.tab_ui().view() == View::slots);
    CHECK(tab.tab_ui().page() == 1);
    window.removeFromDesktop();
}
