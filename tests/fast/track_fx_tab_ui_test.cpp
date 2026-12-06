// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The TRACK FX tab (issue #86) through a real window's peer: + ADD on an
// empty slot and the add strip put a DISTORTION into that slot; its Drive is
// dragged and Type tapped; the ON square turns it off; CHAIN BYPASS; a
// right-click opens the edit strip: MOVE into the empty slot, DUPLICATE,
// REPLACE, the two-step delete; COMP ON and AUTO; MUTE, SOLO and CUE under Pan,
// the CLIP tap; HEIGHT; at 64 a tap on an effect unfolds; MIDI learn picks
// a part and a learned CC sets a knob; nothing takes the keyboard focus.
// LO-FI (issue #193): picked from the add strip, AGE dragged up reaches
// the engine. AUTOPAN (issue #215): picked, Shape cycled, the live dot at 400.
// DELAY and REVERB (issue #220): picked, their 3 x 2 tiles, PING, Tail on
// Stop, Rate Mode, FREEZE tapped and pressed by a learned control.
// 8 slots (issue #219): PAGE and the peek, the strips' heads, a swap, learn
// on the hidden page, the folded row.
// EQ (issue #228): picked, a gain dragged both ways and double-tapped to 0 dB,
// the picture following a tile's modulated value.

#include "TrackFx.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/delay_effect.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

using Catch::Approx;
using pun::app::TfxPart;
using pun::app::TrackFxComponent;
using pun::engine::DistortionEffect;
using pun::engine::EffectType;
using pun::ui::EndCtl;
using Mode = pun::ui::TrackFxUi::Mode;

