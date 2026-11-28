// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/master_tab.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <limits>

namespace pun::ui {

namespace {

using engine::CompParam;
using engine::DelayParam;
using engine::LimitParam;
using engine::ReverbParam;
using engine::TremoloEffect;
using MView = ViewModel::MasterTabView;

constexpr std::string_view dot = " \xc2\xb7 "; // " · "
constexpr std::string_view prefix = "master_";
constexpr float minus_inf = -std::numeric_limits<float>::infinity();

std::string fixed(double v, int decimals)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.*f", decimals, v);
    return buf;
}

std::string signed_fixed(double v, int decimals)
{
    const auto s = fixed(v, decimals);
    return v >= 0.0 && s.front() != '-' ? "+" + s : s;
}

std::string hz_text(double hz)
{
    if (hz < 1000.0) {
        return std::to_string(static_cast<int>(std::lround(hz))) + "HZ";
    }
    return fixed(hz / 1000.0, hz < 10000.0 ? 2 : 1) + "K";
}

std::string ms_text(double ms)
{
    return ms >= 1000.0 ? fixed(ms / 1000.0, 2) + "S" : std::to_string(static_cast<int>(std::lround(ms))) + "MS";
}

std::string db_text(float v)
{
    return v <= -60.0f || !(v == v) ? std::string("-INF") : signed_fixed(v, 1);
}

float dp(const MView& v, DelayParam p) noexcept
{
    return v.delay.params[static_cast<std::size_t>(p)];
}

float rp(const MView& v, ReverbParam p) noexcept
{
    return v.reverb.params[static_cast<std::size_t>(p)];
}

float lp(const MView& v, LimitParam p) noexcept
{
    return v.limit.params[static_cast<std::size_t>(p)];
}

float cp(const MView& v, CompParam p) noexcept
{
    return v.comp.params[static_cast<std::size_t>(p)];
}

bool delay_free(const MView& v) noexcept
{
    return dp(v, DelayParam::time_mode) >= 0.5f;
}

int round_int(float v, int lo, int hi) noexcept
{
    return std::clamp(static_cast<int>(std::lround(v == v ? v : 0.0f)), lo, hi);
}

std::optional<EndCtl> comp_ctl(MasterCtl ctl) noexcept
{
    switch (ctl) {
    case MasterCtl::comp_thresh: return EndCtl::comp_thresh;
    case MasterCtl::comp_ratio: return EndCtl::comp_ratio;
    case MasterCtl::comp_makeup: return EndCtl::comp_makeup;
    case MasterCtl::comp_attack: return EndCtl::comp_attack;
    case MasterCtl::comp_release: return EndCtl::comp_release;
    case MasterCtl::comp_knee: return EndCtl::comp_knee;
    default: break;
    }
    return std::nullopt;
}

constexpr std::array<std::string_view, master_ctl_count> ctl_keys{
    "delay_time", "delay_fdbk", "delay_hp", "delay_lp", "delay_mix", "return_a",
    "reverb_size", "reverb_decay", "reverb_pre", "reverb_damp", "reverb_width", "return_b",
    "comp_thresh", "comp_ratio", "comp_makeup", "comp_attack", "comp_release", "comp_knee",
    "limit_ceiling", "limit_release", "limit_lookahead", "level", "cue_mix", "cue_level", "click_level"};
constexpr std::array<std::string_view, master_switch_count> switch_keys{
    "delay_on", "delay_sync", "delay_ping", "delay_tail", "reverb_on", "reverb_freeze", "reverb_tail",
    "comp_on", "comp_auto", "limit_on", "limit_tp", "click_on", "click_route", "count_in"};

std::string join_names(const std::vector<std::string>& labels, std::size_t max)
{
    std::string s;
    const auto n = std::min(labels.size(), max);
    for (std::size_t i = 0; i < n; ++i) {
        s += (i > 0 ? " " : "") + labels[i];
    }
    if (labels.size() > n) {
        s += " +" + std::to_string(labels.size() - n);
    }
    return s;
}

} // namespace

// ---------------------------------------------------------------------------
// Controls

bool is_master_on_square(MasterSwitch sw) noexcept
{
    return sw == MasterSwitch::delay_on || sw == MasterSwitch::reverb_on || sw == MasterSwitch::comp_on ||
           sw == MasterSwitch::limit_on;
}

ValueSpec master_ctl_spec(MasterCtl ctl, const MView& view)
{
    if (const auto c = comp_ctl(ctl)) {
        return end_ctl_value_spec(*c);
    }
    switch (ctl) {
    case MasterCtl::delay_time:
        if (delay_free(view)) {
            return ValueSpec{1.0f, 2000.0f, 375.0f, 0, Curve::exponential, "MS"};
        }
        return ValueSpec{0.0f, static_cast<float>(tremolo_sync_rates().size() - 1),
                         static_cast<float>(tremolo_rate_step(2, 2)), 0, Curve::linear, ""}; // 1/8D
    case MasterCtl::delay_fdbk: return ValueSpec{0.0f, 95.0f, 35.0f, 0, Curve::linear, "%"};
    case MasterCtl::delay_hp: return ValueSpec{20.0f, 20000.0f, 80.0f, 0, Curve::exponential, "HZ"};
    case MasterCtl::delay_lp: return ValueSpec{20.0f, 20000.0f, 8000.0f, 0, Curve::exponential, "HZ"};
    case MasterCtl::delay_mix:
    case MasterCtl::reverb_width: return ValueSpec{0.0f, 100.0f, 100.0f, 0, Curve::linear, "%"};
    case MasterCtl::return_a:
    case MasterCtl::return_b:
    case MasterCtl::cue_level: return ValueSpec{-60.0f, 6.0f, 0.0f, 1, Curve::linear, ""};
    case MasterCtl::reverb_size: return ValueSpec{0.0f, 100.0f, 50.0f, 0, Curve::linear, "%"};
    case MasterCtl::reverb_decay: return ValueSpec{0.2f, 20.0f, 2.0f, 1, Curve::exponential, "S"};
    case MasterCtl::reverb_pre: return ValueSpec{0.0f, 200.0f, 10.0f, 0, Curve::linear, "MS"};
    case MasterCtl::reverb_damp: return ValueSpec{0.0f, 100.0f, 40.0f, 0, Curve::linear, "%"};
    case MasterCtl::limit_ceiling: return ValueSpec{-12.0f, 0.0f, -0.3f, 1, Curve::linear, ""};
    case MasterCtl::limit_release: return ValueSpec{1.0f, 1000.0f, 50.0f, 0, Curve::exponential, "MS"};
    case MasterCtl::limit_lookahead: return ValueSpec{0.0f, 5.0f, 1.0f, 1, Curve::linear, "MS"};
    case MasterCtl::level: return ValueSpec{-60.0f, 0.0f, 0.0f, 1, Curve::linear, ""};
    case MasterCtl::cue_mix: return ValueSpec{0.0f, 100.0f, 30.0f, 0, Curve::linear, ""};
    case MasterCtl::click_level: return ValueSpec{-60.0f, 0.0f, -6.0f, 1, Curve::linear, ""};
    default: break;
    }
    return ValueSpec{};
}

