// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The MASTER tab (issue #87; ADR 0066, 0089-0094, 0103): the plain part,
// unit tested without a window. The app's MasterTabComponent
// (app/src/ui/MasterTab) draws it with the 0102 primitives in the bottom row
// (F4), in master grey.
//
// - Left to right (0066): A DELAY ▸ B REVERB ▸ COMP ▸ LIMIT ▸ the master
//   fader and meter (CLIP) ▸ the outputs, CUE, PANIC (and the click at 400).
// - Each section: a head (the ON square; the name, its key settings and a
//   meter or GR readout), then its controls inline in rows of tiles.
// - Heights: 64 folded (the ON squares and names, both GR readouts, the
//   master meter and CLIP, a horizontal master level, who is on CUE, PANIC),
//   220 (every control), 400 (+ Tail on Stop, Freeze, Knee, Lookahead, True
//   Peak; the delay taps, the reverb decay curve, the COMP curve; the last 8
//   bars of GR and peak; which tracks feed each return; the click).
// - MIDI learn: app actions "master_<key>"; knobs are value actions. PANIC
//   is the top bar's "panic" (press: PANIC; held 1 s: PANIC HOLD).
//
// Message thread only.

#include <pun/ui/controls.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/track_fx.hpp>
#include <pun/ui/view_model.hpp>
#include <pun/ui/view_state.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

// ---------------------------------------------------------------------------
// Controls

// The knobs and faders (each a value).
enum class MasterCtl : std::uint8_t {
    delay_time,      // SYNC: a step over the 15 divisions and feels (slowest first); FREE: 1..2000 ms
    delay_fdbk,      // 0..95 %
    delay_hp,        // 20..20000 Hz (20: OFF)
    delay_lp,        // 20..20000 Hz (20000: OFF)
    delay_mix,       // 0..100 %
    return_a,        // the Return fader: -60 (-inf)..+6 dB
    reverb_size,     // 0..100 %
    reverb_decay,    // 0.2..20 s
    reverb_pre,      // 0..200 ms
    reverb_damp,     // 0..100 %
    reverb_width,    // 0..100 %
    return_b,
    comp_thresh, comp_ratio, comp_makeup, comp_attack, comp_release, comp_knee, // as a track's (0088)
    limit_ceiling,   // -12..0 dBFS
    limit_release,   // 1..1000 ms
    limit_lookahead, // 0..5 ms
    level,           // the master fader: -60 (-inf)..0 dB, cut only
    cue_mix,         // MAIN's share of the cue output, 0..100 % ("M30/C70")
    cue_level,       // -60 (-inf)..+6 dB
    click_level,     // -60 (-inf)..0 dB
    count
};
inline constexpr std::size_t master_ctl_count = static_cast<std::size_t>(MasterCtl::count);

// The switches: ON squares (in the heads) and choice tiles.
enum class MasterSwitch : std::uint8_t {
    delay_on, delay_sync, delay_ping, delay_tail,
    reverb_on, reverb_freeze, reverb_tail,
    comp_on, comp_auto,
    limit_on, limit_tp,
    click_on, click_route, count_in,
    count
};
inline constexpr std::size_t master_switch_count = static_cast<std::size_t>(MasterSwitch::count);
// The four ON squares (drawn in the heads, not as choice tiles).
[[nodiscard]] bool is_master_on_square(MasterSwitch sw) noexcept;

[[nodiscard]] ValueSpec master_ctl_spec(MasterCtl ctl, const ViewModel::MasterTabView& view);
// Title Case; compact: for a 44 px tile ("Fdbk", "Ceil").
[[nodiscard]] std::string_view master_ctl_label(MasterCtl ctl, bool compact = false);
// The knob's value now, in its spec's units.
[[nodiscard]] float master_ctl_value(MasterCtl ctl, const ViewModel::MasterTabView& view, const ClickView& click);
// The readout where format_value would not say it (1/8D, OFF, -INF, M30/C70).
[[nodiscard]] std::optional<std::string> master_ctl_text(MasterCtl ctl, const ViewModel::MasterTabView& view, float value);
// Sets a knob through the view model (the engine's call).
bool set_master_ctl(ViewModel& model, MasterCtl ctl, float value);

[[nodiscard]] std::string_view master_switch_label(MasterSwitch sw, bool compact = false);
[[nodiscard]] std::vector<std::string> master_switch_choices(MasterSwitch sw);
[[nodiscard]] int master_switch_index(MasterSwitch sw, const ViewModel::MasterTabView& view, const ClickView& click);
// A choice set, or (index -1) the next one (a tap, a learned press).
bool set_master_switch(ViewModel& model, MasterSwitch sw, int index);
bool press_master_switch(ViewModel& model, MasterSwitch sw, const ViewModel::MasterTabView& view, const ClickView& click);

// ---------------------------------------------------------------------------
// What the heads and parts say

