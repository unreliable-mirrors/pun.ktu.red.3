// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The control primitives' logic (issue #77; ADR 0019, 0025, 0052, 0064):
// fixed-decimal readouts, value curves, drag maths with Shift for fine,
// tap / drag / long press, the two-step delete, the edit strip and the
// modulation brackets.

#include <pun/ui/controls.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

using Catch::Approx;
using pun::ui::Curve;
using pun::ui::EditStripState;
using pun::ui::KnobDrag;
using pun::ui::Polarity;
using pun::ui::PressGesture;
using pun::ui::TwoStepDelete;
using pun::ui::ValueSpec;

namespace {

ValueSpec percent()
{
    ValueSpec s;
    s.min = 0.0f;
    s.max = 100.0f;
    s.def = 50.0f;
    s.decimals = 1;
    s.unit = "%";
    return s;
}

ValueSpec semitones()
{
    ValueSpec s;
    s.min = -24.0f;
    s.max = 24.0f;
    s.decimals = 0;
    s.unit = "ST";
    s.centred = true;
    return s;
}

ValueSpec hertz()
{
    ValueSpec s;
    s.min = 20.0f;
    s.max = 20000.0f;
    s.def = 1000.0f;
    s.decimals = 0;
    s.curve = Curve::exponential;
    return s;
}

} // namespace

TEST_CASE("controls: values print with fixed decimals and never change width")
{
    const auto p = percent();
    CHECK(pun::ui::format_value(p, 5.0f) == "  5.0%");
    CHECK(pun::ui::format_value(p, 62.04f) == " 62.0%");
    CHECK(pun::ui::format_value(p, 100.0f) == "100.0%");
    CHECK(pun::ui::format_value(p, -3.0f) == "  0.0%"); // clamped to the range
    CHECK(pun::ui::format_value(p, 0.0f).size() == pun::ui::format_value(p, 100.0f).size());

    // A range below zero signs positive values; -0 prints as 0.
    const auto st = semitones();
    CHECK(pun::ui::format_value(st, 7.0f) == " +7ST");
    CHECK(pun::ui::format_value(st, -24.0f) == "-24ST");
    CHECK(pun::ui::format_value(st, -0.2f) == "  0ST");

    const auto hz = hertz();
    CHECK(pun::ui::format_value(hz, 1000.0f) == " 1000");
    CHECK(pun::ui::format_value(hz, 20.0f) == "   20");
}

TEST_CASE("controls: linear and exponential value curves, bipolar fills from the middle")
{
    const auto p = percent();
    CHECK(pun::ui::to_normal(p, 25.0f) == Approx(0.25f));
    CHECK(pun::ui::from_normal(p, 0.75f) == Approx(75.0f));
    CHECK(pun::ui::to_normal(p, 150.0f) == Approx(1.0f));
    CHECK(pun::ui::from_normal(p, -1.0f) == Approx(0.0f));

    // Exponential: equal ratios per equal travel.
    const auto hz = hertz();
    CHECK(pun::ui::from_normal(hz, 0.5f) == Approx(std::sqrt(20.0f * 20000.0f)).epsilon(1e-4));
    CHECK(pun::ui::to_normal(hz, 200.0f) == Approx(1.0f / 3.0f).epsilon(1e-4));
    CHECK(pun::ui::to_normal(hz, pun::ui::from_normal(hz, 0.37f)) == Approx(0.37f).epsilon(1e-4));

    CHECK(pun::ui::is_bipolar(semitones()));
    CHECK(pun::ui::fill_origin(semitones()) == Approx(0.5f));
    CHECK_FALSE(pun::ui::is_bipolar(p));
    CHECK(pun::ui::fill_origin(p) == 0.0f);
    CHECK_FALSE(pun::ui::is_bipolar(hz));
    auto db = semitones(); // a fader's dB range spans 0 but fills from the bottom
    db.centred = false;
    CHECK_FALSE(pun::ui::is_bipolar(db));
    CHECK(pun::ui::fill_origin(db) == 0.0f);
}

TEST_CASE("controls: a knob drag covers the range in 200 px, Shift ten times finer, with no jump")
{
    KnobDrag d;
    CHECK_FALSE(d.active());

    d.begin(0.5f, 0.0f);
    CHECK(d.active());
    CHECK(d.move(50.0f, false) == Approx(0.75f));
    CHECK(d.move(150.0f, false) == Approx(1.0f)); // clamped
    CHECK(d.move(130.0f, false) == Approx(0.9f)); // back down from the clamp at once
    d.end();
    CHECK_FALSE(d.active());

    // Shift: ten times finer.
    d.begin(0.5f, 0.0f);
    CHECK(d.move(100.0f, true) == Approx(0.55f));

    // Pressing Shift mid-drag: no jump, only the speed changes.
    d.begin(0.5f, 0.0f);
    CHECK(d.move(20.0f, false) == Approx(0.6f));
    CHECK(d.move(20.0f, true) == Approx(0.6f));
    CHECK(d.move(40.0f, true) == Approx(0.61f));
    CHECK(d.move(40.0f, false) == Approx(0.61f));
    CHECK(d.move(60.0f, false) == Approx(0.71f));

    // Downward (the caller passes -y for a vertical control).
    d.begin(0.3f, -100.0f);
    CHECK(d.move(-160.0f, false) == Approx(0.0f));
}

