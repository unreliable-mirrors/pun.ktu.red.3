// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/frame_layout.hpp>

#include <algorithm>

namespace pun::ui {

namespace {

// Takes `h` px off the top of `area` (at most what it has).
Rect take_top(Rect& area, int h) noexcept
{
    h = std::clamp(h, 0, std::max(area.h, 0));
    const Rect top{area.x, area.y, area.w, h};
    area.y += h;
    area.h -= h;
    return top;
}

} // namespace

FrameLayout layout_frame(const FrameOptions& options) noexcept
{
    const int width = std::max(options.width, 0);
    const int height = std::max(options.height, 0);
    FrameLayout f;

    Rect rest{0, 0, width, height};
    f.top_bar = take_top(rest, frame::top_bar_height);
    const int wanted = std::min(static_cast<int>(options.bottom),
                                static_cast<int>(bottom_limit(height, options.view, options.midi_fx_detail, options.keymap_editor)));
    const int bottom = std::min(wanted, rest.h);
    f.bottom = static_cast<BottomHeight>(wanted);
    f.bottom_row = Rect{0, rest.bottom() - bottom, width, bottom};
    const Rect centre{0, rest.y, width, rest.h - bottom};

    // Centre row (#90): visuals exactly 12.5% each side and the column the
    // rest between them, at any width, no cap and no gutters. Below
    // visuals_min_width (or turned off) the column fills the width.
    const int visuals = (width + frame::visuals_divisor / 2) / frame::visuals_divisor; // rounded
    f.visuals_on = options.visuals && width >= frame::visuals_min_width;
    if (f.visuals_on) {
        f.left_visuals = Rect{0, centre.y, visuals, centre.h};
        f.right_visuals = Rect{width - visuals, centre.y, visuals, centre.h};
        f.column = Rect{visuals, centre.y, width - 2 * visuals, centre.h};
    } else {
        f.column = Rect{0, centre.y, width, centre.h};
    }

    Rect column = f.column;
    f.tracks_row = take_top(column, frame::tracks_row_height);
    if (options.view == View::instrument) {
        f.midi_fx_row = take_top(column, frame::midi_fx_row_height);
        if (options.midi_fx_detail && !options.keymap_editor) {
            f.midi_fx_detail = take_top(column, frame::midi_fx_detail_height);
        }
        f.sound = column;
    } else {
        f.stop_row = take_top(column, frame::stop_row_height);
        f.scene_grid = column;
    }

    // Bottom row: the switcher on the left, the tab's content after it.
    const int switcher_w = std::min(frame::switcher_width, width);
    f.switcher = Rect{0, f.bottom_row.y, switcher_w, f.bottom_row.h};
    f.bottom_content = Rect{switcher_w, f.bottom_row.y, width - switcher_w, f.bottom_row.h};
    const int tile = frame::tab_tile;
    const int gap = frame::tab_gap;
    if (f.switcher.h < 4 * tile + 3 * gap) {
        // Folded: four 44 px tiles side by side, centred vertically.
        const int y = f.switcher.y + std::max(0, (f.switcher.h - tile) / 2);
        for (int i = 0; i < 4; ++i) {
            f.tabs[static_cast<std::size_t>(i)] = Rect{f.switcher.x + i * (tile + gap), y, tile, std::min(tile, f.switcher.h)};
        }
    } else {
        // Stacked, sharing the height (each at least 44 px).
        const int each = (f.switcher.h - 3 * gap) / 4;
        for (int i = 0; i < 4; ++i) {
            f.tabs[static_cast<std::size_t>(i)] = Rect{f.switcher.x, f.switcher.y + i * (each + gap), f.switcher.w, each};
        }
    }
    return f;
}

} // namespace pun::ui
