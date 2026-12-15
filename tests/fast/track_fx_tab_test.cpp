// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The TRACK FX tab (issue #86), the plain part: the layout at 1280 / 1920 /
// 2560 and 64 / 220 / 400 (44 px targets, 256 px slots at most, nothing
// overlapping), each effect's controls (what they show, what they write),
// the slot's lines and its 8-segment meter, the live pictures, the channel
// end's knobs, the tab's modes and the edit strip's availability, MIDI
// learn's names and value actions, the meters, CLIP and the last 8 bars
// folded into the view state; and end to end with an engine: effects into
// fixed slots (holes stay), ON / Mix / parameters / BYPASS / move /
// duplicate / remove, COMP, Level, Pan, MUTE, CUE (the sends went, issue #221)
// through the view model, and a change made elsewhere seen by the poll.
// AUTOPAN (issue #215): its tiles, the picture and the live position
// against the engine's effect. DELAY and REVERB (issue #220): their 3 x 2
// tiles, readouts, heads, pictures, learn names and mod target units.
// EQ (issue #228): its tiles by band, readouts, the head, the response
// picture against EqEffect::response_db, learn, units.
// COMP (issue #257): its 3 x 2 with KEY, readouts and writes, the KEY list
// by the TRACKS row, the head with KEY and GR, the curve, learn, units.
// GATE (issue #336): its light and 3 x 2 in the order of use, the KEY with
// DRY first, the read-out in the view state, the picture, learn, units.
// CHOP (issue #338): its steps over its tiles, editing them, what they show.

#include <pun/engine/chop_effect.hpp>
#include <pun/engine/comp_effect.hpp>
#include <pun/engine/gate_effect.hpp>
#include <pun/engine/delay_effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/fx_chain.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/mod_targets.hpp>
#include <pun/ui/track_fx.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>
#include <pun/ui/view_state.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <vector>

using Catch::Approx;
using pun::engine::BitcrusherEffect;
using pun::engine::CompParam;
using pun::engine::DistortionEffect;
using pun::engine::EffectType;
using pun::engine::Event;
using pun::engine::FilterEffect;
using pun::engine::FxSlotStatus;
using pun::engine::MeterEvent;
using pun::engine::TremoloEffect;
using pun::ui::BottomHeight;
using pun::ui::EndCtl;
using pun::ui::Rect;
using pun::ui::TrackFxAction;
using pun::ui::TrackFxUi;

