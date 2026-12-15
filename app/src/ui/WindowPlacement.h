// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Desktop windows' placement and the full-screen window (issue #99, ADR
// 0121), over ui_model's window maths: the monitors' work areas
// (juce::Displays, the taskbar excluded) and the native frame come from
// JUCE; the maths decide where the window goes.

#include <pun/ui/window_placement.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <optional>
#include <vector>

namespace pun::app::window_placement {

[[nodiscard]] ui::Rect to_rect(const juce::Rectangle<int>& r) noexcept;
[[nodiscard]] juce::Rectangle<int> to_juce(const ui::Rect& r) noexcept;

// The monitors' work areas (Displays::userArea), and which is the primary.
struct Monitors {
    std::vector<ui::Rect> work_areas;
    std::size_t primary = 0;
};
[[nodiscard]] Monitors monitors();

// The window's native frame (title bar and borders), from its peer; a
// typical Windows frame when it has none yet.
[[nodiscard]] ui::window::Frame frame_of(const juce::Component& window);

// Fits a window of the wanted content size inside a work area with its
// frame, centred: the monitor `beside` is on, else the primary. Not shown.
void place_fitted(juce::ResizableWindow& window, int width, int height, const juce::Component* beside = nullptr);

// Restores saved bounds by ui::window::restore_bounds (the default size when
// there are none). Not shown.
void place_restored(juce::ResizableWindow& window, const std::optional<ui::Rect>& saved, int width, int height);

// Alt+Enter (ui::window::toggles_fullscreen).
[[nodiscard]] bool is_fullscreen_key(const juce::KeyPress& key) noexcept;
// Alt+Enter or Alt+F4 (ui::window::is_window_key, issue #374): a panel or
// capture that takes the keys returns false for these, so they reach the
// frame and the window (full screen; the OS's close).
[[nodiscard]] bool is_window_key(const juce::KeyPress& key) noexcept;

// Whether is_fullscreen_key also reads the real Alt and Ctrl keys
// (GetKeyState, on by default). Tests turn it off (issue #166): the real
// keyboard is the user's, and a Ctrl held in another window while a test
// sent Alt+Enter made it AltGr+Enter (the test window had the OS focus).
void read_real_modifiers(bool read) noexcept;

// The borderless full-screen window on its current monitor (JUCE's kiosk
// mode: the native frame goes, the window covers the whole monitor, taskbar
// included). Entering from a maximised window restores it first and
// maximises it again on leaving.
class FullScreen {
public:
    explicit FullScreen(juce::ResizableWindow& window) : window_(window) {}
    ~FullScreen();

    [[nodiscard]] bool on() const noexcept { return on_; }
    void set(bool on, bool maximised_under = false);
    void toggle() { set(!on_); }

    // What a restart restores: the bounds and maximised state under the
    // full-screen window (or the window's own when it is not on).
    [[nodiscard]] ui::window::State state(); // non-const: JUCE updates the kept bounds first

private:
    juce::ResizableWindow& window_;
    bool on_ = false;
    bool maximised_under_ = false;
    juce::Rectangle<int> restored_;
};

// window.xml next to the device settings: <WINDOW x y w h maximised
// fullscreen/>. Missing or broken: nothing.
[[nodiscard]] std::optional<ui::window::State> load_state(const juce::File& file);
bool save_state(const juce::File& file, const ui::window::State& state);

} // namespace pun::app::window_placement
