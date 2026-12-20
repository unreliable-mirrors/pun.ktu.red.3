// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SHAPE's waveform (issue #82; ADR 0025, 0055): the min / max pyramid and
// its column peaks against the samples, the peaks worker, the layout at
// 1280 and 1920 (A, A/B), a sound as the waveform shows it (S, E, loop,
// snap), frames <-> x, playheads (the view state's rounds, their source
// frame, tag), the envelope's points and handles on 0055's curves, hit
// testing, dragging S / E / L / A / D / R with BAR, ZERO-X and SHIFT, the
// readout; and end to end with an engine: the zone polled into the view
// model, an edit published live, playheads of a sounding note.

#include <pun/engine/engine.hpp>
#include <pun/engine/trim_snap.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

using Catch::Approx;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Sample;
using pun::engine::SamplerZone;
using pun::engine::SoundSlot;
using pun::engine::TrimSnap;
using pun::ui::Handle;
using pun::ui::ShapeSound;

namespace {

constexpr double rate = 48000.0;

std::shared_ptr<const Sample> sine(std::int64_t frames, double hz, double amp = 0.5)
{
    std::vector<float> v(static_cast<std::size_t>(frames));
    for (std::int64_t i = 0; i < frames; ++i) {
        v[static_cast<std::size_t>(i)] = static_cast<float>(amp * std::sin(2.0 * 3.14159265358979 * hz * static_cast<double>(i) / rate));
    }
    return Sample::make_mono(rate, v);
}

// A 4-bar take at 120 BPM (8 s), shaped in BARS: BAR snap.
SamplerZone take_zone()
{
    SamplerZone z;
    z.source = sine(384000, 100.0);
    z.sample = z.source;
    z.shape.mode = pun::engine::TimeMode::bars;
    z.shape.bars = 4.0;
    z.shape.tempo_bpm = 120.0;
    return z;
}

pun::ui::Playhead head(double pos, std::uint8_t note, bool rev, bool b = false, std::uint8_t track = 0)
{
    pun::ui::Playhead h;
    h.position = pos;
    h.note = note;
    h.reverse = rev;
    h.b = b;
    h.track = track;
    return h;
}

pun::engine::Event position_event(std::uint8_t index, std::uint8_t count, double pos, std::size_t slot, std::size_t track,
                                  bool b, std::uint8_t note, bool rev)
{
    pun::engine::VoicePositionEvent v{};
    v.position = pos;
    v.voice = pun::engine::VoicePositionEvent::make_voice(slot, track, b);
    v.index = index;
    v.count = count;
    v.tape_left_ms = pun::engine::VoicePositionEvent::no_tape;
    v.note = note;
    v.reverse = rev;
    return pun::engine::Event::make_voice_position(v, 0);
}

} // namespace

TEST_CASE("shape: the min / max pyramid and its column peaks match the samples", "[ui][shape]")
{
    CHECK(pun::ui::overview_base(2000) == 1);
    CHECK(pun::ui::overview_base(1'440'000) == 16); // 30 s at 48 kHz
    CHECK(pun::ui::overview_base(50'000'000) == 16);

    // A ramp with a spike: every column's min / max is exact where columns
    // and buckets line up.
    const std::int64_t frames = 1 << 18; // 262144: base 4
    std::vector<float> l(frames), r(frames);
    for (std::int64_t i = 0; i < frames; ++i) {
        l[static_cast<std::size_t>(i)] = static_cast<float>(i) / frames - 0.5f;
        r[static_cast<std::size_t>(i)] = -l[static_cast<std::size_t>(i)] * 0.5f;
    }
    l[100000] = 0.99f;
    const auto s = Sample::make_stereo(rate, l, r);
    const auto o = pun::ui::build_overview(*s);
    REQUIRE(o.base == 4);
    CHECK(o.levels.front().size() == static_cast<std::size_t>(frames / 4));
    CHECK(o.levels.back().size() == 1);
    CHECK(o.levels.back()[0].hi == Approx(0.99f));

    const int columns = 512; // 512 frames a column: level 8
    const auto peaks = pun::ui::column_peaks(o, 0.0, static_cast<double>(frames), columns);
    REQUIRE(peaks.size() == columns);
    for (int x = 0; x < columns; ++x) {
        const std::int64_t a = static_cast<std::int64_t>(x) * frames / columns;
        const std::int64_t b = static_cast<std::int64_t>(x + 1) * frames / columns;
        float lo = 1e9f, hi = -1e9f;
        for (std::int64_t i = a; i < b; ++i) {
            lo = std::min({lo, l[static_cast<std::size_t>(i)], r[static_cast<std::size_t>(i)]});
            hi = std::max({hi, l[static_cast<std::size_t>(i)], r[static_cast<std::size_t>(i)]});
        }
        CHECK(peaks[static_cast<std::size_t>(x)].lo == lo);
        CHECK(peaks[static_cast<std::size_t>(x)].hi == hi);
    }
    // The spike shows in its column at any width.
    for (const int w : {37, 640, 960, 1440, 4000}) {
        const auto p = pun::ui::column_peaks(o, 0.0, static_cast<double>(frames), w);
        const auto c = static_cast<std::size_t>(100000.0 / frames * w);
        CHECK(p[c].hi == Approx(0.99f));
    }
    // Narrower than a bucket: the bucket under each column.
    const auto zoomed = pun::ui::column_peaks(o, 1000.0, 1010.0, 20);
    REQUIRE(zoomed.size() == 20);
    CHECK(zoomed[0].hi == Approx(r[1000])); // the bucket of frames 1000-1003, both channels
    CHECK(zoomed[0].lo == Approx(l[1000]));
    CHECK(pun::ui::column_peaks(o, 0.0, 10.0, 0).empty());
}

TEST_CASE("shape: the peaks worker computes off the message thread, once per sound and width", "[ui][shape]")
{
    pun::ui::WavePeaks peaks;
    // 30 s stereo at 48 kHz.
    const auto mono = sine(1'440'000, 220.0);
    const std::vector<float> ch(mono->channel(0), mono->channel(0) + mono->frames());
    const auto s = Sample::make_stereo(rate, ch, ch);
    CHECK(peaks.get(s, 960) == nullptr); // asked, not ready yet
    REQUIRE(peaks.wait_idle(std::chrono::seconds(10)));
    const auto a = peaks.get(s, 960);
    REQUIRE(a != nullptr);
    CHECK(a->peaks.size() == 960);
    CHECK(a->sound == s.get());
    CHECK(peaks.get(s, 960) == a); // kept
    // Another width: columns only, the overview is kept.
    CHECK(peaks.get(s, 1440) == nullptr);
    REQUIRE(peaks.wait_idle(std::chrono::seconds(10)));
    REQUIRE(peaks.get(s, 1440) != nullptr);
    const auto st = peaks.stats();
    CHECK(st.overviews == 1);
    CHECK(st.columns == 2);
    CHECK(st.last_columns_ms < 50.0);
    INFO("30 s stereo overview: " << st.last_overview_ms << " ms");
    CHECK(st.last_overview_ms < 2000.0);
}

