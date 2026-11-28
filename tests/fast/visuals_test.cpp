// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The VISUALS block's logic (issue #89, ADR 0076): the tempo-synced frame
// index, GIF SLOWED, the 1 px mask and the looks, the brightness ceilings,
// NO STROBE, the GPU budget, the feed from the view state, the track words,
// the VIS strip's layout and actions, the settings' control (bar-line
// changes, CALM held), the demo.

#include <pun/ui/visuals.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <set>

using Catch::Approx;
namespace v = pun::ui::visuals;
using pun::ui::Rect;

TEST_CASE("visuals: one GIF frame per 1/16 times the rate, looping; held while stopped", "[visuals]")
{
    // 120 BPM: a 1/16 is 0.25 beats.
    CHECK(v::frame_index(0.0, v::Rate::one, false, 1, 16) == 0);
    CHECK(v::frame_index(0.24, v::Rate::one, false, 1, 16) == 0);
    CHECK(v::frame_index(0.25, v::Rate::one, false, 1, 16) == 1);
    CHECK(v::frame_index(4.0, v::Rate::one, false, 1, 16) == 0);   // a bar of 16 frames loops
    CHECK(v::frame_index(1.0, v::Rate::two, false, 1, 32) == 8);   // x2
    CHECK(v::frame_index(1.0, v::Rate::half, false, 1, 32) == 2);  // x1/2
    CHECK(v::frame_index(1.0, v::Rate::one, true, 1, 32) == 1);    // CALM: a quarter
    CHECK(v::frame_index(1.0, v::Rate::one, false, 2, 32) == 2);   // GIF SLOWED holds each frame 2 steps
    CHECK(v::frame_index(5.0, v::Rate::one, false, 1, 0) == 0);
    CHECK(v::frames_per_second(120.0, v::Rate::one, false) == Approx(8.0));
    CHECK(v::frames_per_second(120.0, v::Rate::two, true) == Approx(4.0));

    v::FrameClock clock;
    CHECK(clock.frame(true, 1.25, v::Rate::one, false, 1, 16) == 5);
    CHECK(clock.frame(false, 0.0, v::Rate::one, false, 1, 16) == 5); // stopped: holds
    CHECK(clock.frame(true, 0.0, v::Rate::one, false, 1, 16) == 0);  // PLAY: frame 1 on the bar
}

TEST_CASE("visuals: GIF SLOWED halves the rate until the GIF flashes 3 times a second or fewer", "[visuals][safety]")
{
    std::vector<bool> none(16, false);
    CHECK(v::slow_divisor(none, 8.0) == 1);
    std::vector<bool> every(16, true); // every frame change flashes
    // 8 fps: 8 flashes a second -> /4 gives 2 a second (3 would be /2: 4).
    CHECK(v::slow_divisor(every, 8.0) == 4);
    CHECK(v::slow_divisor(every, 3.0) == 1);
    CHECK(v::slow_divisor(every, 16.0) == 8);
    std::vector<bool> few(16, false);
    few[3] = few[11] = true; // 2 per 16 frames: at 8 fps one a second
    CHECK(v::slow_divisor(few, 8.0) == 1);
    std::vector<bool> burst(16, false);
    burst[0] = burst[1] = burst[2] = burst[3] = true; // 4 in a row: a burst within a second at 8 fps
    CHECK(v::slow_divisor(burst, 8.0) == 4); // at /2 the burst still fits in one second
    // Whatever the divisor, the flashes a second stay within the limit.
    for (const double fps : {2.0, 5.0, 8.0, 12.0, 16.0, 32.0}) {
        const int d = v::slow_divisor(every, fps);
        CHECK(std::ceil(fps / d - 1e-9) <= v::max_flashes_per_second);
    }
}

TEST_CASE("visuals: brightness ceilings 45% / 70% full-screen / 20% CALM, scaled by the intensity", "[visuals][safety]")
{
    v::Settings s;
    CHECK(v::brightness(s, false) == Approx(0.45f * 0.6f));
    CHECK(v::brightness(s, true) == Approx(0.70f * 0.6f));
    s.intensity = 10;
    CHECK(v::brightness(s, false) == Approx(0.45f));
    CHECK(v::brightness(s, true) == Approx(0.70f));
    s.calm = true;
    CHECK(v::brightness(s, false) == Approx(0.20f));
    CHECK(v::brightness(s, true) == Approx(0.20f));
    s.intensity = 99;
    CHECK(v::brightness(s, true) <= 0.20f);

    // Whatever the mask and look, no pixel goes past the ceiling's share of
    // its colour: rendered full white through a full mask.
    pun::ui::gif::Frames f;
    f.width = 4;
    f.height = 4;
    f.frames = {std::vector<std::uint8_t>(16, 255)};
    v::Area a;
    a.area = {0, 0, 8, 8};
    a.image = a.area;
    a.mask.level.fill(1.0f);
    a.colour = v::ColourSource::mono;
    a.look = v::Look::block;
    a.brightness = v::brightness(v::Settings{}, false);
    std::vector<std::uint32_t> px(64);
    v::render(&f, 0, 0, a, px.data(), 8);
    for (const auto p : px) {
        const int g = static_cast<int>((p >> 8) & 0xFF);
        CHECK(g <= static_cast<int>(std::lround(3 + (255 - 3) * 0.27f)));
    }
}

