// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The keymap editor's VARISPEED toggle through a real window (issue #262,
// ADR 0307, 0308): on the 120-zone demo keymap a tap sets the selected zone
// VARISPEED in the engine (one step of the set's UNDO, issue #457; the
// tile's V mark); PICK LAYER shows the layer mixed (dotted) and a tap sets
// all 30; a learned press turns them off; the set's UNDO brings them back,
// REDO again; in learn mode a tap picks it as the target. Plus, not run
// with the suites, PNGs of the editor with it.

#include "Controls.h"
#include "KeymapEditor.h"
#include "Shape.h"
#include "SoundIn.h"

#include "support/desktop_window.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/keymap_edit.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <filesystem>
#include <string>
#include <tuple>
#include <vector>

using pun::app::KeymapEditorComponent;
using pun::app::OnSquare;
using pun::app::SoundInComponent;
namespace e = pun::engine;
namespace u = pun::ui;
namespace fs = std::filesystem;

namespace {

// The editor open on the demo keymap in a window of w x h.
struct Rig {
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    bool prepared = [this] {
        engine.prepare(48000.0, 512);
        return true;
    }();
    u::ViewModel model;
    juce::Component window;
    SoundInComponent block;
    KeymapEditorComponent editor;
    std::vector<std::string> messages;
    juce::ComponentPeer* peer = nullptr;
    double now = 100.0;
    std::size_t steps = 0; // the set's UNDO steps as the editor opened
    juce::int64 time = juce::Time::currentTimeMillis();

    Rig(int w, int h)
        : model(engine, [this](const e::Command& c) { return engine.push_command(c); }), block(model),
          editor(model)
    {
        const auto demo = u::demo_shape_zone(*u::parse_shape_demo("keymap"), 48000.0);
        REQUIRE(model.publish_zone(0, demo));
        (void)model.update(0.0);
        editor.post_message = [this](const juce::String& t, u::MessageKind) { messages.push_back(t.toStdString()); };
        block.shape().on_edit_keymap = [this](e::SoundSlot slot) { CHECK(editor.open(0, slot)); };
        editor.set_track_label("GRAND");
        window.setOpaque(true);
        window.setSize(w, h);
        block.setBounds(0, 0, w, h);
        editor.setBounds(0, 0, w, h);
        window.addAndMakeVisible(block);
        window.addChildComponent(editor);
        pun::test::show_on_desktop(window);
        peer = window.getPeer();
        REQUIRE(peer != nullptr);
        frame();
        frame();
        // Issue #444 (ADR 0466): EDIT KEYMAP is SOURCE's; on its page at 1280.
        block.shape().controls().show_page(u::ShapePage::source);
        frame();
        auto& button = block.shape().edit_keymap_button();
        tap(button, button.getLocalBounds().getCentre());
        REQUIRE(editor.is_open());
        model.history().set_clock([this] { return now; });
        steps = model.history().size(); // the demo keymap published: a step
    }

    void frame()
    {
        now += 20.0;
        const auto dirty = model.update(now);
        block.tick(dirty, now);
        editor.tick(dirty, now);
    }
    void send(juce::Point<float> p, bool down)
    {
        time += 30;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p,
                              down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    }
    void tap(juce::Component& c, juce::Point<int> local)
    {
        REQUIRE(c.isShowing());
        const auto p = window.getLocalPoint(&c, local).toFloat();
        time += 1000; // never a double-click
        send(p, true);
        send(p, false);
        frame();
    }
    void tap_ctl(u::KeymapCtl c)
    {
        auto* control = editor.control(c);
        REQUIRE(control != nullptr);
        tap(*control, control->getLocalBounds().getCentre());
    }
    void select(std::size_t zone)
    {
        const auto t = u::tile_of_zone(editor.tiles(), zone);
        REQUIRE(t);
        const auto r = editor.tile_bounds(*t);
        if (r.isEmpty()) {
            editor.select(zone); // not in the compact view
        } else {
            tap(editor, r.getCentre());
        }
        REQUIRE(editor.selected() == zone);
    }
    std::vector<e::KeymapZone> engine_zones()
    {
        const auto z = engine.track_zone(0);
        REQUIRE(z);
        const auto* k = e::keymap_of(*z, e::SoundSlot::a);
        REQUIRE(k != nullptr);
        return {k->zones().begin(), k->zones().end()};
    }
    OnSquare& square()
    {
        auto* s = dynamic_cast<OnSquare*>(editor.control(u::KeymapCtl::varispeed));
        REQUIRE(s != nullptr);
        return *s;
    }
};

bool same_layer(const e::KeymapZone& a, const e::KeymapZone& b)
{
    return a.vel_lo == b.vel_lo && a.vel_hi == b.vel_hi;
}

} // namespace

