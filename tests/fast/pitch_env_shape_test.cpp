// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The pitch envelope in SHAPE (issues #334, #358, ADR 0367, 0377, 0378), the
// plain part: PITCH and P.DECAY are the envelope switch's fourth view, in
// its first two places, at 1280 and 1920, nothing moving between the views;
// the switch's mark; the panel knobs; the wave's curve and its handle. PITCH in whole semitones reading "+24 ST" and OFF at 0, P.DECAY
// in ms or s; their defaults (0, 100 ms) for a double-click; P.DECAY dims
// while PITCH is OFF. Learn names, value actions, modulation targets; the
// edits reach the engine; the "pitchenv" demo state.

#include <pun/engine/engine.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/ui/assign_mode.hpp>
#include <pun/ui/controls.hpp>
#include <pun/ui/mod_brackets.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <string>
#include <tuple>
#include <vector>

using Catch::Approx;
using pun::engine::PitchEnvSettings;
using pun::engine::Sample;
using pun::engine::SamplerZone;
using pun::engine::SoundParam;
using pun::ui::EnvView;
using pun::ui::Rect;
using pun::ui::ShapeCtl;
using pun::ui::ShapeGroup;

namespace {

constexpr double rate = 48000.0;

SamplerZone zone_with_sample()
{
    std::vector<float> v(96000, 0.25f);
    SamplerZone z;
    z.source = Sample::make_mono(rate, v);
    z.sample = z.source;
    return z;
}

std::size_t i(ShapeCtl c)
{
    return static_cast<std::size_t>(c);
}

const pun::ui::ShapeCtlState& at(const pun::ui::ShapeCtlStates& s, ShapeCtl c)
{
    return s[i(c)];
}

bool overlap(const Rect& a, const Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

constexpr std::array pitch_knobs{ShapeCtl::pitch_env, ShapeCtl::pitch_decay};

constexpr std::array all_views{EnvView::amp, EnvView::filter, EnvView::fm, EnvView::pitch};

} // namespace

TEST_CASE("pitch env shape: PITCH and P.DECAY in the PITCH view, in the envelope's first two places; nothing moves",
          "[ui][shape][pitch_env]")
{
    // Issue #358 (ADR 0378): the fourth view, for every kind of sound.
    pun::ui::ShapeSoundView osc{};
    osc.osc = true;
    pun::ui::ShapeSoundView keymap{};
    keymap.keymap = true;
    for (const auto env : all_views) {
        for (const auto c : pitch_knobs) {
            CHECK(pun::ui::shape_ctl_in_view(c, env) == (env == EnvView::pitch));
            CHECK(pun::ui::shape_ctl_in_view(c, env, osc) == (env == EnvView::pitch));
            CHECK(pun::ui::shape_ctl_in_view(c, env, keymap) == (env == EnvView::pitch));
        }
    }
    CHECK(pun::ui::env_view_name(EnvView::pitch) == "PITCH");
    CHECK(pun::ui::env_view_count == all_views.size());
    CHECK(pun::ui::shape_ctl_place_of(ShapeCtl::pitch_env) == ShapeCtl::attack);
    CHECK(pun::ui::shape_ctl_place_of(ShapeCtl::pitch_decay) == ShapeCtl::decay);
    CHECK(pun::ui::shape_ctl_spec(ShapeCtl::pitch_env).label == "Pitch");
    CHECK(pun::ui::shape_ctl_spec(ShapeCtl::pitch_decay).label == "P.Decay");
    for (const auto c : pitch_knobs) {
        CHECK(pun::ui::shape_ctl_spec(c).width == pun::ui::shape_ctl_spec(*pun::ui::shape_ctl_place_of(c)).width);
        CHECK(pun::ui::shape_ctl_spec(c).width >= 44);
    }
    constexpr std::array adsr{ShapeCtl::attack, ShapeCtl::decay, ShapeCtl::sustain, ShapeCtl::release};
    constexpr std::array filter{ShapeCtl::filter_attack, ShapeCtl::filter_decay, ShapeCtl::filter_sustain,
                                ShapeCtl::filter_release, ShapeCtl::filter_vel};
    constexpr std::array fm{ShapeCtl::fm_attack, ShapeCtl::fm_decay, ShapeCtl::fm_sustain, ShapeCtl::fm_release,
                            ShapeCtl::fm_vel};

    // 1280 and 1920, A alone and A/B.
    for (const auto& [w, h, b, pages] :
         {std::tuple{960, 372, false, 3}, std::tuple{960, 372, true, 3}, std::tuple{1440, 652, false, 1},
          std::tuple{1440, 652, true, 1}}) {
        const auto area = pun::ui::Rect{0, 0, w, h};
        for (int page = 0; page < pages; ++page) {
            const auto amp = pun::ui::layout_shape_controls(area, page, EnvView::amp);
            CHECK(amp.pages == pages); // ADR 0466: 1280's three fixed pages
            for (const auto env : all_views) {
                INFO("width " << w << " B " << b << " page " << page << " view " << pun::ui::env_view_name(env));
                const auto l = pun::ui::layout_shape_controls(area, page, env);
                CHECK(l.pages == amp.pages);
                CHECK(l.rows == amp.rows);
                const bool here = l.shown[i(ShapeCtl::envelope)]; // the envelope's page
                for (const auto c : adsr) {
                    CHECK(l.shown[i(c)] == (here && env == EnvView::amp));
                }
                for (const auto c : filter) {
                    CHECK(l.shown[i(c)] == (here && env == EnvView::filter));
                }
                for (const auto c : fm) {
                    CHECK(l.shown[i(c)] == (here && env == EnvView::fm));
                }
                for (const auto c : pitch_knobs) {
                    CHECK(l.shown[i(c)] == (here && env == EnvView::pitch));
                    if (l.shown[i(c)]) {
                        CHECK(l.rects[i(c)] == amp.rects[i(*pun::ui::shape_ctl_place_of(c))]);
                    }
                }
                // Every control of no view is where it was in AMP.
                for (std::size_t k = 0; k < pun::ui::shape_ctl_count; ++k) {
                    const auto ctl = static_cast<ShapeCtl>(k);
                    if (pun::ui::shape_ctl_in_view(ctl, EnvView::amp) && pun::ui::shape_ctl_in_view(ctl, env)) {
                        INFO("control " << k);
                        CHECK(l.rects[k] == amp.rects[k]);
                        CHECK(l.shown[k] == amp.shown[k]);
                    }
                }
                // Nothing shown overlaps, in this view either.
                for (std::size_t k = 0; k < pun::ui::shape_ctl_count; ++k) {
                    for (std::size_t m = k + 1; here && m < pun::ui::shape_ctl_count; ++m) {
                        if (l.shown[k] && l.shown[m] && !l.rects[k].empty() && !l.rects[m].empty()) {
                            CHECK_FALSE(overlap(l.rects[k], l.rects[m]));
                        }
                    }
                }
            }
        }
    }
}

TEST_CASE("pitch env shape: the envelope switch is marked while a pitch envelope is on out of view",
          "[ui][shape][pitch_env]")
{
    pun::ui::ShapeCtlContext c;
    auto z = zone_with_sample();
    for (const auto env : all_views) {
        c.env = env;
        z.pitch_env.semitones = 0.0;
        auto s = pun::ui::shape_ctl_states(z, {}, c);
        CHECK(at(s, ShapeCtl::envelope).index == static_cast<int>(env));
        CHECK_FALSE(at(s, ShapeCtl::envelope).mark);
        z.pitch_env.semitones = -5.0;
        s = pun::ui::shape_ctl_states(z, {}, c);
        CHECK(at(s, ShapeCtl::envelope).mark == (env != EnvView::pitch));
    }
}

TEST_CASE("pitch env shape: in the PITCH view the ENV panel is PITCH K1, P.DECAY K2, then the switch",
          "[ui][shape][pitch_env][panel_knobs]")
{
    CHECK(pun::ui::shape_group_controls(ShapeGroup::env, EnvView::pitch, {}) ==
          std::vector{ShapeCtl::pitch_env, ShapeCtl::pitch_decay, ShapeCtl::envelope});
    for (const auto env : {EnvView::amp, EnvView::filter, EnvView::fm}) {
        const auto ctls = pun::ui::shape_group_controls(ShapeGroup::env, env, {});
        CHECK(ctls.front() == ShapeCtl::envelope);
        CHECK(ctls.size() == (env == EnvView::amp ? 5u : 6u));
    }
    CHECK(pun::ui::shape_knob_kind(ShapeCtl::pitch_env) == pun::ui::KnobControlKind{});
    // The panel's rects follow: the two knobs in Attack's and Decay's places.
    const auto area = pun::ui::Rect{0, 0, 1440, 520};
    const auto l = pun::ui::layout_shape_controls(area, 0, EnvView::pitch);
    const auto amp = pun::ui::layout_shape_controls(area, 0, EnvView::amp);
    const auto panels = pun::ui::shape_knob_panels(l, l.shown, EnvView::pitch, {});
    const auto* p = pun::ui::panel_by_id(panels, "shape_env");
    REQUIRE(p != nullptr);
    REQUIRE(p->controls == std::vector<std::string>{"shape_pitch_env", "shape_pitch_decay", "shape_envelope"});
    CHECK(p->control_rects[0] == amp.rects[i(ShapeCtl::attack)]);
    CHECK(p->control_rects[1] == amp.rects[i(ShapeCtl::decay)]);
    CHECK(p->kind_of(2) == pun::ui::KnobControlKind::choice(4));
    CHECK(p->areas.size() == 1);
}

TEST_CASE("pitch env shape: the wave's fall from PITCH at S to the middle over P.DECAY, its handle grabbed and dragged",
          "[ui][shape][pitch_env]")
{
    using pun::engine::SoundSlot;
    using pun::ui::Handle;
    auto z = zone_with_sample(); // 2 s
    z.shape.start = 9600;
    z.pitch_env = {24.0, 0.5};
    const std::array<pun::ui::ShapeSound, 2> sounds{pun::ui::shape_sound(z, SoundSlot::a), pun::ui::ShapeSound{}};
    CHECK(pun::ui::pitch_level(0.0) == 0.5);
    CHECK(pun::ui::pitch_level(48.0) == 1.0);
    CHECK(pun::ui::pitch_level(-48.0) == 0.0);
    CHECK(pun::ui::level_pitch(0.5) == 0.0);
    CHECK(pun::ui::level_pitch(2.0) == 48.0);
    for (const double st : {-48.0, -13.0, 0.0, 7.0, 24.0}) {
        CHECK(pun::ui::level_pitch(pun::ui::pitch_level(st)) == st);
    }

    // The curve: the engine's, 1% left at P.DECAY, then flat to E.
    const auto g = pun::ui::pitch_env_geometry(z.pitch_env, sounds[0]);
    CHECK(g.points.front()[0] == Approx(9600.0));
    CHECK(g.points.front()[1] == Approx(0.75));
    const auto half = g.points[24]; // of 48: half of P.DECAY, a tenth of the way left
    CHECK(half[0] == Approx(9600.0 + 0.25 * rate));
    CHECK(half[1] == Approx(pun::ui::pitch_level(2.4)));
    CHECK(g.points[48][0] == Approx(9600.0 + 0.5 * rate));
    CHECK(g.points[48][1] == Approx(pun::ui::pitch_level(0.24)));
    CHECK(g.points.back()[0] == Approx(96000.0));
    CHECK(g.points.back()[1] == 0.5);
    CHECK_FALSE(g.cut);
    CHECK(g.d[0] == Approx(9600.0 + 0.5 * rate));
    CHECK(g.d[1] == Approx(0.75));
    // The others' views keep theirs.
    CHECK(pun::ui::view_env_geometry(z, EnvView::amp, sounds[0]).points ==
          pun::ui::envelope_geometry(z.amp, sounds[0]).points);
    CHECK(pun::ui::view_env_geometry(z, EnvView::pitch, sounds[0]).d == g.d);

    // One handle, grabbed in the PITCH view only.
    const auto layout = pun::ui::layout_shape(960, 372, false);
    const pun::ui::Rect bounds{0, 0, 960, 372};
    const auto& wave = layout.strips[0].wave;
    const auto at_handle = pun::ui::envelope_handle_centre(wave, pun::ui::view_of(sounds[0]), g.d, bounds);
    const auto hit = [&](EnvView env, int x, int y) {
        return pun::ui::hit_handle(layout, sounds, z, env, x, y, bounds).handle;
    };
    CHECK(hit(EnvView::pitch, at_handle[0] + 10, at_handle[1] - 10) == Handle::pitch);
    CHECK(hit(EnvView::filter, at_handle[0], at_handle[1]) != Handle::pitch);
    CHECK(hit(EnvView::pitch, at_handle[0] + 100, at_handle[1]) == Handle::none); // no A, D or R

    // Sideways P.DECAY, up and down PITCH in whole semitones; clamped. The
    // rest of the zone stays.
    auto d = pun::ui::drag_handle(z, SoundSlot::a, Handle::pitch, 9600.0 + 0.08 * rate, pun::ui::pitch_level(-12.3),
                                  false, EnvView::pitch);
    CHECK(d.pitch_env.decay_seconds == Approx(0.08));
    CHECK(d.pitch_env.semitones == -12.0);
    CHECK(d.amp == z.amp);
    CHECK(d.shape.start == z.shape.start);
    d = pun::ui::drag_handle(z, SoundSlot::a, Handle::pitch, 0.0, 1.5, false, EnvView::pitch);
    CHECK(d.pitch_env.decay_seconds == Approx(0.001));
    CHECK(d.pitch_env.semitones == 48.0);
    d = pun::ui::drag_handle(z, SoundSlot::a, Handle::pitch, 1.0e9, 0.5, false, EnvView::pitch);
    CHECK(d.pitch_env.decay_seconds == 2.0);
    CHECK_FALSE(d.pitch_env.on()); // the middle: OFF
    // At a speed the times follow it (a played second is more source frames).
    auto fast = z;
    fast.shape.mode = pun::engine::TimeMode::speed;
    fast.shape.speed = 2.0;
    const auto fs = pun::ui::shape_sound(fast, SoundSlot::a);
    CHECK(pun::ui::pitch_env_geometry(fast.pitch_env, fs).d[0] == Approx(9600.0 + 0.5 * rate * fs.readout.speed));

    // Past E it is cut, as the others (ADR 0134); not with the loop on.
    auto late = z;
    late.pitch_env.decay_seconds = 2.0;
    const auto cut = pun::ui::pitch_env_geometry(late.pitch_env, sounds[0]);
    CHECK(cut.cut);
    CHECK(cut.cut_at[0] == 96000.0);
    CHECK(pun::ui::past_e(cut, cut.d));
    auto looped = sounds[0];
    looped.loop_on = true;
    CHECK_FALSE(pun::ui::pitch_env_geometry(late.pitch_env, looped).cut);

    // The readout, and the learn / free-knob name: P.DECAY's.
    const pun::ui::HandleHit held{Handle::pitch, SoundSlot::a};
    z.pitch_env = {24.0, 0.08};
    CHECK(pun::ui::shape_readout(z, sounds, held, false, EnvView::pitch) == "PITCH +24 ST, P.DECAY 80 MS");
    z.pitch_env.semitones = 0.0;
    CHECK(pun::ui::shape_readout(z, sounds, held, false, EnvView::pitch) == "PITCH OFF, P.DECAY 80 MS");
    CHECK(pun::ui::shape_readout(late, sounds, held, false, EnvView::pitch).ends_with("CUT AT E"));
    CHECK(pun::ui::shape_handle_action_name(Handle::pitch, SoundSlot::a, EnvView::pitch) == "shape_pitch_decay");
}

TEST_CASE("pitch env shape: PITCH in whole semitones reading +24 ST and OFF; P.DECAY in ms and s; defaults",
          "[ui][shape][pitch_env]")
{
    const auto pitch = pun::ui::shape_ctl_value_spec(ShapeCtl::pitch_env);
    CHECK(pitch.min == -48.0f);
    CHECK(pitch.max == 48.0f);
    CHECK(pitch.def == 0.0f); // a double-click: OFF
    CHECK(pitch.centred);
    CHECK(pun::ui::is_bipolar(pitch)); // the fill grows from 0 in the middle
    const auto decay = pun::ui::shape_ctl_value_spec(ShapeCtl::pitch_decay);
    CHECK(decay.min == Approx(0.001f));
    CHECK(decay.max == Approx(2.0f));
    CHECK(decay.def == Approx(0.1f)); // a double-click: 100 ms
    CHECK(decay.curve == pun::ui::Curve::exponential);

    const auto text = [](ShapeCtl c, float v) { return pun::ui::shape_ctl_value_text(c, v).value_or("?"); };
    CHECK(text(ShapeCtl::pitch_env, 24.0f) == "+24 ST");
    CHECK(text(ShapeCtl::pitch_env, -12.0f) == "-12 ST");
    CHECK(text(ShapeCtl::pitch_env, 5.0f) == " +5 ST");
    CHECK(text(ShapeCtl::pitch_env, 0.0f) == "   OFF");
    CHECK(text(ShapeCtl::pitch_env, 0.3f) == "   OFF"); // rounds to 0
    CHECK(text(ShapeCtl::pitch_env, 99.0f) == "+48 ST");
    CHECK(text(ShapeCtl::pitch_decay, 0.1f) == "100 MS");
    CHECK(text(ShapeCtl::pitch_decay, 0.08f) == " 80 MS");
    CHECK(text(ShapeCtl::pitch_decay, 0.0025f) == "2.5 MS");
    CHECK(text(ShapeCtl::pitch_decay, 0.001f) == "1.0 MS");
    CHECK(text(ShapeCtl::pitch_decay, 0.5f) == "500 MS");
    CHECK(text(ShapeCtl::pitch_decay, 1.2f) == "1.20 S");
    CHECK(text(ShapeCtl::pitch_decay, 2.0f) == "2.00 S");
    CHECK(text(ShapeCtl::pitch_decay, 0.9997f) == "1.00 S");
    // One width (0019).
    for (const float v : {-48.0f, -5.0f, 0.0f, 7.0f, 48.0f}) {
        CHECK(text(ShapeCtl::pitch_env, v).size() == 6);
    }
    for (const float v : {0.001f, 0.005f, 0.05f, 0.5f, 1.5f}) {
        CHECK(text(ShapeCtl::pitch_decay, v).size() == 6);
    }
}

TEST_CASE("pitch env shape: the knobs set the zone's pitch envelope (A and B together); states; P.DECAY dims while OFF",
          "[ui][shape][pitch_env]")
{
    pun::ui::ShapeCtlContext c;
    auto z = zone_with_sample();
    REQUIRE(z.pitch_env == PitchEnvSettings{});
    auto s = pun::ui::shape_ctl_states(z, {}, c);
    CHECK(at(s, ShapeCtl::pitch_env).value == 0.0f);
    CHECK(at(s, ShapeCtl::pitch_decay).value == Approx(0.1f));
    CHECK(at(s, ShapeCtl::pitch_decay).dim);
    CHECK_FALSE(at(s, ShapeCtl::pitch_env).dim);
    CHECK(at(s, ShapeCtl::pitch_env).reason.empty());

    // Whole semitones (a drag, a CC, a free knob), clamped.
    auto e = pun::ui::set_shape_value(z, ShapeCtl::pitch_env, 23.6f, c);
    CHECK(e.pitch_env.semitones == 24.0);
    CHECK(pun::ui::set_shape_value(z, ShapeCtl::pitch_env, -60.0f, c).pitch_env.semitones == -48.0);
    CHECK(pun::ui::set_shape_value(e, ShapeCtl::pitch_env, std::nanf(""), c).pitch_env == e.pitch_env);
    e = pun::ui::set_shape_value(e, ShapeCtl::pitch_decay, 0.08f, c);
    CHECK(e.pitch_env.decay_seconds == Approx(0.08));
    CHECK(pun::ui::set_shape_value(e, ShapeCtl::pitch_decay, 9.0f, c).pitch_env.decay_seconds == 2.0);
    CHECK(pun::ui::set_shape_value(e, ShapeCtl::pitch_decay, 0.0f, c).pitch_env.decay_seconds == Approx(0.001));
    // The rest of the zone stays; the sound the controls edit doesn't matter
    // (the envelope is the zone's: A and B together).
    CHECK(e.amp == z.amp);
    CHECK(e.filter == z.filter);
    c.target = pun::engine::SoundSlot::b;
    CHECK(pun::ui::set_shape_value(z, ShapeCtl::pitch_env, 12.0f, c).pitch_env.semitones == 12.0);
    c.target = pun::engine::SoundSlot::a;

    s = pun::ui::shape_ctl_states(e, {}, c);
    CHECK(at(s, ShapeCtl::pitch_env).value == 24.0f);
    CHECK(at(s, ShapeCtl::pitch_decay).value == Approx(0.08f));
    CHECK_FALSE(at(s, ShapeCtl::pitch_decay).dim);
    // An oscillator has one too.
    auto o = pun::ui::with_osc(z, pun::engine::SoundSlot::a);
    o = pun::ui::set_shape_value(o, ShapeCtl::pitch_env, -7.0f, c);
    CHECK(o.pitch_env.semitones == -7.0);
}

TEST_CASE("pitch env shape: learn names, value actions, modulation targets with brackets; the edit reaches the engine",
          "[ui][shape][pitch_env]")
{
    pun::engine::Engine engine;
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    for (const auto& [ctl, param, name] :
         {std::tuple{ShapeCtl::pitch_env, SoundParam::pitch_env, "shape_pitch_env"},
          std::tuple{ShapeCtl::pitch_decay, SoundParam::pitch_decay, "shape_pitch_decay"}}) {
        INFO(name);
        CHECK(pun::ui::shape_action_name(ctl) == name);
        const auto a = pun::ui::parse_shape_action(name);
        REQUIRE(a.has_value());
        CHECK(a->ctl == ctl);
        CHECK(pun::ui::is_shape_value_action(name));
        const auto t = pun::ui::mod_target_of(model, name);
        REQUIRE(t.has_value());
        CHECK(*t == pun::engine::sound_address(0, param));
        // The brackets meet the tile's ends, in its units.
        CHECK(pun::ui::mod_normal_map(*t, 0, pun::ui::shape_ctl_value_spec(ctl)) == pun::ui::ModNormalMap::units);
    }

    // Published as the other SHAPE knobs are: the engine's zone has it.
    REQUIRE(model.publish_zone(0, zone_with_sample()));
    (void)model.update(20.0);
    pun::ui::ShapeCtlContext c;
    auto z = engine.track_zone(0).value();
    z = pun::ui::set_shape_value(z, ShapeCtl::pitch_env, 24.0f, c);
    z = pun::ui::set_shape_value(z, ShapeCtl::pitch_decay, 0.08f, c);
    REQUIRE(model.publish_zone(0, z));
    (void)model.update(40.0);
    const auto live = engine.track_zone(0).value();
    CHECK(live.pitch_env.semitones == 24.0);
    CHECK(live.pitch_env.decay_seconds == Approx(0.08));
}

TEST_CASE("pitch env shape: the pitchenv demo state", "[ui][shape][pitch_env]")
{
    const auto d = pun::ui::parse_shape_demo("pitchenv");
    REQUIRE(d.has_value());
    CHECK(d->pitch_env);
    CHECK(d->filter_env); // an envelope view chosen: PITCH (issue #358)
    const auto z = pun::ui::demo_shape_zone(*d, rate);
    CHECK(z.pitch_env.semitones == 24.0);
    CHECK(z.pitch_env.decay_seconds == Approx(0.08));

    CHECK(pun::ui::demo_shape_zone(*pun::ui::parse_shape_demo("fenv"), rate).pitch_env == PitchEnvSettings{});
}