// "1/8D · FB 35% · ST", "OFF · ..."
[[nodiscard]] std::string delay_summary(const ViewModel::MasterTabView& view);
// "2.0 S · PRE 10 MS", "FROZEN · ...", "OFF · ..."
[[nodiscard]] std::string reverb_summary(const ViewModel::MasterTabView& view);
// "-0.3 DBFS · TP · 1.33 MS", "OFF"
[[nodiscard]] std::string limit_summary(const ViewModel::MasterTabView& view);
// "LAT 64 FR · 1.33 MS"; "NO LATENCY" with the limiter OFF.
[[nodiscard]] std::string limit_latency_text(const ViewModel::MasterTabView& view);
// "GR -3.2", "GR 0.0".
[[nodiscard]] std::string gr_text(float db);
// The grey GR bar's 12 segments (0066): lit from the top, 1 dB each.
inline constexpr int gr_segments = 12;
[[nodiscard]] int gr_lit(float db) noexcept;
// "M30/C70".
[[nodiscard]] std::string cue_mix_text(float main_share);
// The tracks on cue, in engine order.
[[nodiscard]] std::vector<std::size_t> cued_tracks(const ViewModel::MasterTabView& view);
// "T02 +1" from the first's label; "NOBODY ON CUE".
[[nodiscard]] std::string cue_names(const std::vector<std::string>& labels);
// The tracks feeding a return, as labels: "T01 T03 +2" in `max` names; "NO SENDS".
[[nodiscard]] std::vector<std::size_t> return_feeds(const ViewModel::MasterTabView& view, std::size_t ret);
[[nodiscard]] std::string feeds_text(const std::vector<std::string>& labels, std::size_t max);

// The output picker's choices (0066: tap MAIN or CUE). CUE: NONE, then each
// pair past the first the device has ("OUT 3/4", ...; at most 7), then the
// other output devices (issue #104, 0128: "HEADPHONES 1/2"; up to
// `cue_choices_max` choices in all); MAIN: the first pair only (the
// engine's MAIN is the first two outputs, 0093).
inline constexpr std::size_t cue_choices_max = 12;
struct OutputChoice {
    int pair = 0;     // CUE: 0 none, 1 outs 3/4, ...; MAIN: 0
    std::string name; // "NONE", "OUT 3/4", "HEADPHONES 1/2"
    int device = -1;  // CUE: the index in OutputsView::cue_devices; -1: NONE or a pair
    [[nodiscard]] bool is_device() const noexcept { return device >= 0; }
};
[[nodiscard]] std::vector<OutputChoice> cue_output_choices(const OutputsView& outputs);
// The choice is the one in use (lit in the picker).
[[nodiscard]] bool cue_choice_selected(const OutputsView& outputs, const OutputChoice& choice);
// `outputs` as they will be once `choice` is picked (shown at once, before
// the next poll of the device adapter).
[[nodiscard]] OutputsView with_cue_choice(OutputsView outputs, const OutputChoice& choice);
// "OUT 1/2"; "NO DEVICE".
[[nodiscard]] std::string main_output_text(const OutputsView& outputs);
// "OUT 3/4", "HEADPHONES 1/2", "NONE", "NEEDS 4 OUTS", "NO DEVICE".
[[nodiscard]] std::string cue_output_text(const OutputsView& outputs);
// The CUE OUT box's title: "CUE OUT"; "CUE OUT · LOST" (the chosen device is
// not listed), "CUE OUT · DID NOT OPEN", "CUE OUT · NOT LIVE" (cued tracks
// are on MAIN).
[[nodiscard]] std::string cue_out_title(const OutputsView& outputs, bool cue_live);
// Why the cue controls are unavailable ("NEEDS 4 OUTS", "NO DEVICE"); empty: they are not.
[[nodiscard]] std::string cue_unavailable_reason(const OutputsView& outputs);

// Issue #104 (0128): the cue device's problem as the adapter reports it
// ("CUE DEVICE LOST: HEADPHONES. CUED TRACKS ARE ON MAIN."), for the message
// slot once each time a new one appears.
class CueProblemWatch {
public:
    // The text to post now, or empty (no problem, or the one already shown).
    [[nodiscard]] std::string update(const std::string& problem);
    // `problem` was posted another way (a pick that failed).
    void shown(const std::string& problem) { last_ = problem; }

private:
    std::string last_;
};

// The live pictures at 400 (FxPicture: `a` solid, `b` dashed).
// DELAY: its repeats over the first 8 (left; PING: right dashed).
[[nodiscard]] FxPicture delay_taps_picture(const ViewModel::MasterTabView& view, std::size_t points);
// REVERB: the level falling over time (Decay; dashed: the top end, Damp).
[[nodiscard]] FxPicture reverb_decay_picture(const ViewModel::MasterTabView& view, std::size_t points);

// ---------------------------------------------------------------------------
// Layout

namespace master {
inline constexpr int pad = 4;
inline constexpr int gap = 8;
inline constexpr int head_h = 44;
inline constexpr int label_h = 18;
inline constexpr int tile_min = 44;
inline constexpr int tile_w_max = 64;
inline constexpr int fader_w = 44;
inline constexpr int gr_w = 10;
inline constexpr int out_w = 76;
inline constexpr int cue_min = 4 * 44 + 3 * 4 + 64; // MIX, level, the cue list, HEIGHT
inline constexpr int history_h = 96;
inline constexpr int folded_head_max = 256;
} // namespace master

