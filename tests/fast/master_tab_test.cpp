// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The MASTER tab (issue #87), the plain part: the layout at 1280 / 1920 /
// 2560 and 64 / 220 / 400 (44 px targets, inside the block, nothing
// overlapping; what each height shows), the knobs' ranges and readouts, the
// heads' lines, the GR segments, the cue list and the output picker's
// choices, the pictures at 400, MIDI learn's names, MASTER's last 8 bars
// folded into the view state, the demo states; and end to end with an
// engine: every knob and switch through the view model to the engine's
// master chain, fader, CUE and click calls (no returns since ADR 0245,
// issue #221; the layout is ADR 0248's), the cue list and ALL TO MAIN, the outputs reported, and a change
// made elsewhere seen by the poll. Issue #226 (ADR 0255): VIEW: SPECTRUM in
// the cue block's place (44 px chips, nothing else moving, none at 64), the
// overlay (4 tracks, a 5th refused), the taps wanted only while it shows,
// the learn names.

#include <pun/engine/engine.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/master_tab.hpp>
#include <pun/ui/view_model.hpp>
#include <pun/ui/view_state.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>
#include <vector>

using Catch::Approx;
using pun::engine::CompParam;
using pun::engine::Event;
using pun::engine::LimitParam;
using pun::engine::MeterEvent;
using pun::ui::BottomHeight;
using pun::ui::MasterAction;
using pun::ui::MasterCtl;
using pun::ui::MasterSwitch;
using pun::ui::MasterUi;
using pun::ui::OutputsView;
using pun::ui::Rect;