TEST_CASE("shape: the layout at 1280 and 1920, lanes, one lane and pages", "[ui][shape]")
{
    using namespace pun::ui::shape;
    using pun::ui::ShapeMode;
    // Issue #444 (ADR 0466). 1920 with the bottom row at 220: the 1440 x 652
    // column; A's lane over B's (both always, B's empty without a B), each a
    // wave over its band, the zones side by side under them.
    for (const bool b : {false, true}) {
        const auto l = pun::ui::layout_shape(1440, 652, b);
        CHECK(l.mode == ShapeMode::lanes);
        CHECK(l.shown(0));
        CHECK(l.shown(1));
        CHECK(l.lanes[0].frame.y == header_h);
        CHECK(l.lanes[1].frame.y == l.lanes[0].frame.bottom() + lane_gap);
        CHECK(l.lanes[0].frame.h == l.lanes[1].frame.h);
        CHECK(l.lanes[0].frame.h >= min_two_lane_h);
        CHECK(l.lanes[0].band.h == band_h);
        CHECK(l.lanes[0].band.bottom() == l.lanes[0].frame.bottom());
        CHECK(l.strips[0].bottom_tabs.bottom() <= l.lanes[0].band.y);
        CHECK(l.strips[0].top_tabs.h == tab);
        CHECK(l.strips[0].wave.y == l.strips[0].overview.bottom() + overview_gap);
        CHECK(l.strips[0].wave.h >= min_wave_h_ab - overview_h - overview_gap);
        // The A/B column at the left, as tall as both lanes.
        CHECK(l.ab.x == pad);
        CHECK(l.ab.w == ab_w);
        CHECK(l.ab.y == header_h);
        CHECK(l.ab.bottom() == l.lanes[1].frame.bottom());
        CHECK(l.strips[0].wave.x > l.ab.right());
        // SOURCE at the left, TRACK at the right, 3 rows of 62.
        CHECK(l.source.x == pad);
        CHECK(l.track.right() == 1440 - pad);
        CHECK(l.source.w == grid_w);
        CHECK(l.source.h == 3 * grid_row + 2 * grid_gap);
        CHECK(l.source.bottom() + grid_bottom <= 652);
        CHECK(l.source.right() < l.track.x);
        CHECK(l.rows[0] > l.lanes[1].frame.bottom());
        CHECK(l.zone_rows == 3);
        CHECK(l.readout.empty()); // the bands read
        // Issue #467 (ADR 0491): the compact band (48), the name and the
        // readout on one line in it; full screen keeps the zones' 6 px gaps
        // and the waves get 64 px each (the tabs' 88 and the band aside).
        CHECK(band_h == 48);
        CHECK(l.lanes[0].frame.h == 200);
        CHECK(l.lanes[0].frame.h - band_h - 2 * tab == 64);
        CHECK(l.rows[1] - l.rows[0] == grid_row + grid_gap);
        CHECK(l.lanes[0].name.y == l.lanes[0].band.y + (band_h - label_line_h) / 2);
        CHECK(l.lanes[0].info.y == l.lanes[0].name.y);
        CHECK(l.lanes[0].name.x >= l.lanes[0].band.x);
        CHECK(l.lanes[0].name.bottom() <= l.lanes[0].band.bottom());
    }
    // Issue #467 (ADR 0491): maximised at 1920 x 1080 (the window's inside
    // 1920 x 1009, bottom row 220): SHAPE 1440 x 581, both lanes, 170 each
    // (a 34 px wave), the zones' row gaps squeezed to 0.
    {
        pun::ui::FrameOptions o;
        o.width = 1920;
        o.height = 1009;
        const auto f = pun::ui::layout_frame(o);
        CHECK(f.sound.w == 1440);
        CHECK(f.sound.h == 581);
        for (const bool b : {false, true}) {
            const auto l = pun::ui::layout_shape(f.sound.w, f.sound.h, b);
            INFO("has_b " << b);
            CHECK(l.mode == ShapeMode::lanes);
            CHECK(l.shown(0));
            CHECK(l.shown(1));
            CHECK(l.lanes[0].frame.h == min_two_lane_h);
            CHECK(l.lanes[1].frame.h == min_two_lane_h);
            CHECK(l.lanes[0].frame.h - band_h - 2 * tab == min_wave_h_ab);
            CHECK(l.strips[0].wave.h > 0);
            CHECK(l.strips[1].bottom_tabs.bottom() <= l.lanes[1].band.y);
            CHECK(l.rows[1] - l.rows[0] == grid_row);
            CHECK(l.rows[2] - l.rows[1] == grid_row);
            CHECK(l.source.h == 3 * grid_row);
            CHECK(l.rows[0] > l.lanes[1].frame.bottom());
            CHECK(l.source.bottom() + grid_bottom <= f.sound.h);
            CHECK(l.zone_rows == 3);
        }
        // Between 581 and 652 the gaps grow back to 6 before the lanes do.
        for (int h = 581; h <= 652; ++h) {
            const auto l = pun::ui::layout_shape(1440, h, true);
            INFO("h " << h);
            CHECK(l.mode == ShapeMode::lanes);
            CHECK(l.lanes[0].frame.h >= min_two_lane_h);
            CHECK(l.rows[1] - l.rows[0] >= grid_row);
            CHECK(l.rows[1] - l.rows[0] <= grid_row + grid_gap);
            CHECK(l.source.bottom() + grid_bottom <= h);
            if (l.lanes[0].frame.h > min_two_lane_h) {
                CHECK(l.rows[1] - l.rows[0] == grid_row + grid_gap);
            }
        }
        // Too short for two lanes even squeezed: one lane.
        CHECK(pun::ui::layout_shape(1440, 32 + 6 + 2 * min_two_lane_h + 6 + zone_h - 2 * grid_gap - 1, true).mode ==
              ShapeMode::lane);
    }
    // 1920 with the bottom row at 64: the lanes taller, the zones the same.
    const auto tall = pun::ui::layout_shape(1440, 808, true);
    CHECK(tall.mode == ShapeMode::lanes);
    CHECK(tall.lanes[0].frame.h > pun::ui::layout_shape(1440, 652, true).lanes[0].frame.h);
    CHECK(tall.strips[0].wave.h <= max_wave_h);
    // 1920 with the bottom row at 400: the edited sound's lane alone.
    for (const auto edited : {SoundSlot::a, SoundSlot::b}) {
        const auto one = pun::ui::layout_shape(1440, 472, true, edited);
        const std::size_t i = edited == SoundSlot::b ? 1 : 0;
        CHECK(one.mode == ShapeMode::lane);
        CHECK(one.shown(i));
        CHECK_FALSE(one.shown(1 - i));
        CHECK(one.lanes[i].frame.y == header_h);
        CHECK(one.lanes[1 - i].frame.empty());
        CHECK(one.ab.h == one.lanes[i].frame.h);
        CHECK(one.source.bottom() + grid_bottom <= 472);
    }
    // Without a B, B can't be the lane shown.
    CHECK(pun::ui::layout_shape(1440, 472, false, SoundSlot::b).shown(0));
    // 1280: the 960 x 372 column: the strip, and one zone a page (3 rows).
    const auto p = pun::ui::layout_shape(960, 372, true);
    CHECK(p.mode == ShapeMode::pages);
    CHECK(p.shown(0));
    CHECK_FALSE(p.shown(1));
    CHECK(p.zone_rows == 3);
    CHECK(p.lanes[0].band.empty());
    CHECK(p.lanes[0].frame.h >= min_strip_h);
    CHECK(p.track.empty());
    CHECK(p.source.x == pad);
    CHECK(p.page_tiles.right() == 960 - pad);
    CHECK(p.source.right() < p.page_tiles.x);
    CHECK(p.source.bottom() + grid_bottom <= 372);
    CHECK_FALSE(p.readout.empty());
    CHECK(p.readout.bottom() <= p.strips[0].bottom_tabs.bottom());
    // Short blocks (ADR 0116; a MIDI FX detail open): the rows' gaps go, then
    // a page holds fewer rows; the strip keeps its tabs and a wave.
    for (const int h : {372, 368, 340, 312, 300, 250, 200}) {
        const auto s = pun::ui::layout_shape(960, h, true);
        INFO("960 x " << h);
        CHECK(s.mode == ShapeMode::pages);
        CHECK(s.strips[0].bottom_tabs.bottom() - s.strips[0].top_tabs.y >= min_strip_h);
        CHECK(s.strips[0].wave.h > 0);
        if (!s.source.empty()) {
            CHECK(s.source.bottom() <= h);
            CHECK(s.zone_rows >= 1);
        }
    }
    CHECK(pun::ui::layout_shape(960, 312, true).zone_rows < 3);
    // 1920 with a MIDI FX detail and the bottom row at 400: 312 px, pages.
    CHECK(pun::ui::layout_shape(1440, 312, true).mode == ShapeMode::pages);
}

