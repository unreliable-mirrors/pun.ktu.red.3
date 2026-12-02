// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The shortcut modifier's JUCE side (issue #269, ADR 0311): the keys a
// juce::ModifierKeys holds, read into ui::ShortcutKeys, and the labels as
// juce::String. Every component asks these, never isCtrlDown() or
// isCommandDown() itself, so Cmd is the key on a Mac and Ctrl elsewhere.
//
// The Cmd key is JUCE's commandModifier bit (8) on a Mac. Elsewhere JUCE
// leaves that bit unused (commandModifier is Ctrl there), so a test sets it
// to press "Cmd" with ui::ScopedKeyPlatform(mac) on any machine.

#include <pun/ui/shortcut.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <string>
#include <string_view>

namespace pun::app {

inline constexpr int cmd_key_flag = 8;
#if JUCE_MAC
static_assert(cmd_key_flag == juce::ModifierKeys::commandModifier);
#endif

[[nodiscard]] inline ui::ShortcutKeys shortcut_keys(const juce::ModifierKeys& mods) noexcept
{
    return {mods.isCtrlDown(), (mods.getRawFlags() & cmd_key_flag) != 0};
}

// The platform's shortcut key is held: Cmd on a Mac, Ctrl elsewhere.
[[nodiscard]] inline bool shortcut_down(const juce::ModifierKeys& mods) noexcept
{
    return ui::shortcut_down(shortcut_keys(mods));
}

// Ctrl or Cmd is held, shortcut or not: the key is no plain key.
[[nodiscard]] inline bool command_key_down(const juce::ModifierKeys& mods) noexcept
{
    return ui::command_key_down(shortcut_keys(mods));
}

// The flag that holds the platform's shortcut key (tests).
[[nodiscard]] inline int shortcut_flag() noexcept
{
    return ui::key_platform() == ui::KeyPlatform::mac ? cmd_key_flag : juce::ModifierKeys::ctrlModifier;
}

// "CTRL+T", or "CMD+T" on a Mac (`keys`: "T").
[[nodiscard]] inline juce::String shortcut_label(std::string_view keys)
{
    const std::string label = ui::shortcut_label(keys);
    return juce::String::fromUTF8(label.data(), static_cast<int>(label.size()));
}

// "Ctrl+Z", or "Cmd+Z" on a Mac: a tile's Title Case label line.
[[nodiscard]] inline juce::String shortcut_title_label(std::string_view keys)
{
    const std::string label = ui::shortcut_title_label(keys);
    return juce::String::fromUTF8(label.data(), static_cast<int>(label.size()));
}

} // namespace pun::app