TEST_CASE("visuals: the hash and the dither are exact whole-number maths", "[visuals]")
{
    std::set<int> seen;
    for (int i = 0; i < 289; ++i) {
        const float h = v::hash289(static_cast<float>(i), 5.0f, 9.0f);
        CHECK(h >= 0.0f);
        CHECK(h < 1.0f);
        seen.insert(static_cast<int>(std::lround(h * 289.0f)));
    }
    CHECK(seen.size() == 289); // a permutation of 0..288
    CHECK(v::hash289(300.0f, 1.0f, 2.0f) == v::hash289(11.0f, 1.0f, 2.0f));

    std::set<int> levels;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            levels.insert(static_cast<int>(v::bayer4(x, y) * 16.0f));
            CHECK(v::bayer4(x, y) == v::bayer4(x + 4, y + 8));
        }
    }
    CHECK(levels.size() == 16);
}

TEST_CASE("visuals: the 1 px mask: layers fill from the bottom, the grid dims every other pixel", "[visuals]")
{
    v::Mask m;
    m.layers = 2;
    m.level = {};
    m.level[0] = 1.0f;
    // Layer 0 full: lit from the bottom (at least 60% up, the 1 px jitter)
    // across the whole width, on the grid at 1, off it at 0.4.
    CHECK(v::mask_value(m, 10, 99, 100, 100, 10, 100) == 1.0f);
    CHECK(v::mask_value(m, 11, 99, 100, 100, 11, 100) == Approx(v::grid_dim));
    CHECK(v::mask_value(m, 10, 40, 100, 100, 10, 40) == 1.0f);
    CHECK(v::mask_value(m, 90, 40, 100, 100, 90, 40) == 1.0f);
    // Nothing: dark.
    m.level[0] = 0.0f;
    CHECK(v::mask_value(m, 60, 99, 100, 100, 60, 100) == 0.0f);
    // A half fill: the top stays dark, the bottom lights (the 1 px jitter
    // keeps the fill between 60% and 100% of the level).
    m.level[1] = 0.5f;
    CHECK(v::mask_value(m, 60, 0, 100, 100, 60, 0) == 0.0f);
    CHECK(v::mask_value(m, 60, 99, 100, 100, 60, 100) == 1.0f);
    int lit_top = 0;
    int lit_bottom = 0;
    for (int x = 0; x < 100; ++x) {
        lit_top += v::mask_value(m, x, 49, 100, 100, x, 50) > 0.0f ? 1 : 0;
        lit_bottom += v::mask_value(m, x, 71, 100, 100, x, 72) > 0.0f ? 1 : 0;
    }
    CHECK(lit_top == 0);
    CHECK(lit_bottom == 100);
    // Neighbouring columns fill to different heights: 1 px bars, not blocks.
    std::set<int> heights;
    for (int x = 50; x < 60; ++x) {
        int h = 0;
        for (int y = 0; y < 100; ++y) {
            h += v::mask_value(m, x, y, 100, 100, x, y) > 0.0f ? 1 : 0;
        }
        heights.insert(h);
    }
    CHECK(heights.size() >= 4);

    // A note band, the step line, the sparks and the idle rest.
    v::Mask n;
    n.layers = 1;
    n.bands = 1;
    n.band_y[0] = 0.5f;
    CHECK(v::mask_value(n, 5, 50, 100, 100, 6, 50) == 1.0f);
    CHECK(v::mask_value(n, 5, 40, 100, 100, 6, 40) == 0.0f);
    n.step_y = 0.1f;
    CHECK(v::mask_value(n, 5, 10, 100, 100, 6, 10) == 1.0f);
    n.rest = 0.15f;
    CHECK(v::mask_value(n, 5, 30, 100, 100, 6, 30) == Approx(0.15f));
    CHECK(v::mask_value(n, 5, 30, 100, 100, 7, 30) == 0.0f);
    v::Mask s;
    s.spark = 0.12f;
    int sparks = 0;
    for (int y = 0; y < 100; ++y) {
        for (int x = 0; x < 100; ++x) {
            sparks += v::mask_value(s, x, y, 100, 100, x, y) > 0.0f ? 1 : 0;
        }
    }
    CHECK(sparks > 800);   // about 12% of 10,000 pixels
    CHECK(sparks < 1600);

    // The estimate NO STROBE works from.
    // Overlapping layers light the highest one's share, not their sum.
    v::Mask full;
    full.layers = 4;
    full.level.fill(1.0f);
    CHECK(v::lit_fraction(full, 100) == Approx(0.8f));
    CHECK(v::lit_fraction(v::scaled(full, 0.5f), 100) == Approx(0.4f));
    full.level = {};
    full.level[2] = 0.5f;
    CHECK(v::lit_fraction(full, 100) == Approx(0.4f));
    CHECK(v::lit_fraction(v::Mask{}, 100) == 0.0f);
}

TEST_CASE("visuals: looks: 1-BIT dithers, CRT quantises with afterglow and scanlines, BLOCK samples coarsely", "[visuals]")
{
    // 1-BIT: a mid grey lights about half the pixels of a 4 x 4 cell.
    int on = 0;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const float s = v::shade(v::Look::one_bit, 128, 0, x, y);
            CHECK((s == 0.0f || s == 1.0f));
            on += s > 0.0f ? 1 : 0;
        }
    }
    CHECK(on == 8);
    CHECK(v::shade(v::Look::one_bit, 0, 0, 1, 1) == 0.0f);
    CHECK(v::shade(v::Look::one_bit, 255, 0, 1, 1) == 1.0f);
    // CRT: 4 levels, the previous frame at 40% under it, every third row dark.
    CHECK(v::shade(v::Look::crt, 255, 0, 0, 0) == 1.0f);
    CHECK(v::shade(v::Look::crt, 0, 255, 0, 0) == Approx(0.4f));
    CHECK(v::shade(v::Look::crt, 255, 0, 0, 2) == Approx(0.25f));
    CHECK(v::shade(v::Look::crt, 100, 0, 0, 0) == Approx(0.5f));
    // BLOCK: 4 levels; samples at its cell's centre, half a cell over when shifted.
    CHECK(v::shade(v::Look::block, 200, 0, 0, 0) == Approx(0.75f));
    CHECK(v::block_size(240) == 15);
    CHECK(v::block_size(40) == 4);
    CHECK(v::block_sample(0, 0, 16, 0) == 8);
    CHECK(v::block_sample(15, 0, 16, 0) == 8);
    CHECK(v::block_sample(16, 0, 16, 0) == 24);
    CHECK(v::block_sample(4, 0, 16, 1) == 0);
    CHECK(v::block_sample(8, 0, 16, 1) == 16);
    CHECK(v::block_sample(-3, 0, 16, 0) == -8);
}

