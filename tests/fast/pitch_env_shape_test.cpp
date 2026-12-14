// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The pitch envelope in SHAPE (issue #334, ADR 0367, 0377), the plain part:
// PITCH and P.DECAY, a section of their own after A/B (a panel group too), in
// every envelope view; at 1920 they end the third row, at 1280 (every row
// full) they are a third page; inside the controls' area, overlapping
// nothing. PITCH in whole semitones reading "+24 ST" and OFF at 0, P.DECAY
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

// The page `ctl` is shown on (-1: none).
int page_of(const Rect& area, ShapeCtl ctl, EnvView env)
{
    const auto first = pun::ui::layout_shape_controls(area, 0, env);
    for (int p = 0; p < first.pages; ++p) {
        if (pun::ui::layout_shape_controls(area, p, env).shown[i(ctl)]) {
            return p;
        }
    }
    return -1;
}

} // namespace

TEST_CASE("pitch env shape: PITCH and P.DECAY inside the controls at 1280 and 1920, every view, no overlaps",
          "[ui][shape][pitch_env]")
{
    using pun::ui::shape_ctl::item_gap;
    using pun::ui::shape_ctl::section_gap;
    // In every envelope view, for a sample, an oscillator and a keymap alike.
    for (const auto env : {EnvView::amp, EnvView::filter, EnvView::fm}) {
        for (const auto c : pitch_knobs) {
            CHECK(pun::ui::shape_ctl_in_view(c, env));
            pun::ui::ShapeSoundView osc{};
            osc.osc = true;
            CHECK(pun::ui::shape_ctl_in_view(c, env, osc));
            pun::ui::ShapeSoundView keymap{};
            keymap.keymap = true;
            CHECK(pun::ui::shape_ctl_in_view(c, env, keymap));
            CHECK_FALSE(pun::ui::shape_ctl_place_of(c)); // places of their own
        }
    }
    CHECK(pun::ui::shape_ctl_spec(ShapeCtl::pitch_env).label == "Pitch");
    CHECK(pun::ui::shape_ctl_spec(ShapeCtl::pitch_decay).label == "P.Decay");
    CHECK(pun::ui::shape_ctl_spec(ShapeCtl::pitch_env).width >= 44);
    CHECK(pun::ui::shape_ctl_spec(ShapeCtl::pitch_decay).width >= 44);

    for (const auto& [w, h, b] : {std::tuple{960, 372, false}, std::tuple{960, 372, true},
                                  std::tuple{1440, 652, false}, std::tuple{1440, 652, true}}) {
        const auto area = pun::ui::layout_shape(w, h, b).controls;
        for (const auto env : {EnvView::amp, EnvView::filter, EnvView::fm}) {
            INFO("width " << w << " B " << b << " view " << static_cast<int>(env));
            const int page = page_of(area, ShapeCtl::pitch_env, env);
            REQUIRE(page >= 0);
            const auto l = pun::ui::layout_shape_controls(area, page, env);
            const auto r = [&](ShapeCtl c) { return l.rects[i(c)]; };
            // Side by side on one row, PITCH first, inside the area (before
            // the page button), 44 px targets under the label line.
            REQUIRE(l.shown[i(ShapeCtl::pitch_decay)]);
            CHECK(r(ShapeCtl::pitch_decay).y == r(ShapeCtl::pitch_env).y);
            CHECK(r(ShapeCtl::pitch_decay).x == r(ShapeCtl::pitch_env).right() + item_gap);
            CHECK(r(ShapeCtl::pitch_env).h == pun::ui::shape_ctl::row_h);
            const int right = l.pages > 1 ? area.right() - pun::ui::shape_ctl::page_w - item_gap : area.right();
            for (const auto c : pitch_knobs) {
                CHECK(r(c).x >= area.x);
                CHECK(r(c).right() <= right);
                CHECK(r(c).y >= area.y);
                CHECK(r(c).bottom() <= area.bottom());
            }
            // Nothing else shown on that page overlaps them.
            for (std::size_t k = 0; k < pun::ui::shape_ctl_count; ++k) {
                const auto ctl = static_cast<ShapeCtl>(k);
                if (!l.shown[k] || ctl == ShapeCtl::pitch_env || ctl == ShapeCtl::pitch_decay) {
                    continue;
                }
                INFO("control " << k);
                CHECK_FALSE(overlap(l.rects[k], r(ShapeCtl::pitch_env)));
                CHECK_FALSE(overlap(l.rects[k], r(ShapeCtl::pitch_decay)));
            }
            CHECK_FALSE(overlap(l.page_button, r(ShapeCtl::pitch_decay)));
            if (w == 1440) {
                // 1920: one page of three rows (unchanged); they end the third
                // row, after A/B.
                CHECK(l.pages == 1);
                CHECK(l.rows == 3);
                CHECK(r(ShapeCtl::pitch_env).y == r(ShapeCtl::balance).y);
                CHECK(r(ShapeCtl::pitch_env).x == r(ShapeCtl::osc_into_b).right() + section_gap);
            } else if (!b) {
                // 1280, A alone: a fifth row, the third page, alone.
                CHECK(l.pages == 3);
                CHECK(page == 2);
                CHECK(l.rows == 1);
                CHECK(r(ShapeCtl::pitch_env).x == area.x);
            } else {
                // 1280 with A/B: one row a page, the fifth.
                CHECK(page == 4);
                CHECK(l.pages == 5);
            }
        }
        // The rest stays where it was in every view: the first four rows
        // (1280's first two pages) hold what they held.
        const auto amp = pun::ui::layout_shape_controls(area, 0, EnvView::amp);
        const auto flt = pun::ui::layout_shape_controls(area, 0, EnvView::filter);
        CHECK(amp.rects[i(ShapeCtl::pitch_env)] == flt.rects[i(ShapeCtl::pitch_env)]);
        CHECK(amp.shown[i(ShapeCtl::pitch_env)] == flt.shown[i(ShapeCtl::pitch_env)]);
    }
    // 1280, A alone: the first two pages as before (A/B's row full).
    {
        const auto area = pun::ui::layout_shape(960, 372, false).controls;
        const auto p2 = pun::ui::layout_shape_controls(area, 1);
        const int edge = area.right() - pun::ui::shape_ctl::page_w - item_gap;
        CHECK(p2.rows == 2);
        CHECK(p2.rects[i(ShapeCtl::osc_into_b)].right() == edge);
        CHECK_FALSE(p2.shown[i(ShapeCtl::pitch_env)]);
    }
}