TEST_CASE("controls: a still press becomes a long press at 500 ms, once; moving first makes it a drag")
{
    PressGesture p;
    CHECK_FALSE(p.pressed());

    SECTION("tap")
    {
        p.down(1000.0, 10.0f, 10.0f);
        CHECK_FALSE(p.move(13.0f, 12.0f)); // within the slop
        CHECK_FALSE(p.update(1499.0));
        CHECK(p.up(1200.0) == PressGesture::Release::tap);
        CHECK_FALSE(p.pressed());
    }
    SECTION("long press fires once, from the timer")
    {
        p.down(1000.0, 10.0f, 10.0f);
        CHECK_FALSE(p.update(1499.0));
        CHECK(p.update(1500.0));
        CHECK_FALSE(p.update(1600.0));
        CHECK(p.state() == PressGesture::State::long_pressed);
        CHECK_FALSE(p.move(60.0f, 60.0f)); // no drag after a long press
        CHECK(p.up(2000.0) == PressGesture::Release::long_press);
    }
    SECTION("a release after 500 ms is a long press even if the timer had not run")
    {
        p.down(0.0, 0.0f, 0.0f);
        CHECK(p.up(650.0) == PressGesture::Release::long_press);
    }
    SECTION("drag: past the slop, it can no longer become a long press")
    {
        p.down(0.0, 10.0f, 10.0f);
        CHECK(p.move(10.0f, 17.0f));
        CHECK(p.state() == PressGesture::State::dragging);
        CHECK_FALSE(p.update(5000.0));
        CHECK(p.up(5000.0) == PressGesture::Release::drag);
    }
    SECTION("cancel")
    {
        p.down(0.0, 0.0f, 0.0f);
        p.cancel();
        CHECK(p.up(700.0) == PressGesture::Release::none);
    }
}

TEST_CASE("controls: two-step delete: bin, then cross cancels or check confirms; armed times out")
{
    TwoStepDelete d;
    CHECK(d.state() == TwoStepDelete::State::bin);
    CHECK_FALSE(d.tap_confirm(0.0)); // the check is not there yet

    d.tap_bin(0.0);
    CHECK(d.state() == TwoStepDelete::State::armed);
    d.tap_cancel();
    CHECK(d.state() == TwoStepDelete::State::bin);

    d.tap_bin(100.0);
    CHECK(d.tap_confirm(200.0));
    CHECK(d.state() == TwoStepDelete::State::deleted);
    CHECK_FALSE(d.tap_confirm(300.0)); // once
    d.reset();

    d.tap_bin(1000.0);
    CHECK_FALSE(d.update(1000.0 + TwoStepDelete::timeout_ms - 1.0));
    CHECK(d.update(1000.0 + TwoStepDelete::timeout_ms));
    CHECK(d.state() == TwoStepDelete::State::bin);
    d.tap_bin(10000.0);
    CHECK_FALSE(d.tap_confirm(10000.0 + TwoStepDelete::timeout_ms)); // too late: back to the bin
    CHECK(d.state() == TwoStepDelete::State::bin);
}

TEST_CASE("controls: one edit strip at a time; choice tiles wrap")
{
    EditStripState s;
    CHECK_FALSE(s.open_for().has_value());
    s.long_press(1);
    CHECK(s.is_open(1));
    s.long_press(2);
    CHECK(s.is_open(2));
    CHECK_FALSE(s.is_open(1));
    s.long_press(2);
    CHECK(s.is_open(2));
    s.close();
    CHECK_FALSE(s.open_for().has_value());

    CHECK(pun::ui::next_choice(0, 3) == 1);
    CHECK(pun::ui::next_choice(2, 3) == 0);
    CHECK(pun::ui::next_choice(0, 0) == 0);
    CHECK(pun::ui::next_choice(0, 1) == 0);
}

TEST_CASE("controls: modulation brackets swing (BI) or push (UNI) and stop at the edges")
{
    auto s = pun::ui::mod_span(0.5f, 0.25f, Polarity::bipolar);
    CHECK(s.lo == Approx(0.25f));
    CHECK(s.hi == Approx(0.75f));
    CHECK_FALSE(s.clipped_lo);
    CHECK_FALSE(s.clipped_hi);

    s = pun::ui::mod_span(0.4f, -0.25f, Polarity::bipolar); // BI ignores the sign's direction
    CHECK(s.lo == Approx(0.15f));
    CHECK(s.hi == Approx(0.65f));

    s = pun::ui::mod_span(0.85f, 0.3f, Polarity::unipolar);
    CHECK(s.lo == Approx(0.85f));
    CHECK(s.hi == Approx(1.0f));
    CHECK(s.clipped_hi); // MAX shows
    CHECK_FALSE(s.clipped_lo);

    s = pun::ui::mod_span(0.4f, -0.2f, Polarity::unipolar); // a negative depth inverts
    CHECK(s.lo == Approx(0.2f));
    CHECK(s.hi == Approx(0.4f));

    s = pun::ui::mod_span(0.1f, 0.3f, Polarity::bipolar);
    CHECK(s.lo == 0.0f);
    CHECK(s.clipped_lo);
}
