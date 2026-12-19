// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The MINE tab through a real window (issue #195, ADR 0223): a temp sounds
// folder (as --sounds-folder) with two categories; MINE lists them off the
// message thread; ALL and a category; a tap loads one of yours (the track
// named after it), a broken file dims and says why, ▶ goes round; RENAME
// takes the keys, renames the file and the track; DELETE asks twice; UNDO
// puts the track back exactly. An empty folder shows the hint.

#include "FactorySounds.h"
#include "SaveSound.h"
#include "SoundPicker.h"

#include "support/desktop_window.hpp"
#include "support/temp_path.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/factory_sounds.hpp>
#include <pun/ui/own_sounds.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using pun::app::SoundPickerPanel;
namespace e = pun::engine;
namespace u = pun::ui;

TEST_CASE("own sounds ui: MINE with two categories, tap loads, broken, rename, delete, UNDO",
          "[ui][sounds][mine][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    const fs::path folder = pun::test::unique_temp_path("own-sounds-ui");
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
    (void)model.update(0.0);
    const auto& lib = pun::app::factory_sounds();
    REQUIRE(lib.size() >= 2);

    // Two sounds of yours in two categories (written as SAVE SOUND does), and
    // a broken one; then track 1 empty again.
    const auto before = model.track_sound(0);
    const auto save_as = [&](const u::FactorySound& s, const fs::path& path) {
        REQUIRE(model.apply_track_sound(0, u::plan_factory_sound(s, 0, before).sound));
        (void)model.update(10.0);
        REQUIRE(pun::app::write_saved_sound(model, 0, path).ok);
    };
    save_as(lib[0], folder / "BASSES" / "ONE.punk3sound");
    save_as(lib[1], folder / "PADS" / "TWO.punk3sound");
    {
        std::ofstream bad(folder / "PADS" / "BAD.punk3sound", std::ios::binary);
        bad.write("PK\x03\x04 cut short", 14); // looks like a zip, isn't one: found on a tap
    }
    REQUIRE(model.apply_track_sound(0, before));
    (void)model.update(20.0);
    REQUIRE(model.track_sound(0) == before);
    const auto two = pun::app::read_saved_sound(folder / "PADS" / "TWO.punk3sound");
    REQUIRE(two);

    juce::Component window;
    SoundPickerPanel picker(model);
    picker.set_library(&lib);
    picker.set_folder(folder);
    std::string name;
    picker.on_rename = [&](std::size_t track, const std::string& n) {
        CHECK(track == 0);
        name = n;
    };
    juce::String message;
    picker.post_message = [&](const juce::String& text, u::MessageKind) { message = text; };
    window.setOpaque(true);
    window.setSize(960, 372);
    picker.setBounds(0, 0, 960, 372);
    window.addChildComponent(picker);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 100.0;
    const auto frame = [&] {
        now += 20.0;
        (void)model.update(now);
        picker.tick(now, true);
    };
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto tap_at = [&](juce::Point<int> local) {
        REQUIRE(picker.isShowing());
        const auto p = window.getLocalPoint(&picker, local).toFloat();
        time += 1000; // never a double-click
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p,
                              juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p, juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                              time + 30);
        frame();
    };
    const auto tile_named = [&](const std::string& n) -> juce::Rectangle<int> {
        const auto list = picker.own().on_page(64);
        for (std::size_t i = 0; i < list.size(); ++i) {
            if (picker.own().listing().sounds[list[i]].name == n) {
                return picker.tile_bounds(i);
            }
        }
        return {};
    };
    const auto sound_named = [&](const std::string& n) -> const u::OwnSound* {
        for (const auto& s : picker.own().listing().sounds) {
            if (s.name == n) {
                return &s;
            }
        }
        return nullptr;
    };
    const auto type = [&](const std::string& s) {
        for (const char c : s) {
            CHECK(picker.keyPressed(
                juce::KeyPress(static_cast<int>(c), juce::ModifierKeys(), static_cast<juce::juce_wchar>(c))));
        }
    };

    picker.open(0, "TRACK 01");
    frame();
    REQUIRE(picker.is_open());
    CHECK_FALSE(picker.picker().mine());

    // MINE, after the families: listed off the message thread, then the tiles.
    const auto mine = picker.mine_bounds();
    CHECK(mine.getX() > picker.tab_bounds(u::SoundFamily::textures).getRight());
    CHECK(mine.getHeight() >= 44);
    tap_at(mine.getCentre());
    REQUIRE(picker.picker().mine());
    picker.finish_listing();
    CHECK_FALSE(picker.listing());
    CHECK(picker.own().listing().categories == std::vector<std::string>{"BASSES", "PADS"});
    CHECK(picker.own().shown().size() == 3); // ALL: ONE, BAD, TWO
    CHECK_FALSE(picker.category_bounds(std::nullopt).isEmpty());
    CHECK_FALSE(picker.category_bounds(0).isEmpty());
    CHECK_FALSE(picker.category_bounds(1).isEmpty());
    CHECK(picker.button_bounds(SoundPickerPanel::Button::page).isEmpty()); // one page
    (void)picker.createComponentSnapshot(picker.getLocalBounds()); // MINE paints

    // PADS, then TWO: loaded at once, the track named after it.
    tap_at(picker.category_bounds(1).getCentre());
    CHECK(picker.own().category() == std::size_t{1});
    CHECK(picker.own().shown().size() == 2);
    const auto two_tile = tile_named("TWO");
    REQUIRE_FALSE(two_tile.isEmpty());
    CHECK(two_tile.getHeight() >= 44);
    tap_at(two_tile.getCentre());
    CHECK(name == "TWO");
    CHECK(picker.line() == "TWO LOADED");
    CHECK(picker.picker().loaded());
    CHECK(model.state().tracks[0].has_sound);
    CHECK(model.track_sound(0).channel.fx == two.sound->fx);
    CHECK(model.track_sound(0).track.filter == two.sound->track.filter);

    // BAD: read on the tap, never loaded, dimmed; tapped again it says why.
    message.clear();
    tap_at(tile_named("BAD").getCentre());
    CHECK(name == "TWO"); // still TWO on the track
    REQUIRE(sound_named("BAD") != nullptr);
    CHECK(sound_named("BAD")->broken());
    CHECK(picker.line().startsWith("BAD CAN'T LOAD: "));
    CHECK(message.startsWith("BAD CAN'T LOAD"));
    CHECK(model.track_sound(0).channel.fx == two.sound->fx);
    tap_at(tile_named("BAD").getCentre());
    CHECK(picker.line().startsWith("BAD CAN'T LOAD: "));

    // ◀ ▶ in PADS: past BAD, round to TWO; in ALL ▶ from TWO is ONE.
    tap_at(picker.button_bounds(SoundPickerPanel::Button::next).getCentre());
    CHECK(name == "TWO");
    tap_at(picker.category_bounds(std::nullopt).getCentre());
    tap_at(picker.button_bounds(SoundPickerPanel::Button::next).getCentre());
    CHECK(name == "ONE");
    CHECK(model.track_sound(0).channel.fx == lib[0].fx);

    // RENAME ONE: it takes the keys; Enter renames the file and the track.
    tap_at(picker.button_bounds(SoundPickerPanel::Button::rename).getCentre());
    REQUIRE(picker.renaming());
    CHECK(picker.hasKeyboardFocus(false)); // nothing plays while typing
    CHECK(picker.rename_text() == "ONE");
    for (int i = 0; i < 3; ++i) {
        CHECK(picker.keyPressed(juce::KeyPress(juce::KeyPress::backspaceKey)));
    }
    type("uno");
    CHECK(picker.rename_text() == "UNO");
    // Alt+Enter and Alt+F4 are the window's (issue #374): not typed, not taken.
    CHECK_FALSE(picker.keyPressed(juce::KeyPress(juce::KeyPress::returnKey, juce::ModifierKeys::altModifier, 0)));
    CHECK_FALSE(picker.keyPressed(juce::KeyPress(juce::KeyPress::F4Key, juce::ModifierKeys::altModifier, 0)));
    CHECK(picker.renaming());
    CHECK(picker.rename_text() == "UNO");
    CHECK(picker.keyPressed(juce::KeyPress(juce::KeyPress::returnKey)));
    CHECK_FALSE(picker.renaming());
    CHECK_FALSE(picker.hasKeyboardFocus(true));
    CHECK(fs::is_regular_file(folder / "BASSES" / "UNO.punk3sound"));
    CHECK_FALSE(fs::exists(folder / "BASSES" / "ONE.punk3sound"));
    CHECK(name == "UNO");
    REQUIRE(picker.own().chosen().has_value());
    CHECK(picker.own().listing().sounds[*picker.own().chosen()].name == "UNO");
    // Esc keeps the name.
    tap_at(picker.button_bounds(SoundPickerPanel::Button::rename).getCentre());
    type("X");
    CHECK(picker.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    CHECK_FALSE(picker.renaming());
    CHECK(fs::is_regular_file(folder / "BASSES" / "UNO.punk3sound"));

    // DELETE: the first tap arms it, the file stays; the second deletes it.
    tap_at(picker.button_bounds(SoundPickerPanel::Button::del).getCentre());
    CHECK(picker.delete_armed());
    CHECK(fs::is_regular_file(folder / "BASSES" / "UNO.punk3sound"));
    tap_at(picker.button_bounds(SoundPickerPanel::Button::del).getCentre());
    CHECK_FALSE(picker.delete_armed());
    CHECK_FALSE(fs::exists(folder / "BASSES" / "UNO.punk3sound"));
    CHECK(picker.own().shown().size() == 2);
    CHECK_FALSE(picker.own().chosen().has_value());
    CHECK(picker.line() == "DELETED UNO");
    // Armed, then left alone: it runs out.
    tap_at(tile_named("TWO").getCentre());
    tap_at(picker.button_bounds(SoundPickerPanel::Button::del).getCentre());
    CHECK(picker.delete_armed());
    now += SoundPickerPanel::arm_ms;
    frame();
    CHECK_FALSE(picker.delete_armed());
    CHECK(fs::is_regular_file(folder / "PADS" / "TWO.punk3sound"));

    // Issue #456: the set's UNDO, a step a sound loaded: the track exactly as
    // before the picker opened; DONE closes.
    while (model.history().can_undo()) {
        REQUIRE(model.history().undo() == u::SetHistory::Outcome::done);
    }
    tap_at(picker.button_bounds(SoundPickerPanel::Button::done).getCentre());
    CHECK_FALSE(picker.is_open());
    frame();
    CHECK(model.track_sound(0) == before);
    CHECK_FALSE(model.state().tracks[0].has_sound);

    // Opened again: MINE was the last tab, listed again (TWO and BAD left).
    picker.open(0, "TRACK 01");
    CHECK(picker.picker().mine());
    picker.finish_listing();
    CHECK(picker.own().listing().sounds.size() == 2);
    picker.done();

    // An empty folder: the hint.
    const fs::path empty = folder / "nothing here";
    picker.set_folder(empty);
    picker.open(0, "TRACK 01");
    tap_at(picker.mine_bounds().getCentre());
    picker.finish_listing();
    CHECK(picker.own().empty());
    tap_at(picker.button_bounds(SoundPickerPanel::Button::next).getCentre());
    CHECK(picker.line() == juce::String(u::own_sounds_empty_hint.data()));
    (void)picker.createComponentSnapshot(picker.getLocalBounds());
    picker.done();
    CHECK_FALSE(picker.hasKeyboardFocus(true));
    window.removeFromDesktop();
}
