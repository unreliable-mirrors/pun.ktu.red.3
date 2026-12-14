// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SLICES in SHAPE (issue #185, ADR 0209, 0212, 0214), the plain part: PLAY
// KEYS / SLICES after Sound (hidden for an oscillator), SLICES' controls in
// the places of the root's, the loop's and the readouts (SENS, PARTS or GRID
// by MODE) with 1280 still two pages; PLAY, CHOKE and ONE-SHOT edit the
// sound shown; the markers moved, added and deleted through tidy_slices; the
// key names; the tabs, the hits and the drag off the wave; the slice
// playing; GRID's tempo (0212) and the detector off the message thread;
// UNDO; learn names, words and the free knob; the "slices" demo.

#include <pun/engine/slice_detect.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/slice_edit.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <string>
#include <tuple>
#include <vector>

using Catch::Approx;
using pun::engine::PlayMode;
using pun::engine::Sample;
using pun::engine::SamplerZone;
using pun::engine::SliceMode;
using pun::engine::SoundSlot;
using pun::ui::EnvView;
using pun::ui::ShapeCtl;
using pun::ui::ShapeSoundView;

namespace {

constexpr double rate = 48000.0;

// 8 s at 48 kHz, S = 0.5 s, E = 7.5 s (SPEED 1).
SamplerZone slice_zone()
{
    std::vector<float> v(384000);
    for (std::size_t k = 0; k < v.size(); ++k) {
        v[k] = static_cast<float>(0.5 * std::sin(2.0 * 3.14159265358979 * 110.0 * static_cast<double>(k) / rate));
    }
    SamplerZone z;
    z.source = Sample::make_mono(rate, v);
    z.sample = z.source;
    z.shape.start = 24000;
    z.shape.end = 360000;
    return z;
}

std::size_t i(ShapeCtl c)
{
    return static_cast<std::size_t>(c);
}

const pun::ui::ShapeCtlState& at(const pun::ui::ShapeCtlStates& s, ShapeCtl c)
{
    return s[i(c)];
}

constexpr std::array slice_ctls{ShapeCtl::slice_to_clip,  ShapeCtl::slice_undo, ShapeCtl::slice_mode,
                                ShapeCtl::slice_sens,  ShapeCtl::slice_parts, ShapeCtl::slice_grid,
                                ShapeCtl::slice_run,   ShapeCtl::slice_choke, ShapeCtl::slice_one_shot};
constexpr std::array freed{ShapeCtl::time_readout, ShapeCtl::root_down, ShapeCtl::root_up, ShapeCtl::root_fine,
                           ShapeCtl::set_root,     ShapeCtl::loop_on,   ShapeCtl::crossfade};

ShapeSoundView slices_view(SliceMode mode = SliceMode::transients)
{
    ShapeSoundView v;
    v.slices = true;
    v.slice_mode = mode;
    return v;
}

} // namespace

