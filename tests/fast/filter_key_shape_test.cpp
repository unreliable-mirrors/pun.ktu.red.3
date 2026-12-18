// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Cutoff KEY in SHAPE (issue #440, ADR 0462): the HZ / KEY switch beside
// Cutoff (44 px, square), in the filter's row and panel, dimmed with the
// filter off, learnable; Cutoff's range follows it (Hz, or -48..+48 ST read
// "+12 ST"), and each mode keeps its own value across a toggle. The pages
// stay as they were at 1280 and 1920.

#include <pun/ui/controls.hpp>
#include <pun/ui/mod_targets.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>

#include <pun/engine/mod_params.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <tuple>
#include <vector>

using Catch::Approx;
using pun::engine::SamplerZone;
using pun::ui::ShapeCtl;

namespace {

const pun::ui::ShapeCtlState& at(const pun::ui::ShapeCtlStates& s, ShapeCtl c)
{
    return s[static_cast<std::size_t>(c)];
}

} // namespace

TEST_CASE("filter KEY in SHAPE: the switch keeps both values; Cutoff edits the one its mode shows", "[ui][shape][filter-key]")
{
    pun::ui::ShapeCtlContext c;
    SamplerZone z;
    CHECK(pun::ui::shape_ctl_choices(ShapeCtl::cutoff_mode) == std::vector<std::string>{"HZ", "KEY"});
    auto s = pun::ui::shape_ctl_states(z, {}, c);
    CHECK(at(s, ShapeCtl::cutoff_mode).index == 0); // HZ by default
    CHECK(at(s, ShapeCtl::cutoff_mode).dim);        // the filter off
    z = pun::ui::set_shape_choice(z, ShapeCtl::filter_type, 1, c);
    z = pun::ui::set_shape_value(z, ShapeCtl::cutoff, 800.0f, c);
    CHECK_FALSE(at(pun::ui::shape_ctl_states(z, {}, c), ShapeCtl::cutoff_mode).dim);
    // KEY: Cutoff reads the offset (0 ST at first) and sets it.
    z = pun::ui::set_shape_choice(z, ShapeCtl::cutoff_mode, 1, c);
    CHECK(z.filter.key);
    s = pun::ui::shape_ctl_states(z, {}, c);
    CHECK(at(s, ShapeCtl::cutoff_mode).index == 1);
    CHECK(at(s, ShapeCtl::cutoff).value == 0.0f);
    z = pun::ui::set_shape_value(z, ShapeCtl::cutoff, 12.0f, c);
    CHECK(z.filter.key_offset == 12.0);
    CHECK(z.filter.cutoff_hz == Approx(800.0)); // HZ's kept
    z = pun::ui::set_shape_value(z, ShapeCtl::cutoff, 99.0f, c);
    CHECK(z.filter.key_offset == 48.0); // clamped
    z = pun::ui::set_shape_value(z, ShapeCtl::cutoff, 12.0f, c);
    // Back to HZ: 800 Hz again; KEY's +12 kept for the next toggle.
    z = pun::ui::set_shape_choice(z, ShapeCtl::cutoff_mode, 0, c);
    CHECK_FALSE(z.filter.key);
    CHECK(at(pun::ui::shape_ctl_states(z, {}, c), ShapeCtl::cutoff).value == Approx(800.0f));
    z = pun::ui::set_shape_value(z, ShapeCtl::cutoff, 2000.0f, c);
    CHECK(z.filter.key_offset == 12.0);
    z = pun::ui::set_shape_choice(z, ShapeCtl::cutoff_mode, 1, c);
    CHECK(at(pun::ui::shape_ctl_states(z, {}, c), ShapeCtl::cutoff).value == 12.0f);
    z = pun::ui::set_shape_choice(z, ShapeCtl::cutoff_mode, 0, c);
    CHECK(z.filter.cutoff_hz == Approx(2000.0));

    // The ranges: HZ's as before, KEY's -48..+48 read "+12 ST", 0 in the centre.
    const auto hz = pun::ui::shape_cutoff_value_spec(false);
    CHECK(hz.min == 20.0f);
    CHECK(hz.max == 20000.0f);
    const auto key = pun::ui::shape_cutoff_value_spec(true);
    CHECK(key.min == -48.0f);
    CHECK(key.max == 48.0f);
    CHECK(key.def == 0.0f);
    CHECK(pun::ui::format_value(key, 12.0f) == "+12 ST");
    CHECK(pun::ui::to_normal(key, 0.0f) == Approx(0.5f));

    // A modulation on Cutoff reads in semitones in KEY (the readout's kind).
    const auto a = pun::engine::sound_address(0, pun::engine::SoundParam::cutoff);
    CHECK(pun::ui::mod_target_value_text(a, pun::engine::sound_cutoff_key_kind, 0.625f, nullptr) == "+12 ST");
}

TEST_CASE("filter KEY in SHAPE: the switch sits before Cutoff, square, learnable; the pages are as before",
          "[ui][shape][filter-key]")
{
    CHECK(pun::ui::shape_action_name(ShapeCtl::cutoff_mode) == "shape_cutoff_mode");
    const auto parsed = pun::ui::parse_shape_action("shape_cutoff_mode");
    REQUIRE(parsed);
    CHECK(parsed->ctl == ShapeCtl::cutoff_mode);
    CHECK_FALSE(pun::ui::is_shape_value_action("shape_cutoff_mode")); // a press steps it
    // In the filter's panel, last: Filter, Cutoff, Reso and Env stay on knobs 1-4.
    CHECK(pun::ui::shape_group_controls(pun::ui::ShapeGroup::filter, pun::ui::EnvView::amp, {}) ==
          std::vector<ShapeCtl>{ShapeCtl::filter_type, ShapeCtl::cutoff, ShapeCtl::reso, ShapeCtl::filter_env,
                                ShapeCtl::cutoff_mode});

    for (const auto& [w, h, b, pages] : {std::tuple{960, 372, false, 3}, std::tuple{1440, 652, true, 1}}) {
        CAPTURE(w, b);
        const auto area = pun::ui::Rect{0, 0, w, h};
        const auto l0 = pun::ui::layout_shape_controls(area, 0);
        CHECK(l0.pages == pages);
        bool found = false;
        for (int p = 0; p < l0.pages; ++p) {
            const auto l = pun::ui::layout_shape_controls(area, p);
            const auto r = [&](ShapeCtl c) { return l.rects[static_cast<std::size_t>(c)]; };
            if (!l.shown[static_cast<std::size_t>(ShapeCtl::cutoff_mode)]) {
                continue;
            }
            found = true;
            const auto sw = r(ShapeCtl::cutoff_mode);
            CHECK(sw.w >= sw.h - pun::ui::shape_ctl::label_h); // never narrower than its 44 px target is tall
            CHECK(sw.w == pun::ui::shape::grid_col - 6); // ADR 0466: a TRACK cell
            CHECK(sw.y == r(ShapeCtl::cutoff).y);
            CHECK(sw.x == r(ShapeCtl::filter_type).right() + pun::ui::shape_ctl::item_gap);
            CHECK(r(ShapeCtl::cutoff).x == sw.right() + pun::ui::shape_ctl::item_gap);
            CHECK(r(ShapeCtl::filter_env).right() <= area.right());
        }
        CHECK(found);
    }
}
