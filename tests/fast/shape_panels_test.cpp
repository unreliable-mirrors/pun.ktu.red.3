// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SHAPE's groups as panels for the knobs (issue #237, ADR 0275), the plain
// part: each group's controls (issue #241, ADR 0279: its choices and ON
// squares too, with their kinds; buttons left off) in reading order for a
// sample (AMP, FILTER, FM), an oscillator (A or B), a keymap, SLICES and
// WARP; a choice that changes its group's list keeps its knob; the panels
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

TEST_CASE("shape panels: each group's controls, choices and switches in reading order for a sample, AMP, FILTER "
          "and FM",
          "[ui][panel_knobs][shape]")
{
    // Issue #241 (ADR 0279): the choices and the ON squares join the tiles.
    const ShapeSoundView sample{};
    CHECK(names(ShapeGroup::pitch, EnvView::amp, sample) ==
          Names{"shape_play", "shape_time_mode", "shape_time", "shape_root_fine"}); // issue #444: Sound in A/B, VARI in FM
    CHECK(names(ShapeGroup::loop, EnvView::amp, sample) == Names{"shape_direction", "shape_loop", "shape_crossfade"});
    CHECK(names(ShapeGroup::env, EnvView::amp, sample) ==
          Names{"shape_envelope", "shape_attack", "shape_decay", "shape_sustain", "shape_release"});
    CHECK(names(ShapeGroup::env, EnvView::filter, sample) ==
          Names{"shape_envelope", "shape_filter_attack", "shape_filter_decay", "shape_filter_sustain",
                "shape_filter_release", "shape_filter_vel"});
    CHECK(names(ShapeGroup::env, EnvView::fm, sample) ==
          Names{"shape_envelope", "shape_fm_attack", "shape_fm_decay", "shape_fm_sustain", "shape_fm_release",
                "shape_fm_vel"});
    // Issue #358 (ADR 0378): PITCH K1, P.DECAY K2, then the switch.
    CHECK(names(ShapeGroup::env, EnvView::pitch, sample) ==
          Names{"shape_pitch_env", "shape_pitch_decay", "shape_envelope"});
    CHECK(names(ShapeGroup::warp, EnvView::amp, sample).empty()); // WARP opens a strip: a button
    CHECK(names(ShapeGroup::tape, EnvView::amp, sample) ==
          Names{"shape_tape", "shape_tape_length", "shape_tape_rewind", "shape_tape_mode"});
    CHECK(names(ShapeGroup::filter, EnvView::amp, sample) ==
          Names{"shape_filter", "shape_cutoff", "shape_reso", "shape_filter_env", "shape_cutoff_mode"}); // issue #440: HZ / KEY last
    CHECK(names(ShapeGroup::fm, EnvView::amp, sample) ==
          Names{"shape_fm_ratio", "shape_fm_fine", "shape_fm_amount", "shape_fm_feedback", "shape_vari"});
    // Issue #444 (ADR 0466): A/B in its places' order: Sound, B Offset, the balance.
    CHECK(names(ShapeGroup::ab, EnvView::amp, sample) == Names{"shape_sound", "shape_b_offset", "shape_balance"});
    // The continuous ones are value actions (the knobs set them); the rest
    // are choices and switches, stepped; no button is listed.
    for (std::size_t g = 0; g < pun::ui::shape_group_count; ++g) {
        for (const auto c : pun::ui::shape_group_controls(static_cast<ShapeGroup>(g), EnvView::fm, sample)) {
            const auto kind = pun::ui::shape_knob_kind(c);
            REQUIRE(kind);
            CHECK(kind->stepped() != pun::ui::is_shape_value_action(pun::ui::shape_action_name(c)));
        }
    }
    using pun::ui::KnobControlKind;
    CHECK(pun::ui::shape_knob_kind(ShapeCtl::envelope) == KnobControlKind::choice(4));
    CHECK(pun::ui::shape_knob_kind(ShapeCtl::sound) == KnobControlKind::choice(2));
    CHECK(pun::ui::shape_knob_kind(ShapeCtl::filter_type) == KnobControlKind::choice(4));
    CHECK(pun::ui::shape_knob_kind(ShapeCtl::tape_mode) == KnobControlKind::choice(2)); // RESTART / RESUME
    CHECK(pun::ui::shape_knob_kind(ShapeCtl::osc_wave) == KnobControlKind::choice(5));
    CHECK(pun::ui::shape_knob_kind(ShapeCtl::slice_parts) == KnobControlKind::choice(4));
    CHECK(pun::ui::shape_knob_kind(ShapeCtl::loop_on) == KnobControlKind::toggle());
    CHECK(pun::ui::shape_knob_kind(ShapeCtl::tape_on) == KnobControlKind::toggle());
    CHECK(pun::ui::shape_knob_kind(ShapeCtl::cutoff) == KnobControlKind{});
    // Buttons and readouts stay off: they act, or open a strip or a picker.
    for (const auto c : {ShapeCtl::root_down, ShapeCtl::set_root, ShapeCtl::tempo, ShapeCtl::keep_pitch,
                         ShapeCtl::warp, ShapeCtl::warp_auto, ShapeCtl::slice_run, ShapeCtl::load_into_a,
                         ShapeCtl::sounds, ShapeCtl::rec_into_b, ShapeCtl::time_readout, ShapeCtl::tape_left}) {
        CHECK_FALSE(pun::ui::shape_knob_kind(c));
    }
    CHECK(pun::ui::shape_group_id(ShapeGroup::env) == "shape_env");
    CHECK(pun::ui::shape_group_id(ShapeGroup::fm) == "shape_fm");
    CHECK_FALSE(pun::ui::shape_section_group(pun::ui::CtlSection::new_a));
    CHECK_FALSE(pun::ui::shape_section_group(pun::ui::CtlSection::tempo));
}