namespace {

bool overlaps(const Rect& a, const Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

bool inside(const Rect& inner, const Rect& outer)
{
    return inner.x >= outer.x && inner.y >= outer.y && inner.right() <= outer.right() && inner.bottom() <= outer.bottom();
}

FxSlotStatus slot(EffectType type, bool on = true)
{
    FxSlotStatus s;
    s.type = type;
    s.on = on;
    s.mix = 1.0f;
    s.params = pun::engine::default_effect_params(type);
    return s;
}

std::size_t ctl(EffectType type, std::string_view key)
{
    const auto i = pun::ui::track_fx_control_index(type, key);
    REQUIRE(i.has_value());
    return *i;
}

} // namespace

TEST_CASE("track fx: the tab fits 44 px targets at 1280, 1920 and 2560 and every height", "[ui][track_fx]")
{
    for (const int frame_w : {1280, 1920, 2560}) {
        const int w = frame_w - pun::ui::frame::switcher_width; // the bottom row's content
        for (const auto h : {BottomHeight::folded, BottomHeight::normal, BottomHeight::grown}) {
            INFO("width " << w << ", height " << static_cast<int>(h));
            const auto l = pun::ui::layout_track_fx(w, h);
            const Rect block{0, 0, w, static_cast<int>(h)};
            for (const auto& r : {l.chain, l.height_tile, l.comp_on, l.mute_solo, l.cue, l.meter}) {
                CHECK(inside(r, block));
                CHECK(r.w >= 10);
            }
            for (const auto& r : {l.chain, l.height_tile, l.comp_on, l.mute_solo, l.cue}) {
                CHECK(r.w >= 44);
                CHECK(r.h >= 44);
            }
            // Folded: all 8 heads in a row (issue #219); else page 1-4's 4
            // slots, at most 256 px, side by side before the channel end.
            const std::size_t on_row = h == BottomHeight::folded ? 8 : 4;
            for (std::size_t i = 0; i < 8; ++i) {
                INFO("slot " << i);
                CHECK(l.slots[i].empty() == (i >= on_row));
                if (i >= on_row) {
                    continue;
                }
                CHECK(l.slots[i].w >= (h == BottomHeight::folded ? 68 : 120));
                CHECK(l.slots[i].w <= 256);
                CHECK(inside(l.slots[i], block));
                CHECK_FALSE(overlaps(l.slots[i], l.end));
                CHECK_FALSE(overlaps(l.slots[i], l.chain));
                CHECK_FALSE(overlaps(l.slots[i], l.peek));
                if (i > 0) {
                    CHECK(l.slots[i].x > l.slots[i - 1].right());
                }
            }
            CHECK(inside(l.end, block));
            // The channel end's knobs and taps: 44 px, inside, apart.
            std::vector<Rect> parts{l.comp_on, l.mute_solo, l.cue};
            for (const auto& r : l.ctl) {
                if (!r.empty()) {
                    parts.push_back(r);
                }
            }
            if (h == BottomHeight::folded) {
                CHECK(l.ctl[static_cast<std::size_t>(EndCtl::level)].w >= 100); // a horizontal Level
                CHECK(l.ctl[static_cast<std::size_t>(EndCtl::comp_thresh)].empty());
                CHECK(l.peek.empty());
                CHECK(l.page_tile.empty());
            } else {
                parts.push_back(l.comp_auto);
                // The mix column (ADR 0248): a full-width Pan, MUTE/SOLO (ADR 0332)
                // and CUE stacked under it, in the room of three 48 px buttons.
                const Rect& pan = l.ctl[static_cast<std::size_t>(EndCtl::pan)];
                CHECK(pan.h == 44);
                for (const Rect* r : {&l.mute_solo, &l.cue}) {
                    CHECK(r->x == pan.x);
                    CHECK(r->w == pan.w);
                    CHECK(r->h == 75);
                }
                CHECK(l.mute_solo.y > pan.bottom());
                CHECK(l.cue.y > l.mute_solo.bottom());
                CHECK(l.cue.bottom() == pan.bottom() + 3 * (48 + 6)); // where CUE ended before
                if (!l.master.empty()) {
                    CHECK(l.master.y > l.cue.bottom());
                }
                parts.push_back(l.clip);
                for (const auto c : {EndCtl::comp_thresh, EndCtl::comp_ratio, EndCtl::comp_makeup, EndCtl::comp_attack,
                                     EndCtl::comp_release, EndCtl::level}) {
                    CHECK(l.ctl[static_cast<std::size_t>(c)].w >= 44);
                    CHECK(l.ctl[static_cast<std::size_t>(c)].h >= 62);
                }
                CHECK(l.ctl[static_cast<std::size_t>(EndCtl::comp_knee)].empty() == (h != BottomHeight::grown));
                CHECK(l.history.empty() == (h != BottomHeight::grown));
                CHECK(l.comp_curve.empty() == (h != BottomHeight::grown));
                CHECK(l.master.empty() == (h != BottomHeight::grown));
            }
            for (std::size_t a = 0; a < parts.size(); ++a) {
                CHECK(inside(parts[a], l.end));
                for (std::size_t b = a + 1; b < parts.size(); ++b) {
                    CHECK_FALSE(overlaps(parts[a], parts[b]));
                }
            }
            // Each type's controls in its slot.
            for (const auto type : pun::ui::track_fx_addable) {
                const auto s = pun::ui::layout_track_fx_slot(l.slots[1], type, h);
                CHECK(s.on.w == 44);
                const auto specs = pun::ui::track_fx_controls(type);
                REQUIRE(s.controls.size() == specs.size());
                for (std::size_t k = 0; k < specs.size(); ++k) {
                    // LO-FI's last tiles move to 400 in a narrow slot (issue #193).
                    // So does CHOP's SWING (issue #338).
                    const bool spills = l.slots[1].w < 256 && ((type == EffectType::lofi && k >= 6) ||
                                                               (type == EffectType::chop && k == 3));
                    const bool shown =
                        h == BottomHeight::grown ||
                        (h == BottomHeight::normal && (!specs[k].second || specs[k].also_220) && !spills);
                    CHECK(s.controls[k].empty() == !shown);
                    if (shown) {
                        CHECK(inside(s.controls[k], l.slots[1]));
                        CHECK(s.controls[k].w >= 44);
                        CHECK(s.controls[k].w <= 118);
                        CHECK(s.controls[k].h >= 62);
                        CHECK(s.controls[k].y >= s.head.bottom());
                        for (std::size_t j = k + 1; j < specs.size(); ++j) {
                            CHECK_FALSE(overlaps(s.controls[k], s.controls[j]));
                        }
                    }
                }
                CHECK(s.picture.empty() == (h != BottomHeight::grown));
                if (h == BottomHeight::grown) {
                    CHECK(s.picture.h >= 80);
                    CHECK(inside(s.picture, l.slots[1]));
                }
            }
        }
    }
    // 1920: the slots are 0060's 256 px, every control in one row of tall
    // tiles (TREMOLO's and AUTOPAN's at 400: Rate Mode is under them at 220, issue #307).
    const auto l = pun::ui::layout_track_fx(1920 - 184, BottomHeight::normal);
    CHECK(l.slots[0].w == 256);
    for (const auto& s : {pun::ui::layout_track_fx_slot(l.slots[0], EffectType::distortion, BottomHeight::normal),
                          pun::ui::layout_track_fx_slot(l.slots[0], EffectType::tremolo, BottomHeight::grown)}) {
        for (std::size_t k = 0; k < 5; ++k) {
            CHECK(s.controls[k].y == s.controls[0].y);
            CHECK(s.controls[k].h == 18 + 112);
        }
    }
    // 1280: two rows of 44 px tiles.
    const auto n = pun::ui::layout_track_fx(1280 - 184, BottomHeight::normal);
    const auto s2 = pun::ui::layout_track_fx_slot(n.slots[0], EffectType::tremolo, BottomHeight::normal);
    CHECK(s2.controls[3].y > s2.controls[0].y);
    // The add strip: a title, 5 types, CANCEL, 44 px at least.
    const auto add = pun::ui::layout_track_fx_add(Rect{60, 4, 1000, 72});
    for (const auto& r : add.types) {
        CHECK(r.w >= 44);
        CHECK_FALSE(overlaps(r, add.title));
        CHECK_FALSE(overlaps(r, add.cancel));
    }
}

TEST_CASE("track fx: each effect's controls show and write its parameters", "[ui][track_fx]")
{
    // TREMOLO's synced rates run slowest first, the 15 divisions and feels.
    const auto rates = pun::ui::tremolo_sync_rates();
    REQUIRE(rates.size() == 15);
    for (std::size_t i = 1; i < rates.size(); ++i) {
        CHECK(TremoloEffect::cycle_beats(rates[i - 1].division, rates[i - 1].feel) >=
              TremoloEffect::cycle_beats(rates[i].division, rates[i].feel));
    }
    auto trem = slot(EffectType::tremolo);
    const auto rate = ctl(EffectType::tremolo, "rate");
    const int step = pun::ui::tremolo_rate_step(3, 1); // 1/16T
    auto w = pun::ui::track_fx_set_value(trem, rate, static_cast<float>(step));
    REQUIRE(w.size() == 2);
    CHECK(w[0] == std::pair<std::size_t, float>{TremoloEffect::division, 3.0f});
    CHECK(w[1] == std::pair<std::size_t, float>{TremoloEffect::feel, 1.0f});
    trem.params.values[TremoloEffect::division] = 3.0f;
    trem.params.values[TremoloEffect::feel] = 1.0f;
    CHECK(pun::ui::track_fx_ctl_state(trem, rate).value == static_cast<float>(step));
    CHECK(pun::ui::track_fx_value_text(trem, rate, static_cast<float>(step), 48000.0) == std::string("1/16T"));
    // FREE: the same tile in Hz.
    const auto mode = ctl(EffectType::tremolo, "ratemode");
    CHECK(pun::ui::track_fx_set_choice(trem, mode, 1) == pun::ui::TfxWrites{{TremoloEffect::rate_mode, 1.0f}});
    trem.params.values[TremoloEffect::rate_mode] = 1.0f;
    CHECK(pun::ui::track_fx_ctl_value_spec(trem, rate).unit == "HZ");
    CHECK(pun::ui::track_fx_set_value(trem, rate, 2.5f) == pun::ui::TfxWrites{{TremoloEffect::free_hz, 2.5f}});
    CHECK(pun::ui::track_fx_ctl_state(trem, mode).index == 1);
    // Depth, Phase, Mix (the slot's), On Scene Launch (RESTART is 1).
    CHECK(pun::ui::track_fx_set_value(trem, ctl(EffectType::tremolo, "depth"), 62.0f) ==
          pun::ui::TfxWrites{{TremoloEffect::depth, 0.62f}});
    CHECK(pun::ui::track_fx_set_value(trem, ctl(EffectType::tremolo, "mix"), 40.0f) ==
          pun::ui::TfxWrites{{pun::ui::mix_index, 0.4f}});
    CHECK(pun::ui::track_fx_set_choice(trem, ctl(EffectType::tremolo, "launch"), 1) ==
          pun::ui::TfxWrites{{TremoloEffect::on_scene_launch, 0.0f}});
    CHECK(pun::ui::track_fx_ctl_state(trem, ctl(EffectType::tremolo, "launch")).index == 0);
    CHECK(pun::ui::track_fx_ctl_choices(EffectType::tremolo, ctl(EffectType::tremolo, "shape")).size() == 5);

    // DISTORTION: Tone shows Hz (500 x 40^tone) and writes the 0..1 back.
    auto dist = slot(EffectType::distortion);
    const auto tone = ctl(EffectType::distortion, "tone");
    CHECK(pun::ui::track_fx_ctl_state(dist, tone).value == Approx(500.0 * std::pow(40.0, 0.8)).epsilon(1e-4));
    const auto tw = pun::ui::track_fx_set_value(dist, tone, 2000.0f);
    REQUIRE(tw.size() == 1);
    CHECK(tw[0].first == DistortionEffect::tone);
    CHECK(tw[0].second == Approx(std::log(4.0) / std::log(40.0)).epsilon(1e-4));
    CHECK(pun::ui::track_fx_set_choice(dist, ctl(EffectType::distortion, "type"), 2) ==
          pun::ui::TfxWrites{{DistortionEffect::type, 2.0f}});
    CHECK(pun::ui::track_fx_ctl_state(dist, ctl(EffectType::distortion, "autogain")).index == 1); // on by default (0060)
    CHECK(pun::ui::track_fx_set_value(dist, ctl(EffectType::distortion, "drive"), 99.0f) ==
          pun::ui::TfxWrites{{DistortionEffect::drive, 48.0f}}); // clamped
    // Drive and Out in dB, signed (issue #369); a narrow tile drops the DB.
    CHECK(pun::ui::track_fx_value_text(dist, ctl(EffectType::distortion, "drive"), 18.0f, 48000.0) == std::string("+18.0 DB"));
    CHECK(pun::ui::track_fx_value_text(dist, ctl(EffectType::distortion, "drive"), 0.0f, 48000.0) == std::string("+0.0 DB"));
    CHECK(pun::ui::track_fx_value_text(dist, ctl(EffectType::distortion, "out"), -6.0f, 48000.0) == std::string("-6.0 DB"));
    CHECK(pun::ui::track_fx_value_text(dist, ctl(EffectType::distortion, "out"), 40.0f, 48000.0) == std::string("+12.0 DB"));
    CHECK(pun::ui::fit_tile_text("+18.0 DB", 44) == "+18.0");

    // BITCRUSHER: whole bits; the rate at the engine's sample rate.
    auto crush = slot(EffectType::bitcrusher);
    CHECK(pun::ui::track_fx_set_value(crush, ctl(EffectType::bitcrusher, "bits"), 5.4f) ==
          pun::ui::TfxWrites{{BitcrusherEffect::bits, 5.0f}});
    CHECK(pun::ui::track_fx_value_text(crush, ctl(EffectType::bitcrusher, "down"), 4.0f, 48000.0) == std::string("12.0K"));
    CHECK(pun::ui::track_fx_value_text(crush, ctl(EffectType::bitcrusher, "bits"), 8.0f, 48000.0) == std::string("08 BIT"));

    // FILTER: Mode, Cutoff in Hz, Reso, Slope at 400.
    auto filt = slot(EffectType::filter);
    CHECK(pun::ui::track_fx_set_choice(filt, ctl(EffectType::filter, "mode"), 3) ==
          pun::ui::TfxWrites{{FilterEffect::mode, 3.0f}});
    CHECK(pun::ui::track_fx_set_value(filt, ctl(EffectType::filter, "cutoff"), 2400.0f) ==
          pun::ui::TfxWrites{{FilterEffect::cutoff, 2400.0f}});
    CHECK(pun::ui::track_fx_controls(EffectType::filter)[ctl(EffectType::filter, "slope")].second);
    CHECK(pun::ui::track_fx_main_count(EffectType::filter) == 4);
    CHECK(pun::ui::track_fx_main_count(EffectType::tremolo) == 5);

    // The head's lines.
    trem = slot(EffectType::tremolo);
    CHECK(pun::ui::track_fx_summary(trem, 48000.0) == "1/8 \xc2\xb7 SINE \xc2\xb7 50%");
    trem.on = false;
    CHECK(pun::ui::track_fx_summary(trem, 48000.0).starts_with("OFF \xc2\xb7 "));
    CHECK(pun::ui::track_fx_summary(slot(EffectType::bitcrusher), 48000.0) == "08 BIT \xc2\xb7 12.0K \xc2\xb7 100%");
    CHECK(pun::ui::track_fx_summary(slot(EffectType::filter), 48000.0) == "LP \xc2\xb7 1.00K \xc2\xb7 RESO 0.00");
    const auto look = pun::ui::track_fx_slot_look(2, slot(EffectType::distortion), true, {0.5f, 1.2f}, 48000.0);
    CHECK(look.name == "03 DISTORTION");
    CHECK_FALSE(look.empty);
    CHECK(look.bypassed);
    CHECK(look.meter.over);
    CHECK(pun::ui::track_fx_slot_look(0, FxSlotStatus{}, false, {}, 48000.0).empty);

    // The channel end: dB knobs end at -inf, Pan reads L / C / R.
    CHECK(std::isinf(pun::ui::knob_db(-60.0f)));
    CHECK(pun::ui::knob_db(-12.0f) == -12.0f);
    CHECK(pun::ui::db_knob(-std::numeric_limits<float>::infinity()) == -60.0f);
    CHECK(pun::ui::end_ctl_value_text(EndCtl::level, -60.0f) == std::string("-INF"));
    CHECK(pun::ui::end_ctl_count == 8); // COMP's six, Level, Pan: the sends went (issue #221)
    CHECK(pun::ui::end_ctl_value_text(EndCtl::level, 3.0f) == std::string("+3.0"));
    CHECK(pun::ui::end_ctl_value_text(EndCtl::pan, -40.0f) == std::string("L40"));
    CHECK(pun::ui::end_ctl_value_text(EndCtl::pan, 0.0f) == std::string("C"));
    CHECK(pun::ui::end_ctl_value_text(EndCtl::comp_release, 1500.0f) == std::string("1.50S"));
    CHECK(pun::ui::comp_param_of(EndCtl::comp_knee) == CompParam::knee);
    CHECK(pun::ui::end_ctl_label(EndCtl::comp_thresh, true) == "Thr");
    CHECK(pun::ui::end_ctl_value_spec(EndCtl::pan).centred);
}

TEST_CASE("track fx: meters, pictures and the compressor's curve", "[ui][track_fx]")
{
    CHECK(pun::ui::segment_meter(0.0f).lit == 0);
    CHECK(pun::ui::segment_meter(1.0f).lit == 7);
    CHECK_FALSE(pun::ui::segment_meter(1.0f).over); // red only above 0 dB
    CHECK(pun::ui::segment_meter(1.01f).over);
    CHECK(pun::ui::segment_meter(std::pow(10.0f, -40.0f / 20.0f)).lit == 1);
    CHECK(pun::ui::segment_meter(std::pow(10.0f, -3.0f / 20.0f)).lit == 7);
    CHECK(pun::ui::meter_fill(1.0f) == 1.0f);
    CHECK(pun::ui::meter_fill(0.001f) == Approx(0.0f).margin(1e-6)); // -60 dB
    CHECK(pun::ui::peak_text(0.0f) == "-INF");
    CHECK(pun::ui::peak_text(0.5f) == "-6.0");

    // TREMOLO at depth 0 is flat at full level; the picture has its points.
    auto trem = slot(EffectType::tremolo);
    trem.params.values[TremoloEffect::depth] = 0.0f;
    auto p = pun::ui::track_fx_picture(trem, 64);
    REQUIRE(p.a.size() == 64);
    for (const float y : p.a) {
        CHECK(y == Approx(1.0f));
    }
    // DISTORTION at Mix 0 is the clean line.
    auto dist = slot(EffectType::distortion);
    dist.mix = 0.0f;
    p = pun::ui::track_fx_picture(dist, 33);
    for (std::size_t i = 0; i < p.a.size(); ++i) {
        CHECK(p.a[i] == Approx(p.b[i]).margin(1e-5));
    }
    // BITCRUSHER: a staircase (few distinct levels at 2 bits).
    auto crush = slot(EffectType::bitcrusher);
    crush.params.values[BitcrusherEffect::bits] = 2.0f;
    p = pun::ui::track_fx_picture(crush, 120);
    std::vector<float> levels(p.a.begin(), p.a.end());
    std::sort(levels.begin(), levels.end());
    levels.erase(std::unique(levels.begin(), levels.end()), levels.end());
    CHECK(levels.size() <= 5);
    // FILTER LP: 0 dB well below the cutoff, -3 dB at it (12 dB, reso 0).
    auto filt = slot(EffectType::filter);
    p = pun::ui::track_fx_picture(filt, 1001); // x = 20 Hz x 1000^(i / 1000)
    CHECK(p.a.front() == Approx(36.0f / 48.0f).margin(0.002f));
    const auto at_1k = static_cast<std::size_t>(std::lround(1000.0 * std::log(1000.0 / 20.0) / std::log(1000.0)));
    CHECK((p.a[at_1k] * 48.0f - 36.0f) == Approx(-3.01f).margin(0.1f));
    CHECK(p.a.back() < 0.3f);

    // COMP: 1:1 below the knee, flatter above; the makeup lifts it all.
    pun::engine::TrackCompressorStatus comp;
    comp.on = true;
    comp.params = {-20.0f, 4.0f, 10.0f, 100.0f, 0.0f, 0.0f};
    p = pun::ui::comp_picture(comp, 61); // 1 dB a point
    CHECK(p.a[10] == Approx(p.b[10])); // -50 dB in, -50 out
    CHECK((p.a[60] * 72.0f - 60.0f) == Approx(-15.0f).margin(0.01f)); // 0 dB in: 20 over at 4:1
    comp.makeup_applied_db = 6.0f;
    CHECK((pun::ui::comp_picture(comp, 61).a[10] * 72.0f - 60.0f) == Approx(-44.0f).margin(0.01f));
}

TEST_CASE("track fx: slot meters, CLIP and the last 8 bars fold into the view state", "[ui][track_fx]")
{
    pun::ui::ViewState s;
    CHECK((pun::ui::fold_event(s, Event::make_meter(1, 0.5f, 0.25f, 0, 2)) & pun::ui::dirty_meters) != 0);
    CHECK(s.tracks[1].fx_peak[2][0] == 0.5f);
    CHECK(s.tracks[1].out_peak[0] == 0.0f); // a slot's meter is not the channel's
    (void)pun::ui::decay_meters(s, 0.5);
    CHECK(s.tracks[1].fx_peak[2][0] < 0.5f);

    // The channel's output: the bar's peak, CLIP above 0 dBFS (latched).
    (void)pun::ui::fold_event(s, Event::make_beat(3, 0, 4, 120.0f));
    (void)pun::ui::fold_event(s, Event::make_meter(1, 0.4f, 0.6f));
    CHECK(s.tracks[1].bar_peaks[7] == 0.6f);
    CHECK_FALSE(s.tracks[1].clip_latched);
    CHECK((pun::ui::fold_event(s, Event::make_meter(1, 1.3f, 0.9f)) & pun::ui::dirty_tracks) != 0);
    CHECK(s.tracks[1].clip_latched);
    CHECK(s.tracks[1].bar_peaks[7] == 1.3f);
    // Two bars later: the history moves on by two.
    (void)pun::ui::fold_event(s, Event::make_beat(5, 0, 4, 120.0f));
    (void)pun::ui::fold_event(s, Event::make_meter(1, 0.2f, 0.1f));
    CHECK(s.tracks[1].bar_peaks[5] == 1.3f);
    CHECK(s.tracks[1].bar_peaks[6] == 0.0f);
    CHECK(s.tracks[1].bar_peaks[7] == 0.2f);
    CHECK(s.tracks[1].clip_latched); // until tapped
    // A compressor's GR is not a peak.
    (void)pun::ui::fold_event(s, Event::make_meter(1, 6.0f, 5.0f, 0, MeterEvent::compressor_gr));
    CHECK(s.tracks[1].comp_gr_db == 6.0f);
    CHECK(s.tracks[1].bar_peaks[7] == 0.2f);
}

TEST_CASE("track fx: the add and edit strips, and what the edit strip can do", "[ui][track_fx]")
{
    pun::engine::FxChainStatus chain;
    chain.slots[0] = slot(EffectType::tremolo);
    chain.slots[2] = slot(EffectType::filter);
    TrackFxUi ui;
    ui.tap_add(1);
    CHECK(ui.mode() == TrackFxUi::Mode::add);
    CHECK(ui.strip_slot() == 1);
    ui.validate(chain);
    CHECK(ui.mode() == TrackFxUi::Mode::add);
    chain.slots[1] = slot(EffectType::distortion); // filled elsewhere: the add strip closes
    ui.validate(chain);
    CHECK(ui.mode() == TrackFxUi::Mode::slots);
    ui.long_press(2);
    CHECK(ui.mode() == TrackFxUi::Mode::edit);
    ui.replace();
    CHECK(ui.mode() == TrackFxUi::Mode::replace);
    ui.back();
    ui.long_press(2);
    ui.moved(+1);
    CHECK(ui.strip_slot() == 3);
    ui.validate(chain); // slot 3 is empty: the strip closes
    CHECK(ui.mode() == TrackFxUi::Mode::slots);

    using E = pun::ui::TrackFxEdit;
    const auto at = [](const auto& a, E e) { return a[static_cast<std::size_t>(e)]; };
    auto a = pun::ui::track_fx_edit_available(chain, 0);
    CHECK_FALSE(at(a, E::move_left).empty());
    CHECK(at(a, E::move_right).empty());
    CHECK(at(a, E::duplicate).empty()); // slot 3 is free
    chain.slots[3] = slot(EffectType::bitcrusher);
    a = pun::ui::track_fx_edit_available(chain, 3);
    CHECK(at(a, E::move_right).empty()); // across to page 5-8 (issue #219)
    CHECK(at(a, E::duplicate).empty());
    chain.slots[7] = slot(EffectType::filter);
    a = pun::ui::track_fx_edit_available(chain, 7);
    CHECK_FALSE(at(a, E::move_right).empty()); // the last of 8
    CHECK_FALSE(at(a, E::duplicate).empty());
    CHECK(at(a, E::replace).empty());
}

TEST_CASE("track fx: 8 slots as two pages and the peek, the folded row, the strips' heads", "[ui][track_fx]")
{
    using pun::ui::track_fx_page_of;
    CHECK(pun::ui::track_fx_slots == 8);
    CHECK(track_fx_page_of(3) == 0);
    CHECK(track_fx_page_of(4) == 1);
    CHECK(pun::ui::track_fx_page_name(1) == "5-8");
    CHECK(pun::ui::track_fx_code(EffectType::autopan) == "PAN");
    CHECK(pun::ui::track_fx_code(EffectType::delay) == "DLY");
    CHECK(pun::ui::track_fx_code(EffectType::reverb) == "RVB");
    for (const int frame_w : {1280, 1920, 2560}) {
        const int w = frame_w - pun::ui::frame::switcher_width;
        for (const auto h : {BottomHeight::normal, BottomHeight::grown}) {
            for (std::size_t page = 0; page < 2; ++page) {
                INFO("width " << w << ", height " << static_cast<int>(h) << ", page " << page);
                const auto l = pun::ui::layout_track_fx(w, h, page);
                const Rect block{0, 0, w, static_cast<int>(h)};
                CHECK(l.page == page);
                // The page's 4 full slots; the other 4 heads in the peek.
                for (std::size_t i = 0; i < 8; ++i) {
                    const bool on_page = track_fx_page_of(i) == page;
                    CHECK(l.slots[i].empty() == !on_page);
                    CHECK(l.peek_heads[i].empty() == on_page);
                    if (!on_page) {
                        CHECK(inside(l.peek_heads[i], l.peek));
                        CHECK(l.peek_heads[i].h >= 44);
                        CHECK(l.peek_heads[i].y >= l.peek_title.bottom());
                    }
                }
                // The slots never move within their page.
                const auto first = pun::ui::layout_track_fx(w, h, 0);
                CHECK(l.slots[page * 4].w == first.slots[0].w);
                // The peek follows the page: right of the slots on 1-4, left on 5-8.
                CHECK(inside(l.peek, block));
                CHECK_FALSE(overlaps(l.peek, l.slots_area));
                CHECK_FALSE(overlaps(l.peek, l.end));
                CHECK((page == 0) == (l.peek.x > l.slots_area.right()));
                CHECK(l.peek.x > l.chain.right());
                // CHAIN, VIEW (kept for #225), PAGE, HEIGHT: 44 px, apart.
                for (const auto& r : {l.chain, l.view, l.page_tile, l.height_tile}) {
                    CHECK(r.w >= 44);
                    CHECK(r.h >= 44);
                    CHECK(inside(r, block));
                }
                CHECK(l.view.y >= l.chain.bottom());
                CHECK(l.page_tile.y >= l.view.bottom());
                CHECK(l.height_tile.y >= l.page_tile.bottom());
                CHECK(l.info.empty() == (h != BottomHeight::grown)); // "6/8 FX" at 400 only (ADR 0255)
                // The strips: across the slots, the peek and the end, 8 heads under the buttons.
                const auto s = pun::ui::layout_track_fx_strip(l);
                CHECK(s.bar.h == 72);
                CHECK(s.bar.right() == l.end.right());
                for (std::size_t i = 0; i < 8; ++i) {
                    CHECK(inside(s.heads[i], block));
                    CHECK(s.heads[i].w >= 110); // the ON square and the name
                    CHECK(s.heads[i].h >= 44);
                    CHECK(s.heads[i].y >= s.hint.bottom());
                    if (i > 0) {
                        CHECK(s.heads[i].x > s.heads[i - 1].right());
                    }
                }
                CHECK(s.note.y >= s.heads[0].bottom());
                CHECK(s.note.bottom() <= static_cast<int>(h));
            }
        }
    }
    // ADR 0248's sizes: the peek about 180 px at 1920 and 100 at 1280 (narrow
    // heads, the whole head ON; wide from 110 px: the ON square and the
    // name). Issue #221: with the sends gone, the channel end takes back
    // 0256's narrowing: COMP's knobs 60 px at 1920 (44 at 1280), the output
    // 76 (64), the mix column 126 (92).
    const auto big = pun::ui::layout_track_fx(1920 - 184, BottomHeight::normal);
    CHECK(big.peek.w >= 180);
    CHECK(big.peek.w <= 190);
    CHECK(big.ctl[static_cast<std::size_t>(EndCtl::comp_thresh)].w == 60);
    CHECK(big.clip.w == 76);
    CHECK(big.mute_solo.w == 126);
    CHECK(big.slots[0].w == 256);
    CHECK(pun::ui::track_fx_head_wide(big.peek_heads[4]));
    CHECK(pun::ui::track_fx_head_on(big.peek_heads[4]).w == 44);
    const auto small = pun::ui::layout_track_fx(1280 - 184, BottomHeight::normal);
    CHECK(small.peek.w == 100);
    CHECK(small.ctl[static_cast<std::size_t>(EndCtl::comp_thresh)].w == 44);
    CHECK(small.clip.w == 64);
    CHECK(small.mute_solo.w == 92);
    CHECK(small.slots[0].w == 141);
    CHECK_FALSE(pun::ui::track_fx_head_wide(small.peek_heads[4]));
    CHECK(pun::ui::track_fx_head_on(small.peek_heads[4]) == small.peek_heads[4]);
    // Folded: 8 heads, 70 px at 1280 (the whole head ON), wide at 1920.
    const auto f = pun::ui::layout_track_fx(1280 - 184, BottomHeight::folded);
    CHECK(f.slots[7].w == 70);
    CHECK_FALSE(pun::ui::track_fx_head_wide(f.slots[0]));
    CHECK(pun::ui::track_fx_head_wide(pun::ui::layout_track_fx(1920 - 184, BottomHeight::folded).slots[0]));
    // The strips' heads: 124 px at 1280, 204 at 1920.
    CHECK(pun::ui::layout_track_fx_strip(small).heads[0].w == 124);
    CHECK(pun::ui::layout_track_fx_strip(big).heads[0].w == 204);
    CHECK(pun::ui::layout_track_fx_strip(f).heads[0].empty()); // folded: the buttons only

    // The tab's page: PAGE flips; an add, a move or a swap turns to the effect's page.
    TrackFxUi ui;
    CHECK(ui.page() == 0);
    ui.flip_page();
    CHECK(ui.page() == 1);
    ui.show(2);
    CHECK(ui.page() == 0);
    ui.tap_add(6);
    CHECK(ui.page() == 0); // the strip covers the slots
    ui.added();
    CHECK(ui.page() == 1);
    CHECK(ui.mode() == TrackFxUi::Mode::slots);
    ui.long_press(4);
    ui.moved(-1);
    CHECK(ui.strip_slot() == 3);
    CHECK(ui.page() == 0);
    ui.swapped(7);
    CHECK(ui.strip_slot() == 7);
    CHECK(ui.page() == 1);
    ui.back();
    CHECK(ui.page() == 1); // DONE leaves the page
}

TEST_CASE("track fx: the edit strip says where things go; a tap on a head swaps two slots", "[ui][track_fx]")
{
    using E = pun::ui::TrackFxEdit;
    const auto at = [](const auto& a, E e) { return a[static_cast<std::size_t>(e)]; };
    pun::engine::FxChainStatus chain;
    chain.slots[0] = slot(EffectType::filter);
    chain.slots[1] = slot(EffectType::distortion);
    chain.slots[2] = slot(EffectType::tremolo);
    chain.slots[3] = slot(EffectType::lofi);
    chain.slots[5] = slot(EffectType::bitcrusher);
    auto d = pun::ui::track_fx_edit_details(chain, 3);
    CHECK(at(d, E::move_left) == "SWAP WITH 3");
    CHECK(at(d, E::move_right) == "TO 5 \xc2\xb7 PAGE 5-8");
    CHECK(at(d, E::duplicate) == "TO 5 \xc2\xb7 PAGE 5-8");
    CHECK(at(d, E::replace) == "PICK A TYPE");
    d = pun::ui::track_fx_edit_details(chain, 0);
    CHECK(at(d, E::move_left) == "AT THE START");
    CHECK(at(d, E::duplicate) == "TO 2 \xc2\xb7 2-4 MOVE \xe2\x96\xb6"); // DISTORTION, TREMOLO, LO-FI move into 5
    d = pun::ui::track_fx_edit_details(chain, 4);
    CHECK(at(d, E::move_left) == "TO 4 \xc2\xb7 PAGE 1-4");
    CHECK(at(d, E::duplicate) == "TO 6 \xc2\xb7 6 MOVES \xe2\x96\xb6");
    d = pun::ui::track_fx_edit_details(chain, 5);
    CHECK(at(d, E::duplicate) == "TO SLOT 7");

    CHECK(pun::ui::track_fx_strip_hint(TrackFxUi::Mode::add, chain, 7) ==
          "OR TAP ANOTHER EMPTY SLOT BELOW \xc2\xb7 3 OF 8 FREE");
    CHECK(pun::ui::track_fx_strip_hint(TrackFxUi::Mode::edit, chain, 1) == "OR TAP A SLOT BELOW: DISTORTION MOVES THERE (SWAP)");
    CHECK(pun::ui::track_fx_strip_hint(TrackFxUi::Mode::slots, chain, 1).empty());

    // A swap as the engine's neighbour moves (each moves a filled slot): run
    // on a copy and the two traded places, everything between stayed.
    const auto run = [](pun::engine::FxChainStatus c, std::size_t a, std::size_t b) {
        for (const auto& [s, dir] : pun::ui::track_fx_swap_moves(c, a, b)) {
            const auto to = static_cast<std::size_t>(static_cast<int>(s) + dir);
            REQUIRE(c.slots[s].type != EffectType::none); // MOVE refuses an empty slot
            REQUIRE(to < 8);
            std::swap(c.slots[s], c.slots[to]);
        }
        return c;
    };
    for (std::size_t a = 0; a < 8; ++a) {
        for (std::size_t b = 0; b < 8; ++b) {
            INFO(a << " <-> " << b);
            const auto c = run(chain, a, b);
            for (std::size_t i = 0; i < 8; ++i) {
                const std::size_t from = i == a ? b : (i == b ? a : i);
                CHECK(c.slots[i].type == chain.slots[from].type);
            }
        }
    }
    CHECK(pun::ui::track_fx_swap_moves(chain, 6, 7).empty()); // both empty
    CHECK(pun::ui::track_fx_swap_moves(chain, 2, 2).empty());
    const auto swapped = run(chain, 1, 5);
    CHECK(pun::ui::track_fx_swap_note(swapped, 1, 5) == "DISTORTION MOVED TO SLOT 6, BITCRUSHER TO SLOT 2");
    const auto into_hole = run(chain, 1, 6);
    CHECK(pun::ui::track_fx_swap_note(into_hole, 1, 6) == "DISTORTION MOVED TO SLOT 7");
    auto dup = chain;
    dup.slots[4] = dup.slots[3];
    CHECK(pun::ui::track_fx_duplicate_note(dup, 3) == "LO-FI DUPLICATED TO SLOT 5 (PAGE 5-8)");

    // A learned control's value on its peek head.
    auto dist = slot(EffectType::distortion);
    dist.params.values[DistortionEffect::drive] = 18.0f;
    CHECK(pun::ui::track_fx_flash_text(dist, ctl(EffectType::distortion, "drive"), 48000.0) == "DRIVE +18.0 DB"); // issue #369
    dist.params.values[DistortionEffect::output] = -6.0f;
    CHECK(pun::ui::track_fx_flash_text(dist, ctl(EffectType::distortion, "out"), 48000.0) == "OUT -6.0 DB");
    dist.params.values[DistortionEffect::type] = 1.0f;
    CHECK(pun::ui::track_fx_flash_text(dist, ctl(EffectType::distortion, "type"), 48000.0) == "TYPE HARD");
}

TEST_CASE("track fx: MIDI learn names follow the selected track or pin one", "[ui][track_fx]")
{
    using K = TrackFxAction::Kind;
    const auto round = [](const TrackFxAction& a) {
        const auto name = pun::ui::track_fx_action_name(a);
        const auto back = pun::ui::parse_track_fx_action(name);
        REQUIRE(back.has_value());
        CHECK(*back == a);
        return name;
    };
    CHECK(round({K::bypass}) == "trackfx_bypass");
    TrackFxAction on{K::fx_on};
    on.slot = 1;
    CHECK(round(on) == "trackfx_fx2_on");
    TrackFxAction drive{K::fx_control};
    drive.slot = 1;
    drive.key = "drive";
    CHECK(round(drive) == "trackfx_fx2_drive");
    drive.track = 2;
    CHECK(round(drive) == "trackfx_t03_fx2_drive");
    CHECK(round({K::comp_on}) == "trackfx_comp_on");
    CHECK(round({K::comp_auto}) == "trackfx_comp_auto");
    TrackFxAction knob{K::end_knob};
    knob.knob = EndCtl::comp_thresh;
    CHECK(round(knob) == "trackfx_comp_thresh");
    knob.knob = EndCtl::pan;
    CHECK(round(knob) == "trackfx_pan");
    knob.knob = EndCtl::level;
    CHECK(round(knob) == "trackfx_level");
    // The sends' went (issue #221): an old binding names nothing.
    for (const auto* old : {"trackfx_send_a", "trackfx_send_b", "trackfx_send_a_pre", "trackfx_t02_send_b_pre"}) {
        CHECK_FALSE(pun::ui::parse_track_fx_action(old));
    }
    CHECK(round({K::mute}) == "trackfx_mute");
    CHECK(round({K::solo}) == "trackfx_solo"); // issue #177
    CHECK(round({K::mute_solo}) == "trackfx_mute_solo"); // issue #290
    TrackFxAction pinned{K::mute_solo};
    pinned.track = 2;
    CHECK(round(pinned) == "trackfx_t03_mute_solo");
    CHECK(round({K::cue}) == "trackfx_cue");
    CHECK(round({K::clip}) == "trackfx_clip");
    CHECK(round({K::page}) == "trackfx_page"); // issue #219: the tab's, a press
    CHECK_FALSE(pun::ui::is_track_fx_value_action("trackfx_page"));
    CHECK(pun::ui::app_action_words("trackfx_page").known);
    CHECK(pun::ui::app_action_words("trackfx_page").text == "TRACK FX PAGE");
    // Learn by slot reaches every engine slot (ADR 0245), shown or not.
    TrackFxAction eighth{K::fx_on};
    eighth.slot = 7;
    CHECK(round(eighth) == "trackfx_fx8_on");
    TrackFxAction fifth{K::fx_control};
    fifth.slot = 4;
    fifth.key = "cutoff";
    fifth.track = 0;
    CHECK(round(fifth) == "trackfx_t01_fx5_cutoff");
    CHECK(pun::ui::is_track_fx_value_action("trackfx_fx5_cutoff"));
    CHECK_FALSE(pun::ui::parse_track_fx_action("trackfx_fx9_on"));
    CHECK_FALSE(pun::ui::parse_track_fx_action("trackfx_fx0_on"));
    CHECK_FALSE(pun::ui::parse_track_fx_action("trackfx_fx1_nope"));
    CHECK_FALSE(pun::ui::parse_track_fx_action("trackfx_t17_mute"));
    CHECK_FALSE(pun::ui::parse_track_fx_action("midifx_bypass"));
    // Knobs are value actions; choices and switches are presses.
    CHECK(pun::ui::is_track_fx_value_action("trackfx_fx1_cutoff"));
    CHECK(pun::ui::is_track_fx_value_action("trackfx_fx3_mix"));
    CHECK(pun::ui::is_track_fx_value_action("trackfx_level"));
    CHECK(pun::ui::is_track_fx_value_action("trackfx_t02_pan"));
    CHECK_FALSE(pun::ui::is_track_fx_value_action("trackfx_t02_send_a"));
    CHECK_FALSE(pun::ui::is_track_fx_value_action("trackfx_fx1_shape"));
    CHECK_FALSE(pun::ui::is_track_fx_value_action("trackfx_mute"));
    CHECK_FALSE(pun::ui::is_track_fx_value_action("trackfx_comp_auto"));
    // Every demo state parses.
    for (const auto* name : {"empty", "n4", "tremolo", "distortion", "bitcrusher", "filter", "lofi", "autopan", "comp", "mix", "mute",
                             "cue", "clip", "bypass", "off", "edit", "add", "replace", "n6", "n6p2", "n6add", "n6edit",
                             "eq"}) {
        CHECK(pun::ui::parse_track_fx_demo(name).has_value());
    }
    const auto n6 = pun::ui::parse_track_fx_demo("n6");
    CHECK(n6->fx.size() == 6); // 6 of 8 (issue #219)
    CHECK(pun::ui::parse_track_fx_demo("n6p2")->page == 1);
    CHECK(pun::ui::parse_track_fx_demo("n6add")->strip == 7);
    CHECK_FALSE(pun::ui::parse_track_fx_demo("nope"));
}

TEST_CASE("track fx: LO-FI in the add strip, its tiles at 1280 and 1920, readouts, learn and mod target names",
          "[ui][track_fx]")
{
    using L = pun::engine::LofiEffect;
    // The add strip: LO-FI fifth (AUTOPAN after it, issue #215; DELAY, REVERB: #220; EQ: #228).
    CHECK(pun::ui::track_fx_addable.size() == 12); // COMP: #257; GATE: #336; CHOP: #338
    CHECK(pun::ui::track_fx_addable[4] == EffectType::lofi);
    CHECK(pun::ui::track_fx_name(EffectType::lofi) == "LO-FI");
    const auto add = pun::ui::layout_track_fx_add(Rect{60, 4, 1000, 72});
    REQUIRE(add.types.size() == 12);
    CHECK(add.types[4].w >= 44);
    CHECK(add.types[4].right() <= add.cancel.x);

    // The tiles: AGE first and big, the parts, Mix.
    const auto specs = pun::ui::track_fx_controls(EffectType::lofi);
    REQUIRE(specs.size() == 9);
    const char* keys[] = {"age", "wow", "flutter", "tapedrive", "hiss", "crackle", "lowpass", "highpass", "mix"};
    for (std::size_t k = 0; k < 9; ++k) {
        CHECK(specs[k].key == keys[k]);
        CHECK(specs[k].kind == pun::ui::TfxCtlKind::tile);
        CHECK_FALSE(specs[k].second);
        CHECK(specs[k].big == (k == 0));
    }
    CHECK(pun::ui::track_fx_main_count(EffectType::lofi) == 9);

    // 1920: 256 px slots, 5 columns; AGE two rows tall on the left, the
    // other 8 in two rows beside it, at 220 and 400; nothing at 64.
    for (const auto h : {BottomHeight::normal, BottomHeight::grown}) {
        const auto l = pun::ui::layout_track_fx(1920 - 184, h);
        REQUIRE(l.slots[0].w == 256);
        const auto s = pun::ui::layout_track_fx_slot(l.slots[0], EffectType::lofi, h);
        const auto& age = s.controls[0];
        CHECK(age.x == l.slots[0].x);
        CHECK(age.h == 2 * s.controls[1].h + 4);
        CHECK(age.y == s.controls[1].y);
        for (std::size_t k = 1; k < 9; ++k) {
            INFO("control " << k);
            REQUIRE_FALSE(s.controls[k].empty());
            CHECK(s.controls[k].x > age.right());
            CHECK(s.controls[k].w >= 44);
            CHECK(s.controls[k].h >= 62);
            CHECK(inside(s.controls[k], l.slots[0]));
            CHECK((s.controls[k].y == age.y) == (k <= 4)); // WOW..HISS, then CRACKLE..Mix
        }
        CHECK(s.controls[8].bottom() == age.bottom());
        CHECK(s.picture.empty() == (h != BottomHeight::grown));
    }
    // 1280: 141 px slots hold 3 x 2 tiles: AGE as the others; LOW-PASS,
    // HIGH-PASS and Mix only at 400, in the second-level row.
    {
        const auto l = pun::ui::layout_track_fx(1280 - 184, BottomHeight::normal);
        const auto s = pun::ui::layout_track_fx_slot(l.slots[0], EffectType::lofi, BottomHeight::normal);
        CHECK(s.controls[0].h == s.controls[1].h);
        for (std::size_t k = 0; k < 9; ++k) {
            CHECK(s.controls[k].empty() == (k >= 6));
        }
        CHECK(s.controls[3].y > s.controls[0].y); // DRIVE starts the second row
        const auto g = pun::ui::layout_track_fx(1280 - 184, BottomHeight::grown);
        const auto s4 = pun::ui::layout_track_fx_slot(g.slots[0], EffectType::lofi, BottomHeight::grown);
        for (std::size_t k = 6; k < 9; ++k) {
            INFO("control " << k);
            REQUIRE_FALSE(s4.controls[k].empty());
            CHECK(s4.controls[k].w >= 44);
            CHECK(s4.controls[k].y > s4.controls[5].bottom());
            CHECK(inside(s4.controls[k], g.slots[0]));
            CHECK(s4.picture.y > s4.controls[k].bottom());
        }
        CHECK(s4.controls[7].x > s4.controls[6].right());
        CHECK(s4.controls[8].x > s4.controls[7].right());
        CHECK(s4.picture.h >= 80);
    }
    for (const int w : {1280 - 184, 1920 - 184}) {
        const auto f = pun::ui::layout_track_fx(w, BottomHeight::folded);
        const auto s = pun::ui::layout_track_fx_slot(f.slots[0], EffectType::lofi, BottomHeight::folded);
        for (const auto& r : s.controls) {
            CHECK(r.empty());
        }
    }

    // Readouts and writes: percentages of the 0..1; the band knobs in Hz.
    auto lofi = slot(EffectType::lofi);
    const auto age = ctl(EffectType::lofi, "age");
    const auto lp = ctl(EffectType::lofi, "lowpass");
    const auto hp = ctl(EffectType::lofi, "highpass");
    CHECK(pun::ui::track_fx_ctl_value_spec(lofi, age).unit == "%");
    CHECK(pun::ui::track_fx_ctl_value_spec(lofi, age).def == 0.0f);
    CHECK(pun::ui::track_fx_set_value(lofi, age, 40.0f) == pun::ui::TfxWrites{{L::age, 0.4f}});
    CHECK(pun::ui::track_fx_set_value(lofi, ctl(EffectType::lofi, "tapedrive"), 150.0f) ==
          pun::ui::TfxWrites{{L::drive, 1.0f}}); // clamped
    CHECK(pun::ui::track_fx_set_value(lofi, hp, 25.0f) == pun::ui::TfxWrites{{L::high_pass, 0.25f}});
    CHECK(pun::ui::track_fx_set_value(lofi, ctl(EffectType::lofi, "mix"), 70.0f) ==
          pun::ui::TfxWrites{{pun::ui::mix_index, 0.7f}});
    lofi.params.values[L::crackle] = 0.35f;
    CHECK(pun::ui::track_fx_ctl_state(lofi, ctl(EffectType::lofi, "crackle")).value == Approx(35.0f));
    CHECK_FALSE(pun::ui::track_fx_value_text(lofi, age, 40.0f, 48000.0)); // format_value: "40%"
    CHECK(pun::ui::format_value(pun::ui::track_fx_ctl_value_spec(lofi, age), 40.0f) == " 40%"); // as Depth
    CHECK(pun::ui::track_fx_value_text(lofi, lp, 0.0f, 48000.0) == std::string("OPEN"));
    CHECK(pun::ui::track_fx_value_text(lofi, lp, 50.0f, 48000.0) == std::string("4.5K")); // 20k / sqrt 20
    CHECK(pun::ui::track_fx_value_text(lofi, lp, 100.0f, 48000.0) == std::string("1.0K"));
    CHECK(pun::ui::track_fx_value_text(lofi, hp, 0.0f, 48000.0) == std::string("OPEN"));
    CHECK(pun::ui::track_fx_value_text(lofi, hp, 50.0f, 48000.0) == std::string("141HZ")); // 20 x sqrt 50
    CHECK(pun::ui::track_fx_value_text(lofi, hp, 100.0f, 48000.0) == std::string("1.0K"));
    CHECK(pun::ui::lofi_band_text(true, 0.2f) == "11.0K");

    // The head and the picture: the 2 ms latency is said.
    lofi.params.values[L::age] = 0.4f;
    CHECK(pun::ui::track_fx_summary(lofi, 48000.0) == "AGE 40% \xc2\xb7 2 MS LATE");
    CHECK(pun::ui::track_fx_summary(lofi, 44100.0) == "AGE 40% \xc2\xb7 2 MS LATE");
    lofi.on = false;
    CHECK(pun::ui::track_fx_summary(lofi, 48000.0) == "OFF \xc2\xb7 AGE 40% \xc2\xb7 2 MS LATE");
    CHECK(pun::ui::track_fx_slot_look(0, slot(EffectType::lofi), false, {}, 48000.0).name == "01 LO-FI");
    auto p = pun::ui::track_fx_picture(slot(EffectType::lofi), 101);
    CHECK(p.caption == "LO-FI \xc2\xb7 2 MS LATE");
    for (const float y : p.a) {
        CHECK(y == Approx(36.0f / 48.0f).margin(1e-4)); // the band open: flat
    }
    auto phone = slot(EffectType::lofi);
    phone.params.values[L::low_pass] = 1.0f;  // 1 kHz
    phone.params.values[L::high_pass] = 0.6f; // 208 Hz
    p = pun::ui::track_fx_picture(phone, 1001);
    CHECK(p.a.front() < 0.3f);
    CHECK(p.a.back() < 0.3f);
    CHECK(*std::max_element(p.a.begin(), p.a.end()) < 36.0f / 48.0f);

    // MIDI learn: value actions with readable words.
    for (const auto* key : keys) {
        TrackFxAction a{TrackFxAction::Kind::fx_control};
        a.slot = 1;
        a.key = key;
        const auto name = pun::ui::track_fx_action_name(a);
        INFO(name);
        CHECK(pun::ui::parse_track_fx_action(name) == a);
        CHECK(pun::ui::is_track_fx_value_action(name));
        CHECK(pun::ui::app_action_words(name).known);
    }
    CHECK(pun::ui::track_fx_action_name(TrackFxAction{TrackFxAction::Kind::fx_control, 0, "age"}) == "trackfx_fx1_age");
    CHECK(pun::ui::app_action_words("trackfx_fx2_lowpass").text.find("LOW-PASS") != std::string::npos);
    CHECK(pun::ui::app_action_words("trackfx_fx2_tapedrive").text.find("TAPE DRIVE") != std::string::npos);

    // Mod targets: named by the type, read in units (the band knobs in Hz).
    const auto kind = static_cast<std::uint8_t>(EffectType::lofi);
    CHECK(pun::ui::mod_target_name(pun::engine::track_fx_address(0, 1, L::age), kind) == "T01 FX2 AGE");
    CHECK(pun::ui::mod_target_name(pun::engine::track_fx_address(0, 1, L::drive), kind) == "T01 FX2 DRIVE");
    CHECK(pun::ui::mod_target_name(pun::engine::track_fx_address(2, 3, L::high_pass), kind) == "T03 FX4 HIGH-PASS");
    const auto lp_target = pun::engine::track_fx_address(0, 1, L::low_pass);
    CHECK(pun::ui::mod_target_value_text(pun::engine::track_fx_address(0, 1, L::hiss), kind, 0.5f) == "50%");
    CHECK(pun::ui::mod_target_value_text(lp_target, kind, 0.0f) == "OPEN");
    CHECK(pun::ui::mod_target_value_text(lp_target, kind, 1.0f) == "1.00K HZ");
    CHECK(pun::ui::mod_target_value_text(pun::engine::track_fx_address(0, 1, L::high_pass), kind, 1.0f) == "1.00K HZ");
    CHECK(pun::ui::mod_offset_unit_text(lp_target, kind, 0.0f, 1.0f) == "-19.0K HZ"); // 20 kHz down to 1 kHz
    CHECK(pun::ui::mod_offset_unit_text(lp_target, kind, 1.0f, -1.0f) == "OPEN");
}

TEST_CASE("track fx: AUTOPAN in the add strip, TREMOLO's tiles over its rates, shapes and phase; the picture, the "
          "live position as the engine's, learn and mod target units",
          "[ui][track_fx]")
{
    using A = pun::engine::AutopanEffect;
    // The add strip: AUTOPAN sixth (DELAY, REVERB and EQ after it), 44 px at least before CANCEL.
    CHECK(pun::ui::track_fx_addable[5] == EffectType::autopan);
    CHECK(pun::ui::track_fx_name(EffectType::autopan) == "AUTOPAN");
    for (const int w : {1096 - 60, 1736 - 60}) {
        const auto add = pun::ui::layout_track_fx_add(Rect{60, 4, w, 72});
        CHECK(add.types[5].w >= 44);
        CHECK(add.types[5].right() <= add.cancel.x);
    }

    // The tiles: TREMOLO's keys and kinds (learned by slot, either type).
    const auto specs = pun::ui::track_fx_controls(EffectType::autopan);
    const auto trem_specs = pun::ui::track_fx_controls(EffectType::tremolo);
    REQUIRE(specs.size() == 7);
    for (std::size_t k = 0; k < specs.size(); ++k) {
        CHECK(specs[k].key == trem_specs[k].key);
        CHECK(specs[k].kind == trem_specs[k].kind);
        CHECK(specs[k].second == trem_specs[k].second);
        CHECK(specs[k].also_220 == (specs[k].key == "ratemode")); // issue #307
    }
    CHECK(pun::ui::track_fx_main_count(EffectType::autopan) == 5);
    // 1280: 3 x 2 tiles of 44 px; 1920: one row; the picture at 400.
    for (const int w : {1280 - 184, 1920 - 184}) {
        const auto l = pun::ui::layout_track_fx(w, BottomHeight::grown);
        const auto s = pun::ui::layout_track_fx_slot(l.slots[0], EffectType::autopan, BottomHeight::grown);
        for (std::size_t k = 0; k < specs.size(); ++k) {
            REQUIRE_FALSE(s.controls[k].empty());
            CHECK(s.controls[k].w >= 44);
            CHECK(inside(s.controls[k], l.slots[0]));
        }
        CHECK(s.picture.h >= 80);
        CHECK(s.picture.w >= 120);
    }

    // Rate: one stepped tile over the 24 synced rates, slowest first.
    const auto rates = pun::ui::autopan_sync_rates();
    REQUIRE(rates.size() == 24);
    for (std::size_t i = 1; i < rates.size(); ++i) {
        CHECK(A::cycle_beats(rates[i - 1].division, rates[i - 1].feel) >= A::cycle_beats(rates[i].division, rates[i].feel));
    }
    auto pan = slot(EffectType::autopan);
    const auto rate = ctl(EffectType::autopan, "rate");
    auto spec = pun::ui::track_fx_ctl_value_spec(pan, rate);
    CHECK(spec.min == 0.0f);
    CHECK(spec.max == 23.0f);
    CHECK(spec.def == static_cast<float>(pun::ui::autopan_rate_step(3, 0))); // 1/2
    CHECK(pun::ui::track_fx_ctl_state(pan, rate).value == static_cast<float>(pun::ui::autopan_rate_step(3, 0)));
    // The tile says 6 characters at most: the bars with a feel are "4BAR D" (the head says "4 BARS D").
    CHECK(pun::ui::track_fx_value_text(pan, rate, 0.0f, 48000.0) == std::string("4BAR D"));
    CHECK(pun::ui::track_fx_value_text(pan, rate, 1.0f, 48000.0) == std::string("4 BARS"));
    CHECK(pun::ui::track_fx_value_text(pan, rate, 23.0f, 48000.0) == std::string("1/32T"));
    const int bar_t = pun::ui::autopan_rate_step(2, 1); // 1 BAR T
    auto w = pun::ui::track_fx_set_value(pan, rate, static_cast<float>(bar_t));
    CHECK(w == pun::ui::TfxWrites{{A::division, 2.0f}, {A::feel, 1.0f}});
    CHECK(pun::ui::track_fx_value_text(pan, rate, static_cast<float>(bar_t), 48000.0) == std::string("1BAR T"));
    CHECK(pun::ui::track_fx_value_text(pan, rate, static_cast<float>(pun::ui::autopan_rate_step(1, 0)), 48000.0) ==
          std::string("2 BARS"));
    CHECK(pun::ui::track_fx_value_text(pan, ctl(EffectType::autopan, "phase"), 270.0f, 48000.0) == std::string("270DEG"));
    CHECK_FALSE(pun::ui::track_fx_value_text(pan, ctl(EffectType::autopan, "phase"), 90.0f, 48000.0)); // " 90 DEG"
    // FREE: the same tile in Hz, 0.05..20.
    const auto mode = ctl(EffectType::autopan, "ratemode");
    CHECK(pun::ui::track_fx_set_choice(pan, mode, 1) == pun::ui::TfxWrites{{A::rate_mode, 1.0f}});
    pan.params.values[A::rate_mode] = 1.0f;
    spec = pun::ui::track_fx_ctl_value_spec(pan, rate);
    CHECK(spec.unit == "HZ");
    CHECK(spec.min == A::min_hz);
    CHECK(spec.max == A::max_hz);
    CHECK(spec.def == A::default_hz);
    CHECK(pun::ui::track_fx_ctl_state(pan, rate).value == Approx(0.5f));
    CHECK(pun::ui::track_fx_set_value(pan, rate, 0.01f) == pun::ui::TfxWrites{{A::free_hz, 0.05f}}); // clamped
    CHECK(pun::ui::autopan_free_hz(pan) == Approx(0.5));
    // Depth, Shape (with RANDOM), Phase over 0..360, Mix, On Scene Launch.
    pan = slot(EffectType::autopan);
    CHECK(pun::ui::track_fx_set_value(pan, ctl(EffectType::autopan, "depth"), 80.0f) ==
          pun::ui::TfxWrites{{A::depth, 0.8f}});
    const auto shape = ctl(EffectType::autopan, "shape");
    const auto shapes = pun::ui::track_fx_ctl_choices(EffectType::autopan, shape);
    REQUIRE(shapes.size() == 6);
    CHECK(shapes.back() == "RANDOM");
    CHECK(pun::ui::track_fx_ctl_choices(EffectType::tremolo, shape).size() == 5);
    CHECK(pun::ui::track_fx_set_choice(pan, shape, 5) == pun::ui::TfxWrites{{A::shape, 5.0f}});
    pan.params.values[A::shape] = 5.0f;
    CHECK(pun::ui::track_fx_ctl_state(pan, shape).index == 5);
    const auto phase = ctl(EffectType::autopan, "phase");
    CHECK(pun::ui::track_fx_ctl_value_spec(pan, phase).max == 360.0f);
    CHECK(pun::ui::track_fx_ctl_value_spec(slot(EffectType::tremolo), phase).max == 180.0f);
    CHECK(pun::ui::track_fx_set_value(pan, phase, 270.0f) == pun::ui::TfxWrites{{A::phase, 270.0f}});
    CHECK(pun::ui::track_fx_set_value(pan, ctl(EffectType::autopan, "mix"), 60.0f) ==
          pun::ui::TfxWrites{{pun::ui::mix_index, 0.6f}});
    const auto launch = ctl(EffectType::autopan, "launch");
    CHECK(pun::ui::track_fx_ctl_state(pan, launch).index == 0); // RESTART by default
    CHECK(pun::ui::track_fx_set_choice(pan, launch, 1) == pun::ui::TfxWrites{{A::on_scene_launch, 0.0f}});

    // The head.
    CHECK(pun::ui::track_fx_summary(slot(EffectType::autopan), 48000.0) == "1/2 \xc2\xb7 SINE \xc2\xb7 50%");
    CHECK(pun::ui::track_fx_summary(pan, 48000.0) == "1/2 \xc2\xb7 RANDOM \xc2\xb7 50%");
    CHECK(pun::ui::track_fx_summary(slot(EffectType::autopan, false), 48000.0) ==
          "OFF \xc2\xb7 1/2 \xc2\xb7 SINE \xc2\xb7 50%");
    CHECK(pun::ui::track_fx_slot_look(1, slot(EffectType::autopan), false, {}, 48000.0).name == "02 AUTOPAN");

    // The picture: a left-right line and its swing, no curves.
    auto p = pun::ui::track_fx_picture(slot(EffectType::autopan), 120);
    CHECK(p.pan_line);
    CHECK(p.a.empty());
    CHECK(p.b.empty());
    CHECK(p.reach == Approx(0.5f));
    CHECK(p.caption == "PAN \xc2\xb7 L50 TO R50");
    auto still = slot(EffectType::autopan);
    still.params.values[A::depth] = 0.0f;
    CHECK(pun::ui::track_fx_picture(still, 120).caption == "PAN \xc2\xb7 C");
    CHECK_FALSE(pun::ui::track_fx_picture(slot(EffectType::tremolo), 120).pan_line);

    // The position: SINE at 1/2 (2 beats), DEPTH 50%: centre, then right.
    const auto sine = slot(EffectType::autopan);
    CHECK(pun::ui::autopan_position(sine, 0.0, 0.0, 0) == Approx(0.0f).margin(1e-6));
    CHECK(pun::ui::autopan_position(sine, 0.5, 0.0, 0) == Approx(0.5f));
    CHECK(pun::ui::autopan_position(sine, 1.5, 0.0, 0) == Approx(-0.5f));
    CHECK(pun::ui::autopan_position(sine, 64.5, 0.0, 0) == Approx(0.5f)); // locked to the bar
    auto shifted = sine;
    shifted.params.values[A::phase] = 90.0f;
    CHECK(pun::ui::autopan_position(shifted, 0.0, 0.0, 0) == Approx(0.5f));
    auto square = sine;
    square.params.values[A::shape] = static_cast<float>(A::square);
    square.params.values[A::depth] = 1.0f;
    CHECK(pun::ui::autopan_position(square, 0.2, 0.0, 0) == Approx(1.0f));
    CHECK(pun::ui::autopan_position(square, 1.2, 0.0, 0) == Approx(-1.0f));
    auto freerun = sine;
    freerun.params.values[A::rate_mode] = 1.0f;
    CHECK(pun::ui::autopan_position(freerun, 123.0, 0.25, 0) == Approx(0.5f)); // FREE: its own cycles, not the grid
    CHECK(pun::ui::autopan_position(slot(EffectType::tremolo), 0.5, 0.0, 0) == 0.0f);

    // As the engine's effect works it out: synced and RANDOM, the seed of
    // track 3, slot 2 (SINE's slope and RANDOM's glide stay under the slew).
    CHECK(pun::ui::track_fx_seed(3, 2) != pun::ui::track_fx_seed(3, 1));
    CHECK(pun::ui::track_fx_seed(3, 2) != pun::ui::track_fx_seed(2, 2));
    {
        pun::engine::FxChain chain(16, 3);
        chain.prepare(48000.0, 128, 960);
        REQUIRE(chain.set(2, EffectType::autopan));
        CHECK(static_cast<A&>(*chain.unit(2)->instance[0]).seed_value() == pun::ui::track_fx_seed(3, 2));
    }
    for (const int shape_index : {static_cast<int>(A::sine), static_cast<int>(A::random)}) {
        auto s = slot(EffectType::autopan);
        s.params.values[A::division] = 3.0f; // 1/2
        s.params.values[A::depth] = 1.0f;
        s.params.values[A::shape] = static_cast<float>(shape_index);
        s.params.values[A::phase] = 45.0f;
        A fx;
        fx.prepare(48000.0, 128);
        fx.seed(pun::ui::track_fx_seed(3, 2));
        fx.set_params(s.params);
        std::vector<float> l(128, 0.5f);
        std::vector<float> r(128, 0.5f);
        const double bpf = 2.0 / 48000.0; // 120 BPM
        double beat = 0.0;
        for (int b = 0; b < 2000; ++b) {
            fx.set_time({beat, bpf});
            fx.process(l.data(), r.data(), 128);
            const double last = beat + bpf * 127.0;
            if (b % 100 == 99) {
                INFO("shape " << shape_index << " block " << b);
                CHECK(pun::ui::autopan_position(s, last, 0.0, pun::ui::track_fx_seed(3, 2)) ==
                      Approx(fx.position()).margin(1e-4));
            }
            beat += bpf * 128.0;
        }
    }

    // MIDI learn: TREMOLO's names, the knobs value actions.
    for (const auto* key : {"rate", "depth", "phase", "mix"}) {
        TrackFxAction a{TrackFxAction::Kind::fx_control};
        a.slot = 2;
        a.key = key;
        const auto name = pun::ui::track_fx_action_name(a);
        CHECK(pun::ui::parse_track_fx_action(name) == a);
        CHECK(pun::ui::is_track_fx_value_action(name));
        CHECK(pun::ui::app_action_words(name).known);
    }
    CHECK_FALSE(pun::ui::is_track_fx_value_action("trackfx_fx3_shape"));

    // Mod targets: named as TREMOLO's, in Hz, % and degrees.
    const auto kind = static_cast<std::uint8_t>(EffectType::autopan);
    CHECK(pun::ui::mod_target_name(pun::engine::track_fx_address(0, 1, A::free_hz), kind) == "T01 FX2 RATE");
    CHECK(pun::ui::mod_target_name(pun::engine::track_fx_address(0, 1, A::depth), kind) == "T01 FX2 DEPTH");
    CHECK(pun::ui::mod_target_name(pun::engine::track_fx_address(2, 3, A::phase), kind) == "T03 FX4 PHASE");
    // Values as the 0..1 of the range: 0.05..20 Hz (log), 0..360 degrees.
    CHECK(pun::ui::mod_target_value_text(pun::engine::track_fx_address(0, 1, A::free_hz), kind, 0.5f) == "1.00 HZ");
    CHECK(pun::ui::mod_target_value_text(pun::engine::track_fx_address(0, 1, A::depth), kind, 0.8f) == "80%");
    CHECK(pun::ui::mod_target_value_text(pun::engine::track_fx_address(0, 1, A::phase), kind, 0.75f) == "270 DEG");
    CHECK(pun::ui::mod_target_value_text(pun::engine::track_fx_address(0, 1, pun::engine::track_fx_mix_param), kind,
                                         0.6f) == "60%");

    // The demo.
    const auto demo = pun::ui::parse_track_fx_demo("autopan");
    REQUIRE(demo);
    CHECK(demo->fx.size() == 3);
}

TEST_CASE("track fx: DELAY and REVERB in the add strip, one 3 x 2 at every width, readouts, the heads, the "
          "pictures, learn and mod target units",
          "[ui][track_fx]")
{
    using D = pun::engine::DelayEffect;
    using R = pun::engine::ReverbEffect;
    namespace u = pun::ui;
    // The add strip: DELAY and REVERB after AUTOPAN, 44 px at least before CANCEL.
    CHECK(u::track_fx_addable[6] == EffectType::delay);
    CHECK(u::track_fx_addable[7] == EffectType::reverb);
    CHECK(u::track_fx_name(EffectType::delay) == "DELAY");
    CHECK(u::track_fx_name(EffectType::reverb) == "REVERB");
    for (const int w : {1096 - 60, 1736 - 60}) {
        const auto add = u::layout_track_fx_add(Rect{60, 4, w, 72});
        CHECK(add.types[7].w >= 44);
        CHECK(add.types[7].right() <= add.cancel.x);
    }

    // The tiles: 6 first-level in 3 x 2 at 1280 and 1920 (ADR 0248), the
    // two second-level ones at 400, the picture under them.
    for (const auto type : {EffectType::delay, EffectType::reverb}) {
        const auto specs = u::track_fx_controls(type);
        REQUIRE(specs.size() == 8);
        CHECK(u::track_fx_main_count(type) == 6);
        CHECK(u::track_fx_grid_columns(type) == 3);
        for (const int w : {1280 - 184, 1920 - 184}) {
            for (const auto h : {BottomHeight::normal, BottomHeight::grown}) {
                INFO("type " << static_cast<int>(type) << ", width " << w << ", height " << static_cast<int>(h));
                const auto l = u::layout_track_fx(w, h);
                const auto s = u::layout_track_fx_slot(l.slots[2], type, h);
                for (std::size_t k = 0; k < 6; ++k) {
                    REQUIRE_FALSE(s.controls[k].empty());
                    CHECK(s.controls[k].w >= 44);
                    CHECK(s.controls[k].h >= 62);
                    CHECK(s.controls[k].y == s.controls[k % 3].y + (k >= 3 ? s.controls[3].y - s.controls[0].y : 0));
                    CHECK(s.controls[k].x == s.controls[k % 3].x);
                    CHECK(inside(s.controls[k], l.slots[2]));
                }
                CHECK(s.controls[3].y > s.controls[0].y);
                CHECK(s.controls[1].x > s.controls[0].x);
                CHECK(s.controls[2].right() <= l.slots[2].right());
                // The three tiles span the slot (to 118 px each), not 64 px.
                CHECK(s.controls[2].right() >= l.slots[2].right() - 6);
                CHECK(s.controls[6].empty() == (h != BottomHeight::grown));
                CHECK(s.controls[7].empty() == (h != BottomHeight::grown));
                if (h == BottomHeight::grown) {
                    CHECK(s.controls[6].y > s.controls[3].y);
                    CHECK(s.picture.h >= 80);
                    CHECK(s.picture.y > s.controls[6].y);
                }
            }
        }
    }

    // DELAY's Rate: the 15 synced rates as one stepped list, slowest first;
    // the parameter is division x 3 + feel (1/8D, 8, by default).
    auto dl = slot(EffectType::delay);
    dl.mix = pun::engine::default_effect_mix(EffectType::delay);
    const auto rate = ctl(EffectType::delay, "rate");
    auto spec = u::track_fx_ctl_value_spec(dl, rate);
    CHECK(spec.min == 0.0f);
    CHECK(spec.max == 14.0f);
    CHECK(spec.def == static_cast<float>(u::delay_rate_step(D::default_rate)));
    CHECK(u::track_fx_ctl_state(dl, rate).value == static_cast<float>(u::delay_rate_step(D::default_rate)));
    for (int r = 0; r < D::rate_count; ++r) {
        CHECK(u::delay_rate_index(u::delay_rate_step(r)) == r);
    }
    for (int k = 1; k < D::rate_count; ++k) {
        CHECK(D::rate_beats(u::delay_rate_index(k - 1)) > D::rate_beats(u::delay_rate_index(k)));
    }
    CHECK(u::track_fx_value_text(dl, rate, static_cast<float>(u::delay_rate_step(8)), 48000.0) == std::string("1/8D"));
    CHECK(u::track_fx_value_text(dl, rate, 0.0f, 48000.0) == std::string("1/2D"));
    CHECK(u::track_fx_value_text(dl, rate, 14.0f, 48000.0) == std::string("1/32T"));
    CHECK(u::track_fx_set_value(dl, rate, static_cast<float>(u::delay_rate_step(9))) == u::TfxWrites{{D::rate, 9.0f}}); // 1/16
    // FREE: the same tile in ms, 1..2000.
    const auto mode = ctl(EffectType::delay, "ratemode");
    CHECK(u::track_fx_ctl_choices(EffectType::delay, mode) == std::vector<std::string>{"SYNC", "FREE"});
    CHECK(u::track_fx_set_choice(dl, mode, 1) == u::TfxWrites{{D::time_mode, 1.0f}});
    auto fr = dl;
    fr.params.values[D::time_mode] = 1.0f;
    spec = u::track_fx_ctl_value_spec(fr, rate);
    CHECK(spec.unit == "MS");
    CHECK(spec.min == 1.0f);
    CHECK(spec.max == 2000.0f);
    CHECK(u::track_fx_ctl_state(fr, rate).value == Approx(375.0f));
    CHECK(u::track_fx_value_text(fr, rate, 480.0f, 48000.0) == std::string("480MS"));
    CHECK(u::track_fx_set_value(fr, rate, 5000.0f) == u::TfxWrites{{D::free_ms, 2000.0f}}); // clamped
    // Fdbk 0..95%, PING / ST, HP and LP in Hz with OFF at their ends, Mix, Tail on Stop.
    const auto fdbk = ctl(EffectType::delay, "feedback");
    CHECK(u::track_fx_ctl_value_spec(dl, fdbk).max == Approx(95.0f));
    CHECK(u::track_fx_ctl_state(dl, fdbk).value == Approx(35.0f));
    CHECK(u::track_fx_set_value(dl, fdbk, 60.0f) == u::TfxWrites{{D::feedback, 0.6f}});
    const auto ping = ctl(EffectType::delay, "ping");
    CHECK(u::track_fx_controls(EffectType::delay)[ping].kind == u::TfxCtlKind::choice);
    CHECK(u::track_fx_ctl_choices(EffectType::delay, ping) == std::vector<std::string>{"ST", "PING"});
    CHECK(u::track_fx_set_choice(dl, ping, 1) == u::TfxWrites{{D::ping_pong, 1.0f}});
    const auto hp = ctl(EffectType::delay, "hp");
    const auto lp = ctl(EffectType::delay, "lp");
    CHECK(u::track_fx_ctl_state(dl, hp).value == Approx(80.0f));
    CHECK(u::track_fx_ctl_state(dl, lp).value == Approx(8000.0f));
    CHECK(u::track_fx_value_text(dl, hp, 80.0f, 48000.0) == std::string("80HZ"));
    CHECK(u::track_fx_value_text(dl, hp, 20.0f, 48000.0) == std::string("OFF"));
    CHECK(u::track_fx_value_text(dl, lp, 8000.0f, 48000.0) == std::string("8.0K"));
    CHECK(u::track_fx_value_text(dl, lp, 20000.0f, 48000.0) == std::string("OFF"));
    CHECK(u::track_fx_value_text(dl, hp, 20000.0f, 48000.0) == std::string("20.0K")); // HP's top is not OFF
    CHECK(u::track_fx_set_value(dl, lp, 3000.0f) == u::TfxWrites{{D::lp_hz, 3000.0f}});
    const auto dmix = ctl(EffectType::delay, "mix");
    CHECK(u::track_fx_ctl_value_spec(dl, dmix).def == Approx(30.0f));
    CHECK(u::track_fx_ctl_state(dl, dmix).value == Approx(30.0f));
    const auto tail = ctl(EffectType::delay, "tail");
    CHECK(u::track_fx_controls(EffectType::delay)[tail].lit);
    CHECK(u::track_fx_ctl_state(dl, tail).index == 1); // ON by default
    CHECK(u::track_fx_set_choice(dl, tail, 0) == u::TfxWrites{{D::tail_on_stop, 0.0f}});

    // DELAY's head.
    CHECK(u::track_fx_summary(dl, 48000.0) == "1/8D \xc2\xb7 FB 35% \xc2\xb7 ST");
    auto fp = fr;
    fp.params.values[D::free_ms] = 480.0f;
    fp.params.values[D::ping_pong] = 1.0f;
    CHECK(u::track_fx_summary(fp, 48000.0) == "480 MS \xc2\xb7 FB 35% \xc2\xb7 PING");
    CHECK(u::track_fx_summary(slot(EffectType::delay, false), 48000.0) == "OFF \xc2\xb7 1/8D \xc2\xb7 FB 35% \xc2\xb7 ST");
    CHECK(u::track_fx_slot_look(2, dl, false, {}, 48000.0).name == "03 DELAY");

    // DELAY's picture: 8 taps, each Feedback times the last; PING's even ones dashed.
    CHECK(u::delay_time_ms(dl, 120.0) == Approx(375.0)); // 1/8D at 120 BPM
    CHECK(u::delay_time_ms(dl, 100.0) == Approx(450.0));
    CHECK(u::delay_time_ms(fp, 100.0) == Approx(480.0)); // FREE ignores the tempo
    auto p = u::track_fx_picture(dl, 120, 120.0);
    REQUIRE(p.taps.size() == 8);
    CHECK(p.taps[0] == 1.0f);
    for (std::size_t i = 1; i < p.taps.size(); ++i) {
        CHECK(p.taps[i] == Approx(p.taps[i - 1] * 0.35f));
    }
    CHECK_FALSE(p.taps_ping);
    CHECK(p.a.empty());
    CHECK(p.caption == "TAPS 375 MS APART \xc2\xb7 FB 35%");
    p = u::track_fx_picture(fp, 120, 120.0);
    CHECK(p.taps_ping);
    CHECK(p.caption == "TAPS 480 MS APART \xc2\xb7 FB 35% \xc2\xb7 R DASHED");
    auto still = dl;
    still.params.values[D::feedback] = 0.0f;
    p = u::track_fx_picture(still, 120, 120.0);
    CHECK(p.taps[0] == 1.0f);
    CHECK(p.taps[1] == 0.0f);

    // REVERB: Size, Decay (0.2..20 s), FREEZE (a lit choice) / Pre (ms), Damp, Mix; Width, Tail on Stop.
    auto rv = slot(EffectType::reverb);
    rv.mix = pun::engine::default_effect_mix(EffectType::reverb);
    const auto size = ctl(EffectType::reverb, "size");
    const auto decay = ctl(EffectType::reverb, "decay");
    const auto freeze = ctl(EffectType::reverb, "freeze");
    const auto pre = ctl(EffectType::reverb, "pre");
    const auto damp = ctl(EffectType::reverb, "damp");
    const auto width = ctl(EffectType::reverb, "width");
    CHECK(freeze == 2);
    CHECK_FALSE(u::track_fx_controls(EffectType::reverb)[freeze].second); // first-level: played live
    CHECK(u::track_fx_controls(EffectType::reverb)[freeze].lit);
    CHECK(u::track_fx_controls(EffectType::reverb)[width].second);
    CHECK(u::track_fx_ctl_state(rv, size).value == Approx(50.0f));
    CHECK(u::track_fx_ctl_state(rv, decay).value == Approx(2.0f));
    CHECK(u::track_fx_ctl_state(rv, pre).value == Approx(10.0f));
    CHECK(u::track_fx_ctl_state(rv, damp).value == Approx(40.0f));
    CHECK(u::track_fx_ctl_state(rv, width).value == Approx(100.0f));
    CHECK(u::track_fx_ctl_state(rv, ctl(EffectType::reverb, "mix")).value == Approx(25.0f));
    CHECK(u::track_fx_ctl_state(rv, freeze).index == 0);
    CHECK(u::track_fx_ctl_state(rv, ctl(EffectType::reverb, "tail")).index == 1);
    spec = u::track_fx_ctl_value_spec(rv, decay);
    CHECK(spec.min == Approx(0.2f));
    CHECK(spec.max == Approx(20.0f));
    CHECK(spec.curve == u::Curve::exponential);
    CHECK(u::track_fx_value_text(rv, decay, 2.0f, 48000.0) == std::string("2.0S"));
    CHECK(u::track_fx_value_text(rv, decay, 12.4f, 48000.0) == std::string("12S"));
    CHECK(u::track_fx_value_text(rv, pre, 24.0f, 48000.0) == std::string("24MS"));
    CHECK(u::track_fx_ctl_choices(EffectType::reverb, freeze) == std::vector<std::string>{"FREEZE", "FROZEN"});
    CHECK(u::track_fx_set_choice(rv, freeze, 1) == u::TfxWrites{{R::freeze, 1.0f}});
    CHECK(u::track_fx_set_value(rv, size, 62.0f) == u::TfxWrites{{R::size, 0.62f}});
    CHECK(u::track_fx_set_value(rv, decay, 30.0f) == u::TfxWrites{{R::decay, 20.0f}}); // clamped
    CHECK(u::track_fx_set_value(rv, pre, 24.0f) == u::TfxWrites{{R::pre_delay, 24.0f}});
    CHECK(u::track_fx_set_value(rv, damp, 60.0f) == u::TfxWrites{{R::damp, 0.6f}});
    CHECK(u::track_fx_set_value(rv, width, 50.0f) == u::TfxWrites{{R::width, 0.5f}});
    CHECK(u::track_fx_set_choice(rv, ctl(EffectType::reverb, "tail"), 0) == u::TfxWrites{{R::tail_on_stop, 0.0f}});

    // REVERB's head.
    CHECK(u::track_fx_summary(rv, 48000.0) == "2.0 S \xc2\xb7 PRE 10 MS");
    auto frozen = rv;
    frozen.params.values[R::freeze] = 1.0f;
    frozen.params.values[R::decay] = 12.0f;
    CHECK(u::track_fx_summary(frozen, 48000.0) == "FROZEN \xc2\xb7 12 S \xc2\xb7 PRE 10 MS");

    // REVERB's picture: flat to Pre, 0 dB, -60 dB over Decay; the top end
    // dashed over Decay x (1 - 0.95 Damp); frozen a flat hold.
    p = u::track_fx_picture(rv, 120);
    REQUIRE(p.solid.size() == 5);
    const double span = 0.01 + 2.0 * 1.2;
    CHECK(p.solid[1][0] == Approx(0.01 / span));
    CHECK(p.solid[2][1] == 1.0f);
    CHECK(p.solid[3][0] == Approx(2.01 / span));
    CHECK(p.solid[3][1] == 0.0f);
    REQUIRE(p.dashed.size() == 2);
    CHECK(p.dashed[1][0] == Approx((0.01 + 2.0 * (1.0 - 0.95 * 0.4)) / span));
    CHECK(p.dashed[1][0] < p.solid[3][0]);
    REQUIRE(p.guides.size() == 2);
    CHECK(p.guides[0] == Approx(2.0f / 3.0f));
    CHECK(p.caption == "-60 DB IN 2.0 S \xc2\xb7 TOP END DASHED");
    p = u::track_fx_picture(frozen, 120);
    CHECK(p.dashed.empty());
    REQUIRE_FALSE(p.solid.empty());
    CHECK(p.solid.back()[0] == 1.0f);
    CHECK(p.solid.back()[1] == p.solid[2][1]); // flat to the end
    CHECK(p.caption == "FROZEN \xc2\xb7 THE TAIL HOLDS");

    // MIDI learn by slot: the knobs value actions, PING, FREEZE and the
    // switches presses; "tail" is either type's.
    for (const auto* key : {"rate", "feedback", "hp", "lp", "mix", "size", "decay", "pre", "damp", "width"}) {
        TrackFxAction a{TrackFxAction::Kind::fx_control};
        a.slot = 5;
        a.key = key;
        const auto name = u::track_fx_action_name(a);
        INFO(name);
        CHECK(u::parse_track_fx_action(name) == a);
        CHECK(u::is_track_fx_value_action(name));
        CHECK(u::app_action_words(name).known);
    }
    for (const auto* name : {"trackfx_fx6_ping", "trackfx_fx6_freeze", "trackfx_fx6_tail", "trackfx_fx6_ratemode"}) {
        INFO(name);
        CHECK(u::parse_track_fx_action(name));
        CHECK_FALSE(u::is_track_fx_value_action(name));
    }

    // Mod targets in their units.
    const auto dk = static_cast<std::uint8_t>(EffectType::delay);
    const auto rk = static_cast<std::uint8_t>(EffectType::reverb);
    using pun::engine::track_fx_address;
    CHECK(u::mod_target_name(track_fx_address(0, 1, D::free_ms), dk) == "T01 FX2 RATE");
    CHECK(u::mod_target_name(track_fx_address(0, 1, D::feedback), dk) == "T01 FX2 FDBK");
    CHECK(u::mod_target_name(track_fx_address(0, 1, D::hp_hz), dk) == "T01 FX2 HP");
    CHECK(u::mod_target_name(track_fx_address(0, 1, D::lp_hz), dk) == "T01 FX2 LP");
    CHECK(u::mod_target_value_text(track_fx_address(0, 1, D::free_ms), dk, 1.0f) == "2.00 S");
    CHECK(u::mod_target_value_text(track_fx_address(0, 1, D::free_ms), dk, 0.0f) == "1.0 MS");
    CHECK(u::mod_target_value_text(track_fx_address(0, 1, D::feedback), dk, 1.0f) == "95%");
    CHECK(u::mod_target_value_text(track_fx_address(0, 1, D::hp_hz), dk, 0.0f) == "OFF");
    CHECK(u::mod_target_value_text(track_fx_address(0, 1, D::lp_hz), dk, 1.0f) == "OFF");
    CHECK(u::mod_target_value_text(track_fx_address(0, 1, D::lp_hz), dk, 0.5f) == "632 HZ");
    CHECK(u::mod_target_name(track_fx_address(2, 3, R::size), rk) == "T03 FX4 SIZE");
    CHECK(u::mod_target_name(track_fx_address(2, 3, R::decay), rk) == "T03 FX4 DECAY");
    CHECK(u::mod_target_name(track_fx_address(2, 3, R::pre_delay), rk) == "T03 FX4 PRE");
    CHECK(u::mod_target_name(track_fx_address(2, 3, R::damp), rk) == "T03 FX4 DAMP");
    CHECK(u::mod_target_name(track_fx_address(2, 3, R::width), rk) == "T03 FX4 WIDTH");
    CHECK(u::mod_target_value_text(track_fx_address(2, 3, R::decay), rk, 1.0f) == "20.00 S");
    CHECK(u::mod_target_value_text(track_fx_address(2, 3, R::pre_delay), rk, 0.5f) == "100 MS");
    CHECK(u::mod_target_value_text(track_fx_address(2, 3, R::size), rk, 0.5f) == "50%");

    // The demo: two DELAYs and two REVERBs, one frozen.
    const auto demo = u::parse_track_fx_demo("delayreverb");
    REQUIRE(demo);
    CHECK(demo->fx.size() == 4);
}

TEST_CASE("track fx: EQ in the add strip, its gains over their frequencies at 1280 and 1920, readouts, the head, "
          "the response picture, learn and mod target units",
          "[ui][track_fx]")
{
    using Q = pun::engine::EqEffect;
    // The add strip: EQ after DELAY and REVERB, 44 px at least before CANCEL.
    CHECK(pun::ui::track_fx_addable[8] == EffectType::eq);
    CHECK(pun::ui::track_fx_name(EffectType::eq) == "EQ");
    for (const int w : {1096 - 60, 1736 - 60}) {
        const auto add = pun::ui::layout_track_fx_add(Rect{60, 4, w, 72});
        CHECK(add.types[8].w >= 44);
        CHECK(add.types[8].right() <= add.cancel.x);
    }

    // The tiles (ADR 0255): the gains, their frequencies; Low Cut, Mid Q and Mix at 400.
    const auto specs = pun::ui::track_fx_controls(EffectType::eq);
    REQUIRE(specs.size() == 9);
    const char* keys[] = {"lowgain", "midgain", "highgain", "lowfreq", "midfreq", "highfreq", "lowcut", "midq", "mix"};
    for (std::size_t k = 0; k < 9; ++k) {
        CHECK(specs[k].key == keys[k]);
        CHECK(specs[k].kind == pun::ui::TfxCtlKind::tile);
        CHECK(specs[k].second == (k >= 6));
        CHECK_FALSE(specs[k].big);
    }
    CHECK(pun::ui::track_fx_main_count(EffectType::eq) == 6);
    CHECK(pun::ui::track_fx_grid_columns(EffectType::eq) == 3);
    CHECK(pun::ui::track_fx_grid_columns(EffectType::lofi) == 0);

    // 3 x 2 by band in 256 and 141 px slots: each frequency under its gain.
    for (const int width : {1280 - 184, 1920 - 184}) {
        for (const auto h : {BottomHeight::normal, BottomHeight::grown}) {
            INFO(width << " " << static_cast<int>(h));
            const auto l = pun::ui::layout_track_fx(width, h);
            const auto s = pun::ui::layout_track_fx_slot(l.slots[0], EffectType::eq, h);
            for (std::size_t k = 0; k < 6; ++k) {
                REQUIRE_FALSE(s.controls[k].empty());
                CHECK(s.controls[k].w >= 44);
                CHECK(s.controls[k].h >= 62);
                CHECK(inside(s.controls[k], l.slots[0]));
            }
            for (std::size_t band = 0; band < 3; ++band) {
                CHECK(s.controls[band].y == s.controls[0].y);
                CHECK(s.controls[band + 3].x == s.controls[band].x);
                CHECK(s.controls[band + 3].y > s.controls[band].bottom());
            }
            CHECK(s.controls[1].x > s.controls[0].right());
            CHECK(s.controls[2].x > s.controls[1].right());
            for (std::size_t k = 6; k < 9; ++k) {
                CHECK(s.controls[k].empty() == (h != BottomHeight::grown));
                if (h == BottomHeight::grown) {
                    CHECK(s.controls[k].w >= 44);
                    CHECK(s.controls[k].y > s.controls[5].bottom());
                    CHECK(inside(s.controls[k], l.slots[0]));
                    CHECK(s.picture.y > s.controls[k].bottom());
                }
            }
            CHECK(s.picture.empty() == (h != BottomHeight::grown));
            if (h == BottomHeight::grown) {
                CHECK(s.picture.h >= 80);
            }
        }
        const auto f = pun::ui::layout_track_fx(width, BottomHeight::folded);
        for (const auto& r : pun::ui::layout_track_fx_slot(f.slots[0], EffectType::eq, BottomHeight::folded).controls) {
            CHECK(r.empty());
        }
    }

    // Specs, readouts and writes: in their units; the gains bipolar from 0 dB.
    auto eq = slot(EffectType::eq);
    const auto low = ctl(EffectType::eq, "lowgain");
    const auto cut = ctl(EffectType::eq, "lowcut");
    const auto mf = ctl(EffectType::eq, "midfreq");
    const auto q = ctl(EffectType::eq, "midq");
    const auto gain_spec = pun::ui::track_fx_ctl_value_spec(eq, low);
    CHECK(pun::ui::is_bipolar(gain_spec));
    CHECK(gain_spec.min == -18.0f);
    CHECK(gain_spec.max == 18.0f);
    CHECK(gain_spec.def == 0.0f); // a double tap resets to 0 dB
    CHECK(pun::ui::fill_origin(gain_spec) == Approx(0.5f));
    CHECK(pun::ui::track_fx_ctl_value_spec(eq, cut).min == Q::cut_off_hz);
    CHECK(pun::ui::track_fx_ctl_value_spec(eq, cut).max == Q::max_cut_hz);
    CHECK(pun::ui::track_fx_ctl_value_spec(eq, mf).def == Q::default_mid_hz);
    CHECK(pun::ui::track_fx_ctl_value_spec(eq, q).min == Q::min_q);
    CHECK(pun::ui::track_fx_ctl_value_spec(eq, ctl(EffectType::eq, "highfreq")).max == Q::max_high_hz);
    CHECK(pun::ui::track_fx_value_text(eq, low, 4.5f, 48000.0) == std::string("+4.5 DB"));
    CHECK(pun::ui::track_fx_value_text(eq, low, 0.0f, 48000.0) == std::string("0 DB"));
    CHECK(pun::ui::track_fx_value_text(eq, low, -18.0f, 48000.0) == std::string("-18.0 DB"));
    CHECK(pun::ui::fit_tile_text("+4.5 DB", 44) == "+4.5"); // a 141 px slot's tile
    CHECK(pun::ui::fit_tile_text("+4.5 DB", 64) == "+4.5 DB");
    CHECK(pun::ui::fit_tile_text("95HZ", 44) == "95HZ");
    CHECK(pun::ui::track_fx_value_text(eq, cut, 20.0f, 48000.0) == std::string("OFF"));
    CHECK(pun::ui::track_fx_value_text(eq, cut, 95.0f, 48000.0) == std::string("95HZ"));
    CHECK(pun::ui::track_fx_value_text(eq, mf, 1200.0f, 48000.0) == std::string("1.2K"));
    CHECK(pun::ui::track_fx_value_text(eq, mf, 12000.0f, 48000.0) == std::string("12.0K"));
    CHECK(pun::ui::track_fx_value_text(eq, q, 0.7f, 48000.0) == std::string("Q 0.7"));
    CHECK(pun::ui::track_fx_value_text(eq, q, 10.0f, 48000.0) == std::string("Q 10"));
    CHECK(pun::ui::track_fx_set_value(eq, low, 4.5f) == pun::ui::TfxWrites{{Q::low_gain, 4.5f}});
    CHECK(pun::ui::track_fx_set_value(eq, ctl(EffectType::eq, "highgain"), 30.0f) ==
          pun::ui::TfxWrites{{Q::high_gain, 18.0f}}); // clamped
    CHECK(pun::ui::track_fx_set_value(eq, cut, 95.0f) == pun::ui::TfxWrites{{Q::low_cut, 95.0f}});
    CHECK(pun::ui::track_fx_set_value(eq, cut, 20.6f) == pun::ui::TfxWrites{{Q::low_cut, Q::cut_off_hz}}); // OFF
    CHECK(pun::ui::track_fx_set_value(eq, q, 1.4f) == pun::ui::TfxWrites{{Q::mid_q, 1.4f}});
    CHECK(pun::ui::track_fx_set_value(eq, ctl(EffectType::eq, "mix"), 70.0f) ==
          pun::ui::TfxWrites{{pun::ui::mix_index, 0.7f}});
    eq.params.values[Q::mid_freq] = 3200.0f;
    CHECK(pun::ui::track_fx_ctl_state(eq, mf).value == 3200.0f);
    CHECK(pun::ui::track_fx_ctl_state(eq, cut).value == Q::cut_off_hz);

    // The head: "CUT 95HZ · L-3 M+4 H+3"; no CUT while it is OFF.
    CHECK(pun::ui::track_fx_summary(slot(EffectType::eq), 48000.0) == "L0 M0 H0");
    eq.params.values[Q::low_cut] = 95.0f;
    eq.params.values[Q::low_gain] = -3.0f;
    eq.params.values[Q::mid_gain] = 4.0f;
    eq.params.values[Q::high_gain] = 3.0f;
    CHECK(pun::ui::track_fx_summary(eq, 48000.0) == "CUT 95HZ \xc2\xb7 L-3 M+4 H+3");
    eq.on = false;
    CHECK(pun::ui::track_fx_summary(eq, 48000.0) == "OFF \xc2\xb7 CUT 95HZ \xc2\xb7 L-3 M+4 H+3");
    CHECK(pun::ui::track_fx_slot_look(2, slot(EffectType::eq), false, {}, 48000.0).name == "03 EQ");

    // The log axis, 20 Hz .. 20 kHz.
    CHECK(pun::ui::log_axis_x(20.0) == 0.0f);
    CHECK(pun::ui::log_axis_x(20000.0) == Approx(1.0f));
    CHECK(pun::ui::log_axis_x(5.0) == 0.0f);
    CHECK(pun::ui::log_axis_x(std::sqrt(20.0 * 20000.0)) == Approx(0.5f));
    CHECK(pun::ui::log_axis_hz(1.0f / 3.0f) == Approx(200.0));

    // The picture: flat at 0 dB when neutral; else the engine's response at
    // +-18 dB, a dot at each band on the curve, the low cut to the floor.
    auto p = pun::ui::track_fx_picture(slot(EffectType::eq), 192, 120.0, 48000.0);
    CHECK(p.log_axis);
    CHECK(p.caption == "RESPONSE \xc2\xb1" "18 DB");
    REQUIRE(p.a.size() == 192);
    for (const float y : p.a) {
        CHECK(y == Approx(0.5f).margin(1e-6));
    }
    CHECK(p.b.front() == 0.5f);
    REQUIRE(p.grid_x.size() == 3);
    CHECK(p.grid_x[1] == Approx(pun::ui::log_axis_x(1000.0)));
    REQUIRE(p.dots.size() == 3);
    CHECK(p.dots[0][0] == Approx(pun::ui::log_axis_x(Q::default_low_hz)));
    CHECK(p.dots[1][0] == Approx(pun::ui::log_axis_x(Q::default_mid_hz)));
    CHECK(p.dots[2][0] == Approx(pun::ui::log_axis_x(Q::default_high_hz)));
    eq.on = true;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        p = pun::ui::track_fx_picture(eq, 101, 120.0, rate);
        for (std::size_t i = 0; i < p.a.size(); ++i) {
            const double hz = pun::ui::log_axis_hz(static_cast<float>(i) / 100.0f);
            const double db = std::clamp(Q::response_db(eq.params, hz, rate, 1.0f), -18.0, 18.0);
            CHECK(p.a[i] == Approx(0.5 + db / 36.0).margin(1e-5));
        }
    }
    CHECK(p.a.front() == 0.0f); // 20 Hz under a 95 Hz cut: off the floor
    // The mid dot sits on the curve at the bell's frequency.
    CHECK(p.dots[1][1] == Approx(0.5 + Q::response_db(eq.params, 3200.0, 96000.0, 1.0f) / 36.0).margin(1e-5));
    CHECK(p.dots[1][1] > 0.5f);
    // A partial Mix: the blend, as the chain plays it.
    eq.mix = 0.5f;
    p = pun::ui::track_fx_picture(eq, 101, 120.0, 48000.0);
    CHECK(p.a[50] ==
          Approx(0.5 + Q::response_db(eq.params, pun::ui::log_axis_hz(0.5f), 48000.0, 0.5f) / 36.0).margin(1e-5));

