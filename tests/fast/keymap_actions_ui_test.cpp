// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The keymap editor's editing actions through a real window (issue #202,
// ADR 0233): on the 120-zone demo keymap, a zone's Key Hi edge is dragged
// two keys right (one step of the set's UNDO, issue #457), SPLIT KEY cuts it
// in two, the set's UNDO twice brings it back, REDO again; PICK LAYER makes
// a Gain drag move the whole layer. Each
// step is checked in the engine's keymap.

#include "KeymapEditor.h"
#include "Shape.h"
#include "SoundIn.h"

#include "support/desktop_window.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/keymap_edit.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

using pun::app::KeymapEditorComponent;
using pun::app::SoundInComponent;
namespace e = pun::engine;
namespace u = pun::ui;

TEST_CASE("keymap actions ui: drag an edge, SPLIT KEY, UNDO, PICK LAYER", "[ui][keymap][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    const auto demo = u::demo_shape_zone(*u::parse_shape_demo("keymap"), 48000.0);
    REQUIRE(model.publish_zone(0, demo));
    (void)model.update(0.0);
    const auto zones_of_engine = [&] {
        const auto z = engine.track_zone(0);
        REQUIRE(z);
        const auto* k = e::keymap_of(*z, e::SoundSlot::a);
        REQUIRE(k != nullptr);
        return std::vector<e::KeymapZone>(k->zones().begin(), k->zones().end());
    };
    const auto before = zones_of_engine();
    REQUIRE(before.size() == 120);

    juce::Component window;
    SoundInComponent block(model);
    KeymapEditorComponent editor(model);
    std::vector<std::string> messages;
    editor.post_message = [&](const juce::String& t, u::MessageKind) { messages.push_back(t.toStdString()); };
    block.shape().on_edit_keymap = [&](e::SoundSlot slot) { CHECK(editor.open(0, slot)); };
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
    const auto tap_ctl = [&](u::KeymapCtl c) {
        auto* control = editor.control(c);
        REQUIRE(control != nullptr);
        tap(*control, control->getLocalBounds().getCentre());
    };
    frame();
    frame();
    auto& button = block.shape().edit_keymap_button();
    tap(button, button.getLocalBounds().getCentre());
    REQUIRE(editor.is_open());
    auto& history = model.history();
    history.set_clock([&] { return now; });
    const auto steps = history.size(); // the keymap published: a step before the editor

    // Select a zone of the second layer.
    const std::size_t target = 4 * 10 + 1;
    {
        const auto t = u::tile_of_zone(editor.tiles(), target);
        REQUIRE(t);
        tap(editor, editor.tile_bounds(*t).getCentre());
    }
    REQUIRE(editor.selected() == target);
    const int key_hi = before[target].key_hi;

    // Its Key Hi edge dragged two keys right: one UNDO step; overlaps allowed.
    {
        const auto t = u::tile_of_zone(editor.tiles(), target);
        REQUIRE(t);
        const auto r = editor.tile_bounds(*t);
        const auto& l = editor.editor_layout();
        const double key_w = static_cast<double>(l.map.w) / editor.key_view().count;
        const auto from = window.getLocalPoint(&editor, juce::Point<int>(r.getRight(), r.getCentreY())).toFloat();
        time += 1000;
        send(from, true);
        for (int i = 1; i <= 10; ++i) {
            send(from.translated(static_cast<float>(2.0 * key_w * i / 10.0), 0.0f), true);
            frame();
        }
        send(from.translated(static_cast<float>(2.0 * key_w), 0.0f), false);
    }
    frame();
    frame();
    auto after = zones_of_engine();
    REQUIRE(after.size() == 120);
    CHECK(after[target].key_hi == key_hi + 2);
    CHECK(after[target].key_lo == before[target].key_lo);
    for (std::size_t k = 0; k < after.size(); ++k) {
        if (k != target) {
            INFO(k);
            CHECK(after[k] == before[k]);
        }
    }
    CHECK(history.size() == steps + 1);
    CHECK(history.undo_label() == "KEYMAP KEY HI 01 A");
    CHECK_FALSE(editor.overlaps().empty());
    CHECK(editor.selected() == target);

    // SPLIT KEY: its middle (no key played), two zones with the same sample and root.
    tap_ctl(u::KeymapCtl::split_key);
    frame();
    auto split = zones_of_engine();
    REQUIRE(split.size() == 121);
    const int mid = (before[target].key_lo + key_hi + 2 + 1) / 2;
    CHECK(split[target].key_lo == before[target].key_lo);
    CHECK(split[target].key_hi == mid - 1);
    CHECK(split[target + 1].key_lo == mid);
    CHECK(split[target + 1].key_hi == key_hi + 2);
    CHECK(split[target + 1].root_key == before[target].root_key);
    CHECK(split[target + 1].sample == split[target].sample);
    CHECK(history.size() == steps + 2);
    CHECK(history.undo_label() == "KEYMAP SPLIT KEY 01 A");

    // The set's UNDO (Ctrl+Z): the split, then the drag; the editor follows.
    CHECK(history.undo() == u::SetHistory::Outcome::done);
    frame();
    auto undone = zones_of_engine();
    REQUIRE(undone.size() == 120);
    CHECK(undone[target].key_hi == key_hi + 2);
    CHECK(editor.zones().size() == 120);
    CHECK(history.undo() == u::SetHistory::Outcome::done);
    frame();
    undone = zones_of_engine();
    REQUIRE(undone.size() == 120);
    CHECK(undone[target] == before[target]);
    CHECK(editor.zones()[target] == before[target]);
    CHECK(history.size() == steps);
    // REDO: the drag again; UNDO once more.
    CHECK(history.redo() == u::SetHistory::Outcome::done);
    frame();
    CHECK(zones_of_engine()[target].key_hi == key_hi + 2);
    CHECK(editor.zones()[target].key_hi == key_hi + 2);
    CHECK(history.undo() == u::SetHistory::Outcome::done);
    frame();
    CHECK(zones_of_engine()[target] == before[target]);

    // PICK LAYER: a Gain drag moves every zone of the layer by the same offset;
    // Key Lo is ZONE ONLY.
    tap_ctl(u::KeymapCtl::pick);
    REQUIRE(editor.pick() == u::KeymapPick::layer);
    auto* gain = editor.control(u::KeymapCtl::gain);
    REQUIRE(gain != nullptr);
    {
        const auto c = window.getLocalPoint(gain, gain->getLocalBounds().getCentre()).toFloat();
        time += 1000;
        send(c, true);
        for (int i = 1; i <= 8; ++i) {
            send(c.translated(0.0f, -5.0f * static_cast<float>(i)), true);
            frame();
        }
        send(c.translated(0.0f, -40.0f), false);
    }
    frame();
    frame();
    const auto layered = zones_of_engine();
    const double offset = layered[target].gain_db - before[target].gain_db;
    CHECK(offset > 2.0);
    std::size_t moved = 0;
    for (std::size_t k = 0; k < layered.size(); ++k) {
        INFO(k);
        if (before[k].vel_lo == before[target].vel_lo && before[k].vel_hi == before[target].vel_hi) {
            CHECK(layered[k].gain_db == Catch::Approx(std::min(24.0, before[k].gain_db + offset)).margin(0.051));
            ++moved;
        } else {
            CHECK(layered[k] == before[k]);
        }
    }
    CHECK(moved == 30);
    CHECK(history.size() == steps + 1); // the drag: one step
    CHECK(history.undo_label() == "KEYMAP GAIN 01 A");
    // Key Lo refused, ZONE ONLY.
    messages.clear();
    e::AppAction cc;
    cc.name = "keymap_key_lo";
    cc.value = 0.2f;
    cc.continuous = true;
    editor.perform(cc);
    frame();
    CHECK(zones_of_engine()[target].key_lo == before[target].key_lo);
    REQUIRE_FALSE(messages.empty());
    CHECK(messages.back().starts_with("ZONE ONLY"));
}
