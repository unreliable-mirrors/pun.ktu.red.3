// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SHAPE's controls (issue #83), the plain part: the layout (44 px targets,
// pages when the rows do not fit: 1280 with A/B), what each control shows
// for a zone (the engine's test tone: no source, its root given), the edits
// (TIME's modes keep the sound and the snap follows them; BARS whole, SHIFT
// halves, 1/16 to 1/2 below a bar (issue #292), its readouts; P-P struck without the loop; the loop on the last bar; envelope,
// tape, filter, A/B), the header's root (the zone's, not a default), tape
// left, MIDI learn names and value actions; and end to end with an engine:
// the keys polled, ROOT - / + and Fine by hand, REC / KEEP into B, an edit
// published.

#include <pun/engine/engine.hpp>
#include <pun/engine/trim_snap.hpp>
#include <pun/platform/test_tone.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <tuple>
#include <vector>

using Catch::Approx;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Sample;
using pun::engine::SamplerZone;
using pun::engine::SoundSlot;
using pun::engine::TimeMode;
using pun::engine::TrimSnap;
using pun::ui::ShapeCtl;

namespace {

constexpr double rate = 48000.0;

std::shared_ptr<const Sample> sine(std::int64_t frames, double hz)
{
    std::vector<float> v(static_cast<std::size_t>(frames));
    for (std::int64_t i = 0; i < frames; ++i) {
        v[static_cast<std::size_t>(i)] = static_cast<float>(0.5 * std::sin(2.0 * 3.14159265358979 * hz * static_cast<double>(i) / rate));
    }
    return Sample::make_mono(rate, v);
}

// A 4-bar take at 120 BPM (8 s), shaped in BARS.
SamplerZone take_zone()
{
    SamplerZone z;
    z.source = sine(384000, 220.0);
    z.sample = z.source;
    z.shape.mode = TimeMode::bars;
    z.shape.bars = 4.0;
    z.shape.tempo_bpm = 120.0;
    return z;
}

pun::ui::ShapeKeys keyed(std::uint8_t note, double cents, pun::engine::RootOrigin origin)
{
    pun::ui::ShapeKeys k{};
    k[0].keyed = true;
    k[0].note = note;
    k[0].cents = cents;
    k[0].origin = origin;
    return k;
}

const pun::ui::ShapeCtlState& at(const pun::ui::ShapeCtlStates& s, ShapeCtl c)
{
    return s[static_cast<std::size_t>(c)];
}

bool overlaps(const pun::ui::Rect& a, const pun::ui::Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

bool inside(const pun::ui::Rect& r, const pun::ui::Rect& in)
{
    return r.x >= in.x && r.y >= in.y && r.right() <= in.right() && r.bottom() <= in.bottom();
}

// The other sound's row (REC, KEEP, LOAD, OSC into it): shown only where
// both lanes are (ADR 0466: one lane and the pages show the edited sound's).
bool other_row(ShapeCtl c)
{
    switch (c) {
    case ShapeCtl::rec_into_b:
    case ShapeCtl::keep_into_b_1:
    case ShapeCtl::keep_into_b_2:
    case ShapeCtl::keep_into_b_4:
    case ShapeCtl::load_into_b:
    case ShapeCtl::osc_into_b:
    case ShapeCtl::b_offset:
    case ShapeCtl::remove_b:
        return true;
    default:
        return false;
    }
}

// Every control of every page: inside the area, 44 px targets, never
// narrower than tall, no overlap; each of the envelope view's shown on
// exactly one page, the other view's never (issue #152).
void check_pages(const pun::ui::Rect& area, pun::ui::EnvView env = pun::ui::EnvView::amp,
                 pun::ui::ShapeSoundView view = {})
{
    const auto first = pun::ui::layout_shape_controls(area, 0, env, view);
    std::array<int, pun::ui::shape_ctl_count> seen{};
    for (int p = 0; p < first.pages; ++p) {
        const auto l = pun::ui::layout_shape_controls(area, p, env, view);
        CHECK(l.page == p);
        CHECK(l.rows >= 1);
        for (std::size_t i = 0; i < pun::ui::shape_ctl_count; ++i) {
            if (!l.shown[i]) {
                continue;
            }
            ++seen[i];
            const auto& r = l.rects[i];
            INFO("control " << i << " page " << p);
            CHECK(pun::ui::shape_ctl_key(l, static_cast<ShapeCtl>(i)).h >= pun::ui::min_target_px);
            CHECK(r.w >= pun::ui::min_target_px);
            if (static_cast<ShapeCtl>(i) != ShapeCtl::balance) { // A/B: a vertical line beside the rows (ADR 0466)
                CHECK(r.w >= pun::ui::shape_ctl_key(l, static_cast<ShapeCtl>(i)).h);
            }
            CHECK(r.x >= area.x);
            CHECK(r.y >= area.y);
            CHECK(r.bottom() <= area.bottom());
            CHECK(r.right() <= area.right());
            if (!l.page_button.empty()) {
                CHECK_FALSE(overlaps(r, l.page_button));
            }
            for (const auto& t : l.page_tiles) {
                if (!t.empty()) {
                    CHECK_FALSE(overlaps(r, t));
                }
            }
            for (std::size_t j = i + 1; j < pun::ui::shape_ctl_count; ++j) {
                if (l.shown[j]) {
                    CHECK_FALSE(overlaps(r, l.rects[j]));
                }
            }
        }
        if (!l.page_button.empty()) {
            CHECK(l.page_button.h - pun::ui::shape_ctl::label_h >= pun::ui::min_target_px);
            CHECK(l.page_button.right() <= area.right());
        }
    }
    const bool both_rows = first.shape.mode == pun::ui::ShapeMode::lanes;
    for (std::size_t i = 0; i < pun::ui::shape_ctl_count; ++i) {
        INFO("control " << i);
        const auto c = static_cast<ShapeCtl>(i);
        if (!both_rows && other_row(c)) {
            CHECK(seen[i] == 0);
            continue;
        }
        if (c == ShapeCtl::balance) {
            CHECK(seen[i] == first.pages); // beside every page
            continue;
        }
        if (c == ShapeCtl::sound && both_rows) {
            CHECK(seen[i] == 0); // the lanes are the choice
            continue;
        }
        if (c == ShapeCtl::remove_b || c == ShapeCtl::b_offset) {
            CHECK(seen[i] <= 1); // with a B only
            continue;
        }
        CHECK(seen[i] == (pun::ui::shape_ctl_in_view(c, env) ? 1 : 0));
    }
}

} // namespace

TEST_CASE("shape controls: 44 px targets at 1280 and 1920, A alone and A/B; pages when rows do not fit",
          "[ui][shape]")
{
    for (const bool b : {false, true}) {
        for (const auto& [w, h] : {std::pair{960, 372}, std::pair{1440, 652}, std::pair{1440, 472},
                                   std::pair{1440, 312}, std::pair{1024, 340}}) {
            INFO("width " << w << " height " << h << " B " << b);
            const auto area = pun::ui::Rect{0, 0, w, h};
            pun::ui::ShapeSoundView view;
            view.b = b;
            check_pages(area, pun::ui::EnvView::amp, view);
            check_pages(area, pun::ui::EnvView::filter, view);
            check_pages(area, pun::ui::EnvView::fm, view); // issue #171
        }
    }
    // 1920: both lanes, SOURCE and TRACK side by side, three rows, one page.
    const auto big = pun::ui::layout_shape_controls(pun::ui::Rect{0, 0, 1440, 652}, 0);
    CHECK(big.shape.mode == pun::ui::ShapeMode::lanes);
    CHECK(big.pages == 1);
    CHECK(big.rows == 3);
    CHECK(big.page_button.empty());
    // 1920 with the bottom row at 400: one lane, the same zones.
    const auto mid = pun::ui::layout_shape_controls(pun::ui::Rect{0, 0, 1440, 472}, 0);
    CHECK(mid.shape.mode == pun::ui::ShapeMode::lane);
    CHECK(mid.pages == 1);
    CHECK(mid.rows == 3);
    // 1280: three fixed pages (A·B, SOURCE, TRACK), three rows each, the tiles.
    const auto a = pun::ui::layout_shape_controls(pun::ui::Rect{0, 0, 960, 372}, 0);
    CHECK(a.shape.mode == pun::ui::ShapeMode::pages);
    CHECK(a.rows == 3);
    CHECK(a.pages == 3);
    for (const auto& t : a.page_tiles) {
        CHECK_FALSE(t.empty());
    }
    // A page past the last is the last.
    CHECK(pun::ui::layout_shape_controls(pun::ui::Rect{0, 0, 960, 372}, 99).page == a.pages - 1);
}

TEST_CASE("shape controls: the test tone (no source) shows its own root, given; TIME and ROOT unavailable",
          "[ui][shape]")
{
    // The engine's own test tone: a sample without a source, root 69 (A3, C3 = 60).
    const auto snapshot = pun::platform::make_test_tone_snapshot();
    const SamplerZone& z = snapshot->zone;
    REQUIRE(z.root_key == 69);
    const pun::ui::ShapeKeys none{};
    CHECK(pun::ui::shape_root_text(z, none, SoundSlot::a) == "ROOT A3 +00 CT (GIVEN)");
    const auto s = pun::ui::shape_ctl_states(z, none, {});
    CHECK(at(s, ShapeCtl::time_mode).reason == "NO SOURCE");
    CHECK(at(s, ShapeCtl::time_value).reason == "NO SOURCE");
    CHECK(at(s, ShapeCtl::root_down).reason == "GIVEN");
    CHECK(at(s, ShapeCtl::set_root).reason == "GIVEN");
    CHECK(at(s, ShapeCtl::sound).reason.empty()); // issue #447: the toggle goes to B with no B too
    CHECK(at(s, ShapeCtl::balance).reason == "NO B");
    CHECK(at(s, ShapeCtl::rec_into_b).reason.empty());
    CHECK(at(s, ShapeCtl::keep_into_b_4).reason.empty());
    CHECK(at(s, ShapeCtl::direction).struck.empty());
    // A fine tune shows as the sound's cents above the root.
    SamplerZone tuned = z;
    tuned.fine_tune_cents = -6.0;
    CHECK(pun::ui::shape_root_text(tuned, none, SoundSlot::a) == "ROOT A3 +06 CT (GIVEN)");
    // No sound: no root.
    CHECK(pun::ui::shape_root_text(SamplerZone{}, none, SoundSlot::a).empty());
    // A keyed sound: the engine's root; with B, the sound named.
    auto t = take_zone();
    CHECK(pun::ui::shape_root_text(t, keyed(62, 6.0, pun::engine::RootOrigin::detected), SoundSlot::a) ==
          "ROOT D3 +06 CT (DETECTED)");
    t.b.source = sine(48000, 330.0);
    t.b.sample = t.b.source;
    auto keys = keyed(62, -12.0, pun::engine::RootOrigin::by_hand);
    keys[1].keyed = true;
    keys[1].note = 64;
    keys[1].origin = pun::engine::RootOrigin::unknown;
    CHECK(pun::ui::shape_root_text(t, keys, SoundSlot::a) == "A ROOT D3 -12 CT (BY HAND)");
    CHECK(pun::ui::shape_root_text(t, keys, SoundSlot::b) == "B ROOT UNKNOWN: C3 = ORIGINAL PITCH");
}

TEST_CASE("shape controls: TIME as SPEED, BARS or S keeps the sound; the snap follows the mode; BARS whole",
          "[ui][shape]")
{
    pun::ui::ShapeCtlContext c;
    c.tempo_bpm = 120.0;
    auto z = take_zone(); // 4 bars at 120: speed 1, 8 s
    CHECK(pun::ui::sound_snap(z.shape) == TrimSnap::sixteenth);
    auto s = pun::ui::shape_ctl_states(z, {}, c);
    CHECK(at(s, ShapeCtl::time_mode).index == 1);
    CHECK(at(s, ShapeCtl::time_value).value == Approx(4.0));
    CHECK(at(s, ShapeCtl::time_readout).text == "SPEED 1.000 X\n8.00 S  4.00 BARS\nPITCH +0.00 ST");

    // To S: the same 8 s, and the snap is ZERO-X (0111: it follows the mode).
    z = pun::ui::set_shape_choice(z, ShapeCtl::time_mode, 2, c);
    CHECK(z.shape.mode == TimeMode::seconds);
    CHECK(z.shape.seconds == Approx(8.0));
    CHECK(pun::engine::read_shape(*z.source, z.shape).speed == Approx(1.0));
    CHECK(pun::ui::shape_sound(z, SoundSlot::a).snap == TrimSnap::zero_x);
    // Seconds: 4 s plays it twice as fast, an octave up.
    z = pun::ui::set_shape_value(z, ShapeCtl::time_value, 4.0f, c);
    const auto r = pun::engine::read_shape(*z.source, z.shape);
    CHECK(r.speed == Approx(2.0));
    CHECK(r.semitones == Approx(12.0));
    s = pun::ui::shape_ctl_states(z, {}, c);
    CHECK(at(s, ShapeCtl::time_readout).text == "SPEED 2.000 X\n4.00 S  2.00 BARS\nPITCH +12.00 ST");

    // To SPEED: still x2, the 1/16 snap again.
    z = pun::ui::set_shape_choice(z, ShapeCtl::time_mode, 0, c);
    CHECK(z.shape.mode == TimeMode::speed);
    CHECK(z.shape.speed == Approx(2.0));
    CHECK(pun::ui::shape_sound(z, SoundSlot::a).snap == TrimSnap::sixteenth);
    z = pun::ui::set_shape_value(z, ShapeCtl::time_value, 1.5f, c);
    CHECK(pun::engine::read_shape(*z.source, z.shape).semitones == Approx(7.02).margin(0.01));

    // To BARS at the song's tempo now (100 BPM): the same duration in bars.
    c.tempo_bpm = 100.0;
    z = pun::ui::set_shape_choice(z, ShapeCtl::time_mode, 1, c);
    CHECK(z.shape.tempo_bpm == 100.0);
    CHECK(pun::engine::read_shape(*z.source, z.shape).speed == Approx(1.5));
    // Bars step whole; SHIFT halves (0026).
    z = pun::ui::set_shape_value(z, ShapeCtl::time_value, 2.7f, c);
    CHECK(z.shape.bars == 3.0);
    c.fine = true;
    z = pun::ui::set_shape_value(z, ShapeCtl::time_value, 2.7f, c);
    CHECK(z.shape.bars == 2.5);
    // Below a bar, the fractions (issue #292, ADR 0335): 0.1 is 1/8.
    z = pun::ui::set_shape_value(z, ShapeCtl::time_value, 0.1f, c);
    CHECK(z.shape.bars == 0.125);

    // The test tone has no source: TIME changes nothing.
    const auto tone = pun::platform::make_test_tone_snapshot()->zone;
    CHECK(pun::ui::set_shape_value(tone, ShapeCtl::time_value, 2.0f, c).shape == tone.shape);
    // The knob's range follows the mode.
    CHECK(pun::ui::shape_ctl_value_spec(ShapeCtl::time_value, TimeMode::speed).unit == "X");
    CHECK(pun::ui::shape_ctl_value_spec(ShapeCtl::time_value, TimeMode::seconds).unit == "S");
    CHECK(pun::ui::time_label(TimeMode::bars) == "Bars");
}

TEST_CASE("shape controls: BARS steps through 1/16, 1/8, 1/4, 1/2 BAR, then whole bars; SHIFT adds the halves",
          "[ui][shape]")
{
    // Issue #292 (ADR 0335). The knob's range: 1/16 to 64 bars, 1 the default.
    const auto spec = pun::ui::shape_ctl_value_spec(ShapeCtl::time_value, TimeMode::bars);
    CHECK(spec.min == 0.0625f);
    CHECK(spec.max == 64.0f);
    CHECK(spec.def == 1.0f);

    // A sweep of the knob (a drag, a CC, a panel knob: a normal through the
    // spec), up and down: every stop in order, nothing else.
    std::vector<double> stops{0.0625, 0.125, 0.25, 0.5};
    for (int b = 1; b <= 64; ++b) {
        stops.push_back(static_cast<double>(b));
    }
    pun::ui::ShapeCtlContext c;
    c.tempo_bpm = 120.0;
    const auto sweep = [&](bool up, bool fine) {
        c.fine = fine;
        std::vector<double> seen;
        auto z = take_zone();
        constexpr int n = 20000;
        for (int i = 0; i <= n; ++i) {
            const float normal = static_cast<float>(up ? i : n - i) / static_cast<float>(n);
            z = pun::ui::set_shape_value(z, ShapeCtl::time_value, pun::ui::from_normal(spec, normal), c);
            if (seen.empty() || seen.back() != z.shape.bars) {
                seen.push_back(z.shape.bars);
            }
        }
        return seen;
    };
    CHECK(sweep(true, false) == stops);
    auto down = stops;
    std::reverse(down.begin(), down.end());
    CHECK(sweep(false, false) == down);

    // SHIFT: the same fractions below 1, the halves above.
    std::vector<double> fine{0.0625, 0.125, 0.25, 0.5};
    for (int h = 2; h <= 128; ++h) {
        fine.push_back(h / 2.0);
    }
    CHECK(sweep(true, true) == fine);
    for (const double v : {0.06, 0.09, 0.1, 0.2, 0.3, 0.4, 0.6, 0.7, 0.72, 0.9, 1.2, 1.3, 1.8, 63.9, 100.0}) {
        INFO("bars " << v);
        const double whole = pun::ui::shape_bars_stop(v, false);
        const double half = pun::ui::shape_bars_stop(v, true);
        CHECK(std::find(stops.begin(), stops.end(), whole) != stops.end());
        CHECK(std::find(fine.begin(), fine.end(), half) != fine.end());
        if (v < 0.7) {
            CHECK(whole == half); // below 1 SHIFT changes nothing
        }
    }
    CHECK(pun::ui::shape_bars_stop(0.3, false) == 0.25);
    CHECK(pun::ui::shape_bars_stop(0.72, false) == 1.0);
    CHECK(pun::ui::shape_bars_stop(0.72, true) == 1.0); // no 0.75: the fractions only
    CHECK(pun::ui::shape_bars_stop(1.3, true) == 1.5);
    CHECK(pun::ui::shape_bars_stop(1.3, false) == 1.0);
}

TEST_CASE("shape controls: BARS reads 1/4 BAR, 1 BAR, 2 BARS, 1.5 BARS; a saved 3.75 is kept and shown",
          "[ui][shape]")
{
    using pun::ui::shape_bars_text;
    CHECK(shape_bars_text(0.0625) == "1/16 BAR");
    CHECK(shape_bars_text(0.125) == "1/8 BAR");
    CHECK(shape_bars_text(0.25) == "1/4 BAR");
    CHECK(shape_bars_text(0.5) == "1/2 BAR");
    CHECK(shape_bars_text(1.0) == "1 BAR");
    CHECK(shape_bars_text(2.0) == "2 BARS");
    CHECK(shape_bars_text(64.0) == "64 BARS");
    CHECK(shape_bars_text(1.5) == "1.5 BARS");
    CHECK(shape_bars_text(3.75) == "3.75 BARS");
    // The tile's text in BARS; the other modes keep their numbers.
    CHECK(pun::ui::shape_ctl_value_text(ShapeCtl::time_value, 0.25f, TimeMode::bars) == "1/4 BAR");
    CHECK_FALSE(pun::ui::shape_ctl_value_text(ShapeCtl::time_value, 0.25f, TimeMode::speed));
    CHECK_FALSE(pun::ui::shape_ctl_value_text(ShapeCtl::time_value, 0.25f, TimeMode::seconds));

    // A value saved off the stops (a guess from the loop's length) stays.
    auto z = take_zone();
    z.shape.bars = 3.75;
    pun::ui::ShapeCtlContext c;
    c.tempo_bpm = 120.0;
    const auto s = pun::ui::shape_ctl_states(z, {}, c);
    CHECK(at(s, ShapeCtl::time_value).value == 3.75f);
    CHECK(pun::ui::shape_ctl_value_text(ShapeCtl::time_value, at(s, ShapeCtl::time_value).value, TimeMode::bars) ==
          "3.75 BARS");
    CHECK(pun::engine::read_shape(*z.source, z.shape).bars == Approx(3.75));
    // Another edit (the mode, the envelope) keeps it.
    CHECK(pun::ui::set_shape_value(z, ShapeCtl::attack, 0.01f, c).shape.bars == 3.75);
}

TEST_CASE("shape controls: a 1/4-bar sound lasts 0.5 s at 120 BPM in 4/4, 0.375 s in 3/4", "[ui][shape]")
{
    // Issue #292 (ADR 0335, 0323): a bar is the set's meter.
    SamplerZone z;
    z.source = sine(48000, 220.0); // 1 s
    z.sample = z.source;
    z.shape.mode = TimeMode::bars;
    pun::ui::ShapeCtlContext c;
    c.tempo_bpm = 120.0;
    z = pun::ui::set_shape_value(z, ShapeCtl::time_value, 0.25f, c);
    CHECK(z.shape.bars == 0.25);
    auto r = pun::engine::read_shape(*z.source, z.shape);
    CHECK(r.seconds == Approx(0.5));
    CHECK(r.speed == Approx(2.0));
    CHECK(r.frames == 24000);
    CHECK(r.beats == Approx(1.0));

    c.beats_per_bar = 3; // 3/4: a bar of 1.5 s, a quarter of it 0.375 s
    z = pun::ui::set_shape_value(z, ShapeCtl::time_value, 0.25f, c);
    CHECK(z.shape.beats_per_bar == 3);
    r = pun::engine::read_shape(*z.source, z.shape);
    CHECK(r.seconds == Approx(0.375));
    CHECK(r.beats == Approx(0.75));
    CHECK(r.speed == Approx(1.0 / 0.375));

    // 1/16 of a bar at 120 in 4/4 is 0.125 s: x8, inside the speed range.
    c.beats_per_bar = 4;
    z = pun::ui::set_shape_value(z, ShapeCtl::time_value, 0.0625f, c);
    r = pun::engine::read_shape(*z.source, z.shape);
    CHECK(r.seconds == Approx(0.125));
}

TEST_CASE("shape controls: takes and loaded files start at SPEED 1x; a trim keeps the pitch; SHIFT snaps 1/16",
          "[ui][shape]")
{
    // ADR 0148 / 0149: a take or a loaded file, shaped as it arrives: SPEED
    // 1.000x with the tempo stored (here 100 BPM, the song tempo at load).
    pun::ui::ShapeCtlContext c;
    c.tempo_bpm = 100.0;
    SamplerZone z;
    z.source = sine(240000, 220.0); // 5 s
    z.sample = z.source;
    z.shape.mode = TimeMode::speed;
    z.shape.speed = 1.0;
    z.shape.tempo_bpm = 100.0;
    z.shape.beats_per_bar = 4;
    auto s = pun::ui::shape_ctl_states(z, {}, c);
    CHECK(at(s, ShapeCtl::time_mode).index == 0);
    CHECK(at(s, ShapeCtl::time_value).value == Approx(1.0));
    CHECK(pun::engine::read_shape(*z.source, z.shape).as_is);
    // SHIFT snaps to 1/16 at the stored tempo (0112), not to zero crossings.
    CHECK(pun::ui::shape_sound(z, SoundSlot::a).snap == TrimSnap::sixteenth);
    const auto trimmed = pun::ui::drag_handle(z, SoundSlot::a, pun::ui::Handle::start, 50000.0, 0.0, true);
    CHECK(trimmed.shape.start ==
          pun::engine::snap_trim_point(*z.source, 50000, TrimSnap::sixteenth, 100.0, 4));
    CHECK(trimmed.shape.start == 50400); // 1/16 at 100 BPM = 7200 frames; 7 of them
    // The trim changes the duration, never the speed or the pitch.
    const auto r = pun::engine::read_shape(*trimmed.source, trimmed.shape);
    CHECK(r.speed == 1.0);
    CHECK(r.semitones == 0.0);
    s = pun::ui::shape_ctl_states(trimmed, {}, c);
    CHECK(at(s, ShapeCtl::time_readout).text.ends_with("PITCH +0.00 ST"));
    // TIME to S: ZERO-X comes back.
    const auto secs = pun::ui::set_shape_choice(trimmed, ShapeCtl::time_mode, 2, c);
    CHECK(secs.shape.mode == TimeMode::seconds);
    CHECK(pun::ui::shape_sound(secs, SoundSlot::a).snap == TrimSnap::zero_x);
    CHECK(pun::engine::read_shape(*secs.source, secs.shape).speed == Approx(1.0));
}

TEST_CASE("shape controls: direction, P-P struck without the loop; the loop on the last bar, X-Fade", "[ui][shape]")
{
    const pun::ui::ShapeCtlContext c;
    auto z = take_zone();
    z = pun::ui::set_shape_choice(z, ShapeCtl::direction, 2, c);
    CHECK(z.direction == pun::engine::PlayDirection::ping_pong);
    auto s = pun::ui::shape_ctl_states(z, {}, c);
    CHECK(at(s, ShapeCtl::direction).index == 2);
    CHECK(at(s, ShapeCtl::direction).struck == "P-P NEEDS LOOP");
    CHECK(at(s, ShapeCtl::direction).reason.empty()); // still tappable
    CHECK(at(s, ShapeCtl::crossfade).dim);

    // The loop on: the last bar of S..E (bar 4), on the BAR snap.
    z = pun::ui::set_shape_on(z, ShapeCtl::loop_on, true, c);
    CHECK(z.loop.on);
    CHECK(z.loop.start == 288000);
    s = pun::ui::shape_ctl_states(z, {}, c);
    CHECK(at(s, ShapeCtl::direction).struck.empty());
    CHECK(at(s, ShapeCtl::loop_on).on);
    // Off and on again: the same points.
    z.loop.start = 200000;
    z = pun::ui::set_shape_on(z, ShapeCtl::loop_on, false, c);
    z = pun::ui::set_shape_on(z, ShapeCtl::loop_on, true, c);
    CHECK(z.loop.start == 200000);
    z = pun::ui::set_shape_value(z, ShapeCtl::crossfade, 250.0f, c);
    CHECK(z.loop.crossfade_ms == 250.0);
    CHECK(pun::ui::set_shape_choice(z, ShapeCtl::direction, 1, c).direction == pun::engine::PlayDirection::reverse);
}

TEST_CASE("shape controls: a new sound's Release is 200 ms, and a double-click on the tile gives 200 ms (ADR 0195)",
          "[ui][shape]")
{
    // A take or a loaded file goes into the track's zone; an empty track's
    // zone is a new SamplerZone, with the default envelope.
    CHECK(SamplerZone{}.amp.release_seconds == 0.2);
    CHECK(take_zone().amp.release_seconds == 0.2);
    // The double-click sets the tile to its spec's default through the normal.
    pun::ui::ShapeCtlContext c;
    const auto spec = pun::ui::shape_ctl_value_spec(ShapeCtl::release);
    CHECK(spec.def == Approx(0.2f));
    auto z = pun::ui::set_shape_value(take_zone(), ShapeCtl::release, 3.0f, c);
    REQUIRE(z.amp.release_seconds == Approx(3.0));
    z = pun::ui::set_shape_value(z, ShapeCtl::release, pun::ui::from_normal(spec, pun::ui::to_normal(spec, spec.def)), c);
    CHECK(z.amp.release_seconds == Approx(0.2).margin(1e-4));
    // The filter envelope's default stays 300 ms (0174).
    CHECK(pun::ui::shape_ctl_value_spec(ShapeCtl::filter_release).def == Approx(0.3f));
    CHECK(SamplerZone{}.filter.envelope.release_seconds == 0.3);
}

TEST_CASE("shape controls: envelope, tape, filter and A/B edit the zone; tape left per note", "[ui][shape]")
{
    pun::ui::ShapeCtlContext c;
    auto z = take_zone();
    z = pun::ui::set_shape_value(z, ShapeCtl::attack, 0.5f, c);
    z = pun::ui::set_shape_value(z, ShapeCtl::decay, 0.001f, c); // the minimum is 0
    z = pun::ui::set_shape_value(z, ShapeCtl::sustain, 0.6f, c);
    z = pun::ui::set_shape_value(z, ShapeCtl::release, 2.0f, c);
    CHECK(z.amp.attack_seconds == Approx(0.5));
    CHECK(z.amp.decay_seconds == 0.0);
    CHECK(z.amp.sustain_level == Approx(0.6f));
    CHECK(z.amp.release_seconds == Approx(2.0));

    auto s = pun::ui::shape_ctl_states(z, {}, c);
    CHECK(at(s, ShapeCtl::tape_length).dim);
    CHECK(at(s, ShapeCtl::tape_left).text == "TAPE OFF");
    z = pun::ui::set_shape_on(z, ShapeCtl::tape_on, true, c);
    z = pun::ui::set_shape_value(z, ShapeCtl::tape_length, 4.0f, c);
    z = pun::ui::set_shape_value(z, ShapeCtl::tape_rewind, 0.01f, c); // the minimum: at once
    z = pun::ui::set_shape_choice(z, ShapeCtl::tape_mode, 1, c);
    CHECK(z.tape.on);
    CHECK(z.tape.length_seconds == Approx(4.0));
    CHECK(z.tape.rewind_seconds == 0.0);
    CHECK(z.tape.mode == pun::engine::TapeMode::resume);
    pun::ui::Playhead h;
    h.note = 60;
    h.tape_left_ms = 1000;
    pun::ui::Playhead off = h;
    off.tape_left_ms = pun::engine::VoicePositionEvent::no_tape;
    const auto left = pun::ui::tape_left({h, off}, z.tape);
    REQUIRE(left.size() == 1);
    CHECK(left[0].note == "C3");
    CHECK(left[0].fraction == Approx(0.25f));
    s = pun::ui::shape_ctl_states(z, {}, c, {h});
    CHECK(at(s, ShapeCtl::tape_left).text == "C3 25\n");
    CHECK_FALSE(at(s, ShapeCtl::tape_length).dim);

    CHECK(at(s, ShapeCtl::cutoff).dim);
    z = pun::ui::set_shape_choice(z, ShapeCtl::filter_type, 1, c);
    z = pun::ui::set_shape_value(z, ShapeCtl::cutoff, 800.0f, c);
    z = pun::ui::set_shape_value(z, ShapeCtl::reso, 0.4f, c);
    z = pun::ui::set_shape_value(z, ShapeCtl::filter_env, -3.0f, c);
    CHECK(z.filter.type == pun::engine::FilterType::low_pass);
    CHECK(z.filter.cutoff_hz == Approx(800.0));
    CHECK(z.filter.resonance == Approx(0.4f));
    CHECK(z.filter.env_octaves == Approx(-3.0));
    CHECK_FALSE(at(pun::ui::shape_ctl_states(z, {}, c), ShapeCtl::cutoff).dim);

    // A/B: B's own S..E, loop and time through the sound choice (0029).
    z.b.source = sine(96000, 330.0);
    z.b.sample = z.b.source;
    z.b.shape.mode = TimeMode::seconds;
    z.b.shape.seconds = 2.0;
    z = pun::ui::set_shape_value(z, ShapeCtl::balance, 0.8f, c);
    z = pun::ui::set_shape_value(z, ShapeCtl::b_offset, -7.4f, c);
    CHECK(z.balance == Approx(0.8f));
    CHECK(z.b_offset_semitones == -7);
    c.target = SoundSlot::b;
    s = pun::ui::shape_ctl_states(z, {}, c);
    CHECK(at(s, ShapeCtl::sound).index == 1);
    CHECK(at(s, ShapeCtl::sound).reason.empty());
    CHECK(at(s, ShapeCtl::time_mode).index == 2);
    z = pun::ui::set_shape_value(z, ShapeCtl::time_value, 1.0f, c);
    CHECK(z.b.shape.seconds == Approx(1.0));
    CHECK(z.shape.mode == TimeMode::bars); // A untouched
    z = pun::ui::set_shape_on(z, ShapeCtl::loop_on, true, c);
    CHECK(z.b.loop.on);
    CHECK_FALSE(z.loop.on);
}

TEST_CASE("shape controls: MIDI learn names, value actions for knobs and handles", "[ui][shape]")
{
    using pun::ui::Handle;
    CHECK(pun::ui::shape_action_name(ShapeCtl::cutoff) == "shape_cutoff");
    CHECK(pun::ui::shape_handle_action_name(Handle::start, SoundSlot::b) == "shape_b_start");
    CHECK(pun::ui::shape_handle_action_name(Handle::attack, SoundSlot::a) == "shape_attack");
    for (std::size_t i = 0; i < pun::ui::shape_ctl_count; ++i) {
        const auto ctl = static_cast<ShapeCtl>(i);
        if (pun::ui::shape_ctl_spec(ctl).kind == pun::ui::CtlKind::display) {
            CHECK_FALSE(pun::ui::parse_shape_action(pun::ui::shape_action_name(ctl)));
            continue;
        }
        const auto a = pun::ui::parse_shape_action(pun::ui::shape_action_name(ctl));
        REQUIRE(a.has_value());
        CHECK(a->ctl == ctl);
    }
    const auto h = pun::ui::parse_shape_action("shape_a_loop_end");
    REQUIRE(h.has_value());
    CHECK(h->handle == Handle::loop_end);
    CHECK(h->slot == SoundSlot::a);
    CHECK(pun::ui::parse_shape_action("shape_page")->page);
    CHECK_FALSE(pun::ui::parse_shape_action("sound_stop"));
    CHECK(pun::ui::is_shape_value_action("shape_cutoff"));
    CHECK(pun::ui::is_shape_value_action("shape_balance"));
    CHECK(pun::ui::is_shape_value_action("shape_b_end"));
    CHECK_FALSE(pun::ui::is_shape_value_action("shape_loop"));
    CHECK_FALSE(pun::ui::is_shape_value_action("shape_filter"));
    CHECK_FALSE(pun::ui::is_shape_value_action("shape_page"));
    CHECK_FALSE(pun::ui::is_shape_value_action("play"));

    // A learned value binding is a value action in the mapping.
    const auto m = pun::ui::learn_binding(pun::engine::default_mapping(), "midi:ch1:cc:74", "shape_cutoff", true);
    CHECK(m.bindings[0].action.app_value);
    CHECK_FALSE(pun::ui::learn_binding(m, "midi:ch1:cc:75", "shape_loop").bindings[0].action.app_value);

    // A handle from a CC: across the whole sound, free (ADR 0126).
    const auto z = pun::ui::set_shape_handle(take_zone(), Handle::end, SoundSlot::a, 0.74f);
    CHECK(z.shape.end == 284160);
    const auto s = pun::ui::set_shape_handle(take_zone(), Handle::start, SoundSlot::a, 0.0f);
    CHECK(s.shape.start == 0);

    // The demo states: a page suffix, the tape and P-P struck.
    const auto d = pun::ui::parse_shape_demo("ab-p3");
    REQUIRE(d.has_value());
    CHECK(d->b);
    CHECK(d->page == 2);
    const auto tape = pun::ui::demo_shape_zone(*pun::ui::parse_shape_demo("tape"), rate);
    CHECK(tape.tape.on);
    CHECK(tape.filter.type == pun::engine::FilterType::low_pass);
    const auto struck = pun::ui::demo_shape_zone(*pun::ui::parse_shape_demo("struck"), rate);
    CHECK(at(pun::ui::shape_ctl_states(struck, {}, {}), ShapeCtl::direction).struck == "P-P NEEDS LOOP");
    CHECK_FALSE(pun::ui::parse_shape_demo("a-px"));
}

TEST_CASE("shape controls: end to end, the keys polled; ROOT by hand, Fine, SET ROOT, REC / KEEP into B", "[ui][shape]")
{
    EngineConfig config;
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    Engine engine(config);
    constexpr std::uint32_t block = 480;
    engine.prepare(rate, block);
    std::vector<pun::engine::Command> sent;
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) {
        sent.push_back(c);
        return engine.push_command(c);
    });
    std::vector<float> l(block), r(block);
    float* out[] = {l.data(), r.data()};
    double now = 0.0;
    const auto frame = [&] {
        engine.render(nullptr, 0, out, 2, block);
        now += 10.0;
        return model.update(now);
    };

    // The test tone (no source): no key; the header shows its own root.
    REQUIRE(model.publish_zone(0, pun::platform::make_test_tone_snapshot()->zone));
    (void)frame();
    CHECK_FALSE(model.shape().keys[0].keyed);
    CHECK(pun::ui::shape_root_text(model.shape().zone, model.shape().keys, SoundSlot::a) == "ROOT A3 +00 CT (GIVEN)");
    CHECK_FALSE(model.nudge_root(0, SoundSlot::a, 1)); // nothing to set
    // The TRACKS cell's root too (it read TrackView's default, C3).
    CHECK(model.state().tracks[0].root_note == 69);
    CHECK(model.state().tracks[0].root_origin == pun::engine::RootOrigin::given);

    // A sine at 220 Hz (A2 = 57 with C3 = 60): its key is found.
    REQUIRE(model.publish_zone(0, take_zone()));
    while (engine.render_shape_next() || engine.analyze_key_next()) {
    }
    CHECK((frame() & pun::ui::dirty_shape) != 0);
    REQUIRE(model.shape().keys[0].keyed);
    CHECK(model.shape().keys[0].note == 57);
    CHECK(model.shape().keys[0].origin == pun::engine::RootOrigin::detected);

    // + by hand: a semitone up, shown at once.
    REQUIRE(model.nudge_root(0, SoundSlot::a, 1));
    CHECK(model.shape().keys[0].note == 58);
    CHECK(model.shape().keys[0].origin == pun::engine::RootOrigin::by_hand);
    REQUIRE(model.set_root_cents(0, SoundSlot::a, 20.0));
    CHECK(model.shape().keys[0].cents == Approx(20.0));
    CHECK(pun::ui::shape_root_text(model.shape().zone, model.shape().keys, SoundSlot::a) ==
          "ROOT A#2 +20 CT (BY HAND)");
    REQUIRE(model.clear_root(0, SoundSlot::a));
    CHECK(model.shape().keys[0].note == 57);

    // SET ROOT armed for A, shown as armed; the next note sets it.
    model.arm_set_root(SoundSlot::a, true);
    CHECK(model.shape().keys[0].armed);
    CHECK(at(pun::ui::shape_ctl_states(model.shape().zone, model.shape().keys, {}), ShapeCtl::set_root).text ==
          "PLAY A KEY");
    REQUIRE(engine.push_command(pun::engine::Command::make_note_on(64, 1.0f, 0, 0)));
    (void)frame();
    (void)engine.apply_pending_root();
    (void)frame();
    CHECK_FALSE(model.shape().keys[0].armed);
    CHECK(model.shape().keys[0].note == 64);

    // REC / KEEP into B (issue #98): take commands into B.
    sent.clear();
    REQUIRE(model.press_take_rec(0, SoundSlot::b));
    REQUIRE(model.press_keep(0, 2, SoundSlot::b));
    REQUIRE(sent.size() == 2);
    CHECK(sent[0].type == pun::engine::CommandType::stop_take);
    CHECK(sent[0].payload.stop_take.rec);
    CHECK(sent[0].payload.stop_take.into == 1);
    CHECK(sent[1].payload.stop_take.bars == 2);
    CHECK(sent[1].payload.stop_take.into == 1);

    // Their tiles: REC B shows the take running and its seconds; the KEEP
    // armed is lit; a KEEP that doesn't fit is unavailable (crossed out).
    pun::ui::ShapeCtlContext ctx;
    ctx.recording = true;
    ctx.rec_seconds = 4.27;
    ctx.keep_armed_bars = 2;
    ctx.keep_fits = {true, true, false};
    const auto st = pun::ui::shape_ctl_states(model.shape().zone, model.shape().keys, ctx);
    CHECK(at(st, ShapeCtl::rec_into_b).active);
    CHECK(at(st, ShapeCtl::rec_into_b).text == "STOP 4.2");
    CHECK(at(st, ShapeCtl::keep_into_b_2).active);
    CHECK_FALSE(at(st, ShapeCtl::keep_into_b_1).active);
    CHECK(at(st, ShapeCtl::keep_into_b_4).reason == "TOO LONG");
    CHECK(at(pun::ui::shape_ctl_states(model.shape().zone, model.shape().keys, {}), ShapeCtl::rec_into_b).text ==
          "REC");
    CHECK(pun::ui::parse_shape_action("shape_rec_into_b").has_value());
    CHECK(pun::ui::parse_shape_action("shape_keep_into_b_4").has_value());
    CHECK_FALSE(pun::ui::parse_shape_action("shape_stop_into_b"));

    // A filter edit published: the engine's zone has it.
    const auto edited = pun::ui::set_shape_choice(model.shape().zone, ShapeCtl::filter_type, 2, {});
    REQUIRE(model.publish_zone(0, edited));
    CHECK(engine.track_zone(0)->filter.type == pun::engine::FilterType::high_pass);
    CHECK(model.track_zone(0)->filter.type == pun::engine::FilterType::high_pass);
    CHECK_FALSE(model.track_zone(16).has_value());
}

