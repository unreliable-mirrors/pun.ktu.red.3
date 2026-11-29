// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The TRACK FX tab (issue #86; ADR 0060, 0067, 0077-0081, 0087-0089, 0093):
// the plain part, unit tested without a window. The app's TrackFxComponent
// (app/src/ui/TrackFx) draws it with the 0102 primitives in the bottom row
// (F2), in the selected track's colour.
//
// - CHAIN ON / BYPASS and the HEIGHT tile in a column on the left.
// - 4 fixed effect slots (at most 256 px; fluid below that), each with its
//   type's controls inline (no detail strip): a head (the ON square; the
//   name, key settings and an 8-segment output meter; a long press or a
//   right-click opens the edit strip), then the controls in rows of tiles.
//   Slots never move: an empty slot is + ADD (the add strip for that slot).
// - The channel end: COMP (ON, Thresh, Ratio, Makeup, Attack, Release, AUTO,
//   the grey GR bar), the output (Level, the stereo meter, the bar's peak and
//   the CLIP latch), Pan, MUTE, SOLO, CUE, and sends A / B with POST / PRE.
// - Heights: 64 folded (ON squares, names, meters, COMP ON and GR, a
//   horizontal Level, MUTE, SOLO, CUE, the send amounts as text), 220 (every
//   control), 400 (+ a live picture per effect, the second-level settings,
//   COMP's Knee and transfer curve, the peak of the last 8 bars, where each
//   send goes).
// - MIDI learn: app actions that follow the selected track ("trackfx_fx2_drive",
//   "trackfx_level"), or pinned to an engine track ("trackfx_t03_fx1_on");
//   knobs are value actions.
//
// Message thread only.

#include <pun/engine/effect.hpp>
#include <pun/engine/fx_chain.hpp>
#include <pun/engine/track_compressor.hpp>
#include <pun/engine/track_send.hpp>
#include <pun/ui/controls.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/view_state.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pun::ui {

// The slots the tab shows: 4 (0060), until the 8-slot tab (issue #219, ADR
// 0248). The engine has engine::fx_slot_count (8, ADR 0245); learn actions
// reach every one of them (trackfx_fx1 .. trackfx_fx8).
inline constexpr std::size_t track_fx_slots = 4;
static_assert(track_fx_slots <= engine::fx_slot_count);

// The types + ADD offers, in order (the test effect is the utility window's).
inline constexpr std::array<engine::EffectType, 8> track_fx_addable{
    engine::EffectType::tremolo, engine::EffectType::distortion, engine::EffectType::bitcrusher,
    engine::EffectType::filter,  engine::EffectType::lofi,       engine::EffectType::autopan,
    engine::EffectType::delay,   engine::EffectType::reverb}; // LO-FI: #193; AUTOPAN: #215; DELAY, REVERB: #220

// "TREMOLO", "DISTORTION", "BITCRUSHER", "FILTER", "LO-FI", "AUTOPAN", "DELAY", "REVERB", "TEST"; "" for none.
[[nodiscard]] std::string track_fx_name(engine::EffectType type);
// Filled slots (holes allowed: slots never move).
[[nodiscard]] std::size_t track_fx_count(const engine::FxChainStatus& chain) noexcept;

// ---------------------------------------------------------------------------
// Meters

// The 8-segment output meter of a slot (0060): 7 segments up to 0 dBFS (6 dB
// each, from -42 dB), the 8th red only above 0 dB.
struct SegmentMeter {
    int lit = 0;       // 0..7
    bool over = false; // above 0 dB: the red 8th
    friend bool operator==(const SegmentMeter&, const SegmentMeter&) = default;
};
[[nodiscard]] SegmentMeter segment_meter(float peak) noexcept;
// A channel meter's fill: 0..1 over -60..0 dBFS (0 below), and above 0 dB.
[[nodiscard]] float meter_fill(float peak) noexcept;
// "-3.2", "+0.4", "-INF".
[[nodiscard]] std::string peak_text(float peak);

// ---------------------------------------------------------------------------
// An effect's controls

enum class TfxCtlKind : std::uint8_t { choice, tile };

