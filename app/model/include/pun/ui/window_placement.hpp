// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Where a desktop window opens (issue #99, ADR 0121): fitted inside its
// monitor's work area (the taskbar excluded) with its title bar, centred, on
// the first run and whenever a saved size no longer fits; a saved window off
// every monitor comes back centred. Plain integer maths, no JUCE, so it is
// unit tested; the app reads the monitors and the native frame through JUCE
// and applies the rectangle.
//
// Rectangles are in desktop (logical) pixels. A window's bounds are its
// content (what JUCE calls the window's bounds with a native title bar); the
// frame is the native border around it, the title bar its top.

#include <pun/ui/frame_layout.hpp>

#include <cstddef>
#include <optional>
#include <span>

namespace pun::ui::window {

// The native frame around a window's content.
struct Frame {
    int top = 0; // the title bar (and the top border)
    int left = 0;
    int bottom = 0;
    int right = 0;
    friend constexpr bool operator==(const Frame&, const Frame&) = default;
};

[[nodiscard]] Rect outer(const Rect& content, const Frame& frame) noexcept;
[[nodiscard]] Rect intersection(const Rect& a, const Rect& b) noexcept;

// The smallest content a window is shrunk to when fitted (the --size floor);
// a smaller window is not grown.
inline constexpr int min_width = 320;
inline constexpr int min_height = 240;

// True when the window, frame included, fits inside the work area's size.
[[nodiscard]] bool fits(int width, int height, const Frame& frame, const Rect& work) noexcept;

// The content bounds of a window that wants width x height: shrunk so that
// it fits the work area with its frame (no dimension under the minimum),
// and centred there, frame included.
[[nodiscard]] Rect fit_centred(int width, int height, const Frame& frame, const Rect& work) noexcept;

// A window is on screen when its title bar can be grabbed: the title bar
// band overlaps one work area by at least 64 px (or the window's width) and
// 8 px (or the band's height).
inline constexpr int grab_width = 64;
inline constexpr int grab_height = 8;
[[nodiscard]] bool on_screen(const Rect& content, const Frame& frame, std::span<const Rect> work_areas) noexcept;

// The monitor a window belongs to: the work area it overlaps most (frame
// included); `fallback` when it overlaps none.
[[nodiscard]] std::size_t monitor_for(const Rect& content, const Frame& frame, std::span<const Rect> work_areas,
                                      std::size_t fallback) noexcept;

// What is kept between runs: the restored (not maximised, not full-screen)
// bounds and the two states over them.
struct State {
    Rect bounds;
    bool maximised = false;
    bool fullscreen = false;
    friend constexpr bool operator==(const State&, const State&) = default;
};

// Where a window opens. With no usable saved bounds (none, or empty): the
// default size fitted and centred on `primary`. Saved bounds off every
// monitor: their size fitted and centred on `primary`. Saved bounds on a
// monitor whose work area they no longer fit (a smaller monitor, a changed
// scale): fitted and centred there. Otherwise exactly as saved.
// `work_areas` empty: the saved or default bounds unchanged (nothing to fit).
[[nodiscard]] Rect restore_bounds(const std::optional<Rect>& saved, int default_width, int default_height,
                                  const Frame& frame, std::span<const Rect> work_areas, std::size_t primary) noexcept;

// Alt+Enter toggles the borderless full-screen window (0121): Enter with Alt
// and without Ctrl (Ctrl+Alt is AltGr). Shift does not matter.
[[nodiscard]] constexpr bool toggles_fullscreen(bool is_enter, bool alt, bool ctrl) noexcept
{
    return is_enter && alt && !ctrl;
}

// Alt+F4 closes the window (the OS's, through the unsaved box): F4 with Alt
// and without Ctrl.
[[nodiscard]] constexpr bool closes_window(bool is_f4, bool alt, bool ctrl) noexcept
{
    return is_f4 && alt && !ctrl;
}

// The window's own keys, Alt+Enter and Alt+F4 (issue #374): every panel,
// box and typing capture lets them through, whatever it does with the
// other keys.
[[nodiscard]] constexpr bool is_window_key(bool is_enter, bool is_f4, bool alt, bool ctrl) noexcept
{
    return toggles_fullscreen(is_enter, alt, ctrl) || closes_window(is_f4, alt, ctrl);
}

} // namespace pun::ui::window