TEST_CASE("slices shape: PLAY after Sound, SLICES' controls in the places of the root, the loop and the readouts",
          "[ui][shape][slices]")
{
    CHECK(pun::ui::shape_ctl_choices(ShapeCtl::play) == std::vector<std::string>{"KEYS", "SLICES"});
    CHECK(pun::ui::shape_ctl_choices(ShapeCtl::slice_mode) ==
          std::vector<std::string>{"TRANSIENTS", "EQUAL", "GRID"});
    CHECK(pun::ui::shape_ctl_choices(ShapeCtl::slice_parts) == std::vector<std::string>{"4", "8", "16", "32"});
    CHECK(pun::ui::shape_ctl_choices(ShapeCtl::slice_grid) == std::vector<std::string>{"1/4", "1/8", "1/16"});

    // The view of a zone: SLICES for a sample in SLICES, not an oscillator.
    auto z = slice_zone();
    CHECK_FALSE(pun::ui::shape_sound_view(z, SoundSlot::a).slices);
    z.slices.play = PlayMode::slices;
    CHECK(pun::ui::shape_sound_view(z, SoundSlot::a).slices);
    CHECK(pun::ui::shape_sound_view(z, SoundSlot::a, SliceMode::grid).slice_mode == SliceMode::grid);
    CHECK_FALSE(pun::ui::shape_sound_view(pun::ui::with_osc(z, SoundSlot::a), SoundSlot::a).slices);

    // PLAY: shown for a sample in both modes, hidden for an oscillator.
    CHECK(pun::ui::shape_ctl_in_view(ShapeCtl::play, EnvView::amp));
    CHECK(pun::ui::shape_ctl_in_view(ShapeCtl::play, EnvView::amp, slices_view()));
    CHECK_FALSE(pun::ui::shape_ctl_in_view(ShapeCtl::play, EnvView::amp, ShapeSoundView{true}));
    for (const auto c : slice_ctls) {
        CHECK_FALSE(pun::ui::shape_ctl_in_view(c, EnvView::amp));
        CHECK_FALSE(pun::ui::shape_ctl_in_view(c, EnvView::amp, ShapeSoundView{true}));
    }
    // SENS, PARTS or GRID by MODE.
    for (const auto& [mode, shown] : {std::pair{SliceMode::transients, ShapeCtl::slice_sens},
                                     std::pair{SliceMode::equal, ShapeCtl::slice_parts},
                                     std::pair{SliceMode::grid, ShapeCtl::slice_grid}}) {
        for (const auto c : {ShapeCtl::slice_sens, ShapeCtl::slice_parts, ShapeCtl::slice_grid}) {
            CHECK(pun::ui::shape_ctl_in_view(c, EnvView::amp, slices_view(mode)) == (c == shown));
        }
    }

    for (const auto& [w, h, b] : {std::tuple{960, 372, false}, std::tuple{960, 372, true}, std::tuple{1440, 652, true}}) {
        INFO("width " << w << (b ? " with B" : ""));
        const auto area = pun::ui::layout_shape(w, h, b).controls;
        const auto keys = pun::ui::layout_shape_controls(area, 0);
        const auto sl = pun::ui::layout_shape_controls(area, 0, EnvView::amp, slices_view());
        const auto eq = pun::ui::layout_shape_controls(area, 0, EnvView::amp, slices_view(SliceMode::equal));
        const auto gr = pun::ui::layout_shape_controls(area, 0, EnvView::amp, slices_view(SliceMode::grid));
        CHECK(sl.pages == keys.pages);
        const auto r = [&](const pun::ui::ShapeControlsLayout& l, ShapeCtl c) { return l.rects[i(c)]; };
        // PLAY right after Sound, on the first row, in both views.
        CHECK(keys.shown[i(ShapeCtl::play)]);
        CHECK(sl.shown[i(ShapeCtl::play)]);
        CHECK(r(keys, ShapeCtl::play).x == r(keys, ShapeCtl::sound).right() + pun::ui::shape_ctl::item_gap);
        CHECK(r(keys, ShapeCtl::play).y == r(keys, ShapeCtl::sound).y);
        CHECK(r(keys, ShapeCtl::time_mode).x == r(keys, ShapeCtl::play).right() + pun::ui::shape_ctl::item_gap);
        for (const auto c : slice_ctls) {
            CHECK_FALSE(keys.shown[i(c)]);
        }
        for (const auto c : freed) {
            CHECK(keys.shown[i(c)]);
            CHECK_FALSE(sl.shown[i(c)]);
        }
        // The places.
        const auto down = r(keys, ShapeCtl::root_down);
        const auto up = r(keys, ShapeCtl::root_up);
        CHECK(r(sl, ShapeCtl::slice_mode) == pun::ui::Rect{down.x, down.y, up.right() - down.x, down.h});
        CHECK(r(sl, ShapeCtl::slice_sens) == r(keys, ShapeCtl::root_fine));
        CHECK(r(eq, ShapeCtl::slice_parts) == r(keys, ShapeCtl::root_fine));
        CHECK(r(gr, ShapeCtl::slice_grid) == r(keys, ShapeCtl::root_fine));
        CHECK(r(sl, ShapeCtl::slice_run) == r(keys, ShapeCtl::set_root));
        CHECK(r(sl, ShapeCtl::slice_choke) == r(keys, ShapeCtl::loop_on));
        CHECK(r(sl, ShapeCtl::slice_one_shot) == r(keys, ShapeCtl::crossfade));
        const auto readout = r(keys, ShapeCtl::time_readout);
        const auto info = r(sl, ShapeCtl::slice_to_clip);
        const auto undo = r(sl, ShapeCtl::slice_undo);
        CHECK(info.x == readout.x);
        CHECK(undo.right() == readout.right());
        CHECK(info.right() + pun::ui::shape_ctl::item_gap == undo.x);
        CHECK(undo.w >= 44);
        for (const auto c : slice_ctls) {
            const bool by_mode = c == ShapeCtl::slice_parts || c == ShapeCtl::slice_grid;
            CHECK(sl.shown[i(c)] == !by_mode);
        }
        // Every other control stays where it is.
        for (std::size_t k = 0; k < pun::ui::shape_ctl_count; ++k) {
            const auto ctl = static_cast<ShapeCtl>(k);
            if (pun::ui::shape_ctl_in_view(ctl, EnvView::amp) &&
                pun::ui::shape_ctl_in_view(ctl, EnvView::amp, slices_view())) {
                CHECK(keys.rects[k] == sl.rects[k]);
                CHECK(keys.shown[k] == sl.shown[k]);
            }
        }
    }
    // 1280: the first row is full (878 of 878) and 1280 keeps two rows a
    // page (three pages: the third the pitch envelope's, issue #334).
    {
        const auto area = pun::ui::layout_shape(960, 372, false).controls;
        const auto l = pun::ui::layout_shape_controls(area, 0);
        CHECK(l.pages == 3);
        CHECK(l.rows == 2);
        const int edge = area.right() - pun::ui::shape_ctl::page_w - pun::ui::shape_ctl::item_gap;
        CHECK(l.rects[i(ShapeCtl::crossfade)].right() == edge);
        CHECK(l.rects[i(ShapeCtl::crossfade)].y == l.rects[i(ShapeCtl::sound)].y);
        CHECK(pun::ui::shape_control_rows(edge - area.x) == 5); // issue #334: the pitch envelope's
    }
}