namespace {

bool overlaps(const Rect& a, const Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

bool inside(const Rect& inner, const Rect& outer)
{
    return inner.x >= outer.x && inner.y >= outer.y && inner.right() <= outer.right() && inner.bottom() <= outer.bottom();
}

const Rect& ctl(const pun::ui::MasterLayout& l, MasterCtl c)
{
    return l.ctl[static_cast<std::size_t>(c)];
}

const Rect& sw(const pun::ui::MasterLayout& l, MasterSwitch s)
{
    return l.sw[static_cast<std::size_t>(s)];
}

struct Fixture {
    pun::engine::Engine engine;
    pun::ui::ViewModel model;
    double now = 0.0;
    Fixture() : model(engine, [this](const pun::engine::Command& c) { return engine.push_command(c); })
    {
        engine.prepare(48000.0, 512);
        update();
    }
    std::uint32_t update()
    {
        now += 20.0;
        return model.update(now);
    }
    const pun::ui::ViewModel::MasterTabView& v() const { return model.master_tab(); }
};

} // namespace

TEST_CASE("master: the tab fits 44 px targets at 1280, 1920 and 2560 and every height", "[ui][master]")
{
    using pun::ui::MasterLayout;
    using pun::ui::MasterSection;
    for (const int frame_w : {1280, 1920, 2560}) {
        const int w = frame_w - pun::ui::frame::switcher_width; // the bottom row's content
        const bool wide = w >= pun::ui::master::wide_min;       // 1920 and 2560
        for (const auto h : {BottomHeight::folded, BottomHeight::normal, BottomHeight::grown}) {
            INFO("width " << w << ", height " << static_cast<int>(h));
            const auto l = pun::ui::layout_master(w, h);
            const Rect block{0, 0, w, static_cast<int>(h)};
            const bool folded = h == BottomHeight::folded;
            const bool grown = h == BottomHeight::grown;
            const auto section = [&](MasterSection s) { return l.section[static_cast<std::size_t>(s)]; };
            // Pressable parts: 44 px or more, inside the block.
            std::vector<Rect> press{l.comp_head, l.limit_head, l.cue_list, l.panic, l.height_tile};
            if (folded) {
                press.push_back(l.meter); // also the CLIP tap
            } else {
                CHECK(inside(l.meter, block)); // a meter; CLIP is its own tile
                press.push_back(l.clip);
                press.push_back(l.main_out);
                press.push_back(l.cue_out);
                press.push_back(l.cue_clear);
            }
            for (const auto& r : l.ctl) {
                if (!r.empty()) {
                    press.push_back(r);
                }
            }
            for (const auto& r : l.sw) {
                if (!r.empty()) {
                    press.push_back(r);
                }
            }
            for (const auto& r : press) {
                CHECK(inside(r, block));
                CHECK(r.w >= 44);
                CHECK(r.h >= 44);
            }
            // Nothing overlaps (the folded meter is also the CLIP tap); VIEW's
            // place (issue #226) is kept clear too.
            std::vector<Rect> all = press;
            if (!folded) {
                all.push_back(l.meter);
            }
            for (const auto& r : {l.comp_gr, l.limit_gr, l.limit_latency, l.comp_curve, l.comp_history, l.limit_history,
                                  l.history, l.click_title, l.arrow, l.view}) {
                if (!r.empty()) {
                    CHECK(inside(r, block));
                    all.push_back(r);
                }
            }
            if (folded) {
                std::erase(all, l.clip);
            }
            for (std::size_t a = 0; a < all.size(); ++a) {
                for (std::size_t b = a + 1; b < all.size(); ++b) {
                    INFO("parts " << a << " and " << b);
                    CHECK_FALSE(overlaps(all[a], all[b]));
                }
            }
            // Signal order (ADR 0248): COMP > LIMIT > the master fader > the
            // outputs > CUE, left to right; then PANIC and HEIGHT.
            for (const auto s : {MasterSection::limit, MasterSection::out}) {
                CHECK(section(s).x >= section(static_cast<MasterSection>(static_cast<int>(s) - 1)).right());
            }
            CHECK(section(MasterSection::out).x < section(MasterSection::cue).x);
            CHECK(l.panic.x >= section(MasterSection::cue).right());
            CHECK(l.height_tile.x >= l.panic.right());
            CHECK(l.height_tile.right() <= w);
            // No DELAY or REVERB, no Return faders: the ON squares are COMP's and LIMIT's.
            CHECK(pun::ui::master_ctl_count == 13);
            CHECK(pun::ui::master_switch_count == 7);
            if (folded) {
                // The COMP and LIMIT heads, MAIN's meter, the master level, CUE
                // MIX, who is on cue, PANIC.
                CHECK(ctl(l, MasterCtl::level).w >= 100); // a horizontal master level
                CHECK(ctl(l, MasterCtl::cue_mix).w >= 100); // and CUE MIX
                for (std::size_t c = 0; c < pun::ui::master_ctl_count; ++c) {
                    const auto mc = static_cast<MasterCtl>(c);
                    CHECK(l.ctl[c].empty() == (mc != MasterCtl::level && mc != MasterCtl::cue_mix));
                }
                CHECK(l.comp_gr.empty()); // the GR as text in the heads
                CHECK(l.main_out.empty());
                CHECK(l.cue_clear.empty());
                CHECK(l.view.empty());
                CHECK(l.comp_head.w == (wide ? 256 : 180));
                CHECK(l.limit_head.x > l.comp_head.right());
                CHECK(l.meter.x > l.limit_head.right());
                CHECK(ctl(l, MasterCtl::cue_mix).x > ctl(l, MasterCtl::level).right());
                CHECK(l.cue_list.x > ctl(l, MasterCtl::cue_mix).right());
                CHECK(l.panic.x > l.cue_list.right());
                continue;
            }
            for (std::size_t c = 0; c < pun::ui::master_ctl_count; ++c) {
                const auto mc = static_cast<MasterCtl>(c);
                const bool second = mc == MasterCtl::comp_knee || mc == MasterCtl::limit_lookahead;
                const bool click = mc == MasterCtl::click_level;
                CHECK(l.ctl[c].empty() == ((second && !grown) || (click && !wide && !grown)));
                if (!l.ctl[c].empty()) {
                    CHECK(l.ctl[c].h >= 62); // the label and a 44 px tile
                }
            }
            CHECK_FALSE(sw(l, MasterSwitch::comp_auto).empty());
            CHECK(sw(l, MasterSwitch::limit_tp).empty() == !grown);
            // The click: a column at 220 and 400 at 1920; at 1280 a row under
            // the cue list at 400 only (ADR 0248).
            for (const auto s : {MasterSwitch::click_on, MasterSwitch::click_route, MasterSwitch::count_in}) {
                CHECK(sw(l, s).empty() == (!wide && !grown));
            }
            if (wide) {
                CHECK(sw(l, MasterSwitch::click_on).x > l.cue_list.right());
                CHECK(sw(l, MasterSwitch::click_on).right() < l.panic.x);
                CHECK_FALSE(l.click_title.empty());
            } else if (grown) {
                CHECK(sw(l, MasterSwitch::click_on).y > l.cue_clear.bottom());
                CHECK(sw(l, MasterSwitch::click_on).x == l.cue_list.x);
                CHECK(sw(l, MasterSwitch::count_in).right() <= l.cue_list.right());
            }
            for (const auto s : {MasterSwitch::comp_on, MasterSwitch::limit_on}) {
                CHECK(sw(l, s).empty()); // the ON squares are the heads'
            }
            // The master fader: vertical, both rows tall; MAIN's meter beside it.
            CHECK(ctl(l, MasterCtl::level).h > 100);
            CHECK(l.meter.x >= ctl(l, MasterCtl::level).right());
            CHECK_FALSE(l.limit_latency.empty());
            // COMP's arrow into LIMIT; MAIN over CUE; ALL TO MAIN under the cue list.
            CHECK(l.arrow.x >= section(MasterSection::comp).right());
            CHECK(l.arrow.right() <= section(MasterSection::limit).x);
            CHECK(l.main_out.x == l.cue_out.x);
            CHECK(l.cue_out.y > l.main_out.bottom());
            CHECK(l.cue_clear.y > l.cue_list.bottom());
            CHECK(l.cue_clear.x == l.cue_list.x);
            // A full-height PANIC, VIEW's 44 px place above HEIGHT.
            CHECK(l.panic.h == static_cast<int>(h) - 2 * pun::ui::master::pad);
            CHECK(l.view.h == 44);
            CHECK(l.view.x == l.height_tile.x);
            CHECK(l.view.bottom() < l.height_tile.y);
            for (const auto& r : {l.comp_curve, l.comp_history, l.limit_history, l.history}) {
                CHECK(r.empty() == !grown);
            }
            // The sizes of the mockup (ADR 0248): COMP 226 px at 1920 (its knobs
            // 68), 166 at 1280 (48).
            CHECK(section(MasterSection::comp).w == (wide ? 226 : 166));
            CHECK(ctl(l, MasterCtl::comp_thresh).w == (wide ? 68 : 48));
            CHECK(section(MasterSection::limit).w == (wide ? 156 : 116));
            CHECK(section(MasterSection::out).w == (wide ? 128 : 96));
            CHECK(l.main_out.w == (wide ? 170 : 120));
            CHECK(l.panic.w == (wide ? 150 : 100));
            CHECK(l.cue_list.w >= pun::ui::master::cue_list_min);
        }
    }
}

TEST_CASE("master: knobs show and write their ranges; switches cycle", "[ui][master]")
{
    Fixture f;
    const auto text = [&](MasterCtl c, float v) {
        const auto t = pun::ui::master_ctl_text(c, f.v(), v);
        return t ? *t : pun::ui::format_value(pun::ui::master_ctl_spec(c, f.v()), v);
    };
    const pun::ui::ClickView& click = f.model.state().click;

    // The master COMP and LIMIT.
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::comp_thresh, -30.0f));
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::comp_ratio, 8.0f));
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::comp_knee, 3.0f));
    CHECK(f.engine.master_comp().params[static_cast<std::size_t>(CompParam::threshold)] == -30.0f);
    CHECK(f.engine.master_comp().params[static_cast<std::size_t>(CompParam::ratio)] == 8.0f);
    CHECK(f.engine.master_comp().params[static_cast<std::size_t>(CompParam::knee)] == 3.0f);
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::limit_ceiling, -1.0f));
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::limit_release, 200.0f));
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::limit_lookahead, 3.0f));
    CHECK(f.engine.master_limit().params[static_cast<std::size_t>(LimitParam::ceiling)] == -1.0f);
    CHECK(f.engine.master_limit().params[static_cast<std::size_t>(LimitParam::release)] == 200.0f);
    CHECK(f.engine.master_limit().params[static_cast<std::size_t>(LimitParam::lookahead)] == 3.0f);

    // The master level: -inf..+6 dB (ADR 0372), 0 dB at 60/66 of the way up.
    const auto level_spec = pun::ui::master_ctl_spec(MasterCtl::level, f.v());
    CHECK(level_spec.max == 6.0f);
    CHECK(level_spec.def == 0.0f);
    CHECK(pun::ui::to_normal(level_spec, 0.0f) == Approx(60.0f / 66.0f));
    CHECK(pun::ui::from_normal(level_spec, 1.0f) == 6.0f);
    CHECK(text(MasterCtl::level, 6.0f) == "+6.0");
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::level, 4.5f));
    CHECK(f.engine.master_level_db() == Approx(4.5f));
    CHECK(pun::ui::master_ctl_value(MasterCtl::level, f.v(), click) == Approx(4.5f));
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::level, 9.0f)); // clamped
    CHECK(f.engine.master_level_db() == 6.0f);
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::level, -6.0f));
    CHECK(f.engine.master_level_db() == Approx(-6.0f));
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::level, -60.0f));
    CHECK(std::isinf(f.engine.master_level_db()));
    CHECK(text(MasterCtl::level, -60.0f) == "-INF");

    // CUE MIX (M30/C70 by default) and the CUE level; the click's level.
    CHECK(pun::ui::master_ctl_value(MasterCtl::cue_mix, f.v(), click) == Approx(30.0f));
    CHECK(text(MasterCtl::cue_mix, 30.0f) == "M30/C70");
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::cue_mix, 50.0f));
    CHECK(f.engine.cue_mix() == Approx(0.5f));
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::cue_level, -12.0f));
    CHECK(f.engine.cue_level_db() == Approx(-12.0f));
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::click_level, -60.0f));
    CHECK(std::isinf(f.engine.click_level_db()));

    // Switches: OFF / ON, the click's route and count-in.
    (void)f.update();
    CHECK(pun::ui::master_switch_index(MasterSwitch::limit_on, f.v(), click) == 1); // ON by default (0092)
    CHECK(pun::ui::master_switch_index(MasterSwitch::comp_on, f.v(), click) == 0);
    for (std::size_t i = 0; i < pun::ui::master_switch_count; ++i) {
        const auto s = static_cast<MasterSwitch>(i);
        const auto before = pun::ui::master_switch_index(s, f.v(), f.model.state().click);
        CHECK(pun::ui::press_master_switch(f.model, s, f.v(), f.model.state().click));
        (void)f.update();
        const auto n = static_cast<int>(pun::ui::master_switch_choices(s).size());
        CHECK(pun::ui::master_switch_index(s, f.v(), f.model.state().click) == (before + 1) % n);
    }
    CHECK(f.engine.master_comp().on);
    CHECK(f.engine.master_comp().auto_makeup);
    CHECK_FALSE(f.engine.master_limit().true_peak);
    CHECK_FALSE(f.engine.master_limit().on);
    CHECK(f.engine.click_on());
    CHECK(f.engine.click_route() == pun::engine::Engine::ClickRoute::main);
    CHECK(f.engine.count_in_bars() == 1);
    CHECK(pun::ui::set_master_switch(f.model, MasterSwitch::count_in, 2));
    CHECK(f.engine.count_in_bars() == 2);
}

