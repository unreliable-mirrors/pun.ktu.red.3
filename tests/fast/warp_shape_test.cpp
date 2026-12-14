// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// WARP's edit view in SHAPE (issue #191, ADR 0209, 0218), the plain part:
// WARP shown for a sample and available only in BARS with KEEP PITCH, its
// place at the start of 1280's third row and its strip; the beat tabs' texts;
// the warp map and the beat grid through it; a marker dragged to a beat with
// the 1/16 snap and SHIFT, added, deleted, refused (with the reason); the
// tabs and what a press grabs (the loop's L tabs and the slices locked);
// AUTO WARP off the message thread; CLEAR; UNDO; the readout's texts; learn
// names and words; the demo.

#include <pun/engine/warp.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/slice_edit.hpp>
#include <pun/ui/warp_edit.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using Catch::Approx;
using pun::engine::Sample;
using pun::engine::SamplerZone;
using pun::engine::SoundSlot;
using pun::engine::TimeMode;
using pun::engine::WarpMarker;
using pun::engine::WarpRefusal;
using pun::ui::EnvView;
using pun::ui::ShapeCtl;
using pun::ui::ShapeSoundView;

namespace {

constexpr double rate = 48000.0;
constexpr std::int64_t frames = 195840; // 2 bars of eighths at 120 BPM, played 2 % slow (4.08 s)
constexpr std::int64_t eighth = 12240;  // an eighth of it

std::size_t idx(ShapeCtl c)
{
    return static_cast<std::size_t>(c);
}

// The loose loop: a hit on every eighth, after the first 10-30 ms off its
// line, over a quiet tone.
std::shared_ptr<const Sample> loose_loop()
{
    constexpr double offsets_ms[16] = {0.0,   12.0, -18.0, 25.0, -10.0, 30.0, -22.0, 15.0,
                                       -28.0, 20.0, -14.0, 27.0, -11.0, 16.0, -24.0, 19.0};
    std::vector<float> v(static_cast<std::size_t>(frames));
    for (std::size_t k = 0; k < v.size(); ++k) {
        v[k] = static_cast<float>(0.05 * std::sin(2.0 * 3.14159265358979 * 110.0 * static_cast<double>(k) / rate));
    }
    std::uint32_t seed = 7;
    for (int h = 0; h < 16; ++h) {
        const auto at = static_cast<std::size_t>(std::llround(h * 12000.0 * 1.02 + offsets_ms[h] * 48.0));
        for (std::size_t i = 0; i < 1920 && at + i < v.size(); ++i) {
            seed = seed * 1664525u + 1013904223u;
            const float noise = static_cast<float>(seed >> 8) / 8388608.0f - 1.0f;
            v[at + i] += i == 0 ? 0.8f : 0.8f * static_cast<float>(std::exp(-static_cast<double>(i) / 480.0)) * noise;
        }
    }
    return Sample::make_mono(rate, v);
}

// The loop in BARS (2 bars, 8 beats) at 120 BPM, KEEP PITCH as given.
SamplerZone bars_zone(bool keep_pitch = true)
{
    SamplerZone z;
    z.source = loose_loop();
    z.sample = z.source;
    z.shape.mode = TimeMode::bars;
    z.shape.bars = 2.0;
    z.shape.tempo_bpm = 120.0;
    z.shape.beats_per_bar = 4;
    z.shape.keep_pitch = keep_pitch;
    return z;
}

// Three markers on beats 1, 2 and 3, on the eighths' uniform places.
std::vector<WarpMarker> three()
{
    return {{2 * eighth, 1.0}, {4 * eighth, 2.0}, {6 * eighth, 3.0}};
}

} // namespace