TEST_CASE("visuals: the GIF covers its area", "[visuals]")
{
    CHECK(v::cover(200, 154, Rect{0, 48, 240, 1032}) == Rect{-550, 48, 1341, 1032});
    CHECK(v::cover(100, 100, Rect{10, 10, 50, 100}) == Rect{-15, 10, 100, 100});
}

TEST_CASE("visuals: the side columns anchor the picture outward", "[visuals]")
{
    // A wide GIF in a tall column: the horizontal crop follows the anchor.
    const Rect col{0, 48, 240, 1032};
    CHECK(v::cover(200, 154, col, v::Anchor::left) == Rect{0, 48, 1341, 1032});
    CHECK(v::cover(200, 154, col, v::Anchor::centre) == Rect{-550, 48, 1341, 1032});
    CHECK(v::cover(200, 154, col, v::Anchor::right) == Rect{240 - 1341, 48, 1341, 1032});
    const Rect col_r{1680, 48, 240, 1032};
    CHECK(v::cover(200, 154, col_r, v::Anchor::left).x == 1680);
    CHECK(v::cover(200, 154, col_r, v::Anchor::right).x + 1341 == 1920);
    // A tall GIF in a wide area: the vertical crop stays centred and the
    // anchor changes nothing (the picture already spans the width).
    const Rect wide{10, 10, 100, 50};
    for (const auto a : {v::Anchor::left, v::Anchor::centre, v::Anchor::right}) {
        CHECK(v::cover(100, 200, wide, a) == Rect{10, -65, 100, 200});
    }
    // An exact fit is the area itself, whatever the anchor.
    CHECK(v::cover(240, 1032, col, v::Anchor::left) == col);
    CHECK(v::cover(240, 1032, col, v::Anchor::right) == col);
}

TEST_CASE("visuals: colours by source, never red; CPU render", "[visuals]")
{
    CHECK(v::layer_rgb(v::ColourSource::mono, 3, 5) == v::green_rgb);
    CHECK(v::layer_rgb(v::ColourSource::palette, 3, 0) == v::lavender_rgb);
    CHECK(v::layer_rgb(v::ColourSource::track, 1, 0) == 0xff8a00u);
    CHECK(v::layer_rgb(v::ColourSource::track, 9, 0) == 0xff8a00u);
    CHECK(v::accent_rgb(v::ColourSource::mono) == v::green_rgb);
    CHECK(v::accent_rgb(v::ColourSource::track) == v::lavender_rgb);
    // PALETTE: lavender shades by track order, all different.
    std::set<std::uint32_t> shades;
    for (int i = 0; i < 8; ++i) {
        shades.insert(v::layer_rgb(v::ColourSource::palette, 0, i));
    }
    CHECK(shades.size() == 8);
    CHECK(v::layer_rgb(v::ColourSource::palette, 0, 9) == v::layer_rgb(v::ColourSource::palette, 0, 1));
    const auto not_red = [](std::uint32_t c) {
        const int r = static_cast<int>(c >> 16);
        const int g = static_cast<int>((c >> 8) & 0xFF);
        const int b = static_cast<int>(c & 0xFF);
        return !(r > 200 && g < 60 && b < 60); // no saturated red
    };
    for (const auto c : v::track_rgb) {
        CHECK(not_red(c));
    }
    for (const auto c : v::palette_rgb) {
        CHECK(not_red(c));
        CHECK((c & 0xFF) >= ((c >> 16) & 0xFF)); // lavender: blue at least as strong as red
    }

    // One layer in its TRACK colour across the width; nothing lit is the background.
    pun::ui::gif::Frames f;
    f.width = 2;
    f.height = 2;
    f.frames = {std::vector<std::uint8_t>{255, 255, 255, 255}};
    v::Area a;
    a.area = {0, 0, 4, 4};
    a.image = a.area;
    a.look = v::Look::block;
    a.mask.layers = 2;
    a.mask.level[0] = 1.0f;
    a.mask.colour[0] = 1; // orange
    a.brightness = 1.0f;
    std::vector<std::uint32_t> px(16, 0);
    v::render(&f, 0, 0, a, px.data(), 4);
    CHECK(px[13] == 0xFFff8a00u);              // (1, 3): the bottom row, on the grid, full
    CHECK(px[15] == 0xFFff8a00u);              // (3, 3): the layer spans the width
    CHECK(px[12] != px[13]);                   // (0, 3): off the grid, 40%
    CHECK(px[12] != (0xFF000000u | v::background_rgb));
    a.mask.level[0] = 0.0f;
    v::render(&f, 0, 0, a, px.data(), 4);
    CHECK(px[13] == (0xFF000000u | v::background_rgb));
    // No GIF: dark.
    a.mask.level[0] = 1.0f;
    v::render(nullptr, 0, 0, a, px.data(), 4);
    CHECK(px[13] == (0xFF000000u | v::background_rgb));
}