    // MIDI learn: value actions with readable words.
    for (const auto* key : keys) {
        TrackFxAction a{TrackFxAction::Kind::fx_control};
        a.slot = 4;
        a.key = key;
        const auto name = pun::ui::track_fx_action_name(a);
        INFO(name);
        CHECK(pun::ui::parse_track_fx_action(name) == a);
        CHECK(pun::ui::is_track_fx_value_action(name));
        CHECK(pun::ui::app_action_words(name).known);
    }
    CHECK(pun::ui::track_fx_action_name(TrackFxAction{TrackFxAction::Kind::fx_control, 1, "midq"}) == "trackfx_fx2_midq");
    CHECK(pun::ui::app_action_words("trackfx_fx2_midq").text.find("MID Q") != std::string::npos);
    CHECK(pun::ui::app_action_words("trackfx_fx2_lowcut").text.find("LOW CUT") != std::string::npos);
    CHECK(pun::ui::app_action_words("trackfx_fx2_highfreq").text.find("HIGH FREQ") != std::string::npos);

    // Mod targets: named by the type, read in Hz, dB and Q; the cut OFF at its bottom.
    const auto kind = static_cast<std::uint8_t>(EffectType::eq);
    const auto at = [](std::size_t param) { return pun::engine::track_fx_address(0, 1, param); };
    CHECK(pun::ui::mod_target_name(at(Q::low_cut), kind) == "T01 FX2 LOW CUT");
    CHECK(pun::ui::mod_target_name(at(Q::mid_q), kind) == "T01 FX2 MID Q");
    CHECK(pun::ui::mod_target_name(pun::engine::track_fx_address(2, 7, Q::high_freq), kind) == "T03 FX8 HIGH FREQ");
    CHECK(pun::ui::mod_target_value_text(at(Q::low_cut), kind, 0.0f) == "OFF");
    CHECK(pun::ui::mod_target_value_text(at(Q::low_cut), kind, 1.0f) == "1.00K HZ");
    CHECK(pun::ui::mod_target_value_text(at(Q::mid_gain), kind, 1.0f) == "+18.0 DB");
    CHECK(pun::ui::mod_target_value_text(at(Q::low_gain), kind, 0.0f) == "-18.0 DB");
    CHECK(pun::ui::mod_target_value_text(at(Q::mid_freq), kind, 1.0f) == "10.0K HZ");
    CHECK(pun::ui::mod_target_value_text(at(Q::low_freq), kind, 0.0f) == "30.0 HZ");
    CHECK(pun::ui::mod_target_value_text(at(Q::mid_q), kind, 0.0f) == "Q 0.30");
    CHECK(pun::ui::mod_target_value_text(at(Q::mid_q), kind, 1.0f) == "Q 10.00");
    CHECK(pun::ui::mod_offset_unit_text(at(Q::mid_gain), kind, 0.5f, 0.25f) == "+9.0 DB");
    CHECK(pun::ui::mod_offset_unit_text(at(Q::low_cut), kind, 0.5f, -1.0f) == "OFF");
    CHECK(pun::ui::mod_offset_unit_text(at(Q::mid_q), kind, 0.0f, 1.0f) == "+9.70 Q");