TEST_CASE("warp shape: WARP shown for a sample, available only in BARS with KEEP PITCH; its place and its strip",
          "[ui][shape][warp]")
{
    const auto z = bars_zone();
    CHECK(pun::ui::sound_warpable(z, SoundSlot::a));
    CHECK(pun::ui::warp_unavailable(z, SoundSlot::a).empty());
    CHECK(pun::ui::shape_sound_view(z, SoundSlot::a).warp);
    CHECK_FALSE(pun::ui::shape_sound_view(z, SoundSlot::a).warp_edit);
    CHECK(pun::ui::shape_sound_view(z, SoundSlot::a, pun::engine::SliceMode::transients, true).warp_edit);
    auto speed = z;
    speed.shape.mode = TimeMode::speed;
    CHECK(pun::ui::warp_unavailable(speed, SoundSlot::a) == "NOT BARS");
    CHECK_FALSE(pun::ui::shape_sound_view(speed, SoundSlot::a, pun::engine::SliceMode::transients, true).warp_edit);
    CHECK(pun::ui::warp_unavailable(bars_zone(false), SoundSlot::a) == "KEEP OFF");
    CHECK_FALSE(pun::ui::sound_warpable(bars_zone(false), SoundSlot::a));
    CHECK(pun::ui::warp_unavailable(pun::ui::with_osc(z, SoundSlot::a), SoundSlot::a) == "OSC");
    auto no_source = z;
    no_source.source = nullptr;
    CHECK(pun::ui::warp_unavailable(no_source, SoundSlot::a) == "NO SOURCE");
    CHECK(pun::ui::warp_unavailable(SamplerZone{}, SoundSlot::a) == "NO SOUND");

    // Through the states: the reasons, lit while the view is on.
    pun::ui::ShapeCtlContext ctx;
    auto st = pun::ui::shape_ctl_states(z, {}, ctx);
    CHECK(st[idx(ShapeCtl::warp)].text == "EDIT");
    CHECK(st[idx(ShapeCtl::warp)].reason.empty());
    CHECK_FALSE(st[idx(ShapeCtl::warp)].active);
    ctx.warp_edit = true;
    CHECK(pun::ui::shape_ctl_states(z, {}, ctx)[idx(ShapeCtl::warp)].active);
    CHECK(pun::ui::shape_ctl_states(speed, {}, ctx)[idx(ShapeCtl::warp)].reason == "NOT BARS");
    CHECK_FALSE(pun::ui::shape_ctl_states(speed, {}, ctx)[idx(ShapeCtl::warp)].active);
    CHECK(pun::ui::shape_ctl_states(bars_zone(false), {}, ctx)[idx(ShapeCtl::warp_auto)].reason == "KEEP OFF");
    CHECK(pun::ui::shape_ctl_states(SamplerZone{}, {}, ctx)[idx(ShapeCtl::warp)].reason == "NO SOUND");

    // In the views: WARP for a sample (any mode), hidden for an oscillator;
    // its strip only while the view is on.
    ShapeSoundView keys;
    ShapeSoundView warp;
    warp.bars = true;
    warp.warp = true;
    ShapeSoundView edit = warp;
    edit.warp_edit = true;
    ShapeSoundView osc;
    osc.osc = true;
    CHECK(pun::ui::shape_ctl_in_view(ShapeCtl::warp, EnvView::amp, keys));
    CHECK(pun::ui::shape_ctl_in_view(ShapeCtl::warp, EnvView::amp, warp));
    CHECK_FALSE(pun::ui::shape_ctl_in_view(ShapeCtl::warp, EnvView::amp, osc));
    for (const auto c : {ShapeCtl::warp_count, ShapeCtl::warp_sens, ShapeCtl::warp_auto, ShapeCtl::warp_clear,
                         ShapeCtl::warp_undo}) {
        CHECK_FALSE(pun::ui::shape_ctl_in_view(c, EnvView::amp, warp));
        CHECK(pun::ui::shape_ctl_in_view(c, EnvView::fm, edit));
        CHECK(pun::ui::shape_ctl_place_of(c) == ShapeCtl::warp);
    }
    CHECK(pun::ui::shape_ctl_spec(ShapeCtl::warp).width == 44);

    // 1280: three pages (the third the pitch envelope's, issue #334); WARP
    // is in the second page's first row (the tape's), whose controls end
    // inside the row (878 px of 878).
    {
        const auto area = pun::ui::layout_shape(960, 372, false).controls;
        const int row_end = area.right() - pun::ui::shape_ctl::page_w - pun::ui::shape_ctl::item_gap;
        const auto k = pun::ui::layout_shape_controls(area, 1, EnvView::amp, warp);
        REQUIRE(k.pages == 3);
        REQUIRE(k.shown[idx(ShapeCtl::warp)]);
        const auto w = k.rects[idx(ShapeCtl::warp)];
        // Issue #295: CHANNELS starts the row, WARP after it.
        CHECK(k.rects[idx(ShapeCtl::channels)].x == area.x);
        CHECK(w.x == k.rects[idx(ShapeCtl::channels)].right() + pun::ui::shape_ctl::section_gap);
        CHECK(k.rects[idx(ShapeCtl::tape_on)].y == w.y);
        CHECK(k.rects[idx(ShapeCtl::tape_on)].x == w.right() + pun::ui::shape_ctl::section_gap);
        CHECK(k.rects[idx(ShapeCtl::filter_env)].y == w.y);
        CHECK(k.rects[idx(ShapeCtl::filter_env)].right() == row_end);
        CHECK_FALSE(k.shown[idx(ShapeCtl::warp_auto)]);
        CHECK(pun::ui::layout_shape_controls(area, 0, EnvView::amp, warp).pages == 3);
        CHECK_FALSE(pun::ui::layout_shape_controls(area, 0, EnvView::amp, warp).shown[idx(ShapeCtl::warp)]);
        // The view on: the strip to WARP's right, the row's controls there
        // hidden; the first page as it was.
        const auto e = pun::ui::layout_shape_controls(area, 1, EnvView::amp, edit);
        int x = w.right();
        for (const auto c : {ShapeCtl::warp_count, ShapeCtl::warp_sens, ShapeCtl::warp_auto, ShapeCtl::warp_clear,
                             ShapeCtl::warp_undo}) {
            INFO("control " << idx(c));
            CHECK(e.shown[idx(c)]);
            CHECK(e.rects[idx(c)].x == x + pun::ui::shape_ctl::item_gap);
            CHECK(e.rects[idx(c)].y == w.y);
            CHECK(e.rects[idx(c)].w == pun::ui::shape_ctl_spec(c).width);
            CHECK(e.rects[idx(c)].right() <= row_end);
            x = e.rects[idx(c)].right();
        }
        for (const auto c : {ShapeCtl::tape_on, ShapeCtl::tape_length, ShapeCtl::filter_type, ShapeCtl::cutoff,
                             ShapeCtl::filter_env}) {
            CHECK_FALSE(e.shown[idx(c)]);
        }
        CHECK(e.shown[idx(ShapeCtl::warp)]);
        CHECK(e.shown[idx(ShapeCtl::fm_ratio)] == k.shown[idx(ShapeCtl::fm_ratio)]);
        const auto p0 = pun::ui::layout_shape_controls(area, 0, EnvView::amp, warp);
        const auto e0 = pun::ui::layout_shape_controls(area, 0, EnvView::amp, edit);
        for (std::size_t i = 0; i < pun::ui::shape_ctl_count; ++i) {
            CHECK(p0.rects[i] == e0.rects[i]);
            CHECK(p0.shown[i] == e0.shown[i]);
        }
    }
    // 1920 and 1280 with B: WARP on some page, its strip inside its row.
    for (const auto& [w, b] : {std::pair{1600, false}, std::pair{960, true}}) {
        INFO("width " << w << (b ? " with B" : ""));
        const auto area = pun::ui::layout_shape(w, 372, b).controls;
        bool found = false;
        for (int page = 0; page < 8 && !found; ++page) {
            const auto l = pun::ui::layout_shape_controls(area, page, EnvView::amp, edit);
            if (l.page != page) {
                break;
            }
            if (!l.shown[idx(ShapeCtl::warp)]) {
                continue;
            }
            found = true;
            const int row_end = l.pages > 1 ? area.right() - pun::ui::shape_ctl::page_w - pun::ui::shape_ctl::item_gap
                                            : area.right();
            CHECK(l.shown[idx(ShapeCtl::warp_undo)]);
            CHECK(l.rects[idx(ShapeCtl::warp_undo)].right() <= row_end);
            CHECK(l.rects[idx(ShapeCtl::warp_undo)].w == pun::ui::shape_ctl_spec(ShapeCtl::warp_undo).width);
        }
        CHECK(found);
    }
}

