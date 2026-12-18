// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Oscillator sounds in SOUND and SHAPE (issue #169, ADR 0191, 0196), the
// plain part: OSC makes a sound an oscillator (the rest of the zone kept),
// a sample loaded or kept over it replaces it; SHAPE's wave picker, OCT,
// cents and FREE in the sample controls' places (the layout doesn't jump),
// the sample's controls hidden; the readouts, the header and the TRACKS
// cell name the wave; OCT and cents learnable and modulation targets of
// their own sound; one cycle of the wave for the display; SOUND IN's OSC.

#include <pun/engine/engine.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/platform/sound_file.hpp>
#include <pun/ui/assign_mode.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/sound_in.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <vector>

using Catch::Approx;
using pun::engine::OscWave;
using pun::engine::Sample;
using pun::engine::SamplerZone;
using pun::engine::SoundParam;
using pun::engine::SoundSlot;
using pun::ui::ShapeCtl;

namespace {

std::shared_ptr<const Sample> tone(std::int64_t frames)
{
    std::vector<float> v(static_cast<std::size_t>(frames));
    for (std::int64_t i = 0; i < frames; ++i) {
        v[static_cast<std::size_t>(i)] = static_cast<float>(0.5 * std::sin(0.01 * static_cast<double>(i)));
    }
    return Sample::make_mono(48000.0, v);
}

SamplerZone sample_zone()
{
    SamplerZone z;
    z.source = tone(48000);
    z.sample = z.source;
    z.loop.on = true;
    z.root_key = 57;
    z.amp.attack_seconds = 0.25;
    z.filter.type = pun::engine::FilterType::low_pass;
    return z;
}

const pun::ui::ShapeCtlState& at(const pun::ui::ShapeCtlStates& s, ShapeCtl c)
{
    return s[static_cast<std::size_t>(c)];
}

std::size_t i(ShapeCtl c)
{
    return static_cast<std::size_t>(c);
}

} // namespace

TEST_CASE("osc sound: OSC makes A or B an oscillator, the rest of the zone kept; a sample replaces it",
          "[ui][osc]")
{
    // From nothing: SINE, OCT 0, 0 cents, phase 0.
    const auto empty = pun::ui::with_osc(SamplerZone{}, SoundSlot::a);
    CHECK(empty.osc.wave == OscWave::sine);
    CHECK(empty.osc.oct == 0);
    CHECK(empty.osc.cents == 0.0);
    CHECK_FALSE(empty.osc.free);
    CHECK(pun::engine::has_sound(empty, SoundSlot::a));

    // Over a sample: its sample fields go, the envelope and filter stay.
    const auto z = sample_zone();
    const auto a = pun::ui::with_osc(z, SoundSlot::a);
    CHECK(a.osc.on());
    CHECK(a.sample == nullptr);
    CHECK(a.source == nullptr);
    CHECK_FALSE(a.loop.on);
    CHECK(a.amp == z.amp);
    CHECK(a.filter.type == z.filter.type);
    // Already one: unchanged (a tap on a lit OSC A does nothing).
    auto saw = a;
    saw.osc.wave = OscWave::saw;
    saw.osc.oct = 2;
    CHECK(pun::ui::with_osc(saw, SoundSlot::a).osc == saw.osc);

    // B: A stays the sample.
    const auto b = pun::ui::with_osc(z, SoundSlot::b);
    CHECK(b.b.osc.wave == OscWave::sine);
    CHECK(b.sample == z.sample);
    CHECK_FALSE(b.osc.on());

    // A sample loaded into A replaces the oscillator (LOAD A).
    pun::platform::LoadedSound loaded;
    loaded.ok = true;
    loaded.sound = tone(4800);
    loaded.original = loaded.sound;
    auto back = a;
    loaded.apply_to(back, SoundSlot::a);
    CHECK_FALSE(back.osc.on());
    CHECK(back.sample == loaded.sound);
    auto back_b = b;
    loaded.apply_to(back_b, SoundSlot::b);
    CHECK_FALSE(back_b.b.osc.on());
}

