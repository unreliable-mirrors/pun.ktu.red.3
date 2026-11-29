// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The TRACK FX tab (issue #86) through a real window's peer: + ADD on an
// empty slot and the add strip put a DISTORTION into that slot; its Drive is
// dragged and Type tapped; the ON square turns it off; CHAIN BYPASS; a
// right-click opens the edit strip: MOVE into the empty slot, DUPLICATE,
// REPLACE, the two-step delete; COMP ON and AUTO; MUTE, CUE, a send's PRE,
// the CLIP tap; HEIGHT; at 64 a tap on an effect unfolds; MIDI learn picks
// a part and a learned CC sets a knob; nothing takes the keyboard focus.
// LO-FI (issue #193): picked from the add strip, AGE dragged up reaches
// the engine. AUTOPAN (issue #215): picked, Shape cycled, the live dot at 400.
// DELAY and REVERB (issue #220): picked, their 3 x 2 tiles, PING, Tail on
// Stop, Rate Mode, FREEZE tapped and pressed by a learned control.

#include "TrackFx.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/delay_effect.hpp>
#include <pun/engine/engine.hpp>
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

    // The channel end: COMP ON, AUTO, MUTE, CUE, send A's PRE, a Pan drag.
    tap(tab.part(TfxPart::Kind::comp_on));
    CHECK(engine.track_comp(0).on);
    tap(tab.comp_auto());
    CHECK(engine.track_comp(0).auto_makeup);
    tap(tab.part(TfxPart::Kind::mute));
    CHECK(engine.track_channel(0).mute);
    tap(tab.part(TfxPart::Kind::mute));
    CHECK_FALSE(engine.track_channel(0).mute);
    tap(tab.part(TfxPart::Kind::cue));
    CHECK(engine.track_cue(0));
    tap(tab.send_tap(0));
    CHECK(engine.track_sends(0).tap[0] == pun::engine::SendTap::pre);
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
    // Pinned to another track.
    press.name = "trackfx_t02_cue";
    tab.perform(*pun::ui::parse_track_fx_action(press.name), press);
    CHECK(engine.track_cue(1));
    learn.stop();
    frame();

    // Folded: a tap on an effect's name unfolds.
    tab.set_height(pun::ui::BottomHeight::folded);
    frame();
    click(tab.part(TfxPart::Kind::slot, 0), {80, 22});
    CHECK(unfolds == 1);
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
