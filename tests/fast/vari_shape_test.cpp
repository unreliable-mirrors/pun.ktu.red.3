// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// VARI in SHAPE (issue #297, ADR 0340, 0342), the plain part: its range,
// readout, centre and reset; shown and available for a sample, SLICES, a
// keymap and an oscillator, A or B; a CC's middle; the TIME readouts stay
// the stored base; its place at 1280 and 1920 (44 px targets, 1280's first
// row full); the PITCH panel, MIDI learn and the mapping list; the
// modulators' target list.

#include <pun/engine/keymap.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/ui/controls.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/mod_brackets.hpp>
#include <pun/ui/mod_targets.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/slice_edit.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using Catch::Approx;
using pun::engine::SamplerZone;
using pun::engine::SoundSlot;
using pun::ui::EnvView;
using pun::ui::ShapeCtl;
using pun::ui::ShapeSoundView;

namespace {

std::size_t idx(ShapeCtl c)
{
    return static_cast<std::size_t>(c);
}

bool overlaps(const pun::ui::Rect& a, const pun::ui::Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

SamplerZone sample_zone()
{
    SamplerZone z;
    z.source = pun::engine::Sample::make_mono(48000.0, std::vector<float>(48000, 0.3f));
    z.sample = z.source;
    return z;
}

SamplerZone keymap_zone()
{
    std::vector<pun::engine::KeymapZone> zones(1);
    zones[0].sample = pun::engine::Sample::make_mono(48000.0, std::vector<float>(4800, 0.3f));
    zones[0].key_lo = 36;
    zones[0].key_hi = 72;
    zones[0].root_key = 60;
    SamplerZone z;
    z.keymap = pun::engine::Keymap::make(std::move(zones));
    return z;
}

} // namespace

TEST_CASE("vari shape: x0.25 to x4 with x1 in the centre, the readout and the reset", "[ui][shape][vari]")
{
    const auto spec = pun::ui::shape_ctl_value_spec(ShapeCtl::vari);
    CHECK(pun::ui::shape_ctl_spec(ShapeCtl::vari).label == "Vari");
    CHECK(pun::ui::shape_ctl_spec(ShapeCtl::vari).kind == pun::ui::CtlKind::tile);
    CHECK(spec.min == 0.25f);
    CHECK(spec.max == 4.0f);
    CHECK(spec.def == 1.0f); // a double tap
    CHECK(pun::ui::to_normal(spec, 1.0f) == Approx(0.5f));
    CHECK(pun::ui::from_normal(spec, 0.25f) == Approx(0.5f)); // an octave a quarter
    CHECK(pun::ui::from_normal(spec, 0.75f) == Approx(2.0f));
    // The fill grows from x1, as Pan's from its centre.
    CHECK(pun::ui::is_bipolar(spec));
    CHECK(pun::ui::fill_origin(spec) == Approx(0.5f));
    // The x as SPEED writes it; one width.
    CHECK(pun::ui::format_value(spec, 1.0f) == "1.00X");
    CHECK(pun::ui::format_value(spec, 0.25f) == "0.25X");
    CHECK(pun::ui::format_value(spec, 4.0f) == "4.00X");
    CHECK_FALSE(pun::ui::shape_ctl_value_text(ShapeCtl::vari, 1.0f));

    // A reset through the curve is x1 exactly (the engine's bit-exact case).
    CHECK(pun::ui::shape_vari(pun::ui::from_normal(spec, pun::ui::to_normal(spec, spec.def))) == 1.0f);
    CHECK(pun::ui::shape_vari(std::nextafter(1.0f, 2.0f)) == 1.0f);
    CHECK(pun::ui::shape_vari(1.001f) == 1.001f); // under 2 cents: kept
    CHECK(pun::ui::shape_vari(9.0f) == 4.0f);
    CHECK(pun::ui::shape_vari(0.0f) == 0.25f);
    CHECK(pun::ui::shape_vari(std::numeric_limits<float>::quiet_NaN()) == 1.0f);

    // A 7-bit CC: both its middle steps are x1; the ends and the rest the curve's.
    CHECK(pun::ui::shape_vari_of_cc(63.0f / 127.0f) == 1.0f);
    CHECK(pun::ui::shape_vari_of_cc(64.0f / 127.0f) == 1.0f);
    CHECK(pun::ui::shape_vari_of_cc(0.5f) == 1.0f);
    CHECK(pun::ui::shape_vari_of_cc(0.0f) == Approx(0.25f));
    CHECK(pun::ui::shape_vari_of_cc(1.0f) == Approx(4.0f));
    CHECK(pun::ui::shape_vari_of_cc(62.0f / 127.0f) < 0.98f);
    CHECK(pun::ui::shape_vari_of_cc(65.0f / 127.0f) > 1.02f);
    // Only those two: a panel knob's fine steps off x1 are not swallowed.
    CHECK(pun::ui::shape_vari_of_cc(0.5f + 1.0f / 1024.0f) > 1.0f);
}

TEST_CASE("vari shape: a sample, SLICES, a keymap and an oscillator all have it, on A and B", "[ui][shape][vari]")
{
    const auto slices = pun::ui::with_play(sample_zone(), SoundSlot::a, pun::engine::PlayMode::slices);
    auto ab = sample_zone();
    ab.b.osc.wave = pun::engine::OscWave::saw;
    auto osc = pun::ui::with_osc(sample_zone(), SoundSlot::a);
    for (const auto& z : {sample_zone(), slices, keymap_zone(), osc, ab}) {
        for (const auto slot : {SoundSlot::a, SoundSlot::b}) {
            const auto view = pun::ui::shape_sound_view(z, slot);
            for (const auto env : {EnvView::amp, EnvView::filter, EnvView::fm, EnvView::pitch}) {
                CHECK(pun::ui::shape_ctl_in_view(ShapeCtl::vari, env, view));
            }
            pun::ui::ShapeCtlContext c;
            c.target = slot;
            c.vari = 0.5f;
            const auto s = pun::ui::shape_ctl_states(z, {}, c)[idx(ShapeCtl::vari)];
            CHECK(s.value == 0.5f);
            CHECK(s.reason.empty());
            CHECK_FALSE(s.dim);
        }
    }
    // The TIME readouts and the speed stay the stored base.
    auto z = sample_zone();
    pun::ui::ShapeCtlContext c;
    const auto at_1 = pun::ui::shape_ctl_states(z, {}, c);
    c.vari = 2.0f;
    const auto at_2 = pun::ui::shape_ctl_states(z, {}, c);
    CHECK(at_2[idx(ShapeCtl::time_readout)] == at_1[idx(ShapeCtl::time_readout)]);
    CHECK(at_2[idx(ShapeCtl::time_value)] == at_1[idx(ShapeCtl::time_value)]);
}

TEST_CASE("vari shape: in TRACK after FM at 1280 and 1920, the same cell for every sound, every target 44 px", "[ui][shape][vari]")
{
    using namespace pun::ui;
    ShapeSoundView sample{};
    sample.stereo = true;
    ShapeSoundView slices{};
    slices.slices = true;
    ShapeSoundView osc{};
    osc.osc = true;
    ShapeSoundView keymap{};
    keymap.keymap = true;
    for (const auto& [w, h] : {std::pair{960, 372}, std::pair{1440, 652}}) {
        const auto area = pun::ui::Rect{0, 0, w, h};
        Rect place;
        for (const auto& view : {sample, slices, osc, keymap}) {
            INFO("width " << w << " slices " << view.slices << " osc " << view.osc << " keymap " << view.keymap);
            // Issue #444 (ADR 0466): TRACK's second row, after FM (TRACK's page at 1280).
            const auto l = layout_shape_controls(area, w == 960 ? 2 : 0, EnvView::amp, view);
            CHECK(l.pages == (w == 960 ? 3 : 1));
            CHECK(l.rows == 3);
            REQUIRE(l.shown[idx(ShapeCtl::vari)]);
            const auto r = l.rects[idx(ShapeCtl::vari)];
            CHECK((place.empty() || place == r)); // the same place for every sound
            place = r;
            const auto fm = l.rects[idx(ShapeCtl::fm_feedback)];
            CHECK(r.y == fm.y);
            CHECK(r.x > fm.right());
            CHECK(r == grid_cell(l.shape, l.shape.track.empty() ? l.shape.source : l.shape.track, 5, 1));
            for (std::size_t i = 0; i < shape_ctl_count; ++i) {
                if (!l.shown[i]) {
                    continue;
                }
                INFO(shape_ctl_spec(static_cast<ShapeCtl>(i)).name);
                CHECK(l.rects[i].w >= min_target_px);
                CHECK(shape_ctl_key(l, static_cast<ShapeCtl>(i)).h >= min_target_px);
                CHECK(l.rects[i].right() <= area.right());
                if (l.pages > 1) {
                    CHECK_FALSE(overlaps(l.rects[i], l.page_button));
                }
                if (i != idx(ShapeCtl::vari)) {
                    CHECK_FALSE(overlaps(l.rects[i], r));
                }
            }
        }
    }
}

TEST_CASE("vari shape: learned as a value action; in the mapping list", "[ui][shape][vari]")
{
    const auto a = pun::ui::parse_shape_action("shape_vari");
    REQUIRE(a);
    CHECK(a->ctl == ShapeCtl::vari);
    CHECK(pun::ui::is_shape_value_action("shape_vari"));
    const auto words = pun::ui::app_action_words("shape_vari");
    CHECK(words.known);
    CHECK(words.text.find("SHAPE") != std::string::npos);
    CHECK(words.text.find("VARI") != std::string::npos);
    CHECK(pun::ui::shape_knob_kind(ShapeCtl::vari) == pun::ui::KnobControlKind{});
}

TEST_CASE("vari shape: the target list names it and reads in X; its brackets sit on the tile's scale",
          "[ui][shape][vari][modulators]")
{
    const auto t = pun::engine::sound_address(2, pun::engine::SoundParam::vari);
    CHECK(pun::ui::mod_target_name(t, 0, false) == "T03 VARI");
    CHECK(pun::ui::mod_target_value_text(t, 0, 0.5f) == "1.00X");
    CHECK(pun::ui::mod_target_value_text(t, 0, 0.0f) == "0.25X");
    CHECK(pun::ui::mod_target_value_text(t, 0, 1.0f) == "4.00X");
    CHECK(pun::ui::mod_offset_unit_text(t, 0, 0.5f, 0.25f) == "+1.00X");
    CHECK(pun::ui::mod_offset_unit_text(t, 0, 0.5f, -0.25f) == "-0.50X");

    const auto spec = pun::ui::shape_ctl_value_spec(ShapeCtl::vari);
    const auto map = pun::ui::mod_normal_map(t, 0, spec);
    CHECK(map == pun::ui::ModNormalMap::units);
    for (const float n : {0.0f, 0.3f, 0.5f, 0.9f, 1.0f}) {
        CHECK(pun::ui::mod_control_normal(t, 0, spec, map, n) == Approx(n).margin(1e-5));
    }
}