TEST_CASE("shape panels: an oscillator, a keymap, SLICES and WARP keep the groups right", "[ui][panel_knobs][shape]")
{
    // Issue #241: an oscillator's Wave and FREE (issue #444: no direction).
    ShapeSoundView osc{};
    osc.osc = true;
    CHECK(names(ShapeGroup::pitch, EnvView::amp, osc) ==
          Names{"shape_osc_wave", "shape_a_oct", "shape_a_cents"});
    CHECK(names(ShapeGroup::loop, EnvView::amp, osc) == Names{"shape_osc_free"}); // issue #444: no DIRECTION
    CHECK(names(ShapeGroup::fm, EnvView::amp, osc).size() == 5);
    osc.target = SoundSlot::b;
    CHECK(names(ShapeGroup::pitch, EnvView::amp, osc) ==
          Names{"shape_osc_wave", "shape_b_oct", "shape_b_cents"});

    // A keymap: TIME, ROOT and the loop hidden; Sound, Vari (issue #297) and the direction stay.
    ShapeSoundView keymap{};
    keymap.keymap = true;
    CHECK(names(ShapeGroup::pitch, EnvView::amp, keymap).empty()); // issue #444: Sound in A/B, VARI in FM
    CHECK(names(ShapeGroup::loop, EnvView::amp, keymap) == Names{"shape_direction"});
    CHECK(names(ShapeGroup::env, EnvView::filter, keymap).size() == 6);
    CHECK(names(ShapeGroup::filter, EnvView::amp, keymap).size() == 5); // issue #440: HZ / KEY
    CHECK(names(ShapeGroup::fm, EnvView::amp, keymap).size() == 5);
    CHECK(names(ShapeGroup::tape, EnvView::amp, keymap).empty()); // issue #444: no tape for a keymap
    CHECK(names(ShapeGroup::ab, EnvView::amp, keymap).size() == 3);

    // SLICES: MODE (in ROOT's - and +) and SENS / PARTS / GRID (in Fine's);
    // CHOKE and ONE-SHOT in the loop's places. SLICE, UNDO and TO CLIP are
    // buttons.
    ShapeSoundView slices{};
    slices.slices = true;
    CHECK(names(ShapeGroup::pitch, EnvView::amp, slices) ==
          Names{"shape_play", "shape_time_mode", "shape_time", "shape_slice_mode", "shape_slice_sens"});
    CHECK(names(ShapeGroup::loop, EnvView::amp, slices) == Names{"shape_direction", "shape_choke", "shape_one_shot"});
    slices.slice_mode = pun::engine::SliceMode::equal;
    CHECK(names(ShapeGroup::pitch, EnvView::amp, slices) ==
          Names{"shape_play", "shape_time_mode", "shape_time", "shape_slice_mode", "shape_slice_parts"});
    slices.slice_mode = pun::engine::SliceMode::grid;
    CHECK(names(ShapeGroup::pitch, EnvView::amp, slices).back() == "shape_slice_grid");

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
    // 1920's SHAPE at 520 (one lane, three rows on one page) and 1280's (three pages).
    for (const int w : {1440, 960}) {
        INFO("width " << w);
        const auto area = pun::ui::Rect{0, 0, w, w == 960 ? 372 : 520};
        for (int page = 0; page < 3; ++page) {
            const auto l = pun::ui::layout_shape_controls(area, page, EnvView::fm);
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
                REQUIRE(p.kinds.size() == p.controls.size());
                for (std::size_t c = 0; c < p.controls.size(); ++c) {
                    const auto a = pun::ui::parse_shape_action(p.controls[c]);
                    REQUIRE(a);
                    REQUIRE(a->ctl);
                    CHECK(p.control_rects[c] == l.rects[static_cast<std::size_t>(*a->ctl)]);
                    CHECK(p.kind_of(c) == pun::ui::shape_knob_kind(*a->ctl));
                    if (p.control_rects[c].empty()) {
                        continue; // not shown (B OFFSET without a B): its place in the list kept
                    }
                    // Issue #241: the K tag (K10 the widest of these) in the
                    // label row, clear of the lit option's text, the ON
                    // square and the value under it.
                    const auto tag = pun::ui::knob_tag_rect(p.control_rects[c], 10);
                    CHECK(tag.y == p.control_rects[c].y);
                    CHECK(tag.bottom() <= p.control_rects[c].y + pun::ui::shape_ctl::label_h);
                    bool in = false;
                    for (const auto& pa : p.areas) {
                        in = in || inside(pa, p.control_rects[c]);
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
                // ADR 0466: A·B on page 1, SOURCE (TIME / ROOT) on page 2,
                // TRACK (the envelope, FM) on page 3.
                const auto* ab = pun::ui::panel_by_id(panels, "shape_ab");
                const auto* pitch = pun::ui::panel_by_id(panels, "shape_pitch");
                const auto* fm = pun::ui::panel_by_id(panels, "shape_fm");
                REQUIRE(ab != nullptr);
                REQUIRE(pitch != nullptr);
                REQUIRE(fm != nullptr);
                CHECK_FALSE(ab->areas.empty()); // the balance beside every page
                CHECK(pitch->areas.empty() == (page != 1));
                CHECK(fm->areas.empty() == (page != 2));
                CHECK(fm->controls.size() == 5); // listed on every page: the knobs still drive it (VARI last)
            }
        }
    }

    // The pitch group's area spans PLAY, TIME and ROOT (SOURCE's first row:
    // a choice, the readout, ROOT's taps); the Sound choice is A/B's.
    const auto area = pun::ui::Rect{0, 0, 1440, 520};
    const auto l = pun::ui::layout_shape_controls(area, 0);
    auto visible = visible_of(l);
    auto panels = pun::ui::shape_knob_panels(l, visible, EnvView::amp, {});
    const auto& sound = l.rects[static_cast<std::size_t>(ShapeCtl::sound)];
    const auto& play = l.rects[static_cast<std::size_t>(ShapeCtl::play)];
    const auto& fine = l.rects[static_cast<std::size_t>(ShapeCtl::root_fine)];
    REQUIRE(play.y == fine.y);
    const auto* pitch = pun::ui::panel_by_id(panels, "shape_pitch");
    REQUIRE(pitch != nullptr);
    REQUIRE(pitch->areas.size() == 1);
    CHECK(pitch->areas[0].x == play.x - 3);
    CHECK(inside(pitch->areas[0], fine));
    CHECK(pun::ui::panel_at(panels, fine.x - 3, fine.y + 20)->id == "shape_pitch"); // in the gap before Fine
    CHECK(pun::ui::panel_at(panels, sound.x + sound.w / 2, sound.y + 30)->id == "shape_ab");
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
    CHECK(pitch->controls == Names{"shape_play", "shape_time_mode", "shape_time", "shape_root_fine"});
    CHECK(pitch->control_rects[3].empty());
    CHECK_FALSE(pitch->control_rects[0].empty());
    CHECK(pun::ui::knob_tag_rect(pitch->control_rects[3], 4).empty());
}

TEST_CASE("shape panels: a choice that changes its group's controls keeps its knob; the kinds follow the list",
          "[ui][panel_knobs][shape]")
{
    // Issue #241 (ADR 0279): the envelope switch is K1 in AMP, FILTER and FM;
    // the tiles after it are the view's (FILTER and FM add VEL, K6; PITCH:
    // the case above and pitch_env_shape_test.cpp). SLICES' MODE
    // keeps K6 while SENS (continuous) and PARTS (a choice of 4) take K7.
    const auto area = pun::ui::Rect{0, 0, 1440, 520};
    std::vector<KnobPanel> env_panels;
    for (const auto env : {EnvView::amp, EnvView::filter, EnvView::fm}) {
        const auto l = pun::ui::layout_shape_controls(area, 0, env);
        const auto panels = pun::ui::shape_knob_panels(l, visible_of(l), env, {});
        const auto* p = pun::ui::panel_by_id(panels, "shape_env");
        REQUIRE(p != nullptr);
        CHECK(p->controls.front() == "shape_envelope");
        CHECK(p->kind_of(0) == pun::ui::KnobControlKind::choice(4));
        CHECK(p->controls.size() == (env == EnvView::amp ? 5u : 6u));
        for (std::size_t c = 1; c < p->controls.size(); ++c) {
            CHECK(p->kind_of(c) == pun::ui::KnobControlKind{});
        }
        // The switch's place is the same in every view (its tag too).
        env_panels.push_back(*p);
    }
    CHECK(env_panels[0].control_rects[0] == env_panels[2].control_rects[0]);
    CHECK(env_panels[1].controls[5] == "shape_filter_vel");
    CHECK(env_panels[2].controls[5] == "shape_fm_vel");
    CHECK(env_panels[1].control_rects[5] == env_panels[2].control_rects[5]);

    ShapeSoundView slices{};
    slices.slices = true;
    const auto sens_l = pun::ui::layout_shape_controls(area, 0, EnvView::amp, slices);
    const auto sens = pun::ui::shape_knob_panels(sens_l, visible_of(sens_l), EnvView::amp, slices);
    slices.slice_mode = pun::engine::SliceMode::equal;
    const auto parts_l = pun::ui::layout_shape_controls(area, 0, EnvView::amp, slices);
    const auto parts = pun::ui::shape_knob_panels(parts_l, visible_of(parts_l), EnvView::amp, slices);
    const auto* a = pun::ui::panel_by_id(sens, "shape_pitch");
    const auto* b = pun::ui::panel_by_id(parts, "shape_pitch");
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    REQUIRE(a->controls.size() == 5);
    REQUIRE(b->controls.size() == 5);
    CHECK(a->controls[3] == "shape_slice_mode");
    CHECK(b->controls[3] == "shape_slice_mode");
    CHECK(a->kind_of(3) == b->kind_of(3));
    CHECK(a->kind_of(4) == pun::ui::KnobControlKind{});
    CHECK(b->kind_of(4) == pun::ui::KnobControlKind::choice(4));
    // MODE, then SENS / PARTS, on SLICES' own row (ADR 0466).
    CHECK(a->control_rects[3].x < a->control_rects[4].x);
    CHECK(a->control_rects[3].y > a->control_rects[2].y);
    // CHOKE and ONE-SHOT are switches in the loop's places.
    const auto* loop = pun::ui::panel_by_id(parts, "shape_loop");
    REQUIRE(loop != nullptr);
    CHECK(loop->controls == Names{"shape_direction", "shape_choke", "shape_one_shot"});
    CHECK(loop->kind_of(1) == pun::ui::KnobControlKind::toggle());
    CHECK(loop->kind_of(2) == pun::ui::KnobControlKind::toggle());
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