TEST_CASE("visuals: NO STROBE holds a fourth flash within a second", "[visuals][safety]")
{
    v::StrobeGuard g;
    // A full-area square wave at 10 Hz for 3 s.
    std::vector<std::pair<double, float>> shown;
    for (double t = 0.0; t < 3000.0; t += 1000.0 / 60.0) {
        const float wanted = std::fmod(t, 100.0) < 50.0 ? 1.0f : 0.0f;
        shown.emplace_back(t, g.admit(wanted, t));
    }
    // Count the rises of more than 25% of the area (from the last low point)
    // in every second.
    std::vector<double> rises;
    float low = 1.0f;
    for (std::size_t i = 1; i < shown.size(); ++i) {
        low = std::min(low, shown[i - 1].second);
        if (shown[i].second - low > 0.25f) {
            rises.push_back(shown[i].first);
            low = shown[i].second;
        }
    }
    REQUIRE(!rises.empty());
    for (std::size_t i = 0; i < rises.size(); ++i) {
        std::size_t in_window = 0;
        for (std::size_t j = i; j < rises.size() && rises[j] < rises[i] + 1000.0; ++j) {
            ++in_window;
        }
        CHECK(in_window <= 3);
    }
    // A slow change is never held.
    v::StrobeGuard slow;
    for (int i = 0; i <= 100; ++i) {
        const float w = static_cast<float>(i) / 100.0f;
        CHECK(slow.admit(w, i * 50.0) == Approx(w));
    }
    // Small flicker under 25% is never held either.
    v::StrobeGuard small;
    for (int i = 0; i < 200; ++i) {
        const float w = (i % 2) != 0 ? 0.2f : 0.0f;
        CHECK(small.admit(w, i * 16.0) == Approx(w));
    }
}

TEST_CASE("visuals: the GPU budget steps 60 > 30 > 15 > frozen on late frames and back after 4 clean seconds",
          "[visuals][safety]")
{
    v::GpuBudget b;
    using L = v::GpuBudget::Level;
    b.report(1.0, 0.0);
    CHECK(b.level() == L::full);
    b.report(3.5, 100.0); // one late frame: not yet
    CHECK(b.level() == L::full);
    b.report(3.5, 200.0);
    CHECK(b.level() == L::half);
    b.report(4.0, 300.0);
    b.report(4.0, 400.0);
    CHECK(b.level() == L::quarter);
    b.report(4.0, 500.0);
    b.report(4.0, 600.0);
    CHECK(b.level() == L::frozen);
    CHECK_FALSE(b.due(700.0));
    // Frozen draws nothing; 4 s later it tries again at 15.
    CHECK(b.due(4700.0));
    CHECK(b.level() == L::quarter);
    b.report(1.0, 8700.0);
    CHECK(b.level() == L::half);

    // Updates a second at each level, on a 144 Hz display.
    const auto count = [](v::GpuBudget& g, double from) {
        int n = 0;
        for (double t = from; t < from + 1000.0; t += 1000.0 / 144.0) {
            n += g.due(t) ? 1 : 0;
        }
        return n;
    };
    v::GpuBudget full;
    const int n60 = count(full, 0.0);
    CHECK(n60 >= 57);
    CHECK(n60 <= 63);
    v::GpuBudget half;
    half.set_level(L::half, 0.0);
    const int n30 = count(half, 0.0);
    CHECK(n30 >= 28);
    CHECK(n30 <= 32);
}

TEST_CASE("visuals: the feed lights the left from each track's left channel and the right from its right",
          "[visuals]")
{
    pun::ui::ViewState s;
    s.track_count = 2;
    s.selected = 0;
    s.tracks[0].source_peak = {1.0f, 1.0f};    // a live input at 0 dB: no longer drives the visuals
    s.tracks[1].out_peak = {0.25f, 1.0f};      // out: -12 dB left, 0 dB right
    const std::array<std::size_t, 2> lanes{0, 1};
    const std::array<std::uint8_t, 2> colours{0, 1};
    std::vector<pun::ui::KeyChip> keys{{60, true}, {64, true}};
    v::Feed feed;
    v::FeedInput in;
    in.state = &s;
    in.lanes = lanes;
    in.lane_colours = colours;
    in.keys = keys;
    in.velocity = 127;
    in.now_ms = 1000.0;
    feed.update(in);
    CHECK(feed.left().layers == 2);
    CHECK(feed.left().level[0] == 0.0f);       // the input and the keys light no layer
    CHECK(feed.left().level[1] == Approx(v::level_fill(0.25f)));
    CHECK(feed.left().bands == 2);             // the keys held: the left's note bands
    CHECK(feed.left().band_y[0] == Approx(v::note_y(60)));
    CHECK(feed.right().level[1] == Approx(1.0f));
    CHECK(feed.right().level[0] == 0.0f);
    CHECK(feed.right().colour[1] == 1);
    CHECK(feed.left().colour[1] == 1);
    CHECK(feed.left().rest == 0.0f);

    // Silence: the GIF rests faintly on both sides.
    keys.clear();
    in.keys = keys;
    s.tracks[1].out_peak = {0.0f, 0.0f};
    in.now_ms = 2000.0;
    feed.update(in);
    in.now_ms = 2510.0; // the keys' fall (four 1/16 steps) is over
    feed.update(in);
    CHECK(feed.left().level[1] == 0.0f);
    CHECK(feed.left().rest > 0.0f);
    CHECK(feed.right().rest > 0.0f);
    s.tracks[1].out_peak = {1.0f, 1.0f};

    // Beats light sparks that fall in 1/16 steps; the step line follows the 1/16.
    s.transport.playing = true;
    s.transport.tempo_bpm = 120.0;
    s.transport.bar = 0;
    s.transport.beat = 0;
    s.transport.song_beats = 0.0;
    in.now_ms = 3000.0;
    feed.update(in);
    s.transport.beat = 1;
    s.transport.song_beats = 1.0;
    in.now_ms = 3500.0;
    feed.update(in);
    CHECK(feed.right().spark == Approx(0.12f));
    CHECK(feed.right().step_y == Approx(4.5f / 16.0f));
    CHECK(feed.left().spark == Approx(0.12f)); // both sides show the output: both spark
    in.now_ms = 3630.0;
    feed.update(in);
    CHECK(feed.right().spark == Approx(0.09f));
    in.now_ms = 4100.0;
    feed.update(in);
    CHECK(feed.right().spark == 0.0f);

    // CALM: the masks hold until the bar line.
    s.tracks[1].out_peak = {0.0f, 0.0f};
    in.calm = true;
    in.now_ms = 4200.0;
    feed.update(in);
    CHECK(feed.right().level[1] == Approx(1.0f));
    s.transport.bar = 1;
    feed.update(in);
    CHECK(feed.right().level[1] == 0.0f);

    CHECK(v::level_fill(1.0f) == 1.0f);
    CHECK(v::level_fill(0.0f) == 0.0f);
    CHECK(v::level_fill(std::pow(10.0f, -24.0f / 20.0f)) == Approx(0.5f));
    CHECK(v::note_y(24) == Approx(0.98f));
    CHECK(v::note_y(96) == Approx(0.02f));
}

