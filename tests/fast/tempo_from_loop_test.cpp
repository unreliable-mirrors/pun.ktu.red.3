// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// TEMPO FROM LOOP in SHAPE (issue #174, ADR 0200, 0202), the plain part:
// the counts (1 beat, 2 beats, 1..64 bars in the set's metre), the guess
// nearest 120 BPM within 70-180 at several lengths and metres, half and
// double through the same list, the region (the loop with the loop on, else
// S..E) as heard at the sound's time mode, SET greyed outside 20-300, the
// oscillator case; TEMPO's place at 1280 and 1920 and the strip over its
// row; learn names; the "tempo" demo.

#include <pun/engine/sound_shape.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <vector>

using Catch::Approx;
using pun::engine::Sample;
using pun::engine::SamplerZone;
using pun::engine::SoundSlot;
using pun::engine::TimeMode;
using pun::ui::ShapeCtl;
using pun::ui::TempoFromLoop;

namespace {

constexpr double rate = 48000.0;

// A source of `seconds`, S..E all of it, SPEED 1.
SamplerZone zone_of(double seconds)
{
    std::vector<float> v(static_cast<std::size_t>(seconds * rate), 0.25f);
    SamplerZone z;
    z.source = Sample::make_mono(rate, v);
    z.sample = z.source;
    return z;
}

TempoFromLoop guess(double seconds, std::uint32_t bpb = 4)
{
    TempoFromLoop t;
    t.seconds = seconds;
    t.beats_per_bar = bpb;
    t.count = pun::ui::guess_tempo_count(seconds, bpb);
    return t;
}

std::size_t i(ShapeCtl c)
{
    return static_cast<std::size_t>(c);
}

} // namespace

TEST_CASE("tempo from loop: the counts are 1 beat, 2 beats, then 1 to 64 bars in the metre", "[ui][shape][tempo]")
{
    const std::vector<std::uint32_t> four{1, 2, 4, 8, 16, 32, 64, 128, 256};
    const std::vector<std::uint32_t> three{1, 2, 3, 6, 12, 24, 48, 96, 192};
    REQUIRE(pun::ui::tempo_count_n == 9);
    for (std::size_t k = 0; k < pun::ui::tempo_count_n; ++k) {
        CHECK(pun::ui::tempo_count_beats(k, 4) == four[k]);
        CHECK(pun::ui::tempo_count_beats(k, 3) == three[k]);
    }
    CHECK(pun::ui::tempo_count_beats(2, 0) == 4); // no metre: 4/4
    CHECK(pun::ui::tempo_count_name(0) == "1 BEAT");
    CHECK(pun::ui::tempo_count_name(1) == "2 BEATS");
    CHECK(pun::ui::tempo_count_name(2) == "1 BAR");
    CHECK(pun::ui::tempo_count_name(3) == "2 BARS");
    CHECK(pun::ui::tempo_count_name(8) == "64 BARS");
}

TEST_CASE("tempo from loop: the guess lands nearest 120 within 70-180, else nearest 120", "[ui][shape][tempo]")
{
    // 2 s: 1 bar is 120.
    CHECK(guess(2.0).text() == "1 BAR = 120.00 BPM");
    // 2 bars at 96.40 (4 bars would be 192.80, past 180).
    CHECK(guess(8.0 * 60.0 / 96.4).text() == "2 BARS = 96.40 BPM");
    CHECK(guess(0.5).text() == "1 BEAT = 120.00 BPM");
    CHECK(guess(16.0).text() == "8 BARS = 120.00 BPM");
    CHECK(guess(128.0).text() == "64 BARS = 120.00 BPM");
    // Two in range: 2 beats at 85.71 is nearer 120 than 1 bar at 171.43.
    CHECK(guess(1.4).text() == "2 BEATS = 85.71 BPM");
    // 3/4: 1 bar of 3 beats in 1.5 s is 120.
    CHECK(guess(1.5, 3).text() == "1 BAR = 120.00 BPM");
    CHECK(guess(1.5, 4).text() == "2 BEATS = 80.00 BPM");
    // None in range: the one nearest 120 (64 bars at 25.60; 1 beat at 600).
    CHECK(guess(600.0).text() == "64 BARS = 25.60 BPM");
    CHECK(guess(0.1).text() == "1 BEAT = 600.00 BPM");
    // The tempo is exact, not rounded to the readout's two decimals.
    CHECK(guess(5.0).bpm() == Approx(96.0));
    CHECK(guess(4.0 * 60.0 / 123.456).bpm() == Approx(123.456).epsilon(1e-12));
}

