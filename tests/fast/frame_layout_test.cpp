// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The screen frame's layout maths (issues #76, #90; ADR 0048, 0076): widths and
// heights at 1280, 1366, 1920, 2560, 3440 and 5120, with the visuals on and off, both
// views and the three bottom-row heights; short windows (issue #95).

#include <pun/ui/clip_bar.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>

#include <catch2/catch_test_macros.hpp>

using pun::ui::BottomHeight;
using pun::ui::FrameLayout;
using pun::ui::FrameOptions;
using pun::ui::layout_frame;
using pun::ui::Rect;
using pun::ui::View;

namespace {

FrameLayout at(int width, int height = 1080, bool visuals = true, View view = View::instrument,
               BottomHeight bottom = BottomHeight::normal)
{
    FrameOptions o;
    o.width = width;
    o.height = height;
    o.visuals = visuals;
    o.view = view;
    o.bottom = bottom;
    return layout_frame(o);
}

// The centre row's pieces tile its width exactly: no gaps, no overlap.
void check_centre_row(const FrameLayout& f, int width)
{
    if (f.visuals_on) {
        REQUIRE(f.left_visuals.x == 0);
        REQUIRE(f.column.x == f.left_visuals.right()); // no gutter
        REQUIRE(f.right_visuals.x == f.column.right()); // no gutter
        REQUIRE(f.right_visuals.right() == width);
        REQUIRE(f.left_visuals.w == f.right_visuals.w);
    } else {
        REQUIRE(f.left_visuals.empty());
        REQUIRE(f.right_visuals.empty());
        REQUIRE(f.column.x == 0);
        REQUIRE(f.column.w == width);
    }
}

} // namespace

TEST_CASE("frame layout at 1280, 1366, 1920, 2560, 3440 and 5120: 12.5 | 75 | 12.5, no gutters, no cap")
{
    struct Case {
        int width;
        int visuals;
        int column;
    };
    for (const auto c : {Case{1280, 160, 960}, Case{1366, 171, 1024}, Case{1920, 240, 1440},
                         Case{2560, 320, 1920}, Case{3440, 430, 2580}, Case{5120, 640, 3840}}) {
        const auto f = at(c.width, 1080);
        REQUIRE(f.visuals_on);
        REQUIRE(f.left_visuals == Rect{0, 48, c.visuals, 812});
        REQUIRE(f.column == Rect{c.visuals, 48, c.column, 812});
        REQUIRE(f.right_visuals == Rect{c.visuals + c.column, 48, c.visuals, 812});
        REQUIRE(f.top_bar == Rect{0, 0, c.width, 48});
        REQUIRE(f.bottom_row == Rect{0, 860, c.width, 220});
        check_centre_row(f, c.width);
        // The column's blocks stretch with it.
        REQUIRE(f.tracks_row.x == f.column.x);
        REQUIRE(f.tracks_row.w == f.column.w);
        REQUIRE(f.sound.w == f.column.w);
    }
}

TEST_CASE("frame layout with the visuals off: the column fills the width at any size, no cap")
{
    for (const int width : {1280, 1366, 1920, 2560, 3440, 5120}) {
        const auto f = at(width, 1440, false);
        REQUIRE_FALSE(f.visuals_on);
        REQUIRE(f.column == Rect{0, 48, width, 1440 - 48 - 220});
        check_centre_row(f, width);
        const auto s = at(width, 1440, false, View::scenes);
        REQUIRE(s.scene_grid.w == width);
        REQUIRE(s.stop_row.w == width);
    }
}

