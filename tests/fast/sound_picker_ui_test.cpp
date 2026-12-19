// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SOUNDS... through a real window (issue #182, ADR 0208): SOUNDS... in SOUND
// IN opens the picker over the block; BASSES, a tap on its first sound loads
// it at once (the sound, DISTORTION, GLIDE, the track's name); ▶ loads the
// next one; the set's UNDO (issue #456: the picker has none of its own) puts
// the track back exactly, a step a sound. From SHAPE (beside
// OSC A) SOUNDS... opens it too, and DONE keeps what was loaded. No part
// takes the keyboard focus.

#include "FactorySounds.h"
#include "Shape.h"
#include "ShapeControls.h"
#include "SoundIn.h"
#include "SoundPicker.h"

#include "support/desktop_window.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/factory_sounds.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <string>

using pun::app::SoundInComponent;
using pun::app::SoundPickerPanel;
namespace e = pun::engine;
namespace u = pun::ui;

TEST_CASE("sound picker ui: SOUNDS, tap a bass, next, the set's UNDO; from SHAPE, DONE keeps it",
          "[ui][sounds][desktop][undo]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    const auto& lib = pun::app::factory_sounds();
    REQUIRE(!lib.empty());

    juce::Component window;
    SoundInComponent block(model);
    SoundPickerPanel picker(model);
    picker.set_library(&lib);
    std::string name;
    picker.on_rename = [&](std::size_t track, const std::string& n) {
        CHECK(track == 0);
        name = n;
    };
    juce::String message;
    picker.post_message = [&](const juce::String& text, u::MessageKind) { message = text; };
    // As the frame: SOUNDS... in SOUND IN and in SHAPE open it on the selected track.
    const auto open = [&] { picker.open(model.state().selected, name.empty() ? "TRACK 01" : name); };
    block.on_sounds = open;
    block.shape().on_sounds = open;

    window.setOpaque(true);
    window.setSize(960, 372);
    block.setBounds(0, 0, 960, 372);
    picker.setBounds(0, 0, 960, 372);
    window.addAndMakeVisible(block);
    window.addChildComponent(picker);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        const auto dirty = model.update(now);
        block.tick(dirty, now);
        picker.tick(now, true);
    };
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto tap_at = [&](juce::Component& c, juce::Point<int> local) {
        REQUIRE(c.isShowing());
        const auto p = window.getLocalPoint(&c, local).toFloat();
        time += 1000; // never a double-click
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p,
                              juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p, juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                              time + 30);
        frame();
    };
    frame();
    REQUIRE(block.showing_sound_in());
    const auto before = model.track_sound(0);

    // SOUNDS... beside OSC opens the picker over the block.
    auto& sounds = block.part(SoundInComponent::sounds);
    CHECK(sounds.getRight() < block.part(SoundInComponent::osc).getX());
    CHECK(sounds.getHeight() >= 44);
    tap_at(sounds, sounds.getLocalBounds().getCentre());
    REQUIRE(picker.is_open());
    REQUIRE(picker.isShowing());

    // BASSES, then its first sound: loaded at once.
    tap_at(picker, picker.tab_bounds(u::SoundFamily::basses).getCentre());
    CHECK(picker.picker().family() == u::SoundFamily::basses);
    const auto basses = picker.picker().shown();
    REQUIRE(basses.size() >= 2);
    const auto tile = picker.tile_bounds(0);
    REQUIRE_FALSE(tile.isEmpty());
    CHECK(tile.getHeight() >= 44);
    tap_at(picker, tile.getCentre());
    const auto& first = lib[basses[0]];
    CHECK(picker.picker().chosen() == basses[0]);
    CHECK(engine.capture_track(0) == first.track);
    CHECK(engine.capture_channel(0).fx == first.fx);
    CHECK(engine.track_midi_fx(0).slots[0].type == e::MidiFxType::glide);
    CHECK(model.state().tracks[0].has_sound);
    CHECK(name == first.name);
    CHECK(picker.line() == juce::String(first.name) + " LOADED");

    // ▶: the next bass.
    tap_at(picker, picker.button_bounds(SoundPickerPanel::Button::next).getCentre());
    const auto& second = lib[basses[1]];
    CHECK(picker.picker().chosen() == basses[1]);
    CHECK(engine.capture_track(0) == second.track);
    CHECK(name == second.name);

    // Issue #456: no UNDO of its own; each sound is a step of the set's UNDO,
    // and two undos put the track back exactly.
    CHECK(model.history().undo_label() == "SOUND " + second.name + " 01");
    CHECK(model.history().undo() == u::SetHistory::Outcome::done);
    frame();
    CHECK(engine.capture_track(0) == first.track);
    CHECK(model.history().undo() == u::SetHistory::Outcome::done);
    frame();
    CHECK(model.track_sound(0) == before); // the instrument, both chains, the bank
    CHECK_FALSE(model.state().tracks[0].has_sound);
    CHECK(message.isEmpty()); // nothing was left out
    tap_at(picker, picker.button_bounds(SoundPickerPanel::Button::done).getCentre());
    CHECK_FALSE(picker.is_open());
    CHECK_FALSE(picker.isVisible());

    // From SHAPE: OSC first, then SOUNDS... in TRACK (its page at 1280, ADR 0466);
    // a lead, DONE keeps it.
    tap_at(block.part(SoundInComponent::osc), block.part(SoundInComponent::osc).getLocalBounds().getCentre());
    frame();
    REQUIRE_FALSE(block.showing_sound_in());
    block.shape().controls().show_page(u::ShapePage::track);
    frame();
    auto* shape_sounds = block.shape().controls().control(u::ShapeCtl::sounds);
    REQUIRE(shape_sounds != nullptr);
    REQUIRE(shape_sounds->isShowing());
    const auto* save = block.shape().controls().control(u::ShapeCtl::save_sound);
    REQUIRE(save != nullptr);
    CHECK(shape_sounds->getX() > save->getRight()); // after SAVE SOUND
    CHECK(shape_sounds->getY() == save->getY());
    tap_at(*shape_sounds, shape_sounds->getLocalBounds().getCentre());
    REQUIRE(picker.is_open());
    tap_at(picker, picker.tab_bounds(u::SoundFamily::leads).getCentre());
    tap_at(picker, picker.tile_bounds(1).getCentre());
    const auto lead = *picker.picker().chosen();
    CHECK(lib[lead].family == u::SoundFamily::leads);
    tap_at(picker, picker.button_bounds(SoundPickerPanel::Button::done).getCentre());
    CHECK_FALSE(picker.is_open());
    CHECK(engine.capture_track(0) == lib[lead].track);
    CHECK(name == lib[lead].name);
    CHECK_FALSE(picker.hasKeyboardFocus(true));
    CHECK_FALSE(block.hasKeyboardFocus(true));
    window.removeFromDesktop();
}