TEST_CASE("osc sound: the wave picker, OCT, cents and FREE edit the oscillator of their sound", "[ui][osc]")
{
    CHECK(pun::ui::shape_ctl_choices(ShapeCtl::osc_wave) ==
          std::vector<std::string>{"SINE", "TRI", "SAW", "SQR", "NOISE"});
    const auto z = pun::ui::with_osc(SamplerZone{}, SoundSlot::a);
    pun::ui::ShapeCtlContext c;

    auto e = pun::ui::set_shape_choice(z, ShapeCtl::osc_wave, 2, c);
    CHECK(e.osc.wave == OscWave::saw);
    CHECK(at(pun::ui::shape_ctl_states(e, {}, c), ShapeCtl::osc_wave).index == 2);
    e = pun::ui::set_shape_choice(e, ShapeCtl::osc_wave, 9, c); // clamped
    CHECK(e.osc.wave == OscWave::noise);

    // OCT in whole octaves, -3..+3; cents -100..+100.
    e = pun::ui::set_shape_value(e, ShapeCtl::a_oct, 1.4f, c);
    CHECK(e.osc.oct == 1);
    CHECK(pun::ui::set_shape_value(e, ShapeCtl::a_oct, 7.0f, c).osc.oct == 3);
    CHECK(pun::ui::set_shape_value(e, ShapeCtl::a_oct, -9.0f, c).osc.oct == -3);
    e = pun::ui::set_shape_value(e, ShapeCtl::a_cents, -5.0f, c);
    CHECK(e.osc.cents == Approx(-5.0));
    CHECK(pun::ui::set_shape_value(e, ShapeCtl::a_cents, 250.0f, c).osc.cents == Approx(100.0));
    e = pun::ui::set_shape_on(e, ShapeCtl::osc_free, true, c);
    CHECK(e.osc.free);

    // B's OCT edits B only; a sample's OCT is nothing.
    auto ab = pun::ui::with_osc(e, SoundSlot::b);
    ab = pun::ui::set_shape_value(ab, ShapeCtl::b_oct, -2.0f, c);
    CHECK(ab.b.osc.oct == -2);
    CHECK(ab.osc.oct == 1);
    const auto s = sample_zone();
    CHECK(pun::ui::set_shape_value(s, ShapeCtl::a_oct, 2.0f, c).osc == s.osc);
    CHECK(pun::ui::set_shape_choice(s, ShapeCtl::osc_wave, 2, c).osc == s.osc);

    // The wave and FREE follow the sound the controls edit.
    c.target = SoundSlot::b;
    const auto bw = pun::ui::set_shape_choice(ab, ShapeCtl::osc_wave, 3, c);
    CHECK(bw.b.osc.wave == OscWave::square);
    CHECK(bw.osc.wave == OscWave::noise);

    // States: values, and the controls of a sound that isn't an oscillator
    // unavailable.
    const auto st = pun::ui::shape_ctl_states(ab, {}, {});
    CHECK(at(st, ShapeCtl::a_oct).value == 1.0f);
    CHECK(at(st, ShapeCtl::a_cents).value == Approx(-5.0f));
    CHECK(at(st, ShapeCtl::b_oct).value == -2.0f);
    CHECK(at(st, ShapeCtl::osc_free).on);
    CHECK(at(st, ShapeCtl::a_oct).reason.empty());
    CHECK(at(st, ShapeCtl::osc_into_a).active);
    CHECK(at(st, ShapeCtl::osc_into_b).active);
    CHECK(at(st, ShapeCtl::direction).reason == "OSC"); // every sound an oscillator
    const auto ss = pun::ui::shape_ctl_states(s, {}, {});
    CHECK(at(ss, ShapeCtl::a_oct).reason == "NOT OSC");
    CHECK(at(ss, ShapeCtl::b_oct).reason == "NO B");
    CHECK(at(ss, ShapeCtl::osc_wave).reason == "NOT OSC");
    CHECK_FALSE(at(ss, ShapeCtl::osc_into_a).active);
    CHECK(at(ss, ShapeCtl::osc_into_a).text == "OSC A");
    CHECK(at(ss, ShapeCtl::osc_into_b).text == "OSC B");
    CHECK(at(ss, ShapeCtl::direction).reason.empty());
    CHECK(at(pun::ui::shape_ctl_states(SamplerZone{}, {}, {}), ShapeCtl::osc_into_b).reason == "NO SOUND");
}