TEST_CASE("frame layout: below a 1280 px window the visuals switch off and the column fills it")
{
    REQUIRE(pun::ui::frame::visuals_min_width == 1280);
    for (const int width : {1279, 1024, 800}) {
        const auto f = at(width, 768);
        REQUIRE_FALSE(f.visuals_on);
        REQUIRE(f.column == Rect{0, 48, width, 768 - 48 - 220});
        check_centre_row(f, width);
    }
    REQUIRE(at(1280, 768).visuals_on);
    // Odd widths still tile exactly: the column takes the rounding.
    for (const int width : {1281, 1283, 1999, 2001, 3441, 5119}) {
        const auto f = at(width);
        REQUIRE(f.visuals_on);
        REQUIRE(f.left_visuals.w == (width + 4) / 8);
        check_centre_row(f, width);
    }
}

TEST_CASE("frame layout: the bottom row's three heights take from the centre row")
{
    for (const auto& [bottom, px] : {std::pair{BottomHeight::folded, 64}, std::pair{BottomHeight::normal, 220},
                                    std::pair{BottomHeight::grown, 400}}) {
        const auto f = at(1920, 1080, true, View::instrument, bottom);
        REQUIRE(f.bottom_row == Rect{0, 1080 - px, 1920, px});
        REQUIRE(f.column.h == 1080 - 48 - px);
        REQUIRE(f.switcher.h == px);
        REQUIRE(f.bottom_content.x == f.switcher.right());
        REQUIRE(f.bottom_content.right() == 1920);
    }
}

TEST_CASE("frame layout: the switcher's four tabs are never under 44 px")
{
    // Folded: side by side; 220 and 400: stacked.
    const auto folded = at(1920, 1080, true, View::instrument, BottomHeight::folded);
    for (std::size_t i = 0; i < 4; ++i) {
        REQUIRE(folded.tabs[i].w == 44);
        REQUIRE(folded.tabs[i].h == 44);
        REQUIRE(folded.tabs[i].y == folded.tabs[0].y);
        REQUIRE(folded.tabs[i].right() <= folded.switcher.right());
    }
    for (const auto bottom : {BottomHeight::normal, BottomHeight::grown}) {
        const auto f = at(1920, 1080, true, View::instrument, bottom);
        for (std::size_t i = 0; i < 4; ++i) {
            REQUIRE(f.tabs[i].h >= 44);
            REQUIRE(f.tabs[i].w == f.switcher.w);
            REQUIRE(f.tabs[i].bottom() <= f.switcher.bottom());
            if (i > 0) {
                REQUIRE(f.tabs[i].y > f.tabs[i - 1].bottom() - 1);
            }
        }
    }
}

TEST_CASE("frame layout: INSTRUMENT column is TRACKS, MIDI FX, SOUND; SCENES is TRACKS, STOP row, grid")
{
    const auto i = at(1920);
    REQUIRE(i.tracks_row == Rect{240, 48, 1440, 88});
    REQUIRE(i.midi_fx_row == Rect{240, 136, 1440, 72});
    REQUIRE(i.sound == Rect{240, 208, 1440, 812 - 88 - 72});
    REQUIRE(i.stop_row.empty());
    REQUIRE(i.scene_grid.empty());

    const auto s = at(1920, 1080, true, View::scenes);
    REQUIRE(s.tracks_row == i.tracks_row); // the same TRACKS row in the same place
    REQUIRE(s.stop_row == Rect{240, 136, 1440, 44});
    REQUIRE(s.scene_grid == Rect{240, 180, 1440, 812 - 88 - 44});
    REQUIRE(s.midi_fx_row.empty());
    REQUIRE(s.sound.empty());
}

TEST_CASE("frame layout: a tiny window gives empty blocks, never negative sizes")
{
    const auto f = at(100, 50, true, View::instrument, BottomHeight::grown);
    for (const Rect& r : {f.top_bar, f.column, f.bottom_row, f.switcher, f.bottom_content, f.tracks_row,
                          f.midi_fx_row, f.sound}) {
        REQUIRE(r.w >= 0);
        REQUIRE(r.h >= 0);
    }
    REQUIRE(f.top_bar.h == 48);
    REQUIRE(f.bottom_row.h == 2);
    REQUIRE(f.column.h == 0);
}

