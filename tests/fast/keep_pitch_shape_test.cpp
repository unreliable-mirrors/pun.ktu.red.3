// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// KEEP PITCH and STRETCHING in SHAPE (issue #189, ADR 0209, 0216), the plain
// part: KEEP PITCH shown in TEMPO's place in BARS only (KEYS and SLICES),
// hidden in SPEED and S and for an oscillator; the toggle writes the zone of
// the sound shown; its state and reasons; the TIME readouts of a stretched
// sound and while its copy renders; the view model's STRETCHING from the
// engine; the learn name and the mapping words.

#include <pun/engine/engine.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

using pun::engine::Sample;
using pun::engine::SamplerZone;
using pun::engine::SoundSlot;
using pun::engine::TimeMode;
using pun::ui::EnvView;
using pun::ui::ShapeCtl;
using pun::ui::ShapeSoundView;

namespace {

constexpr double rate = 48000.0;

std::size_t idx(ShapeCtl c)
{
    return static_cast<std::size_t>(c);
}

// `seconds` of a 220 Hz tone (4 s: 2 bars at 120 BPM).
std::shared_ptr<const Sample> tone(double seconds = 4.0)
{
    std::vector<float> v(static_cast<std::size_t>(seconds * rate));
    for (std::size_t k = 0; k < v.size(); ++k) {
        v[k] = static_cast<float>(0.5 * std::sin(2.0 * 3.14159265358979 * 220.0 * static_cast<double>(k) / rate));
    }
    return Sample::make_mono(rate, v);
}

// The 4 s tone in BARS at 120 BPM, `bars` long (1.6: 1.25 times as fast).
SamplerZone bars_zone(double bars, bool keep_pitch)
{
    SamplerZone z;
    z.source = tone();
    z.sample = z.source;
    z.shape.mode = TimeMode::bars;
    z.shape.bars = bars;
    z.shape.tempo_bpm = 120.0;
    z.shape.beats_per_bar = 4;
    z.shape.keep_pitch = keep_pitch;
    return z;
}

} // namespace

TEST_CASE("keep pitch: shown in BARS in TEMPO's place, hidden in SPEED and S and for an oscillator",
          "[ui][shape][stretch]")
{
    // The view: BARS, for a sample only, of the sound shown.
    const auto z = bars_zone(1.6, true);
    CHECK(pun::ui::shape_sound_view(z, SoundSlot::a).bars);
    for (const auto mode : {TimeMode::speed, TimeMode::seconds}) {
        auto other = z;
        other.shape.mode = mode;
        CHECK_FALSE(pun::ui::shape_sound_view(other, SoundSlot::a).bars);
    }
    const auto osc = pun::ui::with_osc(z, SoundSlot::a);
    CHECK_FALSE(pun::ui::shape_sound_view(osc, SoundSlot::a).bars);
    auto ab = z;
    ab.b.source = tone(2.0);
    ab.b.sample = ab.b.source; // B in SPEED
    CHECK_FALSE(pun::ui::shape_sound_view(ab, SoundSlot::b).bars);
    CHECK(pun::ui::shape_sound_view(ab, SoundSlot::a).bars);

    ShapeSoundView keys;
    ShapeSoundView bars;
    bars.bars = true;
    ShapeSoundView sliced_bars = bars;
    sliced_bars.slices = true;
    ShapeSoundView osc_view;
    osc_view.osc = true;
    CHECK(pun::ui::shape_ctl_in_view(ShapeCtl::keep_pitch, EnvView::amp, bars));
    CHECK(pun::ui::shape_ctl_in_view(ShapeCtl::keep_pitch, EnvView::filter, bars));
    CHECK(pun::ui::shape_ctl_in_view(ShapeCtl::keep_pitch, EnvView::amp, sliced_bars));
    CHECK_FALSE(pun::ui::shape_ctl_in_view(ShapeCtl::keep_pitch, EnvView::amp, keys));
    CHECK_FALSE(pun::ui::shape_ctl_in_view(ShapeCtl::keep_pitch, EnvView::amp, osc_view));
    CHECK_FALSE(pun::ui::shape_ctl_in_view(ShapeCtl::tempo, EnvView::amp, bars));
    CHECK_FALSE(pun::ui::shape_ctl_in_view(ShapeCtl::tempo, EnvView::amp, sliced_bars));
    CHECK(pun::ui::shape_ctl_in_view(ShapeCtl::tempo, EnvView::amp, keys));
    CHECK(pun::ui::shape_ctl_place_of(ShapeCtl::keep_pitch) == ShapeCtl::tempo);

    // The layout at 1280 and 1920 (with and without B): TEMPO's place, the
    // same pages, every other control where it was.
    for (const int w : {960, 1600}) {
        for (const bool b : {false, true}) {
            INFO("width " << w << (b ? " with B" : ""));
            const auto area = pun::ui::Rect{0, 0, w, 372};
            const int page = 1; // issue #444: SOURCE's page
            const auto k = pun::ui::layout_shape_controls(area, page, EnvView::amp, keys);
            const auto br = pun::ui::layout_shape_controls(area, page, EnvView::amp, bars);
            CHECK(k.shown[idx(ShapeCtl::tempo)]);
            CHECK(br.pages == k.pages);
            CHECK(br.rects[idx(ShapeCtl::keep_pitch)] == k.rects[idx(ShapeCtl::tempo)]);
            CHECK(br.shown[idx(ShapeCtl::keep_pitch)] == k.shown[idx(ShapeCtl::tempo)]);
            CHECK_FALSE(br.shown[idx(ShapeCtl::tempo)]);
            CHECK_FALSE(k.shown[idx(ShapeCtl::keep_pitch)]);
            for (std::size_t i = 0; i < pun::ui::shape_ctl_count; ++i) {
                const auto c = static_cast<ShapeCtl>(i);
                if (c != ShapeCtl::keep_pitch && c != ShapeCtl::tempo) {
                    CHECK(br.rects[i] == k.rects[i]);
                    CHECK(br.shown[i] == k.shown[i]);
                }
            }
        }
    }
    // 1280: the three pages (issue #444).
    const auto area = pun::ui::Rect{0, 0, 960, 372};
    CHECK(pun::ui::layout_shape_controls(area, 0, EnvView::amp, bars).pages == 3);
    CHECK(pun::ui::shape_ctl_spec(ShapeCtl::keep_pitch).width == pun::ui::shape_ctl_spec(ShapeCtl::tempo).width);
}