TEST_CASE("keymap varispeed ui: the toggle, the mixed layer, a learned press, UNDO", "[ui][keymap][desktop]")
{
    Rig rig(1440, 652);
    auto& editor = rig.editor;
    const auto before = rig.engine_zones();
    REQUIRE(before.size() == 120);
    for (const auto& z : before) {
        REQUIRE_FALSE(z.varispeed);
    }
    auto* control = editor.control(u::KeymapCtl::varispeed);
    REQUIRE(control != nullptr);
    REQUIRE(control->isShowing());
    CHECK(control->getHeight() >= 44);
    CHECK_FALSE(rig.square().on());
    CHECK_FALSE(rig.square().mixed());

    // A tap: the selected zone alone, in the engine; one step; its tile V.
    const std::size_t target = 4 * 10 + 1;
    rig.select(target);
    (void)editor.createComponentSnapshot(editor.getLocalBounds()); // the map's image drawn
    const int draws = editor.map_draws();
    rig.messages.clear();
    rig.tap_ctl(u::KeymapCtl::varispeed);
    rig.frame();
    auto after = rig.engine_zones();
    CHECK(after[target].varispeed);
    for (std::size_t k = 0; k < after.size(); ++k) {
        if (k != target) {
            INFO(k);
            CHECK(after[k] == before[k]);
        }
    }
    auto& history = rig.model.history();
    CHECK(history.size() == rig.steps + 1);
    CHECK(history.undo_label() == "KEYMAP VARISPEED 01 A");
    CHECK(rig.square().on());
    const auto t = u::tile_of_zone(editor.tiles(), target);
    REQUIRE(t);
    CHECK(editor.tiles()[*t].varispeed);
    (void)editor.createComponentSnapshot(editor.getLocalBounds());
    CHECK(editor.map_draws() > draws); // the map is drawn again with the V
    REQUIRE_FALSE(rig.messages.empty());
    CHECK(rig.messages.back() == u::varispeed_text(true, 1));

    // PICK LAYER: one on, 29 off: mixed (dotted); a tap sets all 30 on.
    rig.tap_ctl(u::KeymapCtl::pick);
    REQUIRE(editor.pick() == u::KeymapPick::layer);
    CHECK(rig.square().mixed());
    CHECK_FALSE(rig.square().on());
    rig.tap_ctl(u::KeymapCtl::varispeed);
    rig.frame();
    after = rig.engine_zones();
    std::size_t on = 0;
    for (std::size_t k = 0; k < after.size(); ++k) {
        INFO(k);
        const bool in_layer = same_layer(before[k], before[target]);
        CHECK(after[k].varispeed == in_layer);
        on += after[k].varispeed ? 1 : 0;
        auto plain = after[k];
        plain.varispeed = false;
        CHECK(plain == before[k]); // nothing else changes
    }
    CHECK(on == 30);
    CHECK(history.size() == rig.steps + 2);
    CHECK(rig.square().on());
    CHECK_FALSE(rig.square().mixed());

    // A learned press: as a tap (all on: all off).
    e::AppAction press;
    press.name = "keymap_varispeed";
    press.pressed = true;
    editor.perform(press);
    rig.frame();
    after = rig.engine_zones();
    for (const auto& z : after) {
        CHECK_FALSE(z.varispeed);
    }
    CHECK(history.size() == rig.steps + 3);
    press.pressed = false; // a release does nothing
    editor.perform(press);
    rig.frame();
    CHECK(history.size() == rig.steps + 3);

    // The set's UNDO: the layer on again, then the one zone, then none.
    CHECK(history.undo() == u::SetHistory::Outcome::done);
    rig.frame();
    on = 0;
    for (const auto& z : rig.engine_zones()) {
        on += z.varispeed ? 1 : 0;
    }
    CHECK(on == 30);
    CHECK(history.undo() == u::SetHistory::Outcome::done);
    rig.frame();
    after = rig.engine_zones();
    CHECK(after[target].varispeed);
    on = 0;
    for (const auto& z : after) {
        on += z.varispeed ? 1 : 0;
    }
    CHECK(on == 1);
    CHECK(rig.square().mixed()); // PICK LAYER still
    CHECK(history.undo() == u::SetHistory::Outcome::done);
    rig.frame();
    CHECK(rig.engine_zones() == before);
    CHECK(history.size() == rig.steps);
    // REDO: the one zone again; UNDO once more.
    CHECK(history.redo() == u::SetHistory::Outcome::done);
    rig.frame();
    CHECK(rig.engine_zones()[target].varispeed);
    CHECK(history.undo() == u::SetHistory::Outcome::done);
    rig.frame();
    CHECK(rig.engine_zones() == before);

    // MIDI learn: a tap on it picks it as the target, and acts on nothing.
    u::LearnSession learn;
    editor.set_learn(&learn);
    learn.start();
    rig.frame();
    rig.tap(editor, control->getBounds().getCentre());
    CHECK(learn.target() == "keymap_varispeed");
    CHECK(rig.engine_zones() == before);
    learn.stop();
    rig.frame();
}

