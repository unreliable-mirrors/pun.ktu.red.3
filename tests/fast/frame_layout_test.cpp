// The screen frame's layout maths (issues #76, #90; ADR 0048, 0076): widths and
// heights at 1280, 1366, 1920, 2560, 3440 and 5120, with the visuals on and off, both
// views and the three bottom-row heights.

#include <pun/ui/frame_layout.hpp>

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
    for (const auto [bottom, px] : {std::pair{BottomHeight::folded, 64}, std::pair{BottomHeight::normal, 220},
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
