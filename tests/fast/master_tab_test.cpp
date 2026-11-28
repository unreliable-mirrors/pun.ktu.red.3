// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The MASTER tab (issue #87), the plain part: the layout at 1280 / 1920 /
// 2560 and 64 / 220 / 400 (44 px targets, inside the block, nothing
// overlapping; what each height shows), the knobs' ranges and readouts, the
// heads' lines, the GR segments, the cue list and the output picker's
// choices, the pictures at 400, MIDI learn's names, MASTER's last 8 bars
// folded into the view state, the demo states; and end to end with an
// engine: every knob and switch through the view model to the engine's
// returns, master chain, fader, CUE and click calls, the tracks feeding each
// return, the cue list and ALL TO MAIN, the outputs reported, and a change
// made elsewhere seen by the poll.

#include <pun/engine/engine.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/master_tab.hpp>
#include <pun/ui/view_model.hpp>
#include <pun/ui/view_state.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>

using Catch::Approx;
using pun::engine::CompParam;
using pun::engine::DelayParam;
using pun::engine::Event;
using pun::engine::LimitParam;
using pun::engine::MeterEvent;
using pun::engine::ReverbParam;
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
    for (const int frame_w : {1280, 1920, 2560}) {
        const int w = frame_w - pun::ui::frame::switcher_width; // the bottom row's content
        for (const auto h : {BottomHeight::folded, BottomHeight::normal, BottomHeight::grown}) {
            INFO("width " << w << ", height " << static_cast<int>(h));
            const auto l = pun::ui::layout_master(w, h);
            const Rect block{0, 0, w, static_cast<int>(h)};
            const bool folded = h == BottomHeight::folded;
            const bool grown = h == BottomHeight::grown;
            // Pressable parts: 44 px or more, inside the block.
            std::vector<Rect> press{l.delay_head, l.reverb_head, l.comp_head, l.limit_head, l.cue_list, l.panic,
                                    l.height_tile};
            if (folded) {
                press.push_back(l.meter); // also the CLIP tap
            } else {
                CHECK(inside(l.meter, block)); // a meter; CLIP is its own tile

                press.push_back(l.clip);
                press.push_back(l.main_out);
                press.push_back(l.cue_out);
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
            // Nothing overlaps (the folded meter is also the CLIP tap).
            std::vector<Rect> all = press;
            if (!folded) {
                all.push_back(l.meter);
            }
            for (const auto& r : {l.comp_gr, l.limit_gr, l.limit_latency, l.delay_picture, l.reverb_picture, l.comp_curve,
                                  l.delay_feeds, l.reverb_feeds, l.comp_history, l.limit_history, l.history,
                                  l.click_title}) {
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
            // The sections in 0066's order, left to right.
            for (std::size_t s = 1; s < pun::ui::master_section_count; ++s) {
                CHECK(l.section[s].x >= l.section[s - 1].right());
            }
            // What each height shows (0066).
            if (folded) {
                CHECK(ctl(l, MasterCtl::level).w >= 100); // a horizontal master level
                CHECK(ctl(l, MasterCtl::delay_time).empty());
                CHECK(ctl(l, MasterCtl::comp_thresh).empty());
                CHECK(l.comp_gr.empty()); // the GR as text in the heads
                CHECK(l.main_out.empty());
                CHECK(l.delay_head.w <= pun::ui::master::folded_head_max);
            } else {
                for (std::size_t c = 0; c < pun::ui::master_ctl_count; ++c) {
                    const auto mc = static_cast<MasterCtl>(c);
                    const bool second = mc == MasterCtl::comp_knee || mc == MasterCtl::limit_lookahead ||
                                        mc == MasterCtl::click_level;
                    CHECK(l.ctl[c].empty() == (second && !grown));
                    if (!l.ctl[c].empty()) {
                        CHECK(l.ctl[c].h >= 62); // the label and a 44 px tile
                    }
                }
                for (const auto s : {MasterSwitch::delay_sync, MasterSwitch::delay_ping, MasterSwitch::comp_auto}) {
                    CHECK_FALSE(sw(l, s).empty());
                }
                for (const auto s : {MasterSwitch::delay_tail, MasterSwitch::reverb_freeze, MasterSwitch::reverb_tail,
                                     MasterSwitch::limit_tp, MasterSwitch::click_on, MasterSwitch::click_route,
                                     MasterSwitch::count_in}) {
                    CHECK(sw(l, s).empty() == !grown);
                }
                for (const auto s : {MasterSwitch::delay_on, MasterSwitch::reverb_on, MasterSwitch::comp_on,
                                     MasterSwitch::limit_on}) {
                    CHECK(sw(l, s).empty()); // the ON squares are the heads'
                }
                // The Return faders and the master fader: vertical, both rows tall.
                CHECK(ctl(l, MasterCtl::return_a).h > 120);
                CHECK(ctl(l, MasterCtl::return_b).h > 120);
                CHECK(ctl(l, MasterCtl::level).h > 100);
                CHECK_FALSE(l.limit_latency.empty());
                for (const auto& r : {l.delay_picture, l.reverb_picture, l.comp_curve, l.delay_feeds, l.reverb_feeds,
                                      l.comp_history, l.limit_history, l.history, l.click_title}) {
                    CHECK(r.empty() == !grown);
                }
                // Tiles at most 64 px wide; the cue section takes the rest.
                CHECK(ctl(l, MasterCtl::delay_fdbk).w <= pun::ui::master::tile_w_max);
                CHECK(l.section[static_cast<std::size_t>(pun::ui::MasterSection::cue)].right() <= w);
                if (frame_w == 1920) {
                    CHECK(ctl(l, MasterCtl::delay_fdbk).w == 64);
                }
            }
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

    // The delay's Time: synced (1/8D by default), a step over 15 rates; FREE: ms.
    auto spec = pun::ui::master_ctl_spec(MasterCtl::delay_time, f.v());
    CHECK(spec.max == 14.0f);
    const float step = pun::ui::master_ctl_value(MasterCtl::delay_time, f.v(), click);
    CHECK(text(MasterCtl::delay_time, step) == "1/8D");
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::delay_time, step + 1.0f));
    CHECK(f.engine.return_delay_status().params[static_cast<std::size_t>(DelayParam::division)] == 1.0f); // 1/4T
    CHECK(f.engine.return_delay_status().params[static_cast<std::size_t>(DelayParam::feel)] == 1.0f);
    CHECK(pun::ui::set_master_switch(f.model, MasterSwitch::delay_sync, 1)); // FREE
    spec = pun::ui::master_ctl_spec(MasterCtl::delay_time, f.v());
    CHECK(spec.unit == "MS");
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::delay_time, 250.0f));
    CHECK(f.engine.return_delay_status().params[static_cast<std::size_t>(DelayParam::free_ms)] == 250.0f);
    CHECK(text(MasterCtl::delay_time, 250.0f) == "250MS");
    CHECK(text(MasterCtl::delay_time, 1200.0f) == "1.20S");
    // HP and LP read OFF at their ends (0090).
    CHECK(text(MasterCtl::delay_hp, 20.0f) == "OFF");
    CHECK(text(MasterCtl::delay_hp, 80.0f) == "80HZ");
    CHECK(text(MasterCtl::delay_lp, 20000.0f) == "OFF");
    CHECK(text(MasterCtl::delay_lp, 8000.0f) == "8.00K");
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::delay_fdbk, 60.0f));
    CHECK(f.engine.return_delay_status().params[static_cast<std::size_t>(DelayParam::feedback)] == Approx(0.6f));
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::delay_mix, 50.0f));
    CHECK(f.engine.return_delay_status().params[static_cast<std::size_t>(DelayParam::mix)] == Approx(0.5f));
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::delay_hp, 200.0f));
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::delay_lp, 5000.0f));
    CHECK(f.engine.return_delay_status().params[static_cast<std::size_t>(DelayParam::hp_hz)] == Approx(200.0f));
    CHECK(f.engine.return_delay_status().params[static_cast<std::size_t>(DelayParam::lp_hz)] == Approx(5000.0f));

    // The Return faders: -60 is -inf, 0 dB notch, +6 at the top.
    CHECK(text(MasterCtl::return_a, -60.0f) == "-INF");
    CHECK(text(MasterCtl::return_a, 0.0f) == "+0.0");
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::return_a, -60.0f));
    CHECK(std::isinf(f.engine.return_level(0)));
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::return_b, 3.0f));
    CHECK(f.engine.return_level(1) == Approx(3.0f));
    CHECK(pun::ui::master_ctl_value(MasterCtl::return_a, f.v(), click) == -60.0f);

    // The REVERB.
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::reverb_size, 80.0f));
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::reverb_decay, 4.5f));
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::reverb_pre, 40.0f));
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::reverb_damp, 10.0f));
    CHECK(pun::ui::set_master_ctl(f.model, MasterCtl::reverb_width, 0.0f));
    const auto rv = f.engine.return_reverb_status().params;
    CHECK(rv[static_cast<std::size_t>(ReverbParam::size)] == Approx(0.8f));
    CHECK(rv[static_cast<std::size_t>(ReverbParam::decay)] == Approx(4.5f));
    CHECK(rv[static_cast<std::size_t>(ReverbParam::pre_delay)] == Approx(40.0f));
    CHECK(rv[static_cast<std::size_t>(ReverbParam::damp)] == Approx(0.1f));
    CHECK(rv[static_cast<std::size_t>(ReverbParam::width)] == 0.0f);
    CHECK(text(MasterCtl::reverb_decay, 4.5f) == "4.50S");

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

    // The master fader only cuts: its knob tops out at 0 dB.
    CHECK(pun::ui::master_ctl_spec(MasterCtl::level, f.v()).max == 0.0f);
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

    // Switches: OFF / ON, ST / PING, SYNC / FREE, the click's route and count-in.
    (void)f.update();
    for (const auto s : {MasterSwitch::delay_on, MasterSwitch::reverb_on, MasterSwitch::limit_on}) {
        CHECK(pun::ui::master_switch_index(s, f.v(), click) == 1); // ON by default (0090, 0091, 0092)
    }
    CHECK(pun::ui::master_switch_index(MasterSwitch::comp_on, f.v(), click) == 0);
    for (std::size_t i = 0; i < pun::ui::master_switch_count; ++i) {
        const auto s = static_cast<MasterSwitch>(i);
        const auto before = pun::ui::master_switch_index(s, f.v(), f.model.state().click);
        CHECK(pun::ui::press_master_switch(f.model, s, f.v(), f.model.state().click));
        (void)f.update();
        const auto n = static_cast<int>(pun::ui::master_switch_choices(s).size());
        CHECK(pun::ui::master_switch_index(s, f.v(), f.model.state().click) == (before + 1) % n);
    }
    CHECK_FALSE(f.engine.return_delay_status().on);
    CHECK(f.engine.master_comp().on);
    CHECK(f.engine.master_comp().auto_makeup);
    CHECK_FALSE(f.engine.master_limit().true_peak);
    CHECK(f.engine.return_reverb_status().params[static_cast<std::size_t>(ReverbParam::freeze)] == 1.0f);
    CHECK(f.engine.click_on());
    CHECK(f.engine.click_route() == pun::engine::Engine::ClickRoute::main);
    CHECK(f.engine.count_in_bars() == 1);
    CHECK(pun::ui::set_master_switch(f.model, MasterSwitch::count_in, 2));
    CHECK(f.engine.count_in_bars() == 2);
}