TEST_CASE("osc sound: SHAPE hides the sample's controls and shows the oscillator's in their places", "[ui][osc]")
{
    using pun::ui::EnvView;
    using pun::ui::ShapeSoundView;
    const auto osc_a = pun::ui::with_osc(SamplerZone{}, SoundSlot::a);
    CHECK(pun::ui::shape_sound_view(osc_a, SoundSlot::a) == ShapeSoundView{true, SoundSlot::a});
    // Issue #447: on B with no B, B's empty view (nothing of A's shown).
    ShapeSoundView empty_b;
    empty_b.empty_b = true;
    CHECK(pun::ui::shape_sound_view(osc_a, SoundSlot::b) == empty_b);
    CHECK(pun::ui::shape_sound_view(sample_zone(), SoundSlot::a) == ShapeSoundView{false, SoundSlot::a});
    const auto mixed = pun::ui::with_osc(sample_zone(), SoundSlot::b);
    const auto with_b = [](ShapeSoundView v) { v.b = true; return v; }; // issue #436: the track has a B
    CHECK(pun::ui::shape_sound_view(mixed, SoundSlot::b) == with_b(ShapeSoundView{true, SoundSlot::b}));
    CHECK(pun::ui::shape_sound_view(mixed, SoundSlot::a) == with_b(ShapeSoundView{false, SoundSlot::a}));

    const std::vector<std::pair<ShapeCtl, ShapeCtl>> places{
        {ShapeCtl::osc_wave, ShapeCtl::time_mode},   {ShapeCtl::a_oct, ShapeCtl::time_value},
        {ShapeCtl::osc_readout, ShapeCtl::time_readout}, {ShapeCtl::a_cents, ShapeCtl::root_fine},
        {ShapeCtl::osc_free, ShapeCtl::loop_on}};
    const std::vector<ShapeCtl> hidden{ShapeCtl::time_mode, ShapeCtl::time_value, ShapeCtl::time_readout,
                                       ShapeCtl::root_down, ShapeCtl::root_up,    ShapeCtl::root_fine,
                                       ShapeCtl::set_root,  ShapeCtl::loop_on,    ShapeCtl::crossfade};
    for (const auto& [w, h, b] : {std::tuple{960, 372, false}, std::tuple{960, 372, true}, std::tuple{1440, 652, true}}) {
        const auto area = pun::ui::Rect{0, 0, w, h};
        INFO("width " << w << " B " << b);
        const auto sample = pun::ui::layout_shape_controls(area, 0, EnvView::amp, {});
        const auto osc = pun::ui::layout_shape_controls(area, 0, EnvView::amp, {true, SoundSlot::a});
        const auto osc_b = pun::ui::layout_shape_controls(area, 0, EnvView::amp, {true, SoundSlot::b});
        // The same pages: the layout doesn't jump.
        CHECK(osc.pages == sample.pages);
        CHECK(osc.rows == sample.rows);
        for (const auto& [o, s] : places) {
            CHECK(pun::ui::shape_ctl_place_of(o) == s); // the learn places (ADR 0466: the cells are the kind's own)
            CHECK_FALSE(sample.shown[i(o)]);
        }
        // ADR 0466: the oscillator's own fixed SOURCE cells: WAVE first (two
        // cells), OCT and cents at columns 5 and 6, FREE at 7, the readout
        // after; B's OCT and cents in A's cells.
        const auto& src = osc.shape.source;
        if (!src.empty() && osc.shown[i(ShapeCtl::osc_wave)]) {
            CHECK(osc.rects[i(ShapeCtl::osc_wave)].x == pun::ui::grid_cell(osc.shape, src, 0, 0, 2).x);
            CHECK(osc.rects[i(ShapeCtl::osc_wave)].w == pun::ui::grid_cell(osc.shape, src, 0, 0, 2).w);
            CHECK(osc.rects[i(ShapeCtl::a_oct)].x == pun::ui::grid_cell(osc.shape, src, 5, 0).x);
            CHECK(osc.rects[i(ShapeCtl::a_cents)].x == pun::ui::grid_cell(osc.shape, src, 6, 0).x);
            CHECK(osc.rects[i(ShapeCtl::osc_free)].x == pun::ui::grid_cell(osc.shape, src, 7, 0).x);
            CHECK(osc.rects[i(ShapeCtl::osc_readout)].x == pun::ui::grid_cell(osc.shape, src, 8, 0).x);
        }
        CHECK(osc_b.rects[i(ShapeCtl::b_oct)] == osc.rects[i(ShapeCtl::a_oct)]);
        CHECK(osc_b.rects[i(ShapeCtl::b_cents)] == osc.rects[i(ShapeCtl::a_cents)]);
        CHECK_FALSE(osc.shown[i(ShapeCtl::direction)]); // ADR 0466: no DIRECTION for an oscillator
        CHECK_FALSE(osc_b.shown[i(ShapeCtl::a_oct)]);
        CHECK_FALSE(osc.shown[i(ShapeCtl::b_oct)]);
        for (const auto c : hidden) {
            CHECK_FALSE(osc.shown[i(c)]);
        }
        // Everything else stays where it was; the envelope, the filter, the
        // tape, A/B and REC A / LOAD A included.
        for (std::size_t k = 0; k < pun::ui::shape_ctl_count; ++k) {
            const auto ctl = static_cast<ShapeCtl>(k);
            if (pun::ui::shape_ctl_in_view(ctl, EnvView::amp, {}) &&
                pun::ui::shape_ctl_in_view(ctl, EnvView::amp, {true, SoundSlot::a}) && ctl != ShapeCtl::a_oct &&
                ctl != ShapeCtl::a_cents) {
                INFO("control " << k);
                CHECK(osc.rects[k] == sample.rects[k]);
                CHECK(osc.shown[k] == sample.shown[k]);
            }
        }
    }
    // OSC A and OSC B beside LOAD A and LOAD B, every page shown once.
    const auto area = pun::ui::Rect{0, 0, 1440, 652};
    const auto l = pun::ui::layout_shape_controls(area, 0);
    CHECK(l.pages == 1);
    CHECK(l.shown[i(ShapeCtl::osc_into_a)]);
    CHECK(l.rects[i(ShapeCtl::osc_into_a)].y == l.rects[i(ShapeCtl::load_into_a)].y);
    CHECK(l.rects[i(ShapeCtl::osc_into_a)].x > l.rects[i(ShapeCtl::load_into_a)].right());
    CHECK(l.rects[i(ShapeCtl::osc_into_b)].y == l.rects[i(ShapeCtl::load_into_b)].y);
    CHECK(l.rects[i(ShapeCtl::osc_into_b)].x > l.rects[i(ShapeCtl::load_into_b)].right());
    CHECK(l.rects[i(ShapeCtl::osc_into_b)].right() <= area.right());
}