// A control of an effect type. `mix` is the slot's Mix (the chain's); the
// others are the effect's parameters. Second-level ones show at 400 only.
struct TfxCtlSpec {
    std::string_view key;   // MIDI learn's name ("drive"); unique across the types
    std::string_view label; // Title Case (0102)
    TfxCtlKind kind = TfxCtlKind::tile;
    bool second = false;    // 400 only (0060: Rate Mode, On Scene Launch, Auto Gain, Dither, Slope)
    std::string_view compact; // the label under 100 px ("Mode" for Rate Mode); empty: the same
                              // (DELAY / REVERB, issue #220: where the label doesn't fit, "Frz")
    // The type's big tile (LO-FI's AGE, issue #193): two rows tall in the
    // first column, where the slot has room for it and every other tile.
    bool big = false;
    // A choice filled (lit) at its second value (issue #220: REVERB's FROZEN,
    // Tail on Stop ON).
    bool lit = false;
};
[[nodiscard]] std::span<const TfxCtlSpec> track_fx_controls(engine::EffectType type) noexcept;
// The columns a type's tiles keep at every width (issue #220, ADR 0248:
// DELAY's and REVERB's one 3 x 2), the tiles as wide as the slot allows;
// 0: as many as fit, at most tile_w_max wide.
[[nodiscard]] int track_fx_grid_columns(engine::EffectType type) noexcept;
[[nodiscard]] std::size_t track_fx_main_count(engine::EffectType type) noexcept; // those not second
[[nodiscard]] std::optional<std::size_t> track_fx_control_index(engine::EffectType type, std::string_view key) noexcept;
[[nodiscard]] std::vector<std::string> track_fx_ctl_choices(engine::EffectType type, std::size_t ctl);
// The range depends on the settings (TREMOLO's Rate: synced steps or FREE Hz).
[[nodiscard]] ValueSpec track_fx_ctl_value_spec(const engine::FxSlotStatus& slot, std::size_t ctl);
// A tile's readout where format_value would not say it (TREMOLO's 1/16T,
// BITCRUSHER's rate at the engine's sample rate); nullopt: format_value.
[[nodiscard]] std::optional<std::string> track_fx_value_text(const engine::FxSlotStatus& slot, std::size_t ctl,
                                                             float value, double sample_rate);

// TREMOLO's synced rates, slowest first: the 15 divisions and feels by
// length ("1/2D", "1/2", "1/4D", "1/2T", ...).
struct SyncRate {
    int division = 0;
    int feel = 0;
};
[[nodiscard]] std::span<const SyncRate> tremolo_sync_rates() noexcept;
[[nodiscard]] int tremolo_rate_step(int division, int feel) noexcept;
// AUTOPAN's (issue #215, ADR 0244): the 24 of 4 BARS .. 1/32 the same way
// ("4 BARS D", "4 BARS", "2 BARS D", "4 BARS T", ... "1/32T").
[[nodiscard]] std::span<const SyncRate> autopan_sync_rates() noexcept;
[[nodiscard]] int autopan_rate_step(int division, int feel) noexcept;
// DELAY's (issue #220): TREMOLO's 15, its `rate` parameter (division x 3 +
// feel, DelayEffect) as a step of tremolo_sync_rates() and back.
[[nodiscard]] int delay_rate_step(int rate_index) noexcept;
[[nodiscard]] int delay_rate_index(int step) noexcept;

struct TfxCtlState {
    int index = 0;       // choices
    float value = 0.0f;  // tiles, in the ValueSpec's units
    bool dim = false;    // 40%: not in use
    friend bool operator==(const TfxCtlState&, const TfxCtlState&) = default;
};
[[nodiscard]] TfxCtlState track_fx_ctl_state(const engine::FxSlotStatus& slot, std::size_t ctl);

// The writes for a control set by the player: (parameter index, value), or
// (mix_index, Mix 0..1).
inline constexpr std::size_t mix_index = engine::effect_param_count; // 8: the slot's Mix
using TfxWrites = std::vector<std::pair<std::size_t, float>>;
[[nodiscard]] TfxWrites track_fx_set_choice(const engine::FxSlotStatus& slot, std::size_t ctl, int index);
[[nodiscard]] TfxWrites track_fx_set_value(const engine::FxSlotStatus& slot, std::size_t ctl, float value);

// The head's key settings: "1/16 · SINE · 62%", "SOFT · +12 DB · 80%",
// "08 BIT · 12.0K · 50%", "LP · 1000 HZ · RESO 0.20", "AGE 40% · 2 MS LATE",
// "1/8D · FB 35% · ST" / "375 MS · FB 35% · PING", "2.0 S · PRE 10 MS" /
// "FROZEN · 2.0 S · PRE 10 MS"; "OFF · ..." when off.
[[nodiscard]] std::string track_fx_summary(const engine::FxSlotStatus& slot, double sample_rate);