std::string_view master_ctl_label(MasterCtl ctl, bool compact)
{
    if (const auto c = comp_ctl(ctl)) {
        return end_ctl_label(*c, compact);
    }
    switch (ctl) {
    case MasterCtl::delay_time: return "Time";
    case MasterCtl::delay_fdbk: return compact ? "Fdbk" : "Feedback";
    case MasterCtl::delay_hp: return "HP";
    case MasterCtl::delay_lp: return "LP";
    case MasterCtl::delay_mix: return "Mix";
    case MasterCtl::return_a:
    case MasterCtl::return_b: return compact ? "Ret" : "Return";
    case MasterCtl::reverb_size: return "Size";
    case MasterCtl::reverb_decay: return "Decay";
    case MasterCtl::reverb_pre: return "Pre";
    case MasterCtl::reverb_damp: return "Damp";
    case MasterCtl::reverb_width: return "Width";
    case MasterCtl::limit_ceiling: return compact ? "Ceil" : "Ceiling";
    case MasterCtl::limit_release: return compact ? "Rel" : "Release";
    case MasterCtl::limit_lookahead: return compact ? "Look" : "Lookahead";
    case MasterCtl::level: return compact ? "Mstr" : "Master";
    case MasterCtl::cue_mix: return compact ? "Mix" : "Cue Mix";
    case MasterCtl::cue_level: return compact ? "Cue" : "Cue Lvl";
    case MasterCtl::click_level: return compact ? "Lvl" : "Level";
    default: break;
    }
    return "";
}

float master_ctl_value(MasterCtl ctl, const MView& v, const ClickView& click)
{
    switch (ctl) {
    case MasterCtl::delay_time:
        if (delay_free(v)) {
            return dp(v, DelayParam::free_ms);
        }
        return static_cast<float>(tremolo_rate_step(round_int(dp(v, DelayParam::division), 0, 4),
                                                    round_int(dp(v, DelayParam::feel), 0, 2)));
    case MasterCtl::delay_fdbk: return dp(v, DelayParam::feedback) * 100.0f;
    case MasterCtl::delay_hp: return dp(v, DelayParam::hp_hz);
    case MasterCtl::delay_lp: return dp(v, DelayParam::lp_hz);
    case MasterCtl::delay_mix: return dp(v, DelayParam::mix) * 100.0f;
    case MasterCtl::return_a: return db_knob(v.return_db[0]);
    case MasterCtl::return_b: return db_knob(v.return_db[1]);
    case MasterCtl::reverb_size: return rp(v, ReverbParam::size) * 100.0f;
    case MasterCtl::reverb_decay: return rp(v, ReverbParam::decay);
    case MasterCtl::reverb_pre: return rp(v, ReverbParam::pre_delay);
    case MasterCtl::reverb_damp: return rp(v, ReverbParam::damp) * 100.0f;
    case MasterCtl::reverb_width: return rp(v, ReverbParam::width) * 100.0f;
    case MasterCtl::comp_thresh: return cp(v, CompParam::threshold);
    case MasterCtl::comp_ratio: return cp(v, CompParam::ratio);
    case MasterCtl::comp_makeup: return v.comp.auto_makeup ? v.comp.makeup_applied_db : cp(v, CompParam::makeup);
    case MasterCtl::comp_attack: return cp(v, CompParam::attack);
    case MasterCtl::comp_release: return cp(v, CompParam::release);
    case MasterCtl::comp_knee: return cp(v, CompParam::knee);
    case MasterCtl::limit_ceiling: return lp(v, LimitParam::ceiling);
    case MasterCtl::limit_release: return lp(v, LimitParam::release);
    case MasterCtl::limit_lookahead: return lp(v, LimitParam::lookahead);
    case MasterCtl::level: return std::min(db_knob(v.level_db), 0.0f);
    case MasterCtl::cue_mix: return v.cue_mix * 100.0f;
    case MasterCtl::cue_level: return db_knob(v.cue_level_db);
    case MasterCtl::click_level: return std::min(db_knob(click.level_db), 0.0f);
    case MasterCtl::count: break;
    }
    return 0.0f;
}

std::optional<std::string> master_ctl_text(MasterCtl ctl, const MView& v, float value)
{
    if (const auto c = comp_ctl(ctl)) {
        return end_ctl_value_text(*c, value);
    }
    switch (ctl) {
    case MasterCtl::delay_time: {
        if (delay_free(v)) {
            return ms_text(value);
        }
        const auto rates = tremolo_sync_rates();
        const auto& r = rates[static_cast<std::size_t>(round_int(value, 0, static_cast<int>(rates.size()) - 1))];
        return TremoloEffect::division_name(r.division, r.feel);
    }
    case MasterCtl::delay_hp: return value <= 20.5f ? std::string("OFF") : hz_text(value);
    case MasterCtl::delay_lp: return value >= 19990.0f ? std::string("OFF") : hz_text(value);
    case MasterCtl::return_a:
    case MasterCtl::return_b:
    case MasterCtl::level:
    case MasterCtl::cue_level:
    case MasterCtl::click_level: return db_text(value);
    case MasterCtl::reverb_decay: return fixed(value, value < 10.0f ? 2 : 1) + "S";
    case MasterCtl::limit_release: return ms_text(value);
    case MasterCtl::cue_mix: return cue_mix_text(value / 100.0f);
    default: break;
    }
    return std::nullopt;
}

