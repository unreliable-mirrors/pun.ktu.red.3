// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SAVE SOUND through a real window (issue #194, ADR 0223): SAVE SOUND in
// SHAPE (after SOUNDS...) opens the box over the SOUND block; the name is
// typed (it takes the keys), + NEW makes a category; SAVE writes
// <folder>\<category>\<name>.punk3sound and the message slot says SAVED
// SOUND <name>. Saved again under the same name it asks first; CANCEL keeps
// the file, OVERWRITE replaces it. A temp folder stands in for Documents.

#include "SaveSound.h"
#include "Shape.h"
#include "ShapeControls.h"
#include "SoundIn.h"

#include "support/desktop_window.hpp"
#include "support/temp_path.hpp"

#include <pun/engine/engine.hpp>
#include <pun/platform/set_file.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <filesystem>
#include <string>

namespace fs = std::filesystem;
using pun::app::SaveSoundPanel;
using pun::app::SoundInComponent;
namespace e = pun::engine;
namespace u = pun::ui;

TEST_CASE("save sound ui: SAVE SOUND in SHAPE, name it, a new category; the file exists; again asks first",
          "[ui][sounds][saved][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    const fs::path folder = pun::test::unique_temp_path("save-sound-ui");
    struct Cleanup {
        fs::path dir;
        ~Cleanup()
        {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
    } cleanup{folder};

    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });

    juce::Component window;
    SoundInComponent block(model);
    SaveSoundPanel panel(model);
    panel.set_folder(folder);
    juce::String message;
    u::MessageKind kind = u::MessageKind::info;
    panel.post_message = [&](const juce::String& text, u::MessageKind k) {
        message = text;
        kind = k;
    };
    // As the frame: SAVE SOUND opens it on the selected track, with its name.
    block.shape().on_save_sound = [&] { panel.open(model.state().selected, "TRACK 01"); };

    window.setOpaque(true);
    window.setSize(960, 372);
    block.setBounds(0, 0, 960, 372);
    panel.setBounds(0, 0, 960, 372);
    window.addAndMakeVisible(block);
    window.addChildComponent(panel);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        const auto dirty = model.update(now);
        block.tick(dirty, now);
        panel.tick(true);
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
    const auto type = [&](const std::string& s) {
        for (const char c : s) {
            CHECK(panel.keyPressed(juce::KeyPress(static_cast<int>(c), juce::ModifierKeys(), static_cast<juce::juce_wchar>(c))));
        }
    };
    const auto erase = [&](int n) {
        for (int i = 0; i < n; ++i) {
            CHECK(panel.keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey)));
        }
    };
    frame();

    // A sound first (OSC), so SHAPE shows; SAVE SOUND sits before SOUNDS..., in
    // TRACK (its page at 1280, ADR 0466).
    tap_at(block.part(SoundInComponent::osc), block.part(SoundInComponent::osc).getLocalBounds().getCentre());
    frame();
    REQUIRE_FALSE(block.showing_sound_in());
    block.shape().controls().show_page(u::ShapePage::track);
    frame();
    auto* save = block.shape().controls().control(u::ShapeCtl::save_sound);
    const auto* sounds = block.shape().controls().control(u::ShapeCtl::sounds);
    REQUIRE(save != nullptr);
    REQUIRE(sounds != nullptr);
    REQUIRE(save->isShowing());
    CHECK(save->getRight() < sounds->getX()); // beside SOUNDS...
    CHECK(save->getY() == sounds->getY());
    CHECK(save->getWidth() >= 44);
    tap_at(*save, save->getLocalBounds().getCentre());
    REQUIRE(panel.is_open());
    REQUIRE(panel.isShowing());
    CHECK(panel.hasKeyboardFocus(false)); // the keys type, nothing plays
    CHECK(panel.name_text() == "TRACK 01");
    // No folder yet: + NEW, as MY SOUNDS.
    CHECK(panel.categories().empty());
    CHECK_FALSE(panel.category().has_value());
    CHECK(panel.new_category_text() == "MY SOUNDS");

    // The name, then a category of its own.
    erase(8);
    type("glass/pad");
    CHECK(panel.name_text() == "GLASSPAD"); // what a name can't hold isn't typed
    tap_at(panel, panel.new_category_bounds().getCentre());
    CHECK(panel.field() == SaveSoundPanel::Field::category);
    erase(9);
    type("Pads");
    CHECK(panel.new_category_text() == "PADS");
    CHECK(panel.target() == folder / "PADS" / "GLASSPAD.punk3sound");
    tap_at(panel, panel.save_bounds().getCentre());
    CHECK_FALSE(panel.is_open());
    CHECK_FALSE(panel.isVisible());
    const fs::path file = folder / "PADS" / "GLASSPAD.punk3sound";
    CHECK(fs::is_regular_file(file));
    CHECK(message == "SAVED SOUND GLASSPAD");
    CHECK(kind == u::MessageKind::info);
    const auto read = pun::app::read_saved_sound(file);
    REQUIRE(read);
    CHECK(read.sound->track.a.osc.on());

    // Again: PADS is a category now (chosen), the same name asks first.
    tap_at(*save, save->getLocalBounds().getCentre());
    REQUIRE(panel.is_open());
    CHECK(panel.categories() == std::vector<std::string>{"PADS"});
    CHECK(panel.category() == std::size_t{0});
    erase(8);
    type("GLASSPAD");
    message.clear();
    const auto size_before = fs::file_size(file);
    tap_at(panel, panel.save_bounds().getCentre());
    REQUIRE(panel.prompt().asking());
    CHECK(panel.prompt().title() == "OVERWRITE GLASSPAD?");
    CHECK(message.isEmpty());
    panel.prompt().press(1); // CANCEL: the file as it was, the box still open
    CHECK(panel.is_open());
    CHECK_FALSE(panel.prompt().asking());
    CHECK(fs::file_size(file) == size_before);
    // Enter, then OVERWRITE.
    CHECK(panel.keyPressed(juce::KeyPress(juce::KeyPress::returnKey)));
    REQUIRE(panel.prompt().asking());
    panel.prompt().press(0);
    CHECK_FALSE(panel.is_open());
    CHECK(message == "SAVED SOUND GLASSPAD");
    CHECK(fs::is_regular_file(file));

    // Esc cancels: nothing written.
    tap_at(*save, save->getLocalBounds().getCentre());
    REQUIRE(panel.is_open());
    erase(8);
    type("OTHER");
    // Alt+Enter and Alt+F4 are the window's (issue #374): not typed, not taken.
    CHECK_FALSE(panel.keyPressed(juce::KeyPress(juce::KeyPress::returnKey, juce::ModifierKeys::altModifier, 0)));
    CHECK_FALSE(panel.keyPressed(juce::KeyPress(juce::KeyPress::F4Key, juce::ModifierKeys::altModifier, 0)));
    CHECK(panel.is_open());
    CHECK(panel.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    CHECK_FALSE(panel.is_open());
    CHECK_FALSE(fs::exists(folder / "PADS" / "OTHER.punk3sound"));

    // No name: not saved, it says so.
    tap_at(*save, save->getLocalBounds().getCentre());
    erase(16);
    tap_at(panel, panel.save_bounds().getCentre());
    CHECK(panel.is_open());
    CHECK(panel.line() == "TYPE A NAME FIRST");
    panel.cancel();
    window.removeFromDesktop();
}
