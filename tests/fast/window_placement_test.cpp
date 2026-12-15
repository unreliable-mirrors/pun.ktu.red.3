// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Where a window opens (issue #99, ADR 0121): fitted inside its monitor's
// work area with its title bar, centred, on the first run and whenever a
// saved size no longer fits; a saved window off every monitor comes back
// centred; otherwise exactly as saved. Alt+Enter is the full-screen key.

#include <pun/ui/window_placement.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <vector>

using pun::ui::Rect;
using pun::ui::window::Frame;
namespace win = pun::ui::window;

namespace {

constexpr Frame frame{31, 8, 8, 8};          // a Windows 11 frame at 100%
constexpr Rect hd_work{0, 0, 1920, 1032};      // 1920 x 1080, a 48 px taskbar
constexpr Rect right_work{1920, 0, 2560, 1400}; // a second monitor to the right

bool inside(const Rect& r, const Rect& work)
{
    return r.x >= work.x && r.y >= work.y && r.right() <= work.right() && r.bottom() <= work.bottom();
}

} // namespace

TEST_CASE("window placement: the first run fits 1920 x 1080 inside a 1080p work area, title bar included")
{
    const std::vector<Rect> works{hd_work};
    const Rect r = win::restore_bounds(std::nullopt, 1920, 1080, frame, works, 0);
    CHECK(r.w == 1920 - 16);
    CHECK(r.h == 1032 - 39);
    CHECK(inside(win::outer(r, frame), hd_work));
    CHECK(win::outer(r, frame).y == 0); // the title bar at the top, on screen
}

TEST_CASE("window placement: a window that fits is centred as it is, frame included")
{
    const Rect r = win::fit_centred(640, 620, frame, hd_work);
    CHECK(r.w == 640);
    CHECK(r.h == 620);
    const Rect o = win::outer(r, frame);
    CHECK(o.x - hd_work.x == hd_work.right() - o.right());
    CHECK(std::abs((o.y - hd_work.y) - (hd_work.bottom() - o.bottom())) <= 1);
    CHECK(win::fits(640, 620, frame, hd_work));
    CHECK_FALSE(win::fits(1180, 1498, frame, hd_work)); // the utility window's size
    CHECK(inside(win::outer(win::fit_centred(1180, 1498, frame, hd_work), frame), hd_work));
}

TEST_CASE("window placement: a tiny work area keeps the minimum size and the title bar at its top")
{
    const Rect tiny{100, 50, 300, 200};
    const Rect r = win::fit_centred(1920, 1080, frame, tiny);
    CHECK(r.w == win::min_width);
    CHECK(r.h == win::min_height);
    CHECK(win::outer(r, frame).y == tiny.y);
    // A window under the minimum is not grown.
    const Rect small = win::fit_centred(200, 150, frame, hd_work);
    CHECK(small.w == 200);
    CHECK(small.h == 150);
}

TEST_CASE("window placement: a saved window that fits its monitor comes back exactly")
{
    const std::vector<Rect> works{hd_work, right_work};
    const Rect saved{2100, 120, 1600, 900};
    CHECK(win::restore_bounds(saved, 1920, 1080, frame, works, 0) == saved);
    const Rect left{40, 60, 1200, 700};
    CHECK(win::restore_bounds(left, 1920, 1080, frame, works, 0) == left);
}

TEST_CASE("window placement: a saved size that no longer fits is fitted and centred on its monitor")
{
    // Saved on the big monitor, which is now a 1080p one (or the scale changed).
    const std::vector<Rect> works{hd_work, {1920, 0, 1920, 1032}};
    const Rect saved{1950, 10, 2400, 1300};
    const Rect r = win::restore_bounds(saved, 1920, 1080, frame, works, 0);
    CHECK(inside(win::outer(r, frame), works[1]));
    CHECK(r.w == 1920 - 16);
}

TEST_CASE("window placement: a saved position off every monitor comes back centred on the primary")
{
    // The second monitor was unplugged.
    const std::vector<Rect> works{hd_work};
    const Rect saved{2100, 120, 1600, 900};
    CHECK_FALSE(win::on_screen(saved, frame, works));
    const Rect r = win::restore_bounds(saved, 1920, 1080, frame, works, 0);
    CHECK(r.w == 1600);
    CHECK(r.h == 900);
    CHECK(inside(win::outer(r, frame), hd_work));
    // The title bar above the top edge: it can't be grabbed, so centred too.
    const Rect above{200, -400, 800, 600};
    CHECK_FALSE(win::on_screen(above, frame, works));
    CHECK(win::restore_bounds(above, 1920, 1080, frame, works, 0) == win::fit_centred(800, 600, frame, hd_work));
    // Only a sliver of the title bar on screen: centred.
    const Rect sliver{1920 - 40 + 8, 100, 800, 600};
    CHECK_FALSE(win::on_screen(sliver, frame, works));
    // Enough of it to grab: kept.
    const Rect grabbable{1920 - 200, 100, 800, 600};
    CHECK(win::on_screen(grabbable, frame, works));
    CHECK(win::restore_bounds(grabbable, 1920, 1080, frame, works, 0) == grabbable);
}

TEST_CASE("window placement: the monitor is the one the window overlaps most")
{
    const std::vector<Rect> works{hd_work, right_work};
    CHECK(win::monitor_for({1700, 100, 1000, 600}, frame, works, 0) == 1);
    CHECK(win::monitor_for({100, 100, 1000, 600}, frame, works, 1) == 0);
    CHECK(win::monitor_for({-5000, -5000, 100, 100}, frame, works, 1) == 1); // none: the fallback
    // An empty saved rectangle is no saved state; no monitors: unchanged.
    CHECK(win::restore_bounds(Rect{}, 1920, 1080, frame, works, 0) == win::fit_centred(1920, 1080, frame, hd_work));
    CHECK(win::restore_bounds(std::nullopt, 1920, 1080, frame, {}, 0) == Rect{0, 0, 1920, 1080});
}

TEST_CASE("window placement: Alt+Enter is the full-screen key, AltGr+Enter is not")
{
    CHECK(win::toggles_fullscreen(true, true, false));
    CHECK_FALSE(win::toggles_fullscreen(true, false, false)); // Enter alone
    CHECK_FALSE(win::toggles_fullscreen(true, true, true));   // Ctrl+Alt (AltGr)
    CHECK_FALSE(win::toggles_fullscreen(false, true, false)); // Alt + another key
}

TEST_CASE("window placement: Alt+Enter and Alt+F4 are the window's keys (issue #374)")
{
    CHECK(win::closes_window(true, true, false));
    CHECK_FALSE(win::closes_window(true, false, false)); // F4 alone (a tab key)
    CHECK_FALSE(win::closes_window(true, true, true));   // Ctrl+Alt (AltGr)
    CHECK_FALSE(win::closes_window(false, true, false));
    CHECK(win::is_window_key(true, false, true, false));  // Alt+Enter
    CHECK(win::is_window_key(false, true, true, false));  // Alt+F4
    CHECK_FALSE(win::is_window_key(true, false, false, false)); // Enter
    CHECK_FALSE(win::is_window_key(false, true, false, false)); // F4
    CHECK_FALSE(win::is_window_key(false, false, true, false)); // Alt + another key
    CHECK_FALSE(win::is_window_key(true, false, true, true));   // AltGr+Enter
}