bool set_master_ctl(ViewModel& m, MasterCtl ctl, float value)
{
    if (const auto c = comp_ctl(ctl)) {
        return m.set_master_comp_param(comp_param_of(*c), value);
    }
    switch (ctl) {
    case MasterCtl::delay_time: {
        if (delay_free(m.master_tab())) {
            return m.set_return_delay_param(DelayParam::free_ms, value);
        }
        const auto rates = tremolo_sync_rates();
        const auto& r = rates[static_cast<std::size_t>(round_int(value, 0, static_cast<int>(rates.size()) - 1))];
        return m.set_return_delay_param(DelayParam::division, static_cast<float>(r.division)) &&
               m.set_return_delay_param(DelayParam::feel, static_cast<float>(r.feel));
    }
    case MasterCtl::delay_fdbk: return m.set_return_delay_param(DelayParam::feedback, value / 100.0f);
    case MasterCtl::delay_hp: return m.set_return_delay_param(DelayParam::hp_hz, value);
    case MasterCtl::delay_lp: return m.set_return_delay_param(DelayParam::lp_hz, value);
    case MasterCtl::delay_mix: return m.set_return_delay_param(DelayParam::mix, value / 100.0f);
    case MasterCtl::return_a: return m.set_return_level(0, knob_db(value));
    case MasterCtl::return_b: return m.set_return_level(1, knob_db(value));
    case MasterCtl::reverb_size: return m.set_return_reverb_param(ReverbParam::size, value / 100.0f);
    case MasterCtl::reverb_decay: return m.set_return_reverb_param(ReverbParam::decay, value);
    case MasterCtl::reverb_pre: return m.set_return_reverb_param(ReverbParam::pre_delay, value);
    case MasterCtl::reverb_damp: return m.set_return_reverb_param(ReverbParam::damp, value / 100.0f);
    case MasterCtl::reverb_width: return m.set_return_reverb_param(ReverbParam::width, value / 100.0f);
    case MasterCtl::limit_ceiling: return m.set_master_limit_param(LimitParam::ceiling, value);
    case MasterCtl::limit_release: return m.set_master_limit_param(LimitParam::release, value);
    case MasterCtl::limit_lookahead: return m.set_master_limit_param(LimitParam::lookahead, value);
    case MasterCtl::level: return m.set_master_level(knob_db(std::min(value, 0.0f)));
    case MasterCtl::cue_mix: return m.set_cue_mix(value / 100.0f);
    case MasterCtl::cue_level: return m.set_cue_level(knob_db(value));
    case MasterCtl::click_level: return m.set_click_level_db(knob_db(std::min(value, 0.0f)));
    default: break;
    }
    return false;
}

std::string_view master_switch_label(MasterSwitch sw, bool compact)
{
    switch (sw) {
    case MasterSwitch::delay_on: return "Delay";
    case MasterSwitch::delay_sync: return "Sync";
    case MasterSwitch::delay_ping: return "Ping";
    case MasterSwitch::delay_tail:
    case MasterSwitch::reverb_tail: return compact ? "Tail" : "Tail on Stop";
    case MasterSwitch::reverb_on: return "Reverb";
    case MasterSwitch::reverb_freeze: return compact ? "Frz" : "Freeze";
    case MasterSwitch::comp_on: return "Comp";
    case MasterSwitch::comp_auto: return "Auto";
    case MasterSwitch::limit_on: return "Limit";
    case MasterSwitch::limit_tp: return compact ? "TP" : "True Peak";
    case MasterSwitch::click_on: return "Click";
    case MasterSwitch::click_route: return compact ? "To" : "Route";
    case MasterSwitch::count_in: return compact ? "Cnt" : "Count-In";
    case MasterSwitch::count: break;
    }
    return "";
}

std::vector<std::string> master_switch_choices(MasterSwitch sw)
{
    switch (sw) {
    case MasterSwitch::delay_sync: return {"SYNC", "FREE"};
    case MasterSwitch::delay_ping: return {"ST", "PING"};
    case MasterSwitch::click_route: return {"CUE", "MAIN"};
    case MasterSwitch::count_in: return {"OFF", "1 BAR", "2 BARS"};
    default: break;
    }
    return {"OFF", "ON"};
}

int master_switch_index(MasterSwitch sw, const MView& v, const ClickView& click)
{
    const auto b = [](bool on) { return on ? 1 : 0; };
    switch (sw) {
    case MasterSwitch::delay_on: return b(v.delay.on);
    case MasterSwitch::delay_sync: return b(delay_free(v));
    case MasterSwitch::delay_ping: return b(dp(v, DelayParam::ping_pong) >= 0.5f);
    case MasterSwitch::delay_tail: return b(dp(v, DelayParam::tail_on_stop) >= 0.5f);
    case MasterSwitch::reverb_on: return b(v.reverb.on);
    case MasterSwitch::reverb_freeze: return b(rp(v, ReverbParam::freeze) >= 0.5f);
    case MasterSwitch::reverb_tail: return b(rp(v, ReverbParam::tail_on_stop) >= 0.5f);
    case MasterSwitch::comp_on: return b(v.comp.on);
    case MasterSwitch::comp_auto: return b(v.comp.auto_makeup);
    case MasterSwitch::limit_on: return b(v.limit.on);
    case MasterSwitch::limit_tp: return b(v.limit.true_peak);
    case MasterSwitch::click_on: return b(click.on);
    case MasterSwitch::click_route: return b(click.route_main);
    case MasterSwitch::count_in: return static_cast<int>(std::min<std::uint32_t>(click.count_in_bars, 2));
    case MasterSwitch::count: break;
    }
    return 0;
}