TEST_CASE("master: heads, GR, the cue list and the output picker", "[ui][master]")
{
    Fixture f;
    CHECK(pun::ui::limit_summary(f.v()) == "-0.3 DBFS \xc2\xb7 TP");
    CHECK(pun::ui::limit_latency_text(f.v()) == "LAT 64 FR \xc2\xb7 1.33 MS"); // 0092's default
    (void)f.model.set_master_limit_on(false);
    CHECK(pun::ui::limit_latency_text(f.v()) == "NO LATENCY");

    // The grey GR bar: 12 segments of 1 dB, from the top.
    CHECK(pun::ui::gr_lit(0.0f) == 0);
    CHECK(pun::ui::gr_lit(0.3f) == 1);
    CHECK(pun::ui::gr_lit(4.5f) == 5);
    CHECK(pun::ui::gr_lit(30.0f) == 12);
    CHECK(pun::ui::gr_text(3.24f) == "GR -3.2");
    CHECK(pun::ui::gr_text(0.0f) == "GR 0.0");

    // The tracks on cue; one tap sends them all back to MAIN.
    CHECK(pun::ui::cue_names({}) == "NOBODY ON CUE");
    CHECK(pun::ui::cue_names({"T02"}) == "T02");
    CHECK(pun::ui::cue_names({"T02", "T03", "T05"}) == "T02 +2");
    (void)f.model.set_track_cue(1, true);
    (void)f.model.set_track_cue(3, true);
    CHECK(pun::ui::cued_tracks(f.v()) == std::vector<std::size_t>{1, 3});
    f.model.cue_all_to_main();
    CHECK_FALSE(f.engine.track_cue(1));
    CHECK_FALSE(f.engine.track_cue(3));
    CHECK(pun::ui::cued_tracks(f.v()).empty());

    // Outputs: no device, a 2-output device (NEEDS 4 OUTS), 8 outputs.
    const OutputsView none{};
    const OutputsView two{2, 0};
    const OutputsView eight{8, 2};
    CHECK(pun::ui::cue_unavailable_reason(none) == "NO DEVICE");
    CHECK(pun::ui::cue_unavailable_reason(two) == "NEEDS 4 OUTS");
    CHECK(pun::ui::cue_unavailable_reason(eight).empty());
    CHECK(pun::ui::cue_output_text(two) == "NEEDS 4 OUTS");
    CHECK(pun::ui::cue_output_text(eight) == "OUT 5/6");
    CHECK(pun::ui::cue_output_text(OutputsView{4, 0}) == "NONE");
    CHECK(pun::ui::main_output_text(two) == "OUT 1/2");
    const auto choices = pun::ui::cue_output_choices(eight);
    REQUIRE(choices.size() == 4);
    CHECK(choices[0].name == "NONE");
    CHECK(choices[1].name == "OUT 3/4");
    CHECK(choices[3].pair == 3);
    CHECK(choices[3].name == "OUT 7/8");
    CHECK(pun::ui::cue_output_choices(OutputsView{32, 0}).size() == 8); // NONE and 7 pairs at most
    MasterUi ui;
    ui.open_cue(two);
    CHECK(ui.mode() == MasterUi::Mode::controls); // not without 4 outputs
    ui.open_cue(eight);
    CHECK(ui.mode() == MasterUi::Mode::pick_cue);
    ui.validate(two); // the device changed
    CHECK(ui.mode() == MasterUi::Mode::controls);
    ui.open_main();
    CHECK(ui.mode() == MasterUi::Mode::pick_main);
    ui.back();
    CHECK(ui.mode() == MasterUi::Mode::controls);
    const auto pick = pun::ui::layout_master_pick(1096, BottomHeight::normal, choices.size());
    REQUIRE(pick.choices.size() == 4);
    for (const auto& r : pick.choices) {
        CHECK(r.w >= 44);
        CHECK(r.h >= 44);
        CHECK_FALSE(overlaps(r, pick.title));
        CHECK_FALSE(overlaps(r, pick.cancel));
    }

    // The outputs reported by the app show in the state (and dirty MASTER).
    f.model.report_outputs(8, 2);
    CHECK((f.update() & pun::ui::dirty_master_tab) != 0);
    CHECK(f.model.state().outputs == eight);
}