TEST_CASE("warp shape: the beat tabs read bar.beat, bar.beat.sixteenth, and ~ off the grid", "[ui][shape][warp]")
{
    CHECK(pun::ui::warp_beat_text(0.0, 4) == "1.1");
    CHECK(pun::ui::warp_beat_text(6.0, 4) == "2.3");
    CHECK(pun::ui::warp_beat_text(6.25, 4) == "2.3.2");
    CHECK(pun::ui::warp_beat_text(15.75, 4) == "4.4.4");
    CHECK(pun::ui::warp_beat_text(6.1, 4) == "~2.3");
    CHECK(pun::ui::warp_beat_text(6.2, 4) == "~2.3.2");
    CHECK(pun::ui::warp_beat_text(3.0, 3) == "2.1"); // 3/4
    CHECK(pun::ui::warp_beat_text(3.0, 0) == "1.4"); // no metre: 4/4
    CHECK(pun::ui::snap_warp_beat(2.3) == 2.25);
    CHECK(pun::ui::snap_warp_beat(2.38) == 2.5);
}

TEST_CASE("warp shape: the warp map through the markers and the beat grid bending through them",
          "[ui][shape][warp]")
{
    auto z = bars_zone();
    auto s = pun::ui::shape_sound(z, SoundSlot::a);
    REQUIRE(s.warpable);
    REQUIRE(pun::ui::warp_beats_of(s) == 8.0);
    // Without markers: uniform from S (0) to E (8 beats).
    CHECK(pun::ui::warp_beat_at(s, {}, 0.0) == 0.0);
    CHECK(pun::ui::warp_beat_at(s, {}, static_cast<double>(frames)) == Approx(8.0));
    CHECK(pun::ui::warp_beat_at(s, {}, frames / 2.0) == Approx(4.0));
    CHECK(pun::ui::warp_frame_at(s, {}, 2.0) == Approx(frames / 4.0));
    // Through a pin: piecewise, and back.
    const std::vector<WarpMarker> pin{{30000, 2.0}};
    CHECK(pun::ui::warp_beat_at(s, pin, 15000.0) == Approx(1.0));
    CHECK(pun::ui::warp_beat_at(s, pin, 30000.0) == Approx(2.0));
    CHECK(pun::ui::warp_frame_at(s, pin, 2.0) == Approx(30000.0));
    CHECK(pun::ui::warp_frame_at(s, pin, 5.0) == Approx(30000.0 + (frames - 30000.0) / 2.0));
    for (const double b : {0.3, 1.7, 2.0, 4.4, 7.9}) {
        CHECK(pun::ui::warp_beat_at(s, pin, pun::ui::warp_frame_at(s, pin, b)) == Approx(b));
    }

    // The grid: 31 lines (S and E left out), every 4th a beat, the 16th a bar.
    const auto view = pun::ui::whole_view(frames);
    auto lines = pun::ui::warp_grid_lines(s, view, 4000.0);
    REQUIRE(lines.size() == 31);
    CHECK(lines[3].level == pun::ui::GridLine::Level::beat);
    CHECK(lines[15].level == pun::ui::GridLine::Level::bar);
    CHECK(lines[0].level == pun::ui::GridLine::Level::sixteenth);
    CHECK(lines[15].frame == Approx(frames / 2.0));
    // Narrow: bars only.
    CHECK(pun::ui::warp_grid_lines(s, view, 20.0).size() == 1);
    // With markers in use: beat 2's line on marker 2's source frame.
    z = pun::ui::with_warp_markers(z, SoundSlot::a, three());
    s = pun::ui::shape_sound(z, SoundSlot::a);
    REQUIRE(s.readout.warp.count == 3);
    lines = pun::ui::warp_grid_lines(s, view, 4000.0);
    REQUIRE(lines.size() == 31);
    CHECK(lines[7].frame == Approx(4.0 * eighth));
    CHECK(lines[3].frame == Approx(2.0 * eighth));
    // Tape-style BARS has its beats too; outside BARS there are none.
    CHECK(pun::ui::warp_grid_lines(pun::ui::shape_sound(bars_zone(false), SoundSlot::a), view, 4000.0).size() == 31);
    auto sp = bars_zone();
    sp.shape.mode = TimeMode::speed;
    CHECK(pun::ui::warp_grid_lines(pun::ui::shape_sound(sp, SoundSlot::a), view, 4000.0).empty());
}

