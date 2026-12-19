// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The shortcut modifier (issue #269, ADR 0311): Cmd on macOS, Ctrl on
// Windows and Linux, from one helper (ui::shortcut_down, app::shortcut_down);
// the labels on screen follow ("CTRL+T" / "CMD+T"). The platform is
// injected (ui::ScopedKeyPlatform), so both platforms' keys and labels are
// tested here on any machine: the model's helper and labels, the set menu,
// the JUCE side (Cmd is JUCE's command bit), and the TRACKS row, the TOP
// BAR and the CLIP BAR taking their keys and drawing their labels.

#include "ClipBar.h"
#include "Shortcut.h"
#include "TopBar.h"
#include "TracksRow.h"

#include "support/headless_window.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/set_session.hpp>
#include <pun/ui/shortcut.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

using pun::ui::KeyPlatform;
using pun::ui::ScopedKeyPlatform;
using pun::ui::ShortcutKeys;

namespace {

constexpr ShortcutKeys ctrl_held{true, false};
constexpr ShortcutKeys cmd_held{false, true};

// The other one of Ctrl and Cmd: held, it is no shortcut on `platform`.
juce::ModifierKeys not_the_shortcut(KeyPlatform platform)
{
    return juce::ModifierKeys(platform == KeyPlatform::mac ? juce::ModifierKeys::ctrlModifier : pun::app::cmd_key_flag);
}

} // namespace

TEST_CASE("shortcut: Cmd on a Mac, Ctrl elsewhere; the labels as the platform writes them", "[shortcut]")
{
    // The key.
    CHECK(pun::ui::shortcut_down(ctrl_held, KeyPlatform::other));
    CHECK_FALSE(pun::ui::shortcut_down(cmd_held, KeyPlatform::other));
    CHECK(pun::ui::shortcut_down(cmd_held, KeyPlatform::mac));
    CHECK_FALSE(pun::ui::shortcut_down(ctrl_held, KeyPlatform::mac));
    CHECK_FALSE(pun::ui::shortcut_down(ShortcutKeys{}, KeyPlatform::mac));
    CHECK_FALSE(pun::ui::shortcut_down(ShortcutKeys{}, KeyPlatform::other));
    // Either one held: no plain key.
    CHECK(pun::ui::command_key_down(ctrl_held));
    CHECK(pun::ui::command_key_down(cmd_held));
    CHECK_FALSE(pun::ui::command_key_down(ShortcutKeys{}));

    // The labels: capitals, and a tile's Title Case line.
    CHECK(pun::ui::shortcut_label("T", KeyPlatform::other) == "CTRL+T");
    CHECK(pun::ui::shortcut_label("T", KeyPlatform::mac) == "CMD+T");
    CHECK(pun::ui::shortcut_label("SHIFT+Z", KeyPlatform::other) == "CTRL+SHIFT+Z");
    CHECK(pun::ui::shortcut_label("SHIFT+Z", KeyPlatform::mac) == "CMD+SHIFT+Z");
    CHECK(pun::ui::shortcut_title_label("Z", KeyPlatform::other) == "Ctrl+Z");
    CHECK(pun::ui::shortcut_title_label("Y", KeyPlatform::mac) == "Cmd+Y");

    // The platform: the native one, unless a test sets another; nested
    // settings restore the one before.
    CHECK(pun::ui::key_platform() == pun::ui::native_key_platform);
#if defined(__APPLE__)
    CHECK(pun::ui::native_key_platform == KeyPlatform::mac);
#else
    CHECK(pun::ui::native_key_platform == KeyPlatform::other);
#endif
    {
        const ScopedKeyPlatform mac(KeyPlatform::mac);
        CHECK(pun::ui::key_platform() == KeyPlatform::mac);
        CHECK(pun::ui::shortcut_down(cmd_held));
        CHECK_FALSE(pun::ui::shortcut_down(ctrl_held));
        CHECK(pun::ui::shortcut_label("L") == "CMD+L");
        {
            const ScopedKeyPlatform other(KeyPlatform::other);
            CHECK(pun::ui::shortcut_down(ctrl_held));
            CHECK(pun::ui::shortcut_label("L") == "CTRL+L");
        }
        CHECK(pun::ui::key_platform() == KeyPlatform::mac);
    }
    CHECK(pun::ui::key_platform() == pun::ui::native_key_platform);
}