bool set_master_switch(ViewModel& m, MasterSwitch sw, int index)
{
    const bool on = index == 1;
    const float f = on ? 1.0f : 0.0f;
    switch (sw) {
    case MasterSwitch::delay_on: return m.set_return_delay_on(on);
    case MasterSwitch::delay_sync: return m.set_return_delay_param(DelayParam::time_mode, f);
    case MasterSwitch::delay_ping: return m.set_return_delay_param(DelayParam::ping_pong, f);
    case MasterSwitch::delay_tail: return m.set_return_delay_param(DelayParam::tail_on_stop, f);
    case MasterSwitch::reverb_on: return m.set_return_reverb_on(on);
    case MasterSwitch::reverb_freeze: return m.set_return_reverb_param(ReverbParam::freeze, f);
    case MasterSwitch::reverb_tail: return m.set_return_reverb_param(ReverbParam::tail_on_stop, f);
    case MasterSwitch::comp_on: return m.set_master_comp_on(on);
    case MasterSwitch::comp_auto: return m.set_master_comp_auto(on);
    case MasterSwitch::limit_on: return m.set_master_limit_on(on);
    case MasterSwitch::limit_tp: return m.set_master_limit_true_peak(on);
    case MasterSwitch::click_on: m.set_click_on(on); return true;
    case MasterSwitch::click_route: m.set_click_route_main(on); return true;
    case MasterSwitch::count_in: return m.set_count_in_bars(static_cast<std::uint32_t>(std::clamp(index, 0, 2)));
    case MasterSwitch::count: break;
    }
    return false;
}

bool press_master_switch(ViewModel& m, MasterSwitch sw, const MView& v, const ClickView& click)
{
    const int count = static_cast<int>(master_switch_choices(sw).size());
    return set_master_switch(m, sw, next_choice(master_switch_index(sw, v, click), count));
}

// ---------------------------------------------------------------------------
// Texts

std::string delay_summary(const MView& v)
{
    const std::string time = delay_free(v) ? ms_text(dp(v, DelayParam::free_ms))
                                           : std::string(v.delay.division_name != nullptr ? v.delay.division_name : "");
    const std::string text = time + std::string(dot) + "FB " +
                             std::to_string(static_cast<int>(std::lround(dp(v, DelayParam::feedback) * 100.0f))) + "%" +
                             std::string(dot) + (dp(v, DelayParam::ping_pong) >= 0.5f ? "PING" : "ST");
    return v.delay.on ? text : "OFF" + std::string(dot) + text;
}

std::string reverb_summary(const MView& v)
{
    std::string text = fixed(rp(v, ReverbParam::decay), 1) + " S" + std::string(dot) + "PRE " +
                       std::to_string(static_cast<int>(std::lround(rp(v, ReverbParam::pre_delay)))) + " MS";
    if (rp(v, ReverbParam::freeze) >= 0.5f) {
        text = "FROZEN" + std::string(dot) + text;
    }
    return v.reverb.on ? text : "OFF" + std::string(dot) + text;
}

std::string limit_summary(const MView& v)
{
    const std::string text = fixed(lp(v, LimitParam::ceiling), 1) + " DBFS" + (v.limit.true_peak ? std::string(dot) + "TP" : "");
    return v.limit.on ? text : "OFF" + std::string(dot) + text;
}

std::string limit_latency_text(const MView& v)
{
    // From the settings: the latency in use follows once the audio thread
    // takes them (0092).
    const std::uint32_t frames =
        v.limit.on ? engine::limit_latency_frames(lp(v, LimitParam::lookahead), v.limit.true_peak, v.sample_rate) : 0u;
    if (frames == 0) {
        return "NO LATENCY";
    }
    const double ms = 1000.0 * static_cast<double>(frames) / v.sample_rate;
    return "LAT " + std::to_string(frames) + " FR" + std::string(dot) + fixed(ms, 2) + " MS";
}

std::string gr_text(float db)
{
    return db > 0.05f ? "GR -" + fixed(db, 1) : std::string("GR 0.0");
}

int gr_lit(float db) noexcept
{
    if (!(db > 0.05f)) {
        return 0;
    }
    return std::clamp(static_cast<int>(std::ceil(db - 0.05f)), 1, gr_segments);
}

std::string cue_mix_text(float main_share)
{
    const int m = std::clamp(static_cast<int>(std::lround(main_share * 100.0f)), 0, 100);
    return "M" + std::to_string(m) + "/C" + std::to_string(100 - m);
}

std::vector<std::size_t> cued_tracks(const MView& v)
{
    std::vector<std::size_t> out;
    for (std::size_t t = 0; t < v.track_count && t < v.cue.size(); ++t) {
        if (v.cue[t]) {
            out.push_back(t);
        }
    }
    return out;
}

std::string cue_names(const std::vector<std::string>& labels)
{
    if (labels.empty()) {
        return "NOBODY ON CUE";
    }
    return labels.size() == 1 ? labels[0] : labels[0] + " +" + std::to_string(labels.size() - 1);
}

std::vector<std::size_t> return_feeds(const MView& v, std::size_t ret)
{
    std::vector<std::size_t> out;
    if (ret >= v.feeds.size()) {
        return out;
    }
    for (std::size_t t = 0; t < max_tracks; ++t) {
        if ((v.feeds[ret] >> t) & 1u) {
            out.push_back(t);
        }
    }
    return out;
}

std::string feeds_text(const std::vector<std::string>& labels, std::size_t max)
{
    return labels.empty() ? std::string("NO SENDS") : "FROM " + join_names(labels, max);
}