TEST_CASE("visuals: the track words: note lines, one entering per 1/8", "[visuals]")
{
    CHECK(v::key_line(60, 100, true) == "IN KEYS C3  V100");
    CHECK(v::key_line(43, 7, false) == "IN MIDI G1  V007");
    CHECK(v::note_line(2, "bass", 30, 90) == "T2 BASS  F#0 V090");
    CHECK(v::note_line(12, "longname", 60, 127) == "T12 LONGN C3  V127");
    CHECK(v::input_line(4, "vox", 0.25f) == "IN T4 VOX   -12");
    CHECK(v::input_line(4, "vox", 0.0f) == "IN T4 VOX   -INF");
    CHECK(v::bar_line(12) == "BAR 013");

    v::NoteLines lines;
    lines.push("A");
    lines.push("B");
    CHECK(lines.step(0.0, 250.0));
    CHECK(lines.lines().size() == 1);
    CHECK_FALSE(lines.step(100.0, 250.0)); // B waits for its 1/8
    CHECK(lines.step(250.0, 250.0));
    CHECK(lines.lines().back() == "B");
    for (int i = 0; i < 20; ++i) {
        lines.push(std::to_string(i));
    }
    CHECK(lines.waiting() == v::NoteLines::waiting_max); // the oldest waiting went
    for (int i = 0; i < 40; ++i) {
        (void)lines.step(500.0 + i * 250.0, 250.0);
    }
    CHECK(lines.lines().size() == 10);
    CHECK(lines.lines().back() == "19");
}

TEST_CASE("visuals: the VIS strip fits at 1280 and 1920, left of PANIC", "[visuals][strip]")
{
    for (const int right : {1180, 1250, 1820, 3300}) {
        const auto l = v::layout_vis_strip(right);
        CHECK(l.compact == (right < 1400));
        int last = 0;
        for (std::size_t i = 0; i < v::vis_part_count; ++i) {
            const auto& r = l.parts[i];
            CHECK(r.h == 44);
            CHECK(r.w >= 30);
            CHECK(r.x >= last);  // left to right, no overlap
            last = r.right();
        }
        CHECK(l[v::VisPart::done].right() <= right);
    }
    const auto l = v::layout_vis_strip(1820);
    const auto& p = l[v::VisPart::intensity];
    CHECK(v::intensity_at(l, p.x) == 1);
    CHECK(v::intensity_at(l, p.x + 5 * 16 + 3) == 6);
    CHECK(v::intensity_at(l, p.right()) == 10);
    CHECK(v::intensity_segment(l, 1).x == p.x);
    CHECK(v::intensity_segment(l, 10).right() <= p.right());
    const auto picker = v::picker_rect(l[v::VisPart::gif], 13, 1080);
    CHECK(picker.y == 50);
    CHECK(picker.h == 13 * v::picker_row);
    CHECK(v::picker_rect(l[v::VisPart::gif], 13, 300).h < 13 * v::picker_row);
}

TEST_CASE("visuals: actions parse and name back; every part but the label, the GIF and DONE maps", "[visuals][strip]")
{
    for (const char* name : {"vis_on", "vis_gif_prev", "vis_gif_next", "vis_gif_1", "vis_gif_10", "vis_look",
                             "vis_look_1bit", "vis_look_crt", "vis_look_block", "vis_rate", "vis_rate_half",
                             "vis_rate_one", "vis_rate_two", "vis_colour", "vis_colour_track", "vis_colour_mono",
                             "vis_colour_palette", "vis_calm", "vis_intensity", "vis_strip"}) {
        const auto a = v::parse_action(name);
        REQUIRE(a);
        CHECK(v::action_name(*a) == name);
    }
    for (const char* name : {"vis", "vis_gif_0", "vis_gif_11", "vis_look_x", "play", "vis_gif_1a"}) {
        CHECK_FALSE(v::parse_action(name));
    }
    CHECK(v::is_value_action("vis_intensity"));
    CHECK_FALSE(v::is_value_action("vis_on"));
    int mapped = 0;
    for (std::size_t i = 0; i < v::vis_part_count; ++i) {
        mapped += v::part_action(static_cast<v::VisPart>(i)) ? 1 : 0;
    }
    CHECK(mapped == static_cast<int>(v::vis_part_count) - 3);
}