TEST_CASE("shortcut: the set menu's shortcuts on both platforms", "[shortcut][sets]")
{
    const pun::ui::SetMenuState idle;
    const auto other = pun::ui::set_menu_entries(idle, KeyPlatform::other);
    CHECK(other[0].shortcut == "CTRL+N");
    CHECK(other[1].shortcut == "CTRL+O");
    CHECK(other[2].shortcut == "CTRL+S");
    CHECK(other[3].shortcut == "CTRL+SHIFT+S");
    const auto mac = pun::ui::set_menu_entries(idle, KeyPlatform::mac);
    CHECK(mac[0].shortcut == "CMD+N");
    CHECK(mac[1].shortcut == "CMD+O");
    CHECK(mac[2].shortcut == "CMD+S");
    CHECK(mac[3].shortcut == "CMD+SHIFT+S");
    CHECK(other[4].shortcut == "CTRL+SHIFT+O"); // issue #450: FROM SET...
    CHECK(mac[4].shortcut == "CMD+SHIFT+O");
    for (std::size_t i = 0; i < mac.size(); ++i) {
        CHECK(mac[i].command == other[i].command);
        CHECK(mac[i].label == other[i].label);
    }
    {
        const ScopedKeyPlatform on_mac(KeyPlatform::mac);
        CHECK(pun::ui::set_menu_entries(idle)[1].shortcut == "CMD+O");
        // The keys: the platform's shortcut key, as the frame passes it.
        CHECK(pun::ui::set_shortcut('S', pun::ui::shortcut_down(cmd_held), true, false) ==
              pun::ui::SetCommand::save_as);
        CHECK_FALSE(pun::ui::set_shortcut('S', pun::ui::shortcut_down(ctrl_held), false, false));
    }
    // Back to the native platform's.
    CHECK(pun::ui::set_menu_entries(idle)[1].shortcut ==
          (pun::ui::native_key_platform == KeyPlatform::mac ? "CMD+O" : "CTRL+O"));
}

TEST_CASE("shortcut: the JUCE keys, Cmd being JUCE's command bit", "[shortcut][ui]")
{
    using namespace pun::app;
    const juce::ModifierKeys ctrl(juce::ModifierKeys::ctrlModifier);
    const juce::ModifierKeys cmd(cmd_key_flag);
    const juce::ModifierKeys shift_cmd(cmd_key_flag | juce::ModifierKeys::shiftModifier);

    // The Cmd bit is none of the keys or buttons JUCE reports elsewhere.
    CHECK((cmd_key_flag & (juce::ModifierKeys::shiftModifier | juce::ModifierKeys::ctrlModifier |
                           juce::ModifierKeys::altModifier | juce::ModifierKeys::allMouseButtonModifiers)) == 0);
    CHECK(shortcut_keys(ctrl).ctrl);
    CHECK_FALSE(shortcut_keys(ctrl).cmd);
    CHECK(shortcut_keys(cmd).cmd);
    CHECK_FALSE(shortcut_keys(cmd).ctrl);
    CHECK_FALSE(command_key_down(juce::ModifierKeys(juce::ModifierKeys::shiftModifier | juce::ModifierKeys::altModifier)));

    {
        const ScopedKeyPlatform other(KeyPlatform::other);
        CHECK(shortcut_down(ctrl));
        CHECK_FALSE(shortcut_down(cmd));
        CHECK(shortcut_flag() == juce::ModifierKeys::ctrlModifier);
        CHECK(shortcut_label("T") == "CTRL+T");
        CHECK(shortcut_title_label("Z") == "Ctrl+Z");
    }
    {
        const ScopedKeyPlatform mac(KeyPlatform::mac);
        CHECK(shortcut_down(cmd));
        CHECK(shortcut_down(shift_cmd));
        CHECK_FALSE(shortcut_down(ctrl));
        CHECK(command_key_down(ctrl)); // no shortcut, and no plain key
        CHECK(shortcut_flag() == cmd_key_flag);
        CHECK(shortcut_label("T") == "CMD+T");
        CHECK(shortcut_title_label("Z") == "Cmd+Z");
    }
}

TEST_CASE("shortcut: the TRACKS row takes the platform's key and draws its label", "[shortcut][ui][tracks]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    pun::test::HeadlessWindow window;
    pun::app::TracksRowComponent row(model);
    window.setSize(1440, 88);
    row.setBounds(0, 0, 1440, 88);
    window.addAndMakeVisible(row);
    window.show();
    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        row.tick(model.update(now), now);
    };
    frame();

    for (const KeyPlatform platform : {KeyPlatform::other, KeyPlatform::mac}) {
        const ScopedKeyPlatform scoped(platform);
        CAPTURE(platform == KeyPlatform::mac);
        const juce::ModifierKeys shortcut(pun::app::shortcut_flag());
        const juce::ModifierKeys other = not_the_shortcut(platform);
        // The shortcut key with T adds a track.
        const auto count = row.track_list().count();
        CHECK(row.key_pressed(juce::KeyPress('T', shortcut, 0)));
        frame();
        row.key_state_changed();
        CHECK(row.track_list().count() == count + 1);
        // The other one is no shortcut, and no plain key either: T adds
        // nothing, 1 selects nothing.
        const auto selected = engine.selected_track();
        CHECK_FALSE(row.key_pressed(juce::KeyPress('T', other, 0)));
        CHECK_FALSE(row.key_pressed(juce::KeyPress('1', other, '1')));
        frame();
        row.key_state_changed();
        CHECK(row.track_list().count() == count + 1);
        CHECK(engine.selected_track() == selected);
    }

    // + ADD's label: "CTRL+T", or "CMD+T" on a Mac. Drawn, the two differ;
    // the same platform draws the same.
    auto& add = row.part(pun::app::RowTile::Kind::add);
    REQUIRE(add.isVisible());
    const auto snapshot = [&](KeyPlatform platform) {
        const ScopedKeyPlatform scoped(platform);
        return add.createComponentSnapshot(add.getLocalBounds());
    };
    const auto same = [](const juce::Image& a, const juce::Image& b) {
        if (a.getBounds() != b.getBounds()) {
            return false;
        }
        for (int y = 0; y < a.getHeight(); ++y) {
            for (int x = 0; x < a.getWidth(); ++x) {
                if (a.getPixelAt(x, y) != b.getPixelAt(x, y)) {
                    return false;
                }
            }
        }
        return true;
    };
    const auto other_a = snapshot(KeyPlatform::other);
    const auto other_b = snapshot(KeyPlatform::other);
    const auto mac = snapshot(KeyPlatform::mac);
    CHECK(same(other_a, other_b));
    CHECK_FALSE(same(other_a, mac));
}