TEST_CASE("master: CUE on a second device: the picker's devices, the texts, a lost device, the problem once",
          "[ui][master][cue]")
{
    Fixture f;
    const std::string phones = "HEADPHONES (REALTEK) 1/2";
    const std::string usb = "USB DAC 1/2";

    // A 2-output device with another output device: CUE is available.
    OutputsView two{2, 0};
    two.cue_devices = {phones, usb};
    CHECK_FALSE(two.has_pair());
    CHECK(two.cue_available());
    CHECK(pun::ui::cue_unavailable_reason(two).empty());
    CHECK(pun::ui::cue_output_text(two) == "NONE");
    auto choices = pun::ui::cue_output_choices(two);
    REQUIRE(choices.size() == 3);
    CHECK(choices[0].name == "NONE");
    CHECK_FALSE(choices[0].is_device());
    CHECK(choices[1].name == phones);
    CHECK(choices[1].device == 0);
    CHECK(choices[2].name == usb);
    CHECK(pun::ui::cue_choice_selected(two, choices[0]));
    CHECK_FALSE(pun::ui::cue_choice_selected(two, choices[1]));
    // Only a 2-output device, nothing else: NEEDS 4 OUTS as before.
    CHECK(pun::ui::cue_unavailable_reason(OutputsView{2, 0}) == "NEEDS 4 OUTS");

    // Pairs first, then the devices; at most cue_choices_max in all.
    OutputsView four{4, 1};
    four.cue_devices = {phones, usb};
    choices = pun::ui::cue_output_choices(four);
    REQUIRE(choices.size() == 4);
    CHECK(choices[1].name == "OUT 3/4");
    CHECK(choices[1].pair == 1);
    CHECK(choices[2].name == phones);
    CHECK(choices[3].device == 1);
    CHECK(pun::ui::cue_choice_selected(four, choices[1]));
    OutputsView many{16, 0};
    for (int d = 0; d < 10; ++d) {
        many.cue_devices.push_back("DEVICE " + std::to_string(d) + " 1/2");
    }
    choices = pun::ui::cue_output_choices(many);
    CHECK(choices.size() == pun::ui::cue_choices_max);
    CHECK(choices[8].name == "DEVICE 0 1/2"); // NONE, 7 pairs, then the devices
    const auto pick = pun::ui::layout_master_pick(1096, BottomHeight::normal, choices.size());
    REQUIRE(pick.choices.size() == pun::ui::cue_choices_max);
    for (const auto& r : pick.choices) {
        CHECK(r.w >= 44);
        CHECK(r.h >= 44);
        CHECK_FALSE(overlaps(r, pick.cancel));
    }

    // A device picked: shown at once, selected, its label in CUE OUT.
    choices = pun::ui::cue_output_choices(four);
    auto picked = pun::ui::with_cue_choice(four, choices[2]);
    CHECK(picked.cue_pair == 0);
    CHECK(picked.cue_device == phones);
    CHECK(picked.cue_device_open);
    CHECK(pun::ui::cue_choice_selected(picked, choices[2]));
    CHECK_FALSE(pun::ui::cue_choice_selected(picked, choices[1]));
    CHECK_FALSE(pun::ui::cue_choice_selected(picked, choices[0]));
    CHECK(pun::ui::cue_output_text(picked) == phones);
    CHECK(pun::ui::cue_out_title(picked, true) == "CUE OUT");
    CHECK(pun::ui::cue_out_title(picked, false) == "CUE OUT \xc2\xb7 NOT LIVE");
    // NONE and a pair replace it.
    CHECK(pun::ui::with_cue_choice(picked, choices[0]).cue_device.empty());
    CHECK(pun::ui::with_cue_choice(picked, choices[1]).cue_pair == 1);
    CHECK(pun::ui::with_cue_choice(picked, choices[1]).cue_device.empty());

    // It did not open (still listed), or it is lost (no longer listed).
    picked.cue_device_open = false;
    CHECK(pun::ui::cue_out_title(picked, false) == "CUE OUT \xc2\xb7 DID NOT OPEN");
    OutputsView lost{2, 0};
    lost.cue_device = phones; // chosen, unplugged, nothing else to pick
    CHECK_FALSE(lost.cue_device_listed());
    CHECK(lost.cue_available()); // the picker still opens, to pick NONE
    CHECK(pun::ui::cue_out_title(lost, false) == "CUE OUT \xc2\xb7 LOST");
    CHECK(pun::ui::cue_output_text(lost) == phones);
    MasterUi ui;
    ui.open_cue(lost);
    CHECK(ui.mode() == MasterUi::Mode::pick_cue);
    REQUIRE(pun::ui::cue_output_choices(lost).size() == 1);
    CHECK_FALSE(pun::ui::cue_choice_selected(lost, pun::ui::cue_output_choices(lost)[0]));
    ui.validate(OutputsView{2, 0}); // the choice gone too: closes
    CHECK(ui.mode() == MasterUi::Mode::controls);

    // The model keeps the devices and dirties MASTER and TRACK FX.
    (void)f.update();
    f.model.report_outputs(two);
    CHECK((f.update() & (pun::ui::dirty_master_tab | pun::ui::dirty_track_fx)) ==
          (pun::ui::dirty_master_tab | pun::ui::dirty_track_fx));
    CHECK(f.model.state().outputs == two);
    f.model.report_outputs(two);
    CHECK((f.update() & pun::ui::dirty_master_tab) == 0);

    // The cue problem: posted once when it appears, again only when it is new
    // or comes back after clearing.
    pun::ui::CueProblemWatch watch;
    CHECK(watch.update("").empty());
    const std::string gone = "CUE DEVICE LOST: HEADPHONES (REALTEK). CUED TRACKS ARE ON MAIN.";
    CHECK(watch.update(gone) == gone);
    CHECK(watch.update(gone).empty());
    CHECK(watch.update("").empty());
    CHECK(watch.update(gone) == gone);
    const std::string failed = "CUE DEVICE DID NOT OPEN: USB DAC. CUED TRACKS ARE ON MAIN.";
    watch.shown(failed); // posted by the pick
    CHECK(watch.update(failed).empty());
}