TEST_CASE("track fx ui: slots, the strips, the channel end and learn drive the engine through a real window; no focus",
          "[ui][track_fx][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // The 1280 bottom row at 220.
    juce::Component window;
    TrackFxComponent tab(model);
    window.setSize(1096, 220);
    tab.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(tab);
    int heights = 0;
    int unfolds = 0;
    tab.on_height = [&] { ++heights; };
    tab.on_unfold = [&] { ++unfolds; };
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
    const auto chain = [&] { return engine.track_fx(0); };

    // + ADD on slot 2: DISTORTION goes there, on; slot 1 stays empty.
    tap(tab.part(TfxPart::Kind::slot, 1));
    REQUIRE(tab.tab_ui().mode() == Mode::add);
    tap(tab.part(TfxPart::Kind::pick, 1));
    REQUIRE(chain().slots[1].type == EffectType::distortion);
    CHECK(chain().slots[1].on);
    CHECK(chain().slots[0].type == EffectType::none);
    CHECK(tab.tab_ui().mode() == Mode::slots);

    // Drive dragged up; Type tapped (SOFT -> HARD).
    auto* drive = tab.slot_control(1, *pun::ui::track_fx_control_index(EffectType::distortion, "drive"));
    REQUIRE(drive != nullptr);
    REQUIRE(drive->isShowing());
    {
        const auto from = window.getLocalPoint(drive, drive->getLocalBounds().getCentre());
        mouse(from, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        for (int k = 1; k <= 5; ++k) {
            mouse(from - juce::Point<int>(0, 10 * k), juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
            frame();
        }
        mouse(from - juce::Point<int>(0, 50), juce::ModifierKeys());
        frame();
    }
    CHECK(chain().slots[1].params.values[DistortionEffect::drive] > 18.0f);
    tap(*tab.slot_control(1, *pun::ui::track_fx_control_index(EffectType::distortion, "type")));
    CHECK(chain().slots[1].params.values[DistortionEffect::type] == 1.0f);

    // The ON square (the head's left 44 px) turns it off, and on.
    click(tab.part(TfxPart::Kind::slot, 1), {22, 22});
    CHECK_FALSE(chain().slots[1].on);
    click(tab.part(TfxPart::Kind::slot, 1), {22, 22});
    CHECK(chain().slots[1].on);
    // CHAIN BYPASS and back.
    tap(tab.part(TfxPart::Kind::chain));
    CHECK(chain().bypass);
    tap(tab.part(TfxPart::Kind::chain));
    CHECK_FALSE(chain().bypass);

    // The edit strip: MOVE left into the empty slot, DUPLICATE, REPLACE, delete.
    right_click(tab.part(TfxPart::Kind::slot, 1));
    REQUIRE(tab.tab_ui().mode() == Mode::edit);
    auto& strip = tab.edit_strip();
    REQUIRE(strip.isShowing());
    CHECK_FALSE(strip.action(0)->unavailable());
    tap(*strip.action(0)); // MOVE left
    CHECK(chain().slots[0].type == EffectType::distortion);
    CHECK(chain().slots[1].type == EffectType::none);
    CHECK(tab.tab_ui().strip_slot() == 0);
    CHECK(strip.action(0)->unavailable()); // at the start now
    tap(*strip.action(2)); // DUPLICATE: into slot 2
    CHECK(chain().slots[1].type == EffectType::distortion);
    CHECK(chain().slots[1].params.values[DistortionEffect::type] == 1.0f);
    tap(*strip.action(3)); // REPLACE ... with FILTER
    REQUIRE(tab.tab_ui().mode() == Mode::replace);
    tap(tab.part(TfxPart::Kind::pick, 3));
    CHECK(chain().slots[0].type == EffectType::filter);
    CHECK(tab.tab_ui().mode() == Mode::slots);
    right_click(tab.part(TfxPart::Kind::slot, 1));
    auto& bin = strip.delete_button();
    click(bin, {22, bin.getHeight() / 2}); // the bin
    REQUIRE(bin.state() == pun::ui::TwoStepDelete::State::armed);
    click(bin, {bin.getWidth() - 22, bin.getHeight() / 2}); // the check
    CHECK(chain().slots[1].type == EffectType::none);
    CHECK(chain().slots[0].type == EffectType::filter); // nothing moved
    CHECK(tab.tab_ui().mode() == Mode::slots);

    // The channel end: COMP ON, AUTO, MUTE/SOLO (ADR 0332), CUE stacked under a full-width Pan (ADR 0248), a Pan drag.
    tap(tab.part(TfxPart::Kind::comp_on));
    CHECK(engine.track_comp(0).on);
    tap(tab.comp_auto());
    CHECK(engine.track_comp(0).auto_makeup);
    // One MUTE/SOLO button: OFF -> MUTE -> SOLO -> OFF.
    tap(tab.part(TfxPart::Kind::mute_solo));
    CHECK(engine.track_channel(0).mute);
    CHECK_FALSE(engine.track_solo(0));
    tap(tab.part(TfxPart::Kind::mute_solo));
    CHECK_FALSE(engine.track_channel(0).mute);
    CHECK(engine.track_solo(0));
    tap(tab.part(TfxPart::Kind::mute_solo));
    CHECK_FALSE(engine.track_channel(0).mute);
    CHECK_FALSE(engine.track_solo(0));
    tap(tab.part(TfxPart::Kind::cue));
    CHECK(engine.track_cue(0));
    {
        // Stacked: MUTE/SOLO, CUE as wide as Pan, under it (issue #221).
        const auto pan = tab.end_control(EndCtl::pan)->getBounds();
        const auto mute = tab.part(TfxPart::Kind::mute_solo).getBounds();
        const auto cue = tab.part(TfxPart::Kind::cue).getBounds();
        CHECK(mute.getX() == pan.getX());
        CHECK(mute.getWidth() == pan.getWidth());
        CHECK(mute.getY() > pan.getBottom());
        CHECK(cue.getY() > mute.getBottom());
    }
    {
        auto* pan = tab.end_control(EndCtl::pan);
        REQUIRE(pan != nullptr);
        const auto from = window.getLocalPoint(pan, pan->getLocalBounds().getCentre());
        mouse(from, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        for (int k = 1; k <= 4; ++k) {
            mouse(from + juce::Point<int>(10 * k, 0), juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
            frame();
        }
        mouse(from + juce::Point<int>(40, 0), juce::ModifierKeys());
        frame();
    }
    CHECK(engine.track_channel(0).pan > 0.2f);
    // CLIP: a tap clears the latch.
    const_cast<pun::ui::ViewState&>(model.state()).tracks[0].clip_latched = true;
    frame();
    tap(tab.part(TfxPart::Kind::clip));
    CHECK_FALSE(model.state().tracks[0].clip_latched);
    // HEIGHT.
    tap(tab.part(TfxPart::Kind::height));
    CHECK(heights == 1);

    // MIDI learn: a tap picks a part (and changes nothing); a learned CC sets
    // the FILTER's cutoff in slot 1, a press MUTE.
    pun::ui::LearnSession learn;
    tab.set_learn(&learn);
    learn.start();
    frame();
    tap(tab.part(TfxPart::Kind::chain));
    CHECK(learn.target() == "trackfx_bypass");
    CHECK_FALSE(chain().bypass);
    tap(*tab.end_control(EndCtl::level));
    CHECK(learn.target() == "trackfx_level");
    pun::engine::AppAction cc;
    cc.name = "trackfx_fx1_cutoff";
    cc.continuous = true;
    cc.value = 1.0f;
    tab.perform(*pun::ui::parse_track_fx_action(cc.name), cc);
    CHECK(chain().slots[0].params.values[pun::engine::FilterEffect::cutoff] == Approx(20000.0f));
    pun::engine::AppAction press;
    press.name = "trackfx_mute";
    press.pressed = true;
    tab.perform(*pun::ui::parse_track_fx_action(press.name), press);
    CHECK(engine.track_channel(0).mute);
    // trackfx_mute_solo cycles, as the button (ADR 0332): MUTE -> SOLO.
    press.name = "trackfx_mute_solo";
    tab.perform(*pun::ui::parse_track_fx_action(press.name), press);
    CHECK_FALSE(engine.track_channel(0).mute);
    CHECK(engine.track_solo(0));
    tab.perform(*pun::ui::parse_track_fx_action(press.name), press);
    CHECK_FALSE(engine.track_solo(0));
    // Pinned to another track.
    press.name = "trackfx_t02_cue";
    tab.perform(*pun::ui::parse_track_fx_action(press.name), press);
    CHECK(engine.track_cue(1));
    learn.stop();
    frame();

    // Folded at 1280: 8 heads of 70 px, the whole head its ON toggle (ADR
    // 0248: unfold with HEIGHT); an empty head is + ADD.
    tab.set_height(pun::ui::BottomHeight::folded);
    frame();
    REQUIRE(tab.part(TfxPart::Kind::slot, 7).isShowing());
    CHECK(tab.part(TfxPart::Kind::slot, 0).getWidth() == 70);
    click(tab.part(TfxPart::Kind::slot, 0), {60, 22});
    CHECK_FALSE(chain().slots[0].on);
    CHECK(unfolds == 0);
    click(tab.part(TfxPart::Kind::slot, 0), {60, 22});
    CHECK(chain().slots[0].on);
    CHECK(tab.end_control(EndCtl::level)->isShowing()); // the horizontal Level

    CHECK_FALSE(tab.hasKeyboardFocus(true));
    window.removeFromDesktop();
}

TEST_CASE("track fx ui: LO-FI from the add strip, AGE turned up reaches the engine", "[ui][track_fx][desktop]")
{
    using L = pun::engine::LofiEffect;
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // The 1280 bottom row at 220 (a 1920 window may not fit the screen).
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

    // + ADD on slot 1, LO-FI (the fifth type).
    tap(tab.part(TfxPart::Kind::slot, 0));
    REQUIRE(tab.tab_ui().mode() == Mode::add);
    tap(tab.part(TfxPart::Kind::pick, 4));
    REQUIRE(chain().slots[0].type == EffectType::lofi);
    CHECK(chain().slots[0].params.values[L::age] == 0.0f);

    // AGE first, the parts beside it (the band and Mix show at 400); dragged up.
    auto* age = tab.slot_control(0, *pun::ui::track_fx_control_index(EffectType::lofi, "age"));
    auto* wow = tab.slot_control(0, *pun::ui::track_fx_control_index(EffectType::lofi, "wow"));
    REQUIRE(age != nullptr);
    REQUIRE(age->isShowing());
    CHECK(age->getX() < wow->getX());
    for (const auto* key : {"flutter", "tapedrive", "hiss", "crackle"}) {
        CHECK(tab.slot_control(0, *pun::ui::track_fx_control_index(EffectType::lofi, key))->isShowing());
    }
    CHECK_FALSE(tab.slot_control(0, *pun::ui::track_fx_control_index(EffectType::lofi, "lowpass"))->isShowing());
    {
        const auto from = window.getLocalPoint(age, age->getLocalBounds().getCentre());
        mouse(from, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        for (int k = 1; k <= 5; ++k) {
            mouse(from - juce::Point<int>(0, 12 * k), juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
            frame();
        }
        mouse(from - juce::Point<int>(0, 60), juce::ModifierKeys());
        frame();
    }
    const float turned = chain().slots[0].params.values[L::age];
    CHECK(turned > 0.2f);
    CHECK(turned <= 1.0f);
    CHECK(chain().slots[0].params.values[L::wow] == 0.0f); // only AGE moved

    CHECK_FALSE(tab.hasKeyboardFocus(true));
    window.removeFromDesktop();
}

TEST_CASE("track fx ui: AUTOPAN from the add strip, Shape cycles to RANDOM; at 400 the dot follows its settings",
          "[ui][track_fx][desktop]")
{
    using A = pun::engine::AutopanEffect;
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // The 1280 bottom row at 400 (no audio device: the grid stays at beat 0).
    juce::Component window;
    TrackFxComponent tab(model);
    window.setSize(1096, 400);
    tab.setBounds(0, 0, 1096, 400);
    tab.set_height(pun::ui::BottomHeight::grown);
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
    const auto tap = [&](juce::Component& c) {
        REQUIRE(c.isShowing());
        const auto p = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto chain = [&] { return engine.track_fx(0); };

    // + ADD on slot 2, AUTOPAN (the sixth type).
    tap(tab.part(TfxPart::Kind::slot, 1));
    REQUIRE(tab.tab_ui().mode() == Mode::add);
    tap(tab.part(TfxPart::Kind::pick, 5));
    REQUIRE(chain().slots[1].type == EffectType::autopan);

    // TREMOLO's tiles, every one shown at 400; Shape tapped five times: RANDOM.
    for (const auto* key : {"rate", "depth", "shape", "phase", "mix", "ratemode", "launch"}) {
        INFO(key);
        auto* c = tab.slot_control(1, *pun::ui::track_fx_control_index(EffectType::autopan, key));
        REQUIRE(c != nullptr);
        CHECK(c->isShowing());
        CHECK(c->getWidth() >= 44);
    }
    auto* shape = tab.slot_control(1, *pun::ui::track_fx_control_index(EffectType::autopan, "shape"));
    for (int k = 0; k < 5; ++k) {
        tap(*shape);
    }
    CHECK(chain().slots[1].params.values[A::shape] == 5.0f);
    tap(*shape);
    CHECK(chain().slots[1].params.values[A::shape] == 0.0f); // round to SINE

    // The picture; the dot at the grid's beat 0: SINE at PHASE 90 is right.
    CHECK(tab.part(TfxPart::Kind::picture, 1).isShowing());
    CHECK(tab.pan_position(1) == Catch::Approx(0.0f).margin(1e-6)); // SINE at 0: the centre
    REQUIRE(model.set_track_fx_param(0, 1, A::phase, 90.0f));
    REQUIRE(model.set_track_fx_param(0, 1, A::depth, 0.8f));
    frame();
    CHECK(tab.pan_position(1) == Catch::Approx(0.8f));
    // Off: the sound isn't moved, the dot rests in the centre.
    REQUIRE(model.set_track_fx_on(0, 1, false));
    frame();
    CHECK(tab.pan_position(1) == 0.0f);
    REQUIRE(model.set_track_fx_on(0, 1, true));
    // FREE at 1 Hz runs on the picture's own clock: a quarter cycle in 250 ms.
    REQUIRE(model.set_track_fx_param(0, 1, A::rate_mode, 1.0f));
    REQUIRE(model.set_track_fx_param(0, 1, A::free_hz, 1.0f));
    REQUIRE(model.set_track_fx_param(0, 1, A::phase, 0.0f));
    frame();
    const float p0 = tab.pan_position(1);
    for (int k = 0; k < 12; ++k) {
        frame();
    }
    CHECK(tab.pan_position(1) != p0);
    CHECK(std::abs(tab.pan_position(1)) <= 0.8f + 1e-6f);

    CHECK_FALSE(tab.hasKeyboardFocus(true));
    window.removeFromDesktop();
}

TEST_CASE("track fx ui: 8 slots, PAGE and the peek, the strips' heads, learn on the hidden page", "[ui][track_fx][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    // 6 of 8 slots (as --demo-track-fx=n6).
    const EffectType types[] = {EffectType::filter, EffectType::distortion, EffectType::tremolo,
                                EffectType::lofi,   EffectType::autopan,    EffectType::bitcrusher};
    for (std::size_t i = 0; i < 6; ++i) {
        REQUIRE(model.set_track_fx(0, i, types[i]));
    }

    // The 1280 bottom row at 220.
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
    const auto mouse = [&](juce::Point<int> at, juce::ModifierKeys mods) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto click = [&](juce::Component& c, juce::Point<int> at) {
        REQUIRE(c.isShowing());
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
    const auto chain = [&] { return engine.track_fx(0); };
    const auto page = [&] { return tab.tab_ui().page(); };
    using K = TfxPart::Kind;

    // Page 1-4: its slots full, 5-8 in the peek on the right (100 px: the whole head ON).
    CHECK(page() == 0);
    CHECK(tab.part(K::slot, 0).isShowing());
    CHECK_FALSE(tab.part(K::slot, 4).isVisible());
    CHECK_FALSE(tab.slot_control(4, *pun::ui::track_fx_control_index(EffectType::autopan, "depth"))->isVisible());
    REQUIRE(tab.part(K::peek, 4).isShowing());
    CHECK_FALSE(tab.part(K::peek, 0).isVisible());
    CHECK(tab.part(K::peek, 4).getWidth() == 100);
    CHECK(tab.part(K::peek, 4).getX() > tab.part(K::slot, 3).getRight());
    CHECK(tab.part(K::page).getHeight() >= 44);
    // ON works in the peek without turning the page.
    tap(tab.part(K::peek, 4));
    CHECK_FALSE(chain().slots[4].on);
    CHECK(page() == 0);
    tap(tab.part(K::peek, 4));
    CHECK(chain().slots[4].on);
    // The peek's title turns the page; the peek moves left of the slots.
    tap(tab.part(K::peek_title));
    CHECK(page() == 1);
    REQUIRE(tab.part(K::slot, 4).isShowing());
    CHECK(tab.slot_control(4, *pun::ui::track_fx_control_index(EffectType::autopan, "depth"))->isShowing());
    REQUIRE(tab.part(K::peek, 0).isShowing());
    CHECK(tab.part(K::peek, 0).getRight() < tab.part(K::slot, 4).getX());
    // PAGE flips back.
    tap(tab.part(K::page));
    CHECK(page() == 0);

    // A learned control moving slot 5 (hidden) doesn't turn the page: its
    // peek head shows the value for a moment.
    pun::engine::AppAction cc;
    cc.name = "trackfx_fx5_depth";
    cc.continuous = true;
    cc.value = 0.5f;
    tab.perform(*pun::ui::parse_track_fx_action(cc.name), cc);
    CHECK(chain().slots[4].params.values[pun::engine::AutopanEffect::depth] == Approx(0.5f));
    CHECK(page() == 0);
    CHECK(tab.flash(4).startsWith("DEPTH"));
    CHECK(tab.flash(0).isEmpty());
    for (int k = 0; k < 80; ++k) {
        frame(); // 1.6 s
    }
    CHECK(tab.flash(4).isEmpty());
    // On the page shown there is nothing to flash.
    cc.name = "trackfx_fx1_cutoff";
    tab.perform(*pun::ui::parse_track_fx_action(cc.name), cc);
    CHECK(tab.flash(0).isEmpty());

    // MIDI learn: PAGE and a peek head's ON are parts to pick; a learned PAGE flips.
    pun::ui::LearnSession learn;
    tab.set_learn(&learn);
    learn.start();
    frame();
    tap(tab.part(K::page));
    CHECK(learn.target() == "trackfx_page");
    CHECK(page() == 0);
    tap(tab.part(K::peek, 5));
    CHECK(learn.target() == "trackfx_fx6_on");
    CHECK(chain().slots[5].on);
    learn.stop();
    frame();
    pun::engine::AppAction press;
    press.name = "trackfx_page";
    press.pressed = true;
    tab.perform(*pun::ui::parse_track_fx_action(press.name), press);
    frame();
    CHECK(page() == 1);

    // The edit strip on slot 5: the 8 heads under it; a tap on slot 2's swaps
    // the two in one step, across the pages; the strip follows to slot 2.
    right_click(tab.part(K::slot, 4));
    REQUIRE(tab.tab_ui().mode() == Mode::edit);
    CHECK(tab.tab_ui().strip_slot() == 4);
    for (std::size_t i = 0; i < 8; ++i) {
        CHECK(tab.part(K::strip_head, static_cast<int>(i)).isShowing());
        CHECK(tab.part(K::strip_head, static_cast<int>(i)).getWidth() == 124);
    }
    CHECK(tab.edit_strip().action(0)->detail() == juce::String(juce::CharPointer_UTF8("TO 4 \xc2\xb7 PAGE 1-4")));
    click(tab.part(K::strip_head, 1), {80, 26});
    CHECK(chain().slots[1].type == EffectType::autopan);
    CHECK(chain().slots[4].type == EffectType::distortion);
    CHECK(chain().slots[0].type == EffectType::filter); // the others stay
    CHECK(chain().slots[2].type == EffectType::tremolo);
    CHECK(tab.tab_ui().strip_slot() == 1);
    CHECK(tab.strip_note() == "AUTOPAN MOVED TO SLOT 2, DISTORTION TO SLOT 5");
    CHECK(tab.edit_strip().action(1)->detail() == "SWAP WITH 3");
    // The ON square of a head under the strip still toggles.
    click(tab.part(K::strip_head, 5), {22, 26});
    CHECK_FALSE(chain().slots[5].on);
    CHECK(chain().slots[5].type == EffectType::bitcrusher); // not swapped
    tap(tab.edit_strip().done_button());
    CHECK(tab.tab_ui().mode() == Mode::slots);
    CHECK(page() == 0); // the effect's page
    CHECK(tab.strip_note().isEmpty());

    // + ADD on slot 7, then slot 8's empty head under the strip instead: TREMOLO there.
    tap(tab.part(K::peek_title));
    REQUIRE(page() == 1);
    tap(tab.part(K::slot, 6));
    REQUIRE(tab.tab_ui().mode() == Mode::add);
    CHECK(tab.tab_ui().strip_slot() == 6);
    tap(tab.part(K::strip_head, 0)); // filled: nothing
    CHECK(tab.tab_ui().strip_slot() == 6);
    tap(tab.part(K::strip_head, 7));
    CHECK(tab.tab_ui().strip_slot() == 7);
    tap(tab.part(K::pick, 0));
    CHECK(chain().slots[7].type == EffectType::tremolo);
    CHECK(chain().slots[6].type == EffectType::none);
    CHECK(page() == 1);

    // Folded: all 8 heads, no PAGE and no peek.
    tab.set_height(pun::ui::BottomHeight::folded);
    frame();
    for (std::size_t i = 0; i < 8; ++i) {
        CHECK(tab.part(K::slot, static_cast<int>(i)).isShowing());
    }
    CHECK_FALSE(tab.part(K::peek, 0).isVisible());
    CHECK_FALSE(tab.part(K::page).isVisible());

    CHECK_FALSE(tab.hasKeyboardFocus(true));
    window.removeFromDesktop();
}

TEST_CASE("track fx ui: DELAY and REVERB from the add strip, their 3 x 2 tiles, PING, FREEZE and a learned press; "
          "the pictures at 400",
          "[ui][track_fx][desktop]")
{
    using D = pun::engine::DelayEffect;
    using R = pun::engine::ReverbEffect;
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // The 1280 bottom row at 400.
    juce::Component window;
    TrackFxComponent tab(model);
    window.setSize(1096, 400);
    tab.setBounds(0, 0, 1096, 400);
    tab.set_height(pun::ui::BottomHeight::grown);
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
    const auto tap = [&](juce::Component& c) {
        REQUIRE(c.isShowing());
        const auto p = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto chain = [&] { return engine.track_fx(0); };
    const auto control = [&](std::size_t slot, EffectType type, const char* key) -> pun::app::Control& {
        auto* c = tab.slot_control(slot, *pun::ui::track_fx_control_index(type, key));
        REQUIRE(c != nullptr);
        return *c;
    };

    // + ADD on slot 1, DELAY (the seventh type): Mix 30% from the engine.
    tap(tab.part(TfxPart::Kind::slot, 0));
    REQUIRE(tab.tab_ui().mode() == Mode::add);
    tap(tab.part(TfxPart::Kind::pick, 6));
    REQUIRE(chain().slots[0].type == EffectType::delay);
    CHECK(chain().slots[0].mix == Approx(0.3f));
    // RATE FDBK PING over HP LP MIX, 44 px at least; Rate Mode and Tail on Stop under them.
    {
        const char* top[] = {"rate", "feedback", "ping"};
        const char* bottom[] = {"hp", "lp", "mix"};
        for (int k = 0; k < 3; ++k) {
            auto& a = control(0, EffectType::delay, top[k]);
            auto& b = control(0, EffectType::delay, bottom[k]);
            CHECK(a.isShowing());
            CHECK(b.isShowing());
            CHECK(a.getWidth() >= 44);
            CHECK(a.getHeight() >= 44);
            CHECK(b.getY() > a.getY());
            CHECK(b.getX() == a.getX());
        }
        CHECK(control(0, EffectType::delay, "ratemode").isShowing());
        CHECK(control(0, EffectType::delay, "tail").getY() > control(0, EffectType::delay, "mix").getY());
    }
    tap(control(0, EffectType::delay, "ping"));
    CHECK(chain().slots[0].params.values[D::ping_pong] == 1.0f);
    tap(control(0, EffectType::delay, "tail"));
    CHECK(chain().slots[0].params.values[D::tail_on_stop] == 0.0f);
    tap(control(0, EffectType::delay, "ratemode"));
    CHECK(chain().slots[0].params.values[D::time_mode] == 1.0f); // FREE: Rate in ms
    CHECK(tab.part(TfxPart::Kind::picture, 0).isShowing());

    // + ADD on slot 2, REVERB: Mix 25%; FREEZE tapped, then a learned press thaws it.
    tap(tab.part(TfxPart::Kind::slot, 1));
    tap(tab.part(TfxPart::Kind::pick, 7));
    REQUIRE(chain().slots[1].type == EffectType::reverb);
    CHECK(chain().slots[1].mix == Approx(0.25f));
    for (const auto* key : {"size", "decay", "freeze", "pre", "damp", "mix", "width", "tail"}) {
        INFO(key);
        CHECK(control(1, EffectType::reverb, key).isShowing());
    }
    tap(control(1, EffectType::reverb, "freeze"));
    CHECK(chain().slots[1].params.values[R::freeze] == 1.0f);
    pun::engine::AppAction press;
    press.name = "trackfx_fx2_freeze";
    press.pressed = true;
    tab.perform(*pun::ui::parse_track_fx_action(press.name), press);
    CHECK(chain().slots[1].params.values[R::freeze] == 0.0f);
    // A learned knob on Decay: its full turn is 20 s.
    pun::engine::AppAction cc;
    cc.name = "trackfx_fx2_decay";
    cc.continuous = true;
    cc.value = 1.0f;
    tab.perform(*pun::ui::parse_track_fx_action(cc.name), cc);
    CHECK(chain().slots[1].params.values[R::decay] == Approx(20.0f));
    CHECK(tab.part(TfxPart::Kind::picture, 1).isShowing());

    CHECK_FALSE(tab.hasKeyboardFocus(true));
    window.removeFromDesktop();
}

TEST_CASE("track fx ui: EQ from the add strip, a gain dragged up and down from 0 dB and double-tapped back; at 400 "
          "the curve follows modulation",
          "[ui][track_fx][desktop]")
{
    using Q = pun::engine::EqEffect;
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // The 1280 bottom row at 400: 141 px slots.
    juce::Component window;
    TrackFxComponent tab(model);
    window.setSize(1096, 400);
    tab.setBounds(0, 0, 1096, 400);
    tab.set_height(pun::ui::BottomHeight::grown);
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
    const auto tap = [&](juce::Component& c) {
        REQUIRE(c.isShowing());
        const auto p = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        mouse(p, down);
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto chain = [&] { return engine.track_fx(0); };
    const auto control = [&](const char* key) {
        auto* c = tab.slot_control(2, *pun::ui::track_fx_control_index(EffectType::eq, key));
        REQUIRE(c != nullptr);
        return c;
    };

    // + ADD on slot 3, EQ (the ninth type).
    tap(tab.part(TfxPart::Kind::slot, 2));
    REQUIRE(tab.tab_ui().mode() == Mode::add);
    tap(tab.part(TfxPart::Kind::pick, 8));
    REQUIRE(chain().slots[2].type == EffectType::eq);

    // By band: each frequency under its gain; Low Cut, Mid Q and Mix at 400.
    for (const auto* key : {"lowgain", "midgain", "highgain", "lowfreq", "midfreq", "highfreq", "lowcut", "midq", "mix"}) {
        INFO(key);
        CHECK(control(key)->isShowing());
        CHECK(control(key)->getWidth() >= 44);
        CHECK(control(key)->getHeight() >= 44);
    }
    CHECK(control("midfreq")->getX() == control("midgain")->getX());
    CHECK(control("midfreq")->getY() > control("midgain")->getBottom());
    CHECK(control("highgain")->getX() > control("midgain")->getRight());

    // Mid dragged up, then down past 0 dB; a double tap puts it back at 0 dB.
    auto* mid = control("midgain");
    const auto drag = [&](int dy) {
        const auto from = window.getLocalPoint(mid, mid->getLocalBounds().getCentre());
        mouse(from, down);
        for (int k = 1; k <= 5; ++k) {
            mouse(from + juce::Point<int>(0, dy * k / 5), down);
            frame();
        }
        mouse(from + juce::Point<int>(0, dy), juce::ModifierKeys());
        frame();
    };
    drag(-60);
    const float up = chain().slots[2].params.values[Q::mid_gain];
    CHECK(up > 2.0f);
    CHECK(up <= 18.0f);
    drag(150);
    CHECK(chain().slots[2].params.values[Q::mid_gain] < 0.0f);
    {
        const auto at = window.getLocalPoint(mid, mid->getLocalBounds().getCentre());
        for (int k = 0; k < 2; ++k) {
            mouse(at, down);
            mouse(at, juce::ModifierKeys());
        }
        frame();
    }
    CHECK(chain().slots[2].params.values[Q::mid_gain] == 0.0f);
    CHECK(chain().slots[2].params.values[Q::low_gain] == 0.0f); // only Mid moved

    // The picture draws the settings; under modulation, the tiles' values after it.
    REQUIRE(model.set_track_fx_param(0, 2, Q::mid_gain, 6.0f));
    frame();
    CHECK(tab.part(TfxPart::Kind::picture, 2).isShowing());
    CHECK(tab.picture_slot(2).params.values[Q::mid_gain] == 6.0f);
    CHECK(tab.picture_slot(2).params.values[Q::mid_freq] == Q::default_mid_hz);
    auto* mf = static_cast<pun::app::ValueControl*>(control("midfreq"));
    pun::ui::ModBracket b;
    b.span = pun::ui::mod_span(mf->normal(), 0.5f, pun::ui::Polarity::unipolar);
    b.tag = "M1";
    mf->set_modulation({b}, 1.0f); // as the bracket driver would: the top
    frame();
    CHECK(tab.picture_slot(2).params.values[Q::mid_freq] == Approx(Q::max_mid_hz).epsilon(1e-3));
    CHECK(tab.picture_slot(2).params.values[Q::mid_gain] == 6.0f);
    CHECK(chain().slots[2].params.values[Q::mid_freq] == Q::default_mid_hz); // the setting stays
    mf->set_modulation({}, std::nullopt);
    frame();
    CHECK(tab.picture_slot(2).params.values[Q::mid_freq] == Q::default_mid_hz);

    CHECK_FALSE(tab.hasKeyboardFocus(true));
    window.removeFromDesktop();
}