TEST_CASE("master: heads, GR, the cue list, feeds and the output picker", "[ui][master]")
{
    Fixture f;
    CHECK(pun::ui::delay_summary(f.v()) == "1/8D \xc2\xb7 FB 35% \xc2\xb7 ST");
    CHECK(pun::ui::reverb_summary(f.v()) == "2.0 S \xc2\xb7 PRE 10 MS");
    CHECK(pun::ui::limit_summary(f.v()) == "-0.3 DBFS \xc2\xb7 TP");
    CHECK(pun::ui::limit_latency_text(f.v()) == "LAT 64 FR \xc2\xb7 1.33 MS"); // 0092's default
    (void)f.model.set_return_delay_on(false);
    CHECK(pun::ui::delay_summary(f.v()).starts_with("OFF"));
    (void)f.model.set_return_reverb_param(ReverbParam::freeze, 1.0f);
    CHECK(pun::ui::reverb_summary(f.v()).starts_with("FROZEN"));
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

    // Which tracks feed each return: an amount above -inf, not muted.
    CHECK(pun::ui::return_feeds(f.v(), 0).empty());
    (void)f.model.set_track_send(0, 0, -10.0f);
    (void)f.model.set_track_send(2, 0, -6.0f);
    (void)f.model.set_track_send(2, 1, 0.0f);
    CHECK(pun::ui::return_feeds(f.v(), 0) == std::vector<std::size_t>{0, 2});
    CHECK(pun::ui::return_feeds(f.v(), 1) == std::vector<std::size_t>{2});
    (void)f.model.set_track_mute(2, true); // MUTE cuts both sends (0060)
    CHECK(pun::ui::return_feeds(f.v(), 0) == std::vector<std::size_t>{0});
    CHECK(pun::ui::return_feeds(f.v(), 1).empty());
    CHECK(pun::ui::feeds_text({}, 6) == "NO SENDS");
    CHECK(pun::ui::feeds_text({"T01", "T02", "T03"}, 2) == "FROM T01 T02 +1");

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

TEST_CASE("master: the delay's taps and the reverb's decay at 400", "[ui][master]")
{
    Fixture f;
    (void)f.model.set_return_delay_param(DelayParam::feedback, 0.5f);
    auto taps = pun::ui::delay_taps_picture(f.v(), 170);
    CHECK(taps.b.empty()); // ST: one line
    std::vector<float> peaks;
    for (const float y : taps.a) {
        if (y > 0.0f) {
            peaks.push_back(y);
        }
    }
    REQUIRE(peaks.size() == 8);
    for (std::size_t i = 0; i < peaks.size(); ++i) {
        CHECK(peaks[i] == Approx(std::pow(0.5f, static_cast<float>(i)))); // Fdbk per repeat
    }
    CHECK(taps.caption.starts_with("TAPS"));
    (void)f.model.set_return_delay_param(DelayParam::ping_pong, 1.0f);
    taps = pun::ui::delay_taps_picture(f.v(), 170);
    REQUIRE_FALSE(taps.b.empty());
    int left = 0;
    int right = 0;
    for (std::size_t i = 0; i < taps.a.size(); ++i) {
        left += taps.a[i] > 0.0f ? 1 : 0;
        right += taps.b[i] > 0.0f ? 1 : 0;
    }
    CHECK(left == 4); // PING alternates
    CHECK(right == 4);

    // The decay: from the pre-delay, falling to the bottom (-60 dB) at Decay;
    // the top end faster with Damp; flat while frozen.
    auto decay = pun::ui::reverb_decay_picture(f.v(), 101);
    CHECK(decay.a.front() == 0.0f); // nothing during Pre
    CHECK(*std::max_element(decay.a.begin(), decay.a.end()) == Approx(1.0f).margin(0.02));
    CHECK(decay.a.back() == 0.0f);
    for (std::size_t i = 0; i < decay.a.size(); ++i) {
        CHECK(decay.b[i] <= decay.a[i] + 1e-6f);
    }
    (void)f.model.set_return_reverb_param(ReverbParam::freeze, 1.0f);
    decay = pun::ui::reverb_decay_picture(f.v(), 101);
    CHECK(decay.a.back() == 1.0f);
    CHECK(decay.caption.starts_with("FROZEN"));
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
    CHECK(pun::ui::parse_master_action("master_return_a")->ctl == MasterCtl::return_a);
    CHECK(pun::ui::parse_master_action("master_limit_tp")->sw == MasterSwitch::limit_tp);
    CHECK_FALSE(pun::ui::parse_master_action("master_nothing"));
    CHECK_FALSE(pun::ui::parse_master_action("trackfx_level"));

    for (const auto* name : {"default", "reducing", "clip", "returns", "cue", "nocue", "click", "off", "pick", "device",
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
    CHECK(f.v().delay.on);
    CHECK(f.v().limit.on);
    CHECK(f.v().cue_mix == Approx(0.3f));
    CHECK(f.v().track_count == f.engine.track_count());
    // Elsewhere (the utility window, a mapping): seen by the next update.
    f.engine.set_master_comp_on(true);
    (void)f.engine.set_return_level(1, -3.0f);
    CHECK((f.update() & pun::ui::dirty_master_tab) != 0);
    CHECK(f.v().comp.on);
    CHECK(f.v().return_db[1] == Approx(-3.0f));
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