TEST_CASE("master: MIDI learn names, value actions and the demo states", "[ui][master]")
{
    for (std::size_t c = 0; c < pun::ui::master_ctl_count; ++c) {
        MasterAction a{MasterAction::Kind::ctl};
        a.ctl = static_cast<MasterCtl>(c);
        const auto name = pun::ui::master_action_name(a);
        CHECK(name.starts_with("master_"));
        CHECK(pun::ui::parse_master_action(name) == a);
        CHECK(pun::ui::is_master_value_action(name)); // every knob
    }
    for (std::size_t s = 0; s < pun::ui::master_switch_count; ++s) {
        MasterAction a{MasterAction::Kind::sw};
        a.sw = static_cast<MasterSwitch>(s);
        const auto name = pun::ui::master_action_name(a);
        CHECK(pun::ui::parse_master_action(name) == a);
        CHECK_FALSE(pun::ui::is_master_value_action(name));
    }
    CHECK(pun::ui::master_action_name({MasterAction::Kind::clip}) == "master_clip");
    CHECK(pun::ui::master_action_name({MasterAction::Kind::cue_clear}) == "master_cue_clear");
    CHECK(pun::ui::parse_master_action("master_level")->ctl == MasterCtl::level);
    CHECK(pun::ui::parse_master_action("master_cue_mix")->ctl == MasterCtl::cue_mix);
    // The returns' went with them (issue #221): an old binding names nothing.
    for (const auto* old : {"master_return_a", "master_return_b", "master_delay_time", "master_delay_on",
                            "master_reverb_size", "master_reverb_freeze"}) {
        CHECK_FALSE(pun::ui::parse_master_action(old));
    }
    CHECK(pun::ui::parse_master_action("master_limit_tp")->sw == MasterSwitch::limit_tp);
    CHECK_FALSE(pun::ui::parse_master_action("master_nothing"));
    CHECK_FALSE(pun::ui::parse_master_action("trackfx_level"));

    for (const auto* name : {"default", "reducing", "clip", "cue", "nocue", "click", "off", "pick", "device",
                             "lost", "pickdevice"}) {
        INFO(name);
        const auto d = pun::ui::parse_master_demo(name);
        REQUIRE(d.has_value());
        pun::ui::ViewState s;
        pun::ui::demo_master_state(s, *d, 1000.0);
        CHECK(s.outputs.device_outputs == d->outputs);
        CHECK(s.outputs == pun::ui::demo_outputs(*d));
    }
    {
        pun::ui::ViewState s;
        pun::ui::demo_master_state(s, *pun::ui::parse_master_demo("lost"), 0.0);
        CHECK(pun::ui::cue_out_title(s.outputs, false) == "CUE OUT \xc2\xb7 LOST");
        CHECK(pun::ui::cue_output_text(s.outputs) == "HEADPHONES (REALTEK) 1/2");
    }
    CHECK_FALSE(pun::ui::parse_master_demo("nothing"));
    CHECK_FALSE(pun::ui::parse_master_demo("returns")); // gone with them
    const auto clip = *pun::ui::parse_master_demo("clip");
    pun::ui::ViewState s;
    pun::ui::demo_master_state(s, clip, 0.0);
    CHECK(s.master.clip);
}