// One slot as drawn (compared to repaint only on a change).
struct TrackFxSlotLook {
    bool empty = true;
    std::string name;      // "01 TREMOLO"; empty: "+ ADD"
    std::string summary;
    bool on = true;
    bool bypassed = false;
    SegmentMeter meter;
    friend bool operator==(const TrackFxSlotLook&, const TrackFxSlotLook&) = default;
};
[[nodiscard]] TrackFxSlotLook track_fx_slot_look(std::size_t slot, const engine::FxSlotStatus& status, bool bypass,
                                                 const std::array<float, 2>& peak, double sample_rate);

// LO-FI (issue #193, ADR 0222 / 0225): a band knob's readout from its 0..1
// value: "OPEN" at 0, else the corner, "640HZ" / "4.2K" (LOW-PASS 20 kHz
// x 20^-v, HIGH-PASS 20 Hz x 50^v). The delay's latency, "2 MS LATE".
[[nodiscard]] std::string lofi_band_text(bool low_pass, float value);
[[nodiscard]] std::string lofi_latency_text(double sample_rate);

// The live picture at 400 (0060): y values 0..1 (1 the top) at `points`
// evenly spaced x positions. `a` solid, `b` dashed (TREMOLO: the right side;
// DISTORTION: clean; BITCRUSHER: the input; FILTER: 0 dB; LO-FI: 0 dB under
// its band, with AGE, captioned "LO-FI · 2 MS LATE"). AUTOPAN (issue #215)
// has no curves: a left-right line (`pan_line`), its swing either side of
// the centre (`reach`, DEPTH 0..1) and a dot drawn live at autopan_position(),
// captioned "PAN · L50 TO R50".
// DELAY (issue #220) has its taps: each repeat's level (0..1, the first 1,
// then Feedback per repeat) as a bar at even steps; with PING the even
// repeats (the right side) dashed. Captioned "TAPS 375 MS APART · FB 35%"
// (the synced time at `tempo_bpm`). REVERB its decay as explicit points
// (x, y 0..1; the y axis 0 to -60 dB, guides at -20 and -40): flat until
// Pre, up to 0 dB, down to -60 dB over Decay (solid); the top end's fall,
// Decay x (1 - 0.95 Damp), dashed; frozen a flat hold near 0 dB.
struct FxPicture {
    std::vector<float> a;
    std::vector<float> b;
    std::string caption;
    bool pan_line = false;
    float reach = 0.0f;
    std::vector<float> taps;  // DELAY
    bool taps_ping = false;   // the even taps dashed
    std::vector<std::array<float, 2>> solid;  // REVERB: (x, y) polylines
    std::vector<std::array<float, 2>> dashed;
    std::vector<float> guides; // dim horizontal lines at these y
};
[[nodiscard]] FxPicture track_fx_picture(const engine::FxSlotStatus& slot, std::size_t points, double tempo_bpm = 120.0);
// DELAY's repeat time in ms (synced at `tempo_bpm`, or FREE), 1..2000.
[[nodiscard]] double delay_time_ms(const engine::FxSlotStatus& slot, double tempo_bpm) noexcept;

// AUTOPAN's position (issue #215), -1 (left) .. +1 (right), worked out as the
// engine's AutopanEffect does from the slot's settings (as TREMOLO's picture
// reads its gain, without the 2 ms slew): synced from the grid's beat, the
// cycle anchored at beat 0 (locked to the bar; a scene launch's restart
// re-anchors the engine's cycle there, which the picture doesn't follow);
// FREE at `free_cycles`, the cycles the picture's own clock has run; RANDOM
// from `seed` (track_fx_seed). 0 for another type.
[[nodiscard]] float autopan_position(const engine::FxSlotStatus& slot, double grid_beat, double free_cycles,
                                     std::uint64_t seed) noexcept;
// The seed the engine gives the effect in a track's slot (FxChain, issue
// #192: the chain seeded by its track, splitmix64 of that and the slot).
[[nodiscard]] std::uint64_t track_fx_seed(std::size_t track, std::size_t slot) noexcept;
// The FREE Hz AUTOPAN runs at (0 when synced or another type).
[[nodiscard]] double autopan_free_hz(const engine::FxSlotStatus& slot) noexcept;
// COMP's transfer curve: output level against input over -60..0 dBFS, both
// as 0..1 (with the makeup); `b` the 1:1 line.
[[nodiscard]] FxPicture comp_picture(const engine::TrackCompressorStatus& comp, std::size_t points);

// ---------------------------------------------------------------------------
// The channel end's controls