    // The demo: the head line of ADR 0255 on slot 1.
    const auto demo = pun::ui::parse_track_fx_demo("eq");
    REQUIRE(demo);
    CHECK(demo->fx.size() == 3);
}

TEST_CASE("track fx: COMP in the add strip, one 3 x 2 with KEY at every width, readouts, the head with its GR, "
          "the curve, learn and mod target units",
          "[ui][track_fx]")
{
    // Issue #257 (ADR 0300, 0301).
    using C = pun::engine::CompEffect;
    // The add strip: COMP before GATE (#336), in the dynamics colour, 44 px at least before CANCEL.
    REQUIRE(pun::ui::track_fx_addable.size() == 12);
    CHECK(pun::ui::track_fx_addable[9] == EffectType::comp);
    CHECK(pun::ui::track_fx_name(EffectType::comp) == "COMP");
    CHECK(pun::ui::track_fx_code(EffectType::comp) == "CMP");
    CHECK(pun::ui::track_fx_dynamics(EffectType::comp));
    CHECK_FALSE(pun::ui::track_fx_dynamics(EffectType::eq));
    for (const int w : {1096 - 60, 1736 - 60}) {
        for (const bool paste : {false, true}) {
            const auto add = pun::ui::layout_track_fx_add(Rect{60, 4, w, 72}, paste);
            CHECK(add.types[9].w >= 44);
            CHECK(add.types[9].right() <= add.cancel.x);
        }
    }

    // The controls: THRESH RATIO KEY / ATTACK RELEASE MIX; Makeup, Knee and KEY HPF at 400.
    const auto specs = pun::ui::track_fx_controls(EffectType::comp);
    REQUIRE(specs.size() == 9);
    const char* keys[] = {"thresh", "ratio", "key", "attack", "release", "mix", "makeup", "knee", "keyhpf"};
    for (std::size_t k = 0; k < 9; ++k) {
        INFO(keys[k]);
        CHECK(specs[k].key == keys[k]);
        CHECK(specs[k].kind == (k == 2 ? pun::ui::TfxCtlKind::choice : pun::ui::TfxCtlKind::tile));
        CHECK(specs[k].second == (k >= 6));
        CHECK_FALSE(specs[k].big);
    }
    CHECK(specs[8].label == "Key HPF");
    CHECK(pun::ui::track_fx_main_count(EffectType::comp) == 6);
    CHECK(pun::ui::track_fx_grid_columns(EffectType::comp) == 3);

    // One 3 x 2 in 141 and 256 px slots, the tiles across the slot.
    for (const int width : {1280 - 184, 1920 - 184}) {
        for (const auto h : {BottomHeight::normal, BottomHeight::grown}) {
            INFO(width << " " << static_cast<int>(h));
            const auto l = pun::ui::layout_track_fx(width, h);
            const auto s = pun::ui::layout_track_fx_slot(l.slots[0], EffectType::comp, h);
            for (std::size_t k = 0; k < 6; ++k) {
                REQUIRE_FALSE(s.controls[k].empty());
                CHECK(s.controls[k].w >= 44);
                CHECK(s.controls[k].h >= 62);
                CHECK(inside(s.controls[k], l.slots[0]));
            }
            for (std::size_t c = 0; c < 3; ++c) {
                CHECK(s.controls[c].y == s.controls[0].y);
                CHECK(s.controls[c + 3].x == s.controls[c].x);
                CHECK(s.controls[c + 3].y > s.controls[c].bottom());
            }
            CHECK(s.controls[2].right() > l.slots[0].right() - 8); // across the slot
            for (std::size_t k = 6; k < 9; ++k) {
                CHECK(s.controls[k].empty() == (h != BottomHeight::grown));
                if (h == BottomHeight::grown) {
                    CHECK(s.controls[k].w >= 44);
                    CHECK(s.controls[k].y > s.controls[5].bottom());
                    CHECK(inside(s.controls[k], l.slots[0]));
                    CHECK(s.picture.y > s.controls[k].bottom());
                }
            }
            CHECK(s.picture.empty() == (h != BottomHeight::grown));
            // Panel knobs in reading order (ADR 0275, 0279): KEY a choice among them.
            const auto knobs = pun::ui::track_fx_knob_controls(width, h, 0, EffectType::comp);
            const std::vector<std::size_t> first{0, 1, 2, 3, 4, 5};
            const std::vector<std::size_t> all{0, 1, 2, 3, 4, 5, 6, 7, 8};
            CHECK(knobs == (h == BottomHeight::grown ? all : first));
        }
        const auto f = pun::ui::layout_track_fx(width, BottomHeight::folded);
        for (const auto& r : pun::ui::layout_track_fx_slot(f.slots[0], EffectType::comp, BottomHeight::folded).controls) {
            CHECK(r.empty());
        }
        CHECK(pun::ui::track_fx_knob_controls(width, BottomHeight::folded, 0, EffectType::comp).size() == 6);
    }

    // Specs, readouts and writes: the channel COMP's ranges (Release from
    // 120 ms); KEY HPF in Hz with OFF at its bottom.
    auto comp = slot(EffectType::comp);
    const auto thresh = ctl(EffectType::comp, "thresh");
    const auto ratio = ctl(EffectType::comp, "ratio");
    const auto key = ctl(EffectType::comp, "key");
    const auto attack = ctl(EffectType::comp, "attack");
    const auto release = ctl(EffectType::comp, "release");
    const auto makeup = ctl(EffectType::comp, "makeup");
    const auto knee = ctl(EffectType::comp, "knee");
    const auto hpf = ctl(EffectType::comp, "keyhpf");
    const auto mix = ctl(EffectType::comp, "mix");
    CHECK(pun::ui::track_fx_ctl_value_spec(comp, thresh).min == -60.0f);
    CHECK(pun::ui::track_fx_ctl_value_spec(comp, thresh).max == 0.0f);
    CHECK(pun::ui::track_fx_ctl_value_spec(comp, thresh).def == -18.0f);
    CHECK(pun::ui::track_fx_ctl_value_spec(comp, ratio).max == 20.0f);
    CHECK(pun::ui::track_fx_ctl_value_spec(comp, attack).min == Approx(0.1f));
    CHECK(pun::ui::track_fx_ctl_value_spec(comp, release).def == C::default_release_ms);
    CHECK(pun::ui::track_fx_ctl_value_spec(comp, release).max == 2000.0f);
    CHECK(pun::ui::track_fx_ctl_value_spec(comp, makeup).max == 24.0f);
    CHECK(pun::ui::track_fx_ctl_value_spec(comp, knee).def == 6.0f);
    CHECK(pun::ui::track_fx_ctl_value_spec(comp, hpf).min == C::hpf_off_hz);
    CHECK(pun::ui::track_fx_ctl_value_spec(comp, hpf).max == C::max_hpf_hz);
    CHECK(pun::ui::track_fx_ctl_value_spec(comp, hpf).def == C::hpf_off_hz);
    CHECK(pun::ui::track_fx_ctl_value_spec(comp, mix).def == 100.0f); // a new COMP's Mix is 1 (ADR 0300)
    CHECK(pun::ui::track_fx_value_text(comp, thresh, -18.0f, 48000.0) == std::string("-18.0 DB"));
    CHECK(pun::ui::track_fx_value_text(comp, ratio, 4.0f, 48000.0) == std::string("4.0:1"));
    CHECK(pun::ui::track_fx_value_text(comp, attack, 2.5f, 48000.0) == std::string("2.5MS"));
    CHECK(pun::ui::track_fx_value_text(comp, release, 120.0f, 48000.0) == std::string("120MS"));
    CHECK(pun::ui::track_fx_value_text(comp, release, 1200.0f, 48000.0) == std::string("1.20S"));
    CHECK(pun::ui::track_fx_value_text(comp, makeup, 4.0f, 48000.0) == std::string("+4.0 DB"));
    CHECK(pun::ui::track_fx_value_text(comp, knee, 6.0f, 48000.0) == std::string(" 6.0 DB"));
    CHECK(pun::ui::track_fx_value_text(comp, hpf, 20.0f, 48000.0) == std::string("OFF"));
    CHECK(pun::ui::track_fx_value_text(comp, hpf, 120.0f, 48000.0) == std::string("120HZ"));
    CHECK(pun::ui::fit_tile_text("-18.0 DB", 44) == "-18.0");
    CHECK(pun::ui::track_fx_set_value(comp, thresh, -24.0f) == pun::ui::TfxWrites{{C::thresh, -24.0f}});
    CHECK(pun::ui::track_fx_set_value(comp, ratio, 40.0f) == pun::ui::TfxWrites{{C::ratio, 20.0f}}); // clamped
    CHECK(pun::ui::track_fx_set_value(comp, release, 300.0f) == pun::ui::TfxWrites{{C::release, 300.0f}});
    CHECK(pun::ui::track_fx_set_value(comp, hpf, 120.0f) == pun::ui::TfxWrites{{C::key_hpf, 120.0f}});
    CHECK(pun::ui::track_fx_set_value(comp, hpf, 20.6f) == pun::ui::TfxWrites{{C::key_hpf, C::hpf_off_hz}}); // OFF
    CHECK(pun::ui::track_fx_set_value(comp, mix, 50.0f) == pun::ui::TfxWrites{{pun::ui::mix_index, 0.5f}});
    CHECK(pun::ui::track_fx_set_value(comp, key, 3.0f).empty()); // a choice
    // KEY by its value: 0 SELF, the engine track + 1.
    CHECK(pun::ui::track_fx_ctl_choices(EffectType::comp, key).size() == 17);
    CHECK(pun::ui::track_fx_ctl_choices(EffectType::comp, key)[0] == "SELF");
    CHECK(pun::ui::track_fx_ctl_choices(EffectType::comp, key)[16] == "T16");
    CHECK(pun::ui::track_fx_set_choice(comp, key, 5) == pun::ui::TfxWrites{{C::key, 5.0f}});
    CHECK(pun::ui::track_fx_set_choice(comp, key, 40) == pun::ui::TfxWrites{{C::key, 16.0f}});
    CHECK(pun::ui::track_fx_ctl_state(comp, key).index == 0);
    CHECK(pun::ui::fx_key(comp) == 0);
    comp.params.values[C::key] = 5.0f;
    comp.params.values[C::release] = 300.0f;
    CHECK(pun::ui::track_fx_ctl_state(comp, key).index == 5);
    CHECK(pun::ui::fx_key(comp) == 5);
    CHECK(pun::ui::track_fx_ctl_state(comp, release).value == 300.0f);
    CHECK(pun::ui::track_fx_ctl_state(comp, hpf).value == C::hpf_off_hz);
    CHECK(pun::ui::track_fx_flash_text(comp, key, 48000.0) == "KEY T05");
    CHECK(pun::ui::fx_key(slot(EffectType::eq)) == 0);

    // KEY's list: SELF, the row's tracks in its order (the own one dotted),
    // then the engine tracks not on the row (dotted).
    pun::ui::TrackList row(pun::ui::max_tracks, 4);
    row.rename(0, "KICK_4");
    REQUIRE(row.move(2, -1)); // the row: engine 0, 2, 1, 3
    using S = pun::ui::FxKeyOption::State;
    const auto options = pun::ui::fx_key_options(EffectType::comp, row, 2);
    REQUIRE(options.size() == 17);
    CHECK(options[0].key == 0);
    CHECK(options[0].label == "SELF");
    CHECK(options[0].state == S::pick);
    CHECK(options[1].key == 1);
    CHECK(options[1].label == "T01");
    CHECK(options[1].name == "KICK_4");
    CHECK(options[1].state == S::pick);
    CHECK(options[2].key == 3); // engine track 2, second on the row: this track
    CHECK(options[2].label == "T02");
    CHECK(options[2].state == S::own);
    CHECK(options[3].key == 2);
    CHECK(options[3].label == "T03");
    CHECK(options[3].name == "TRACK 03");
    CHECK(options[3].colour == row.colour(1));
    CHECK(options[4].key == 4);
    for (std::size_t k = 5; k < 17; ++k) {
        CHECK(options[k].key == static_cast<int>(k));
        CHECK(options[k].state == S::unused);
        CHECK(options[k].label.empty());
    }
    CHECK(pun::ui::fx_key_choices(EffectType::comp, row, 2) == std::vector<int>{0, 1, 2, 4});
    CHECK(pun::ui::fx_key_choices(EffectType::comp, pun::ui::TrackList(pun::ui::max_tracks, 1), 0) == std::vector<int>{0});
    CHECK(pun::ui::fx_key_label(0, &row) == "SELF");
    CHECK(pun::ui::fx_key_label(2, &row) == "T03"); // by the row's number
    CHECK(pun::ui::fx_key_label(2, nullptr) == "T02"); // the engine's
    CHECK(pun::ui::fx_key_label(9, &row) == "T09");  // off the row: the engine's
    CHECK(pun::ui::fx_key_hpf_text(20.0f) == "OFF");
    CHECK(pun::ui::fx_key_hpf_text(500.0f) == "500HZ");
    CHECK(pun::ui::fx_gr_text(4.46f) == "GR -4.5");
    CHECK(pun::ui::fx_gr_text(0.0f) == "GR 0.0");
    CHECK(pun::ui::fx_gr_text(0.01f) == "GR 0.0");

    // The head: "4.0:1 · -18.0 DB", the KEY by the row's number; its own
    // track is SELF; the GR live (only a COMP has one; 0 while OFF).
    const auto plain = slot(EffectType::comp);
    CHECK(pun::ui::track_fx_summary(plain, 48000.0) == "4.0:1 \xc2\xb7 -18.0 DB");
    auto keyed = plain;
    keyed.params.values[C::key] = 2.0f;
    CHECK(pun::ui::track_fx_summary(keyed, 48000.0, &row) == "4.0:1 \xc2\xb7 -18.0 DB \xc2\xb7 KEY T03");
    CHECK(pun::ui::track_fx_summary(keyed, 48000.0, &row, 1) == "4.0:1 \xc2\xb7 -18.0 DB"); // its own track
    keyed.on = false;
    CHECK(pun::ui::track_fx_summary(keyed, 48000.0) == "OFF \xc2\xb7 4.0:1 \xc2\xb7 -18.0 DB \xc2\xb7 KEY T02");
    auto look = pun::ui::track_fx_slot_look(0, plain, false, {}, 48000.0, 4.46f, &row);
    CHECK(look.name == "01 COMP");
    CHECK(look.gr);
    CHECK(look.gr_tenths == 45);
    CHECK(pun::ui::track_fx_slot_look(0, keyed, false, {}, 48000.0, 4.46f).gr_tenths == 0); // OFF
    CHECK_FALSE(pun::ui::track_fx_slot_look(0, slot(EffectType::eq), false, {}, 48000.0, 4.0f).gr);

    // The GR folds into the view state by slot, apart from the slot's peak and the channel COMP's.
    {
        pun::ui::ViewState s;
        CHECK((pun::ui::fold_event(s, Event::make_meter(1, 6.5f, 6.0f, 0, MeterEvent::fx_gr(2))) &
               pun::ui::dirty_meters) != 0);
        CHECK(s.tracks[1].fx_gr_db[2] == 6.5f);
        CHECK(s.tracks[1].fx_peak[2][0] == 0.0f);
        CHECK(s.tracks[1].comp_gr_db == 0.0f);
        (void)pun::ui::fold_event(s, Event::make_meter(1, 0.0f, 0.0f, 0, MeterEvent::fx_gr(2)));
        CHECK(s.tracks[1].fx_gr_db[2] == 0.0f);
        (void)pun::ui::fold_event(s, Event::make_meter(1, 3.0f, 2.0f, 0, MeterEvent::fx_gr(7)));
        CHECK(s.tracks[1].fx_gr_db[7] == 3.0f);
    }

    // The picture: the channel COMP's curve with Makeup; Mix blends the dry in.
    auto p = pun::ui::track_fx_picture(plain, 97);
    REQUIRE(p.a.size() == 97);
    CHECK(p.caption == "IN > OUT \xc2\xb7 KNEE 6.0 DB");
    for (std::size_t i = 0; i < p.a.size(); ++i) {
        const float in = -60.0f + 60.0f * static_cast<float>(i) / 96.0f;
        const float out = in - pun::engine::comp_gain_reduction_db(in, -18.0f, 4.0f, 6.0f);
        CHECK(p.a[i] == Approx((out + 60.0f) / 72.0f).margin(1e-5));
        CHECK(p.b[i] == Approx((in + 60.0f) / 72.0f).margin(1e-6));
    }
    CHECK(p.a.front() == Approx(p.b.front())); // under the threshold: 1:1
    CHECK(p.a.back() < p.b.back());
    auto parallel = plain;
    parallel.mix = 0.5f;
    parallel.params.values[C::makeup] = 6.0f;
    p = pun::ui::track_fx_picture(parallel, 97);
    CHECK(p.caption == "IN > OUT \xc2\xb7 KNEE 6.0 DB \xc2\xb7 MIX 50%");
    {
        const float wet = std::pow(10.0f, (6.0f - pun::engine::comp_gain_reduction_db(0.0f, -18.0f, 4.0f, 6.0f)) / 20.0f);
        const float out = 20.0f * std::log10(0.5f * wet + 0.5f);
        CHECK(p.a.back() == Approx((out + 60.0f) / 72.0f).margin(1e-5));
    }

    // The KEY list: in the add strip's room at 220 and 400, two rows of 44 px
    // targets or more between the title and CANCEL; none folded.
    for (const int width : {1280 - 184, 1920 - 184}) {
        for (const auto h : {BottomHeight::normal, BottomHeight::grown}) {
            INFO(width << " " << static_cast<int>(h));
            const auto tab = pun::ui::layout_track_fx(width, h);
            const auto strip = pun::ui::layout_track_fx_strip(tab);
            const auto kl = pun::ui::layout_track_fx_key(strip);
            CHECK(kl.title.x == strip.bar.x);
            CHECK(kl.cancel.right() == strip.bar.right());
            CHECK(kl.hint == strip.note);
            for (std::size_t k = 0; k < kl.options.size(); ++k) {
                CHECK(kl.options[k].w >= 64);
                CHECK(kl.options[k].h >= 60);
                CHECK(kl.options[k].x > kl.title.right());
                CHECK(kl.options[k].right() < kl.cancel.x);
                CHECK(kl.options[k].y >= strip.bar.y);
                CHECK(kl.options[k].bottom() <= strip.heads[0].bottom());
                CHECK(kl.options[k].bottom() < kl.hint.y);
                for (std::size_t j = k + 1; j < kl.options.size(); ++j) {
                    CHECK_FALSE(overlaps(kl.options[k], kl.options[j]));
                }
            }
            CHECK(kl.options[0].y == kl.options[8].y);   // SELF and 8 tracks
            CHECK(kl.options[9].x == kl.options[0].x);   // the other 8 under them
            CHECK(kl.options[9].y > kl.options[0].bottom());
        }
        const auto folded = pun::ui::layout_track_fx_strip(pun::ui::layout_track_fx(width, BottomHeight::folded));
        CHECK(pun::ui::layout_track_fx_key(folded).options[0].empty());
    }

    // The tab's mode: a tap on KEY opens its list; it closes on CANCEL or
    // when the slot no longer holds a COMP.
    pun::engine::FxChainStatus chain;
    chain.slots[2] = slot(EffectType::comp);
    TrackFxUi ui;
    ui.open_key(2);
    CHECK(ui.mode() == TrackFxUi::Mode::key);
    CHECK(ui.strip_slot() == 2);
    ui.validate(chain);
    CHECK(ui.mode() == TrackFxUi::Mode::key);
    CHECK(pun::ui::track_fx_strip_hint(TrackFxUi::Mode::key, chain, 2) ==
          "THE TRACK WHOSE SOUND DRIVES THE COMP IN SLOT 3 \xc2\xb7 DOTTED: NOT IN USE, OR THIS TRACK (SELF)");
    ui.back();
    CHECK(ui.mode() == TrackFxUi::Mode::slots);
    ui.open_key(2);
    chain.slots[2] = slot(EffectType::eq);
    ui.validate(chain);
    CHECK(ui.mode() == TrackFxUi::Mode::slots);
    ui.open_key(4); // an empty slot
    ui.validate(chain);
    CHECK(ui.mode() == TrackFxUi::Mode::slots);

    // MIDI learn: the tiles are value actions; KEY a press (it steps).
    for (const auto* k : keys) {
        TrackFxAction a{TrackFxAction::Kind::fx_control};
        a.slot = 2;
        a.key = k;
        const auto name = pun::ui::track_fx_action_name(a);
        INFO(name);
        CHECK(pun::ui::parse_track_fx_action(name) == a);
        CHECK(pun::ui::is_track_fx_value_action(name) == (std::string_view(k) != "key"));
        CHECK(pun::ui::app_action_words(name).known);
    }
    CHECK(pun::ui::app_action_words("trackfx_fx3_keyhpf").text.find("KEY HPF") != std::string::npos);
    CHECK(pun::ui::app_action_words("trackfx_fx3_thresh").text.find("THRESHOLD") != std::string::npos);

    // Mod targets: named by the type, the channel COMP's units; KEY HPF OFF at its bottom.
    const auto kind = static_cast<std::uint8_t>(EffectType::comp);
    const auto at = [](std::size_t param) { return pun::engine::track_fx_address(0, 1, param); };
    CHECK(pun::ui::mod_target_name(at(C::thresh), kind) == "T01 FX2 THRESH");
    CHECK(pun::ui::mod_target_name(at(C::key_hpf), kind) == "T01 FX2 KEY HPF");
    CHECK(pun::ui::mod_target_name(at(C::release), kind) == "T01 FX2 RELEASE");
    CHECK(pun::ui::mod_target_value_text(at(C::key_hpf), kind, 0.0f) == "OFF");
    CHECK(pun::ui::mod_target_value_text(at(C::key_hpf), kind, 1.0f) == "500 HZ");
    CHECK(pun::ui::mod_target_value_text(at(C::ratio), kind, 1.0f) == "20.0:1");
    CHECK(pun::ui::mod_target_value_text(at(C::thresh), kind, 1.0f) == "0.0 DB");
    CHECK(pun::ui::mod_target_value_text(at(C::release), kind, 1.0f) == "2.00 S");
    CHECK(pun::ui::mod_offset_unit_text(at(C::key_hpf), kind, 0.5f, -1.0f) == "OFF");

    // The demos: a keyed COMP and a parallel one, GR on both heads; the KEY list open.
    const auto demo = pun::ui::parse_track_fx_demo("compfx");
    REQUIRE(demo);
    CHECK(demo->fx.size() == 3);
    CHECK(demo->fx_gr.size() == 2);
    CHECK(demo->mode == TrackFxUi::Mode::slots);
    CHECK(pun::ui::parse_track_fx_demo("compkey")->mode == TrackFxUi::Mode::key);
    pun::ui::ViewState vs;
    pun::ui::demo_track_fx_state(vs, *demo, 1, 0.0);
    CHECK(vs.tracks[1].fx_gr_db[0] == 6.5f);
    CHECK(vs.tracks[1].fx_gr_db[1] == 3.0f);
}