// ---------------------------------------------------------------------------
// Short windows (issue #95; ADR 0105, 0112, 0113, 0114): SHAPE keeps a row of
// controls. Below 900 px REC does not grow the row, INSTRUMENT shows at most
// 220 and 64 while a MIDI FX detail is open; raising the row closes the
// detail.

namespace {

struct Shown {
    FrameLayout frame;
    BottomHeight bottom;
};

// The frame as FrameComponent lays it out: the chosen height, REC (armed or
// recording, one frame of it) and the detail, through ClipBarHeight's room.
Shown shown(int width, int height, View view, bool detail, BottomHeight chosen, bool rec)
{
    pun::ui::ClipBarHeight h(chosen);
    h.set_room(pun::ui::bottom_limit(height, view, detail), pun::ui::rec_grows(height));
    h.update(rec, 4, 4);
    FrameOptions o;
    o.width = width;
    o.height = height;
    o.view = view;
    o.bottom = h.shown();
    o.midi_fx_detail = detail;
    const auto f = layout_frame(o);
    return {f, h.shown()};
}

} // namespace

TEST_CASE("frame layout: short windows keep SHAPE's controls in every combination (1280 x 800, 1366 x 768)")
{
    for (const auto& [w, h] : {std::pair{1280, 800}, std::pair{1366, 768}}) {
        for (const bool detail : {false, true}) {
            for (const auto chosen : {BottomHeight::folded, BottomHeight::normal, BottomHeight::grown}) {
                for (const bool rec : {false, true}) {
                    INFO(w << " x " << h << " detail " << detail << " chosen " << static_cast<int>(chosen) << " rec "
                           << rec);
                    const auto [f, bottom] = shown(w, h, View::instrument, detail, chosen, rec);
                    REQUIRE(f.bottom == bottom);
                    // REC does not grow the row; the detail folds it to 64;
                    // otherwise at most 220.
                    const auto expected = detail ? BottomHeight::folded
                                                 : (chosen == BottomHeight::folded ? BottomHeight::folded
                                                                                   : BottomHeight::normal);
                    REQUIRE(f.bottom == expected);
                    REQUIRE(f.bottom_row.h == static_cast<int>(expected));
                    REQUIRE(f.midi_fx_detail.h == (detail ? 160 : 0));
                    REQUIRE(f.sound.bottom() == f.bottom_row.y);
                    // SHAPE in SOUND keeps at least one whole row of
                    // controls, with A alone and with A and B (issue #444:
                    // its pages, each zone in parts of the rows that fit).
                    for (const bool has_b : {false, true}) {
                        INFO("has_b " << has_b);
                        const auto s = pun::ui::layout_shape(f.sound.w, f.sound.h, has_b);
                        REQUIRE(s.zone_rows >= 1);
                        REQUIRE(!s.source.empty());
                        REQUIRE(s.source.bottom() <= f.sound.h);
                        for (std::size_t i = 0; i < s.strips.size(); ++i) {
                            if (!s.shown(i)) {
                                continue;
                            }
                            // The overview strip and the wave together (issue #97).
                            REQUIRE(s.strips[i].wave.bottom() - s.strips[i].overview.y >= pun::ui::shape::floor_wave_h);
                        }
                    }
                }
            }
        }
    }
}