TEST_CASE("visuals: the control: GIF and LOOK land on the bar while playing; CALM taps latch, holds let go",
          "[visuals][strip]")
{
    v::Control c;
    std::array<bool, v::default_slots> slots{};
    slots[0] = true;
    c.set_available(slots);
    c.add_loaded("C:/gifs/skate.gif");
    c.add_loaded("C:/gifs/flyer.gif");
    c.add_loaded("C:/gifs/skate.gif"); // again: moves to the end, once
    REQUIRE(c.choices().size() == 3);
    CHECK(c.choices()[2].path == "C:/gifs/skate.gif");

    using K = v::VisAction::Kind;
    // Stopped: at once.
    CHECK(c.apply({K::gif_next}, true, 0.0f, 0.0, false));
    CHECK(c.settings().slot == -1);
    CHECK(c.settings().path == "C:/gifs/flyer.gif");
    CHECK(c.apply({K::gif_prev}, true, 0.0f, 0.0, false));
    CHECK(c.settings().slot == 0);
    CHECK_FALSE(c.apply({K::gif_slot, 4}, true, 0.0f, 0.0, false)); // GIF 05 is not made yet
    // Playing: GIF and LOOK wait for the bar; the rest at once.
    CHECK(c.apply({K::gif_prev}, true, 0.0f, 0.0, true));
    CHECK(c.apply({K::look_set, static_cast<int>(v::Look::crt)}, true, 0.0f, 0.0, true));
    CHECK(c.apply({K::rate_set, static_cast<int>(v::Rate::two)}, true, 0.0f, 0.0, true));
    CHECK(c.settings().slot == 0);
    CHECK(c.settings().look == v::Look::one_bit);
    CHECK(c.settings().rate == v::Rate::two);
    CHECK(c.shown().look == v::Look::crt);
    CHECK(c.shown().path == "C:/gifs/skate.gif");
    CHECK(c.bar());
    CHECK(c.settings().look == v::Look::crt);
    CHECK(c.settings().path == "C:/gifs/skate.gif");
    CHECK_FALSE(c.bar());

    // CALM: a tap latches; a hold of 500 ms or more lets go on release.
    CHECK(c.apply({K::calm}, true, 0.0f, 1000.0, false));
    CHECK_FALSE(c.apply({K::calm}, false, 0.0f, 1100.0, false));
    CHECK(c.settings().calm);
    CHECK(c.apply({K::calm}, true, 0.0f, 2000.0, false));
    CHECK_FALSE(c.settings().calm);
    CHECK(c.apply({K::calm}, true, 0.0f, 3000.0, false));
    CHECK(c.settings().calm);
    CHECK(c.apply({K::calm}, false, 0.0f, 3600.0, false));
    CHECK_FALSE(c.settings().calm);

    // Intensity: a CC's value, or a segment.
    CHECK(c.apply({K::intensity}, true, 1.0f, 0.0, false));
    CHECK(c.settings().intensity == 10);
    CHECK(c.apply({K::intensity}, true, 0.0f, 0.0, false));
    CHECK(c.settings().intensity == 1);
    CHECK(c.apply({K::intensity, 7}, true, 0.0f, 0.0, false));
    CHECK(c.settings().intensity == 7);
    CHECK(c.apply({K::on}, true, 0.0f, 0.0, false));
    CHECK_FALSE(c.settings().on);
    CHECK(c.apply({K::colour}, true, 0.0f, 0.0, false));
    CHECK(c.settings().colour == v::ColourSource::mono);
    CHECK_FALSE(c.apply({K::strip}, true, 0.0f, 0.0, false));

    // The defaults for a new set (0076).
    const v::Settings d;
    CHECK(d.slot == 0);
    CHECK(d.look == v::Look::one_bit);
    CHECK(d.rate == v::Rate::one);
    CHECK(d.intensity == 6);
    CHECK(d.colour == v::ColourSource::track);
    CHECK_FALSE(d.calm);
    CHECK(d.on);
}

TEST_CASE("visuals: the demo states", "[visuals]")
{
    for (const char* name : {"idle", "playing", "sixteen", "in", "out", "calm", "crt", "block", "mono", "palette", "strip",
                             "picker", "nogif", "slowed", "frozen", "toobig", "off"}) {
        CHECK(v::parse_demo(name));
    }
    CHECK_FALSE(v::parse_demo("nope"));
    pun::ui::ViewState s;
    const auto d = *v::parse_demo("playing");
    v::demo_state(s, d, 2600.0);
    CHECK(s.transport.playing);
    CHECK(s.transport.bar == 1);
    CHECK(s.transport.beat == 1);
    CHECK(s.track_count == 6);
    CHECK(s.notes.count == 8);  // one clip note per 1/8 (up to 8 at a time)
    CHECK(s.playheads.count == 3);
    CHECK(v::demo_keys(d, 0.0).chips.size() == 3);
    CHECK(v::demo_keys(*v::parse_demo("out"), 0.0).chips.empty());
    pun::ui::ViewState s16;
    v::demo_state(s16, *v::parse_demo("sixteen"), 2600.0);
    CHECK(s16.track_count == 16);
    CHECK(s16.tracks[15].out_peak[0] > 0.0f);
    CHECK(s.tracks[1].out_peak[1] == 0.0f); // track 2 hard left
    CHECK(s.tracks[2].out_peak[0] == 0.0f); // track 3 hard right
}

// ---------------------------------------------------------------------------
// ADR 0201: the left and right channels, colour layers across the width