TEST_CASE("track fx: GATE in the add strip, its light over one 3 x 2 at every width, readouts, the KEY with DRY first, "
          "the read-out in the view state, the picture, learn and mod target units",
          "[ui][track_fx]")
{
    // Issue #336 (ADR 0368, 0383).
    using G = pun::engine::GateEffect;
    namespace u = pun::ui;
    const auto gate = slot(EffectType::gate);
    CHECK(u::track_fx_addable[10] == EffectType::gate);
    CHECK(u::track_fx_name(EffectType::gate) == "GATE");
    CHECK(u::track_fx_code(EffectType::gate) == "GTE");
    CHECK(u::track_fx_dynamics(EffectType::gate));
    for (const int w : {1096 - 60, 1736 - 60}) {
        for (const bool paste : {false, true}) {
            const auto add = u::layout_track_fx_add(Rect{60, 4, w, 72}, paste);
            CHECK(add.types.back().w >= 44);
            CHECK(add.types.back().right() <= add.cancel.x);
        }
    }

    // The controls in the order of use; what COMP has too keeps its key and kind.
    const auto specs = u::track_fx_controls(EffectType::gate);
    const char* keys[] = {"thresh", "attack", "hold", "release", "range", "key", "keyhpf", "mix"};
    REQUIRE(specs.size() == std::size(keys));
    for (std::size_t k = 0; k < specs.size(); ++k) {
        INFO(keys[k]);
        CHECK(specs[k].key == keys[k]);
        CHECK(specs[k].kind == (k == 5 ? u::TfxCtlKind::choice : u::TfxCtlKind::tile));
        CHECK(specs[k].second == (k >= 6));
    }
    for (const int width : {1280 - 184, 1920 - 184}) {
        for (const auto h : {BottomHeight::normal, BottomHeight::grown}) {
            INFO(width << " " << static_cast<int>(h));
            const auto l = u::layout_track_fx(width, h);
            const auto s = u::layout_track_fx_slot(l.slots[0], EffectType::gate, h);
            // The light: the slot's width, between the head and the tiles.
            CHECK(s.gate.w == l.slots[0].w);
            CHECK(s.gate.h == u::track_fx::gate_h);
            CHECK(s.gate.y >= s.head.bottom());
            for (std::size_t k = 0; k < specs.size(); ++k) {
                const bool shown = k < 6 || h == BottomHeight::grown;
                CHECK(s.controls[k].empty() == !shown);
                if (shown) {
                    CHECK(s.controls[k].w >= 44);
                    CHECK(s.controls[k].h >= 62); // the label and a 44 px tile
                    CHECK(inside(s.controls[k], l.slots[0]));
                    CHECK_FALSE(overlaps(s.controls[k], s.gate));
                }
            }
            CHECK(s.picture.empty() == (h != BottomHeight::grown));
            // Panel knobs: the order of use.
            const std::vector<std::size_t> first{0, 1, 2, 3, 4, 5};
            const std::vector<std::size_t> all{0, 1, 2, 3, 4, 5, 6, 7};
            CHECK(u::track_fx_knob_controls(width, h, 0, EffectType::gate) == (h == BottomHeight::grown ? all : first));
            // No other type has the light.
            CHECK(u::layout_track_fx_slot(l.slots[0], EffectType::comp, h).gate.empty());
            // The KEY list's 18 places, apart.
            const auto kl = u::layout_track_fx_key(u::layout_track_fx_strip(l));
            REQUIRE(kl.options.size() == 18);
            CHECK(kl.options[17].w >= 64);
            CHECK(kl.options[17].h >= 60);
            CHECK(kl.options[17].right() < kl.cancel.x);
        }
        const auto f = u::layout_track_fx(width, BottomHeight::folded);
        CHECK(u::layout_track_fx_slot(f.slots[0], EffectType::gate, BottomHeight::folded).gate.empty());
    }

    // Ranges, defaults, readouts and writes: the engine's (ADR 0383).
    const auto at_key = [&](const char* k) { return ctl(EffectType::gate, k); };
    const auto spec_is = [&](const char* k, float min, float max, float def) {
        INFO(k);
        const auto s = u::track_fx_ctl_value_spec(gate, at_key(k));
        CHECK(s.min == Approx(min));
        CHECK(s.max == Approx(max));
        CHECK(s.def == Approx(def));
        CHECK(u::track_fx_ctl_state(gate, at_key(k)).value == Approx(def)); // a new GATE
    };
    spec_is("thresh", -80.0f, 0.0f, -30.0f);
    spec_is("attack", 0.1f, 50.0f, 0.5f);
    spec_is("hold", 0.0f, 500.0f, 120.0f);
    spec_is("release", 5.0f, 2000.0f, 60.0f);
    spec_is("range", -80.0f, 0.0f, -80.0f);
    spec_is("keyhpf", 20.0f, 500.0f, 20.0f);
    spec_is("mix", 0.0f, 100.0f, 100.0f);
    const auto text = [&](const char* k, float v) { return u::track_fx_value_text(gate, at_key(k), v, 48000.0).value_or("?"); };
    CHECK(text("thresh", -30.0f) == "-30.0 DB");
    CHECK(text("range", -80.0f) == "-80.0 DB"); // a value, not -INF
    CHECK(text("attack", 0.5f) == "0.5MS");
    CHECK(text("attack", 12.0f) == "12MS");
    CHECK(text("hold", 0.0f) == "0MS");
    CHECK(text("hold", 120.0f) == "120MS");
    CHECK(text("release", 1200.0f) == "1.20S");
    CHECK(text("keyhpf", 20.0f) == "OFF");
    CHECK(text("keyhpf", 120.0f) == "120HZ");
    CHECK(u::track_fx_set_value(gate, at_key("thresh"), -99.0f) == u::TfxWrites{{G::threshold, -80.0f}}); // clamped
    CHECK(u::track_fx_set_value(gate, at_key("hold"), 200.0f) == u::TfxWrites{{G::hold, 200.0f}});
    CHECK(u::track_fx_set_value(gate, at_key("range"), -20.0f) == u::TfxWrites{{G::range, -20.0f}});
    CHECK(u::track_fx_set_value(gate, at_key("keyhpf"), 20.5f) == u::TfxWrites{{G::key_hpf, 20.0f}}); // OFF
    CHECK(u::track_fx_set_value(gate, at_key("mix"), 50.0f) == u::TfxWrites{{u::mix_index, 0.5f}});
    CHECK(u::track_fx_set_value(gate, at_key("key"), 3.0f).empty()); // a choice

    // KEY: DRY (17) by default; DRY first in the list, then COMP's options.
    const auto key = at_key("key");
    CHECK(u::fx_key(gate) == pun::engine::fx_key_dry);
    CHECK(u::track_fx_ctl_state(gate, key).index == 17);
    CHECK(u::track_fx_ctl_choices(EffectType::gate, key).size() == 18);
    CHECK(u::track_fx_ctl_choices(EffectType::gate, key)[17] == "DRY");
    CHECK(u::track_fx_flash_text(gate, key, 48000.0) == "KEY DRY");
    CHECK(u::track_fx_set_choice(gate, key, 17) == u::TfxWrites{{G::key, 17.0f}});
    CHECK(u::track_fx_set_choice(gate, key, 40) == u::TfxWrites{{G::key, 17.0f}});
    CHECK(u::track_fx_set_choice(slot(EffectType::comp), ctl(EffectType::comp, "key"), 17) ==
          u::TfxWrites{{G::key, 16.0f}}); // COMP has no DRY
    u::TrackList row(u::max_tracks, 4);
    row.rename(0, "KICK_4");
    const auto options = u::fx_key_options(EffectType::gate, row, 1);
    const auto comps = u::fx_key_options(EffectType::comp, row, 1);
    REQUIRE(options.size() == u::fx_key_option_count);
    REQUIRE(comps.size() == options.size() - 1);
    CHECK(options[0].key == 17);
    CHECK(options[0].label == "DRY");
    CHECK(options[0].state == u::FxKeyOption::State::pick);
    for (std::size_t k = 0; k < comps.size(); ++k) {
        CHECK(options[k + 1] == comps[k]);
    }
    CHECK(u::fx_key_choices(EffectType::gate, row, 1) == std::vector<int>{17, 0, 1, 3, 4});
    CHECK(u::fx_key_label(17, &row) == "DRY");
    CHECK(u::fx_key_caption(EffectType::gate, options[0]) == "THIS TRACK, NO FX");
    CHECK(u::fx_key_caption(EffectType::gate, options[1]) == "THIS SLOT'S INPUT");
    CHECK(u::fx_key_caption(EffectType::gate, options[2]) == "KICK_4");
    CHECK(u::fx_key_title(EffectType::gate) == "THE SOUND THAT OPENS IT");
    auto own = gate;
    own.params.values[G::key] = 2.0f;
    CHECK(u::fx_key_shown(own, 1) == 0); // its own track is SELF
    CHECK(u::fx_key_shown(own, 0) == 2);
    CHECK(u::fx_key_shown(gate, 1) == 17);

    // The head: the threshold and the KEY, always.
    CHECK(u::track_fx_summary(gate, 48000.0, &row) == "-30.0 DB \xc2\xb7 KEY DRY");
    CHECK(u::track_fx_summary(own, 48000.0, &row, 1) == "-30.0 DB \xc2\xb7 KEY SELF");
    CHECK(u::track_fx_summary(own, 48000.0, &row, 0) == "-30.0 DB \xc2\xb7 KEY T02");

    // The light: OPEN, CLOSED, OFF (the slot OFF or BYPASS); the bar full at RANGE.
    const auto look = [&](const pun::engine::FxSlotStatus& s, bool bypass, float gr, bool open) {
        return u::track_fx_slot_look(1, s, bypass, {}, 48000.0, gr, &row, 0, {}, open);
    };
    auto half = gate;
    half.params.values[G::range] = -20.0f;
    CHECK(look(gate, false, 80.0f, false).gate == u::GateLight::closed);
    CHECK(look(gate, false, 80.0f, false).gate_fill == 1.0f);
    CHECK(look(half, false, 10.0f, false).gate_fill == Approx(0.5f));
    CHECK(look(half, false, 10.0f, false).gr_tenths == 100);
    CHECK(look(gate, false, 0.0f, true).gate == u::GateLight::open);
    CHECK(look(gate, false, 0.0f, true).gate_fill == 0.0f);
    half.params.values[G::range] = 0.0f; // never closes: no division by nothing
    CHECK(look(half, false, 0.0f, false).gate_fill == 0.0f);
    CHECK(look(gate, true, 0.0f, true).gate == u::GateLight::off);
    auto off = gate;
    off.on = false;
    CHECK(look(off, false, 80.0f, false).gate == u::GateLight::off);
    CHECK(look(off, false, 80.0f, false).gate_fill == 0.0f);
    CHECK(look(slot(EffectType::comp), false, 3.0f, false).gate == u::GateLight::none);
    CHECK(u::gate_light_text(u::GateLight::open) == "OPEN");
    CHECK(u::gate_light_text(u::GateLight::closed) == "CLOSED");

    // The read-out folds by slot: the reduction now and the light.
    {
        u::ViewState s;
        CHECK((u::fold_event(s, Event::make_meter(1, 80.0f, 12.0f, 0, MeterEvent::fx_gr(2), true)) & u::dirty_meters) != 0);
        CHECK(s.tracks[1].fx_gr_db[2] == 80.0f);
        CHECK(s.tracks[1].fx_gr_now_db[2] == 12.0f);
        CHECK(s.tracks[1].fx_gate_open[2]);
        CHECK_FALSE(s.tracks[1].fx_gate_open[1]);
        CHECK_FALSE(s.tracks[0].fx_gate_open[2]);
        (void)u::fold_event(s, Event::make_meter(1, 80.0f, 80.0f, 0, MeterEvent::fx_gr(2), false));
        CHECK_FALSE(s.tracks[1].fx_gate_open[2]);
        CHECK(s.tracks[1].fx_gr_now_db[2] == 80.0f);
        (void)u::fold_event(s, Event::make_meter(1, 0.5f, 0.5f, 0, 2)); // the slot's output level leaves it
        CHECK(s.tracks[1].fx_gr_now_db[2] == 80.0f);
    }

    // The picture: closed at RANGE, open at the top, closed again.
    half.params.values[G::range] = -20.0f;
    const auto p = u::track_fx_picture(half, 120);
    CHECK(p.a.empty());
    REQUIRE(p.solid.size() > 4);
    CHECK(p.solid.front()[0] == 0.0f);
    CHECK(p.solid.back()[0] == 1.0f);
    CHECK(p.solid.front()[1] == Approx(0.75f)); // -20 of -80 dB
    CHECK(p.solid.back()[1] == Approx(0.75f));
    float top = 0.0f;
    for (std::size_t i = 0; i < p.solid.size(); ++i) {
        top = std::max(top, p.solid[i][1]);
        CHECK((i == 0 || p.solid[i][0] >= p.solid[i - 1][0]));
    }
    CHECK(top == Approx(1.0f));
    CHECK(p.caption == "GAIN \xc2\xb7 SHUT 190 MS AFTER"); // 10 + HOLD 120 + RELEASE 60

    // The KEY list's words, and that it stays open on a GATE.
    pun::engine::FxChainStatus chain;
    chain.slots[2] = gate;
    CHECK(u::track_fx_strip_hint(TrackFxUi::Mode::key, chain, 2) ==
          "DRY: THIS TRACK BEFORE ALL ITS EFFECTS \xc2\xb7 SELF: WHAT COMES INTO SLOT 3, EFFECTS BEFORE IT INCLUDED");
    TrackFxUi ui;
    ui.open_key(2);
    ui.validate(chain);
    CHECK(ui.mode() == TrackFxUi::Mode::key);
    chain.slots[2] = slot(EffectType::eq);
    ui.validate(chain);
    CHECK(ui.mode() == TrackFxUi::Mode::slots);

    // MIDI learn: the tiles are value actions, KEY a press; every word known.
    for (const auto* k : keys) {
        TrackFxAction a{TrackFxAction::Kind::fx_control};
        a.slot = 2;
        a.key = k;
        const auto name = u::track_fx_action_name(a);
        INFO(name);
        CHECK(u::parse_track_fx_action(name) == a);
        CHECK(u::is_track_fx_value_action(name) == (std::string_view(k) != "key"));
        CHECK(u::app_action_words(name).known);
    }

    // Mod targets, in their units.
    const auto kind = static_cast<std::uint8_t>(EffectType::gate);
    const auto at = [](std::size_t param) { return pun::engine::track_fx_address(0, 1, param); };
    CHECK(u::mod_target_name(at(G::hold), kind) == "T01 FX2 HOLD");
    CHECK(u::mod_target_value_text(at(G::threshold), kind, 0.0f) == "-80.0 DB");
    CHECK(u::mod_target_value_text(at(G::range), kind, 1.0f) == "0.0 DB");

    // The demos.
    const auto demo = u::parse_track_fx_demo("gatefx");
    REQUIRE(demo);
    CHECK(demo->fx.size() == 4);
    CHECK(u::parse_track_fx_demo("gatekey")->mode == TrackFxUi::Mode::key);
    u::ViewState vs;
    u::demo_track_fx_state(vs, *demo, 1, 0.0);
    CHECK_FALSE(vs.tracks[1].fx_gate_open[1]);
    CHECK(vs.tracks[1].fx_gr_now_db[1] == 80.0f);
    u::demo_track_fx_state(vs, *u::parse_track_fx_demo("gateopen"), 2, 0.0);
    CHECK(vs.tracks[2].fx_gate_open[1]);
}