TEST_CASE("warp shape: a marker dragged lands on a beat snapped to 1/16, SHIFT free; refused crossing a neighbour",
          "[ui][shape][warp]")
{
    const auto z = pun::ui::with_warp_markers(bars_zone(), SoundSlot::a, three());
    const auto s = pun::ui::shape_sound(z, SoundSlot::a);
    const auto base = s.warp;
    REQUIRE(base.size() == 3);
    // Between markers 1 and 3 (the map of the others) a beat is 24480 frames.
    const double grab = 4.0 * eighth;
    const double to = grab + 0.3 * 24480.0;
    CHECK(pun::ui::warp_drag_beat(s, base, 1, grab, to, false) == 2.25);
    CHECK(pun::ui::warp_drag_beat(s, base, 1, grab, to, true) == Approx(2.3));
    CHECK(pun::ui::warp_drag_beat(s, base, 1, grab, grab, false) == 2.0); // a press alone: where it was
    auto e = pun::ui::moved_warp(s, base, 1, 2.25);
    REQUIRE(e.ok());
    CHECK(e.markers[1].beat == 2.25);
    CHECK(e.markers[1].source == base[1].source); // the source stays
    CHECK(e.markers[0] == base[0]);
    CHECK(e.markers[2] == base[2]);
    // Past marker 3 (beat 3.25 > 3 from an earlier frame): out of order, not made.
    const double past = grab + 1.2 * 24480.0;
    CHECK(pun::ui::warp_drag_beat(s, base, 1, grab, past, false) == 3.25);
    e = pun::ui::moved_warp(s, base, 1, 3.25);
    CHECK(e.refused == WarpRefusal::not_increasing);
    CHECK(e.markers == base);
    // Too close to marker 1 in beats: its piece would play faster than 8x.
    CHECK(pun::ui::moved_warp(s, base, 1, 1.05).refused == WarpRefusal::too_steep);
    // Past the bars.
    CHECK(pun::ui::moved_warp(s, base, 2, 8.25).refused == WarpRefusal::outside_bars);
    // The readout while held, refused, and off the wave.
    CHECK(pun::ui::warp_drag_text(s, 1, 2.25, WarpRefusal::none, false, false) == "WARP 2  BEAT 1.3.2  FROM 00:01.020");
    CHECK(pun::ui::warp_drag_text(s, 1, 3.25, WarpRefusal::not_increasing, false, false) ==
          "WARP 2  1.4.2  REFUSED: OUT OF ORDER");
    CHECK(pun::ui::warp_drag_text(s, 1, 2.0, WarpRefusal::none, true, true) == "B WARP 2  OFF THE WAVE: LET GO TO DELETE");
    CHECK(pun::ui::warp_refused_text(WarpRefusal::too_steep) == "WARP MARKER REFUSED: TOO STEEP");
}