TEST_CASE("slices shape: PLAY, CHOKE and ONE-SHOT edit the sound shown; the loop off and the root ignored in SLICES",
          "[ui][shape][slices]")
{
    pun::ui::ShapeCtlContext c;
    auto z = slice_zone();
    z.loop.on = true;
    z.loop.start = 200000;
    z.loop.end = 300000;
    {
        const auto s = pun::ui::shape_ctl_states(z, {}, c);
        CHECK(at(s, ShapeCtl::play).index == 0);
        CHECK(at(s, ShapeCtl::slice_to_clip).reason == "NO SLICES");
        CHECK(at(s, ShapeCtl::slice_undo).reason == "NO EDIT");
        CHECK(at(s, ShapeCtl::slice_run).text == "SLICE");
    }
    // Into SLICES: one slice, S..E on C3.
    auto sl = pun::ui::set_shape_choice(z, ShapeCtl::play, 1, c);
    CHECK(sl.slices.play == PlayMode::slices);
    REQUIRE(sl.slices.count == 1);
    CHECK(sl.slices.starts[0] == 24000);
    CHECK(sl.b.slices.count == 0);
    {
        const auto s = pun::ui::shape_ctl_states(sl, {}, c);
        CHECK(at(s, ShapeCtl::play).index == 1);
        CHECK(at(s, ShapeCtl::slice_to_clip).text == "TO CLIP");
        CHECK(at(s, ShapeCtl::slice_to_clip).reason.empty());
    }
    // The loop is off in SLICES (its points stay); the root is ignored.
    const auto shown = pun::ui::shape_sound(sl, SoundSlot::a);
    CHECK(shown.slicing);
    CHECK_FALSE(shown.loop_on);
    CHECK(sl.loop.on);
    CHECK(pun::ui::shape_sound(z, SoundSlot::a).loop_on);
    CHECK(pun::ui::tempo_from_loop(sl, SoundSlot::a, 4)->loop == false);
    CHECK(pun::ui::heard_region_seconds(sl, SoundSlot::a) == Approx(7.0));
    CHECK(pun::ui::shape_root_text(sl, {}, SoundSlot::a) == "SLICES  1 SLICE  C3");
    // Back to KEYS: the markers kept.
    const auto back = pun::ui::set_shape_choice(sl, ShapeCtl::play, 0, c);
    CHECK(back.slices.play == PlayMode::keys);
    CHECK(back.slices.count == 1);
    CHECK(pun::ui::shape_sound(back, SoundSlot::a).loop_on);

    // CHOKE and ONE-SHOT.
    auto ch = pun::ui::set_shape_on(sl, ShapeCtl::slice_choke, true, c);
    CHECK(ch.slices.choke);
    ch = pun::ui::set_shape_on(ch, ShapeCtl::slice_one_shot, true, c);
    CHECK(ch.slices.one_shot);
    {
        const auto s = pun::ui::shape_ctl_states(ch, {}, c);
        CHECK(at(s, ShapeCtl::slice_choke).on);
        CHECK(at(s, ShapeCtl::slice_one_shot).on);
    }

    // B, when it is shown: B's slices only.
    auto ab = z;
    ab.b.source = z.source;
    ab.b.sample = z.source;
    ab.b.shape.start = 48000;
    ab.b.shape.end = 300000;
    c.target = SoundSlot::b;
    const auto bs = pun::ui::set_shape_choice(ab, ShapeCtl::play, 1, c);
    CHECK(bs.b.slices.play == PlayMode::slices);
    REQUIRE(bs.b.slices.count == 1);
    CHECK(bs.b.slices.starts[0] == 48000);
    CHECK(bs.slices.play == PlayMode::keys);
    CHECK(pun::ui::set_shape_on(bs, ShapeCtl::slice_choke, true, c).b.slices.choke);
    CHECK_FALSE(pun::ui::set_shape_on(bs, ShapeCtl::slice_choke, true, c).slices.choke);

    // An oscillator: PLAY changes nothing.
    c.target = SoundSlot::a;
    const auto osc = pun::ui::with_osc(z, SoundSlot::a);
    CHECK(pun::ui::set_shape_choice(osc, ShapeCtl::play, 1, c).slices.play == PlayMode::keys);
    CHECK(pun::ui::set_shape_on(osc, ShapeCtl::slice_choke, true, c).slices.choke == false);
    // No sound: unavailable.
    CHECK(at(pun::ui::shape_ctl_states(SamplerZone{}, {}, c), ShapeCtl::play).reason == "NO SOUND");
    CHECK(at(pun::ui::shape_ctl_states(SamplerZone{}, {}, c), ShapeCtl::slice_run).reason == "NO SOUND");

    // The detection's settings and state are the context's (the view's).
    c.slice.mode = SliceMode::grid;
    c.slice.sensitivity = 0.7;
    c.slice.equal_parts = 8;
    c.slice.grid = pun::engine::SliceGrid::eighth;
    c.slice_busy = true;
    c.slice_undo = true;
    const auto s = pun::ui::shape_ctl_states(sl, {}, c);
    CHECK(at(s, ShapeCtl::slice_mode).index == 2);
    CHECK(at(s, ShapeCtl::slice_sens).value == Approx(70.0f));
    CHECK(at(s, ShapeCtl::slice_parts).index == 1);
    CHECK(at(s, ShapeCtl::slice_grid).index == 1);
    CHECK(at(s, ShapeCtl::slice_run).text == "SLICING");
    CHECK(at(s, ShapeCtl::slice_run).active);
    CHECK(at(s, ShapeCtl::slice_to_clip).reason == "SLICING");
    CHECK(at(s, ShapeCtl::slice_undo).reason.empty());
    CHECK(pun::ui::shape_ctl_value_spec(ShapeCtl::slice_sens).max == 100.0f);
    CHECK(pun::ui::shape_ctl_value_spec(ShapeCtl::slice_sens).def == 50.0f);
}