TEST_CASE("frame layout: SOUND's heights on a short window, and what is left as it was")
{
    // 1280 x 800: SOUND 528 at 64, 372 at 220, 368 at 64 with a detail.
    REQUIRE(shown(1280, 800, View::instrument, false, BottomHeight::folded, false).frame.sound.h == 528);
    REQUIRE(shown(1280, 800, View::instrument, false, BottomHeight::normal, false).frame.sound.h == 372);
    REQUIRE(shown(1280, 800, View::instrument, false, BottomHeight::grown, false).frame.sound.h == 372);
    REQUIRE(shown(1280, 800, View::instrument, true, BottomHeight::normal, false).frame.sound.h == 368);
    // 1366 x 768: 340 at 220, 336 at 64 with a detail (A and B need 336).
    REQUIRE(shown(1366, 768, View::instrument, false, BottomHeight::grown, true).frame.sound.h == 340);
    REQUIRE(shown(1366, 768, View::instrument, true, BottomHeight::grown, true).frame.sound.h == 336);
    // SCENES has no SHAPE: 400 shows, but REC still does not grow the row.
    REQUIRE(shown(1280, 800, View::scenes, false, BottomHeight::grown, false).frame.bottom_row.h == 400);
    REQUIRE(shown(1280, 800, View::scenes, false, BottomHeight::normal, true).frame.bottom_row.h == 220);
    // 900 px and taller: as before, REC grows the row, 400 and the detail stack.
    for (const int h : {900, 1080}) {
        REQUIRE(shown(1920, h, View::instrument, false, BottomHeight::normal, true).frame.bottom_row.h == 400);
        REQUIRE(shown(1920, h, View::instrument, true, BottomHeight::grown, false).frame.bottom_row.h == 400);
        REQUIRE(shown(1920, h, View::instrument, true, BottomHeight::grown, false).frame.midi_fx_detail.h == 160);
    }
    REQUIRE(shown(1280, 899, View::instrument, false, BottomHeight::normal, true).frame.bottom_row.h == 220);
}

TEST_CASE("frame layout: on a short window the detail and a raised row fold each other, the last one wins")
{
    using pun::ui::raising_closes_detail;
    // Opening the detail folds the row to 64; the choice is kept and comes
    // back when the detail closes.
    pun::ui::ClipBarHeight h(BottomHeight::normal);
    h.set_room(pun::ui::bottom_limit(800, View::instrument, true), pun::ui::rec_grows(800));
    REQUIRE(h.shown() == BottomHeight::folded);
    REQUIRE(h.chosen() == BottomHeight::normal);
    h.set_room(pun::ui::bottom_limit(800, View::instrument, false), pun::ui::rec_grows(800));
    REQUIRE(h.shown() == BottomHeight::normal);
    // Raising the row (HEIGHT from 64, a tap on the folded row) with the
    // detail open closes the detail.
    h.set_room(pun::ui::bottom_limit(800, View::instrument, true), pun::ui::rec_grows(800));
    h.next();
    REQUIRE(h.chosen() == BottomHeight::normal);
    REQUIRE(raising_closes_detail(800, View::instrument, h.chosen()));
    REQUIRE_FALSE(raising_closes_detail(800, View::instrument, BottomHeight::folded));
    REQUIRE_FALSE(raising_closes_detail(800, View::scenes, BottomHeight::grown));
    REQUIRE_FALSE(raising_closes_detail(1080, View::instrument, BottomHeight::grown));
    // HEIGHT on a short INSTRUMENT window: 64 -> 220 -> 64 (400 is not offered).
    h.set_room(pun::ui::bottom_limit(800, View::instrument, false), pun::ui::rec_grows(800));
    h.set(BottomHeight::folded);
    h.next();
    REQUIRE(h.shown() == BottomHeight::normal);
    h.next();
    REQUIRE(h.shown() == BottomHeight::folded);
    // A grown row folds back at once when the window becomes short.
    pun::ui::ClipBarHeight g(BottomHeight::normal);
    g.set_room(BottomHeight::grown, true);
    g.update(true, 0, 4);
    REQUIRE(g.shown() == BottomHeight::grown);
    g.set_room(BottomHeight::grown, false);
    REQUIRE_FALSE(g.grown());
    REQUIRE(g.shown() == BottomHeight::normal);
    g.update(true, 1, 4); // still armed: no growth
    REQUIRE(g.shown() == BottomHeight::normal);
}