TEST_CASE("master: MAIN's peak and both GRs keep the last 8 bars in the view state", "[ui][master]")
{
    pun::ui::ViewState s;
    (void)pun::ui::fold_event(s, Event::make_beat(3, 0, 4, 120.0f));
    (void)pun::ui::fold_event(s, Event::make_meter(MeterEvent::main_channel, 0.4f, 0.6f));
    (void)pun::ui::fold_event(s, Event::make_meter(MeterEvent::main_channel, 3.0f, 2.0f, 0, MeterEvent::compressor_gr));
    (void)pun::ui::fold_event(s, Event::make_meter(MeterEvent::main_channel, 1.5f, 1.0f, 0, MeterEvent::limiter_gr));
    CHECK(s.master.peak_bars[7] == 0.6f);
    CHECK(s.master.comp_gr_bars[7] == 3.0f);
    CHECK(s.master.limit_gr_bars[7] == 1.5f);
    CHECK(s.master.comp_gr_db == 3.0f);
    CHECK(s.master.peak[1] == 0.6f); // GR is not a peak
    // A smaller GR later in the bar keeps the bar's largest.
    (void)pun::ui::fold_event(s, Event::make_meter(MeterEvent::main_channel, 1.0f, 1.0f, 0, MeterEvent::compressor_gr));
    CHECK(s.master.comp_gr_bars[7] == 3.0f);
    // Two bars on: the history moves by two.
    (void)pun::ui::fold_event(s, Event::make_beat(5, 0, 4, 120.0f));
    (void)pun::ui::fold_event(s, Event::make_meter(MeterEvent::main_channel, 0.2f, 0.1f));
    CHECK(s.master.peak_bars[5] == 0.6f);
    CHECK(s.master.comp_gr_bars[5] == 3.0f);
    CHECK(s.master.limit_gr_bars[5] == 1.5f);
    CHECK(s.master.peak_bars[6] == 0.0f);
    CHECK(s.master.peak_bars[7] == 0.2f);
    CHECK(s.master.comp_gr_bars[7] == 0.0f);
}

TEST_CASE("master: the view model polls changes made elsewhere and shows its own at once", "[ui][master]")
{
    Fixture f;
    CHECK(f.v().limit.on);
    CHECK(f.v().cue_mix == Approx(0.3f));
    CHECK(f.v().track_count == f.engine.track_count());
    // Elsewhere (the utility window, a mapping): seen by the next update.
    f.engine.set_master_comp_on(true);
    (void)f.engine.set_cue_mix(0.6f);
    CHECK((f.update() & pun::ui::dirty_master_tab) != 0);
    CHECK(f.v().comp.on);
    CHECK(f.v().cue_mix == Approx(0.6f));
    CHECK((f.update() & pun::ui::dirty_master_tab) == 0); // nothing new
    // Its own: at once, and dirty at the next update.
    CHECK(f.model.set_master_level(-12.0f));
    CHECK(f.v().level_db == Approx(-12.0f));
    CHECK((f.update() & pun::ui::dirty_master_tab) != 0);
    CHECK(f.v().limit.latency_frames == 64);
    (void)f.model.set_master_limit_param(LimitParam::lookahead, 5.0f);
    CHECK(f.v().limit.params[static_cast<std::size_t>(LimitParam::lookahead)] == 5.0f); // its latency follows when the audio thread takes it
    CHECK(pun::ui::limit_latency_text(f.v()).starts_with("LAT 256 FR")); // 5 ms + True Peak at 48 kHz (0092)
    // NaN refused.
    CHECK_FALSE(f.model.set_master_level(std::numeric_limits<float>::quiet_NaN()));
    // A debug overlay: the cue pair live without a device.
    f.model.set_master_overlay([](pun::ui::ViewModel::MasterTabView& v) { v.cue_live = true; });
    (void)f.update();
    CHECK(f.v().cue_live);
    // The master CLIP latch clears through the view model.
    f.model.clear_master_clip();
    CHECK_FALSE(f.engine.master_clip());
}

// ---------------------------------------------------------------------------
// Issue #226 (ADR 0255): VIEW: SPECTRUM