TEST_CASE("warp shape: a double-tap adds a marker on the nearest 1/16; drag off deletes one; CLEAR; refused adds",
          "[ui][shape][warp]")
{
    const auto z = pun::ui::with_warp_markers(bars_zone(), SoundSlot::a, three());
    const auto s = pun::ui::shape_sound(z, SoundSlot::a);
    const auto base = s.warp;
    // Between markers 1 and 2: beat 1.5 there.
    auto e = pun::ui::with_warp(s, base, 3.0 * eighth + 700.0, false);
    REQUIRE(e.ok());
    REQUIRE(e.markers.size() == 4);
    CHECK(e.index == 1);
    CHECK(e.markers[1].source == 3 * eighth + 700);
    CHECK(e.markers[1].beat == 1.5);
    // SHIFT: free.
    e = pun::ui::with_warp(s, base, 3.0 * eighth + 700.0, true);
    REQUIRE(e.ok());
    CHECK(e.markers[1].beat == Approx(1.5 + 700.0 / 24480.0));
    // Snapped onto marker 1's beat: out of order, not added.
    e = pun::ui::with_warp(s, base, 2.0 * eighth + 500.0, false);
    CHECK(e.refused == WarpRefusal::not_increasing);
    CHECK(e.markers == base);
    // Outside S..E.
    CHECK(pun::ui::with_warp(s, base, -10.0, false).refused == WarpRefusal::outside_trim);
    CHECK(pun::ui::with_warp(s, base, static_cast<double>(frames), false).refused == WarpRefusal::outside_trim);
    // Without markers: the uniform grid's 1/16.
    e = pun::ui::with_warp(s, {}, 2.0 * eighth + 900.0, false);
    REQUIRE(e.ok());
    CHECK(e.markers == std::vector<WarpMarker>{{2 * eighth + 900, 1.0}});

    // Off the wave: deleted.
    const auto layout = pun::ui::layout_shape(960, 372, false);
    const auto& strip = layout.strips[0];
    CHECK(pun::ui::warp_dragged_off(strip, strip.wave.y - 20.0));
    CHECK(pun::ui::warp_dragged_off(strip, strip.bottom_tabs.bottom() + 20.0));
    CHECK_FALSE(pun::ui::warp_dragged_off(strip, strip.wave.y + 4.0));
    CHECK_FALSE(pun::ui::warp_dragged_off(strip, strip.bottom_tabs.y + 4.0));
    const auto two = pun::ui::without_warp(base, 1);
    CHECK(two == std::vector<WarpMarker>{base[0], base[2]});

    // In the zone, A's and B's; sorted; CLEAR is none. Not for an oscillator.
    auto ab = z;
    ab.b.source = loose_loop();
    ab.b.sample = ab.b.source;
    ab.b.shape = ab.shape;
    ab.b.shape.warp = {};
    const std::vector<WarpMarker> unsorted{base[2], base[0]};
    ab = pun::ui::with_warp_markers(ab, SoundSlot::b, unsorted);
    CHECK(pun::ui::warp_of(ab, SoundSlot::b) == std::vector<WarpMarker>{base[0], base[2]});
    CHECK(pun::ui::warp_of(ab, SoundSlot::a) == base);
    CHECK(pun::ui::warp_of(pun::ui::with_warp_markers(ab, SoundSlot::a, {}), SoundSlot::a).empty());
    const auto o = pun::ui::with_osc(z, SoundSlot::a);
    CHECK(pun::ui::warp_of(pun::ui::with_warp_markers(o, SoundSlot::a, base), SoundSlot::a).empty());

    // CLEAR's and UNDO's states; the count.
    pun::ui::ShapeCtlContext ctx;
    ctx.warp_edit = true;
    auto st = pun::ui::shape_ctl_states(bars_zone(), {}, ctx);
    CHECK(st[idx(ShapeCtl::warp_clear)].reason == "NO MARKERS");
    CHECK(st[idx(ShapeCtl::warp_undo)].reason == "NO EDIT");
    CHECK(st[idx(ShapeCtl::warp_count)].text == "NO MARKERS\nDOUBLE-TAP ADDS");
    st = pun::ui::shape_ctl_states(z, {}, ctx);
    CHECK(st[idx(ShapeCtl::warp_clear)].reason.empty());
    CHECK(st[idx(ShapeCtl::warp_clear)].text == "CLEAR");
    CHECK(st[idx(ShapeCtl::warp_count)].text == "3 MARKERS\nALL IN USE");
    ctx.warp_undo = true;
    CHECK(pun::ui::shape_ctl_states(z, {}, ctx)[idx(ShapeCtl::warp_undo)].reason.empty());
}