TEST_CASE("slices shape: markers moved, added and deleted through tidy_slices; S or E moved re-tidies them",
          "[ui][shape][slices]")
{
    auto z = pun::ui::with_play(slice_zone(), SoundSlot::a, PlayMode::slices);
    const std::vector<std::int64_t> base{24000, 72000, 120000, 168000};
    z = pun::ui::with_markers(z, SoundSlot::a, base);
    const auto s = pun::ui::shape_sound(z, SoundSlot::a);
    REQUIRE(s.markers == base);

    // Moved: tidied (sorted), so crossing a neighbour keeps both.
    CHECK(pun::ui::moved_marker(s, base, 1, 130000.0) == std::vector<std::int64_t>{24000, 120000, 130000, 168000});
    CHECK(pun::ui::moved_marker(s, base, 2, 99999.6) == std::vector<std::int64_t>{24000, 72000, 100000, 168000});
    // Within 10 ms (480 frames) of another: dropped by the rule.
    CHECK(pun::ui::moved_marker(s, base, 2, 72100.0) == std::vector<std::int64_t>{24000, 72000, 168000});
    // Kept inside S..E (not dropped past an end, unless within 10 ms of it).
    CHECK(pun::ui::moved_marker(s, base, 3, 1e9) == std::vector<std::int64_t>{24000, 72000, 120000});
    CHECK(pun::ui::moved_marker(s, base, 3, 300000.0).back() == 300000);
    // S doesn't move.
    CHECK(pun::ui::moved_marker(s, base, 0, 50000.0) == base);
    // Deleted.
    CHECK(pun::ui::without_marker(s, base, 2) == std::vector<std::int64_t>{24000, 72000, 168000});
    CHECK(pun::ui::without_marker(s, base, 0) == base);
    // Added; not within 10 ms of another, nor outside S..E.
    CHECK(pun::ui::with_marker(s, base, 200000.4) == std::vector<std::int64_t>{24000, 72000, 120000, 168000, 200000});
    CHECK(pun::ui::with_marker(s, base, 72200.0) == base);
    CHECK(pun::ui::with_marker(s, base, 10000.0) == base);
    CHECK(pun::ui::with_marker(s, base, 400000.0) == base);
    // The cap: 64.
    std::vector<std::int64_t> many{24000};
    for (int k = 1; k < 64; ++k) {
        many.push_back(24000 + k * 4000);
    }
    CHECK(pun::ui::with_marker(s, many, 350000.0).size() == 64);

    // S moved past a marker: the markers re-tidied from the grab's, the
    // first the new S; moved back, they come back.
    auto moved = z;
    moved.shape.start = 100000;
    const auto ms = pun::ui::shape_sound(moved, SoundSlot::a);
    CHECK(pun::ui::retidy_markers(ms, base) == std::vector<std::int64_t>{100000, 120000, 168000});
    moved.shape.start = 10000;
    CHECK(pun::ui::retidy_markers(pun::ui::shape_sound(moved, SoundSlot::a), base) ==
          std::vector<std::int64_t>{10000, 72000, 120000, 168000});
    // E moved before the last.
    moved.shape.start = 24000;
    moved.shape.end = 150000;
    CHECK(pun::ui::retidy_markers(pun::ui::shape_sound(moved, SoundSlot::a), base) ==
          std::vector<std::int64_t>{24000, 72000, 120000});

    // with_markers sets them on the sound given; B's are its own.
    auto ab = z;
    ab.b.source = z.source;
    ab.b.sample = z.source;
    ab = pun::ui::with_markers(ab, SoundSlot::b, std::vector<std::int64_t>{0, 5000});
    CHECK(ab.b.slices.count == 2);
    CHECK(ab.slices.count == 4);
}