TEST_CASE("keep pitch: the toggle writes the zone of the sound shown; lit while on; why it is unavailable",
          "[ui][shape][stretch]")
{
    pun::ui::ShapeCtlContext ctx;
    auto z = bars_zone(1.6, true);
    z.b.source = tone(2.0);
    z.b.sample = z.b.source;
    z.b.shape.mode = TimeMode::bars;
    z.b.shape.keep_pitch = false;

    const auto off = pun::ui::set_shape_on(z, ShapeCtl::keep_pitch, false, ctx);
    CHECK_FALSE(off.shape.keep_pitch);
    CHECK_FALSE(off.b.shape.keep_pitch);
    CHECK(off.shape.bars == z.shape.bars); // the rest of the shape as it was
    CHECK(off.shape.mode == TimeMode::bars);
    CHECK(pun::ui::set_shape_on(off, ShapeCtl::keep_pitch, true, ctx).shape.keep_pitch);
    ctx.target = SoundSlot::b;
    const auto b_on = pun::ui::set_shape_on(z, ShapeCtl::keep_pitch, true, ctx);
    CHECK(b_on.b.shape.keep_pitch);
    CHECK(b_on.shape.keep_pitch);
    ctx.target = SoundSlot::a;

    // Lit while on, "KEEP", available in BARS.
    auto s = pun::ui::shape_ctl_states(z, {}, ctx)[idx(ShapeCtl::keep_pitch)];
    CHECK(s.text == "KEEP");
    CHECK(s.active);
    CHECK(s.on);
    CHECK(s.reason.empty());
    s = pun::ui::shape_ctl_states(off, {}, ctx)[idx(ShapeCtl::keep_pitch)];
    CHECK_FALSE(s.active);
    CHECK(s.reason.empty());
    // TEMPO in BARS: "BARS" (a MIDI press does nothing).
    CHECK(pun::ui::shape_ctl_states(z, {}, ctx)[idx(ShapeCtl::tempo)].reason == "BARS");

    auto speed = z;
    speed.shape.mode = TimeMode::speed;
    CHECK(pun::ui::shape_ctl_states(speed, {}, ctx)[idx(ShapeCtl::keep_pitch)].reason == "NOT BARS");
    CHECK(pun::ui::shape_ctl_states(speed, {}, ctx)[idx(ShapeCtl::tempo)].reason.empty());
    CHECK(pun::ui::shape_ctl_states(pun::ui::with_osc(z, SoundSlot::a), {}, ctx)[idx(ShapeCtl::keep_pitch)].reason ==
          "OSC");
    CHECK(pun::ui::shape_ctl_states(SamplerZone{}, {}, ctx)[idx(ShapeCtl::keep_pitch)].reason == "NO SOUND");
    // An oscillator's or a sourceless zone stays as it is.
    const auto o = pun::ui::with_osc(z, SoundSlot::a);
    CHECK(pun::ui::set_shape_on(o, ShapeCtl::keep_pitch, false, ctx).shape.keep_pitch == o.shape.keep_pitch);
}