TEST_CASE("warp shape: the beat tabs, what a press grabs, and the loop and slices locked in the WARP view",
          "[ui][shape][warp]")
{
    auto z = pun::ui::with_warp_markers(bars_zone(), SoundSlot::a, three());
    z.loop.on = true;
    z.loop.start = 8 * eighth;
    z.loop.end = 12 * eighth;
    const auto layout = pun::ui::layout_shape(960, 372, false);
    const auto& strip = layout.strips[0];
    const pun::ui::Rect bounds{pun::ui::shape::pad, 0, 960 - 2 * pun::ui::shape::pad, 372};
    auto s = pun::ui::shape_sound(z, SoundSlot::a);
    const auto view = pun::ui::view_of(s);
    REQUIRE(pun::ui::warp_tab_rows(strip, view, s.warp) == 1);
    const auto x_of = [&](double f) { return static_cast<int>(std::lround(pun::ui::frame_x(strip.wave, view, f))); };
    const int tab_y = strip.bottom_tabs.y + strip.bottom_tabs.h / 2;
    const auto r = pun::ui::warp_tab_rect(strip, view, static_cast<double>(s.warp[1].source), 1, 1, bounds);
    CHECK(r.w == pun::ui::warp_tab::w);
    CHECK(r.h == strip.bottom_tabs.h);
    CHECK(r.y == strip.bottom_tabs.y);

    // Not in the WARP view: nothing grabbed; the L tab is.
    CHECK(pun::ui::hit_warp_marker(strip, s, x_of(static_cast<double>(s.warp[1].source)), tab_y, bounds) == -1);
    std::array<pun::ui::ShapeSound, 2> sounds{s, {}};
    const int lx = x_of(static_cast<double>(z.loop.start));
    CHECK(pun::ui::hit_handle(layout, sounds, z.amp, lx, tab_y, bounds).handle == pun::ui::Handle::loop_start);
    // In it: the tab and the line grab the marker; the L tab doesn't.
    s.warp_edit = true;
    CHECK(pun::ui::hit_warp_marker(strip, s, x_of(static_cast<double>(s.warp[1].source)), tab_y, bounds) == 1);
    CHECK(pun::ui::hit_warp_marker(strip, s, x_of(static_cast<double>(s.warp[2].source)) + 6,
                                   strip.wave.y + strip.wave.h / 2, bounds) == 2);
    CHECK(pun::ui::hit_warp_marker(strip, s, x_of(static_cast<double>(s.warp[2].source)) + 40,
                                   strip.wave.y + strip.wave.h / 2, bounds) == -1);
    sounds[0] = s;
    CHECK(pun::ui::hit_handle(layout, sounds, z.amp, lx, tab_y, bounds).handle == pun::ui::Handle::none);
    // S and E stay grabbed.
    CHECK(pun::ui::hit_handle(layout, sounds, z.amp, x_of(0.0) + 4, strip.top_tabs.y + 10, bounds).handle ==
          pun::ui::Handle::start);
    // Crowded: two rows of half tabs.
    std::vector<WarpMarker> many;
    for (int j = 1; j <= 32; ++j) {
        many.push_back({static_cast<std::int64_t>(j) * (frames / 33), j * 0.25});
    }
    CHECK(pun::ui::warp_tab_rows(strip, view, many) == 2);
    CHECK(pun::ui::warp_tab_rect(strip, view, 6000.0, 1, 2, bounds).y == strip.bottom_tabs.y + strip.bottom_tabs.h / 2);

    // A sound in SLICES: its markers aren't grabbed in the WARP view.
    auto sl = z;
    sl.slices.play = pun::engine::PlayMode::slices;
    const std::vector<std::int64_t> cuts{0, 4 * eighth, 8 * eighth};
    sl.slices.set_markers(cuts);
    auto ss = pun::ui::shape_sound(sl, SoundSlot::a);
    const int cx = x_of(static_cast<double>(cuts[1]));
    CHECK(pun::ui::hit_slice_marker(strip, ss, cx, strip.wave.y + 10, bounds) == 1);
    ss.warp_edit = true;
    CHECK(pun::ui::hit_slice_marker(strip, ss, cx, strip.wave.y + 10, bounds) == -1);

    // The readout says so; markers not in use are counted.
    CHECK(pun::ui::warp_idle_text(s, false) ==
          "WARP  3 MARKERS  \xc2\xb7  LOOP AND SLICE MARKERS LOCKED IN WARP");
    auto with_unused = s;
    with_unused.warp.push_back({frames + 10, 7.0}); // past E
    CHECK(pun::ui::warp_idle_text(with_unused, true) ==
          "B WARP  4 MARKERS, 1 UNUSED  \xc2\xb7  LOOP AND SLICE MARKERS LOCKED IN WARP");
    CHECK(pun::ui::warp_count_text(with_unused, false) == "4 MARKERS\n1 UNUSED");
    const auto refused = pun::ui::warp_refusals(with_unused, with_unused.warp);
    CHECK(refused[3] == WarpRefusal::outside_trim);
    CHECK(refused[0] == WarpRefusal::none);
    s.warp.clear();
    CHECK(pun::ui::warp_idle_text(s, false) == "WARP  NO MARKERS: DOUBLE-TAP TO ADD, OR AUTO WARP");
}