TEST_CASE("shape: the compact band, its keys 44 px with captions inside, none at 1280", "[ui][shape]")
{
    // Issue #467 (ADR 0491).
    using pun::ui::ShapeCtl;
    using pun::ui::ShapeMode;
    pun::ui::ShapeSoundView sv;
    sv.b = true;
    for (const int h : {581, 652}) {
        INFO("1440 x " << h);
        const auto l = pun::ui::layout_shape_controls({0, 0, 1440, h}, 0, pun::ui::EnvView::amp, sv);
        REQUIRE(l.shape.mode == ShapeMode::lanes);
        const auto check_key = [&](ShapeCtl c, std::size_t lane) {
            const auto i = static_cast<std::size_t>(c);
            const auto& band = l.shape.lanes[lane].band;
            INFO(pun::ui::shape_ctl_spec(c).name);
            REQUIRE(l.shown[i]);
            CHECK(l.in_band[i]);
            CHECK(l.rects[i].h == 44);
            CHECK(l.rects[i].w >= 44);
            CHECK(l.rects[i].y == band.y + pun::ui::shape::band_key_y);
            CHECK(l.rects[i].bottom() <= band.bottom());
            CHECK(pun::ui::shape_ctl_key(l, c) == l.rects[i]);
            CHECK(l.rects[i].y >= l.shape.strips[lane].bottom_tabs.bottom()); // clear of the L tabs
        };
        for (const auto c : {ShapeCtl::rec_into_a, ShapeCtl::keep_into_a_1, ShapeCtl::keep_into_a_4, ShapeCtl::load_into_a,
                             ShapeCtl::osc_into_a}) {
            check_key(c, 0);
        }
        for (const auto c : {ShapeCtl::rec_into_b, ShapeCtl::keep_into_b_2, ShapeCtl::osc_into_b, ShapeCtl::b_offset,
                             ShapeCtl::remove_b}) {
            check_key(c, 1);
        }
        CHECK(pun::ui::shape_band_caption(ShapeCtl::keep_into_a_2) == "KEEP");
        CHECK(pun::ui::shape_band_caption(ShapeCtl::osc_into_b) == "SPEECH");
        CHECK(pun::ui::shape_band_caption(ShapeCtl::b_offset) == "B OFFSET");
        CHECK(pun::ui::shape_band_caption(ShapeCtl::rec_into_a).empty());
        CHECK(pun::ui::shape_band_caption(ShapeCtl::remove_b).empty());
        // The zones' controls keep their label lines.
        CHECK_FALSE(l.in_band[static_cast<std::size_t>(ShapeCtl::attack)]);
        CHECK(pun::ui::shape_ctl_key(l, ShapeCtl::attack).h == 44);
    }
    // The osc strip in the band is the 44 px row (no label line).
    {
        const auto l = pun::ui::layout_shape_controls({0, 0, 1440, 581}, 0, pun::ui::EnvView::amp, sv);
        const auto s = pun::ui::layout_osc_strip(l, {0, 0, 1440, 581}, SoundSlot::b);
        REQUIRE_FALSE(s.empty());
        CHECK_FALSE(s.label);
        CHECK(s.osc.h == 44);
        CHECK(s.osc.y == l.rects[static_cast<std::size_t>(ShapeCtl::osc_into_b)].y);
    }
    // No B: REMOVE B's NO B ghost is the key alone.
    {
        const auto l = pun::ui::layout_shape_controls({0, 0, 1440, 581}, 0, pun::ui::EnvView::amp, {});
        const auto it = std::find_if(l.ghosts.begin(), l.ghosts.end(),
                                     [](const pun::ui::ShapeGhost& g) { return g.reason == "NO B"; });
        REQUIRE(it != l.ghosts.end());
        CHECK(it->in_band);
        CHECK(it->rect.h == 44);
    }
    // 1280: the A·B page keeps its label line.
    {
        const auto l = pun::ui::layout_shape_controls({0, 0, 960, 372}, 0, pun::ui::EnvView::amp, sv);
        REQUIRE(l.shape.mode == ShapeMode::pages);
        const auto i = static_cast<std::size_t>(ShapeCtl::keep_into_a_1);
        REQUIRE(l.shown[i]);
        CHECK_FALSE(l.in_band[i]);
        CHECK(l.rects[i].h == pun::ui::shape_ctl::row_h);
    }
}

TEST_CASE("shape: a sound as the waveform shows it: S, E, the loop, the snap; frames and x", "[ui][shape]")
{
    auto z = take_zone();
    z.shape.start = 12000;
    z.shape.end = 372000;
    z.loop.on = true;
    z.loop.start = 288000;
    z.loop.end = -1; // E
    const auto a = pun::ui::shape_sound(z, SoundSlot::a);
    CHECK(a.present);
    CHECK(a.shapeable);
    CHECK(a.frames == 384000);
    CHECK(a.start == 12000);
    CHECK(a.end == 372000);
    CHECK(a.loop_on);
    CHECK(a.loop_start == 288000);
    CHECK(a.loop_end == 372000);
    CHECK(a.snap == TrimSnap::sixteenth);
    CHECK_FALSE(pun::ui::shape_sound(z, SoundSlot::b).present);

    auto file = z;
    file.shape.mode = pun::engine::TimeMode::seconds; // in S: ZERO-X (0112)
    CHECK(pun::ui::shape_sound(file, SoundSlot::a).snap == TrimSnap::zero_x);

    // A sound without a source (the test tone): drawn, not shapeable.
    SamplerZone tone;
    tone.sample = sine(96000, 440.0);
    const auto t = pun::ui::shape_sound(tone, SoundSlot::a);
    CHECK(t.present);
    CHECK_FALSE(t.shapeable);
    CHECK(t.start == 0);
    CHECK(t.end == 96000);

    const pun::ui::Rect wave{10, 76, 940, 130};
    CHECK(pun::ui::frame_x(wave, 384000, 0.0) == Approx(10.0));
    CHECK(pun::ui::frame_x(wave, 384000, 384000.0) == Approx(950.0));
    CHECK(pun::ui::x_frame(wave, 384000, pun::ui::frame_x(wave, 384000, 123456.0)) == Approx(123456.0));
}

