// The screen frame's layout maths (issue #76, ADR 0048, 0076): widths and
// heights at 1280, 1366, 1920 and 2560, with the visuals on and off, both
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

// The centre row's pieces tile its width with no overlap.
void check_centre_row(const FrameLayout& f, int width)
{
    REQUIRE(f.column.x >= f.left_visuals.right());
    if (f.visuals_on) {
        REQUIRE(f.left_visuals.x == 0);
        REQUIRE(f.right_visuals.right() == width);
        REQUIRE(f.right_visuals.x >= f.column.right());
        // The column is centred: equal gutters either side.
        REQUIRE(f.column.x - f.left_visuals.right() == f.right_visuals.x - f.column.right());
    } else {
        REQUIRE(f.left_visuals.empty());
        REQUIRE(f.right_visuals.empty());
        REQUIRE(f.column.x == width - f.column.right());
    }
}

} // namespace

TEST_CASE("frame layout at 1920x1080: 240 | 1440 | 240, top bar 48, bottom row 220")
{
    const auto f = at(1920);
    REQUIRE(f.visuals_on);
    REQUIRE(f.top_bar == Rect{0, 0, 1920, 48});
    REQUIRE(f.left_visuals == Rect{0, 48, 240, 812});
    REQUIRE(f.column == Rect{240, 48, 1440, 812});
    REQUIRE(f.right_visuals == Rect{1680, 48, 240, 812});
    REQUIRE(f.bottom_row == Rect{0, 860, 1920, 220});
    check_centre_row(f, 1920);
}

TEST_CASE("frame layout at 2560: visuals stay 12.5%, the column stops at 1600 and centres")
{
    const auto f = at(2560, 1440);
    REQUIRE(f.visuals_on);
    REQUIRE(f.left_visuals.w == 320);
    REQUIRE(f.right_visuals.w == 320);
    REQUIRE(f.column.w == 1600);
    REQUIRE(f.column.x == 480); // 160 px gutter between the visuals and the column
    REQUIRE(f.column.h == 1440 - 48 - 220);
    check_centre_row(f, 2560);
}

TEST_CASE("frame layout at 2560 with the visuals off: the column grows to 2400")
{
    const auto f = at(2560, 1440, false);
    REQUIRE_FALSE(f.visuals_on);
    REQUIRE(f.column == Rect{80, 48, 2400, 1440 - 48 - 220});
    check_centre_row(f, 2560);
}

TEST_CASE("frame layout at 1366 and 1280: the column would be under 1200, so the visuals switch off")
{
    for (const int width : {1366, 1280}) {
        const auto f = at(width, 768);
        REQUIRE_FALSE(f.visuals_on);
        REQUIRE(f.column == Rect{0, 48, width, 768 - 48 - 220});
        check_centre_row(f, width);
    }
}

TEST_CASE("frame layout: the visuals switch on at a 1600 px window (a 1200 px column)")
{
    REQUIRE_FALSE(at(1599).visuals_on);
    const auto f = at(1600);
    REQUIRE(f.visuals_on);
    REQUIRE(f.column.w == 1200);
    REQUIRE(f.left_visuals.w == 200);
    // Between 1600 and 2133 the column is 75%.
    const auto g = at(2000);
    REQUIRE(g.column.w == 1500);
    REQUIRE(g.left_visuals.w == 250);
    check_centre_row(g, 2000);
}

TEST_CASE("frame layout at 1920 with the visuals off: the column fills the width")
{
    const auto f = at(1920, 1080, false);
    REQUIRE(f.column == Rect{0, 48, 1920, 812});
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