namespace {

// A white GIF, so the mask and the colours alone set the pixels.
pun::ui::gif::Frames white_gif()
{
    pun::ui::gif::Frames f;
    f.width = 4;
    f.height = 4;
    f.frames = {std::vector<std::uint8_t>(16, 255)};
    return f;
}

std::vector<std::uint32_t> render_area(const pun::ui::gif::Frames& f, const v::Area& a)
{
    std::vector<std::uint32_t> px(static_cast<std::size_t>(a.area.w) * static_cast<std::size_t>(a.area.h));
    v::render(&f, 0, 0, a, px.data(), a.area.w);
    return px;
}

int channel(std::uint32_t c, int shift)
{
    return static_cast<int>((c >> shift) & 0xFFu);
}

bool has_layer(std::uint32_t bits, int layer)
{
    return ((bits >> layer) & 1u) != 0u;
}

} // namespace

TEST_CASE("visuals: a hard-panned track lights one side only", "[visuals]")
{
    pun::ui::ViewState s;
    s.track_count = 2;
    s.tracks[0].out_peak = {0.0f, 1.0f}; // panned hard right
    const std::array<std::size_t, 2> lanes{0, 1};
    const std::array<std::uint8_t, 2> colours{1, 2};
    v::Feed feed;
    v::FeedInput in;
    in.state = &s;
    in.lanes = lanes;
    in.lane_colours = colours;
    in.now_ms = 1000.0;
    feed.update(in);
    CHECK(feed.right().level[0] == Approx(1.0f));
    CHECK(feed.left().level[0] == 0.0f);
    CHECK(v::lit_fraction(feed.left(), 100) == 0.0f);

    const auto gif = white_gif();
    v::Area l;
    l.area = {0, 0, 40, 100};
    l.image = l.area;
    l.mask = feed.left();
    l.brightness = 1.0f;
    v::Area r = l;
    r.area = {40, 0, 40, 100};
    r.image = r.area;
    r.mask = feed.right();
    const auto lp = render_area(gif, l);
    const auto rp = render_area(gif, r);
    // The left: no layer anywhere, only the idle rest (never the track's colour).
    int left_layers = 0;
    int left_coloured = 0;
    for (int y = 0; y < 100; ++y) {
        for (int x = 0; x < 40; ++x) {
            left_layers += v::layers_at(l.mask, x, y, 100) != 0u ? 1 : 0;
            left_coloured += lp[static_cast<std::size_t>(y * 40 + x)] == (0xFF000000u | v::track_rgb[1]) ? 1 : 0;
        }
    }
    CHECK(left_layers == 0);
    CHECK(left_coloured == 0);
    // The right: lit from the bottom in the track's colour across its width.
    int right_bottom = 0;
    for (int x = 0; x < 40; ++x) {
        const int gx = 40 + x;
        if (((gx + 99) & 1) == 0) {
            right_bottom += rp[static_cast<std::size_t>(99 * 40 + x)] == (0xFF000000u | v::track_rgb[1]) ? 1 : 0;
        }
    }
    CHECK(right_bottom == 20);
}

TEST_CASE("visuals: overlapping layers add their colours, clamped", "[visuals]")
{
    const auto gif = white_gif();
    v::Area a;
    a.area = {0, 0, 4, 4};
    a.image = a.area;
    a.look = v::Look::block;
    a.mask.layers = 2;
    a.mask.colour = {};
    a.mask.colour[0] = 0; // cyan 0x00e5ff
    a.mask.colour[1] = 1; // orange 0xff8a00
    a.brightness = 0.25f;
    const std::size_t on_grid = 13; // (1, 3): bottom row, on the grid
    a.mask.level[0] = 1.0f;
    const auto cyan = render_area(gif, a)[on_grid];
    a.mask.level = {};
    a.mask.level[1] = 1.0f;
    const auto orange = render_area(gif, a)[on_grid];
    a.mask.level[0] = 1.0f;
    const auto both = render_area(gif, a)[on_grid];
    // The sum of the tints over the background, per channel.
    const auto bg = v::background_rgb;
    for (const int sh : {16, 8, 0}) {
        const float want = static_cast<float>(channel(bg, sh)) +
                           (static_cast<float>(channel(v::track_rgb[0], sh) + channel(v::track_rgb[1], sh)) -
                            static_cast<float>(channel(bg, sh))) *
                               0.25f;
        CHECK(channel(both, sh) == std::clamp(static_cast<int>(std::lround(want)), 0, 255));
        CHECK(channel(both, sh) >= channel(cyan, sh));
        CHECK(channel(both, sh) >= channel(orange, sh));
    }
    CHECK(channel(both, 16) > channel(cyan, 16)); // the orange's red in the cyan
    CHECK(channel(both, 0) > channel(orange, 0)); // the cyan's blue in the orange
    // At full brightness the mix saturates: clamped to white, never wrapping.
    a.brightness = 1.0f;
    CHECK(render_area(gif, a)[on_grid] == 0xFFFFFFFFu);
    // MONO: overlaps only get brighter (still green).
    a.brightness = 0.25f;
    a.colour = v::ColourSource::mono;
    const auto mono2 = render_area(gif, a)[on_grid];
    a.mask.level[1] = 0.0f;
    const auto mono1 = render_area(gif, a)[on_grid];
    CHECK(channel(mono2, 8) > channel(mono1, 8));
    CHECK(channel(mono2, 16) <= channel(mono1, 16));
}