TEST_CASE("shape: playheads fold per round; their source frame, tag and sound", "[ui][shape]")
{
    pun::ui::ViewState s;
    // A round of three: shown once its last event is in.
    CHECK(pun::ui::fold_event(s, position_event(0, 3, 100.0, 4, 0, false, 60, false)) == pun::ui::dirty_none);
    CHECK(pun::ui::fold_event(s, position_event(1, 3, 200.0, 4, 0, true, 60, false)) == pun::ui::dirty_none);
    CHECK(s.playheads.count == 0);
    CHECK(pun::ui::fold_event(s, position_event(2, 3, 300.0, 7, 2, false, 67, true)) == pun::ui::dirty_playheads);
    REQUIRE(s.playheads.count == 3);
    CHECK(s.playheads.shown[1].b);
    CHECK(s.playheads.shown[1].slot == 4);
    CHECK(s.playheads.shown[2].track == 2);
    CHECK(s.playheads.shown[2].reverse);
    CHECK(pun::ui::playheads_of(s.playheads, 0, SoundSlot::a).size() == 1);
    CHECK(pun::ui::playheads_of(s.playheads, 0, SoundSlot::b).size() == 1);
    CHECK(pun::ui::playheads_of(s.playheads, 2, SoundSlot::a).size() == 1);
    // A round with an event missing is not shown; the last full one stays.
    (void)pun::ui::fold_event(s, position_event(0, 2, 150.0, 4, 0, false, 60, false));
    CHECK(pun::ui::fold_event(s, position_event(1, 3, 250.0, 4, 0, false, 60, false)) == pun::ui::dirty_none);
    CHECK(s.playheads.count == 3);
    // The last voice ended.
    CHECK(pun::ui::fold_event(s, position_event(0, 0, 0.0, 0, 0, false, 0, false)) == pun::ui::dirty_playheads);
    CHECK(s.playheads.count == 0);

    CHECK(pun::ui::playhead_tag(head(0, 60, false)) == "C3 >");
    CHECK(pun::ui::playhead_tag(head(0, 67, true)) == "< G3");

    // Positions are frames of the shaped sound: S + pos x (E - S) / frames.
    auto z = take_zone();
    z.shape.mode = pun::engine::TimeMode::speed;
    z.shape.speed = 2.0;
    z.shape.start = 48000;
    z.shape.end = 144000; // 96000 source frames -> 48000 shaped
    const auto a = pun::ui::shape_sound(z, SoundSlot::a);
    REQUIRE(a.readout.frames == 48000);
    CHECK(pun::ui::playhead_frame(a, 0.0) == Approx(48000.0));
    CHECK(pun::ui::playhead_frame(a, 24000.0) == Approx(96000.0));
    CHECK(pun::ui::playhead_frame(a, 48000.0) == Approx(144000.0));
}

TEST_CASE("shape: the envelope on the wave follows 0055's curves; A, D, R handles", "[ui][shape]")
{
    auto z = take_zone(); // 8 s at speed 1
    z.amp.attack_seconds = 0.5;
    z.amp.decay_seconds = 1.0;
    z.amp.sustain_level = 0.5f;
    z.amp.release_seconds = 2.0;
    const auto a = pun::ui::shape_sound(z, SoundSlot::a);
    const auto g = pun::ui::envelope_geometry(z.amp, a, 24);
    CHECK(g.a[0] == Approx(0.5 * rate));
    CHECK(g.a[1] == 1.0);
    CHECK(g.d[0] == Approx(1.5 * rate));
    CHECK(g.d[1] == Approx(0.5));
    CHECK(g.note_off_seconds == Approx(6.0)); // the release ends at E (8 s)
    CHECK(g.r[0] == Approx(6.0 * rate));
    CHECK(g.points.front()[1] == 0.0);
    CHECK(g.points.back()[0] == Approx(8.0 * rate));
    CHECK(g.points.back()[1] == Approx(0.0).margin(1e-12));
    // Half-way through the decay (p = 0.5): S + (1 - S) curve(0.5).
    bool found = false;
    for (const auto& p : g.points) {
        if (std::abs(p[0] - 1.0 * rate) < 1.0) {
            CHECK(p[1] == Approx(0.5 + 0.5 * pun::engine::AmpEnvelope::curve(0.5)));
            found = true;
        }
    }
    CHECK(found);

    // A release longer than what is left: the note off at the end of the decay.
    z.amp.release_seconds = 20.0;
    CHECK(pun::ui::envelope_geometry(z.amp, a).note_off_seconds == Approx(1.5));
    // At speed 2 a played second is twice the source frames.
    z.shape.mode = pun::engine::TimeMode::speed;
    z.shape.speed = 2.0;
    const auto fast = pun::ui::shape_sound(z, SoundSlot::a);
    CHECK(pun::ui::envelope_geometry(z.amp, fast).a[0] == Approx(0.5 * rate * 2.0));

    const pun::ui::Rect wave{0, 100, 900, 108};
    CHECK(pun::ui::level_y(wave, 1.0) == Approx(104.0));
    CHECK(pun::ui::level_y(wave, 0.0) == Approx(204.0));
    CHECK(pun::ui::y_level(wave, pun::ui::level_y(wave, 0.3)) == Approx(0.3));
    CHECK(pun::ui::y_level(wave, -50.0) == 1.0);
}