TEST_CASE("tempo from loop: half and double step through the same list, clamped at its ends", "[ui][shape][tempo]")
{
    const auto t = guess(8.0 * 60.0 / 96.4); // 2 BARS
    CHECK(t.doubled().text() == "4 BARS = 192.80 BPM");
    CHECK(t.halved().text() == "1 BAR = 48.20 BPM");
    CHECK(t.halved().halved().text() == "2 BEATS = 24.10 BPM");
    CHECK(t.halved().halved().halved().text() == "1 BEAT = 12.05 BPM");
    CHECK(t.doubled().halved() == t);
    // 3/4: from 2 beats to 1 bar is three beats.
    auto w = guess(1.5, 3).halved();
    CHECK(w.text() == "2 BEATS = 80.00 BPM");
    // The ends.
    auto first = t;
    first.count = 0;
    CHECK_FALSE(first.can_halve());
    CHECK(first.halved() == first);
    CHECK(first.can_double());
    auto last = t;
    last.count = pun::ui::tempo_count_n - 1;
    CHECK_FALSE(last.can_double());
    CHECK(last.doubled() == last);
    CHECK(last.can_halve());
}

TEST_CASE("tempo from loop: SET is greyed outside the top bar's 20-300", "[ui][shape][tempo]")
{
    CHECK(guess(2.0).settable());
    CHECK(guess(600.0).settable());       // 25.60
    CHECK_FALSE(guess(0.1).settable());   // 600
    CHECK_FALSE(guess(2000.0).settable()); // 64 bars at 7.68
    const auto t = guess(8.0 * 60.0 / 96.4);
    CHECK(t.doubled().settable());                  // 192.80
    CHECK(t.doubled().doubled().settable() == false); // 385.60
    CHECK(t.halved().halved().settable());          // 24.10
    CHECK_FALSE(t.halved().halved().halved().settable()); // 12.05
    CHECK(guess(0.25).text() == "1 BEAT = 240.00 BPM"); // none in range: the nearest
    CHECK(guess(0.25).settable());
    // At the edges: 20.00 and 300.00 are in, just past them out.
    TempoFromLoop edge;
    edge.count = 0;
    edge.seconds = 3.0;
    CHECK(edge.bpm() == 20.0);
    CHECK(edge.settable());
    edge.seconds = 0.25 * 0.8; // 300
    CHECK(edge.bpm() == Approx(300.0));
    edge.seconds = 60.0 / 300.5;
    CHECK_FALSE(edge.settable());
    edge.seconds = 60.0 / 19.9;
    CHECK_FALSE(edge.settable());
}

