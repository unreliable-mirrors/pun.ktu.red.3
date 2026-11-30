// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/master_tab.hpp>
#include <pun/ui/tracks_row.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <limits>

namespace pun::ui {

namespace {

using engine::CompParam;
using engine::LimitParam;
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

std::string ms_text(double ms)
{
    return ms >= 1000.0 ? fixed(ms / 1000.0, 2) + "S" : std::to_string(static_cast<int>(std::lround(ms))) + "MS";
}

std::string db_text(float v)
{
    return v <= -60.0f || !(v == v) ? std::string("-INF") : signed_fixed(v, 1);
}

float lp(const MView& v, LimitParam p) noexcept
{
    return v.limit.params[static_cast<std::size_t>(p)];
}

float cp(const MView& v, CompParam p) noexcept
{
    return v.comp.params[static_cast<std::size_t>(p)];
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
    "comp_thresh", "comp_ratio", "comp_makeup", "comp_attack", "comp_release", "comp_knee", "limit_ceiling",
    "limit_release", "limit_lookahead", "level", "cue_mix", "cue_level", "click_level"};
constexpr std::array<std::string_view, master_switch_count> switch_keys{
    "comp_on", "comp_auto", "limit_on", "limit_tp", "click_on", "click_route", "count_in"};

} // namespace

// ---------------------------------------------------------------------------
// Controls

bool is_master_on_square(MasterSwitch sw) noexcept
{
    return sw == MasterSwitch::comp_on || sw == MasterSwitch::limit_on;
}

ValueSpec master_ctl_spec(MasterCtl ctl, const MView&)
{
    if (const auto c = comp_ctl(ctl)) {
        return end_ctl_value_spec(*c);
    }
    switch (ctl) {
    case MasterCtl::cue_level: return ValueSpec{-60.0f, 6.0f, 0.0f, 1, Curve::linear, ""};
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

std::optional<std::string> master_ctl_text(MasterCtl ctl, const MView&, float value)
{
    if (const auto c = comp_ctl(ctl)) {
        return end_ctl_value_text(*c, value);
    }
    switch (ctl) {
    case MasterCtl::level:
    case MasterCtl::cue_level:
    case MasterCtl::click_level: return db_text(value);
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
    switch (sw) {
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

// ---------------------------------------------------------------------------
// Layout

bool in_cue_block(MasterCtl ctl) noexcept
{
    return ctl == MasterCtl::cue_mix || ctl == MasterCtl::cue_level || ctl == MasterCtl::click_level;
}

bool in_cue_block(MasterSwitch sw) noexcept
{
    return sw == MasterSwitch::click_on || sw == MasterSwitch::click_route || sw == MasterSwitch::count_in;
}

MasterLayout layout_master(int width, BottomHeight height)
{
    using namespace master;
    MasterLayout l;
    l.height = height;
    const int W = std::max(width, 0);
    const int H = static_cast<int>(height);
    const bool grown = height == BottomHeight::grown;
    const bool wide = W >= wide_min;
    const auto ctl = [&](MasterCtl c) -> Rect& { return l.ctl[static_cast<std::size_t>(c)]; };
    const auto sw = [&](MasterSwitch s) -> Rect& { return l.sw[static_cast<std::size_t>(s)]; };
    const auto sec = [&](MasterSection s) -> Rect& { return l.section[static_cast<std::size_t>(s)]; };

    if (height == BottomHeight::folded) {
        // One row (ADR 0248): the COMP and LIMIT heads, MAIN's meter (CLIP),
        // the master level, CUE MIX, who is on cue; PANIC and HEIGHT on the
        // right.
        constexpr int g = 6;
        const int ry = (H - 44) / 2;
        int x = pad;
        const auto take = [&](int w) {
            const Rect r{x, ry, w, 44};
            x += w + g;
            return r;
        };
        l.comp_head = take(wide ? 256 : 180);
        l.limit_head = take(wide ? 256 : 180);
        sec(MasterSection::comp) = l.comp_head;
        sec(MasterSection::limit) = l.limit_head;
        l.meter = take(44);
        l.clip = l.meter;
        ctl(MasterCtl::level) = take(wide ? 240 : 140);
        sec(MasterSection::out) = Rect{l.meter.x, ry, ctl(MasterCtl::level).right() - l.meter.x, 44};
        ctl(MasterCtl::cue_mix) = take(wide ? 160 : 120);
        l.cue_list = take(wide ? 160 : 110);
        sec(MasterSection::cue) = Rect{ctl(MasterCtl::cue_mix).x, ry, l.cue_list.right() - ctl(MasterCtl::cue_mix).x, 44};
        l.height_tile = Rect{W - pad - side_w, ry, side_w, 44};
        const int pw = wide ? 140 : 100;
        l.panic = Rect{l.height_tile.x - g - pw, ry, pw, 44};
        return l;
    }

    // Left to right in signal order (ADR 0248): COMP > LIMIT > the master
    // fader with MAIN's meter and CLIP, the MAIN and CUE outputs, CUE MIX and
    // the CUE level, the cued tracks with ALL TO MAIN, the click (1920; at
    // 1280 at 400, under the cued tracks), PANIC, then VIEW's place and
    // HEIGHT.
    const int y0 = pad;
    const int ih = H - 2 * pad;
    const int bottom = y0 + ih;
    const int row_h = 80;                // label 18 + a 62 px tile
    const int kh2 = label_h + 44;        // 400: the second-level row
    const int r1 = y0 + head_h + 4;
    const int r2 = r1 + row_h + 4;
    const int r3 = r2 + row_h + 4;       // 400
    const int py = r3 + kh2 + 8;         // 400: the curve and the histories
    const auto col = [](int x0, int c, int tw) { return x0 + c * (tw + 4); };

    // COMP: 3 tiles a row and the GR bar.
    int x = pad;
    const int wc = wide ? 226 : 166;
    const int tc = (wc - 4 - gr_w - 2 * 4) / 3;
    sec(MasterSection::comp) = Rect{x, y0, wc, ih};
    l.comp_head = Rect{x, y0, wc, head_h};
    ctl(MasterCtl::comp_thresh) = Rect{col(x, 0, tc), r1, tc, row_h};
    ctl(MasterCtl::comp_ratio) = Rect{col(x, 1, tc), r1, tc, row_h};
    ctl(MasterCtl::comp_makeup) = Rect{col(x, 2, tc), r1, tc, row_h};
    ctl(MasterCtl::comp_attack) = Rect{col(x, 0, tc), r2, tc, row_h};
    ctl(MasterCtl::comp_release) = Rect{col(x, 1, tc), r2, tc, row_h};
    sw(MasterSwitch::comp_auto) = Rect{col(x, 2, tc), r2, tc, row_h};
    l.comp_gr = Rect{col(x, 3, tc), r1 + label_h, gr_w, r2 + row_h - r1 - label_h};
    if (grown) {
        ctl(MasterCtl::comp_knee) = Rect{col(x, 0, tc), r3, tc, kh2};
        l.comp_history = Rect{col(x, 1, tc), r3, wc - (tc + 4), kh2};
        l.comp_curve = Rect{x, py, wc, std::max(0, bottom - py)};
    }

    // The arrow from COMP into LIMIT.
    x += wc + gap;
    l.arrow = Rect{x, y0, arrow_w, ih};

    // LIMIT: 2 tiles, the latency under them, the GR bar.
    x += arrow_w + gap;
    const int wl = wide ? 156 : 116;
    const int tl = (wl - 4 - gr_w - 4) / 2;
    sec(MasterSection::limit) = Rect{x, y0, wl, ih};
    l.limit_head = Rect{x, y0, wl, head_h};
    ctl(MasterCtl::limit_ceiling) = Rect{col(x, 0, tl), r1, tl, row_h};
    ctl(MasterCtl::limit_release) = Rect{col(x, 1, tl), r1, tl, row_h};
    l.limit_latency = Rect{x, r2 + label_h, 2 * tl + 4, row_h - label_h};
    l.limit_gr = Rect{col(x, 2, tl), r1 + label_h, gr_w, r2 + row_h - r1 - label_h};
    if (grown) {
        ctl(MasterCtl::limit_lookahead) = Rect{col(x, 0, tl), r3, tl, kh2};
        sw(MasterSwitch::limit_tp) = Rect{col(x, 1, tl), r3, tl, kh2};
        l.limit_history = Rect{x, py, wl, std::max(0, bottom - py)};
    }

    // The master fader and MAIN's meter, CLIP / the bar's peak, the last 8
    // bars (400).
    x += wl + gap;
    const int wm = wide ? 128 : 96;
    const int meter_w = wide ? 28 : 22;
    sec(MasterSection::out) = Rect{x, y0, wm, ih};
    l.clip = Rect{x, bottom - 44, wm, 44};
    int out_bottom = l.clip.y - 4;
    if (grown) {
        l.history = Rect{x, out_bottom - history_h, wm, history_h};
        out_bottom = l.history.y - 4;
    }
    ctl(MasterCtl::level) = Rect{x, y0, wm - meter_w - 4, out_bottom - y0};
    l.meter = Rect{x + wm - meter_w, y0 + label_h, meter_w, out_bottom - y0 - label_h};

    // The outputs: MAIN over CUE (a tap: the picker).
    x += wm + gap;
    const int wo = wide ? 170 : 120;
    sec(MasterSection::outputs) = Rect{x, y0, wo, ih};
    const int oh = (ih - 4) / 2;
    l.main_out = Rect{x, y0, wo, oh};
    l.cue_out = Rect{x, y0 + oh + 4, wo, ih - oh - 4};

    // CUE MIX and the CUE level, full height.
    x += wo + gap;
    const int wq = wide ? 150 : 102;
    const int tq = (wq - 4) / 2;
    ctl(MasterCtl::cue_mix) = Rect{x, y0, tq, ih};
    ctl(MasterCtl::cue_level) = Rect{x + tq + 4, y0, wq - tq - 4, ih};

    // From the right: HEIGHT (VIEW's place above it), PANIC, the click (1920).
    const int sx = W - pad - side_w;
    l.height_tile = Rect{sx, bottom - 44, side_w, 44};
    l.view = Rect{sx, l.height_tile.y - gap - 44, side_w, 44};
    const int wp = wide ? 150 : 100;
    l.panic = Rect{sx - gap - wp, y0, wp, ih};
    int list_right = l.panic.x - gap;
    const auto click = [&](int cx, int cy, int tw, int th, bool grid) {
        const int c1 = cx + tw + 4;
        sw(MasterSwitch::click_on) = Rect{cx, cy, tw, th};
        ctl(MasterCtl::click_level) = Rect{c1, cy, tw, th};
        if (grid) { // 2 x 2
            sw(MasterSwitch::click_route) = Rect{cx, cy + th + 4, tw, th};
            sw(MasterSwitch::count_in) = Rect{c1, cy + th + 4, tw, th};
        } else { // a row of 4
            sw(MasterSwitch::click_route) = Rect{cx + 2 * (tw + 4), cy, tw, th};
            sw(MasterSwitch::count_in) = Rect{cx + 3 * (tw + 4), cy, tw, th};
        }
    };
    if (wide) {
        const int kx = list_right - click_w;
        sec(MasterSection::click) = Rect{kx, y0, click_w, ih};
        click(kx, y0, (click_w - 4) / 2, row_h, true);
        const int ty = y0 + 2 * row_h + 8;
        if (bottom - ty >= 30) {
            l.click_title = Rect{kx, ty, click_w, bottom - ty};
        }
        list_right = kx - gap;
    }

    // The cued tracks, ALL TO MAIN under them (and the click row at 1280, 400).
    const int lx = x + wq + gap;
    const int lw = std::max(cue_list_min, list_right - lx);
    int list_bottom = bottom;
    if (!wide && grown) {
        const int tk = (lw - 3 * 4) / 4;
        sec(MasterSection::click) = Rect{lx, bottom - kh2, lw, kh2};
        click(lx, bottom - kh2, tk, kh2, false);
        list_bottom = bottom - kh2 - 4;
    }
    l.cue_clear = Rect{lx, list_bottom - 44, lw, 44};
    l.cue_list = Rect{lx, y0, lw, l.cue_clear.y - 4 - y0};
    sec(MasterSection::cue) = Rect{ctl(MasterCtl::cue_mix).x, y0, lx + lw - ctl(MasterCtl::cue_mix).x, ih};

    // Issue #226 (ADR 0255): VIEW: SPECTRUM in the cue block's place, from
    // the outputs to PANIC: the chips row (the MAIN legend, 8 chips, CLEAR)
    // over the plot. The legend goes where the chips would drop under 44 px
    // with it (1280).
    {
        const int qx = sec(MasterSection::outputs).x;
        l.spectrum = Rect{qx, y0, std::max(0, l.panic.x - gap - qx), ih};
        const int n = static_cast<int>(spec_chips);
        const int clear_w = wide ? spec_clear_wide : spec_clear_narrow;
        l.spec_clear = Rect{l.spectrum.right() - clear_w, y0, clear_w, spec_chip_h};
        int cx = qx;
        const int room = l.spec_clear.x - spec_chip_gap - qx; // the chips (and the legend)
        if ((room - spec_main_w - spec_chip_gap - (n - 1) * spec_chip_gap) / n >= tile_min) {
            l.spec_main = Rect{qx, y0, spec_main_w, spec_chip_h};
            cx = l.spec_main.right() + spec_chip_gap;
        }
        const int area = l.spec_clear.x - spec_chip_gap - cx;
        const int cw = std::max(0, (area - (n - 1) * spec_chip_gap) / n);
        for (int i = 0; i < n; ++i) {
            l.spec_chips[static_cast<std::size_t>(i)] = Rect{cx + i * (cw + spec_chip_gap), y0, cw, spec_chip_h};
        }
        const int py0 = y0 + spec_chip_h + spec_row_gap;
        l.spec_plot = Rect{qx, py0, l.spectrum.w, std::max(0, bottom - py0)};
    }
    return l;
}

std::vector<KnobPanel> master_knob_panels(int width, BottomHeight height, bool spectrum, bool controls_shown)
{
    // Issue #238 (ADR 0275): COMP, LIMIT, and the fader with the cue's two;
    // issue #242 (ADR 0279): with their switches (the heads' ON squares,
    // AUTO, TP).
    const bool folded = height == BottomHeight::folded;
    const auto order = layout_master(width, folded ? BottomHeight::normal : height);
    const auto shown = folded ? layout_master(width, height) : order;
    const bool spec = spectrum && !folded;
    const auto grow = [](const Rect& r) { return r.empty() ? Rect{} : Rect{r.x - 2, r.y - 2, r.w + 4, r.h + 4}; };
    const auto span = [](const Rect& a, const Rect& b) {
        const int x = std::min(a.x, b.x);
        const int y = std::min(a.y, b.y);
        return Rect{x, y, std::max(a.right(), b.right()) - x, std::max(a.bottom(), b.bottom()) - y};
    };
    const auto at = [](const MasterLayout& l, MasterCtl c) { return l.ctl[static_cast<std::size_t>(c)]; };
    const auto section = [&](MasterSection s) { return shown.section[static_cast<std::size_t>(s)]; };

    // A knob or a switch.
    struct Item {
        bool is_sw = false;
        MasterCtl ctl = MasterCtl::count;
        MasterSwitch sw = MasterSwitch::count;
    };
    const auto knob = [](MasterCtl c) { return Item{false, c, MasterSwitch::count}; };
    const auto swi = [](MasterSwitch s) { return Item{true, MasterCtl::count, s}; };
    // Where an item is in a layout: an ON square is its head's left 44 px.
    const auto rect = [](const MasterLayout& l, const Item& it) {
        if (!it.is_sw) {
            return l.ctl[static_cast<std::size_t>(it.ctl)];
        }
        if (it.sw == MasterSwitch::comp_on || it.sw == MasterSwitch::limit_on) {
            const auto& head = it.sw == MasterSwitch::comp_on ? l.comp_head : l.limit_head;
            return head.empty() ? Rect{} : Rect{head.x, head.y, std::min(44, head.w), head.h};
        }
        return l.sw[static_cast<std::size_t>(it.sw)];
    };
    const auto hidden = [&](const Item& it) { return spec && (it.is_sw ? in_cue_block(it.sw) : in_cue_block(it.ctl)); };

    struct Group {
        std::string_view id;
        std::vector<Item> items;
        std::vector<Rect> areas;
    };
    std::vector<Group> groups;
    groups.push_back({"master_comp",
                      {swi(MasterSwitch::comp_on), knob(MasterCtl::comp_thresh), knob(MasterCtl::comp_ratio),
                       knob(MasterCtl::comp_makeup), knob(MasterCtl::comp_attack), knob(MasterCtl::comp_release),
                       swi(MasterSwitch::comp_auto), knob(MasterCtl::comp_knee)},
                      {grow(folded ? shown.comp_head : section(MasterSection::comp))}});
    groups.push_back({"master_limit",
                      {swi(MasterSwitch::limit_on), knob(MasterCtl::limit_ceiling), knob(MasterCtl::limit_release),
                       knob(MasterCtl::limit_lookahead), swi(MasterSwitch::limit_tp)},
                      {grow(folded ? shown.limit_head : section(MasterSection::limit))}});
    {
        // No choices or switches of its own (the click's are the click's).
        Group out{"master_out", {knob(MasterCtl::level), knob(MasterCtl::cue_mix), knob(MasterCtl::cue_level)}, {}};
        out.areas.push_back(grow(section(MasterSection::out)));
        if (folded) {
            out.areas.push_back(grow(at(shown, MasterCtl::cue_mix)));
        } else if (!spec) {
            out.areas.push_back(grow(span(at(shown, MasterCtl::cue_mix), at(shown, MasterCtl::cue_level))));
        }
        groups.push_back(std::move(out));
    }

    std::vector<KnobPanel> panels;
    panels.reserve(groups.size());
    for (auto& g : groups) {
        // Reading order where the tab lays them out (a control not laid out
        // at this height, Knee and TP at 220, isn't one).
        std::erase_if(g.items, [&](const Item& it) { return rect(order, it).empty(); });
        std::stable_sort(g.items.begin(), g.items.end(), [&](const Item& a, const Item& b) {
            const auto ra = rect(order, a);
            const auto rb = rect(order, b);
            return ra.y != rb.y ? ra.y < rb.y : ra.x < rb.x;
        });
        KnobPanel p;
        p.id = std::string(g.id);
        for (const auto& it : g.items) {
            MasterAction a{it.is_sw ? MasterAction::Kind::sw : MasterAction::Kind::ctl};
            if (it.is_sw) {
                a.sw = it.sw;
                p.add(master_action_name(a), choice_kind(master_switch_choices(it.sw)));
            } else {
                a.ctl = it.ctl;
                p.add(master_action_name(a));
            }
        }
        if (controls_shown) {
            for (const auto& r : g.areas) {
                if (!r.empty()) {
                    p.areas.push_back(r);
                }
            }
            for (const auto& it : g.items) {
                p.control_rects.push_back(hidden(it) ? Rect{} : rect(shown, it));
            }
        }
        panels.push_back(std::move(p));
    }
    return panels;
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
// The spectrum (issue #226)

SpectrumOverlay::Toggle SpectrumOverlay::toggle(std::size_t track)
{
    if (const auto it = std::find(tracks_.begin(), tracks_.end(), track); it != tracks_.end()) {
        tracks_.erase(it);
        ++serial_;
        return Toggle::removed;
    }
    if (full() || track >= max_tracks) {
        return Toggle::full;
    }
    tracks_.push_back(track);
    ++serial_;
    return Toggle::added;
}

bool SpectrumOverlay::clear()
{
    if (tracks_.empty()) {
        return false;
    }
    tracks_.clear();
    ++serial_;
    return true;
}

bool SpectrumOverlay::contains(std::size_t track) const noexcept
{
    return std::find(tracks_.begin(), tracks_.end(), track) != tracks_.end();
}

void SpectrumOverlay::set(const std::vector<std::uint32_t>& tracks)
{
    tracks_.clear();
    for (const auto t : tracks) {
        if (t < max_tracks && !contains(t) && !full()) {
            tracks_.push_back(t);
        }
    }
    ++serial_;
}

engine::SetSpectrum SpectrumOverlay::to_set() const
{
    engine::SetSpectrum s;
    for (const auto t : tracks_) {
        s.overlay.push_back(static_cast<std::uint32_t>(t));
    }
    return s;
}

void MasterSpectrumWants::sync(SpectrumTaps& taps, bool shown, const SpectrumOverlay& overlay)
{
    using engine::AnalysisPoint;
    // Let go first (a track taken off frees its point for one put on).
    for (auto it = posts_.begin(); it != posts_.end();) {
        if (!shown || !overlay.contains(*it)) {
            taps.unwant(AnalysisPoint::track_post, *it);
            it = posts_.erase(it);
        } else {
            ++it;
        }
    }
    if (main_ && !shown) {
        taps.unwant(AnalysisPoint::main);
        main_ = false;
    }
    if (!shown) {
        return;
    }
    if (!main_) {
        main_ = taps.want(AnalysisPoint::main);
    }
    for (const auto t : overlay.tracks()) {
        if (std::find(posts_.begin(), posts_.end(), t) == posts_.end() && taps.want(AnalysisPoint::track_post, t)) {
            posts_.push_back(t);
        }
    }
}

std::string spectrum_chip_text(std::size_t position, const std::string& name, bool names)
{
    const auto number = track_number(position);
    return names && !name.empty() ? number + " " + name : number;
}

std::string spectrum_caption(std::size_t overlays)
{
    std::string s = "MAIN \xc2\xb7 AFTER LIMIT";
    if (overlays > 0) {
        s += " \xc2\xb7 " + std::to_string(overlays) + " OF " + std::to_string(master_overlay_max);
    }
    return s;
}

std::string overlay_readout_text(const std::string& label, float db)
{
    return label + " " + spectrum_db_text(db);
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
    case MasterAction::Kind::view: return s + "view";
    case MasterAction::Kind::spectrum_track: {
        char b[8];
        std::snprintf(b, sizeof b, "%02d", std::clamp(a.track, 0, 99));
        return s + "spectrum_t" + b;
    }
    case MasterAction::Kind::spectrum_clear: return s + "spectrum_clear";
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
    if (name == "view") {
        a.kind = MasterAction::Kind::view;
        return a;
    }
    if (name == "spectrum_clear") {
        a.kind = MasterAction::Kind::spectrum_clear;
        return a;
    }
    if (constexpr std::string_view t = "spectrum_t"; name.starts_with(t)) {
        // t01..t16: two digits, a position on the TRACKS row.
        const auto digits = name.substr(t.size());
        if (digits.size() != 2 || !std::isdigit(static_cast<unsigned char>(digits[0])) ||
            !std::isdigit(static_cast<unsigned char>(digits[1]))) {
            return std::nullopt;
        }
        const int n = (digits[0] - '0') * 10 + (digits[1] - '0');
        if (n < 1 || n > static_cast<int>(max_tracks)) {
            return std::nullopt;
        }
        a.kind = MasterAction::Kind::spectrum_track;
        a.track = n;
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
        d.limit_off = true;
        d.level_db = -12.0f;
        d.meters = false;
    } else if (name == "spectrum") { // issue #226: real sound, the meters the engine's
        d.meters = false;
        d.level_db = -std::numeric_limits<float>::infinity();
        d.spectrum = true;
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