TEST_CASE("shape: the envelope past E, loop off: cut at E, the handles past it, the CUT AT E tag (ADR 0134)",
          "[ui][shape]")
{
    auto z = take_zone(); // 8 s
    z.shape.mode = pun::engine::TimeMode::speed;
    z.shape.speed = 1.0;
    z.shape.start = 0;
    z.shape.end = 288000; // E at 6 s, 2 s of the sound past it
    z.amp.attack_seconds = 0.5;
    z.amp.decay_seconds = 1.0;
    z.amp.sustain_level = 0.5f;
    z.amp.release_seconds = 2.0;
    const auto a = pun::ui::shape_sound(z, SoundSlot::a);
    REQUIRE(a.end == 288000);
    const double E = 288000.0;

    // The release ends at E: not cut.
    const auto inside = pun::ui::envelope_geometry(z.amp, a);
    CHECK_FALSE(inside.cut);
    CHECK(inside.points.back()[0] == Approx(E));
    const pun::ui::Rect wave{0, 100, 900, 108};
    CHECK_FALSE(pun::ui::cut_tag_rect(wave, a.view, inside, 60).has_value());

    // A release longer than what is left: the note off at the end of the
    // decay (1.5 s), the release runs to 21.5 s; E cuts it.
    z.amp.release_seconds = 20.0;
    const auto rel = pun::ui::envelope_geometry(z.amp, a);
    REQUIRE(rel.cut);
    CHECK(rel.cut_at[0] == Approx(E));
    CHECK(rel.cut_at[1] == Approx(0.5 * pun::engine::AmpEnvelope::curve(4.5 / 20.0)).margin(0.02));
    REQUIRE(rel.cut_index < rel.points.size());
    CHECK(rel.points[rel.cut_index] == rel.cut_at);
    for (std::size_t k = 0; k < rel.points.size(); ++k) {
        CHECK((k <= rel.cut_index ? rel.points[k][0] <= E : rel.points[k][0] > E));
    }
    CHECK(rel.points.size() == pun::ui::envelope_geometry(z.amp, [&] {
                                   auto looped = a;
                                   looped.loop_on = true;
                                   return looped;
                               }()).points.size() + 1);
    CHECK_FALSE(pun::ui::past_e(rel, rel.a));
    CHECK_FALSE(pun::ui::past_e(rel, rel.d));
    CHECK_FALSE(pun::ui::past_e(rel, rel.r)); // the release starts at 1.5 s

    // An attack past E: cut on its straight rise (6 / 10 of the way up), every
    // handle past E.
    z.amp.attack_seconds = 10.0;
    const auto swell = pun::ui::envelope_geometry(z.amp, a);
    REQUIRE(swell.cut);
    CHECK(swell.cut_index == 1);
    CHECK(swell.cut_at[1] == Approx(0.6));
    CHECK(pun::ui::past_e(swell, swell.a));
    CHECK(pun::ui::past_e(swell, swell.d));
    CHECK(pun::ui::past_e(swell, swell.r));

    // The tag: past E's line, centred on the cut's level, inside the wave.
    const double ex = pun::ui::frame_x(wave, a.view, E);
    const auto tag = pun::ui::cut_tag_rect(wave, a.view, swell, 60);
    REQUIRE(tag.has_value());
    CHECK(tag->w == 70);
    CHECK(tag->h == pun::ui::shape::tag_h);
    CHECK(tag->x == static_cast<int>(std::lround(ex)) + 4);
    CHECK(tag->y + tag->h / 2 == Approx(pun::ui::level_y(wave, 0.6)).margin(1.0));
    // E near the wave's right edge: the tag before the line.
    const pun::ui::WaveView near_e{E - 380000.0, E + 2000.0};
    const auto left = pun::ui::cut_tag_rect(wave, near_e, swell, 60);
    REQUIRE(left.has_value());
    CHECK(left->right() <= static_cast<int>(std::lround(pun::ui::frame_x(wave, near_e, E))) - 4);
    // A cut at the top or the bottom stays inside the wave.
    auto top = swell;
    top.cut_at[1] = 1.0;
    CHECK(pun::ui::cut_tag_rect(wave, a.view, top, 60)->y == wave.y);
    top.cut_at[1] = 0.0;
    CHECK(pun::ui::cut_tag_rect(wave, a.view, top, 60)->bottom() == wave.bottom());
    // Zoomed with E out of view: no tag.
    CHECK_FALSE(pun::ui::cut_tag_rect(wave, pun::ui::WaveView{0.0, 96000.0}, swell, 60).has_value());
    CHECK_FALSE(pun::ui::cut_tag_rect(wave, pun::ui::WaveView{300000.0, 384000.0}, swell, 60).has_value());

    // The loop on: drawn as before, not cut, no tag.
    auto looped = a;
    looped.loop_on = true;
    const auto held = pun::ui::envelope_geometry(z.amp, looped);
    CHECK_FALSE(held.cut);
    CHECK_FALSE(pun::ui::past_e(held, held.a));
    CHECK_FALSE(pun::ui::cut_tag_rect(wave, a.view, held, 60).has_value());

    // The readout while dragging an envelope handle: " · CUT AT E" while cut.
    z.amp.attack_seconds = 2.0;
    const std::array<pun::ui::ShapeSound, 2> sounds{a, {}};
    using pun::ui::Handle;
    CHECK(pun::ui::shape_readout(z, sounds, {Handle::attack, SoundSlot::a}, false) ==
          "ATTACK  2.000 S \xc2\xb7 CUT AT E");
    CHECK(pun::ui::shape_readout(z, sounds, {Handle::release, SoundSlot::a}, false) ==
          "RELEASE  20.000 S, SUSTAIN 0.50 \xc2\xb7 CUT AT E");
    CHECK(pun::ui::shape_readout(z, sounds, {Handle::end, SoundSlot::a}, false).find("CUT AT E") == std::string::npos);
    CHECK(pun::ui::shape_readout(z, sounds, {}, false).find("CUT AT E") == std::string::npos);
    const std::array<pun::ui::ShapeSound, 2> held_sounds{looped, {}};
    CHECK(pun::ui::shape_readout(z, held_sounds, {Handle::attack, SoundSlot::a}, false) == "ATTACK  2.000 S");
    z.amp.attack_seconds = 0.5;
    z.amp.release_seconds = 2.0;
    CHECK(pun::ui::shape_readout(z, sounds, {Handle::attack, SoundSlot::a}, false) == "ATTACK  0.500 S");

    // The demo states.
    const auto cut = pun::ui::parse_shape_demo("cut");
    REQUIRE(cut.has_value());
    const auto demo = pun::ui::demo_shape_zone(*cut, rate);
    const auto da = pun::ui::shape_sound(demo, SoundSlot::a);
    const auto dg = pun::ui::envelope_geometry(demo.amp, da);
    CHECK(dg.cut);
    CHECK(pun::ui::past_e(dg, dg.d));
    CHECK(pun::ui::in_view(pun::ui::fit_view(da), dg.d[0])); // drawn dim in the fitted view
    CHECK(pun::ui::parse_shape_demo("cutdrag-zoom")->drag == Handle::decay);
}

TEST_CASE("shape: what a press grabs: S / E tabs, L tabs with the loop on, the envelope's handles", "[ui][shape]")
{
    auto z = take_zone();
    z.shape.start = 48000;  // 1 s
    z.shape.end = 336000;   // 7 s
    z.shape.bars = 3.0;     // 6 s in 3 bars: speed 1
    z.amp.attack_seconds = 1.0;
    z.amp.decay_seconds = 1.0;
    z.amp.sustain_level = 0.5f;
    z.amp.release_seconds = 1.0;
    const auto layout = pun::ui::layout_shape(960, 372, false);
    const pun::ui::Rect bounds{10, 0, 940, 372};
    std::array<ShapeSound, 2> sounds{pun::ui::shape_sound(z, SoundSlot::a), ShapeSound{}};
    const auto& strip = layout.strips[0];
    const auto x_of = [&](double f) { return static_cast<int>(std::lround(pun::ui::frame_x(strip.wave, 384000, f))); };
    const int top = strip.top_tabs.y + 20;
    const int bottom = strip.bottom_tabs.y + 20;

    CHECK(pun::ui::hit_handle(layout, sounds, z.amp, x_of(48000), top, bounds).handle == Handle::start);
    CHECK(pun::ui::hit_handle(layout, sounds, z.amp, x_of(336000) + 15, top, bounds).handle == Handle::end);
    CHECK(pun::ui::hit_handle(layout, sounds, z.amp, x_of(192000), top, bounds).handle == Handle::none);
    CHECK(pun::ui::hit_handle(layout, sounds, z.amp, x_of(288000), bottom, bounds).handle == Handle::none); // loop off

    z.loop.on = true;
    z.loop.start = 240000;
    sounds[0] = pun::ui::shape_sound(z, SoundSlot::a);
    CHECK(pun::ui::hit_handle(layout, sounds, z.amp, x_of(240000), bottom, bounds).handle == Handle::loop_start);
    CHECK(pun::ui::hit_handle(layout, sounds, z.amp, x_of(336000), bottom, bounds).handle == Handle::loop_end);

    // The envelope: A at 1 s after S, full level; D at 2 s, R at 6 s on the sustain.
    const auto y_of = [&](double level) { return static_cast<int>(std::lround(pun::ui::level_y(strip.wave, level))); };
    CHECK(pun::ui::hit_handle(layout, sounds, z.amp, x_of(96000), y_of(1.0), bounds).handle == Handle::attack);
    CHECK(pun::ui::hit_handle(layout, sounds, z.amp, x_of(144000) + 10, y_of(0.5) - 10, bounds).handle ==
          Handle::decay);
    CHECK(pun::ui::hit_handle(layout, sounds, z.amp, x_of(288000), y_of(0.5), bounds).handle == Handle::release);

    // Not shapeable (no source): no tabs.
    SamplerZone tone;
    tone.sample = z.source;
    std::array<ShapeSound, 2> fixed{pun::ui::shape_sound(tone, SoundSlot::a), ShapeSound{}};
    CHECK(pun::ui::hit_handle(layout, fixed, tone.amp, x_of(0) + 5, top, bounds).handle == Handle::none);

    // A tab at the very start stays inside the block (here a block whose
    // edge is just right of the wave's start).
    const pun::ui::Rect edge{strip.wave.x + 4, 0, 900, 372};
    const auto r = pun::ui::tab_rect(strip, 384000, 0.0, true, edge);
    CHECK(r.x == edge.x);
    CHECK(r.w == pun::ui::shape::tab);
}