TEST_CASE("pitch env shape: PITCH and P.DECAY are a panel group of their own, the ENV group as before",
          "[ui][shape][pitch_env]")
{
    // Not in ENV: a controller with 6 knobs would not reach them after VEL.
    CHECK(pun::ui::shape_section_group(pun::ui::CtlSection::pitch_env) == ShapeGroup::pitch_env);
    CHECK(pun::ui::shape_group_id(ShapeGroup::pitch_env) == "shape_pitch_envelope");
    const std::vector<ShapeCtl> both(pitch_knobs.begin(), pitch_knobs.end());
    for (const auto env : {EnvView::amp, EnvView::filter, EnvView::fm}) {
        CHECK(pun::ui::shape_group_controls(ShapeGroup::pitch_env, env, {}) == both);
        CHECK(pun::ui::shape_group_controls(ShapeGroup::env, env, {}).size() == (env == EnvView::amp ? 5u : 6u));
    }
    CHECK(pun::ui::shape_knob_kind(ShapeCtl::pitch_env) == pun::ui::KnobControlKind{});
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
    CHECK(d->filter_env); // the FILTER view chosen
    const auto z = pun::ui::demo_shape_zone(*d, rate);
    CHECK(z.pitch_env.semitones == 24.0);
    CHECK(z.pitch_env.decay_seconds == Approx(0.08));
    const auto p3 = pun::ui::parse_shape_demo("pitchenv-p3");
    REQUIRE(p3.has_value());
    CHECK(p3->page == 2);
    CHECK(pun::ui::demo_shape_zone(*pun::ui::parse_shape_demo("fenv"), rate).pitch_env == PitchEnvSettings{});
}