TEST_CASE("slices shape: key names from C3, the tabs, the hits, the drag off the wave and the slice playing",
          "[ui][shape][slices]")
{
    CHECK(pun::ui::slice_key_name(0) == "C3");
    CHECK(pun::ui::slice_key_name(1) == "C#3");
    CHECK(pun::ui::slice_key_name(12) == "C4");
    CHECK(pun::ui::slice_key_name(63) == "D#8");
    CHECK(pun::ui::slice_range_text(0).empty());
    CHECK(pun::ui::slice_range_text(1) == "C3");
    CHECK(pun::ui::slice_range_text(8) == "C3 - G3");
    CHECK(pun::ui::slice_range_text(32) == "C3 - G5");

    auto z = pun::ui::with_play(slice_zone(), SoundSlot::a, PlayMode::slices);
    const std::vector<std::int64_t> few{24000, 120000, 240000};
    z = pun::ui::with_markers(z, SoundSlot::a, few);
    auto s = pun::ui::shape_sound(z, SoundSlot::a); // the whole sound in view
    const auto layout = pun::ui::layout_shape(960, 372, false);
    const auto& strip = layout.strips[0];
    const pun::ui::Rect bounds{pun::ui::shape::pad, 0, 960 - 2 * pun::ui::shape::pad, 372};
    const auto x_of = [&](double f) { return static_cast<int>(std::lround(pun::ui::frame_x(strip.wave, s.view, f))); };

    // Far apart: one row of 44 px tabs in the bottom tab row, on the marker.
    REQUIRE(pun::ui::slice_tab_rows(strip, s.view, s.markers) == 1);
    const auto tab = pun::ui::slice_tab_rect(strip, s.view, 120000.0, 1, 1, bounds);
    CHECK(tab.y == strip.bottom_tabs.y);
    CHECK(tab.h == strip.bottom_tabs.h);
    CHECK(tab.w == pun::ui::slice_tab::w);
    CHECK(std::abs(tab.x + tab.w / 2 - x_of(120000.0)) <= 1);
    // Grabbed by its tab or its line; S's tab and the empty wave grab nothing.
    const int tab_y = strip.bottom_tabs.y + strip.bottom_tabs.h / 2;
    const int wave_y = strip.wave.y + strip.wave.h / 2;
    CHECK(pun::ui::hit_slice_marker(strip, s, x_of(120000.0) + 15, tab_y, bounds) == 1);
    CHECK(pun::ui::hit_slice_marker(strip, s, x_of(240000.0), tab_y, bounds) == 2);
    CHECK(pun::ui::hit_slice_marker(strip, s, x_of(24000.0), tab_y, bounds) == -1);
    CHECK(pun::ui::hit_slice_marker(strip, s, x_of(240000.0) + 8, wave_y, bounds) == 2);
    CHECK(pun::ui::hit_slice_marker(strip, s, x_of(240000.0) + 30, wave_y, bounds) == -1);
    CHECK(pun::ui::hit_slice_marker(strip, s, x_of(180000.0), tab_y, bounds) == -1);
    CHECK(pun::ui::hit_slice_marker(strip, s, x_of(120000.0), strip.top_tabs.y + 4, bounds) == -1);
    // Not in SLICES: nothing.
    auto keys = s;
    keys.slicing = false;
    CHECK(pun::ui::hit_slice_marker(strip, keys, x_of(120000.0), tab_y, bounds) == -1);

    // Crowded (32 over the wave): two rows of half tabs, marker i in row i % 2.
    pun::engine::SliceSettings eq;
    eq.mode = SliceMode::equal;
    eq.equal_parts = 32;
    const auto m32 = pun::engine::detect_slices(*s.wave, s.start, s.end, eq);
    REQUIRE(m32.size() == 32);
    s = pun::ui::shape_sound(pun::ui::with_markers(z, SoundSlot::a, m32), SoundSlot::a);
    REQUIRE(pun::ui::slice_tab_rows(strip, s.view, s.markers) == 2);
    const auto t5 = pun::ui::slice_tab_rect(strip, s.view, static_cast<double>(m32[5]), 5, 2, bounds);
    const auto t6 = pun::ui::slice_tab_rect(strip, s.view, static_cast<double>(m32[6]), 6, 2, bounds);
    CHECK(t5.h == strip.bottom_tabs.h / 2);
    CHECK(t5.y == strip.bottom_tabs.y + strip.bottom_tabs.h / 2);
    CHECK(t6.y == strip.bottom_tabs.y);
    CHECK(pun::ui::hit_slice_marker(strip, s, t5.x + t5.w / 2, t5.y + t5.h / 2, bounds) == 5);
    CHECK(pun::ui::hit_slice_marker(strip, s, t6.x + t6.w / 2, t6.y + t6.h / 2, bounds) == 6);

    // Off the wave: up past the wave's top, or down past the tab row.
    CHECK_FALSE(pun::ui::slice_dragged_off(strip, wave_y));
    CHECK_FALSE(pun::ui::slice_dragged_off(strip, tab_y));
    CHECK_FALSE(pun::ui::slice_dragged_off(strip, strip.bottom_tabs.bottom() + 6));
    CHECK(pun::ui::slice_dragged_off(strip, strip.bottom_tabs.bottom() + 20));
    CHECK(pun::ui::slice_dragged_off(strip, strip.wave.y - 20));

    // The slice a key plays, and its span.
    pun::ui::Playhead h;
    h.note = 62;
    CHECK(pun::ui::playing_slice(h, 32) == std::optional<std::size_t>(2));
    h.note = 59;
    CHECK_FALSE(pun::ui::playing_slice(h, 32));
    h.note = 60 + 32;
    CHECK_FALSE(pun::ui::playing_slice(h, 32));
    CHECK(pun::ui::slice_span(s, 2) == std::array<std::int64_t, 2>{m32[2], m32[3]});
    CHECK(pun::ui::slice_span(s, 31) == std::array<std::int64_t, 2>{m32[31], s.end});

    // The readout while one is dragged.
    CHECK(pun::ui::slice_drag_text(s, 2, 48000.0, false, false) == "SLICE 3  D3  00:01.000");
    CHECK(pun::ui::slice_drag_text(s, 2, 48000.0, true, true) == "B SLICE 3  D3  OFF THE WAVE: LET GO TO DELETE");
}