TEST_CASE("osc sound: readouts, the header, the line under the wave and the TRACKS cell name the wave",
          "[ui][osc]")
{
    auto z = pun::ui::with_osc(SamplerZone{}, SoundSlot::a);
    z.osc.wave = OscWave::saw;
    z.osc.oct = 1;
    z.osc.cents = -5.0;
    // C3 = MIDI 60 = 261.63 Hz (ADR 0196); OCT +1 doubles it.
    const auto r = pun::ui::osc_readouts(z.osc);
    CHECK(r[0] == "SAW  PHASE 0");
    CHECK(r[1] == "C3 = 521.74 HZ"); // 523.25 Hz 5 cents down
    CHECK(r[2] == "SHIFT +11.95 ST");
    CHECK(pun::ui::osc_readouts(pun::engine::OscSettings{})[0].empty());
    auto noise = z.osc;
    noise.wave = OscWave::noise;
    noise.free = true;
    CHECK(pun::ui::osc_readouts(noise)[0] == "NOISE  FREE");
    CHECK(pun::ui::osc_readouts(noise)[1] == "NO PITCH");

    // No ROOT UNKNOWN for an oscillator: its wave and shift.
    const pun::ui::ShapeKeys keys{};
    CHECK(pun::ui::shape_root_text(z, keys, SoundSlot::a) == "OSC SAW  OCT +1  -05 CT");
    const auto ab = pun::ui::with_osc(z, SoundSlot::b);
    CHECK(pun::ui::shape_root_text(ab, keys, SoundSlot::b) == "B OSC SINE  OCT +0  +00 CT");

    const std::array<pun::ui::ShapeSound, 2> sounds{pun::ui::shape_sound(z, SoundSlot::a),
                                                    pun::ui::shape_sound(z, SoundSlot::b)};
    CHECK(sounds[0].present);
    CHECK(sounds[0].is_osc());
    CHECK_FALSE(sounds[0].shapeable);
    CHECK_FALSE(sounds[0].has_wave());
    CHECK_FALSE(sounds[1].present);
    CHECK(pun::ui::shape_readout(z, sounds, {}, false) == "OSC SAW  OCT +1  -05 CT  PHASE 0");
    // Nothing on an oscillator's display to grab (no S / E, no envelope handles).
    const auto layout = pun::ui::layout_shape(960, 372, false);
    const auto& wave = layout.strips[0].wave;
    for (int x = wave.x; x < wave.right(); x += 8) {
        for (int y = layout.strips[0].top_tabs.y; y < layout.strips[0].bottom_tabs.bottom(); y += 8) {
            REQUIRE(pun::ui::hit_handle(layout, sounds, z.amp, x, y, {0, 0, 960, 372}).handle ==
                    pun::ui::Handle::none);
        }
    }

    // The TRACKS cell and SOUND IN's root line.
    pun::ui::TrackView t;
    t.has_sound = true;
    t.osc_wave = OscWave::saw;
    t.root_origin = pun::engine::RootOrigin::unknown;
    CHECK(pun::ui::cell_look(t, {}).state == "IDLE SAW");
    CHECK(pun::ui::root_text(t) == "OSC SAW: NO ROOT");
    t.osc_wave = OscWave::none;
    CHECK(pun::ui::cell_look(t, {}).state == "IDLE C3");
}