TEST_CASE("master: VIEW's spectrum takes the cue block's place; chips of 44 px; nothing else moves",
          "[ui][master][spectrum]")
{
    for (const int frame_w : {1280, 1920, 2560}) {
        const int w = frame_w - pun::ui::frame::switcher_width;
        const bool wide = w >= pun::ui::master::wide_min;
        for (const auto h : {BottomHeight::folded, BottomHeight::normal, BottomHeight::grown}) {
            INFO("width " << w << ", height " << static_cast<int>(h));
            const auto l = pun::ui::layout_master(w, h);
            const Rect block{0, 0, w, static_cast<int>(h)};
            if (h == BottomHeight::folded) {
                // No spectrum and no VIEW at 64.
                CHECK(l.spectrum.empty());
                CHECK(l.spec_plot.empty());
                CHECK(l.view.empty());
                continue;
            }
            // From the outputs to PANIC: COMP, LIMIT and the fader stay left of it.
            const auto out = l.section[static_cast<std::size_t>(pun::ui::MasterSection::out)];
            CHECK(l.spectrum.x > out.right());
            CHECK(l.spectrum.x == l.main_out.x);
            CHECK(l.spectrum.right() < l.panic.x);
            CHECK(inside(l.spectrum, block));
            // The mockup's widths: about 932 px at 1920, 474 at 1280.
            if (frame_w == 1920) {
                CHECK(l.spectrum.w > 900);
                CHECK(l.spectrum.w < 980);
            } else if (frame_w == 1280) {
                CHECK(l.spectrum.w > 450);
                CHECK(l.spectrum.w < 520);
            }
            // 8 chips and CLEAR, 44 px or more, in one row over the plot; the
            // MAIN legend at 1920 (at 1280 the chips need its room).
            std::vector<Rect> parts{l.spec_clear, l.spec_plot};
            for (const auto& c : l.spec_chips) {
                parts.push_back(c);
                CHECK(c.w >= 44);
                CHECK(c.h == 44);
                CHECK(c.y == l.spectrum.y);
            }
            CHECK(l.spec_clear.w >= 44);
            CHECK(l.spec_main.empty() == !wide);
            if (!l.spec_main.empty()) {
                parts.push_back(l.spec_main);
                CHECK(l.spec_main.right() < l.spec_chips[0].x);
            }
            CHECK(l.spec_chips.back().right() < l.spec_clear.x);
            CHECK(l.spec_plot.y >= l.spec_clear.bottom());
            CHECK(l.spec_plot.w == l.spectrum.w);
            CHECK(l.spec_plot.h >= (h == BottomHeight::grown ? 300 : 150));
            for (const auto& r : parts) {
                CHECK(inside(r, l.spectrum));
            }
            for (std::size_t a = 0; a < parts.size(); ++a) {
                for (std::size_t b = a + 1; b < parts.size(); ++b) {
                    CHECK_FALSE(overlaps(parts[a], parts[b]));
                }
                // COMP, LIMIT, the fader, PANIC, VIEW and HEIGHT never move under it.
                for (const auto& fixed : {l.comp_head, l.limit_head, ctl(l, MasterCtl::level), l.meter, l.clip, l.panic,
                                          l.view, l.height_tile}) {
                    CHECK_FALSE(overlaps(parts[a], fixed));
                }
            }
            // What it hides: the cue block's controls.
            for (std::size_t c = 0; c < pun::ui::master_ctl_count; ++c) {
                if (!l.ctl[c].empty()) {
                    CHECK(pun::ui::in_cue_block(static_cast<MasterCtl>(c)) == overlaps(l.ctl[c], l.spectrum));
                }
            }
            for (std::size_t s = 0; s < pun::ui::master_switch_count; ++s) {
                if (!l.sw[s].empty()) {
                    CHECK(pun::ui::in_cue_block(static_cast<MasterSwitch>(s)) == overlaps(l.sw[s], l.spectrum));
                }
            }
            CHECK(l.view.w >= 44);
            CHECK(l.view.h >= 44);
        }
    }
}

TEST_CASE("master: the spectrum overlay holds up to 4 tracks in order; a 5th is refused", "[ui][master][spectrum]")
{
    using pun::ui::SpectrumOverlay;
    using Toggle = SpectrumOverlay::Toggle;
    SpectrumOverlay o;
    CHECK(o.empty());
    const auto s0 = o.serial();
    CHECK(o.toggle(3) == Toggle::added);
    CHECK(o.serial() != s0);
    CHECK(o.toggle(1) == Toggle::added);
    CHECK(o.toggle(7) == Toggle::added);
    CHECK(o.toggle(0) == Toggle::added);
    CHECK(o.full());
    const auto s4 = o.serial();
    CHECK(o.toggle(5) == Toggle::full); // refused: nothing changes
    CHECK(o.serial() == s4);
    CHECK(o.tracks() == std::vector<std::size_t>{3, 1, 7, 0});
    CHECK(o.toggle(1) == Toggle::removed);
    CHECK(o.tracks() == std::vector<std::size_t>{3, 7, 0});
    CHECK(o.toggle(5) == Toggle::added);
    CHECK(o.contains(5));
    CHECK_FALSE(o.contains(1));
    CHECK(o.to_set().overlay == std::vector<std::uint32_t>{3, 7, 0, 5});
    CHECK(o.toggle(1) == Toggle::full);
    // Taken off the TRACKS row: out of the overlay.
    CHECK(o.retain([](std::size_t t) { return t != 7; }));
    CHECK(o.tracks() == std::vector<std::size_t>{3, 0, 5});
    CHECK(o.toggle(pun::ui::max_tracks) == Toggle::full); // no such track
    const auto s = o.serial();
    CHECK_FALSE(o.retain([](std::size_t) { return true; }));
    CHECK(o.serial() == s);
    CHECK(o.clear());
    CHECK(o.empty());
    CHECK_FALSE(o.clear());
    // A set's: repeats, tracks past the engine's and past 4 dropped.
    o.set({2, 2, 99, 4, 6, 8, 10});
    CHECK(o.tracks() == std::vector<std::size_t>{2, 4, 6, 8});

    // The texts.
    CHECK(pun::ui::spectrum_chip_text(1, "BASS_LOOP", true) == "02 BASS_LOOP");
    CHECK(pun::ui::spectrum_chip_text(1, "BASS_LOOP", false) == "02");
    CHECK(pun::ui::spectrum_caption(0) == "MAIN \xc2\xb7 AFTER LIMIT");
    CHECK(pun::ui::spectrum_caption(2) == "MAIN \xc2\xb7 AFTER LIMIT \xc2\xb7 2 OF 4");
    CHECK(pun::ui::overlay_readout_text("T02", -24.2f) == "T02 -24 DB");
}