enum class MasterSection : std::uint8_t { delay, reverb, comp, limit, out, cue, count };
inline constexpr std::size_t master_section_count = static_cast<std::size_t>(MasterSection::count);

struct MasterLayout {
    BottomHeight height = BottomHeight::normal;
    std::array<Rect, master_section_count> section{};
    // The heads: the ON square is the head's left 44 px.
    Rect delay_head, reverb_head, comp_head, limit_head;
    std::array<Rect, master_ctl_count> ctl{};       // by MasterCtl; empty where not shown
    std::array<Rect, master_switch_count> sw{};     // choice tiles by MasterSwitch (not the ON squares)
    Rect comp_gr, limit_gr;                         // the grey 12-segment bars
    Rect limit_latency;                             // 220 / 400: the latency line
    Rect delay_picture, reverb_picture, comp_curve; // 400
    Rect delay_feeds, reverb_feeds;                 // 400: which tracks feed each return
    Rect comp_history, limit_history, history;      // 400: the last 8 bars (GR, GR, MAIN's peak)
    Rect meter;      // MAIN's stereo meter (64: also the CLIP tap)
    Rect clip;       // CLIP / the bar's peak (tap clears)
    Rect main_out;   // MAIN's output (tap: the picker)
    Rect cue_out;    // CUE's output (tap: the picker)
    Rect cue_list;   // the tracks on cue, a meter each (tap: all back to MAIN)
    Rect click_title;// 400: CLICK and its count-in
    Rect panic;
    Rect height_tile;
};
// The tab in a `width` x `height` block (64, 220 or 400; block coordinates).
[[nodiscard]] MasterLayout layout_master(int width, BottomHeight height);

// The output picker across the tab's top: a title, the choices, CANCEL.
struct MasterPickLayout {
    Rect title;
    std::vector<Rect> choices;
    Rect cancel;
};
[[nodiscard]] MasterPickLayout layout_master_pick(int width, BottomHeight height, std::size_t choices);

// ---------------------------------------------------------------------------
// The tab's modes

class MasterUi {
public:
    enum class Mode : std::uint8_t { controls, pick_main, pick_cue };
    [[nodiscard]] Mode mode() const noexcept { return mode_; }
    void open_main() noexcept { mode_ = Mode::pick_main; }
    void open_cue(const OutputsView& outputs) noexcept; // not while CUE is unavailable
    void back() noexcept { mode_ = Mode::controls; }
    // Every frame: the CUE picker closes when the device can no longer cue.
    void validate(const OutputsView& outputs) noexcept;

private:
    Mode mode_ = Mode::controls;
};

// ---------------------------------------------------------------------------
// MIDI learn

struct MasterAction {
    enum class Kind : std::uint8_t { ctl, sw, clip, cue_clear };
    Kind kind = Kind::ctl;
    MasterCtl ctl = MasterCtl::level;
    MasterSwitch sw = MasterSwitch::delay_on;
    friend bool operator==(const MasterAction&, const MasterAction&) = default;
};
// "master_delay_time", "master_return_a", "master_level", "master_limit_tp",
// "master_clip", "master_cue_clear", ...
[[nodiscard]] std::string master_action_name(const MasterAction& action);
[[nodiscard]] std::optional<MasterAction> parse_master_action(std::string_view name);
// A knob: a value action (a CC sets it on every move).
[[nodiscard]] bool is_master_value_action(std::string_view name);

// ---------------------------------------------------------------------------
// Debug (--demo-master=<state>): engine settings, the view state's meters
// and GR, and the polled view's cue pair.

struct MasterDemo {
    std::string name;
    bool meters = true;
    bool comp = false;          // the master COMP ON (Thresh -24, Ratio 4)
    float comp_gr_db = 0.0f;
    float limit_gr_db = 0.0f;
    bool limit_off = false;
    bool clip = false;
    bool returns_off = false;   // DELAY and REVERB OFF
    bool sends = false;         // tracks 1-3 send into the returns
    bool freeze = false;
    std::optional<float> level_db;
    int outputs = 2;            // the device's outputs (the view state)
    int cue_pair = 0;
    bool cue_live = false;      // the polled view (no 4-output device needed)
    // Issue #104: other output devices, the chosen one and whether it is open.
    std::vector<std::string> cue_devices;
    std::string cue_device;
    bool cue_device_open = false;
    std::vector<std::size_t> cued;
    bool click = false;         // CLICK on, count-in 1, counting
    MasterUi::Mode mode = MasterUi::Mode::controls;
};
// default, reducing, clip, returns, cue, nocue, click, off, pick; issue #104:
// device (CUE on a second device), lost (that device unplugged),
// pickdevice (the picker with pairs and devices).
[[nodiscard]] std::optional<MasterDemo> parse_master_demo(std::string_view name);
// The outputs the demo reports.
[[nodiscard]] OutputsView demo_outputs(const MasterDemo& demo);
void demo_master_state(ViewState& state, const MasterDemo& demo, double now_ms);

} // namespace pun::ui