TEST_CASE("track fx: CHOP in the add strip, its 16 steps over its tiles at both sizes and heights, readouts, learn, "
          "units, demos",
          "[ui][track_fx][chop]")
{
    // Issue #338 (ADR 0369, 0387).
    using C = pun::engine::ChopEffect;
    namespace u = pun::ui;
    const auto chop = slot(EffectType::chop);
    CHECK(u::track_fx_addable.back() == EffectType::chop);
    CHECK(u::track_fx_name(EffectType::chop) == "CHOP");
    CHECK(u::track_fx_code(EffectType::chop) == "CHP");
    for (const int w : {1096 - 60, 1736 - 60}) {
        for (const bool paste : {false, true}) {
            const auto add = u::layout_track_fx_add(Rect{60, 4, w, 72}, paste);
            REQUIRE(add.types.size() == 12);
            CHECK(add.types.back().w >= 44);
            CHECK(add.types.back().right() <= add.cancel.x);
        }
    }

    const auto specs = u::track_fx_controls(EffectType::chop);
    const char* keys[] = {"rate", "pattern", "depth", "swing", "smooth", "mix"};
    REQUIRE(specs.size() == std::size(keys));
    for (std::size_t k = 0; k < specs.size(); ++k) {
        CHECK(specs[k].key == keys[k]);
        CHECK(specs[k].kind == u::TfxCtlKind::tile);
    }
    for (const int width : {1280 - 184, 1920 - 184}) {
        for (const auto h : {BottomHeight::normal, BottomHeight::grown}) {
            INFO(width << " " << static_cast<int>(h));
            const bool wide = width > 1500;
            const bool grown = h == BottomHeight::grown;
            const auto l = u::layout_track_fx(width, h);
            const auto s = u::layout_track_fx_slot(l.slots[0], EffectType::chop, h);
            CHECK(inside(s.steps, l.slots[0]));
            CHECK(s.steps.y >= s.head.bottom());
            const auto g = u::layout_chop_grid(s.steps, 2);
            CHECK(g.columns == 8);
            CHECK(g.paint == wide); // at 1280 a touch opens the big ones
            for (std::size_t k = 0; k < u::chop_steps; ++k) {
                CHECK(g.cell[k].h >= 44);
                CHECK(g.cell[k].w >= (wide ? 28 : 14));
                CHECK(inside(g.cell[k], s.steps));
                CHECK(inside(g.tick[k], s.steps));
                CHECK(g.cell[k].y == g.cell[k < 8 ? 0 : 8].y);
                CHECK((k % 8 == 0 || g.cell[k].x >= g.cell[k - 1].right()));
            }
            CHECK(g.cell[8].y >= g.tick[0].bottom());
            for (std::size_t k = 0; k < specs.size(); ++k) {
                INFO(keys[k]);
                const bool shown = grown || k < (wide ? 4u : 3u);
                CHECK(s.controls[k].empty() == !shown);
                if (shown) {
                    CHECK(s.controls[k].w >= 44);
                    CHECK(s.controls[k].h >= 62);
                    CHECK(inside(s.controls[k], l.slots[0]));
                    CHECK_FALSE(overlaps(s.controls[k], s.steps));
                }
            }
            CHECK(s.picture.empty() == !grown);
            const auto knobs = u::track_fx_knob_controls(width, h, 0, EffectType::chop);
            REQUIRE(knobs.size() == (grown ? 6u : wide ? 4u : 3u));
            for (std::size_t k = 0; k < knobs.size(); ++k) {
                CHECK(knobs[k] == k); // the order of use
            }
            CHECK(u::layout_track_fx_slot(l.slots[0], EffectType::gate, h).steps.empty());

            // The big steps: every one a finger wide, the patterns and DONE
            // over them, all the other tiles under them.
            const auto b = u::layout_track_fx_steps(l);
            const auto bg = u::layout_chop_grid(b.steps, 1);
            CHECK(bg.columns == 16);
            CHECK(bg.paint);
            CHECK(bg.cell[15].right() <= l.end.right());
            for (const auto& c : bg.cell) {
                CHECK(c.w >= 44);
                CHECK(c.h >= 44);
            }
            for (std::size_t k = 0; k < b.patterns.size(); ++k) {
                CHECK(b.patterns[k].w >= 64);
                CHECK(b.patterns[k].h >= 44);
                CHECK_FALSE(overlaps(b.patterns[k], b.steps));
                CHECK((k == 0 || b.patterns[k].x > b.patterns[k - 1].right()));
            }
            CHECK(b.patterns.back().right() < b.done.x);
            CHECK(b.done.w >= 64);
            for (std::size_t k = 0; k < b.controls.size(); ++k) {
                CHECK(b.controls[k].empty() == (k == 1)); // PATTERN: the row on top
                if (k != 1) {
                    CHECK(b.controls[k].w >= 44);
                    CHECK(b.controls[k].h == 62);
                    CHECK(b.controls[k].y >= b.steps.bottom());
                    CHECK(b.controls[k].bottom() <= l.end.bottom());
                }
            }
        }
        const auto f = u::layout_track_fx(width, BottomHeight::folded);
        CHECK(u::layout_track_fx_slot(f.slots[0], EffectType::chop, BottomHeight::folded).steps.empty());
        CHECK(u::layout_track_fx_steps(f).steps.empty());
    }

    // Ranges, defaults, readouts and writes: the engine's.
    const auto at_key = [&](const char* k) { return ctl(EffectType::chop, k); };
    const auto spec_is = [&](const char* k, float min, float max, float def) {
        INFO(k);
        const auto s = u::track_fx_ctl_value_spec(chop, at_key(k));
        CHECK(s.min == Approx(min));
        CHECK(s.max == Approx(max));
        CHECK(s.def == Approx(def));
        CHECK(u::track_fx_ctl_state(chop, at_key(k)).value == Approx(def)); // a new CHOP
    };
    spec_is("rate", 0.0f, 5.0f, 2.0f);
    spec_is("pattern", 0.0f, 8.0f, 1.0f);
    spec_is("depth", 0.0f, 100.0f, 100.0f);
    spec_is("swing", 0.0f, 75.0f, 0.0f);
    spec_is("smooth", 0.5f, 50.0f, 5.0f);
    spec_is("mix", 0.0f, 100.0f, 100.0f);
    const auto text = [&](const char* k, float v) { return u::track_fx_value_text(chop, at_key(k), v, 48000.0).value_or("?"); };
    for (int k = 0; k < C::rate_count; ++k) {
        CHECK(text("rate", static_cast<float>(k)) == C::rate_name(k));
    }
    CHECK(text("rate", 1.6f) == C::rate_name(2)); // between two, the nearest
    CHECK(text("pattern", 0.0f) == "USER");
    CHECK(text("pattern", 5.0f) == "TRESILLO");
    CHECK(text("depth", 62.0f) == "62%");
    CHECK(text("swing", 33.0f) == "33%");
    CHECK(text("smooth", 5.0f) == "5.0MS");
    CHECK(text("smooth", 12.0f) == "12MS");
    CHECK(u::chop_pattern_short(5) == "TRESI");
    CHECK(u::chop_pattern_short(0) == "USER");
    CHECK(u::track_fx_set_value(chop, at_key("rate"), 3.4f) == u::TfxWrites{{C::rate, 3.0f}});
    CHECK(u::track_fx_set_value(chop, at_key("pattern"), 99.0f) == u::TfxWrites{{C::pattern, 8.0f}});
    CHECK(u::track_fx_set_value(chop, at_key("depth"), 50.0f) == u::TfxWrites{{C::depth, 0.5f}});
    CHECK(u::track_fx_set_value(chop, at_key("swing"), 75.0f) == u::TfxWrites{{C::swing, 0.75f}});
    CHECK(u::track_fx_set_value(chop, at_key("smooth"), 10.0f) == u::TfxWrites{{C::smooth, 10.0f}});
    CHECK(u::track_fx_set_value(chop, at_key("mix"), 50.0f) == u::TfxWrites{{u::mix_index, 0.5f}});

    // The head.
    auto s = chop;
    s.params.values[C::pattern] = 6.0f;
    CHECK(u::track_fx_summary(s, 48000.0) == "1/16 \xc2\xb7 TRANCE");
    s.params.values[C::depth] = 0.62f;
    CHECK(u::track_fx_summary(s, 48000.0) == "1/16 \xc2\xb7 TRANCE \xc2\xb7 62%");

    // MIDI learn: the tiles are values, a step a press, pinned or not.
    for (const auto* k : keys) {
        TrackFxAction a{TrackFxAction::Kind::fx_control};
        a.slot = 1;
        a.key = k;
        const auto name = u::track_fx_action_name(a);
        INFO(name);
        CHECK(u::parse_track_fx_action(name) == a);
        CHECK(u::is_track_fx_value_action(name));
        CHECK(u::app_action_words(name).known);
    }
    for (std::size_t k = 0; k < u::chop_steps; ++k) {
        TrackFxAction a{TrackFxAction::Kind::fx_step};
        a.slot = 1;
        a.step = k;
        const auto name = u::track_fx_action_name(a);
        INFO(name);
        CHECK(u::parse_track_fx_action(name) == a);
        CHECK_FALSE(u::is_track_fx_value_action(name));
        CHECK(u::app_action_words(name).known);
        a.track = 2;
        CHECK(u::parse_track_fx_action(u::track_fx_action_name(a)) == a);
    }
    CHECK(u::parse_track_fx_action("trackfx_fx2_step_05")->step == 4);
    CHECK_FALSE(u::parse_track_fx_action("trackfx_fx2_step_00"));
    CHECK_FALSE(u::parse_track_fx_action("trackfx_fx2_step_17"));
    CHECK_FALSE(u::parse_track_fx_action("trackfx_fx2_step_5"));

    // The big steps stay open on a CHOP only; a tap on DONE closes them.
    pun::engine::FxChainStatus chain;
    chain.slots[2] = chop;
    TrackFxUi ui;
    ui.open_steps(2);
    ui.validate(chain);
    CHECK(ui.mode() == TrackFxUi::Mode::steps);
    CHECK(ui.strip_slot() == 2);
    ui.back();
    CHECK(ui.mode() == TrackFxUi::Mode::slots);
    ui.open_steps(2);
    chain.slots[2] = slot(EffectType::gate);
    ui.validate(chain);
    CHECK(ui.mode() == TrackFxUi::Mode::slots);

    // The demos.
    REQUIRE(u::parse_track_fx_demo("chopfx"));
    CHECK(u::parse_track_fx_demo("chopfx")->chops.size() == 4);
    CHECK(u::parse_track_fx_demo("chopsteps")->mode == TrackFxUi::Mode::steps);
    CHECK(u::parse_track_fx_demo("chopmod")->strip == 2);
}

