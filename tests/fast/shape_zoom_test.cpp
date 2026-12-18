// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SHAPE's waveform zoom (issue #97): the visible range's maths in ui_model,
// without a window: zoom about a point, the clamps, the fit after a take,
// the double-tap toggle, scrolling at the edge while a handle is dragged,
// pinned handles, the overview strip, the MIDI value actions, the demo
// states, and the column peaks of a zoomed range from the pyramid.

#include <pun/engine/sample.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

using Catch::Approx;
using pun::engine::Sample;
using pun::engine::SamplerZone;
using pun::engine::SoundSlot;
using pun::ui::Handle;
using pun::ui::Rect;
using pun::ui::WaveView;

namespace {

constexpr double rate = 48000.0;
constexpr std::int64_t frames = 384000; // 4 bars at 120 BPM

std::shared_ptr<const Sample> sine(std::int64_t n, double hz, double amp = 0.5)
{
    std::vector<float> v(static_cast<std::size_t>(n));
    for (std::int64_t i = 0; i < n; ++i) {
        v[static_cast<std::size_t>(i)] = static_cast<float>(amp * std::sin(2.0 * 3.14159265358979 * hz * static_cast<double>(i) / rate));
    }
    return Sample::make_mono(rate, v);
}

// A take trimmed to bars 2-4 (S 96000, E 384000).
SamplerZone take_zone()
{
    SamplerZone z;
    z.source = sine(frames, 100.0);
    z.sample = z.source;
    z.shape.mode = pun::engine::TimeMode::bars;
    z.shape.bars = 3.0;
    z.shape.tempo_bpm = 120.0;
    z.shape.start = 96000;
    return z;
}

} // namespace

TEST_CASE("shape zoom: about a point, the narrowest and widest views, scrolling clamps", "[ui][shape]")
{
    using namespace pun::ui;
    CHECK(whole_view(frames) == WaveView{0.0, 384000.0});
    // The narrowest: 16 level-0 buckets (4 frames each here), at least 64.
    CHECK(overview_base(frames) == 4);
    CHECK(min_view_span(frames) == 64.0);
    CHECK(min_view_span(48000 * 30) == 256.0); // 30 s: 16-frame buckets
    CHECK(min_view_span(10) == 10.0);          // never more than the sound

    const Rect wave{10, 0, 940, 80};
    const WaveView whole = whole_view(frames);
    // Twice as close about frame 100000: it stays under the pointer.
    const double x_before = frame_x(wave, whole, 100000.0);
    const auto v = zoom_view(whole, frames, 100000.0, 2.0);
    CHECK(v.span() == Approx(192000.0));
    CHECK(v.from == Approx(50000.0));
    CHECK(frame_x(wave, v, 100000.0) == Approx(x_before));
    CHECK(x_frame(wave, v, x_before) == Approx(100000.0));
    // And back out: the whole sound again.
    const auto back = zoom_view(v, frames, 100000.0, 0.5);
    CHECK(back.from == Approx(0.0).margin(1e-6));
    CHECK(back.to == Approx(384000.0));
    // Far in: stops at the narrowest; far out: the whole sound.
    CHECK(zoom_view(whole, frames, 200000.0, 1e9).span() == Approx(64.0));
    CHECK(zoom_view(v, frames, 0.0, 1e-9) == whole);
    // About a point near the end: the view stays inside the sound.
    const auto end = zoom_view(whole, frames, 383000.0, 10.0);
    CHECK(end.to <= 384000.0);
    CHECK(end.from >= 0.0);
    CHECK(end.span() == Approx(38400.0));
    // Scrolling stops at the ends; the span is kept.
    const auto right = scroll_view(v, frames, 1e9);
    CHECK(right.to == Approx(384000.0));
    CHECK(right.span() == Approx(v.span()));
    CHECK(scroll_view(v, frames, -1e9).from == 0.0);
    // clamp_view: an invalid view is the whole sound, a narrow one widens.
    CHECK(clamp_view(WaveView{}, frames) == whole);
    CHECK(clamp_view(WaveView{1000.0, 1010.0}, frames).span() == Approx(64.0));
    CHECK(view_around(frames, 0.0, 1000.0) == WaveView{0.0, 1000.0});
    CHECK(in_view(v, 100000.0));
    CHECK_FALSE(in_view(v, 300000.0));
}

