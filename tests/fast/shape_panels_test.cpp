// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SHAPE's groups as panels for the knobs (issue #237, ADR 0275), the plain
// part: each group's continuous controls in reading order for a sample (AMP,
// FILTER, FM), an oscillator (A or B), a keymap, SLICES and WARP; the panels
// from a layout (an area per row round the group's controls, gaps and
// choices included, none overlapping; the K tags' rects; a group on the
// other page listed with no area; a covered control has no rect); a wave's
// handles (S, E, the loop's while on; none for an oscillator or a keymap).

#include <pun/engine/project_snapshot.hpp>
#include <pun/ui/panel_knobs.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using pun::engine::Sample;
using pun::engine::SamplerZone;
using pun::engine::SoundSlot;
using pun::ui::EnvView;
using pun::ui::KnobPanel;
using pun::ui::Rect;
using pun::ui::ShapeCtl;
using pun::ui::ShapeGroup;
using pun::ui::ShapeSoundView;

namespace {

std::vector<std::string> names(ShapeGroup g, EnvView env, ShapeSoundView sound)
{
    std::vector<std::string> out;
    for (const auto c : pun::ui::shape_group_controls(g, env, sound)) {
        out.push_back(pun::ui::shape_action_name(c));
    }
    return out;
}

using Names = std::vector<std::string>;

bool inside(const Rect& outer, const Rect& r)
{
    return r.x >= outer.x && r.y >= outer.y && r.right() <= outer.right() && r.bottom() <= outer.bottom();
}

bool overlap(const Rect& a, const Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

std::array<bool, pun::ui::shape_ctl_count> visible_of(const pun::ui::ShapeControlsLayout& l)
{
    return l.shown;
}

} // namespace

TEST_CASE("shape panels: each group's continuous controls in reading order for a sample, AMP, FILTER and FM",
          "[ui][panel_knobs][shape]")
{
    const ShapeSoundView sample{};
    CHECK(names(ShapeGroup::pitch, EnvView::amp, sample) == Names{"shape_time", "shape_root_fine"});
    CHECK(names(ShapeGroup::loop, EnvView::amp, sample) == Names{"shape_crossfade"});
    CHECK(names(ShapeGroup::env, EnvView::amp, sample) ==
          Names{"shape_attack", "shape_decay", "shape_sustain", "shape_release"});
    CHECK(names(ShapeGroup::env, EnvView::filter, sample) ==
          Names{"shape_filter_attack", "shape_filter_decay", "shape_filter_sustain", "shape_filter_release",
                "shape_filter_vel"});
    CHECK(names(ShapeGroup::env, EnvView::fm, sample) ==
          Names{"shape_fm_attack", "shape_fm_decay", "shape_fm_sustain", "shape_fm_release", "shape_fm_vel"});
    CHECK(names(ShapeGroup::warp, EnvView::amp, sample).empty()); // the strip isn't on
    CHECK(names(ShapeGroup::tape, EnvView::amp, sample) == Names{"shape_tape_length", "shape_tape_rewind"});
    CHECK(names(ShapeGroup::filter, EnvView::amp, sample) == Names{"shape_cutoff", "shape_reso", "shape_filter_env"});
    CHECK(names(ShapeGroup::fm, EnvView::amp, sample) ==
          Names{"shape_fm_ratio", "shape_fm_fine", "shape_fm_amount", "shape_fm_feedback"});
    CHECK(names(ShapeGroup::ab, EnvView::amp, sample) == Names{"shape_balance", "shape_b_offset"});
    // The rest of the controls are value actions too (the knobs set them).
    for (std::size_t g = 0; g < pun::ui::shape_group_count; ++g) {
        for (const auto& n : names(static_cast<ShapeGroup>(g), EnvView::fm, sample)) {
            CHECK(pun::ui::is_shape_value_action(n));
        }
    }
    CHECK(pun::ui::shape_group_id(ShapeGroup::env) == "shape_env");
    CHECK(pun::ui::shape_group_id(ShapeGroup::fm) == "shape_fm");
    CHECK_FALSE(pun::ui::shape_section_group(pun::ui::CtlSection::new_a));
    CHECK_FALSE(pun::ui::shape_section_group(pun::ui::CtlSection::tempo));
}

TEST_CASE("shape panels: an oscillator, a keymap, SLICES and WARP keep the groups right", "[ui][panel_knobs][shape]")
{
    ShapeSoundView osc{};
    osc.osc = true;
    CHECK(names(ShapeGroup::pitch, EnvView::amp, osc) == Names{"shape_a_oct", "shape_a_cents"});
    CHECK(names(ShapeGroup::loop, EnvView::amp, osc).empty()); // FREE and the direction: no knobs
    CHECK(names(ShapeGroup::fm, EnvView::amp, osc).size() == 4);
    osc.target = SoundSlot::b;
    CHECK(names(ShapeGroup::pitch, EnvView::amp, osc) == Names{"shape_b_oct", "shape_b_cents"});

    ShapeSoundView keymap{};
    keymap.keymap = true;
    CHECK(names(ShapeGroup::pitch, EnvView::amp, keymap).empty()); // TIME and ROOT hidden
    CHECK(names(ShapeGroup::loop, EnvView::amp, keymap).empty());
    CHECK(names(ShapeGroup::env, EnvView::filter, keymap).size() == 5);
    CHECK(names(ShapeGroup::filter, EnvView::amp, keymap).size() == 3);
    CHECK(names(ShapeGroup::fm, EnvView::amp, keymap).size() == 4);
    CHECK(names(ShapeGroup::tape, EnvView::amp, keymap).size() == 2);
    CHECK(names(ShapeGroup::ab, EnvView::amp, keymap).size() == 2);

    ShapeSoundView slices{};
    slices.slices = true;
    CHECK(names(ShapeGroup::pitch, EnvView::amp, slices) == Names{"shape_time", "shape_slice_sens"});
    CHECK(names(ShapeGroup::loop, EnvView::amp, slices).empty()); // CHOKE and ONE-SHOT
    slices.slice_mode = pun::engine::SliceMode::equal;
    CHECK(names(ShapeGroup::pitch, EnvView::amp, slices) == Names{"shape_time"});

    ShapeSoundView warp{};
    warp.bars = true;
    warp.warp = true;
    CHECK(names(ShapeGroup::warp, EnvView::amp, warp).empty());
    warp.warp_edit = true;
    CHECK(names(ShapeGroup::warp, EnvView::amp, warp) == Names{"shape_warp_sens"});
}

TEST_CASE("shape panels: an area per row round each group, none overlapping; tags on the controls; other pages",
          "[ui][panel_knobs][shape]")
{
    // 1920's SHAPE (three rows on one page) and 1280's (two pages of two).
    for (const int w : {1440, 960}) {
        INFO("width " << w);
        const auto shape = pun::ui::layout_shape(w, w == 960 ? 372 : 520, false);
        for (int page = 0; page < 2; ++page) {
            const auto l = pun::ui::layout_shape_controls(shape.controls, page, EnvView::fm);
            const auto panels = pun::ui::shape_knob_panels(l, visible_of(l), EnvView::fm, {});
            REQUIRE(panels.size() == 7); // pitch, loop, env, tape, filter, fm, A/B (no WARP strip)
            for (const auto& p : panels) {
                INFO(p.id);
                CHECK(p.follows_track);
                REQUIRE(p.controls.size() >= 1);
                if (p.areas.empty()) {
                    CHECK(p.control_rects.empty()); // on the other page
                    continue;
                }
                REQUIRE(p.control_rects.size() == p.controls.size());
                for (std::size_t c = 0; c < p.controls.size(); ++c) {
                    const auto a = pun::ui::parse_shape_action(p.controls[c]);
                    REQUIRE(a);
                    REQUIRE(a->ctl);
                    CHECK(p.control_rects[c] == l.rects[static_cast<std::size_t>(*a->ctl)]);
                    bool in = false;
                    for (const auto& area : p.areas) {
                        in = in || inside(area, p.control_rects[c]);
                    }
                    CHECK(in);
                    // A tap on the control focuses its panel.
                    const auto& r = p.control_rects[c];
                    const auto* hit = pun::ui::panel_at(panels, r.x + r.w / 2, r.y + 2); // its label
                    REQUIRE(hit != nullptr);
                    CHECK(hit->id == p.id);
                }
                for (const auto& q : panels) {
                    if (q.id == p.id) {
                        continue;
                    }
                    for (const auto& a : p.areas) {
                        for (const auto& b : q.areas) {
                            CHECK_FALSE(overlap(a, b));
                        }
                    }
                }
            }
            if (w == 960) {
                // TIME / ROOT and the envelope on page 1, FM on page 2.
                const auto* pitch = pun::ui::panel_by_id(panels, "shape_pitch");
                const auto* fm = pun::ui::panel_by_id(panels, "shape_fm");
                REQUIRE(pitch != nullptr);
                REQUIRE(fm != nullptr);
                CHECK(pitch->areas.empty() == (page == 1));
                CHECK(fm->areas.empty() == (page == 0));
                CHECK(fm->controls.size() == 4); // listed on either page: the knobs still drive it
            }
        }
    }

    // The pitch group's area spans TIME and ROOT (a choice, the gap between
    // the sections, ROOT's taps): a tap on the Sound choice focuses it.
    const auto shape = pun::ui::layout_shape(1440, 520, false);
    const auto l = pun::ui::layout_shape_controls(shape.controls, 0);
    auto visible = visible_of(l);
    auto panels = pun::ui::shape_knob_panels(l, visible, EnvView::amp, {});
    const auto& sound = l.rects[static_cast<std::size_t>(ShapeCtl::sound)];
    const auto& set_root = l.rects[static_cast<std::size_t>(ShapeCtl::set_root)];
    REQUIRE(sound.y == set_root.y);
    const auto* pitch = pun::ui::panel_by_id(panels, "shape_pitch");
    REQUIRE(pitch != nullptr);
    REQUIRE(pitch->areas.size() == 1);
    CHECK(pitch->areas[0] == Rect{sound.x - 3, sound.y - 3, set_root.right() - sound.x + 6, sound.h + 6});
    CHECK(pun::ui::panel_at(panels, set_root.right() + 1, set_root.y + 20)->id == "shape_pitch"); // in the gap
    // The filter group from its type choice to Env.
    const auto& type = l.rects[static_cast<std::size_t>(ShapeCtl::filter_type)];
    CHECK(pun::ui::panel_at(panels, type.x + 5, type.y + 30)->id == "shape_filter");
    // TEMPO and the new A are no group.
    const auto& rec = l.rects[static_cast<std::size_t>(ShapeCtl::rec_into_a)];
    CHECK(pun::ui::panel_at(panels, rec.x + rec.w / 2, rec.y + 30) == nullptr);

    // A control covered (the tempo strip) keeps its place in the list, with no rect.
    visible[static_cast<std::size_t>(ShapeCtl::root_fine)] = false;
    panels = pun::ui::shape_knob_panels(l, visible, EnvView::amp, {});
    pitch = pun::ui::panel_by_id(panels, "shape_pitch");
    REQUIRE(pitch != nullptr);
    CHECK(pitch->controls == Names{"shape_time", "shape_root_fine"});
    CHECK(pitch->control_rects[1].empty());
    CHECK(pun::ui::knob_tag_rect(pitch->control_rects[1], 2).empty());
}

TEST_CASE("shape panels: a wave's handles, S and E, the loop's while it is on; none for an oscillator or a keymap",
          "[ui][panel_knobs][shape]")
{
    SamplerZone z;
    z.source = Sample::make_mono(48000.0, std::vector<float>(48000, 0.25f));
    z.sample = z.source;
    auto a = pun::ui::shape_sound(z, SoundSlot::a);
    CHECK(pun::ui::shape_wave_knob_controls(a, SoundSlot::a) == Names{"shape_a_start", "shape_a_end"});
    a.loop_on = true;
    CHECK(pun::ui::shape_wave_knob_controls(a, SoundSlot::a) ==
          Names{"shape_a_start", "shape_a_end", "shape_a_loop_start", "shape_a_loop_end"});
    CHECK(pun::ui::shape_wave_knob_controls(a, SoundSlot::b).front() == "shape_b_start");
    for (const auto& n : pun::ui::shape_wave_knob_controls(a, SoundSlot::a)) {
        CHECK(pun::ui::is_shape_value_action(n));
    }
    CHECK(pun::ui::shape_wave_knob_controls(pun::ui::shape_sound(z, SoundSlot::b), SoundSlot::b).empty()); // no B
    CHECK(pun::ui::shape_wave_panel_id(SoundSlot::a) == "shape_wave_a");
    CHECK(pun::ui::shape_wave_panel_id(SoundSlot::b) == "shape_wave_b");

    SamplerZone osc;
    osc.osc.wave = pun::engine::OscWave::saw;
    CHECK(pun::ui::shape_wave_knob_controls(pun::ui::shape_sound(osc, SoundSlot::a), SoundSlot::a).empty());
}