TEST_CASE("track fx: CHOP's steps edited in USER and from a preset, painted with a drag, what they show in 3/4, under "
          "a modulator and while they play, its picture",
          "[ui][track_fx][chop]")
{
    using C = pun::engine::ChopEffect;
    namespace u = pun::ui;
    auto s = slot(EffectType::chop); // PULSE
    const auto apply = [&](const u::TfxWrites& w) {
        for (const auto& [param, v] : w) {
            s.params.values[param] = v;
        }
    };
    // From a preset: its steps with the edit, then PATTERN to USER.
    const auto pulse = C::preset_steps(1);
    const auto edited = static_cast<std::uint16_t>(pulse ^ 2u);
    const auto first = u::track_fx_set_steps(s, edited);
    CHECK(first == u::TfxWrites{{C::steps, static_cast<float>(edited)}, {C::pattern, 0.0f}});
    CHECK(u::track_fx_set_steps(s, pulse).empty()); // nothing changed: it stays the preset
    apply(first);
    CHECK(C::steps_of(s.params) == edited);
    CHECK(u::track_fx_summary(s, 48000.0) == "1/16 \xc2\xb7 USER");
    // In USER: the steps only.
    CHECK(u::track_fx_set_steps(s, 0xffff) == u::TfxWrites{{C::steps, 65535.0f}});
    CHECK(u::track_fx_set_steps(s, 0) == u::TfxWrites{{C::steps, 0.0f}});
    CHECK(u::track_fx_set_steps(slot(EffectType::gate), 3).empty());

    // Painting: the press turns its step over, the drag gives that to every
    // step it passes, the ones a fast swipe jumps over too.
    const auto g = u::layout_chop_grid(Rect{0, 0, 960, 60}, 1);
    const auto x = [&](std::size_t k) { return g.cell[k].x + g.cell[k].w / 2; };
    u::ChopPainter p;
    std::uint16_t bits = 0b0000'0000'0000'0100; // step 3 on
    bits = p.press(g, bits, x(0), 20);
    CHECK(bits == 0b101);
    bits = p.drag(g, bits, x(5), 20); // a swipe over 2..6: 3 stays on
    CHECK(bits == 0b11'1111);
    bits = p.drag(g, bits, x(5), 20);
    CHECK(bits == 0b11'1111);
    p.release();
    CHECK_FALSE(p.down());
    bits = p.press(g, bits, x(4), 20); // an on step: off, and so the drag
    bits = p.drag(g, bits, x(2), 20);
    CHECK(bits == 0b10'0011);
    bits = p.drag(g, bits, -50, 20); // past the edge: the first step
    CHECK(bits == 0b10'0000);
    p.release();
    const auto two = u::layout_chop_grid(Rect{0, 0, 256, 98}, 2);
    CHECK(u::chop_step_at(two, two.cell[11].x + 2, two.cell[11].y + 2) == std::size_t{11});
    CHECK_FALSE(u::chop_step_at(u::ChopGridLayout{}, 3, 3));

    // What they show: 4/4 at 1/16 all play, a mark each beat; 3/4 12 play.
    auto v = u::chop_view(s, {3, C::steps_of(s.params)}, 4);
    CHECK(v.loop == 16);
    CHECK(v.beat_steps == 4);
    CHECK(v.step == 3);
    CHECK_FALSE(v.modulated);
    CHECK(v.own == edited);
    CHECK(v.playing == edited);
    v = u::chop_view(s, {3, 0}, 3);
    CHECK(v.loop == 12);
    CHECK(v.used(11));
    CHECK_FALSE(v.used(12));
    s.params.values[C::rate] = 3.0f; // 1/16T: 6 a beat
    CHECK(u::chop_view(s, {}, 4).beat_steps == 6);
    s.params.values[C::rate] = 1.0f; // 1/8T: 3 a beat, 12 in a bar
    CHECK(u::chop_view(s, {}, 4).beat_steps == 3);
    CHECK(u::chop_view(s, {}, 4).loop == 12);
    s.params.values[C::rate] = 2.0f;

    // Modulated: the pattern playing beside the player's own; RATE's marks.
    v = u::chop_view(s, {2, C::preset_steps(7)}, 4, 7, 0);
    CHECK(v.modulated);
    CHECK(v.pattern == 7);
    CHECK(v.own == edited);
    CHECK(v.playing == C::preset_steps(7));
    CHECK(v.beat_steps == 2); // 1/8
    // OFF: no step sounds.
    s.on = false;
    CHECK(u::chop_view(s, {2, 0}, 4).step == -1);
    s.on = true;
    const auto view = u::chop_view(s, {2, C::steps_of(s.params)}, 4);
    CHECK(u::track_fx_slot_look(0, s, false, {}, 48000.0, 0.0f, nullptr, 0, {}, false, &view).chop->step == 2);
    CHECK(u::track_fx_slot_look(0, s, true, {}, 48000.0, 0.0f, nullptr, 0, {}, false, &view).chop->step == -1);
    CHECK_FALSE(u::track_fx_slot_look(0, slot(EffectType::gate), false, {}, 48000.0, 0.0f, nullptr, 0, {}, false, &view).chop);

    // The picture: the gain over a bar, DEPTH deep, off steps low.
    s.params.values[C::pattern] = 1.0f;
    s.params.values[C::depth] = 0.6f;
    const auto pic = u::track_fx_picture(s, 120, 120.0);
    CHECK(pic.caption == "GAIN \xc2\xb7 1 BAR");
    CHECK(pic.grid_x.size() == 3);
    REQUIRE(pic.solid.size() > 16);
    CHECK(pic.solid.front()[0] == 0.0f);
    CHECK(pic.solid.back()[0] == Approx(1.0f));
    float low = 1.0f;
    float high = 0.0f;
    for (std::size_t i = 0; i < pic.solid.size(); ++i) {
        low = std::min(low, pic.solid[i][1]);
        high = std::max(high, pic.solid[i][1]);
        CHECK((i == 0 || pic.solid[i][0] >= pic.solid[i - 1][0]));
    }
    CHECK(low == Approx(0.4f));
    CHECK(high == Approx(1.0f));
    s.params.values[C::rate] = 0.0f; // 1/8: 16 steps are 2 bars
    CHECK(u::track_fx_picture(s, 120, 120.0).caption == "GAIN \xc2\xb7 2 BARS");
}

TEST_CASE("track fx: edits through the view model reach the engine; slots stay where they are", "[ui][track_fx]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        return model.update(now);
    };
    frame();
    REQUIRE(model.track_fx().track == 0);
    CHECK(pun::ui::track_fx_count(model.track_fx().chain) == 0);
    CHECK(model.track_fx().sample_rate == 48000.0);

    // Into the slot asked for: a hole stays (0060: slots never move).
    CHECK(model.set_track_fx(0, 2, EffectType::filter));
    CHECK(model.track_fx().chain.slots[2].type == EffectType::filter); // at once
    CHECK(model.track_fx().chain.slots[0].type == EffectType::none);
    CHECK(model.set_track_fx(0, 0, EffectType::tremolo));
    CHECK_FALSE(model.set_track_fx(0, 0, EffectType::none));
    CHECK_FALSE(model.set_track_fx(0, 8, EffectType::tremolo)); // the engine's 8 slots (ADR 0245)
    CHECK(model.set_track_fx(0, 7, EffectType::tremolo));       // slot 8: there, though the tab shows 4 (#219)
    CHECK(engine.track_fx(0).slots[7].type == EffectType::tremolo);
    CHECK(model.remove_track_fx(0, 7));
    // ON, Mix, a parameter, BYPASS.
    CHECK(model.set_track_fx_on(0, 2, false));
    CHECK_FALSE(engine.track_fx(0).slots[2].on);
    CHECK(model.set_track_fx_mix(0, 2, 0.4f));
    CHECK(engine.track_fx(0).slots[2].mix == 0.4f);
    CHECK(model.set_track_fx_param(0, 2, FilterEffect::cutoff, 2400.0f));
    CHECK(engine.track_fx(0).slots[2].params.values[FilterEffect::cutoff] == 2400.0f);
    CHECK(model.set_track_fx_bypass(0, true));
    CHECK(model.track_fx().chain.bypass);
    CHECK_FALSE(model.set_track_fx_param(0, 2, 0, std::nanf("")));
    // MOVE swaps with the neighbour, empty or not; DUPLICATE goes right after.
    CHECK(model.move_track_fx(0, 2, +1));
    CHECK(engine.track_fx(0).slots[3].type == EffectType::filter);
    CHECK(engine.track_fx(0).slots[2].type == EffectType::none);
    CHECK(model.duplicate_track_fx(0, 0));
    auto c = engine.track_fx(0);
    CHECK(c.slots[1].type == EffectType::tremolo);
    CHECK(c.slots[3].type == EffectType::filter);
    CHECK(model.remove_track_fx(0, 1));
    CHECK(engine.track_fx(0).slots[1].type == EffectType::none);
    CHECK(engine.track_fx(0).slots[3].type == EffectType::filter); // nothing moved
    // Issue #219: a swap across the pages as the engine's neighbour moves
    // (TREMOLO in 1, FILTER in 4, a LO-FI into 7): 1 and 7 trade places.
    CHECK(model.set_track_fx(0, 6, EffectType::lofi));
    for (const auto& [s, dir] : pun::ui::track_fx_swap_moves(model.track_fx().chain, 0, 6)) {
        CHECK(model.move_track_fx(0, s, dir));
    }
    c = engine.track_fx(0);
    CHECK(c.slots[0].type == EffectType::lofi);
    CHECK(c.slots[6].type == EffectType::tremolo);
    CHECK(c.slots[3].type == EffectType::filter);
    CHECK(c.slots[1].type == EffectType::none);
    CHECK(model.track_fx().chain.slots[6].type == EffectType::tremolo);
    CHECK(model.remove_track_fx(0, 6));
    CHECK(model.remove_track_fx(0, 0));
    CHECK(model.set_track_fx(0, 0, EffectType::tremolo));

    // COMP, the channel, CUE.
    CHECK(model.set_track_comp_on(0, true));
    CHECK(model.set_track_comp_auto(0, true));
    CHECK(model.set_track_comp_param(0, CompParam::threshold, -30.0f));
    CHECK(engine.track_comp(0).on);
    CHECK(engine.track_comp(0).auto_makeup);
    CHECK(model.track_fx().comp.params[static_cast<std::size_t>(CompParam::threshold)] == -30.0f);
    CHECK(model.track_fx().comp.makeup_applied_db > 0.0f); // AUTO's
    CHECK(model.set_track_level(0, -6.0f));
    CHECK(model.set_track_pan(0, -0.5f));
    CHECK(model.set_track_mute(0, true));
    CHECK(engine.track_channel(0).level_db == -6.0f);
    CHECK(engine.track_channel(0).pan == -0.5f);
    CHECK(model.track_fx().channel.mute);
    CHECK(model.set_track_cue(0, true));
    CHECK(engine.track_cue(0));
    CHECK(model.track_fx().cue);
    CHECK_FALSE(model.track_fx().cue_live); // no device: the pair is not live (0093)
    // SOLO (issue #177): the tab shows the track's and whether another's
    // silences it.
    CHECK(model.set_track_solo(1, true));
    CHECK(model.track_fx().any_solo);
    CHECK_FALSE(model.track_fx().solo);
    CHECK(model.set_track_solo(0, true));
    CHECK(model.track_fx().solo);
    CHECK(engine.track_solo(0));
    CHECK(model.set_track_solo(0, false));
    CHECK(model.set_track_solo(1, false));
    CHECK_FALSE(model.track_fx().any_solo);

    // A change made elsewhere (the utility window) shows at the next update.
    frame();
    REQUIRE(engine.set_track_pan(0, 0.75f));
    CHECK((frame() & pun::ui::dirty_track_fx) != 0);
    CHECK(model.track_fx().channel.pan == 0.75f);
    CHECK((frame() & pun::ui::dirty_track_fx) == 0);

    // CLIP: lit until tapped.
    REQUIRE(engine.set_track_mute(0, false));
    auto& t = const_cast<pun::ui::ViewState&>(model.state()).tracks[0];
    t.clip_latched = true;
    model.clear_track_clip(0);
    CHECK_FALSE(model.state().tracks[0].clip_latched);

    // Another track selected: its channel (empty chain).
    REQUIRE(model.select_track(1));
    frame();
    frame();
    CHECK(model.track_fx().track == 1);
    CHECK(pun::ui::track_fx_count(model.track_fx().chain) == 0);
    CHECK(pun::ui::track_fx_count(model.track_fx_of(0).chain) == 2);
    CHECK(model.track_fx_of(0).cue);
}