TEST_CASE("tempo from loop: the region is the loop with the loop on, else S..E", "[ui][shape][tempo]")
{
    auto z = zone_of(8.0); // 8 s: 4 bars at 120
    auto t = pun::ui::tempo_from_loop(z, SoundSlot::a, 4);
    REQUIRE(t);
    CHECK_FALSE(t->loop);
    CHECK(t->seconds == Approx(8.0));
    CHECK(t->text() == "4 BARS = 120.00 BPM");
    // Trimmed: S..E is 2.5 s.
    z.shape.start = 48000;
    z.shape.end = 168000;
    t = pun::ui::tempo_from_loop(z, SoundSlot::a, 4);
    REQUIRE(t);
    CHECK(t->seconds == Approx(2.5));
    CHECK(t->text() == "1 BAR = 96.00 BPM");
    // The loop on, over 1 s: the loop's length, not S..E's.
    z.loop.on = true;
    z.loop.start = 60000;
    z.loop.end = 108000;
    t = pun::ui::tempo_from_loop(z, SoundSlot::a, 4);
    REQUIRE(t);
    CHECK(t->loop);
    CHECK(t->seconds == Approx(1.0));
    CHECK(t->text() == "2 BEATS = 120.00 BPM");
    // Loop markers off: S..E again.
    z.loop.on = false;
    t = pun::ui::tempo_from_loop(z, SoundSlot::a, 4);
    REQUIRE(t);
    CHECK(t->seconds == Approx(2.5));
    // The loop's end at E (end < 0).
    z.loop.on = true;
    z.loop.end = -1;
    CHECK(pun::ui::heard_region_seconds(z, SoundSlot::a).value() == Approx((168000.0 - 60000.0) / rate));
    // B's own region.
    auto b = zone_of(4.0);
    z.b.sample = b.source;
    z.b.source = b.source;
    CHECK(pun::ui::heard_region_seconds(z, SoundSlot::b).value() == Approx(4.0));
}

TEST_CASE("tempo from loop: the length is as heard, at the sound's time mode", "[ui][shape][tempo]")
{
    auto z = zone_of(8.0);
    // SPEED 2: 8 s plays in 4 s.
    z.shape.mode = TimeMode::speed;
    z.shape.speed = 2.0;
    CHECK(pun::ui::heard_region_seconds(z, SoundSlot::a).value() == Approx(4.0));
    CHECK(pun::ui::tempo_from_loop(z, SoundSlot::a, 4)->text() == "2 BARS = 120.00 BPM");
    // BARS: 2 bars at the shape's 100 BPM is 4.8 s, whatever the song's tempo.
    z.shape.mode = TimeMode::bars;
    z.shape.bars = 2.0;
    z.shape.tempo_bpm = 100.0;
    CHECK(pun::ui::heard_region_seconds(z, SoundSlot::a).value() == Approx(4.8));
    CHECK(pun::ui::tempo_from_loop(z, SoundSlot::a, 4)->text() == "2 BARS = 100.00 BPM");
    // SECONDS: 16 s (speed 0.5).
    z.shape.mode = TimeMode::seconds;
    z.shape.seconds = 16.0;
    CHECK(pun::ui::heard_region_seconds(z, SoundSlot::a).value() == Approx(16.0));
    CHECK(pun::ui::tempo_from_loop(z, SoundSlot::a, 4)->text() == "8 BARS = 120.00 BPM");
    // The same as the TIME readout's duration for S..E.
    const auto readout = pun::engine::read_shape(*z.source, z.shape);
    CHECK(pun::ui::heard_region_seconds(z, SoundSlot::a).value() == Approx(readout.seconds));
    // The loop is heard at the same speed: a 2 s source loop in 4 s.
    z.loop.on = true;
    z.loop.start = 0;
    z.loop.end = 96000;
    CHECK(pun::ui::heard_region_seconds(z, SoundSlot::a).value() == Approx(4.0));
    // The metre counts: 3/4 at the same 4 s (1 bar = 45, 2 bars = 90, 4 bars
    // = 180: 2 bars, nearer 120 than 180).
    CHECK(pun::ui::tempo_from_loop(z, SoundSlot::a, 3)->text() == "2 BARS = 90.00 BPM");
}