TEST_CASE("shape zoom: the fit after a take is S..E; a double-tap toggles fit and the whole sound", "[ui][shape]")
{
    using namespace pun::ui;
    const auto s = shape_sound(take_zone(), SoundSlot::a);
    CHECK(s.view == whole_view(frames)); // shape_sound: the whole sound until the app sets one
    const auto fit = fit_view(s);
    // S..E (288000 frames) with a 16th either side, inside the sound.
    CHECK(fit.from == Approx(96000.0 - 18000.0));
    CHECK(fit.to == Approx(384000.0));
    CHECK(toggle_fit(fit, s) == whole_view(frames));
    CHECK(toggle_fit(whole_view(frames), s) == fit);
    CHECK(toggle_fit(WaveView{1000.0, 2000.0}, s) == fit); // any other view: the fit
    // S..E all of the sound: the fit is the whole sound.
    auto z = take_zone();
    z.shape.start = 0;
    z.shape.bars = 4.0;
    CHECK(fit_view(shape_sound(z, SoundSlot::a)) == whole_view(frames));
}

TEST_CASE("shape zoom: a handle dragged to the edge scrolls the view, and moves on with it", "[ui][shape]")
{
    using namespace pun::ui;
    const Rect wave{10, 0, 940, 80};
    const WaveView v{100000.0, 200000.0};
    // Inside: no scroll. In the edge zone or past it: that way, faster further.
    CHECK(edge_scroll_frames(v, wave, 480.0, 0.016) == 0.0);
    CHECK(edge_scroll_frames(v, wave, wave.x + shape::edge_zone + 1.0, 0.016) == 0.0);
    const double near = edge_scroll_frames(v, wave, wave.right() - 4.0, 0.016);
    const double far = edge_scroll_frames(v, wave, wave.right() + 400.0, 0.016);
    CHECK(near > 0.0);
    CHECK(far > near);
    CHECK(far == Approx(2.0 * v.span() * 0.016)); // at most two views a second
    CHECK(edge_scroll_frames(v, wave, wave.x - 50.0, 0.016) < 0.0);
    CHECK(edge_scroll_frames(v, wave, wave.right() + 400.0, 0.0) == 0.0);

    // E (at the sound's end) dragged left past a zoomed view's left edge:
    // held there, the view scrolls left every tick and E follows the
    // pointer's frame.
    auto zone = take_zone();
    WaveView view{200000.0, 300000.0};
    const double x = wave.x - 40.0;
    double last = 1e30;
    for (int tick = 0; tick < 30; ++tick) {
        view = scroll_view(view, frames, edge_scroll_frames(view, wave, x, 1.0 / 60.0));
        zone = drag_handle(zone, SoundSlot::a, Handle::end, x_frame(wave, view, x), 0.6, false);
        const auto end = static_cast<double>(shape_sound(zone, SoundSlot::a).end);
        CHECK(end <= last);
        last = end;
    }
    CHECK(view.from < 200000.0);
    CHECK(last < 200000.0);
    CHECK(last > 96000.0); // still after S
}