TEST_CASE("keep pitch: the TIME readouts of a stretched sound, tape-style, and while its copy renders",
          "[ui][shape][stretch]")
{
    // 4 s in 1.6 bars at 120 BPM: 3.2 s, 1.25 times as fast.
    const auto kept = pun::ui::time_readouts(pun::ui::shape_sound(bars_zone(1.6, true), SoundSlot::a));
    CHECK(kept[0] == "STRETCH \xc3\x97" "0.800");
    CHECK(kept[1] == "3.20 S  1.60 BARS");
    CHECK(kept[2] == "PITCH KEPT");
    // Tape-style: the speed and the pitch change, as in the other modes.
    const auto tape = pun::ui::time_readouts(pun::ui::shape_sound(bars_zone(1.6, false), SoundSlot::a));
    CHECK(tape[0] == "SPEED 1.250 X");
    CHECK(tape[1] == "3.20 S  1.60 BARS");
    CHECK(tape[2] == "PITCH +3.86 ST");
    // At the sound's own length nothing is stretched: speed 1, no pitch change.
    const auto same = pun::ui::time_readouts(pun::ui::shape_sound(bars_zone(2.0, true), SoundSlot::a));
    CHECK(same[0] == "SPEED 1.000 X");
    CHECK(same[2] == "PITCH +0.00 ST");
    // Slower: longer.
    CHECK(pun::ui::time_readouts(pun::ui::shape_sound(bars_zone(2.5, true), SoundSlot::a))[0] ==
          "STRETCH \xc3\x97" "1.250");

    // While the copy renders: STRETCHING with its progress, tape-style meanwhile.
    const auto ing = pun::ui::time_readouts(pun::ui::shape_sound(bars_zone(1.6, true), SoundSlot::a), true, 0.427);
    CHECK(ing[0] == "STRETCHING\xe2\x80\xa6 42%");
    CHECK(ing[1] == "STRETCH \xc3\x97" "0.800");
    CHECK(ing[2] == "TAPE UNTIL DONE");
    // A tape-style sound never says STRETCHING.
    CHECK(pun::ui::time_readouts(pun::ui::shape_sound(bars_zone(1.6, false), SoundSlot::a), true, 0.5)[0] ==
          "SPEED 1.250 X");

    // Through the states: the context's STRETCHING of the sound shown.
    pun::ui::ShapeCtlContext ctx;
    const auto z = bars_zone(1.6, true);
    CHECK(pun::ui::shape_ctl_states(z, {}, ctx)[idx(ShapeCtl::time_readout)].text ==
          "STRETCH \xc3\x97" "0.800\n3.20 S  1.60 BARS\nPITCH KEPT");
    ctx.stretching = true;
    ctx.stretch_progress = 1.0;
    CHECK(pun::ui::shape_ctl_states(z, {}, ctx)[idx(ShapeCtl::time_readout)].text ==
          "STRETCHING\xe2\x80\xa6 100%\nSTRETCH \xc3\x97" "0.800\nTAPE UNTIL DONE");
}

TEST_CASE("keep pitch: the view model reads STRETCHING of the selected track's sounds from the engine",
          "[ui][shape][stretch]")
{
    pun::engine::EngineConfig config;
    config.sound_shaper.background = false; // the stretchers follow it
    config.key_analyzer.background = false;
    config.pitch_cache.background = false;
    config.take_copier_background = false;
    pun::engine::Engine engine(config);
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    double now = 0.0;
    const auto update = [&] {
        now += 20.0;
        return model.update(now);
    };
    (void)update();
    CHECK_FALSE(model.shape().stretch[0].stretching);

    REQUIRE(model.publish_zone(0, bars_zone(1.6, true)));
    (void)update();
    CHECK(model.shape().stretch[0].stretching);
    CHECK(model.shape().stretch[0].percent == 0);
    CHECK_FALSE(model.shape().stretch[1].stretching);
    // The varispeed render first (still stretching), then the copy.
    REQUIRE(engine.render_shape_next(0, SoundSlot::a));
    (void)update();
    CHECK(model.shape().stretch[0].stretching);
    REQUIRE(engine.render_stretch_next(0, SoundSlot::a));
    CHECK((update() & pun::ui::dirty_shape) != 0);
    CHECK_FALSE(model.shape().stretch[0].stretching);

    // Tape-style: nothing to wait for.
    REQUIRE(model.publish_zone(0, bars_zone(1.6, false)));
    (void)update();
    CHECK_FALSE(model.shape().stretch[0].stretching);
}

TEST_CASE("keep pitch: learn name, a press, and its words", "[ui][shape][stretch]")
{
    CHECK(pun::ui::shape_ctl_spec(ShapeCtl::keep_pitch).kind == pun::ui::CtlKind::tap);
    CHECK(pun::ui::shape_ctl_spec(ShapeCtl::keep_pitch).label == "Pitch");
    CHECK(pun::ui::shape_action_name(ShapeCtl::keep_pitch) == "shape_keep_pitch");
    const auto a = pun::ui::parse_shape_action("shape_keep_pitch");
    REQUIRE(a);
    CHECK(a->ctl == ShapeCtl::keep_pitch);
    CHECK_FALSE(pun::ui::is_shape_value_action("shape_keep_pitch"));
    const auto w = pun::ui::app_action_words("shape_keep_pitch");
    CHECK(w.known);
    CHECK(w.text == "SHAPE KEEP PITCH");
}