TEST_CASE("warp shape: AUTO WARP runs off the message thread and gives the engine's markers; a stale result",
          "[ui][shape][warp]")
{
    const auto z = bars_zone();
    CHECK_FALSE(pun::ui::warp_job_for(bars_zone(false), 0, SoundSlot::a, 0.5));
    auto job = pun::ui::warp_job_for(z, 3, SoundSlot::a, 0.7);
    REQUIRE(job);
    CHECK(job->track == 3);
    CHECK(job->settings.sensitivity == 0.7);
    CHECK(job->source == z.source);
    job = pun::ui::warp_job_for(z, 3, SoundSlot::a, 0.5);
    REQUIRE(job);

    pun::ui::WarpDetector detector;
    REQUIRE(detector.start(*job));
    CHECK(detector.busy());
    CHECK_FALSE(detector.start(*job)); // one at a time
    REQUIRE(detector.wait(std::chrono::seconds(20)));
    const auto result = detector.poll();
    REQUIRE(result);
    CHECK_FALSE(detector.busy());
    CHECK(result->ms >= 0.0);
    const auto direct = pun::engine::auto_warp(*z.source, z.shape, {0.5});
    CHECK(result->result.markers == direct.markers);
    CHECK(result->result.markers.size() == 15);
    CHECK(pun::ui::warp_kept(pun::ui::shape_sound(z, SoundSlot::a), result->result.markers).size() == 15);
    CHECK(pun::ui::auto_warp_text(result->result) ==
          "AUTO WARP: 15 MARKERS \xc2\xb7 " + std::to_string(result->result.hits) + " HITS" +
              (result->result.dropped > 0 ? ", " + std::to_string(result->result.dropped) + " DROPPED" : ""));
    CHECK(pun::ui::auto_warp_text({}) == "AUTO WARP: NO HITS");

    // It fits the zone as it was; not after S moved, the bars changed or KEEP
    // PITCH went off.
    CHECK(pun::ui::warp_result_fits(*result, z));
    auto moved = z;
    moved.shape.start = 100;
    CHECK_FALSE(pun::ui::warp_result_fits(*result, moved));
    auto longer = z;
    longer.shape.bars = 4.0;
    CHECK_FALSE(pun::ui::warp_result_fits(*result, longer));
    CHECK_FALSE(pun::ui::warp_result_fits(*result, bars_zone(false)));
    // Markers already there don't change what it fits.
    CHECK(pun::ui::warp_result_fits(*result, pun::ui::with_warp_markers(z, SoundSlot::a, three())));

    // The tap while it runs: WARPING, lit; the count says so.
    pun::ui::ShapeCtlContext ctx;
    ctx.warp_edit = true;
    ctx.warp_busy = true;
    const auto st = pun::ui::shape_ctl_states(z, {}, ctx);
    CHECK(st[idx(ShapeCtl::warp_auto)].text == "WARPING");
    CHECK(st[idx(ShapeCtl::warp_auto)].active);
    CHECK(st[idx(ShapeCtl::warp_count)].text == "AUTO WARP\xe2\x80\xa6\nNO MARKERS");
    ctx.warp_busy = false;
    ctx.warp_sens = 0.3;
    CHECK(pun::ui::shape_ctl_states(z, {}, ctx)[idx(ShapeCtl::warp_auto)].text == "AUTO WARP");
    CHECK(pun::ui::shape_ctl_states(z, {}, ctx)[idx(ShapeCtl::warp_sens)].value == Approx(30.0f));
}