TEST_CASE("shortcut: the TOP BAR's learn key on both platforms", "[shortcut][ui][topbar]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    pun::test::HeadlessWindow window;
    pun::app::TopBarComponent bar(model);
    window.setSize(1920, 48);
    bar.setBounds(0, 0, 1920, 48);
    window.addAndMakeVisible(bar);
    window.show();

    for (const KeyPlatform platform : {KeyPlatform::other, KeyPlatform::mac}) {
        const ScopedKeyPlatform scoped(platform);
        CAPTURE(platform == KeyPlatform::mac);
        REQUIRE_FALSE(bar.learn().on());
        // The other one with L: no learn, and L is no plain key.
        CHECK_FALSE(bar.key_pressed(juce::KeyPress('L', not_the_shortcut(platform), 0)));
        CHECK_FALSE(bar.learn().on());
        // The shortcut key with L: learn on, and off again.
        CHECK(bar.key_pressed(juce::KeyPress('L', juce::ModifierKeys(pun::app::shortcut_flag()), 0)));
        CHECK(bar.learn().on());
        bar.key_state_changed();
        CHECK(bar.key_pressed(juce::KeyPress('L', juce::ModifierKeys(pun::app::shortcut_flag()), 0)));
        CHECK_FALSE(bar.learn().on());
        bar.key_state_changed();
    }
}

TEST_CASE("shortcut: the CLIP BAR's undo key and its UNDO / REDO labels on both platforms", "[shortcut][ui][clip_bar]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    pun::test::HeadlessWindow window;
    pun::app::ClipBarComponent bar(model);
    window.setSize(1096, 220);
    bar.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(bar);
    window.show();
    double now = 0.0;
    const auto frame = [&](std::uint32_t dirty) {
        now += 20.0;
        bar.tick(model.update(now) | dirty, now);
    };
    pun::engine::ClipContents c;
    c.beats = 4;
    c.notes = {pun::engine::ClipNote{60, 0, 240, 100, false}};
    REQUIRE(model.add_clip(c) != pun::engine::no_clip);
    frame(0);

    using Kind = pun::app::ClipPart::Kind;
    for (const KeyPlatform platform : {KeyPlatform::other, KeyPlatform::mac}) {
        const ScopedKeyPlatform scoped(platform);
        CAPTURE(platform == KeyPlatform::mac);
        const bool mac = platform == KeyPlatform::mac;
        const juce::ModifierKeys shortcut(pun::app::shortcut_flag());
        // An edit to undo: ×2.
        bar.perform(pun::ui::ClipBarAction::double_len, true);
        frame(~0u);
        REQUIRE(model.clip_bar().undo == 1);
        // The labels.
        CHECK(bar.part(Kind::undo)->look().startsWith(mac ? "Cmd+Z|" : "Ctrl+Z|"));
        CHECK(bar.part(Kind::redo)->look().startsWith(mac ? "Cmd+Y|" : "Ctrl+Y|"));
        // The other key with Z undoes nothing; the shortcut key does.
        CHECK_FALSE(bar.key_pressed(juce::KeyPress('Z', not_the_shortcut(platform), 0)));
        frame(0);
        CHECK(model.clip_bar().undo == 1);
        CHECK(bar.key_pressed(juce::KeyPress('Z', shortcut, 0)));
        frame(0);
        CHECK(model.clip_bar().undo == 0);
        CHECK(model.clip_bar().redo == 1);
        // Shift+the shortcut key+Z redoes; undo again for the next round.
        CHECK(bar.key_pressed(
            juce::KeyPress('Z', juce::ModifierKeys(pun::app::shortcut_flag() | juce::ModifierKeys::shiftModifier), 0)));
        frame(0);
        CHECK(model.clip_bar().undo == 1);
        CHECK(bar.key_pressed(juce::KeyPress('Z', shortcut, 0)));
        frame(0);
        CHECK(model.clip_bar().undo == 0);
    }
}