std::vector<OutputChoice> cue_output_choices(const OutputsView& outputs)
{
    std::vector<OutputChoice> out{{0, "NONE"}};
    for (int p = 1; p <= 7 && 2 * p + 2 <= outputs.device_outputs; ++p) {
        out.push_back({p, "OUT " + std::to_string(2 * p + 1) + "/" + std::to_string(2 * p + 2)});
    }
    for (std::size_t d = 0; d < outputs.cue_devices.size() && out.size() < cue_choices_max; ++d) {
        out.push_back({0, outputs.cue_devices[d], static_cast<int>(d)});
    }
    return out;
}

bool cue_choice_selected(const OutputsView& outputs, const OutputChoice& choice)
{
    if (choice.is_device()) {
        return static_cast<std::size_t>(choice.device) < outputs.cue_devices.size() &&
               outputs.cue_devices[static_cast<std::size_t>(choice.device)] == outputs.cue_device;
    }
    return outputs.cue_device.empty() && choice.pair == std::max(outputs.cue_pair, 0);
}

OutputsView with_cue_choice(OutputsView outputs, const OutputChoice& choice)
{
    if (choice.is_device() && static_cast<std::size_t>(choice.device) < outputs.cue_devices.size()) {
        outputs.cue_pair = 0;
        outputs.cue_device = outputs.cue_devices[static_cast<std::size_t>(choice.device)];
        outputs.cue_device_open = true; // the next poll says whether it opened
    } else {
        outputs.cue_pair = std::max(choice.pair, 0);
        outputs.cue_device.clear();
        outputs.cue_device_open = false;
    }
    return outputs;
}

std::string cue_out_title(const OutputsView& outputs, bool cue_live)
{
    std::string title = "CUE OUT";
    if (!cue_unavailable_reason(outputs).empty()) {
        return title;
    }
    if (!outputs.cue_device.empty() && !outputs.cue_device_open) {
        return title + std::string(dot) + (outputs.cue_device_listed() ? "DID NOT OPEN" : "LOST");
    }
    return cue_live ? title : title + std::string(dot) + "NOT LIVE";
}

std::string CueProblemWatch::update(const std::string& problem)
{
    if (problem == last_) {
        return {};
    }
    last_ = problem;
    return problem;
}

std::string main_output_text(const OutputsView& outputs)
{
    return outputs.known() && outputs.device_outputs >= 2 ? "OUT 1/2" : "NO DEVICE";
}

std::string cue_output_text(const OutputsView& outputs)
{
    if (const auto reason = cue_unavailable_reason(outputs); !reason.empty()) {
        return reason;
    }
    if (!outputs.cue_device.empty()) {
        return outputs.cue_device;
    }
    if (outputs.cue_pair <= 0) {
        return "NONE";
    }
    return "OUT " + std::to_string(2 * outputs.cue_pair + 1) + "/" + std::to_string(2 * outputs.cue_pair + 2);
}

std::string cue_unavailable_reason(const OutputsView& outputs)
{
    if (!outputs.known()) {
        return "NO DEVICE";
    }
    return outputs.cue_available() ? std::string() : std::string("NEEDS 4 OUTS");
}

FxPicture delay_taps_picture(const MView& v, std::size_t points)
{
    FxPicture p;
    points = std::max<std::size_t>(points, 16);
    p.a.assign(points, 0.0f);
    const bool ping = dp(v, DelayParam::ping_pong) >= 0.5f;
    if (ping) {
        p.b.assign(points, 0.0f);
    }
    constexpr int repeats = 8;
    const float fb = std::clamp(dp(v, DelayParam::feedback), 0.0f, 0.95f);
    float amp = 1.0f;
    for (int n = 1; n <= repeats; ++n) {
        const auto i = static_cast<std::size_t>(std::lround(static_cast<double>(n) / (repeats + 0.5) *
                                                            static_cast<double>(points - 1)));
        auto& line = ping && n % 2 == 0 ? p.b : p.a;
        line[std::min(i, points - 1)] = amp;
        amp *= fb;
    }
    const std::string time = delay_free(v) ? ms_text(dp(v, DelayParam::free_ms))
                                           : std::string(v.delay.division_name != nullptr ? v.delay.division_name : "") +
                                                 std::string(dot) + ms_text(v.delay.time_ms);
    p.caption = "TAPS" + std::string(dot) + time + (ping ? std::string(dot) + "PING" : std::string());
    return p;
}

FxPicture reverb_decay_picture(const MView& v, std::size_t points)
{
    FxPicture p;
    points = std::max<std::size_t>(points, 16);
    p.a.resize(points);
    p.b.resize(points);
    const float decay = std::max(rp(v, ReverbParam::decay), 0.05f);
    const float pre = std::max(rp(v, ReverbParam::pre_delay), 0.0f) / 1000.0f;
    const float hf = std::max(decay * (1.0f - 0.95f * std::clamp(rp(v, ReverbParam::damp), 0.0f, 1.0f)), 0.01f);
    const bool frozen = rp(v, ReverbParam::freeze) >= 0.5f;
    const float span = pre + decay * 1.25f;
    for (std::size_t i = 0; i < points; ++i) {
        const float t = span * static_cast<float>(i) / static_cast<float>(points - 1);
        if (t < pre) {
            p.a[i] = 0.0f;
            p.b[i] = 0.0f;
            continue;
        }
        const float after = t - pre;
        p.a[i] = frozen ? 1.0f : std::clamp(1.0f - after / decay, 0.0f, 1.0f); // -60 dB over Decay
        p.b[i] = frozen ? 1.0f : std::clamp(1.0f - after / hf, 0.0f, 1.0f);
    }
    p.caption = frozen ? "FROZEN" + std::string(dot) + "HOLDS"
                       : "DECAY " + fixed(decay, 1) + " S" + std::string(dot) + "HF " + fixed(hf, 1) + " S";
    return p;
}

// ---------------------------------------------------------------------------
// Layout

