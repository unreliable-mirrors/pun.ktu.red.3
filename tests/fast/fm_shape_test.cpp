// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// FM in SHAPE (issue #171, ADR 0192, 0198), the plain part: the envelope
// switch is AMP | FILTER | FM, FM's view shows the FM envelope's tiles and
// VEL in the places of the others (the other two envelopes ghosted); the FM
// row (RATIO, FINE, AMOUNT, FEEDBACK) beside A/B, at 1280 on the second page
// with both pages within their widths; RATIO in steps of 0.5 (SHIFT:
// continuous) reading "x3.5"; AMOUNT 0 reads OFF and dims the rest; learn
// names, value actions, modulation targets and their brackets' mapping; the
// FM view's handles and readout; the "fm" demo state.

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

#include <cmath>
#include <string>
#include <tuple>
#include <vector>

using Catch::Approx;
using pun::engine::FmSettings;
using pun::engine::Sample;
using pun::engine::SamplerZone;
using pun::engine::SoundParam;
using pun::engine::SoundSlot;
using pun::ui::EnvView;
using pun::ui::Handle;
using pun::ui::ShapeCtl;

namespace {

constexpr double rate = 48000.0;

SamplerZone fm_zone()
{
    std::vector<float> v(384000, 0.25f); // 8 s
    SamplerZone z;
    z.source = Sample::make_mono(rate, v);
    z.sample = z.source;
    z.amp = {0.08, 0.6, 0.6f, 1.2};
    z.filter.envelope = {0.01, 1.4, 0.25f, 0.5};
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

constexpr std::array fm_env_tiles{ShapeCtl::fm_attack, ShapeCtl::fm_decay, ShapeCtl::fm_sustain, ShapeCtl::fm_release,
                                  ShapeCtl::fm_vel};
constexpr std::array fm_row{ShapeCtl::fm_ratio, ShapeCtl::fm_fine, ShapeCtl::fm_amount, ShapeCtl::fm_feedback};

} // namespace

TEST_CASE("fm shape: AMP | FILTER | FM, the FM envelope's tiles and VEL in the same places in every view",
          "[ui][shape][fm]")
{
    pun::ui::ShapeCtlContext c;
    const auto z = fm_zone();
    CHECK(pun::ui::shape_ctl_choices(ShapeCtl::envelope) == std::vector<std::string>{"AMP", "FILTER", "FM"});
    c.env = EnvView::fm;
    CHECK(at(pun::ui::shape_ctl_states(z, {}, c), ShapeCtl::envelope).index == 2);
    // Choosing a view edits nothing.
    CHECK(pun::ui::set_shape_choice(z, ShapeCtl::envelope, 2, c).fm == z.fm);
    CHECK(pun::ui::env_view_name(EnvView::fm) == "FM");

    // Which view each envelope tile is in.
    for (const auto t : fm_env_tiles) {
        CHECK(pun::ui::shape_ctl_in_view(t, EnvView::fm));
        CHECK_FALSE(pun::ui::shape_ctl_in_view(t, EnvView::amp));
        CHECK_FALSE(pun::ui::shape_ctl_in_view(t, EnvView::filter));
    }
    CHECK_FALSE(pun::ui::shape_ctl_in_view(ShapeCtl::attack, EnvView::fm));
    CHECK_FALSE(pun::ui::shape_ctl_in_view(ShapeCtl::filter_vel, EnvView::fm));
    for (const auto r : fm_row) { // the row in every view
        CHECK(pun::ui::shape_ctl_in_view(r, EnvView::amp));
        CHECK(pun::ui::shape_ctl_in_view(r, EnvView::filter));
        CHECK(pun::ui::shape_ctl_in_view(r, EnvView::fm));
    }

    for (const auto& [w, h, b] : {std::tuple{960, 372, false}, std::tuple{1440, 652, true}}) {
        const auto area = pun::ui::layout_shape(w, h, b).controls;
        INFO("width " << w);
        const auto amp = pun::ui::layout_shape_controls(area, 0, EnvView::amp);
        const auto flt = pun::ui::layout_shape_controls(area, 0, EnvView::filter);
        const auto fm = pun::ui::layout_shape_controls(area, 0, EnvView::fm);
        CHECK(fm.pages == amp.pages);
        for (const auto& [f, a] : {std::pair{ShapeCtl::fm_attack, ShapeCtl::attack},
                                  std::pair{ShapeCtl::fm_decay, ShapeCtl::decay},
                                  std::pair{ShapeCtl::fm_sustain, ShapeCtl::sustain},
                                  std::pair{ShapeCtl::fm_release, ShapeCtl::release}}) {
            CHECK(pun::ui::shape_ctl_place_of(f) == a);
            CHECK(fm.rects[i(f)] == amp.rects[i(a)]);
            CHECK(fm.shown[i(f)]);
            CHECK_FALSE(fm.shown[i(a)]);
            CHECK_FALSE(amp.shown[i(f)]);
            CHECK_FALSE(flt.shown[i(f)]);
        }
        CHECK(pun::ui::shape_ctl_place_of(ShapeCtl::fm_vel) == ShapeCtl::filter_vel);
        CHECK(fm.rects[i(ShapeCtl::fm_vel)] == flt.rects[i(ShapeCtl::filter_vel)]);
        CHECK(fm.shown[i(ShapeCtl::fm_vel)]);
        CHECK_FALSE(fm.shown[i(ShapeCtl::filter_vel)]);
        // Every control in all three views stays where it is.
        for (std::size_t k = 0; k < pun::ui::shape_ctl_count; ++k) {
            const auto ctl = static_cast<ShapeCtl>(k);
            if (pun::ui::shape_ctl_in_view(ctl, EnvView::amp) && pun::ui::shape_ctl_in_view(ctl, EnvView::fm)) {
                CHECK(amp.rects[k] == fm.rects[k]);
                CHECK(amp.shown[k] == fm.shown[k]);
            }
        }
    }
}

TEST_CASE("fm shape: the FM row beside A/B, at 1280 on the second page; both pages within their widths",
          "[ui][shape][fm]")
{
    // 1280, A alone: two pages of two rows. Page 1: TIME, ROOT and the play
    // row; the envelope and the new A. Page 2: the tape and the filter; FM
    // and A/B, 878 px of 878. Issue #334: a third page, the pitch envelope.
    {
        const auto area = pun::ui::layout_shape(960, 372, false).controls;
        const auto p1 = pun::ui::layout_shape_controls(area, 0);
        const auto p2 = pun::ui::layout_shape_controls(area, 1);
        CHECK(p1.pages == 3);
        CHECK(p1.rows == 2);
        CHECK(p2.rows == 2);
        for (const auto r : fm_row) {
            CHECK_FALSE(p1.shown[i(r)]);
            CHECK(p2.shown[i(r)]);
        }
        const auto r = [&](ShapeCtl x) { return p2.rects[i(x)]; };
        CHECK(p1.rects[i(ShapeCtl::direction)].y == p1.rects[i(ShapeCtl::sound)].y);
        CHECK(p1.rects[i(ShapeCtl::rec_into_a)].y == p1.rects[i(ShapeCtl::envelope)].y);
        CHECK(r(ShapeCtl::filter_type).y == r(ShapeCtl::tape_on).y);
        // The FM row under the filter's, beside A/B, left to right.
        CHECK(r(ShapeCtl::fm_ratio).y == r(ShapeCtl::filter_type).y + pun::ui::shape_ctl::row_h + pun::ui::shape_ctl::row_gap);
        CHECK(r(ShapeCtl::fm_ratio).x == area.x);
        for (std::size_t k = 1; k < fm_row.size(); ++k) {
            CHECK(r(fm_row[k]).y == r(ShapeCtl::fm_ratio).y);
            CHECK(r(fm_row[k]).x == r(fm_row[k - 1]).right() + pun::ui::shape_ctl::item_gap);
        }
        CHECK(r(ShapeCtl::balance).y == r(ShapeCtl::fm_ratio).y);
        CHECK(r(ShapeCtl::balance).x == r(ShapeCtl::fm_feedback).right() + pun::ui::shape_ctl::section_gap);
        // Both rows that were full are full again, before the page button.
        const int edge = area.right() - pun::ui::shape_ctl::page_w - pun::ui::shape_ctl::item_gap;
        CHECK(r(ShapeCtl::osc_into_b).right() == edge);
        CHECK(p1.rects[i(ShapeCtl::crossfade)].right() == edge);
        for (const auto& l : {p1, p2}) {
            for (std::size_t k = 0; k < pun::ui::shape_ctl_count; ++k) {
                if (l.shown[k]) {
                    CHECK(l.rects[k].right() <= edge);
                }
            }
        }
    }
    // 1920: one page of three rows; FM in the third, before A/B, under the
    // filter's row.
    {
        const auto area = pun::ui::layout_shape(1440, 652, true).controls;
        const auto l = pun::ui::layout_shape_controls(area, 0);
        CHECK(l.pages == 1);
        CHECK(l.rows == 3);
        const auto r = [&](ShapeCtl x) { return l.rects[i(x)]; };
        for (const auto x : fm_row) {
            CHECK(l.shown[i(x)]);
            CHECK(r(x).y == r(ShapeCtl::balance).y);
            CHECK(r(x).x < r(ShapeCtl::balance).x);
        }
        CHECK(r(ShapeCtl::fm_ratio).y > r(ShapeCtl::filter_type).y);
        CHECK(r(ShapeCtl::fm_ratio).x == area.x);
    }
}

TEST_CASE("fm shape: RATIO in steps of 0.5 (SHIFT continuous) reading x3.5; FINE, AMOUNT, FEEDBACK; OFF and dimming",
          "[ui][shape][fm]")
{
    pun::ui::ShapeCtlContext c;
    const auto z = fm_zone();
    // Ranges and readouts.
    const auto ratio = pun::ui::shape_ctl_value_spec(ShapeCtl::fm_ratio);
    CHECK(ratio.min == 0.5f);
    CHECK(ratio.max == 16.0f);
    CHECK(ratio.def == 1.0f);
    CHECK(ratio.curve == pun::ui::Curve::exponential);
    const auto fine = pun::ui::shape_ctl_value_spec(ShapeCtl::fm_fine);
    CHECK(fine.min == -50.0f);
    CHECK(fine.max == 50.0f);
    CHECK(fine.unit == " CT");
    const auto amount = pun::ui::shape_ctl_value_spec(ShapeCtl::fm_amount);
    CHECK(amount.min == 0.0f);
    CHECK(amount.max == 10.0f);
    CHECK(amount.def == 0.0f);
    const auto fb = pun::ui::shape_ctl_value_spec(ShapeCtl::fm_feedback);
    CHECK(fb.max == 100.0f);
    CHECK(fb.unit == "%");
    CHECK(pun::ui::shape_ctl_value_text(ShapeCtl::fm_ratio, 3.5f) == "  \xc3\x97" "3.5");
    CHECK(pun::ui::shape_ctl_value_text(ShapeCtl::fm_ratio, 16.0f) == " \xc3\x97" "16.0");
    CHECK(pun::ui::shape_ctl_value_text(ShapeCtl::fm_ratio, 3.47f) == " \xc3\x97" "3.47"); // off a step
    CHECK(pun::ui::shape_ctl_value_text(ShapeCtl::fm_amount, 0.0f) == " OFF");
    CHECK_FALSE(pun::ui::shape_ctl_value_text(ShapeCtl::fm_amount, 2.0f).has_value());
    CHECK(pun::ui::format_value(amount, 2.0f) == " 2.0");
    CHECK(pun::ui::format_value(fb, 30.0f) == " 30%");
    CHECK_FALSE(pun::ui::shape_ctl_value_text(ShapeCtl::fm_fine, 0.0f).has_value());

    // RATIO lands on steps of 0.5; SHIFT (fine) sets it as it is.
    CHECK(pun::ui::set_shape_value(z, ShapeCtl::fm_ratio, 3.3f, c).fm.ratio == 3.5);
    CHECK(pun::ui::set_shape_value(z, ShapeCtl::fm_ratio, 3.2f, c).fm.ratio == 3.0);
    CHECK(pun::ui::set_shape_value(z, ShapeCtl::fm_ratio, 0.2f, c).fm.ratio == 0.5);
    CHECK(pun::ui::set_shape_value(z, ShapeCtl::fm_ratio, 40.0f, c).fm.ratio == 16.0);
    CHECK(pun::ui::set_shape_value(z, ShapeCtl::fm_ratio, 0.6f, c).fm.ratio == 0.5);
    auto shift = c;
    shift.fine = true;
    CHECK(pun::ui::set_shape_value(z, ShapeCtl::fm_ratio, 3.3f, shift).fm.ratio == Approx(3.3));
    CHECK(pun::ui::set_shape_value(z, ShapeCtl::fm_ratio, 0.2f, shift).fm.ratio == 0.5);
    // A CC (0..1 along the knob) lands on a step too.
    for (int cc = 0; cc <= 127; ++cc) {
        const float v = pun::ui::from_normal(ratio, static_cast<float>(cc) / 127.0f);
        const double r = pun::ui::set_shape_value(z, ShapeCtl::fm_ratio, v, c).fm.ratio;
        CHECK(std::fmod(r, 0.5) == 0.0);
    }

    // FINE, AMOUNT, FEEDBACK (0-100% -> 0-1).
    auto e = pun::ui::set_shape_value(z, ShapeCtl::fm_fine, -12.0f, c);
    e = pun::ui::set_shape_value(e, ShapeCtl::fm_amount, 2.0f, c);
    e = pun::ui::set_shape_value(e, ShapeCtl::fm_feedback, 30.0f, c);
    CHECK(e.fm.fine_cents == Approx(-12.0));
    CHECK(e.fm.amount == Approx(2.0));
    CHECK(e.fm.feedback == Approx(0.3));
    CHECK(pun::ui::set_shape_value(e, ShapeCtl::fm_amount, 99.0f, c).fm.amount == 10.0);
    CHECK(pun::ui::set_shape_value(e, ShapeCtl::fm_feedback, -5.0f, c).fm.feedback == 0.0);
    CHECK(pun::ui::set_shape_value(e, ShapeCtl::fm_fine, 80.0f, c).fm.fine_cents == 50.0);
    CHECK(e.amp == z.amp);
    CHECK(e.filter == z.filter);

    // The FM envelope's tiles: the amp's ranges, 0192's defaults; they edit
    // the FM envelope only.
    for (const auto& [f, a] : {std::pair{ShapeCtl::fm_attack, ShapeCtl::attack},
                              std::pair{ShapeCtl::fm_decay, ShapeCtl::decay},
                              std::pair{ShapeCtl::fm_release, ShapeCtl::release}}) {
        const auto fs = pun::ui::shape_ctl_value_spec(f);
        const auto as = pun::ui::shape_ctl_value_spec(a);
        CHECK(fs.min == as.min);
        CHECK(fs.max == as.max);
        CHECK(fs.curve == as.curve);
    }
    CHECK(pun::ui::shape_ctl_value_spec(ShapeCtl::fm_attack).def == Approx(0.001f));
    CHECK(pun::ui::shape_ctl_value_spec(ShapeCtl::fm_decay).def == Approx(0.8f));
    CHECK(pun::ui::shape_ctl_value_spec(ShapeCtl::fm_sustain).def == Approx(0.3f));
    CHECK(pun::ui::shape_ctl_value_spec(ShapeCtl::fm_release).def == Approx(0.3f));
    CHECK(pun::ui::shape_ctl_value_spec(ShapeCtl::fm_vel).unit == "%");
    auto f = pun::ui::set_shape_value(e, ShapeCtl::fm_attack, 0.25f, c);
    f = pun::ui::set_shape_value(f, ShapeCtl::fm_decay, 2.0f, c);
    f = pun::ui::set_shape_value(f, ShapeCtl::fm_sustain, 0.4f, c);
    f = pun::ui::set_shape_value(f, ShapeCtl::fm_release, 0.001f, c); // the minimum is 0
    f = pun::ui::set_shape_value(f, ShapeCtl::fm_vel, 60.0f, c);
    CHECK(f.fm.envelope.attack_seconds == Approx(0.25));
    CHECK(f.fm.envelope.decay_seconds == Approx(2.0));
    CHECK(f.fm.envelope.sustain_level == Approx(0.4f));
    CHECK(f.fm.envelope.release_seconds == 0.0);
    CHECK(f.fm.env_velocity == Approx(0.6f));
    CHECK(f.amp == z.amp);
    CHECK(f.filter.envelope == z.filter.envelope);

    // What they show.
    auto s = pun::ui::shape_ctl_states(f, {}, c);
    CHECK(at(s, ShapeCtl::fm_ratio).value == Approx(1.0f));
    CHECK(at(s, ShapeCtl::fm_fine).value == Approx(-12.0f));
    CHECK(at(s, ShapeCtl::fm_amount).value == Approx(2.0f));
    CHECK(at(s, ShapeCtl::fm_feedback).value == Approx(30.0f));
    CHECK(at(s, ShapeCtl::fm_decay).value == Approx(2.0f));
    CHECK(at(s, ShapeCtl::fm_vel).value == Approx(60.0f));

    // AMOUNT 0 is FM off: the envelope's tiles and the rest of the row dim;
    // AMOUNT itself never (it turns FM on).
    for (const auto x : fm_env_tiles) {
        CHECK_FALSE(at(s, x).dim);
    }
    f.fm.amount = 0.0;
    s = pun::ui::shape_ctl_states(f, {}, c);
    for (const auto x : fm_env_tiles) {
        CHECK(at(s, x).dim);
    }
    CHECK(at(s, ShapeCtl::fm_ratio).dim);
    CHECK(at(s, ShapeCtl::fm_fine).dim);
    CHECK(at(s, ShapeCtl::fm_feedback).dim);
    CHECK_FALSE(at(s, ShapeCtl::fm_amount).dim);
    CHECK_FALSE(at(s, ShapeCtl::attack).dim);
    CHECK(at(s, ShapeCtl::fm_amount).reason.empty());
}

TEST_CASE("fm shape: learn names, value actions, modulation targets with brackets; the FM view's handles",
          "[ui][shape][fm]")
{
    const std::vector<std::pair<ShapeCtl, SoundParam>> targets{
        {ShapeCtl::fm_ratio, SoundParam::fm_ratio},       {ShapeCtl::fm_fine, SoundParam::fm_fine},
        {ShapeCtl::fm_amount, SoundParam::fm_amount},     {ShapeCtl::fm_feedback, SoundParam::fm_feedback},
        {ShapeCtl::fm_attack, SoundParam::fm_attack},     {ShapeCtl::fm_decay, SoundParam::fm_decay},
        {ShapeCtl::fm_sustain, SoundParam::fm_sustain},   {ShapeCtl::fm_release, SoundParam::fm_release},
        {ShapeCtl::fm_vel, SoundParam::fm_vel}};
    const std::vector<std::string> names{"shape_fm_ratio",  "shape_fm_fine",  "shape_fm_amount",
                                         "shape_fm_feedback", "shape_fm_attack", "shape_fm_decay",
                                         "shape_fm_sustain", "shape_fm_release", "shape_fm_vel"};
    pun::engine::Engine engine;
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    for (std::size_t k = 0; k < targets.size(); ++k) {
        const auto [ctl, param] = targets[k];
        const auto& name = names[k];
        INFO(name);
        CHECK(pun::ui::shape_action_name(ctl) == name);
        const auto a = pun::ui::parse_shape_action(name);
        REQUIRE(a.has_value());
        CHECK(a->ctl == ctl);
        CHECK(pun::ui::is_shape_value_action(name));
        const auto t = pun::ui::mod_target_of(model, name);
        REQUIRE(t.has_value());
        CHECK(*t == pun::engine::sound_address(0, param));
        // The brackets meet the tile's ends: RATIO, FINE, AMOUNT and the
        // envelope's times in units; FEEDBACK and VEL 0-100% on 0-1.
        const auto map = pun::ui::mod_normal_map(*t, 0, pun::ui::shape_ctl_value_spec(ctl));
        const bool percent = ctl == ShapeCtl::fm_feedback || ctl == ShapeCtl::fm_vel;
        CHECK(map == (percent ? pun::ui::ModNormalMap::percent : pun::ui::ModNormalMap::units));
    }
    CHECK_FALSE(pun::ui::is_shape_value_action("shape_envelope"));

    // The FM view's handles name its tiles and drag its envelope.
    CHECK(pun::ui::shape_handle_action_name(Handle::attack, SoundSlot::a, EnvView::fm) == "shape_fm_attack");
    CHECK(pun::ui::shape_handle_action_name(Handle::decay, SoundSlot::a, EnvView::fm) == "shape_fm_decay");
    CHECK(pun::ui::shape_handle_action_name(Handle::release, SoundSlot::a, EnvView::fm) == "shape_fm_release");
    CHECK(pun::ui::shape_handle_action_name(Handle::end, SoundSlot::a, EnvView::fm) == "shape_a_end");
    auto z = fm_zone();
    z.fm.amount = 2.0;
    const auto d = pun::ui::drag_handle(z, SoundSlot::a, Handle::decay, 1.02 * rate, 0.6, false, EnvView::fm);
    CHECK(d.fm.envelope.decay_seconds == Approx(1.02 - FmSettings::default_envelope.attack_seconds));
    CHECK(d.fm.envelope.sustain_level == Approx(0.6f));
    CHECK(d.amp == z.amp);
    CHECK(d.filter.envelope == z.filter.envelope);
    const std::array<pun::ui::ShapeSound, 2> sounds{pun::ui::shape_sound(d, SoundSlot::a), pun::ui::ShapeSound{}};
    const pun::ui::HandleHit held{Handle::decay, SoundSlot::a};
    CHECK(pun::ui::shape_readout(d, sounds, held, false, EnvView::fm).starts_with("FM DECAY  "));
}

TEST_CASE("fm shape: the fm demo state: FM on, its own envelope and VEL", "[ui][shape][fm]")
{
    const auto demo = pun::ui::parse_shape_demo("fm");
    REQUIRE(demo.has_value());
    CHECK(demo->fm);
    const auto z = pun::ui::demo_shape_zone(*demo, rate);
    CHECK(z.fm.on());
    CHECK(z.fm.ratio == 3.5);
    CHECK(z.fm.amount == Approx(2.0));
    CHECK_FALSE(z.fm.envelope == FmSettings::default_envelope);
    CHECK(z.fm.env_velocity > 0.0f);
    CHECK_FALSE(pun::ui::parse_shape_demo("a")->fm);
}