TEST_CASE("tempo from loop: none for an oscillator or no sound; TEMPO hidden for an oscillator",
          "[ui][shape][tempo]")
{
    const SamplerZone empty;
    CHECK_FALSE(pun::ui::tempo_from_loop(empty, SoundSlot::a, 4));
    const pun::ui::ShapeCtlContext c;
    CHECK(pun::ui::shape_ctl_states(empty, {}, c)[i(ShapeCtl::tempo)].reason == "NO SOUND");

    const auto osc = pun::ui::with_osc(zone_of(2.0), SoundSlot::a);
    CHECK_FALSE(pun::ui::heard_region_seconds(osc, SoundSlot::a));
    CHECK_FALSE(pun::ui::tempo_from_loop(osc, SoundSlot::a, 4));
    CHECK(pun::ui::shape_ctl_states(osc, {}, c)[i(ShapeCtl::tempo)].reason == "OSC");
    const auto view = pun::ui::shape_sound_view(osc, SoundSlot::a);
    CHECK(view.osc);
    CHECK_FALSE(pun::ui::shape_ctl_in_view(ShapeCtl::tempo, pun::ui::EnvView::amp, view));
    const auto area = pun::ui::layout_shape(1440, 652, false).controls;
    const auto l = pun::ui::layout_shape_controls(area, 0, pun::ui::EnvView::amp, view);
    CHECK_FALSE(l.shown[i(ShapeCtl::tempo)]);
    CHECK(pun::ui::layout_tempo_strip(l, area).empty());

    // A sample: shown and available; the tap reads BPM.
    const auto z = zone_of(2.0);
    const auto st = pun::ui::shape_ctl_states(z, {}, c)[i(ShapeCtl::tempo)];
    CHECK(st.reason.empty());
    CHECK(st.text == "BPM");
    CHECK(pun::ui::shape_ctl_in_view(ShapeCtl::tempo, pun::ui::EnvView::amp, pun::ui::shape_sound_view(z, SoundSlot::a)));
}

