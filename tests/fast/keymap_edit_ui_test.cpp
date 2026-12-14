// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The keymap editor through a real window (issue #201, ADR 0233): SHAPE's
// EDIT KEYMAP on a 120-zone keymap opens the editor, a tap selects a zone,
// a drag on Gain changes only that zone in the engine's keymap (republished
// through Keymap::make), NEXT steps the selection, and DONE goes back.

#include "KeymapEditor.h"
#include "Shape.h"
#include "SoundIn.h"

#include "support/desktop_window.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/keymap_edit.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

using pun::app::KeymapEditorComponent;
using pun::app::SoundInComponent;
namespace e = pun::engine;
namespace u = pun::ui;

TEST_CASE("keymap edit ui: EDIT KEYMAP, select a zone, change Gain, DONE", "[ui][keymap][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    const auto demo = u::demo_shape_zone(*u::parse_shape_demo("keymap"), 48000.0);
    REQUIRE(model.publish_zone(0, demo));
    (void)model.update(0.0);
    const auto* before = e::keymap_of(*engine.track_zone(0), e::SoundSlot::a);
    REQUIRE(before != nullptr);
    REQUIRE(before->size() == 120);
    const std::vector<e::KeymapZone> zones_before(before->zones().begin(), before->zones().end());

    juce::Component window;
    SoundInComponent block(model);
    KeymapEditorComponent editor(model);
    int opened = 0;
    int closed = 0;
    editor.on_open_changed = [&](bool open) { ++(open ? opened : closed); };
    block.shape().on_edit_keymap = [&](e::SoundSlot slot) { CHECK(editor.open(0, slot)); };
    editor.set_track_label("GRAND");
    window.setOpaque(true);
    window.setSize(1440, 652);
    block.setBounds(0, 0, 1440, 652);
    editor.setBounds(0, 0, 1440, 652);
    window.addAndMakeVisible(block);
    window.addChildComponent(editor);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 100.0;
    const auto frame = [&] {
        now += 20.0;
        const auto dirty = model.update(now);
        block.tick(dirty, now);
        editor.tick(dirty, now);
    };
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto send = [&](juce::Point<float> p, bool down) {
        time += 30;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p,
                              down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto tap = [&](juce::Component& c, juce::Point<int> local) {
        REQUIRE(c.isShowing());
        const auto p = window.getLocalPoint(&c, local).toFloat();
        time += 1000; // never a double-click
        send(p, true);
        send(p, false);
        frame();
    };
    frame();
    frame();
    REQUIRE_FALSE(block.showing_sound_in());
    auto& button = block.shape().edit_keymap_button();
    REQUIRE(button.isShowing());
    CHECK(button.getHeight() >= 44);

    // EDIT KEYMAP: the editor over the block, the wide layout.
    tap(button, button.getLocalBounds().getCentre());
    REQUIRE(editor.is_open());
    CHECK(opened == 1);
    CHECK(editor.isShowing());
    CHECK_FALSE(editor.editor_layout().compact);
    CHECK(editor.vel_axis() == u::VelAxis::linear);
    CHECK(editor.zones().size() == 120);
    CHECK(editor.tiles().size() == 120);
    CHECK(editor.overlaps().empty());

    // A file dropped here is a sample, unless the drop holds a set: that one is
    // the frame's, which opens it (issue #342).
    CHECK(editor.isInterestedInFileDrag({"C:/sounds/kick.wav"}));
    CHECK_FALSE(editor.isInterestedInFileDrag({"C:/sets/gig.punk3"}));
    CHECK_FALSE(editor.isInterestedInFileDrag({"C:/sounds/kick.wav", "C:/sets/OLD.PUNSET"}));

    // A tap on a tile selects its zone.
    const std::size_t target = 4 * 10 + 2; // range 10, the third velocity layer
    const auto t = u::tile_of_zone(editor.tiles(), target);
    REQUIRE(t);
    const auto r = editor.tile_bounds(*t);
    REQUIRE_FALSE(r.isEmpty());
    tap(editor, r.getCentre());
    CHECK(editor.selected() == target);
    frame();
    CHECK(editor.map_draws() <= 1); // the map is a cached image; a selection draws over it

    // Gain dragged up: only that zone changes in the engine.
    auto* gain = editor.control(u::KeymapCtl::gain);
    REQUIRE(gain != nullptr);
    REQUIRE(gain->isShowing());
    {
        const auto c = window.getLocalPoint(gain, gain->getLocalBounds().getCentre()).toFloat();
        time += 1000;
        send(c, true);
        for (int i = 1; i <= 8; ++i) {
            send(c.translated(0.0f, -5.0f * static_cast<float>(i)), true);
        }
        send(c.translated(0.0f, -40.0f), false);
    }
    frame();
    frame();
    const auto after_zone = engine.track_zone(0);
    REQUIRE(after_zone);
    const auto* after = e::keymap_of(*after_zone, e::SoundSlot::a);
    REQUIRE(after != nullptr);
    CHECK(after != before);
    REQUIRE(after->size() == 120);
    CHECK(after->zones()[target].gain_db > zones_before[target].gain_db + 5.0);
    for (std::size_t k = 0; k < after->size(); ++k) {
        if (k != target) {
            INFO(k);
            CHECK(after->zones()[k] == zones_before[k]);
        }
    }
    CHECK(editor.map_draws() <= 1); // a gain edit doesn't redraw the tiles

    // NEXT steps through the order.
    auto* next = editor.control(u::KeymapCtl::next);
    REQUIRE(next != nullptr);
    tap(*next, next->getLocalBounds().getCentre());
    CHECK(editor.selected() == u::step_zone(editor.zones(), target, 1));

    // VEL AXIS: BANDS.
    auto* axis = editor.control(u::KeymapCtl::vel_axis);
    REQUIRE(axis != nullptr);
    tap(*axis, axis->getLocalBounds().getCentre());
    CHECK(editor.vel_axis() == u::VelAxis::bands);

    // DONE: back to SHAPE.
    auto* done = editor.control(u::KeymapCtl::done);
    REQUIRE(done != nullptr);
    tap(*done, done->getLocalBounds().getCentre());
    CHECK_FALSE(editor.is_open());
    CHECK_FALSE(editor.isVisible());
    CHECK(closed == 1);
    CHECK(block.shape().isShowing());
}