TEST_CASE("warp shape: UNDO puts back each sound's markers before its last edit", "[ui][shape][warp]")
{
    pun::ui::WarpHistory h;
    const auto a = three();
    CHECK_FALSE(h.can_undo(0, SoundSlot::a));
    h.push(0, SoundSlot::a, {});
    h.push(0, SoundSlot::a, a);
    h.push(0, SoundSlot::b, std::vector<WarpMarker>{a[0]});
    h.push(1, SoundSlot::a, std::vector<WarpMarker>{a[1]});
    CHECK(h.can_undo(0, SoundSlot::a));
    CHECK(h.size() == 4);
    CHECK(h.undo(0, SoundSlot::a) == a);
    CHECK(h.undo(0, SoundSlot::a) == std::vector<WarpMarker>{});
    CHECK_FALSE(h.undo(0, SoundSlot::a));
    CHECK(h.undo(0, SoundSlot::b) == std::vector<WarpMarker>{a[0]});
    CHECK(h.undo(1, SoundSlot::a) == std::vector<WarpMarker>{a[1]});
    for (std::size_t k = 0; k < pun::ui::WarpHistory::capacity + 10; ++k) {
        h.push(2, SoundSlot::a, a);
    }
    CHECK(h.size() == pun::ui::WarpHistory::capacity);
}

TEST_CASE("warp shape: learn names, presses and a value action, and their words", "[ui][shape][warp]")
{
    struct Case {
        ShapeCtl ctl;
        const char* action;
        const char* words;
        bool value;
    };
    for (const auto& c : {Case{ShapeCtl::warp, "shape_warp", "SHAPE WARP", false},
                          Case{ShapeCtl::warp_auto, "shape_auto_warp", "SHAPE AUTO WARP", false},
                          Case{ShapeCtl::warp_clear, "shape_warp_clear", "SHAPE WARP CLEAR", false},
                          Case{ShapeCtl::warp_undo, "shape_warp_undo", "SHAPE WARP UNDO", false},
                          Case{ShapeCtl::warp_sens, "shape_warp_sens", "SHAPE WARP SENSITIVITY", true}}) {
        INFO(c.action);
        CHECK(pun::ui::shape_action_name(c.ctl) == c.action);
        const auto a = pun::ui::parse_shape_action(c.action);
        REQUIRE(a);
        CHECK(a->ctl == c.ctl);
        CHECK(pun::ui::is_shape_value_action(c.action) == c.value);
        const auto w = pun::ui::app_action_words(c.action);
        CHECK(w.known);
        CHECK(w.text == c.words);
    }
    CHECK_FALSE(pun::ui::parse_shape_action("shape_warp_count")); // a display
}

TEST_CASE("warp shape: the demo has 32 markers on the 1/16 grid, all in use", "[ui][shape][warp]")
{
    const auto demo = pun::ui::parse_shape_demo("warp");
    REQUIRE(demo);
    CHECK(demo->warp);
    const auto z = pun::ui::demo_shape_zone(*demo, rate);
    const auto s = pun::ui::shape_sound(z, SoundSlot::a);
    CHECK(s.warpable);
    REQUIRE(s.warp.size() == 32);
    CHECK(pun::ui::warp_kept(s, s.warp).size() == 32);
    for (const auto& m : s.warp) {
        CHECK(pun::ui::snap_warp_beat(m.beat) == m.beat);
    }
}