TEST_CASE("slices shape: GRID's tempo by 0212, the detector off the message thread, a stale result left alone",
          "[ui][shape][slices]")
{
    auto z = pun::ui::with_play(slice_zone(), SoundSlot::a, PlayMode::slices);
    // SPEED: the song's tempo and the sound's speed.
    z.shape.speed = 2.0;
    auto st = pun::ui::slice_settings_for(z, SoundSlot::a, {}, 97.0);
    CHECK(st.tempo_bpm == 97.0);
    CHECK(st.speed == Approx(2.0));
    // BARS: the shape's tempo and the readout's speed (the grid divides S..E
    // into its bars exactly).
    z.shape.mode = pun::engine::TimeMode::bars;
    z.shape.tempo_bpm = 120.0;
    z.shape.beats_per_bar = 4;
    z.shape.bars = 2.0;
    st = pun::ui::slice_settings_for(z, SoundSlot::a, {}, 97.0);
    CHECK(st.tempo_bpm == 120.0);
    const auto shown = pun::ui::shape_sound(z, SoundSlot::a);
    CHECK(st.speed == Approx(shown.readout.speed));
    st.mode = SliceMode::grid;
    st.grid = pun::engine::SliceGrid::quarter;
    CHECK(pun::engine::detect_slices(*shown.wave, shown.start, shown.end, st).size() == 8); // 2 bars of 4 beats
    // A sound without a source: speed 1.
    auto plain = z;
    plain.source = nullptr;
    CHECK(pun::ui::slice_settings_for(plain, SoundSlot::a, {}, 97.0).speed == 1.0);
    CHECK(pun::ui::slice_settings_for(plain, SoundSlot::a, {}, 97.0).tempo_bpm == 97.0);

    // The job: the wave and S..E of the sound; none for an oscillator.
    z = pun::ui::with_play(slice_zone(), SoundSlot::a, PlayMode::slices);
    pun::engine::SliceSettings eq;
    eq.mode = SliceMode::equal;
    eq.equal_parts = 8;
    auto job = pun::ui::slice_job_for(z, 3, SoundSlot::a, eq, 120.0);
    REQUIRE(job);
    CHECK(job->track == 3);
    CHECK(job->sound == z.source);
    CHECK(job->start == 24000);
    CHECK(job->end == 360000);
    CHECK_FALSE(pun::ui::slice_job_for(pun::ui::with_osc(z, SoundSlot::a), 0, SoundSlot::a, eq, 120.0));
    CHECK_FALSE(pun::ui::slice_job_for(SamplerZone{}, 0, SoundSlot::a, eq, 120.0));

    pun::ui::SliceDetector detector;
    CHECK_FALSE(detector.busy());
    CHECK_FALSE(detector.poll());
    REQUIRE(detector.start(*job));
    CHECK(detector.busy());
    CHECK_FALSE(detector.start(*job)); // one at a time
    REQUIRE(detector.wait(std::chrono::seconds(10)));
    const auto result = detector.poll();
    REQUIRE(result);
    CHECK_FALSE(detector.busy());
    REQUIRE(result->markers.size() == 8);
    for (std::size_t k = 0; k < 8; ++k) {
        CHECK(result->markers[k] == 24000 + static_cast<std::int64_t>(k) * 42000);
    }
    CHECK(result->markers == pun::engine::detect_slices(*z.source, 24000, 360000, job->settings));
    CHECK(pun::ui::slice_result_fits(*result, z));
    // S moved, or another sound, since: the result doesn't fit.
    auto later = z;
    later.shape.start = 30000;
    CHECK_FALSE(pun::ui::slice_result_fits(*result, later));
    auto other = slice_zone();
    CHECK_FALSE(pun::ui::slice_result_fits(*result, other));
    // TRANSIENTS on a steady tone: S alone.
    pun::engine::SliceSettings tr;
    REQUIRE(detector.start(*pun::ui::slice_job_for(z, 0, SoundSlot::a, tr, 120.0)));
    REQUIRE(detector.wait(std::chrono::seconds(10)));
    CHECK(detector.poll()->markers == std::vector<std::int64_t>{24000});
}