TEST_CASE("shape controls: REC A, KEEP A 1 / 2 / 4 and LOAD A (issue #102): tiles, layout at 1280 and 1920, learn",
          "[ui][shape]")
{
    SamplerZone z;
    z.source = sine(96000, 220.0);
    z.sample = z.source;

    // Idle: REC, the lengths, LOAD A; B's beside them.
    const auto idle = pun::ui::shape_ctl_states(z, {}, {});
    CHECK(at(idle, ShapeCtl::rec_into_a).text == "REC");
    CHECK_FALSE(at(idle, ShapeCtl::rec_into_a).active);
    CHECK(at(idle, ShapeCtl::keep_into_a_1).text == "1");
    CHECK(at(idle, ShapeCtl::keep_into_a_4).text == "4");
    CHECK(at(idle, ShapeCtl::load_into_a).text == "LOAD A");
    CHECK(at(idle, ShapeCtl::load_into_a).reason.empty());
    CHECK(at(idle, ShapeCtl::load_into_b).text == "LOAD B"); // issue #169: was LOAD INTO B

    // A REC take into A: REC A lit with its seconds; REC B reads STOP (a tap
    // stops it too) unlit. A KEEP armed from A lights A's length only.
    pun::ui::ShapeCtlContext ctx;
    ctx.recording = true;
    ctx.rec_into = SoundSlot::a;
    ctx.rec_seconds = 1.26;
    ctx.keep_armed_bars = 4;
    ctx.keep_into = SoundSlot::a;
    ctx.keep_fits = {true, false, false};
    const auto st = pun::ui::shape_ctl_states(z, {}, ctx);
    CHECK(at(st, ShapeCtl::rec_into_a).active);
    CHECK(at(st, ShapeCtl::rec_into_a).text == "STOP 1.2");
    CHECK_FALSE(at(st, ShapeCtl::rec_into_b).active);
    CHECK(at(st, ShapeCtl::rec_into_b).text == "STOP");
    CHECK(at(st, ShapeCtl::keep_into_a_4).active);
    CHECK_FALSE(at(st, ShapeCtl::keep_into_b_4).active);
    CHECK(at(st, ShapeCtl::keep_into_a_2).reason == "TOO LONG");
    CHECK(at(st, ShapeCtl::keep_into_b_2).reason == "TOO LONG");
    CHECK(at(st, ShapeCtl::keep_into_a_1).reason.empty());

    // No sound: unavailable.
    CHECK(at(pun::ui::shape_ctl_states(SamplerZone{}, {}, {}), ShapeCtl::rec_into_a).reason == "NO SOUND");

    // Learnable, as presses.
    for (const auto* name : {"shape_rec_into_a", "shape_keep_into_a_1", "shape_keep_into_a_2", "shape_keep_into_a_4",
                             "shape_load_into_a"}) {
        INFO(name);
        const auto a = pun::ui::parse_shape_action(name);
        REQUIRE(a.has_value());
        REQUIRE(a->ctl.has_value());
        CHECK(pun::ui::shape_action_name(*a->ctl) == name);
        CHECK_FALSE(pun::ui::is_shape_value_action(name));
    }

    // Layout: one section, REC (58; 80 before SOUNDS... came after OSC A,
    // issue #182), KEEP 44 x 3, LOAD A (58; 80 before OSC A came beside it,
    // issue #169), in a row.
    // 1280 A alone keeps its two rows a page and two pages (REC A after the
    // envelope: issue #152's switch and VEL moved it to page 2, with the
    // tape; issue #171's FM row, with the first row's tiles narrower, brings
    // it back to page 1, the envelope's row); 1920 shows all on one page in
    // three rows (A's first in the second, A/B in the third).
    for (const auto& [w, h, b] : {std::tuple{960, 372, false}, std::tuple{1440, 652, true}}) {
        const auto area = pun::ui::Rect{0, 0, w, h};
        const auto l0 = pun::ui::layout_shape_controls(area, 0);
        int page = -1;
        for (int p = 0; p < l0.pages; ++p) {
            if (pun::ui::layout_shape_controls(area, p).shown[static_cast<std::size_t>(ShapeCtl::rec_into_a)]) {
                page = p;
            }
        }
        REQUIRE(page >= 0);
        const auto l = pun::ui::layout_shape_controls(area, page);
        const auto r = [&](ShapeCtl c) { return l.rects[static_cast<std::size_t>(c)]; };
        CHECK(r(ShapeCtl::rec_into_a).w == 52); // issue #194: 58 -> 52 (SAVE SOUND's room)
        CHECK(r(ShapeCtl::keep_into_a_1).w == 44);
        CHECK(r(ShapeCtl::load_into_a).w == 52);
        CHECK(r(ShapeCtl::keep_into_a_1).y == r(ShapeCtl::rec_into_a).y);
        CHECK(r(ShapeCtl::load_into_a).y == r(ShapeCtl::rec_into_a).y);
        CHECK(r(ShapeCtl::keep_into_a_1).x > r(ShapeCtl::rec_into_a).x);
        CHECK(r(ShapeCtl::load_into_a).x > r(ShapeCtl::keep_into_a_4).x);
        if (w == 960) {
            // ADR 0466: pages; the A·B page first, the edited sound's row on it.
            CHECK(l0.shape.mode == pun::ui::ShapeMode::pages);
            CHECK(l0.pages == 3);
            CHECK(page == 0);
            CHECK(r(ShapeCtl::rec_into_a).y == l.shape.rows[0]);
            CHECK(r(ShapeCtl::sound).x < r(ShapeCtl::rec_into_a).x);
            CHECK_FALSE(l.shown[static_cast<std::size_t>(ShapeCtl::rec_into_b)]);
        } else {
            // ADR 0466: two lanes, each sound's row in its lane's band.
            CHECK(l0.shape.mode == pun::ui::ShapeMode::lanes);
            CHECK(l0.pages == 1);
            CHECK(l0.rows == 3);
            CHECK(inside(r(ShapeCtl::rec_into_a), l.shape.lanes[0].band));
            CHECK(inside(r(ShapeCtl::rec_into_b), l.shape.lanes[1].band));
            CHECK(r(ShapeCtl::rec_into_b).x < r(ShapeCtl::rec_into_a).x); // both right-aligned: B's row is longer
            CHECK(r(ShapeCtl::rec_into_b).y > r(ShapeCtl::rec_into_a).y);
        }
    }
}