TEST_CASE("shape: dragging S, E and L is free; SHIFT lands on 1/16 or ZERO-X; A, D, R and S", "[ui][shape]")
{
    const auto z = take_zone(); // a bar = 96000 frames, a 1/16 = 6000 (ADR 0126)
    // Free by default: the frame given.
    auto s = pun::ui::drag_handle(z, SoundSlot::a, Handle::start, 100000.0, 0.0, false);
    CHECK(s.shape.start == 100000);
    // SHIFT: the nearest 1/16, not the bar line.
    s = pun::ui::drag_handle(z, SoundSlot::a, Handle::start, 100000.0, 0.0, true);
    CHECK(s.shape.start == 102000);
    s = pun::ui::drag_handle(z, SoundSlot::a, Handle::start, 98000.0, 0.0, true);
    CHECK(s.shape.start == 96000);
    // SPEED snaps to 1/16 as well.
    auto speed = z;
    speed.shape.mode = pun::engine::TimeMode::speed;
    CHECK(pun::ui::drag_handle(speed, SoundSlot::a, Handle::start, 100000.0, 0.0, true).shape.start == 102000);
    // S never reaches E.
    auto e = z;
    e.shape.end = 192000;
    s = pun::ui::drag_handle(e, SoundSlot::a, Handle::start, 300000.0, 0.0, false);
    CHECK(s.shape.start == 191999);
    // E on 1/16 with SHIFT, and never before S.
    e = pun::ui::drag_handle(z, SoundSlot::a, Handle::end, 290000.0, 0.0, true);
    CHECK(e.shape.end == 288000);
    e = pun::ui::drag_handle(z, SoundSlot::a, Handle::end, 296000.0, 0.0, true);
    CHECK(e.shape.end == 294000);
    e = pun::ui::drag_handle(z, SoundSlot::a, Handle::end, 290000.0, 0.0, false);
    CHECK(e.shape.end == 290000);
    auto e2 = z;
    e2.shape.start = 96000;
    e = pun::ui::drag_handle(e2, SoundSlot::a, Handle::end, -500.0, 0.0, false);
    CHECK(e.shape.end == 96001);
    // The rest of the zone is unchanged.
    CHECK(e.source == z.source);
    CHECK(e.shape.bars == z.shape.bars);

    // ZERO-X with SHIFT for a sound in S: S lands on a zero crossing of the
    // 100 Hz sine (every 240 frames); without SHIFT, free.
    auto file = z;
    file.shape.mode = pun::engine::TimeMode::seconds;
    s = pun::ui::drag_handle(file, SoundSlot::a, Handle::start, 1000.0, 0.0, true);
    CHECK(s.shape.start == pun::engine::snap_trim_point(*z.source, 1000, TrimSnap::zero_x));
    CHECK(s.shape.start % 240 <= 1);
    CHECK(pun::ui::drag_handle(file, SoundSlot::a, Handle::start, 1000.0, 0.0, false).shape.start == 1000);

    // L: inside S..E, at least 64 frames long; the loop's other end is kept.
    auto l = z;
    l.loop.on = true;
    l.loop.start = 192000;
    l.shape.start = 48000;
    auto moved = pun::ui::drag_handle(l, SoundSlot::a, Handle::loop_start, 10.0, 0.0, false);
    CHECK(moved.loop.start == 48000);
    CHECK(moved.loop.end == 384000);
    moved = pun::ui::drag_handle(l, SoundSlot::a, Handle::loop_start, 383990.0, 0.0, false);
    CHECK(moved.loop.start == 384000 - 64);
    moved = pun::ui::drag_handle(l, SoundSlot::a, Handle::loop_end, 250000.0, 0.0, true);
    CHECK(moved.loop.end == 252000); // 1/16
    moved = pun::ui::drag_handle(l, SoundSlot::a, Handle::loop_end, 250000.0, 0.0, false);
    CHECK(moved.loop.end == 250000); // free
    moved = pun::ui::drag_handle(l, SoundSlot::a, Handle::loop_end, 0.0, 0.0, false);
    CHECK(moved.loop.end == 192000 + 64);
    // The loop off: L does nothing.
    CHECK(pun::ui::drag_handle(z, SoundSlot::a, Handle::loop_end, 1000.0, 0.0, false).loop == z.loop);

    // The envelope: A, D (and S), R (and S), clamped to 0..30 s.
    auto env = z;
    env.amp.attack_seconds = 0.1;
    auto a = pun::ui::drag_handle(env, SoundSlot::a, Handle::attack, 0.25 * rate, 0.0, false);
    CHECK(a.amp.attack_seconds == Approx(0.25));
    a = pun::ui::drag_handle(env, SoundSlot::a, Handle::attack, -5000.0, 0.0, false);
    CHECK(a.amp.attack_seconds == 0.0);
    auto d = pun::ui::drag_handle(env, SoundSlot::a, Handle::decay, 1.1 * rate, 0.7, false);
    CHECK(d.amp.decay_seconds == Approx(1.0));
    CHECK(d.amp.sustain_level == Approx(0.7f));
    auto r = pun::ui::drag_handle(env, SoundSlot::a, Handle::release, 5.0 * rate, 1.4, false);
    CHECK(r.amp.release_seconds == Approx(3.0)); // E (8 s) - 5 s
    CHECK(r.amp.sustain_level == 1.0f);
    CHECK(r.shape == env.shape);

    // B's handles move B only.
    auto ab = z;
    ab.b.source = sine(96000, 50.0);
    ab.b.sample = ab.b.source;
    ab.b.shape.mode = pun::engine::TimeMode::seconds;
    auto bm = pun::ui::drag_handle(ab, SoundSlot::b, Handle::start, 5000.0, 0.0, false);
    CHECK(bm.b.shape.start == 5000);
    CHECK(bm.shape.start == 0);
    // Without a source nothing moves.
    SamplerZone tone;
    tone.sample = z.source;
    CHECK(pun::ui::drag_handle(tone, SoundSlot::a, Handle::start, 5000.0, 0.0, true).shape.start == 0);
}

