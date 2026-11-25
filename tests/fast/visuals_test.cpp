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

TEST_CASE("visuals: the 1 px mask: bars fill from the bottom, the grid dims every other pixel", "[visuals]")
{
    v::Mask m;
    m.lanes = 2;
    m.level = {};
    m.level[0] = 1.0f;
    // Lane 0 (x < 50) full: lit from the bottom (at least 60% up, the 1 px
    // jitter), on the grid at 1, off it at 0.4.
    CHECK(v::mask_value(m, 10, 99, 100, 100, 10, 100) == 1.0f);
    CHECK(v::mask_value(m, 11, 99, 100, 100, 11, 100) == Approx(v::grid_dim));
    CHECK(v::mask_value(m, 10, 40, 100, 100, 10, 40) == 1.0f);
    // Lane 1 empty: dark.
    CHECK(v::mask_value(m, 60, 99, 100, 100, 60, 100) == 0.0f);
    // A half fill: the top stays dark, the bottom lights (the 1 px jitter
    // keeps the fill between 60% and 100% of the level).
    m.level[1] = 0.5f;
    CHECK(v::mask_value(m, 60, 0, 100, 100, 60, 0) == 0.0f);
    CHECK(v::mask_value(m, 60, 99, 100, 100, 60, 100) == 1.0f);
    int lit_top = 0;
    int lit_bottom = 0;
    for (int x = 50; x < 100; ++x) {
        lit_top += v::mask_value(m, x, 49, 100, 100, x, 50) > 0.0f ? 1 : 0;
        lit_bottom += v::mask_value(m, x, 71, 100, 100, x, 72) > 0.0f ? 1 : 0;
    }
    CHECK(lit_top == 0);
    CHECK(lit_bottom == 50);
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
    n.lanes = 1;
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
    v::Mask full;
    full.lanes = 4;
    full.level.fill(1.0f);
    CHECK(v::lit_fraction(full, 100) == Approx(0.8f));
    CHECK(v::lit_fraction(v::scaled(full, 0.5f), 100) == Approx(0.4f));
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
    CHECK(v::lane_rgb(v::ColourSource::mono, 3) == v::green_rgb);
    CHECK(v::lane_rgb(v::ColourSource::palette, 3) == v::lavender_rgb);
    CHECK(v::lane_rgb(v::ColourSource::track, 1) == 0xff8a00u);
    CHECK(v::lane_rgb(v::ColourSource::track, 9) == 0xff8a00u);
    for (const auto c : v::track_rgb) {
        const int r = static_cast<int>(c >> 16);
        const int g = static_cast<int>((c >> 8) & 0xFF);
        const int b = static_cast<int>(c & 0xFF);
        CHECK_FALSE((r > 200 && g < 60 && b < 60)); // no saturated red
    }

    // Two lanes: TRACK colours; an unlit lane is the background.
    pun::ui::gif::Frames f;
    f.width = 2;
    f.height = 2;
    f.frames = {std::vector<std::uint8_t>{255, 255, 255, 255}};
    v::Area a;
    a.area = {0, 0, 4, 4};
    a.image = a.area;
    a.look = v::Look::block;
    a.mask.lanes = 2;
    a.mask.level[0] = 1.0f;
    a.mask.colour[0] = 1; // orange
    a.brightness = 1.0f;
    std::vector<std::uint32_t> px(16, 0);
    v::render(&f, 0, 0, a, px.data(), 4);
    CHECK(px[13] == 0xFFff8a00u);              // (1, 3): the bottom row, on the grid, full
    CHECK(px[15] == (0xFF000000u | v::background_rgb)); // lane 1 unlit
    CHECK(px[12] != px[13]);                   // (0, 3): off the grid, 40%
    CHECK(px[12] != (0xFF000000u | v::background_rgb));
    // No GIF: dark.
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

TEST_CASE("visuals: the feed lights the left from the input and the right from the output", "[visuals]")
{
    pun::ui::ViewState s;
    s.track_count = 2;
    s.selected = 0;
    s.tracks[1].out_peak = {1.0f, 1.0f};       // 0 dB out
    s.tracks[1].source_peak = {0.0f, 0.0f};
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
    CHECK(feed.in().lanes == 2);
    CHECK(feed.in().level[0] == Approx(1.0f)); // the keys play the selected track
    CHECK(feed.in().level[1] == 0.0f);
    CHECK(feed.in().bands == 2);
    CHECK(feed.in().band_y[0] == Approx(v::note_y(60)));
    CHECK(feed.out().level[1] == Approx(1.0f));
    CHECK(feed.out().level[0] == 0.0f);
    CHECK(feed.out().colour[1] == 1);
    CHECK(feed.in().rest == 0.0f);

    // The keys let go: the level falls in 1/16 steps (125 ms at 120 BPM).
    keys.clear();
    in.keys = keys;
    in.now_ms = 2000.0;
    feed.update(in);
    CHECK(feed.in().level[0] == Approx(1.0f));
    in.now_ms = 2130.0;
    feed.update(in);
    CHECK(feed.in().level[0] == Approx(0.75f));
    in.now_ms = 2510.0;
    feed.update(in);
    CHECK(feed.in().level[0] == 0.0f);
    CHECK(feed.in().rest > 0.0f); // nothing in: the GIF rests faintly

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
    CHECK(feed.out().spark == Approx(0.12f));
    CHECK(feed.out().step_y == Approx(4.5f / 16.0f));
    in.now_ms = 3630.0;
    feed.update(in);
    CHECK(feed.out().spark == Approx(0.09f));
    in.now_ms = 4100.0;
    feed.update(in);
    CHECK(feed.out().spark == 0.0f);

    // CALM: the masks hold until the bar line.
    s.tracks[1].out_peak = {0.0f, 0.0f};
    in.calm = true;
    in.now_ms = 4200.0;
    feed.update(in);
    CHECK(feed.out().level[1] == Approx(1.0f));
    s.transport.bar = 1;
    feed.update(in);
    CHECK(feed.out().level[1] == 0.0f);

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
    for (const char* name : {"idle", "playing", "in", "out", "calm", "crt", "block", "mono", "palette", "strip",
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
}