TEST_CASE("shape controls: the AMP | FILTER switch (issue #152): views, places, the filter's tiles and VEL, learn",
          "[ui][shape]")
{
    using pun::ui::EnvView;
    using pun::ui::Handle;
    pun::ui::ShapeCtlContext c;
    auto z = take_zone();
    // A set without a filter envelope copies the amp's in (0174); here they differ.
    z.amp = {0.08, 0.6, 0.6f, 1.2};
    z.filter.envelope = pun::engine::FilterSettings::default_envelope;

    // The switch: AMP / FILTER, the view's state. Choosing changes no zone.
    CHECK(pun::ui::shape_ctl_choices(ShapeCtl::envelope) == std::vector<std::string>{"AMP", "FILTER", "FM", "PITCH"});
    CHECK(at(pun::ui::shape_ctl_states(z, {}, c), ShapeCtl::envelope).index == 0);
    c.env = EnvView::filter;
    CHECK(at(pun::ui::shape_ctl_states(z, {}, c), ShapeCtl::envelope).index == 1);
    const auto same = pun::ui::set_shape_choice(z, ShapeCtl::envelope, 1, c);
    CHECK(same.amp == z.amp);
    CHECK(same.filter.envelope == z.filter.envelope);

    // Each view shows its own envelope tiles in the same places; VEL only in
    // FILTER, beside Release; every other control stays where it was.
    for (const auto& [w, h, b] : {std::tuple{960, 372, false}, std::tuple{1440, 652, true}}) {
        const auto area = pun::ui::Rect{0, 0, w, h};
        const int page = w == 960 ? 2 : 0; // ADR 0466: TRACK's page at 1280
        const auto amp = pun::ui::layout_shape_controls(area, page, EnvView::amp);
        const auto flt = pun::ui::layout_shape_controls(area, page, EnvView::filter);
        const auto i = [](ShapeCtl x) { return static_cast<std::size_t>(x); };
        INFO("width " << w);
        REQUIRE(amp.shown[i(ShapeCtl::attack)]);
        CHECK(amp.pages == flt.pages);
        for (const auto& [f, a] : {std::pair{ShapeCtl::filter_attack, ShapeCtl::attack},
                                  std::pair{ShapeCtl::filter_decay, ShapeCtl::decay},
                                  std::pair{ShapeCtl::filter_sustain, ShapeCtl::sustain},
                                  std::pair{ShapeCtl::filter_release, ShapeCtl::release}}) {
            CHECK(pun::ui::shape_ctl_place_of(f) == a);
            CHECK(flt.rects[i(f)] == amp.rects[i(a)]);
            CHECK(flt.shown[i(f)]);
            CHECK_FALSE(flt.shown[i(a)]);
            CHECK_FALSE(amp.shown[i(f)]);
        }
        CHECK_FALSE(amp.shown[i(ShapeCtl::filter_vel)]);
        CHECK(flt.shown[i(ShapeCtl::filter_vel)]);
        CHECK(flt.rects[i(ShapeCtl::filter_vel)].y == flt.rects[i(ShapeCtl::filter_release)].y);
        CHECK(flt.rects[i(ShapeCtl::filter_vel)].x > flt.rects[i(ShapeCtl::filter_release)].right());
        CHECK(flt.rects[i(ShapeCtl::envelope)].right() < flt.rects[i(ShapeCtl::filter_attack)].x);
        CHECK(amp.shown[i(ShapeCtl::envelope)]);
        for (std::size_t k = 0; k < pun::ui::shape_ctl_count; ++k) {
            const auto ctl = static_cast<ShapeCtl>(k);
            if (pun::ui::shape_ctl_in_view(ctl, EnvView::amp) && pun::ui::shape_ctl_in_view(ctl, EnvView::filter)) {
                CHECK(amp.rects[k] == flt.rects[k]);
                CHECK(amp.shown[k] == flt.shown[k]);
            }
        }
    }

    // The filter's tiles have the amp's ranges; their defaults are 0174's.
    for (const auto& [f, a] : {std::pair{ShapeCtl::filter_attack, ShapeCtl::attack},
                              std::pair{ShapeCtl::filter_decay, ShapeCtl::decay},
                              std::pair{ShapeCtl::filter_release, ShapeCtl::release}}) {
        const auto fs = pun::ui::shape_ctl_value_spec(f);
        const auto as = pun::ui::shape_ctl_value_spec(a);
        CHECK(fs.min == as.min);
        CHECK(fs.max == as.max);
        CHECK(fs.curve == as.curve);
    }
    CHECK(pun::ui::shape_ctl_value_spec(ShapeCtl::filter_attack).def == Approx(0.001f));
    CHECK(pun::ui::shape_ctl_value_spec(ShapeCtl::filter_decay).def == Approx(0.5f));
    CHECK(pun::ui::shape_ctl_value_spec(ShapeCtl::filter_sustain).def == 0.0f);
    CHECK(pun::ui::shape_ctl_value_spec(ShapeCtl::filter_release).def == Approx(0.3f));
    const auto vel = pun::ui::shape_ctl_value_spec(ShapeCtl::filter_vel);
    CHECK(vel.min == 0.0f);
    CHECK(vel.max == 100.0f);
    CHECK(vel.def == 0.0f);
    CHECK(vel.unit == "%");

    // The tiles edit the filter's envelope and VEL, never the amp's.
    auto e = pun::ui::set_shape_value(z, ShapeCtl::filter_attack, 0.25f, c);
    e = pun::ui::set_shape_value(e, ShapeCtl::filter_decay, 2.0f, c);
    e = pun::ui::set_shape_value(e, ShapeCtl::filter_sustain, 0.4f, c);
    e = pun::ui::set_shape_value(e, ShapeCtl::filter_release, 0.001f, c); // the minimum is 0
    e = pun::ui::set_shape_value(e, ShapeCtl::filter_vel, 60.0f, c);
    CHECK(e.filter.envelope.attack_seconds == Approx(0.25));
    CHECK(e.filter.envelope.decay_seconds == Approx(2.0));
    CHECK(e.filter.envelope.sustain_level == Approx(0.4f));
    CHECK(e.filter.envelope.release_seconds == 0.0);
    CHECK(e.filter.env_velocity == Approx(0.6f));
    CHECK(e.amp == z.amp);
    CHECK(pun::ui::set_shape_value(e, ShapeCtl::filter_vel, 250.0f, c).filter.env_velocity == 1.0f);
    // And the amp's tiles the amp's, in either view.
    CHECK(pun::ui::set_shape_value(e, ShapeCtl::attack, 0.5f, c).filter.envelope == e.filter.envelope);

    // What they show; dim with the filter off, as Cutoff.
    auto s = pun::ui::shape_ctl_states(e, {}, c);
    CHECK(at(s, ShapeCtl::filter_attack).value == Approx(0.25f));
    CHECK(at(s, ShapeCtl::filter_decay).value == Approx(2.0f));
    CHECK(at(s, ShapeCtl::filter_sustain).value == Approx(0.4f));
    CHECK(at(s, ShapeCtl::filter_vel).value == Approx(60.0f));
    CHECK(at(s, ShapeCtl::attack).value == Approx(0.08f));
    for (const auto x : {ShapeCtl::filter_attack, ShapeCtl::filter_decay, ShapeCtl::filter_sustain,
                         ShapeCtl::filter_release, ShapeCtl::filter_vel}) {
        CHECK(at(s, x).dim);
    }
    CHECK_FALSE(at(s, ShapeCtl::attack).dim);
    e.filter.type = pun::engine::FilterType::low_pass;
    s = pun::ui::shape_ctl_states(e, {}, c);
    CHECK_FALSE(at(s, ShapeCtl::filter_attack).dim);
    CHECK_FALSE(at(s, ShapeCtl::filter_vel).dim);

    // MIDI learn: the switch is a press (it flips), the tiles value actions;
    // the envelope handles name the view's tiles.
    CHECK(pun::ui::shape_action_name(ShapeCtl::envelope) == "shape_envelope");
    CHECK(pun::ui::shape_action_name(ShapeCtl::filter_attack) == "shape_filter_attack");
    CHECK(pun::ui::shape_action_name(ShapeCtl::filter_vel) == "shape_filter_vel");
    CHECK_FALSE(pun::ui::is_shape_value_action("shape_envelope"));
    for (const auto* name : {"shape_filter_attack", "shape_filter_decay", "shape_filter_sustain",
                             "shape_filter_release", "shape_filter_vel"}) {
        CHECK(pun::ui::is_shape_value_action(name));
    }
    CHECK(pun::ui::parse_shape_action("shape_filter")->ctl == ShapeCtl::filter_type); // the type, unchanged
    CHECK(pun::ui::shape_handle_action_name(Handle::attack, SoundSlot::a, EnvView::filter) == "shape_filter_attack");
    CHECK(pun::ui::shape_handle_action_name(Handle::release, SoundSlot::a, EnvView::filter) == "shape_filter_release");
    CHECK(pun::ui::shape_handle_action_name(Handle::decay, SoundSlot::a, EnvView::amp) == "shape_decay");
    CHECK(pun::ui::shape_handle_action_name(Handle::end, SoundSlot::b, EnvView::filter) == "shape_b_end");
}