MasterLayout layout_master(int width, BottomHeight height)
{
    using namespace master;
    MasterLayout l;
    l.height = height;
    const int W = std::max(width, 0);
    const int H = static_cast<int>(height);
    const bool grown = height == BottomHeight::grown;
    const auto ctl = [&](MasterCtl c) -> Rect& { return l.ctl[static_cast<std::size_t>(c)]; };
    const auto sw = [&](MasterSwitch s) -> Rect& { return l.sw[static_cast<std::size_t>(s)]; };
    const auto sec = [&](MasterSection s) -> Rect& { return l.section[static_cast<std::size_t>(s)]; };

    if (height == BottomHeight::folded) {
        // One row: the four heads, the meter (CLIP), the master level, who is
        // on CUE, PANIC, HEIGHT.
        constexpr int g = 6;
        const int ry = (H - 44) / 2;
        const int fixed_w = 44 + 112 + 120 + 88 + 44 + 8 * g;
        const int hw = std::clamp((W - 2 * pad - fixed_w) / 4, 44, folded_head_max);
        int x = pad;
        const auto take = [&](int w) {
            const Rect r{x, ry, w, 44};
            x += w + g;
            return r;
        };
        l.delay_head = take(hw);
        l.reverb_head = take(hw);
        l.comp_head = take(hw);
        l.limit_head = take(hw);
        sec(MasterSection::delay) = l.delay_head;
        sec(MasterSection::reverb) = l.reverb_head;
        sec(MasterSection::comp) = l.comp_head;
        sec(MasterSection::limit) = l.limit_head;
        // The rest right-aligned.
        x = W - pad - (44 + 112 + 120 + 88 + 44 + 4 * g);
        l.meter = take(44);
        l.clip = l.meter;
        ctl(MasterCtl::level) = take(112);
        sec(MasterSection::out) = Rect{l.meter.x, ry, ctl(MasterCtl::level).right() - l.meter.x, 44};
        l.cue_list = take(120);
        l.panic = take(88);
        l.height_tile = take(44);
        sec(MasterSection::cue) = Rect{l.cue_list.x, ry, l.height_tile.right() - l.cue_list.x, 44};
        return l;
    }

    const int y0 = pad;
    const int ih = H - 2 * pad;
    // Tile width: 44 to 64, the room above the minimum shared by 12 columns.
    const int fixed_w = 2 * pad + 5 * gap + (3 * 4 + 4 + fader_w) + (2 * 4 + 4 + fader_w) + (2 * 4 + 4 + gr_w) +
                        (4 + 4 + gr_w) + out_w + cue_min;
    const int tw = std::clamp(tile_min + (W - fixed_w - 12 * tile_min) / 12, tile_min, tile_w_max);
    const int row_h = 80;                // label 18 + a 62 px tile
    const int kh2 = label_h + 44;        // 400: the second-level row
    const int r1 = y0 + head_h + 4;
    const int r2 = r1 + row_h + 4;
    const int r3 = r2 + row_h + 4;       // 400
    const int py = r3 + kh2 + 8;         // 400: the pictures
    const int bottom = y0 + ih;
    const auto col = [&](int x0, int c) { return x0 + c * (tw + 4); };

    // A DELAY.
    int x = pad;
    const int wd = 4 * tw + 3 * 4 + 4 + fader_w;
    sec(MasterSection::delay) = Rect{x, y0, wd, ih};
    l.delay_head = Rect{x, y0, wd, head_h};
    ctl(MasterCtl::delay_time) = Rect{col(x, 0), r1, tw, row_h};
    sw(MasterSwitch::delay_sync) = Rect{col(x, 1), r1, tw, row_h};
    ctl(MasterCtl::delay_fdbk) = Rect{col(x, 2), r1, tw, row_h};
    sw(MasterSwitch::delay_ping) = Rect{col(x, 3), r1, tw, row_h};
    ctl(MasterCtl::delay_hp) = Rect{col(x, 0), r2, tw, row_h};
    ctl(MasterCtl::delay_lp) = Rect{col(x, 1), r2, tw, row_h};
    ctl(MasterCtl::delay_mix) = Rect{col(x, 2), r2, tw, row_h};
    ctl(MasterCtl::return_a) = Rect{col(x, 4), r1, fader_w, r2 + row_h - r1};
    if (grown) {
        sw(MasterSwitch::delay_tail) = Rect{col(x, 0), r3, tw, kh2};
        l.delay_picture = Rect{x, py, wd, std::max(0, bottom - 20 - py)};
        l.delay_feeds = Rect{x, bottom - 16, wd, 16};
    }

    // B REVERB.
    x += wd + gap;
    const int wr = 3 * tw + 2 * 4 + 4 + fader_w;
    sec(MasterSection::reverb) = Rect{x, y0, wr, ih};
    l.reverb_head = Rect{x, y0, wr, head_h};
    ctl(MasterCtl::reverb_size) = Rect{col(x, 0), r1, tw, row_h};
    ctl(MasterCtl::reverb_decay) = Rect{col(x, 1), r1, tw, row_h};
    ctl(MasterCtl::reverb_pre) = Rect{col(x, 2), r1, tw, row_h};
    ctl(MasterCtl::reverb_damp) = Rect{col(x, 0), r2, tw, row_h};
    ctl(MasterCtl::reverb_width) = Rect{col(x, 1), r2, tw, row_h};
    ctl(MasterCtl::return_b) = Rect{col(x, 3), r1, fader_w, r2 + row_h - r1};
    if (grown) {
        sw(MasterSwitch::reverb_freeze) = Rect{col(x, 0), r3, tw, kh2};
        sw(MasterSwitch::reverb_tail) = Rect{col(x, 1), r3, tw, kh2};
        l.reverb_picture = Rect{x, py, wr, std::max(0, bottom - 20 - py)};
        l.reverb_feeds = Rect{x, bottom - 16, wr, 16};
    }

    // COMP.
    x += wr + gap;
    const int wc = 3 * tw + 2 * 4 + 4 + gr_w;
    sec(MasterSection::comp) = Rect{x, y0, wc, ih};
    l.comp_head = Rect{x, y0, wc, head_h};
    ctl(MasterCtl::comp_thresh) = Rect{col(x, 0), r1, tw, row_h};
    ctl(MasterCtl::comp_ratio) = Rect{col(x, 1), r1, tw, row_h};
    ctl(MasterCtl::comp_makeup) = Rect{col(x, 2), r1, tw, row_h};
    ctl(MasterCtl::comp_attack) = Rect{col(x, 0), r2, tw, row_h};
    ctl(MasterCtl::comp_release) = Rect{col(x, 1), r2, tw, row_h};
    sw(MasterSwitch::comp_auto) = Rect{col(x, 2), r2, tw, row_h};
    l.comp_gr = Rect{col(x, 3), r1 + label_h, gr_w, r2 + row_h - r1 - label_h};
    if (grown) {
        ctl(MasterCtl::comp_knee) = Rect{col(x, 0), r3, tw, kh2};
        l.comp_history = Rect{col(x, 1), r3, wc - (tw + 4), kh2};
        l.comp_curve = Rect{x, py, wc, std::max(0, bottom - py)};
    }

    // LIMIT.
    x += wc + gap;
    const int wl = 2 * tw + 4 + 4 + gr_w;
    sec(MasterSection::limit) = Rect{x, y0, wl, ih};
    l.limit_head = Rect{x, y0, wl, head_h};
    ctl(MasterCtl::limit_ceiling) = Rect{col(x, 0), r1, tw, row_h};
    ctl(MasterCtl::limit_release) = Rect{col(x, 1), r1, tw, row_h};
    l.limit_latency = Rect{x, r2 + label_h, 2 * tw + 4, row_h - label_h};
    l.limit_gr = Rect{col(x, 2), r1 + label_h, gr_w, r2 + row_h - r1 - label_h};
    if (grown) {
        ctl(MasterCtl::limit_lookahead) = Rect{col(x, 0), r3, tw, kh2};
        sw(MasterSwitch::limit_tp) = Rect{col(x, 1), r3, tw, kh2};
        l.limit_history = Rect{x, py, wl, std::max(0, bottom - py)};
    }

    // The master fader and meter, CLIP / the bar's peak, the last 8 bars (400).
    x += wl + gap;
    sec(MasterSection::out) = Rect{x, y0, out_w, ih};
    l.clip = Rect{x, bottom - 44, out_w, 44};
    int out_bottom = l.clip.y - 4;
    if (grown) {
        l.history = Rect{x, out_bottom - history_h, out_w, history_h};
        out_bottom = l.history.y - 4;
    }
    ctl(MasterCtl::level) = Rect{x, y0, fader_w, out_bottom - y0};
    l.meter = Rect{x + fader_w + 4, y0 + label_h, out_w - fader_w - 4, out_bottom - y0 - label_h};

    // The outputs, CUE, (the click,) PANIC and HEIGHT.
    x += out_w + gap;
    const int wq = std::max(cue_min, W - pad - x);
    sec(MasterSection::cue) = Rect{x, y0, wq, ih};
    const int main_w = std::min(160, (wq - 4) / 3);
    l.main_out = Rect{x, y0, main_w, head_h};
    l.cue_out = Rect{x + main_w + 4, y0, wq - main_w - 4, head_h};
    ctl(MasterCtl::cue_mix) = Rect{x, r1, tw, row_h};
    ctl(MasterCtl::cue_level) = Rect{x + tw + 4, r1, tw, row_h};
    l.cue_list = Rect{x + 2 * (tw + 4), r1 + label_h, wq - 2 * (tw + 4), row_h - label_h};
    l.height_tile = Rect{x + wq - 44, bottom - 44, 44, 44};
    int panic_top = r2;
    if (grown) {
        sw(MasterSwitch::click_on) = Rect{x, r2, tw, row_h};
        ctl(MasterCtl::click_level) = Rect{x + (tw + 4), r2, tw, row_h};
        sw(MasterSwitch::click_route) = Rect{x + 2 * (tw + 4), r2, tw, row_h};
        sw(MasterSwitch::count_in) = Rect{x + 3 * (tw + 4), r2, tw, row_h};
        l.click_title = Rect{x + 4 * (tw + 4), r2 + label_h, std::max(0, wq - 4 * (tw + 4)), row_h - label_h};
        panic_top = r3;
    }
    const int panic_h = std::min(grown ? 96 : 80, bottom - panic_top);
    l.panic = Rect{x, bottom - panic_h, wq - 48, panic_h};
    return l;
}