TEST_CASE("osc sound: OCT and cents learnable as values, free-knob and assign targets of their own sound",
          "[ui][osc]")
{
    for (const auto& [ctl, name] : {std::pair{ShapeCtl::a_oct, "shape_a_oct"}, std::pair{ShapeCtl::a_cents, "shape_a_cents"},
                                   std::pair{ShapeCtl::b_oct, "shape_b_oct"},
                                   std::pair{ShapeCtl::b_cents, "shape_b_cents"}}) {
        INFO(name);
        CHECK(pun::ui::shape_action_name(ctl) == name);
        const auto a = pun::ui::parse_shape_action(name);
        REQUIRE(a.has_value());
        CHECK(a->ctl == ctl);
        CHECK(pun::ui::is_shape_value_action(name));
    }
    // The wave, FREE and OSC A / B are presses.
    for (const auto* name : {"shape_osc_wave", "shape_osc_free", "shape_osc_into_a", "shape_osc_into_b"}) {
        INFO(name);
        REQUIRE(pun::ui::parse_shape_action(name).has_value());
        CHECK_FALSE(pun::ui::is_shape_value_action(name));
    }
    CHECK_FALSE(pun::ui::parse_shape_action("shape_osc_readout").has_value()); // a display

    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    CHECK(pun::ui::mod_target_of(model, "shape_a_oct") == pun::engine::sound_address(0, SoundParam::a_oct));
    CHECK(pun::ui::mod_target_of(model, "shape_a_cents") == pun::engine::sound_address(0, SoundParam::a_cents));
    const auto b = pun::ui::mod_target_of(model, "shape_b_cents");
    REQUIRE(b.has_value());
    CHECK(*b == pun::engine::sound_address(0, SoundParam::b_cents));
    CHECK(b->slot == pun::engine::sound_slot_b);
    CHECK(pun::ui::mod_target_of(model, "shape_b_oct")->slot == pun::engine::sound_slot_b);
    CHECK_FALSE(pun::ui::mod_target_of(model, "shape_osc_wave").has_value());
    CHECK_FALSE(pun::ui::mod_target_of(model, "shape_osc_free").has_value());
}