TEST_CASE("tempo from loop: TEMPO at 1280 starts the second row under TIME, at 1920 ends the first; the strip",
          "[ui][shape][tempo]")
{
    using namespace pun::ui::shape_ctl;
    // 1280: page 1, row 2 at the left, before the envelope; 878 px of 878.
    {
        const auto area = pun::ui::layout_shape(960, 372, false).controls;
        const auto l = pun::ui::layout_shape_controls(area, 0);
        CHECK(l.pages == 3); // issue #334: the pitch envelope's page;
        const auto r = [&](ShapeCtl x) { return l.rects[i(x)]; };
        REQUIRE(l.shown[i(ShapeCtl::tempo)]);
        CHECK(r(ShapeCtl::tempo).x == area.x);
        CHECK(r(ShapeCtl::tempo).x == r(ShapeCtl::sound).x);
        CHECK(r(ShapeCtl::tempo).y == r(ShapeCtl::sound).y + row_h + row_gap);
        CHECK(r(ShapeCtl::tempo).w == 46);
        CHECK(r(ShapeCtl::envelope).y == r(ShapeCtl::tempo).y);
        CHECK(r(ShapeCtl::envelope).x == r(ShapeCtl::tempo).right() + section_gap);
        const int edge = area.right() - page_w - item_gap;
        CHECK(r(ShapeCtl::sounds).x == r(ShapeCtl::osc_into_a).right() + item_gap); // issue #182: after OSC A
        // Issue #194: SAVE SOUND after SOUNDS... ends the row (878 px of 878).
        CHECK(r(ShapeCtl::save_sound).x == r(ShapeCtl::sounds).right() + item_gap);
        CHECK(r(ShapeCtl::save_sound).y == r(ShapeCtl::sounds).y);
        CHECK(r(ShapeCtl::save_sound).w == 44);
        CHECK(r(ShapeCtl::save_sound).right() == edge);
        CHECK(r(ShapeCtl::crossfade).right() == edge);

        // The strip over the rest of the row, up to the page button.
        const auto s = pun::ui::layout_tempo_strip(l, area);
        REQUIRE_FALSE(s.empty());
        CHECK(s.strip.x == r(ShapeCtl::tempo).x);
        CHECK(s.strip.y == r(ShapeCtl::tempo).y);
        CHECK(s.strip.right() == edge);
        CHECK(s.strip.h == row_h);
        CHECK(s.text.w == pun::ui::tempo_strip::text_w);
        CHECK(s.halve.x == s.text.right() + item_gap);
        CHECK(s.dbl.x == s.halve.right() + item_gap);
        CHECK(s.set.x == s.dbl.right() + item_gap);
        CHECK(s.cancel.x == s.set.right() + item_gap);
        CHECK(s.cancel.right() <= edge);
        for (const auto& b : {s.text, s.halve, s.dbl, s.set, s.cancel}) {
            CHECK(b.h == 44);
            CHECK(b.y == s.strip.y + label_h);
            CHECK(b.w >= 44);
        }
        // It covers the row (the envelope, REC A), not TIME's or page 2's.
        CHECK(pun::ui::tempo_strip_covers(s, r(ShapeCtl::envelope)));
        CHECK(pun::ui::tempo_strip_covers(s, r(ShapeCtl::rec_into_a)));
        CHECK(pun::ui::tempo_strip_covers(s, r(ShapeCtl::tempo)));
        CHECK_FALSE(pun::ui::tempo_strip_covers(s, r(ShapeCtl::sound)));
        CHECK_FALSE(pun::ui::tempo_strip_covers(s, r(ShapeCtl::time_readout)));
        // Page 2 has no TEMPO and no strip.
        const auto p2 = pun::ui::layout_shape_controls(area, 1);
        CHECK_FALSE(p2.shown[i(ShapeCtl::tempo)]);
        CHECK(pun::ui::layout_tempo_strip(p2, area).empty());
    }
    // 1920: one page; TEMPO ends the first row, after X-Fade; the strip
    // from TEMPO to the row's end leaves TIME's readouts in view.
    {
        const auto area = pun::ui::layout_shape(1440, 652, true).controls;
        const auto l = pun::ui::layout_shape_controls(area, 0);
        CHECK(l.pages == 1);
        CHECK(l.rows == 3);
        const auto r = [&](ShapeCtl x) { return l.rects[i(x)]; };
        CHECK(r(ShapeCtl::tempo).y == r(ShapeCtl::time_readout).y);
        CHECK(r(ShapeCtl::tempo).x == r(ShapeCtl::crossfade).right() + section_gap);
        CHECK(r(ShapeCtl::envelope).y == r(ShapeCtl::tempo).y);
        CHECK(r(ShapeCtl::envelope).x == r(ShapeCtl::tempo).right() + section_gap);
        CHECK(r(ShapeCtl::filter_vel).right() <= area.right());
        CHECK(r(ShapeCtl::rec_into_a).y > r(ShapeCtl::tempo).y);
        const auto s = pun::ui::layout_tempo_strip(l, area);
        REQUIRE_FALSE(s.empty());
        CHECK(s.strip.right() == area.right());
        CHECK(s.cancel.right() <= area.right());
        CHECK(s.text.w == pun::ui::tempo_strip::text_w);
        CHECK_FALSE(pun::ui::tempo_strip_covers(s, r(ShapeCtl::time_readout)));
        CHECK_FALSE(pun::ui::tempo_strip_covers(s, r(ShapeCtl::crossfade)));
        CHECK(pun::ui::tempo_strip_covers(s, r(ShapeCtl::envelope)));
        CHECK_FALSE(pun::ui::tempo_strip_covers(s, r(ShapeCtl::rec_into_a)));
    }
}

TEST_CASE("tempo from loop: TEMPO and SET are learnable presses; the tempo demo", "[ui][shape][tempo]")
{
    CHECK(pun::ui::shape_action_name(ShapeCtl::tempo) == "shape_tempo");
    const auto tempo = pun::ui::parse_shape_action("shape_tempo");
    REQUIRE(tempo);
    CHECK(tempo->ctl == ShapeCtl::tempo);
    CHECK_FALSE(tempo->tempo_set);
    CHECK_FALSE(pun::ui::is_shape_value_action("shape_tempo"));
    const auto set = pun::ui::parse_shape_action(pun::ui::shape_tempo_set_action);
    REQUIRE(set);
    CHECK(set->tempo_set);
    CHECK_FALSE(set->ctl);
    CHECK_FALSE(pun::ui::is_shape_value_action("shape_tempo_set"));

    const auto demo = pun::ui::parse_shape_demo("tempo");
    REQUIRE(demo);
    CHECK(demo->tempo);
    CHECK(demo->loop);
    const auto z = pun::ui::demo_shape_zone(*demo, rate);
    CHECK(pun::ui::tempo_from_loop(z, SoundSlot::a, 4));
}