enum class EndCtl : std::uint8_t {
    comp_thresh, comp_ratio, comp_makeup, comp_attack, comp_release, comp_knee, // tile knobs (CompParam)
    level, pan, send_a, send_b,                                                    // knobs
    count
};
inline constexpr std::size_t end_ctl_count = static_cast<std::size_t>(EndCtl::count);
[[nodiscard]] ValueSpec end_ctl_value_spec(EndCtl ctl);
// Compact: for a 44 px tile ("Thr", "Atk", "A Dly").
[[nodiscard]] std::string_view end_ctl_label(EndCtl ctl, bool compact = false);
// The readout where format_value would not say it: -INF, L40 / C / R40.
[[nodiscard]] std::optional<std::string> end_ctl_value_text(EndCtl ctl, float value);
// A send amount or Level in dB from its knob (the bottom, -60, is -inf), and back.
[[nodiscard]] float knob_db(float value) noexcept;
[[nodiscard]] float db_knob(float db) noexcept;
// The compressor parameter of a COMP knob.
[[nodiscard]] engine::CompParam comp_param_of(EndCtl ctl) noexcept;
// "4.0:1 · -18.0 DB", "OFF · ..."; "AUTO +10.5" style makeup is the knob's.
[[nodiscard]] std::string comp_summary(const engine::TrackCompressorStatus& comp);
// The send line at 64 and the destinations at 400.
[[nodiscard]] std::string send_amount_text(float db);

// ---------------------------------------------------------------------------
// Layout

namespace track_fx {
inline constexpr int pad = 4;
inline constexpr int gap = 8;          // between the sections
inline constexpr int slot_gap = 6;
inline constexpr int slot_max = 256;   // 0060
inline constexpr int chain_w = 56;
inline constexpr int head_h = 44;
inline constexpr int label_h = 18;     // the label line (0102)
inline constexpr int tile_min = 44;
inline constexpr int tile_max = 112;
inline constexpr int tile_w_max = 64;   // a slot's tiles never wider
inline constexpr int comp_knob_max = 60;
inline constexpr int comp_w = 3 * 44 + 2 * 4 + 4 + 10; // 3 knobs a row and the GR bar
inline constexpr int out_w = 76;
inline constexpr int mix_min = 4 * 44 + 3 * 4;
inline constexpr int mix_cell_max = 96;
inline constexpr int history_h = 96;   // 400: the last 8 bars
} // namespace track_fx

// One effect slot's parts for its type at a height (block coordinates). The
// tiles fill 2 rows; those that don't fit (LO-FI in a 1280 slot: LOW-PASS,
// HIGH-PASS, Mix) show at 400 in the second-level row. A big tile (LO-FI's
// AGE) is two rows tall where everything still fits (256 px slots).
struct TrackFxSlotLayout {
    Rect slot;
    Rect on;                    // the ON square (44 px)
    Rect head;                  // name, settings, meter: tap at 64 unfolds; long press edits
    std::vector<Rect> controls; // in track_fx_controls() order; empty where not shown
    Rect picture;               // 400
};
[[nodiscard]] TrackFxSlotLayout layout_track_fx_slot(Rect slot, engine::EffectType type, BottomHeight height);

struct TrackFxLayout {
    BottomHeight height = BottomHeight::normal;
    Rect chain;
    Rect info;     // under CHAIN: the track and the count
    Rect height_tile;
    Rect slots_area; // where the add and edit strips go
    std::array<Rect, track_fx_slots> slots{};
    // The channel end.
    Rect end;
    Rect comp_on;
    Rect comp_head;
    Rect comp_gr;
    Rect comp_auto;
    std::array<Rect, end_ctl_count> ctl{}; // by EndCtl; empty where not shown
    Rect comp_curve;  // 400
    Rect meter;       // the stereo meter (at 64: also the CLIP tap)
    Rect clip;        // CLIP / the bar's peak (tap clears)
    Rect history;     // 400: the last 8 bars
    Rect mute;
    Rect solo;        // issue #177 (ADR 0203): beside MUTE
    Rect cue;
    std::array<Rect, 2> send_tap{}; // POST / PRE
    Rect sends_text;  // 64: the amounts; 400: where they go
    Rect master;      // 400: F4 MASTER
};
// The tab in a `width` x `height` block (64, 220 or 400; block coordinates).
[[nodiscard]] TrackFxLayout layout_track_fx(int width, BottomHeight height);

// The add strip (+ ADD, or REPLACE) in the slots' place.
struct TrackFxAddLayout {
    Rect title;
    std::array<Rect, track_fx_addable.size()> types{};
    Rect cancel;
};
[[nodiscard]] TrackFxAddLayout layout_track_fx_add(Rect area);

// ---------------------------------------------------------------------------
// The tab's modes

class TrackFxUi {
public:
    enum class Mode : std::uint8_t { slots, add, replace, edit };

    [[nodiscard]] Mode mode() const noexcept { return mode_; }
    [[nodiscard]] std::size_t strip_slot() const noexcept { return strip_; }