MasterPickLayout layout_master_pick(int width, BottomHeight height, std::size_t choices)
{
    MasterPickLayout l;
    const bool folded = height == BottomHeight::folded;
    const int y = folded ? 4 : master::pad;
    const int h = folded ? 56 : 72;
    const int x0 = master::pad;
    const int w = std::max(0, width - 2 * master::pad);
    const int title_w = std::min(180, w / 4);
    const int cancel_w = std::min(96, w / 6);
    l.title = Rect{x0, y, title_w, h};
    l.cancel = Rect{x0 + w - cancel_w, y, cancel_w, h};
    const int x = l.title.right() + 6;
    const int span = l.cancel.x - 6 - x;
    const int n = static_cast<int>(std::max<std::size_t>(choices, 1));
    const int cw = std::min(160, (span - (n - 1) * 6) / n);
    for (int i = 0; i < static_cast<int>(choices); ++i) {
        l.choices.push_back(Rect{x + i * (cw + 6), y, cw, h});
    }
    return l;
}

// ---------------------------------------------------------------------------
// Modes

void MasterUi::open_cue(const OutputsView& outputs) noexcept
{
    if (outputs.cue_available()) {
        mode_ = Mode::pick_cue;
    }
}

void MasterUi::validate(const OutputsView& outputs) noexcept
{
    if (mode_ == Mode::pick_cue && !outputs.cue_available()) {
        mode_ = Mode::controls;
    }
}

// ---------------------------------------------------------------------------
// MIDI learn