TEST_CASE("shape zoom: handles off the view are pinned to its edge and still grabbed; the overview strip",
          "[ui][shape]")
{
    using namespace pun::ui;
    const auto layout = layout_shape(960, 372, false);
    const auto& strip = layout.strips[0];
    const Rect bounds{shape::pad, 0, 960 - 2 * shape::pad, 372};
    const auto s = shape_sound(take_zone(), SoundSlot::a);
    std::array<ShapeSound, 2> sounds{s, ShapeSound{}};
    // Zoomed in on the middle: S (96000) is off to the left, E to the right.
    sounds[0].view = {200000.0, 260000.0};
    const auto s_tab = tab_rect(strip, sounds[0].view, 96000.0, true, bounds);
    const auto e_tab = tab_rect(strip, sounds[0].view, 384000.0, true, bounds);
    CHECK(s_tab.x == bounds.x);
    CHECK(e_tab.right() == bounds.right());
    pun::engine::AmpEnvelopeSettings amp;
    CHECK(hit_handle(layout, sounds, amp, s_tab.x + 10, s_tab.y + 20, bounds).handle == Handle::start);
    CHECK(hit_handle(layout, sounds, amp, e_tab.x + 30, e_tab.y + 20, bounds).handle == Handle::end);
    // The envelope's handles off the view are not grabbed (nor drawn).
    sounds[0].view = {300000.0, 360000.0};
    const auto a_centre = envelope_handle_centre(strip.wave, sounds[0].view, envelope_geometry(amp, sounds[0], 2).a, bounds);
    CHECK(hit_handle(layout, sounds, amp, a_centre[0], a_centre[1], bounds).handle != Handle::attack);
    sounds[0].view = {200000.0, 260000.0};
    // Pressed, a pinned handle comes to the pointer (its value unchanged).
    const auto revealed = reveal_at(sounds[0].view, frames, strip.wave, 96000.0, s_tab.x + 10.0);
    CHECK(revealed.span() == Approx(60000.0));
    CHECK(frame_x(strip.wave, revealed, 96000.0) == Approx(s_tab.x + 10.0));

    // The overview: above the wave, 22 px to grab; x maps over the whole sound.
    CHECK(strip.overview.bottom() < strip.wave.y);
    CHECK(hit_overview(layout, 400, strip.overview.y + 2) == 0);
    CHECK(hit_overview(layout, 400, strip.overview.y - 6) == 0);
    CHECK(hit_overview(layout, 400, strip.wave.y + strip.wave.h / 2) == -1);
    CHECK(hit_overview(layout, 400, strip.wave.y) == -1); // never into the wave
    CHECK(overview_frame(strip.overview, frames, strip.overview.x + strip.overview.w / 2.0) == Approx(192000.0));
    CHECK(overview_frame(strip.overview, frames, -100.0) == 0.0);
    CHECK(hit_wave(layout, 400, strip.wave.y + strip.wave.h / 2) == 0);
    CHECK(hit_wave(layout, 400, strip.top_tabs.y + 10) == -1);
    // A/B: each strip its own overview (both lanes at 1920, ADR 0466).
    const auto ab = layout_shape(1440, 652, true);
    CHECK(hit_overview(ab, 400, ab.strips[1].overview.y + 1) == 1);
}