    void tap_add(std::size_t slot) noexcept;   // an empty slot's + ADD
    void long_press(std::size_t slot) noexcept; // a filled slot: its edit strip
    void replace() noexcept;                    // REPLACE in the edit strip
    void back() noexcept;                       // CANCEL / DONE
    // After the engine took the change:
    void added() noexcept { mode_ = Mode::slots; }
    void replaced() noexcept { mode_ = Mode::slots; }
    void removed() noexcept { mode_ = Mode::slots; }
    void moved(int direction) noexcept;         // the strip follows the effect
    // Every frame: a strip on a slot that is not what it needs closes.
    void validate(const engine::FxChainStatus& chain) noexcept;

private:
    Mode mode_ = Mode::slots;
    std::size_t strip_ = 0;
};

// The edit strip's actions: MOVE left / right (a swap with the neighbour,
// empty or not; not at the ends), DUPLICATE (into the next empty slot to
// the right: not without one), REPLACE.
enum class TrackFxEdit : std::uint8_t { move_left, move_right, duplicate, replace, count };
inline constexpr std::size_t track_fx_edit_count = static_cast<std::size_t>(TrackFxEdit::count);
[[nodiscard]] std::array<std::string, track_fx_edit_count> track_fx_edit_available(const engine::FxChainStatus& chain,
                                                                                    std::size_t slot);

// ---------------------------------------------------------------------------
// MIDI learn (0060: AFX 1-4 by slot, following the selected track; pinned)

struct TrackFxAction {
    enum class Kind : std::uint8_t {
        bypass, fx_on, fx_control, comp_on, comp_auto, end_knob, mute, cue, clip, send_tap,
        solo, // issue #177
    };
    Kind kind = Kind::bypass;
    std::size_t slot = 0;             // fx_on, fx_control
    std::string key;                  // fx_control: track_fx_controls()' key
    EndCtl knob = EndCtl::level;      // end_knob
    std::size_t send = 0;             // send_tap
    std::optional<std::size_t> track; // pinned to this engine track; none: the selected one
    friend bool operator==(const TrackFxAction&, const TrackFxAction&) = default;
};
// "trackfx_bypass", "trackfx_fx2_on", "trackfx_fx2_drive", "trackfx_comp_on",
// "trackfx_comp_auto", "trackfx_comp_thresh", "trackfx_level", "trackfx_pan",
// "trackfx_send_a", "trackfx_send_a_pre", "trackfx_mute", "trackfx_solo",
// "trackfx_cue", "trackfx_clip"; pinned: "trackfx_t03_fx1_on" (engine track 3, 1-based).
[[nodiscard]] std::string track_fx_action_name(const TrackFxAction& action);
[[nodiscard]] std::optional<TrackFxAction> parse_track_fx_action(std::string_view name);
// A knob (an effect's tile, COMP's, Level, Pan, the sends): a value action.
[[nodiscard]] bool is_track_fx_value_action(std::string_view name);

// ---------------------------------------------------------------------------
// Debug (--demo-track-fx=<state>): effects and channel settings on the
// selected track (engine state), meters and GR in the view state.

struct TrackFxDemo {
    std::string name;
    std::vector<std::pair<std::size_t, engine::EffectType>> fx;               // slot, type
    std::vector<std::size_t> off;                                             // slots turned off
    std::vector<std::pair<std::size_t, std::pair<std::size_t, float>>> params; // slot, (index or mix_index, value)
    bool bypass = false;
    bool comp = false;           // COMP ON (Thresh -30, Ratio 4)
    float comp_gr_db = 0.0f;     // the view state's GR
    std::optional<float> level_db;
    std::optional<float> pan;
    bool mute = false;
    bool cue = false;
    std::array<std::optional<float>, 2> sends{};
    std::array<bool, 2> pre{};
    bool clip = false;           // the view state's CLIP latch
    bool meters = true;          // peaks in the view state
    TrackFxUi::Mode mode = TrackFxUi::Mode::slots;
    std::size_t strip = 0;
};
// empty, n4, tremolo, distortion, bitcrusher, filter, lofi, autopan,
// delayreverb (issue #220), comp, sends, mute, cue, clip, bypass, off, edit,
// add, replace.
[[nodiscard]] std::optional<TrackFxDemo> parse_track_fx_demo(std::string_view name);
// The meters for the demo: slot peaks, the channel's, the last 8 bars, GR, CLIP.
void demo_track_fx_state(ViewState& state, const TrackFxDemo& demo, std::size_t track, double now_ms);

} // namespace pun::ui