TEST_CASE("slices shape: UNDO keeps the markers before each edit, per track and sound", "[ui][shape][slices]")
{
    pun::ui::SliceHistory h;
    CHECK_FALSE(h.can_undo(0, SoundSlot::a));
    CHECK_FALSE(h.undo(0, SoundSlot::a));
    h.push(0, SoundSlot::a, std::vector<std::int64_t>{0});
    h.push(0, SoundSlot::a, std::vector<std::int64_t>{0, 100});
    h.push(0, SoundSlot::b, std::vector<std::int64_t>{5});
    h.push(2, SoundSlot::a, std::vector<std::int64_t>{7});
    CHECK(h.can_undo(0, SoundSlot::a));
    CHECK(h.can_undo(0, SoundSlot::b));
    CHECK_FALSE(h.can_undo(1, SoundSlot::a));
    // The last of that sound first.
    CHECK(h.undo(0, SoundSlot::a) == std::vector<std::int64_t>{0, 100});
    CHECK(h.undo(0, SoundSlot::a) == std::vector<std::int64_t>{0});
    CHECK_FALSE(h.can_undo(0, SoundSlot::a));
    CHECK(h.undo(0, SoundSlot::b) == std::vector<std::int64_t>{5});
    CHECK(h.size() == 1);
    // At most `capacity` kept, the oldest dropped.
    for (std::size_t k = 0; k < pun::ui::SliceHistory::capacity + 10; ++k) {
        h.push(1, SoundSlot::a, std::vector<std::int64_t>{static_cast<std::int64_t>(k)});
    }
    CHECK(h.size() == pun::ui::SliceHistory::capacity);
    CHECK_FALSE(h.can_undo(2, SoundSlot::a));
    CHECK(h.undo(1, SoundSlot::a) == std::vector<std::int64_t>{static_cast<std::int64_t>(pun::ui::SliceHistory::capacity + 9)});
}