std::string master_action_name(const MasterAction& a)
{
    std::string s(prefix);
    switch (a.kind) {
    case MasterAction::Kind::ctl: return s + std::string(ctl_keys[static_cast<std::size_t>(a.ctl)]);
    case MasterAction::Kind::sw: return s + std::string(switch_keys[static_cast<std::size_t>(a.sw)]);
    case MasterAction::Kind::clip: return s + "clip";
    case MasterAction::Kind::cue_clear: return s + "cue_clear";
    }
    return s;
}

std::optional<MasterAction> parse_master_action(std::string_view name)
{
    if (!name.starts_with(prefix)) {
        return std::nullopt;
    }
    name.remove_prefix(prefix.size());
    MasterAction a;
    if (name == "clip") {
        a.kind = MasterAction::Kind::clip;
        return a;
    }
    if (name == "cue_clear") {
        a.kind = MasterAction::Kind::cue_clear;
        return a;
    }
    for (std::size_t i = 0; i < ctl_keys.size(); ++i) {
        if (name == ctl_keys[i]) {
            a.kind = MasterAction::Kind::ctl;
            a.ctl = static_cast<MasterCtl>(i);
            return a;
        }
    }
    for (std::size_t i = 0; i < switch_keys.size(); ++i) {
        if (name == switch_keys[i]) {
            a.kind = MasterAction::Kind::sw;
            a.sw = static_cast<MasterSwitch>(i);
            return a;
        }
    }
    return std::nullopt;
}

bool is_master_value_action(std::string_view name)
{
    const auto a = parse_master_action(name);
    return a && a->kind == MasterAction::Kind::ctl;
}

// ---------------------------------------------------------------------------
// Debug

std::optional<MasterDemo> parse_master_demo(std::string_view name)
{
    MasterDemo d;
    d.name = std::string(name);
    if (name == "default") {
    } else if (name == "reducing") {
        d.comp = true;
        d.comp_gr_db = 4.5f;
        d.limit_gr_db = 2.8f;
    } else if (name == "clip") {
        d.limit_off = true;
        d.clip = true;
    } else if (name == "returns") {
        d.sends = true;
        d.freeze = true;
    } else if (name == "cue") {
        d.outputs = 4;
        d.cue_pair = 1;
        d.cue_live = true;
        d.cued = {1, 2};
    } else if (name == "nocue") {
        d.outputs = 2;
        d.cued = {1};
    } else if (name == "click") {
        d.outputs = 4;
        d.cue_pair = 1;
        d.cue_live = true;
        d.click = true;
    } else if (name == "off") {
        d.returns_off = true;
        d.limit_off = true;
        d.level_db = -12.0f;
        d.meters = false;
    } else if (name == "pick") {
        d.outputs = 8;
        d.cue_pair = 1;
        d.cue_live = true;
        d.mode = MasterUi::Mode::pick_cue;
    } else if (name == "device" || name == "lost" || name == "pickdevice") { // issue #104
        d.outputs = name == "pickdevice" ? 4 : 2;
        d.cue_devices = {"HEADPHONES (REALTEK) 1/2", "SPEAKERS (USB DAC) 1/2"};
        d.cue_device = "HEADPHONES (REALTEK) 1/2";
        d.cue_device_open = true;
        d.cue_live = true;
        d.cued = {1, 2};
        if (name == "lost") {
            d.cue_devices.erase(d.cue_devices.begin());
            d.cue_device_open = false;
            d.cue_live = false;
        } else if (name == "pickdevice") {
            d.mode = MasterUi::Mode::pick_cue;
        }
    } else {
        return std::nullopt;
    }
    return d;
}

OutputsView demo_outputs(const MasterDemo& demo)
{
    OutputsView o{demo.outputs, demo.cue_pair};
    o.cue_devices = demo.cue_devices;
    o.cue_device = demo.cue_device;
    o.cue_device_open = demo.cue_device_open;
    return o;
}

void demo_master_state(ViewState& state, const MasterDemo& demo, double now_ms)
{
    auto& m = state.master;
    state.outputs = demo_outputs(demo);
    if (demo.meters) {
        const double phase = now_ms / 1000.0;
        const auto wobble = [&](double speed, double offset, double base, double depth) {
            return static_cast<float>(base + depth * std::sin(phase * speed + offset));
        };
        const float main = demo.comp || demo.clip ? wobble(1.7, 0.0, 0.93, 0.04) : wobble(1.7, 0.0, 0.55, 0.2);
        m.peak = {demo.clip ? 1.12f : main, demo.clip ? 1.04f : main * 0.95f};
        m.return_peak[0] = {wobble(2.3, 1.0, 0.3, 0.15), wobble(2.3, 2.0, 0.28, 0.15)};
        m.return_peak[1] = {wobble(1.1, 0.5, 0.25, 0.1), wobble(1.1, 0.9, 0.24, 0.1)};
        m.peak_bars = {0.42f, 0.55f, 0.5f, 0.61f, demo.clip ? 1.08f : 0.7f, 0.58f, 0.63f, m.peak[0]};
        if (demo.cue_live && !demo.cued.empty()) {
            m.cue_peak = {wobble(2.0, 0.3, 0.45, 0.15), wobble(2.0, 0.6, 0.43, 0.15)};
        }
        for (const auto t : demo.cued) {
            if (t < max_tracks) {
                const float p = wobble(1.9, static_cast<double>(t), 0.5, 0.2);
                state.tracks[t].out_peak = {p, p * 0.9f};
            }
        }
    }
    m.comp_gr_db = demo.comp_gr_db;
    m.limit_gr_db = demo.limit_gr_db;
    if (demo.comp_gr_db > 0.0f || demo.limit_gr_db > 0.0f) {
        m.comp_gr_bars = {2.0f, 3.5f, 3.0f, 4.8f, 5.5f, 4.0f, 3.2f, demo.comp_gr_db};
        m.limit_gr_bars = {0.5f, 1.2f, 0.8f, 2.5f, 3.1f, 1.9f, 1.4f, demo.limit_gr_db};
    }
    if (demo.clip) {
        m.clip = true;
    }
    if (demo.click) {
        state.click.count_in_left = 3;
    }
}

} // namespace pun::ui