TEST_CASE("osc sound: one cycle of each wave for the display; NOISE a fixed band", "[ui][osc]")
{
    const auto sine = pun::ui::osc_cycle(OscWave::sine, 4);
    REQUIRE(sine.y.size() == 5);
    CHECK_FALSE(sine.band);
    CHECK(sine.y[0] == Approx(0.0f).margin(1e-6));
    CHECK(sine.y[1] == Approx(1.0f));
    CHECK(sine.y[3] == Approx(-1.0f));
    const auto saw = pun::ui::osc_cycle(OscWave::saw, 8);
    CHECK(saw.y[0] == -1.0f);
    CHECK(saw.y[4] == Approx(0.0f).margin(1e-6));
    CHECK(saw.y[8] == 1.0f);
    for (std::size_t k = 1; k < saw.y.size(); ++k) {
        CHECK(saw.y[k] > saw.y[k - 1]); // a ramp up, the drop at the cycle's end
    }
    const auto sqr = pun::ui::osc_cycle(OscWave::square, 8);
    CHECK(sqr.y[0] == 1.0f);
    CHECK(sqr.y[3] == 1.0f);
    CHECK(sqr.y[4] == -1.0f);
    CHECK(sqr.y[7] == -1.0f);
    const auto tri = pun::ui::osc_cycle(OscWave::triangle, 8);
    CHECK(tri.y[0] == -1.0f);
    CHECK(tri.y[4] == 1.0f);
    CHECK(tri.y[8] == -1.0f);
    const auto noise = pun::ui::osc_cycle(OscWave::noise, 64);
    CHECK(noise.band);
    REQUIRE(noise.y.size() == 65);
    CHECK(noise == pun::ui::osc_cycle(OscWave::noise, 64)); // the same every time
    float lo = 1.0f;
    float hi = -1.0f;
    for (const float v : noise.y) {
        CHECK(v >= -1.0f);
        CHECK(v <= 1.0f);
        lo = std::min(lo, v);
        hi = std::max(hi, v);
    }
    CHECK(hi - lo > 1.0f);
    CHECK(pun::ui::osc_cycle(OscWave::none, 8).y.empty());
}

TEST_CASE("osc sound: SOUND IN's OSC beside LOAD; the view model makes A an oscillator at once", "[ui][osc]")
{
    // The layout: OSC left of LOAD, clear of the level.
    for (const int w : {960, 1440}) {
        const auto l = pun::ui::layout_sound_in(w, 372);
        INFO("width " << w);
        CHECK(l.osc.y == l.load.y);
        CHECK(l.osc.h == l.load.h);
        CHECK(l.osc.right() < l.load.x);
        CHECK(l.osc.x > l.level.right());
        CHECK(l.level.w >= pun::ui::sound_in::level_min_w);
        CHECK(l.osc.h - pun::ui::sound_in::label_h >= pun::ui::min_target_px);
    }
    // The action.
    const pun::ui::SoundAction osc{pun::ui::SoundActionKind::osc, 0};
    CHECK(pun::ui::sound_action_name(osc) == "sound_osc");
    CHECK(pun::ui::parse_sound_action("sound_osc") == osc);

    // The view model: has_sound and the wave at once, and from the polls.
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    REQUIRE_FALSE(model.state().tracks[0].has_sound);
    REQUIRE(model.make_osc(0));
    CHECK(model.state().tracks[0].has_sound);
    CHECK(model.state().tracks[0].osc_wave == OscWave::sine);
    REQUIRE(engine.track_zone(0).has_value());
    CHECK(engine.track_zone(0)->osc.wave == OscWave::sine);
    CHECK(model.shape().zone.osc.wave == OscWave::sine);
    // The polls (four times a second) keep it: no sample plays, the zone's
    // oscillator does.
    for (double t = 0.0; t <= 1000.0; t += 250.0) {
        (void)model.update(t + 1.0);
    }
    CHECK(model.state().tracks[0].has_sound);
    CHECK(model.state().tracks[0].osc_wave == OscWave::sine);
    // SOUND IN: the track shows SHAPE.
    pun::ui::SoundIn sound_in;
    (void)sound_in.update(model.state(), 2000.0);
    sound_in.osc_made(0, 2000.0);
    CHECK_FALSE(sound_in.shows_sound_in(model.state(), 0));

    // Another wave set from elsewhere (a set, a mapping): the poll follows.
    auto z = *engine.track_zone(0);
    z.osc.wave = OscWave::square;
    auto snap = std::make_unique<pun::engine::ProjectSnapshot>();
    snap->zone = z;
    engine.publish(0, std::move(snap));
    (void)model.update(1500.0);
    CHECK(model.state().tracks[0].osc_wave == OscWave::square);

    // A sample over it (LOAD A): a sample again.
    pun::platform::LoadedSound loaded;
    loaded.ok = true;
    loaded.sound = tone(4800);
    loaded.original = loaded.sound;
    loaded.apply_to(z, SoundSlot::a);
    REQUIRE(model.publish_zone(0, z));
    CHECK(model.state().tracks[0].osc_wave == OscWave::none);
    CHECK(model.state().tracks[0].has_sound);
    CHECK_FALSE(engine.track_zone(0)->osc.on());
    CHECK(model.make_osc(16) == false);
}