TEST_CASE("keymap varispeed ui: the toggle on the 1280 layout's second ZONE page", "[ui][keymap][desktop]")
{
    Rig rig(960, 528);
    auto& editor = rig.editor;
    REQUIRE(editor.editor_layout().compact);
    CHECK_FALSE(editor.control(u::KeymapCtl::varispeed)->isVisible());
    rig.tap_ctl(u::KeymapCtl::page); // ZONE 2/4
    REQUIRE(editor.control(u::KeymapCtl::varispeed)->isShowing());
    const auto sel = editor.selected();
    rig.tap_ctl(u::KeymapCtl::varispeed);
    rig.frame();
    CHECK(rig.engine_zones()[sel].varispeed);
    CHECK(rig.square().on());
}

// Not run with the suites ([.]): the editor at 1920 (the SOUND block 1440 x
// 652) and at 1280 (960 x 528, the second ZONE page) with VARISPEED zones (the
// fourth layer, and half the second), the second layer picked (mixed), into
// PUN_SNAPSHOT_DIR.
TEST_CASE("keymap varispeed ui: snapshots", "[.][ui][keymap][snapshot]")
{
    const juce::String out_env = juce::SystemStats::getEnvironmentVariable("PUN_SNAPSHOT_DIR", {});
    if (out_env.isEmpty()) {
        SKIP("PUN_SNAPSHOT_DIR not set");
    }
    const fs::path out(out_env.toWideCharPointer());
    fs::create_directories(out);
    for (const auto& [w, h, file] : std::vector<std::tuple<int, int, std::string>>{
             {1440, 652, "keymap-varispeed-1920.png"}, {960, 528, "keymap-varispeed-1280.png"}}) {
        Rig rig(w, h);
        auto& editor = rig.editor;
        auto zones = editor.zones();
        for (std::size_t k = 0; k < zones.size(); ++k) {
            zones[k].varispeed = k % 4 == 3 || (k % 4 == 1 && (k / 4) % 2 == 0);
        }
        editor.apply_zones(zones);
        rig.frame();
        rig.select(4 * 10 + 1);
        rig.tap_ctl(u::KeymapCtl::pick); // LAYER: mixed
        if (editor.editor_layout().compact) {
            rig.tap_ctl(u::KeymapCtl::page);
        }
        rig.frame();
        const auto image = rig.window.createComponentSnapshot(rig.window.getLocalBounds(), true, 1.0f);
        juce::File f(juce::String((out / file).wstring().c_str()));
        f.deleteFile();
        juce::FileOutputStream stream(f);
        REQUIRE(stream.openedOk());
        juce::PNGImageFormat png;
        REQUIRE(png.writeImageToStream(image, stream));
    }
}