TEST_CASE("shape: the readout under the wave, the snap box, times and bars", "[ui][shape]")
{
    CHECK(pun::ui::time_text(0.0) == "00:00.000");
    CHECK(pun::ui::time_text(4.25) == "00:04.250");
    CHECK(pun::ui::time_text(75.5) == "01:15.500");
    // ADR 0126: FREE; with SHIFT, the sound's snap.
    CHECK(pun::ui::snap_text(TrimSnap::sixteenth, false) == "SNAP: FREE");
    CHECK(pun::ui::snap_text(TrimSnap::zero_x, false) == "SNAP: FREE");
    CHECK(pun::ui::snap_text(TrimSnap::sixteenth, true) == "SNAP: 1/16");
    CHECK(pun::ui::snap_text(TrimSnap::zero_x, true) == "SNAP: ZERO-X");

    auto z = take_zone();
    z.shape.start = 96000;
    z.shape.bars = 3.0;
    const std::array<ShapeSound, 2> sounds{pun::ui::shape_sound(z, SoundSlot::a), ShapeSound{}};
    CHECK(pun::ui::bar_position_text(sounds[0], 96000.0) == "BAR 2.1.1");
    CHECK(pun::ui::bar_position_text(sounds[0], 96000.0 + 24000.0 + 6000.0) == "BAR 2.2.2");
    CHECK(pun::ui::bar_position_text(sounds[0], 96000.0 + 3 * 24000.0 + 3 * 6000.0) == "BAR 2.4.4");

    CHECK(pun::ui::shape_readout(z, sounds, {}, false) == "S 00:02.000  E 00:08.000  3.00 BARS");
    CHECK(pun::ui::shape_readout(z, sounds, {Handle::start, SoundSlot::a}, true) == "START  00:02.000, BAR 2.1.1");
    CHECK(pun::ui::shape_readout(z, sounds, {Handle::end, SoundSlot::a}, true) ==
          "END  00:08.000, BAR 5.1.1, 3.00 BARS");
    CHECK(pun::ui::shape_readout(z, sounds, {Handle::start, SoundSlot::a}, false) == "START  00:02.000, FREE");
    auto secs = z;
    secs.shape.mode = pun::engine::TimeMode::seconds;
    const std::array<ShapeSound, 2> file{pun::ui::shape_sound(secs, SoundSlot::a), ShapeSound{}};
    CHECK(pun::ui::shape_readout(secs, file, {Handle::start, SoundSlot::a}, true).ends_with(", ZERO-X"));
    CHECK(pun::ui::shape_readout(secs, file, {Handle::start, SoundSlot::a}, false).ends_with(", FREE"));

    z.loop.on = true;
    z.loop.start = 288000;
    z.direction = pun::engine::PlayDirection::reverse;
    const std::array<ShapeSound, 2> looped{pun::ui::shape_sound(z, SoundSlot::a), ShapeSound{}};
    CHECK(pun::ui::shape_readout(z, looped, {}, false) ==
          "S 00:02.000  E 00:08.000  3.00 BARS  LOOP 00:06.000 -> 00:08.000  REV: PLAYS E -> S");
    CHECK(pun::ui::shape_readout(z, looped, {Handle::loop_start, SoundSlot::a}, true) ==
          "LOOP START  00:06.000 -> 00:08.000, BAR 4.1.1, X-FADE 10 MS");
    z.direction = pun::engine::PlayDirection::ping_pong;
    CHECK(pun::ui::shape_readout(z, looped, {}, false).ends_with("P-P: ALTERNATING"));
    z.loop.on = false;
    const std::array<ShapeSound, 2> unlooped{pun::ui::shape_sound(z, SoundSlot::a), ShapeSound{}};
    CHECK(pun::ui::shape_readout(z, unlooped, {}, false).ends_with("P-P NEEDS LOOP"));

    z.amp.decay_seconds = 0.3;
    z.amp.sustain_level = 0.6f;
    CHECK(pun::ui::shape_readout(z, unlooped, {Handle::decay, SoundSlot::a}, false) ==
          "DECAY  0.300 S, SUSTAIN 0.60");
    CHECK(pun::ui::shape_readout(SamplerZone{}, {}, {}, false) == "NO SOUND");
}

TEST_CASE("shape: the 1/16 grid while SHIFT-dragging: 1/16s, beats, bars, thinned when they crowd",
          "[ui][shape]")
{
    using Level = pun::ui::GridLine::Level;
    const auto a = pun::ui::shape_sound(take_zone(), SoundSlot::a); // 384000 frames, 120 BPM, 4/4
    const auto count = [](const std::vector<pun::ui::GridLine>& lines, Level level) {
        return std::count_if(lines.begin(), lines.end(), [&](const auto& l) { return l.level == level; });
    };
    // The whole sound 960 px wide: a 1/16 is 15 px, every one is drawn
    // (frame 0 and the end are not).
    const auto whole = pun::ui::whole_view(a.frames);
    auto lines = pun::ui::sixteenth_lines(a, whole, 960.0);
    REQUIRE(lines.size() == 63);
    CHECK(lines.front().frame == 6000.0);
    CHECK(lines.front().level == Level::sixteenth);
    CHECK(lines[3].level == Level::beat);   // 24000
    CHECK(lines[15].level == Level::bar);   // 96000
    CHECK(lines[15].frame == 96000.0);
    CHECK(count(lines, Level::bar) == 3);
    CHECK(count(lines, Level::beat) == 12);
    // 300 px: the 1/16s crowd (under 6 px), beats and bars stay.
    lines = pun::ui::sixteenth_lines(a, whole, 300.0);
    CHECK(lines.size() == 15);
    CHECK(count(lines, Level::sixteenth) == 0);
    CHECK(count(lines, Level::bar) == 3);
    // 60 px: bars only.
    lines = pun::ui::sixteenth_lines(a, whole, 60.0);
    CHECK(lines.size() == 3);
    CHECK(count(lines, Level::bar) == 3);
    // A zoomed view: only the lines inside it, counted from frame 0.
    lines = pun::ui::sixteenth_lines(a, pun::ui::WaveView{100000.0, 200000.0}, 960.0);
    REQUIRE(lines.size() == 17);
    CHECK(lines.front().frame == 102000.0);
    CHECK(lines.back().frame == 198000.0);
    CHECK(count(lines, Level::bar) == 1); // 192000
    // No tempo: no grid.
    auto no_tempo = a;
    no_tempo.tempo_bpm = 0.0;
    CHECK(pun::ui::sixteenth_lines(no_tempo, whole, 960.0).empty());
}

TEST_CASE("shape: the demo states parse and make a zone with what they show", "[ui][shape]")
{
    for (const auto* name : {"a", "ab", "loop", "pingpong", "reverse", "playheads", "drag"}) {
        CHECK(pun::ui::parse_shape_demo(name).has_value());
    }
    CHECK_FALSE(pun::ui::parse_shape_demo("nope").has_value());
    const auto ab = *pun::ui::parse_shape_demo("ab");
    const auto z = pun::ui::demo_shape_zone(ab, rate);
    CHECK(pun::ui::shape_sound(z, SoundSlot::b).present);
    CHECK(pun::ui::shape_sound(z, SoundSlot::a).readout.speed == 1.0);
    pun::ui::ViewState s;
    pun::ui::demo_shape_state(s, ab, z, 0, 1000.0);
    CHECK(pun::ui::playheads_of(s.playheads, 0, SoundSlot::a).size() == 2);
    CHECK(pun::ui::playheads_of(s.playheads, 0, SoundSlot::b).size() == 2);
    const auto pp = *pun::ui::parse_shape_demo("pingpong");
    const auto zp = pun::ui::demo_shape_zone(pp, rate);
    CHECK(zp.loop.on);
    pun::ui::demo_shape_state(s, pp, zp, 3, 1000.0);
    const auto heads = pun::ui::playheads_of(s.playheads, 3, SoundSlot::a);
    REQUIRE(heads.size() == 2);
    const auto a = pun::ui::shape_sound(zp, SoundSlot::a);
    for (const auto& h : heads) {
        const double f = pun::ui::playhead_frame(a, h.position);
        CHECK(f >= static_cast<double>(a.loop_start) - 1.0);
        CHECK(f <= static_cast<double>(a.loop_end) + 1.0);
    }
}