TEST_CASE("slices shape: learn names, words, presses and SENS's value action (a free-knob target); the demo",
          "[ui][shape][slices]")
{
    const std::vector<std::pair<ShapeCtl, std::string>> names{
        {ShapeCtl::play, "shape_play"},           {ShapeCtl::slice_mode, "shape_slice_mode"},
        {ShapeCtl::slice_sens, "shape_slice_sens"}, {ShapeCtl::slice_parts, "shape_slice_parts"},
        {ShapeCtl::slice_grid, "shape_slice_grid"}, {ShapeCtl::slice_run, "shape_slice"},
        {ShapeCtl::slice_undo, "shape_slice_undo"}, {ShapeCtl::slice_choke, "shape_choke"},
        {ShapeCtl::slice_one_shot, "shape_one_shot"}, {ShapeCtl::slice_to_clip, "shape_slice_to_clip"}};
    for (const auto& [c, n] : names) {
        INFO(n);
        CHECK(pun::ui::shape_action_name(c) == n);
        const auto a = pun::ui::parse_shape_action(n);
        REQUIRE(a);
        CHECK(a->ctl == c);
        CHECK(pun::ui::is_shape_value_action(n) == (c == ShapeCtl::slice_sens));
        const auto w = pun::ui::app_action_words(n);
        CHECK(w.known);
    }
    CHECK(pun::ui::app_action_words("shape_slice_sens").text == "SHAPE SLICE SENSITIVITY");
    CHECK(pun::ui::app_action_words("shape_one_shot").text == "SHAPE ONE SHOT");
    CHECK(pun::ui::app_action_words("shape_choke").text == "SHAPE CHOKE");
    // The count is gone (issue #186: TO CLIP in its place): no action.
    CHECK_FALSE(pun::ui::parse_shape_action("shape_slice_info"));

    // The demo: A in SLICES, EQUAL 32, two slices playing (D3, A3).
    const auto d = pun::ui::parse_shape_demo("slices");
    REQUIRE(d);
    CHECK(d->slices);
    const auto z = pun::ui::demo_shape_zone(*d, rate);
    CHECK(z.slices.play == PlayMode::slices);
    CHECK(z.slices.count == 32);
    pun::ui::ViewState state;
    pun::ui::demo_shape_state(state, *d, z, 0, 500.0);
    REQUIRE(state.playheads.count == 2);
    CHECK(state.playheads.shown[0].note == 62);
    CHECK(state.playheads.shown[1].note == 69);
    const auto s = pun::ui::shape_sound(z, SoundSlot::a);
    const auto f = pun::ui::playhead_frame(s, state.playheads.shown[0].position);
    const auto span = pun::ui::slice_span(s, 2);
    CHECK(f >= static_cast<double>(span[0]));
    CHECK(f < static_cast<double>(span[1]));
}
