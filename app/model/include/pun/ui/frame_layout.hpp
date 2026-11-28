// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The screen frame (ADR 0048, 0070, 0074, 0076; issues #76, #90): where each block
// sits for a window size. Plain integer maths, no JUCE, so it is unit
// tested; the app's frame component only applies the rectangles.
//
//   top bar             48 px, full width
//   centre row          LEFT VISUALS | CENTRE COLUMN | RIGHT VISUALS
//                       fluid at any width (issue #90): visuals 12.5% each
//                       (exactly, 0076), the column the 75% between them,
//                       with no maximum and no gutters. Below a 1280 px
//                       window, or when turned off, the visuals switch off
//                       and the column fills the width, again with no cap.
//                       The column's blocks stretch with it.
//   bottom row          64 / 220 / 400 px, full width: the F1-F4 switcher
//                       on the left, the shown tab's content after it.
//
// Inside the column (starting values, revisited per block, 0048):
//   INSTRUMENT          TRACKS row, MIDI FX row (72, 0059), SOUND (the rest)
//   SCENES              TRACKS row, the STOP row (44, 0074), the scene grid

#include <array>
#include <cstddef>

namespace pun::ui {

struct Rect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    [[nodiscard]] constexpr int right() const noexcept { return x + w; }
    [[nodiscard]] constexpr int bottom() const noexcept { return y + h; }
    [[nodiscard]] constexpr bool empty() const noexcept { return w <= 0 || h <= 0; }
    friend constexpr bool operator==(const Rect&, const Rect&) = default;
};

enum class View { instrument, scenes };

// The bottom row's three heights (0048).
enum class BottomHeight : int { folded = 64, normal = 220, grown = 400 };

namespace frame {
inline constexpr int top_bar_height = 48;
inline constexpr int visuals_min_width = 1280;   // below this window width the visuals switch off
inline constexpr int visuals_divisor = 8;        // 12.5% each side
inline constexpr int tracks_row_height = 88;     // 80 px cells (0052) + the 8 px position bar
inline constexpr int midi_fx_row_height = 72;    // 0059
inline constexpr int midi_fx_detail_height = 160; // 0059: an effect's detail, taken from SOUND (issue #84)
inline constexpr int stop_row_height = 44;       // the ■ STOP tiles (0074)
inline constexpr int switcher_width = 184;       // four 44 px tiles side by side, at 64
inline constexpr int tab_tile = 44;              // the smallest pressable size (0019, 0070)
inline constexpr int tab_gap = 2;
// Below this window height (issue #95) SOUND is short: 1280 x 800 leaves
// it 372 px at 220, 192 at 400, 212 at 220 with a MIDI FX detail open.
inline constexpr int short_window_height = 900;
} // namespace frame

// A short window (issue #95): below 900 px.
[[nodiscard]] constexpr bool short_window(int height) noexcept { return height < frame::short_window_height; }

// The tallest bottom row the frame shows (issue #95). On a short window in
// INSTRUMENT SHAPE keeps a row of controls: the row is at most 220, and 64
// while a MIDI FX detail is open (the detail borrows the room; the chosen
// height comes back when it closes). SCENES and windows of 900 px or more:
// 400. REC grows the row only where it is not short (rec_grows).
// Issue #201 (ADR 0233): while the keymap editor is open (INSTRUMENT) the
// row folds to 64 on a short window and shows at most 220 elsewhere; the
// chosen height comes back when it closes.
[[nodiscard]] constexpr BottomHeight bottom_limit(int height, View view, bool midi_fx_detail,
                                                  bool keymap_editor = false) noexcept
{
    if (keymap_editor && view == View::instrument) {
        return short_window(height) ? BottomHeight::folded : BottomHeight::normal;
    }
    if (!short_window(height) || view != View::instrument) {
        return BottomHeight::grown;
    }
    return midi_fx_detail ? BottomHeight::folded : BottomHeight::normal;
}
[[nodiscard]] constexpr bool rec_grows(int height) noexcept { return !short_window(height); }
// The row was raised to `chosen` (HEIGHT, a tap on the folded row) with a
// MIDI FX detail open: on a short window in INSTRUMENT the detail closes
// (issue #95: the last one asked for wins).
[[nodiscard]] constexpr bool raising_closes_detail(int height, View view, BottomHeight chosen) noexcept
{
    return chosen != BottomHeight::folded && bottom_limit(height, view, true) == BottomHeight::folded;
}

struct FrameOptions {
    int width = 1920;
    int height = 1080;
    bool visuals = true; // the VIS switch (0076); off also without a GPU
    View view = View::instrument;
    BottomHeight bottom = BottomHeight::normal;
    bool midi_fx_detail = false; // a MIDI effect's detail is open (issue #84)
    // Issue #201: the keymap editor is open over SOUND (the row folds, the
    // MIDI FX detail's room goes to the editor).
    bool keymap_editor = false;
};

struct FrameLayout {
    Rect top_bar;
    Rect left_visuals;  // empty when the visuals are off
    Rect column;
    Rect right_visuals; // empty when the visuals are off
    Rect bottom_row;
    BottomHeight bottom = BottomHeight::normal; // the height shown: the asked one within bottom_limit (issue #95)
    Rect switcher;
    std::array<Rect, 4> tabs{}; // F1-F4: CONTEXT, TRACK FX, MODULATORS, MASTER
    Rect bottom_content;
    bool visuals_on = false;

    // Column blocks. INSTRUMENT: tracks_row, midi_fx_row, sound.
    // SCENES: tracks_row, stop_row, scene_grid. The other view's are empty.
    Rect tracks_row;
    Rect midi_fx_row;
    Rect midi_fx_detail; // 160 px under the row while an effect is open (0059), else empty
    Rect sound;
    Rect stop_row;
    Rect scene_grid;
};

[[nodiscard]] FrameLayout layout_frame(const FrameOptions& options) noexcept;

} // namespace pun::ui