TEST_CASE("shape: end to end, the zone is polled, an edit is published live, playheads track a note",
          "[ui][shape]")
{
    EngineConfig config;
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    Engine engine(config);
    constexpr std::uint32_t block = 480; // 100 rounds a second: one a block
    engine.prepare(rate, block);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    std::vector<float> l(block), r(block);
    float* out[] = {l.data(), r.data()};
    double now = 0.0;
    const auto frame = [&] {
        engine.render(nullptr, 0, out, 2, block);
        now += 10.0;
        return model.update(now);
    };

    // Nothing published on track 3: no zone.
    REQUIRE(model.select_track(3));
    (void)frame();
    CHECK(model.shape().track == 3);
    CHECK_FALSE(model.shape().has_zone);

    // A take's zone, published: the view model copies it (its serial moved).
    auto z = take_zone();
    REQUIRE(model.publish_zone(3, z));
    CHECK(model.shape().has_zone); // at once
    CHECK(model.shape().zone.source == z.source);
    const auto serial = model.shape().serial;
    CHECK(serial == engine.track_zone_serial(3));
    CHECK((frame() & pun::ui::dirty_shape) != 0); // the publish's own change
    CHECK((frame() & pun::ui::dirty_shape) == 0); // nothing moved since
    while (engine.render_shape_next() || engine.analyze_key_next()) {
    }

    // SHIFT-dragging S to bar 2 (as the waveform does): published live, the engine's zone moves.
    const auto edited = pun::ui::drag_handle(model.shape().zone, SoundSlot::a, Handle::start, 95000.0, 0.0, true);
    REQUIRE(model.publish_zone(3, edited));
    const auto in_engine = engine.track_zone(3);
    REQUIRE(in_engine.has_value());
    CHECK(in_engine->shape.start == 96000);
    CHECK(engine.track_zone_serial(3) > serial);
    while (engine.render_shape_next() || engine.analyze_key_next()) {
    }
    CHECK(engine.shape_status(3, SoundSlot::a).up_to_date);
    CHECK(engine.shape_status(3, SoundSlot::a).playing.start == 96000);

    // Another track's publish is not the selected track's zone.
    REQUIRE(model.publish_zone(5, take_zone()));
    (void)frame();
    CHECK(model.shape().track == 3);
    CHECK(model.shape().zone.shape.start == 96000);

    // A note on track 3 (its root: the sound as is): its playhead, within
    // S..E, moving forward.
    const auto root = engine.key_status(3, SoundSlot::a).root_note;
    REQUIRE(engine.push_command(pun::engine::Command::make_note_on(root, 1.0f, 0, 3)));
    std::vector<double> frames;
    for (int i = 0; i < 20; ++i) {
        (void)frame();
        const auto heads = pun::ui::playheads_of(model.state().playheads, 3, SoundSlot::a);
        if (!heads.empty()) {
            CHECK(heads.front().note == root);
            CHECK_FALSE(heads.front().reverse);
            frames.push_back(pun::ui::playhead_frame(pun::ui::shape_sound(model.shape().zone, SoundSlot::a),
                                                     heads.front().position));
        }
    }
    REQUIRE(frames.size() >= 10);
    CHECK(frames.front() >= 96000.0 - 1024.0); // the first round may lead the sound by a few frames
    CHECK(frames.back() > frames.front());
    CHECK(frames.back() <= 384000.0);

    // A selection change copies the other track's zone.
    REQUIRE(model.select_track(5));
    CHECK((frame() & pun::ui::dirty_shape) != 0);
    CHECK(model.shape().track == 5);
    CHECK(model.shape().zone.shape.start == 0);
    CHECK(engine.track_zone(16) == std::nullopt);
    CHECK(engine.track_zone_serial(16) == 0);
}

TEST_CASE("shape: the FILTER view's envelope (issue #152): its handles drag it, its readout, cut at E as the amp's",
          "[ui][shape]")
{
    using pun::ui::EnvView;
    auto z = take_zone(); // 8 s
    z.amp = {0.1, 0.5, 0.8f, 0.4};
    z.filter.envelope = {0.02, 1.0, 0.3f, 0.6};
    CHECK(&pun::ui::shape_envelope(z, EnvView::amp) == &z.amp);
    CHECK(&pun::ui::shape_envelope(z, EnvView::filter) == &z.filter.envelope);
    CHECK(&pun::ui::shape_envelope(z, EnvView::fm) == &z.fm.envelope); // issue #171
    const auto behind = [](EnvView e) {
        const auto o = pun::ui::other_envs(e);
        return std::vector<EnvView>(o.begin(), o.end());
    };
    CHECK(behind(EnvView::amp) == std::vector{EnvView::filter, EnvView::fm});
    CHECK(behind(EnvView::filter) == std::vector{EnvView::amp, EnvView::fm});
    CHECK(behind(EnvView::fm) == std::vector{EnvView::amp, EnvView::filter});
    CHECK(behind(EnvView::pitch) == std::vector{EnvView::amp, EnvView::filter, EnvView::fm}); // issue #358

    // A, D (and S), R (and S) move the filter's envelope; the amp's stays.
    auto a = pun::ui::drag_handle(z, SoundSlot::a, Handle::attack, 0.25 * rate, 0.0, false, EnvView::filter);
    CHECK(a.filter.envelope.attack_seconds == Approx(0.25));
    CHECK(a.amp == z.amp);
    auto d = pun::ui::drag_handle(z, SoundSlot::a, Handle::decay, 1.02 * rate, 0.6, false, EnvView::filter);
    CHECK(d.filter.envelope.decay_seconds == Approx(1.0));
    CHECK(d.filter.envelope.sustain_level == Approx(0.6f));
    CHECK(d.amp == z.amp);
    auto r = pun::ui::drag_handle(z, SoundSlot::a, Handle::release, 5.0 * rate, 0.2, false, EnvView::filter);
    CHECK(r.filter.envelope.release_seconds == Approx(3.0)); // E (8 s) - 5 s
    CHECK(r.filter.envelope.sustain_level == Approx(0.2f));
    // The amp view as before.
    CHECK(pun::ui::drag_handle(z, SoundSlot::a, Handle::attack, 0.25 * rate, 0.0, false).filter.envelope ==
          z.filter.envelope);

    // The readout names the FILTER envelope while its handle is held.
    const std::array<ShapeSound, 2> sounds{pun::ui::shape_sound(d, SoundSlot::a), ShapeSound{}};
    const pun::ui::HandleHit held{Handle::decay, SoundSlot::a};
    CHECK(pun::ui::shape_readout(d, sounds, held, false, EnvView::filter) == "FILTER DECAY  1.000 S, SUSTAIN 0.60");
    CHECK(pun::ui::shape_readout(d, sounds, held, false).starts_with("DECAY  0.500 S, SUSTAIN 0.80"));
    // A tab held reads the same in both views.
    const pun::ui::HandleHit end{Handle::end, SoundSlot::a};
    CHECK(pun::ui::shape_readout(d, sounds, end, false, EnvView::filter) ==
          pun::ui::shape_readout(d, sounds, end, false));

    // Past E (loop off) the filter's envelope is cut at E as the amp's is
    // (ADR 0134), and its handles past E are found the same way.
    auto cut = z;
    cut.filter.envelope = {0.5, 1.0, 0.5f, 20.0};
    const auto g = pun::ui::envelope_geometry(pun::ui::shape_envelope(cut, EnvView::filter), sounds[0]);
    CHECK(g.cut);
    CHECK_FALSE(pun::ui::envelope_geometry(pun::ui::shape_envelope(cut, EnvView::amp), sounds[0]).cut);
    CHECK(pun::ui::shape_readout(cut, sounds, held, false, EnvView::filter).ends_with("CUT AT E"));

    // The demo state ("fenv"): the filter on with its own envelope and VEL.
    const auto demo = pun::ui::parse_shape_demo("fenv");
    REQUIRE(demo.has_value());
    CHECK(demo->filter_env);
    const auto dz = pun::ui::demo_shape_zone(*demo, rate);
    CHECK(dz.filter.type == pun::engine::FilterType::low_pass);
    CHECK_FALSE(dz.filter.envelope == dz.amp);
    CHECK(dz.filter.env_velocity > 0.0f);
}
