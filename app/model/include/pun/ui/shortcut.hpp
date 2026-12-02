// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The shortcut modifier (issue #269, ADR 0311): Cmd on macOS, Ctrl on
// Windows and Linux. Every shortcut the app has (Ctrl+C, V, D, L, T, Z, Y,
// Ctrl+Shift+S and the rest) asks this one place which key it is, and every
// on-screen label that names one is written here: "CTRL+T", or "CMD+T" on a
// Mac.
//
// - The platform is the one the app was built for, unless a test sets
//   another (ScopedKeyPlatform), so both platforms' keys and labels are
//   tested on any machine.
// - On a Mac, Ctrl is not the shortcut key: a letter with Ctrl held is no
//   shortcut and no plain key either (left alone, as Alt is).
// - Mapping files never hold a modifier (a key with Ctrl, Cmd or Alt held is
//   never a played control), so they move between platforms as they are.
//
// The app's JUCE side (app/src/ui/Shortcut.h) reads the keys into
// ShortcutKeys. Message thread only.

#include <cstdint>
#include <string>
#include <string_view>

namespace pun::ui {

enum class KeyPlatform : std::uint8_t {
    other, // Windows, Linux: Ctrl
    mac,   // macOS: Cmd
};

inline constexpr KeyPlatform native_key_platform =
#if defined(__APPLE__)
    KeyPlatform::mac;
#else
    KeyPlatform::other;
#endif

// The platform the shortcuts follow: native_key_platform, or a test's.
[[nodiscard]] KeyPlatform key_platform() noexcept;

// Sets the platform for its lifetime (tests); restores the previous one.
class ScopedKeyPlatform {
public:
    explicit ScopedKeyPlatform(KeyPlatform platform) noexcept;
    ~ScopedKeyPlatform();
    ScopedKeyPlatform(const ScopedKeyPlatform&) = delete;
    ScopedKeyPlatform& operator=(const ScopedKeyPlatform&) = delete;

private:
    KeyPlatform previous_;
};

// The modifier keys held, as the keyboard reports them.
struct ShortcutKeys {
    bool ctrl = false; // the Ctrl key (on a Mac too)
    bool cmd = false;  // the Cmd key (only a Mac has one)
};

// Whether the platform's shortcut key is held: Cmd on a Mac, Ctrl elsewhere.
[[nodiscard]] constexpr bool shortcut_down(ShortcutKeys keys, KeyPlatform platform) noexcept
{
    return platform == KeyPlatform::mac ? keys.cmd : keys.ctrl;
}
[[nodiscard]] bool shortcut_down(ShortcutKeys keys) noexcept;

// Whether Ctrl or Cmd is held at all: a key with either is never a plain key
// (typing, playing, the tab keys), even when it is no shortcut.
[[nodiscard]] constexpr bool command_key_down(ShortcutKeys keys) noexcept { return keys.ctrl || keys.cmd; }

// The modifier's name on screen: "CTRL", or "CMD" on a Mac.
[[nodiscard]] constexpr std::string_view shortcut_name(KeyPlatform platform) noexcept
{
    return platform == KeyPlatform::mac ? "CMD" : "CTRL";
}

// A shortcut's label: `keys` after the modifier, "T" -> "CTRL+T" / "CMD+T",
// "SHIFT+Z" -> "CTRL+SHIFT+Z" / "CMD+SHIFT+Z".
[[nodiscard]] std::string shortcut_label(std::string_view keys, KeyPlatform platform);
[[nodiscard]] std::string shortcut_label(std::string_view keys);

// The same for a tile's Title Case label line (0102): "Ctrl+Z" / "Cmd+Z".
[[nodiscard]] constexpr std::string_view shortcut_title_name(KeyPlatform platform) noexcept
{
    return platform == KeyPlatform::mac ? "Cmd" : "Ctrl";
}
[[nodiscard]] std::string shortcut_title_label(std::string_view keys, KeyPlatform platform);
[[nodiscard]] std::string shortcut_title_label(std::string_view keys);

} // namespace pun::ui