TEST_CASE("master: the spectrum wants MAIN and the overlay's POST taps only while it shows", "[ui][master][spectrum]")
{
    using pun::engine::AnalysisPoint;
    Fixture f;
    auto& taps = f.model.spectrum();
    pun::ui::SpectrumOverlay o;
    pun::ui::MasterSpectrumWants w;
    w.sync(taps, false, o);
    CHECK(taps.points_wanted() == 0);
    // Shown: MAIN.
    w.sync(taps, true, o);
    CHECK(taps.wants(AnalysisPoint::main) == 1);
    CHECK(taps.points_wanted() == 1);
    CHECK(taps.find(AnalysisPoint::main) != nullptr);
    // 4 tracks on: their POSTs; MAIN stays (one want).
    for (const std::size_t t : {std::size_t{0}, std::size_t{2}, std::size_t{5}, std::size_t{9}}) {
        (void)o.toggle(t);
    }
    w.sync(taps, true, o);
    CHECK(taps.points_wanted() == 5); // MAIN + 4 overlays (of the engine's 8 taps)
    CHECK(taps.wants(AnalysisPoint::main) == 1);
    for (const std::size_t t : {std::size_t{0}, std::size_t{2}, std::size_t{5}, std::size_t{9}}) {
        CHECK(taps.wants(AnalysisPoint::track_post, t) == 1);
    }
    const auto* main = taps.find(AnalysisPoint::main);
    // One off, another on: only the difference changes.
    (void)o.toggle(2);
    (void)o.toggle(11);
    w.sync(taps, true, o);
    CHECK(taps.wants(AnalysisPoint::track_post, 2) == 0);
    CHECK(taps.wants(AnalysisPoint::track_post, 11) == 1);
    CHECK(taps.find(AnalysisPoint::main) == main);
    CHECK(w.posts() == std::vector<std::size_t>{0, 5, 9, 11});
    // A view sharing a point keeps it when MASTER lets go (counted wants).
    REQUIRE(taps.want(AnalysisPoint::track_post, 5));
    // Hidden (another tab, VIEW: CUE, 64): every want of MASTER's goes.
    w.sync(taps, false, o);
    CHECK(taps.wants(AnalysisPoint::main) == 0);
    CHECK(taps.points_wanted() == 1);
    CHECK(taps.wants(AnalysisPoint::track_post, 5) == 1);
    taps.unwant(AnalysisPoint::track_post, 5);
    CHECK(taps.points_wanted() == 0);
    CHECK(taps.taps_held() == 0);
    // Back on screen: the engine's taps again.
    w.sync(taps, true, o);
    f.update();
    CHECK(taps.taps_held() == 5);
    CHECK(w.main());
}

TEST_CASE("master: VIEW, the spectrum's chips and CLEAR are learnable", "[ui][master][spectrum]")
{
    using K = MasterAction::Kind;
    CHECK(pun::ui::master_action_name({K::view}) == "master_view");
    CHECK(pun::ui::master_action_name({K::spectrum_clear}) == "master_spectrum_clear");
    for (int n = 1; n <= static_cast<int>(pun::ui::max_tracks); ++n) {
        MasterAction a{K::spectrum_track};
        a.track = n;
        const auto name = pun::ui::master_action_name(a);
        CHECK(name.starts_with("master_spectrum_t"));
        CHECK(pun::ui::parse_master_action(name) == a);
        CHECK_FALSE(pun::ui::is_master_value_action(name));
    }
    MasterAction t2{K::spectrum_track};
    t2.track = 2;
    CHECK(pun::ui::master_action_name(t2) == "master_spectrum_t02");
    CHECK(pun::ui::parse_master_action("master_view")->kind == K::view);
    CHECK(pun::ui::parse_master_action("master_spectrum_clear")->kind == K::spectrum_clear);
    for (const auto* bad : {"master_spectrum_t00", "master_spectrum_t17", "master_spectrum_t2", "master_spectrum_t002",
                            "master_spectrum_tx1", "master_spectrum_"}) {
        INFO(bad);
        CHECK_FALSE(pun::ui::parse_master_action(bad));
    }
    // The demo: real sound, the fader down, the meters the engine's.
    const auto d = pun::ui::parse_master_demo("spectrum");
    REQUIRE(d.has_value());
    CHECK(d->spectrum);
    CHECK_FALSE(d->meters);
    REQUIRE(d->level_db.has_value());
    CHECK(std::isinf(*d->level_db));
}