TEST_CASE("visuals: a layer's level sets its fill height, with the 60-100% column jitter", "[visuals]")
{
    constexpr int h = 200;
    constexpr int w = 64;
    v::Mask m;
    m.layers = 3;
    m.seed = 17.0f;
    m.level = {};
    m.level[0] = 0.25f;
    m.level[1] = 0.5f;
    m.level[2] = 1.0f;
    for (int layer = 0; layer < 3; ++layer) {
        const float lvl = m.level[static_cast<std::size_t>(layer)];
        int lowest = h;
        int highest = 0;
        for (int x = 0; x < w; ++x) {
            int height = 0;
            for (int y = 0; y < h; ++y) {
                height += has_layer(v::layers_at(m, x, y, h), layer) ? 1 : 0;
            }
            CHECK(height >= static_cast<int>(0.6f * lvl * h) - 1);
            CHECK(height <= static_cast<int>(lvl * h) + 1);
            // Filled from the bottom: the bottom pixel is in, the one above the top is out.
            CHECK(has_layer(v::layers_at(m, x, h - 1, h), layer));
            if (height < h) {
                CHECK_FALSE(has_layer(v::layers_at(m, x, h - 1 - height, h), layer));
            }
            lowest = std::min(lowest, height);
            highest = std::max(highest, height);
        }
        CHECK(highest > lowest); // a skyline, not a flat line
    }
    // The layers share the jitter: a quieter layer sits inside a louder one.
    int outside = 0;
    for (int x = 0; x < w; ++x) {
        for (int y = 0; y < h; ++y) {
            const auto bits = v::layers_at(m, x, y, h);
            outside += (has_layer(bits, 0) && !has_layer(bits, 1)) || (has_layer(bits, 1) && !has_layer(bits, 2)) ? 1 : 0;
        }
    }
    CHECK(outside == 0);
    // The jitter is re-rolled each 1/16 (the seed).
    v::Mask n = m;
    n.seed = 18.0f;
    int differ = 0;
    for (int x = 0; x < w; ++x) {
        int a = 0;
        int b = 0;
        for (int y = 0; y < h; ++y) {
            a += has_layer(v::layers_at(m, x, y, h), 2) ? 1 : 0;
            b += has_layer(v::layers_at(n, x, y, h), 2) ? 1 : 0;
        }
        differ += a != b ? 1 : 0;
    }
    CHECK(differ > w / 2);
}

TEST_CASE("visuals: full screen shows L on the left half and R on the right half", "[visuals]")
{
    const auto halves = v::fullscreen_halves(Rect{0, 0, 1921, 1080});
    CHECK(halves.left == Rect{0, 0, 960, 1080});
    CHECK(halves.right == Rect{960, 0, 961, 1080});
    CHECK(halves.left.right() == halves.right.x); // no seam
    const auto offset = v::fullscreen_halves(Rect{100, 20, 800, 600});
    CHECK(offset.left == Rect{100, 20, 400, 600});
    CHECK(offset.right == Rect{500, 20, 400, 600});

    // A track hard left lights only the left half of one picture across the screen.
    pun::ui::ViewState s;
    s.track_count = 1;
    s.tracks[0].out_peak = {1.0f, 0.0f};
    const std::array<std::size_t, 1> lanes{0};
    const std::array<std::uint8_t, 1> colours{4};
    v::Feed feed;
    v::FeedInput in;
    in.state = &s;
    in.lanes = lanes;
    in.lane_colours = colours;
    in.now_ms = 1000.0;
    feed.update(in);
    const auto gif = white_gif();
    const Rect window{0, 0, 80, 40};
    const auto hv = v::fullscreen_halves(window);
    v::Area l;
    l.area = hv.left;
    l.image = window;
    l.mask = feed.left();
    l.brightness = 1.0f;
    v::Area r = l;
    r.area = hv.right;
    r.mask = feed.right();
    const auto lp = render_area(gif, l);
    const auto rp = render_area(gif, r);
    const auto lit = [](const std::vector<std::uint32_t>& px) {
        return static_cast<int>(std::count(px.begin(), px.end(), 0xFF000000u | v::track_rgb[4]));
    };
    CHECK(lit(lp) > 0);
    CHECK(lit(rp) == 0);
}

TEST_CASE("visuals: NO STROBE still holds with 16 layers flashing together", "[visuals][safety]")
{
    // 16 layers all jumping between silence and 0 dB at 10 Hz for 3 s.
    v::StrobeGuard g;
    v::Mask loud;
    loud.layers = v::layers_max;
    loud.level.fill(1.0f);
    v::Mask quiet = loud;
    quiet.level.fill(0.0f);
    std::vector<std::pair<double, float>> shown;
    for (double t = 0.0; t < 3000.0; t += 1000.0 / 60.0) {
        v::Mask m = std::fmod(t, 100.0) < 50.0 ? loud : quiet;
        const float wanted = v::lit_fraction(m, 100);
        const float allowed = g.admit(wanted, t);
        if (wanted > 0.0f && allowed < wanted - 1e-4f) {
            m = v::scaled(m, allowed / wanted);
        }
        // What is drawn is what the guard allowed.
        CHECK(v::lit_fraction(m, 100) == Approx(allowed).margin(1e-4));
        shown.emplace_back(t, v::lit_fraction(m, 100));
    }
    std::vector<double> rises;
    float low = 1.0f;
    for (std::size_t i = 1; i < shown.size(); ++i) {
        low = std::min(low, shown[i - 1].second);
        if (shown[i].second - low > 0.25f) {
            rises.push_back(shown[i].first);
            low = shown[i].second;
        }
    }
    REQUIRE(!rises.empty());
    for (std::size_t i = 0; i < rises.size(); ++i) {
        std::size_t in_window = 0;
        for (std::size_t j = i; j < rises.size() && rises[j] < rises[i] + 1000.0; ++j) {
            ++in_window;
        }
        CHECK(in_window <= 3);
    }
    // What the layers light matches the estimate (a full layer at the
    // jitter's mean: 80% of the area).
    int lit = 0;
    for (int y = 0; y < 100; ++y) {
        for (int x = 0; x < 100; ++x) {
            lit += v::layers_at(loud, x, y, 100) != 0u ? 1 : 0;
        }
    }
    CHECK(static_cast<float>(lit) / 10000.0f == Approx(v::lit_fraction(loud, 100)).margin(0.06));
}