TEST_CASE("shape zoom: MIDI value actions for zoom and scroll; the demo states", "[ui][shape]")
{
    using namespace pun::ui;
    const auto whole = whole_view(frames);
    CHECK(zoom_amount(whole, frames) == 0.0);
    CHECK(zoom_to_amount(whole, frames, 0.0) == whole);
    CHECK(zoom_to_amount(whole, frames, 1.0).span() == Approx(min_view_span(frames)));
    const auto half = zoom_to_amount(whole, frames, 0.5);
    CHECK(zoom_amount(half, frames) == Approx(0.5));
    CHECK((half.from + half.to) * 0.5 == Approx(192000.0)); // about the view's centre
    CHECK(scroll_to_amount(half, frames, 0.0).from == 0.0);
    CHECK(scroll_to_amount(half, frames, 1.0).to == Approx(384000.0));
    CHECK(scroll_amount(scroll_to_amount(half, frames, 0.25), frames) == Approx(0.25));

    const auto zoom = parse_shape_action("shape_zoom");
    REQUIRE(zoom);
    CHECK(zoom->view == ShapeAction::View::zoom);
    CHECK(parse_shape_action("shape_scroll")->view == ShapeAction::View::scroll);
    CHECK(is_shape_value_action("shape_zoom"));
    CHECK(is_shape_value_action("shape_scroll"));
    CHECK(parse_shape_action("shape_cutoff")->view == ShapeAction::View::none);

    // --demo-shape: "-zoom", "-whole", "-zooming" before the page suffix.
    const auto ab = parse_shape_demo("ab-zoom-p2");
    REQUIRE(ab);
    CHECK(ab->b);
    CHECK(ab->view == ShapeDemo::View::zoom);
    CHECK(ab->page == 1);
    CHECK(parse_shape_demo("a-whole")->view == ShapeDemo::View::whole);
    CHECK(parse_shape_demo("drag-zooming")->view == ShapeDemo::View::zooming);
    CHECK(parse_shape_demo("a")->view == ShapeDemo::View::fit);
    CHECK_FALSE(parse_shape_demo("a-sideways"));
    const auto demo_zone = demo_shape_zone(*ab, rate);
    const auto a = shape_sound(demo_zone, SoundSlot::a);
    const auto z = demo_shape_view(*ab, a, 0.0);
    CHECK(in_view(z, static_cast<double>(a.end))); // zoomed in on E
    CHECK(z.span() == Approx(static_cast<double>(a.frames) / 16.0));
    CHECK(demo_shape_view(*parse_shape_demo("a-whole"), a, 0.0) == whole_view(a.frames));
    CHECK(demo_shape_view(*parse_shape_demo("a"), a, 0.0) == fit_view(a));
    const auto zooming = *parse_shape_demo("a-zooming");
    CHECK(demo_shape_view(zooming, a, 0.0) == fit_view(a));
    CHECK(demo_shape_view(zooming, a, 3000.0).span() < fit_view(a).span() / 8.0);
    // "take": A trimmed to bars 2-4, its fit narrower than the whole sound.
    const auto take = parse_shape_demo("take");
    REQUIRE(take);
    CHECK(take->trim);
    const auto t = shape_sound(demo_shape_zone(*take, rate), SoundSlot::a);
    CHECK(t.start == 96000);
    CHECK(fit_view(t).span() < 0.8 * static_cast<double>(t.frames));
}

TEST_CASE("shape zoom: a zoomed range's column peaks come from the pyramid, cover the samples, and are quick",
          "[ui][shape]")
{
    using namespace pun::ui;
    // 30 s of noise at 48 kHz: 16-frame buckets at level 0.
    const std::int64_t n = 48000 * 30;
    std::vector<float> v(static_cast<std::size_t>(n));
    std::uint32_t seed = 12345u;
    for (auto& x : v) {
        seed = seed * 1664525u + 1013904223u;
        x = static_cast<float>(static_cast<double>(seed >> 8) / 8388608.0 - 1.0) * 0.7f;
    }
    const auto sound = Sample::make_mono(rate, v);
    const auto o = build_overview(*sound);
    REQUIRE(o.base == 16);
    double worst_ms = 0.0;
    for (const auto& view : {whole_view(n), WaveView{100000.0, 400000.0}, WaveView{700000.0, 712000.0},
                             WaveView{1000000.0, 1000256.0}}) {
        const auto t0 = std::chrono::steady_clock::now();
        const auto peaks = column_peaks(o, view.from, view.to, 1440);
        worst_ms = std::max(worst_ms,
                            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        REQUIRE(peaks.size() == 1440);
        // Every column holds its samples' min and max.
        const double per = view.span() / 1440.0;
        for (int c = 0; c < 1440; c += 37) {
            const auto a = static_cast<std::int64_t>(std::floor(view.from + per * c));
            const auto b = std::max(a + 1, static_cast<std::int64_t>(std::ceil(view.from + per * (c + 1))));
            float lo = 1.0f;
            float hi = -1.0f;
            for (std::int64_t f = a; f < b && f < n; ++f) {
                lo = std::min(lo, v[static_cast<std::size_t>(f)]);
                hi = std::max(hi, v[static_cast<std::size_t>(f)]);
            }
            CHECK(peaks[static_cast<std::size_t>(c)].lo <= lo);
            CHECK(peaks[static_cast<std::size_t>(c)].hi >= hi);
        }
    }
    // The message thread's cost per view: well under a millisecond on this
    // machine; a wide margin here (the ADR has the numbers).
    INFO("worst " << worst_ms << " ms");
    CHECK(worst_ms < 20.0);
}
