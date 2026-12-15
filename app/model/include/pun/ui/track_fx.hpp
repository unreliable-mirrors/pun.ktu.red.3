// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The TRACK FX tab (issue #86; ADR 0060, 0067, 0077-0081, 0087-0089, 0093):
// the plain part, unit tested without a window. The app's TrackFxComponent
// (app/src/ui/TrackFx) draws it with the 0102 primitives in the bottom row
// (F2), in the selected track's colour.
//
// - CHAIN ON / BYPASS and the HEIGHT tile in a column on the left.
// - 8 fixed effect slots (issue #219, ADR 0248), two pages of 4 full slots
//   (at most 256 px; fluid below that) with PAGE in the CHAIN column and the
//   hidden page's heads in the peek beside them. A full slot has its type's
//   controls inline (no detail strip): a head (the ON square; the name, key
//   settings and an 8-segment output meter; a long press or a right-click
//   opens the edit strip), then the controls in rows of tiles. Slots never
//   move: an empty slot is + ADD (the add strip for that slot).
// - The channel end: COMP (ON, Thresh, Ratio, Makeup, Attack, Release, AUTO,
//   the grey GR bar), the output (Level, the stereo meter, the bar's peak and
//   the CLIP latch), and a full-width Pan with MUTE/SOLO (one button, ADR
//   0332) and CUE stacked under it (no sends since ADR 0245, 0248).
// - Heights: 64 folded (ON squares, names, meters, COMP ON and GR, a
//   horizontal Level, MUTE/SOLO, CUE), 220 (every control), 400 (+ a live
//   picture per effect, the second-level settings, COMP's Knee and transfer
//   curve, the peak of the last 8 bars, F4 MASTER).
// - MIDI learn: app actions that follow the selected track ("trackfx_fx2_drive",
//   "trackfx_level"), or pinned to an engine track ("trackfx_t03_fx1_on");
//   knobs are value actions.
//
// Message thread only.

#include <pun/engine/effect.hpp>
#include <pun/engine/fx_chain.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/track_compressor.hpp>
#include <pun/ui/chop_steps.hpp>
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

// The slots the tab shows: all 8 of the engine's (ADR 0245; the 8-slot tab,
// issue #219, ADR 0248). At 220 and 400 they are two pages of 4 full slots
// (PAGE flips 1-4 / 5-8) with the other page's heads in the peek beside
// them; folded, all 8 heads in one row. Learn actions reach every slot
// (trackfx_fx1 .. trackfx_fx8), whatever the page.
inline constexpr std::size_t track_fx_slots = 8;
inline constexpr std::size_t track_fx_page_slots = 4;
inline constexpr std::size_t track_fx_pages = track_fx_slots / track_fx_page_slots;
static_assert(track_fx_slots == engine::fx_slot_count);
// The page a slot is on: 0 (1-4) or 1 (5-8).
[[nodiscard]] constexpr std::size_t track_fx_page_of(std::size_t slot) noexcept
{
    return slot / track_fx_page_slots;
}
// "1-4", "5-8".
[[nodiscard]] std::string track_fx_page_name(std::size_t page);

// The types + ADD offers, in order (the test effect is the utility window's).
inline constexpr std::array<engine::EffectType, 12> track_fx_addable{
    engine::EffectType::tremolo, engine::EffectType::distortion, engine::EffectType::bitcrusher,
    engine::EffectType::filter,  engine::EffectType::lofi,       engine::EffectType::autopan,
    engine::EffectType::delay,   engine::EffectType::reverb,     engine::EffectType::eq,
    engine::EffectType::comp,    engine::EffectType::gate,       engine::EffectType::chop};
// LO-FI: #193; AUTOPAN: #215; DELAY, REVERB: #220; EQ: #228; COMP: #257; GATE: #336; CHOP: #338

// "TREMOLO", "DISTORTION", "BITCRUSHER", "FILTER", "LO-FI", "AUTOPAN", "DELAY", "REVERB", "EQ", "COMP", "GATE", "CHOP", "TEST"; "" for none.
[[nodiscard]] std::string track_fx_name(engine::EffectType type);
// The three letters of a narrow head (under 110 px; ADR 0248): "TRM", "DST",
// "CRS", "FLT", "LOF", "PAN", "DLY", "RVB", "EQ", "CMP", "GTE", "CHP"; "" for none.
[[nodiscard]] std::string track_fx_code(engine::EffectType type);
// Issue #257 (ADR 0300), #336: a dynamics effect (COMP, GATE), drawn in the dynamics
// colour (the GR bars' grey) in + ADD and for its GR.
[[nodiscard]] bool track_fx_dynamics(engine::EffectType type) noexcept;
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
    // A second-level one that also shows at 220, in the cell after the main
    // tiles (issue #307: TREMOLO's and AUTOPAN's Rate Mode). Not on 220's
    // panel knobs.
    bool also_220 = false;
};
[[nodiscard]] std::span<const TfxCtlSpec> track_fx_controls(engine::EffectType type) noexcept;
// The columns a type's tiles keep at every width (issue #220, ADR 0248:
// DELAY's and REVERB's one 3 x 2; EQ's by band, issue #228), the tiles as wide
// as the slot allows; 0: as many as fit, at most tile_w_max wide.
[[nodiscard]] int track_fx_grid_columns(engine::EffectType type) noexcept;
[[nodiscard]] std::size_t track_fx_main_count(engine::EffectType type) noexcept; // those not second
[[nodiscard]] std::optional<std::size_t> track_fx_control_index(engine::EffectType type, std::string_view key) noexcept;
[[nodiscard]] std::vector<std::string> track_fx_ctl_choices(engine::EffectType type, std::size_t ctl);
// Issue #305 (ADR 0348): TREMOLO's and AUTOPAN's Rate Mode, 0 SYNC, 1 FREE,
// 2 MOD (the slot's rate source moves it); 0 for the other types.
[[nodiscard]] int track_fx_rate_mode(const engine::FxSlotStatus& slot) noexcept;
[[nodiscard]] bool track_fx_rate_mod(const engine::FxSlotStatus& slot) noexcept;
// The modulator bank's settings (ModulatorsView::settings), for the texts of
// a Rate on MOD ("M9 STEP", rate_source.hpp); empty: the number alone ("M9").
using ModSettingsSpan = std::span<const engine::ModulatorSettings>;
// The range depends on the settings (TREMOLO's Rate: synced steps, FREE Hz or MOD's source).
[[nodiscard]] ValueSpec track_fx_ctl_value_spec(const engine::FxSlotStatus& slot, std::size_t ctl);
// A tile's readout where format_value would not say it (TREMOLO's 1/16T,
// BITCRUSHER's rate at the engine's sample rate); nullopt: format_value.
[[nodiscard]] std::optional<std::string> track_fx_value_text(const engine::FxSlotStatus& slot, std::size_t ctl,
                                                             float value, double sample_rate,
                                                             ModSettingsSpan modulators = {});
// A tile's readout fitted to its width: under 56 px a trailing " DB" goes,
// so "+4.5 DB" reads "+4.5" in a 44 px tile (EQ's gains, issue #228).
[[nodiscard]] std::string fit_tile_text(std::string text, int tile_w);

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
    bool dim = false;    // 40%: not in use, its value kept (Shape, Phase, On Scene Launch in Rate MOD); no mod target
    friend bool operator==(const TfxCtlState&, const TfxCtlState&) = default;
};
[[nodiscard]] TfxCtlState track_fx_ctl_state(const engine::FxSlotStatus& slot, std::size_t ctl);

// The writes for a control set by the player: (parameter index, value), or
// (mix_index, Mix 0..1), or (rate_source_index, MOD's source 0..15).
inline constexpr std::size_t mix_index = engine::effect_param_count; // 8: the slot's Mix
inline constexpr std::size_t rate_source_index = mix_index + 1;      // 9: the slot's rate source (issue #305)
using TfxWrites = std::vector<std::pair<std::size_t, float>>;
[[nodiscard]] TfxWrites track_fx_set_choice(const engine::FxSlotStatus& slot, std::size_t ctl, int index);
[[nodiscard]] TfxWrites track_fx_set_value(const engine::FxSlotStatus& slot, std::size_t ctl, float value);
// Issue #338 (ADR 0387): CHOP's 16 steps, bit k = step k + 1: USER's, and
// PATTERN to USER after them (a preset edited becomes the player's own).
// None when the player's pattern is that one already, or it isn't a CHOP.
[[nodiscard]] TfxWrites track_fx_set_steps(const engine::FxSlotStatus& slot, std::uint16_t steps);

class TrackList; // tracks_row.hpp

// The KEY of COMP (issue #257; ADR 0300, 0301) and GATE (issue #336, ADR
// 0383): 0 SELF, the engine track + 1, or a GATE's DRY (engine::fx_key_dry,
// the track before its TRACK FX). The KEY's options as the tile's list shows
// them: a GATE's DRY, SELF, the TRACKS row's tracks in its order ("T03", the
// track's name and colour; the effect's own track dotted, as SELF already is
// it), then the engine tracks not on the row (dotted: not in use). 17 in all
// for COMP, 18 for GATE.
inline constexpr std::size_t fx_key_option_count = 2 + max_tracks;
struct FxKeyOption {
    enum class State : std::uint8_t { pick, own, unused };
    int key = 0;            // the KEY it sets: 0 SELF, engine track + 1, 17 DRY
    std::string label;      // "DRY", "SELF", "T03" (the row's number); "" not in use
    std::string name;       // the track's name ("KICK_4", "TRACK 03"); "" for DRY, SELF and not in use
    std::uint8_t colour = 0; // the track's palette index (tracks)
    State state = State::pick;
    friend bool operator==(const FxKeyOption&, const FxKeyOption&) = default;
};
[[nodiscard]] std::vector<FxKeyOption> fx_key_options(engine::EffectType type, const TrackList& row,
                                                         std::size_t own_track);
// The KEYs a tap or a panel knob steps through: a GATE's DRY, SELF, then the row's other
// tracks in its order (the options a tap in the list picks).
[[nodiscard]] std::vector<int> fx_key_choices(engine::EffectType type, const TrackList& row, std::size_t own_track);
// A slot's KEY (rounded and clamped as engine::effect_key_source; SELF for a
// type without one), and as shown on `own_track`: its own track is SELF.
[[nodiscard]] int fx_key(const engine::FxSlotStatus& slot) noexcept;
[[nodiscard]] int fx_key_shown(const engine::FxSlotStatus& slot, std::size_t own_track) noexcept;
// "DRY", "SELF"; "T03" by the row's number when the key track is on the row, else
// by the engine's (no row: the engine's).
[[nodiscard]] std::string fx_key_label(int key, const TrackList* row);
// The KEY list's words: what the KEY does ("THE SOUND THAT OPENS IT"), and the
// line under an option (DRY "THIS TRACK, NO FX", a track's name).
[[nodiscard]] std::string fx_key_title(engine::EffectType type);
[[nodiscard]] std::string fx_key_caption(engine::EffectType type, const FxKeyOption& option);
// KEY HPF's readout: "OFF" at its bottom (20 Hz), else "120HZ".
[[nodiscard]] std::string fx_key_hpf_text(float hz);
// The GR on a COMP's or a GATE's head: "GR -4.5" ("GR 0.0" while not reducing).
[[nodiscard]] std::string fx_gr_text(float gr_db);

// The head's key settings: "1/16 · SINE · 62%", "SOFT · +12 DB · 80%",
// "08 BIT · 12.0K · 50%", "LP · 1000 HZ · RESO 0.20", "AGE 40% · 2 MS LATE",
// "1/8D · FB 35% · ST" / "375 MS · FB 35% · PING", "2.0 S · PRE 10 MS" /
// "FROZEN · 2.0 S · PRE 10 MS"; COMP (issue #257) "4.0:1 · -18.0 DB · KEY
// T03" (no KEY while SELF; `row` names the key track); GATE (issue #336)
// "-30.0 DB · KEY DRY"; CHOP (issue #338) "1/16 · TRANCE · 62%" (no DEPTH at
// 100%); TREMOLO and AUTOPAN
// on MOD "M9 STEP · 62%" (issue #305); "OFF · ..." when off.
[[nodiscard]] std::string track_fx_summary(const engine::FxSlotStatus& slot, double sample_rate,
                                           const TrackList* row = nullptr, std::size_t own_track = max_tracks,
                                           ModSettingsSpan modulators = {});

// A GATE's light (issue #336): OPEN (attacking, open or holding), CLOSED, or
// OFF (the slot OFF or the chain on BYPASS: it passes everything).
enum class GateLight : std::uint8_t { none, off, closed, open };
[[nodiscard]] std::string gate_light_text(GateLight light); // "OPEN", "CLOSED", "OFF"

// One slot as drawn (compared to repaint only on a change).
struct TrackFxSlotLook {
    bool empty = true;
    std::string name;      // "01 TREMOLO"; empty: "+ ADD"
    std::string summary;
    bool on = true;
    bool bypassed = false;
    SegmentMeter meter;
    // Issue #257: COMP's GR on the head, in tenths of a dB (live); gr only for a COMP
    // or a GATE (issue #336: with its light, and how far it is closed, 0..1
    // of its RANGE).
    bool gr = false;
    int gr_tenths = 0;
    GateLight gate = GateLight::none;
    float gate_fill = 0.0f;
    // Issue #338: a CHOP's steps, small on the head (its full slot has them big).
    std::optional<ChopView> chop;
    friend bool operator==(const TrackFxSlotLook&, const TrackFxSlotLook&) = default;
};
[[nodiscard]] TrackFxSlotLook track_fx_slot_look(std::size_t slot, const engine::FxSlotStatus& status, bool bypass,
                                                 const std::array<float, 2>& peak, double sample_rate,
                                                 float gr_db = 0.0f, const TrackList* row = nullptr,
                                                 std::size_t own_track = max_tracks, ModSettingsSpan modulators = {},
                                                 bool gate_open = false, const ChopView* chop = nullptr);

// LO-FI (issue #193, ADR 0222 / 0225): a band knob's readout from its 0..1
// value: "OPEN" at 0, else the corner, "640HZ" / "4.2K" (LOW-PASS 20 kHz
// x 20^-v, HIGH-PASS 20 Hz x 50^v). The delay's latency, "2 MS LATE".
[[nodiscard]] std::string lofi_band_text(bool low_pass, float value);
[[nodiscard]] std::string lofi_latency_text(double sample_rate);

// EQ (issue #228, ADR 0250 / 0255): a gain "+4.5 DB", "-18.0 DB", "0 DB"; a
// frequency "95HZ", "1.2K", "12.0K"; Q "Q 0.7"; the low cut "OFF" at its
// bottom (20 Hz), else its frequency.
[[nodiscard]] std::string eq_gain_text(float db);
[[nodiscard]] std::string eq_hz_text(float hz);
[[nodiscard]] std::string eq_q_text(float q);
[[nodiscard]] std::string eq_cut_text(float hz);

// The live picture at 400 (0060): y values 0..1 (1 the top) at `points`
// evenly spaced x positions. `a` solid, `b` dashed (TREMOLO: the right side;
// DISTORTION: clean; BITCRUSHER: the input; FILTER: 0 dB; LO-FI: 0 dB under
// its band, with AGE, captioned "LO-FI · 2 MS LATE"). AUTOPAN (issue #215)
// has no curves: a left-right line (`pan_line`), its swing either side of
// the centre (`reach`, DEPTH 0..1) and a dot drawn live at autopan_position(),
// captioned "PAN · L50 TO R50". On MOD (issue #305) the caption names the
// source, "M9 STEP · L50 TO R50"; TREMOLO's is "GAIN · M9 STEP" and its
// curve the source's moving trace, drawn live (`mod_trace`) from full level
// down to 1 - Depth (`reach` is Depth); with the source OFF or empty a line
// at full level.
// DELAY (issue #220) has its taps: each repeat's level (0..1, the first 1,
// then Feedback per repeat) as a bar at even steps; with PING the even
// repeats (the right side) dashed. Captioned "TAPS 375 MS APART · FB 35%"
// (the synced time at `tempo_bpm`). REVERB its decay as explicit points
// (x, y 0..1; the y axis 0 to -60 dB, guides at -20 and -40): flat until
// Pre, up to 0 dB, down to -60 dB over Decay (solid); the top end's fall,
// Decay x (1 - 0.95 Damp), dashed; frozen a flat hold near 0 dB.
// EQ (issue #228, ADR 0255): `a` its response
// (EqEffect::response_db at `sample_rate`, with the slot's Mix) at +-18 dB,
// 0.5 the 0 dB line (`b`), clamped at the edges; a dot on the curve at each
// band's frequency (LOW, MID, HIGH); captioned "RESPONSE +-18 DB".
// COMP (issue #257): the channel COMP's transfer curve (comp_picture's
// axes) with the slot's Makeup and Mix (parallel: the dry blended in), `b`
// the 1:1 line; captioned "IN > OUT · KNEE 6.0 DB" plus " · MIX 50%" below
// 100%. GATE (issue #336): its gain (0 to -80 dB) over time round one hit,
// ATTACK, HOLD and RELEASE to scale; captioned with the time from the hit's
// end until it is shut, "GAIN · SHUT 190 MS AFTER". CHOP (issue #338): its
// gain over the pattern's loop, DEPTH, SWING and SMOOTH to scale, the beats as
// faint lines; "GAIN · 1 BAR".
struct FxPicture {
    std::vector<float> a;
    std::vector<float> b;
    std::string caption;
    bool pan_line = false;
    bool mod_trace = false;
    float reach = 0.0f;
    std::vector<float> taps;  // DELAY
    bool taps_ping = false;   // the even taps dashed
    std::vector<std::array<float, 2>> solid;  // REVERB: (x, y) polylines
    std::vector<std::array<float, 2>> dashed;
    std::vector<float> guides; // dim horizontal lines at these y
    // EQ: x is the log axis, 20 x 1000^x Hz (0..1), as the spectrum's
    // (0249). The hook for #225: the track's POST spectrum is drawn faintly
    // behind the curve on a picture with log_axis (not yet).
    bool log_axis = false;
    std::vector<float> grid_x;                // log_axis: 100 Hz, 1 kHz, 10 kHz (0..1)
    std::vector<std::array<float, 2>> dots;   // (x, y) 0..1
};
// `sample_rate`: the engine's, for EQ's curve (issue #228).
[[nodiscard]] FxPicture track_fx_picture(const engine::FxSlotStatus& slot, std::size_t points, double tempo_bpm = 120.0,
                                         double sample_rate = 48000.0, ModSettingsSpan modulators = {},
                                         std::uint32_t beats_per_bar = 4);
// DELAY's repeat time in ms (synced at `tempo_bpm`, or FREE), 1..2000.
[[nodiscard]] double delay_time_ms(const engine::FxSlotStatus& slot, double tempo_bpm) noexcept;
// The log axis's x (0..1) of a frequency, 20 Hz .. 20 kHz, clamped; and back.
[[nodiscard]] float log_axis_x(double hz) noexcept;
[[nodiscard]] double log_axis_hz(float x) noexcept;

// AUTOPAN's position (issue #215), -1 (left) .. +1 (right), worked out as the
// engine's AutopanEffect does from the slot's settings (as TREMOLO's picture
// reads its gain, without the 2 ms slew): synced from the grid's beat, the
// cycle anchored at beat 0 (locked to the bar; a scene launch's restart
// re-anchors the engine's cycle there, which the picture doesn't follow);
// FREE at `free_cycles`, the cycles the picture's own clock has run; RANDOM
// from `seed` (track_fx_seed). MOD (issue #305): from `source`
// (rate_source_output), 0 left .. 1 right, none the centre. 0 for another type.
[[nodiscard]] float autopan_position(const engine::FxSlotStatus& slot, double grid_beat, double free_cycles,
                                     std::uint64_t seed, std::optional<float> source = std::nullopt) noexcept;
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
    level, pan,                                                                     // knobs (the sends went, issue #221)
    count
};
inline constexpr std::size_t end_ctl_count = static_cast<std::size_t>(EndCtl::count);
[[nodiscard]] ValueSpec end_ctl_value_spec(EndCtl ctl);
// Compact: for a 44 px tile ("Thr", "Atk").
[[nodiscard]] std::string_view end_ctl_label(EndCtl ctl, bool compact = false);
// The readout where format_value would not say it: -INF, L40 / C / R40.
[[nodiscard]] std::optional<std::string> end_ctl_value_text(EndCtl ctl, float value);
// A knob's value (its ValueSpec's units) from the track's COMP and its
// channel's level (dB, -inf allowed) and pan (-1..1); Makeup on AUTO is the
// makeup applied.
[[nodiscard]] float end_ctl_value(EndCtl ctl, const engine::TrackCompressorStatus& comp, float level_db,
                                  float pan) noexcept;
// A Level in dB from its knob (the bottom, -60, is -inf), and back.
[[nodiscard]] float knob_db(float value) noexcept;
[[nodiscard]] float db_knob(float db) noexcept;
// The compressor parameter of a COMP knob.
[[nodiscard]] engine::CompParam comp_param_of(EndCtl ctl) noexcept;
// "4.0:1 · -18.0 DB", "OFF · ..."; "AUTO +10.5" style makeup is the knob's.
[[nodiscard]] std::string comp_summary(const engine::TrackCompressorStatus& comp);

// ---------------------------------------------------------------------------
// Layout

namespace track_fx {
inline constexpr int pad = 4;
inline constexpr int gap = 8;          // between the sections
inline constexpr int slot_gap = 6;
inline constexpr int slot_max = 256;   // 0060
inline constexpr int chain_w = 56;
inline constexpr int head_h = 44;
inline constexpr int gate_h = 32;      // a GATE's light and reduction, over its tiles (issue #336)
// CHOP's steps over its tiles (issue #338): two rows, a step 44 px high at 220 and 57 at 400, its beat marks under it.
inline constexpr int chop_h = 2 * (44 + chop::tick_room);
inline constexpr int chop_h_grown = 2 * (57 + chop::tick_room);
inline constexpr int label_h = 18;     // the label line (0102)
inline constexpr int tile_min = 44;
inline constexpr int tile_max = 112;
inline constexpr int tile_w_max = 64;   // a slot's tiles never wider
inline constexpr int comp_knob_max = 60;
inline constexpr int comp_w = 3 * 44 + 2 * 4 + 4 + 10; // 3 knobs a row and the GR bar
inline constexpr int out_w = 76;
inline constexpr int out_min = 64;    // Level and a narrower meter, beside the peek (issue #219)
// The mix column (ADR 0248, issue #221): a full-width Pan, MUTE/SOLO (ADR
// 0332) and CUE stacked under it, 92 px at 1280 and 126 at 1920. The two
// buttons share the room of three 48 px buttons (MUTE, SOLO and CUE were).
inline constexpr int mix_min = 92;
inline constexpr int mix_max = 126;
inline constexpr int mix_button_h = 48;
inline constexpr int mix_gap = 6;
inline constexpr int history_h = 96;   // 400: the last 8 bars
// The peek (ADR 0248): the hidden page's 4 heads in the room the end leaves;
// 180 px at 1920, 100 at 1280.
inline constexpr int peek_min = 100;
inline constexpr int peek_max = slot_max;
inline constexpr int peek_title_h = 16;
inline constexpr int head_gap = 4;     // between heads (peek, folded row, strips)
inline constexpr int head_wide_min = 110; // narrower: the whole head is its ON toggle
inline constexpr int strip_bar_h = 72;  // the add / edit strip's buttons (56 folded)
inline constexpr int strip_head_h = 52; // the 8 heads under them
} // namespace track_fx

// A slot's head outside its full slot (the peek, the folded row, the
// strips): from 110 px the ON square is its left 44 px and the rest is the
// name; narrower, the whole head is the ON toggle (ADR 0248).
[[nodiscard]] bool track_fx_head_wide(const Rect& head) noexcept;
[[nodiscard]] Rect track_fx_head_on(const Rect& head) noexcept;

// One effect slot's parts for its type at a height (block coordinates). The
// tiles fill 2 rows; those that don't fit (LO-FI in a 1280 slot: LOW-PASS,
// HIGH-PASS, Mix) show at 400 in the second-level row. A big tile (LO-FI's
// AGE) is two rows tall where everything still fits (256 px slots). At 220
// TREMOLO's and AUTOPAN's Rate Mode takes the cell after Mix (issue #307): in
// a 256 px slot that is a second row, so their tiles are 62 px tall, as
// DELAY's, and Rate Mode is as wide as at 400.
struct TrackFxSlotLayout {
    Rect slot;
    Rect on;                    // the ON square (44 px)
    Rect head;                  // name, settings, meter: tap at 64 unfolds; long press edits
    std::vector<Rect> controls; // in track_fx_controls() order; empty where not shown
    Rect picture;               // 400
    Rect gate;                  // a GATE's light and reduction, between the head and the tiles (not folded)
    Rect steps;                 // a CHOP's steps there (issue #338): layout_chop_grid(steps, 2)
};
[[nodiscard]] TrackFxSlotLayout layout_track_fx_slot(Rect slot, engine::EffectType type, BottomHeight height);

struct TrackFxLayout {
    BottomHeight height = BottomHeight::normal;
    std::size_t page = 0; // 220 / 400: the page of full slots (0: 1-4, 1: 5-8)
    Rect chain;
    Rect info;     // under CHAIN (400): the track and the count
    Rect view;     // CHAIN column: VIEW, SLOTS / SPECTRUM (ADR 0255, issue #225; trackfx_view); none at 64
    Rect page_tile; // CHAIN column: PAGE 1-4 / 5-8 (trackfx_page)
    Rect height_tile;
    Rect slots_area; // the 4 full slots (folded: the 8 heads)
    // By slot: the full slot on the page shown (folded: every head); empty
    // for the hidden page's.
    std::array<Rect, track_fx_slots> slots{};
    // The peek (220 / 400): its column, the title that turns the page, and
    // the hidden page's heads by slot (empty for the page shown). Right of the
    // slots on page 1-4, left of them on 5-8 (the chain reads left to right).
    Rect peek;
    Rect peek_title;
    std::array<Rect, track_fx_slots> peek_heads{};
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
    Rect mute_solo;   // under Pan (64: in the row); ADR 0332: OFF / MUTE / SOLO
    Rect cue;
    Rect master;      // 400: F4 MASTER
};
// The tab in a `width` x `height` block (64, 220 or 400; block coordinates),
// showing `page` (0 or 1) at 220 / 400.
//
// Issue #221 (ADR 0248, 0256): the channel end at its narrowest (COMP's
// knobs 44 px, the output 64, the mix column 92) leaves the peek 100 px at
// 1280; where there is more, the output widens to 76, COMP's knobs to 60 and
// the mix column to 126 before the peek grows past 100 (186 at 1920).
[[nodiscard]] TrackFxLayout layout_track_fx(int width, BottomHeight height, std::size_t page = 0);
// Issue #236 (ADR 0275): slot `slot`'s controls on panel knobs, as indices
// into track_fx_controls(): its tiles and (issue #239, ADR 0279) its choices
// in reading order, the first-level rows, then at 400 the second-level row,
// as the tab lays the slot out at `width` and `height` on its page (folded:
// as at 220, without its Rate Mode, issue #307). The slot's panel puts its ON
// before them.
[[nodiscard]] std::vector<std::size_t> track_fx_knob_controls(int width, BottomHeight height, std::size_t slot,
                                                              engine::EffectType type);

// The add strip (+ ADD, or REPLACE) in the slots' place. Issue #231 (ADR
// 0268): with `paste` (+ ADD while the clipboard holds an effect), PASTE
// DELAY first after the title, one and a half types wide, the types after
// it.
struct TrackFxAddLayout {
    Rect title;
    Rect paste; // empty without `paste`
    std::array<Rect, track_fx_addable.size()> types{};
    Rect cancel;
};
[[nodiscard]] TrackFxAddLayout layout_track_fx_add(Rect area, bool paste = false);

// The add and edit strips (ADR 0248): across the slots, the peek and the
// channel end, their buttons on top, a hint line, all 8 heads under them
// (a tap on one: + ADD there, or swap with it), and a line for what the
// last edit did. Folded: the buttons only (56 px).
struct TrackFxStripLayout {
    Rect bar;
    Rect hint;
    std::array<Rect, track_fx_slots> heads{};
    Rect note;
};
[[nodiscard]] TrackFxStripLayout layout_track_fx_strip(const TrackFxLayout& tab);

// The KEY list of a COMP (issue #257, ADR 0300) or a GATE (#336): in the strips' place, from the
// buttons' top to the heads' bottom (folded: empty; folding closes it), the
// title on the left and CANCEL on the right as + ADD's, the 18 places
// between them in two rows of 9 (COMP's 17 options leave the last free); the
// hint on the note line under them.
struct TrackFxKeyLayout {
    Rect title;
    std::array<Rect, fx_key_option_count> options{};
    Rect cancel;
    Rect hint;
};
[[nodiscard]] TrackFxKeyLayout layout_track_fx_key(const TrackFxStripLayout& strip);

// A CHOP's big steps (issue #338): across the slots, the peek and the channel
// end, the whole height. On top the title, the 9 patterns (USER, the presets)
// and DONE, 44 px wide or more; under them the 16 steps in one row, each 44 px
// wide or more at 1280; at the bottom all the slot's other tiles in one row
// (at 1280 x 800, without the 400 px height, the only place for SWING, SMOOTH
// and Mix). Folded: empty (folding closes it).
inline constexpr std::size_t chop_pattern_count = static_cast<std::size_t>(engine::ChopEffect::pattern_count);
struct TrackFxStepsLayout {
    Rect title;
    std::array<Rect, chop_pattern_count> patterns{};
    Rect done;
    Rect steps; // layout_chop_grid(steps, 1)
    std::array<Rect, 6> controls{}; // by the control's index; PATTERN's empty (the row on top)
};
[[nodiscard]] TrackFxStepsLayout layout_track_fx_steps(const TrackFxLayout& tab);

// VIEW = SPECTRUM (issue #225, ADR 0255): the spectrum in the place of the
// slots and the peek (about 1236 px at 1920, 690 at 1280), all 8 heads in a
// row above it (44 px tall at 220, 52 at 400; 82 px wide at 1280, so there
// the whole head is its ON toggle), PRE / POST at the plot's top right (two
// 56 x 44 buttons). The channel end stays. Empty at 64.
struct TrackFxSpectrumLayout {
    Rect area;
    std::array<Rect, track_fx_slots> heads{};
    Rect plot;
    Rect pre;
    Rect post;
    [[nodiscard]] Rect taps() const noexcept { return {pre.x, pre.y, post.right() - pre.x, pre.h}; }
};
namespace track_fx {
inline constexpr int spec_head_h = 44;      // 52 at 400
inline constexpr int spec_head_h_grown = 52;
inline constexpr int spec_gap = 6;          // heads to plot
inline constexpr int spec_tap_w = 56;       // PRE, POST
} // namespace track_fx
[[nodiscard]] TrackFxSpectrumLayout layout_track_fx_spectrum(const TrackFxLayout& tab);

// ---------------------------------------------------------------------------
// The tab's modes

class TrackFxUi {
public:
    // key (issue #257): a COMP's KEY list, opened by a tap on its KEY tile.
    // steps (issue #338): a CHOP's big steps and its patterns, opened by a tap on
    // its PATTERN tile (and on its steps where they are too narrow to paint).
    enum class Mode : std::uint8_t { slots, add, replace, edit, key, steps };

    [[nodiscard]] Mode mode() const noexcept { return mode_; }
    [[nodiscard]] std::size_t strip_slot() const noexcept { return strip_; }
    // The page of full slots at 220 / 400 (ADR 0248): 0 (1-4) or 1 (5-8).
    [[nodiscard]] std::size_t page() const noexcept { return page_; }

    void tap_add(std::size_t slot) noexcept;   // an empty slot's + ADD (or an empty head under the add strip)
    void long_press(std::size_t slot) noexcept; // a filled slot: its edit strip
    void replace() noexcept;                    // REPLACE in the edit strip
    void open_key(std::size_t slot) noexcept;   // a COMP's KEY tile: its KEY list (issue #257)
    void open_steps(std::size_t slot) noexcept; // a CHOP's PATTERN tile: its big steps (issue #338)
    void back() noexcept;                       // CANCEL / DONE
    // After the engine took the change (the page follows the slot):
    void added() noexcept { close_on(strip_); }
    void replaced() noexcept { close_on(strip_); }
    void removed() noexcept { mode_ = Mode::slots; }
    void moved(int direction) noexcept;         // the strip follows the effect
    void swapped(std::size_t with) noexcept;    // the edit strip's tap on another head
    // PAGE (and a peek name, the peek's title): flips; show() turns to a slot's page.
    // Both show the SLOTS (issue #225: a tap on a name above the spectrum
    // goes back to SLOTS on that slot's page).
    void flip_page() noexcept
    {
        page_ = 1 - page_;
        view_ = View::slots;
    }
    void show(std::size_t slot) noexcept;
    // Every frame: a strip on a slot that is not what it needs closes.
    void validate(const engine::FxChainStatus& chain) noexcept;

    // VIEW (issue #225, ADR 0255): SLOTS or SPECTRUM, the same at 220 and
    // 400 (at 64 the folded heads, whatever it is). Flipping closes a strip.
    // PRE / POST: the tap the spectrum draws filled (POST by default; at 400
    // the other one dashed behind it). One for the tab, not saved.
    enum class View : std::uint8_t { slots, spectrum };
    [[nodiscard]] View view() const noexcept { return view_; }
    void toggle_view() noexcept;
    void set_view(View view) noexcept;
    [[nodiscard]] bool pre() const noexcept { return pre_; }
    void set_pre(bool pre) noexcept { pre_ = pre; }

    // PICK + ARROWS (issue #230, ADR 0266). Times are the app's clock (ms).
    // - A tap on a full slot's name picks it (a filled slot, in SLOTS, no
    //   strip open); a tap on the picked one's name ends the pick. One pick
    //   at a time. pick() says whether the slot is picked now.
    // - The pick ends after pick_timeout_ms without a pick or a move, on
    //   end_pick() (Esc, assign mode, folding, another track), and in
    //   validate() when it can't stay: a strip opens, VIEW = SPECTRUM, the
    //   page turns away from it, the slot empties.
    // - A move moves the picked slot, else the last slot touched (a control,
    //   ON, a pick; learned controls too): move_slot().
    // - moved_fx(): after the engine moved `from` one step (`direction`):
    //   the pick and the last touched follow the effect; crossing 4 | 5 in
    //   SLOTS the page follows; the moved slot flashes (move_flash_ms); the
    //   note says what moved ("REVERB TO SLOT 5 · AUTOPAN TO 4 · PAGE
    //   5-8"; no page at 64) and UNDO MOVE is offered for move_undo_ms.
    //   Moves of the same effect of the same track while UNDO is offered are
    //   one run: UNDO takes the effect back to where the run began.
    // - expire(): the timers run out (`hold`: learning, the pick and UNDO
    //   wait). True when something shown changed.
    [[nodiscard]] std::optional<std::size_t> picked() const noexcept { return picked_; }
    bool pick(std::size_t slot, const engine::FxChainStatus& chain, double now_ms) noexcept;
    void end_pick() noexcept { picked_.reset(); }
    void touched(std::size_t slot) noexcept;
    [[nodiscard]] std::optional<std::size_t> last_touched() const noexcept { return touched_; }
    [[nodiscard]] std::optional<std::size_t> move_slot() const noexcept { return picked_ ? picked_ : touched_; }
    void moved_fx(std::size_t from, int direction, const engine::FxChainStatus& after, std::size_t track, double now_ms,
                  bool folded);
    // UNDO MOVE: the effect's slot now and the slot it goes back to, while
    // offered for `track` and the effect is still where the run left it.
    struct UndoMove {
        std::size_t at = 0;
        std::size_t to = 0;
    };
    [[nodiscard]] std::optional<UndoMove> undo_move(const engine::FxChainStatus& chain, std::size_t track,
                                                    double now_ms) const noexcept;
    // After the engine took the effect back: flash, the pick follows, the
    // page too, the note ("UNDONE · REVERB BACK TO SLOT 4"); UNDO is gone.
    void undone(const UndoMove& undo, const engine::FxChainStatus& after, double now_ms, bool folded);
    // The moved slot's flash (lavender frame) and the note under UNDO MOVE.
    [[nodiscard]] std::optional<std::size_t> move_flash() const noexcept { return flash_; }
    void flash(std::size_t slot, double now_ms) noexcept;
    [[nodiscard]] const std::string& move_note() const noexcept { return note_; }
    // UNDO is offered: a run of moves, or a paste (issue #231).
    [[nodiscard]] bool undo_offered() const noexcept { return undo_.has_value() || paste_.has_value(); }
    bool expire(double now_ms, bool hold) noexcept;
    // Another track shown: no pick, nothing touched, no note or UNDO.
    void forget_moves() noexcept;

    // COPY / PASTE (issue #231; ADR 0268, 0270, 0271). They act on the
    // picked slot, else the last touched (move_slot()), from hardware; on
    // screen on the slot whose strip or picked head was used. The note box
    // and UNDO are the moves' (one-step: a paste ends a move's UNDO and a
    // move a paste's).
    // - copied(): the note ("DELAY COPIED") for copy_note_ms; an offered
    //   UNDO ends (the box says one thing).
    // - pasted(): `slot` of `track` now holds `type`: it flashes, it is the
    //   last touched, the note ("DELAY PASTED OVER REVERB") and UNDO for
    //   move_undo_ms.
    // - undo_paste(): while offered for `track` and the pasted effect is
    //   still in its slot (validate() ends it otherwise).
    // - unpasted(): after the app took it back: flash, the note
    //   ("UNDONE · REVERB BACK IN SLOT 3") for undone_note_ms; UNDO is gone.
    void copied(std::string note, double now_ms);
    void pasted(std::size_t slot, engine::EffectType type, std::size_t track, std::string note, double now_ms);
    struct UndoPaste {
        std::size_t track = 0;
        std::size_t slot = 0;
        engine::EffectType type = engine::EffectType::none;
    };
    [[nodiscard]] std::optional<UndoPaste> undo_paste(const engine::FxChainStatus& chain, std::size_t track,
                                                      double now_ms) const noexcept;
    void unpasted(std::size_t slot, std::string note, double now_ms);

private:
    void close_on(std::size_t slot) noexcept;
    void follow_page(std::size_t from, std::size_t to) noexcept;

    Mode mode_ = Mode::slots;
    std::size_t strip_ = 0;
    std::size_t page_ = 0;
    View view_ = View::slots;
    bool pre_ = false;
    // Issue #230.
    struct UndoRun {
        std::size_t track = 0;
        std::size_t from = 0; // where the run began
        std::size_t at = 0;   // where the effect is now
        engine::EffectType type = engine::EffectType::none;
    };
    std::optional<std::size_t> picked_;
    double pick_until_ = 0.0;
    std::optional<std::size_t> touched_;
    std::optional<std::size_t> flash_;
    double flash_until_ = 0.0;
    std::string note_;
    double note_until_ = 0.0;
    std::optional<UndoRun> undo_;
    std::optional<UndoPaste> paste_; // issue #231
};

namespace track_fx {
// Issue #230 (ADR 0266): the pick's timeout, the moved slot's flash, how long
// the note and UNDO MOVE show; the picked head's arrows (44 px each).
inline constexpr double pick_timeout_ms = 5000.0;
inline constexpr double move_flash_ms = 1200.0;
inline constexpr double move_undo_ms = 5000.0;
inline constexpr double undone_note_ms = 2500.0;
inline constexpr double copy_note_ms = 2500.0; // issue #231: "DELAY COPIED"
inline constexpr int arrow_w = 44;
inline constexpr int pick_name_wide = 200; // narrower: the type's code alone between the arrows ("◂ DLY ▸")
} // namespace track_fx

// The picked head's parts (issue #230): ◂ its left 44 px, ▸ its right 44 px,
// the name between them (4 px apart under 200 px, 6 from 200).
struct TrackFxPickHead {
    Rect left;
    Rect name;
    Rect right;
};
[[nodiscard]] TrackFxPickHead layout_track_fx_pick_head(const Rect& head) noexcept;
// Issue #231 (ADR 0271): COPY and PASTE on the picked slot, over its dimmed
// tiles under the head: two buttons 44 px tall, as wide as the slot less
// 4 px a side, 6 px apart, COPY first (side by side from 200 px wide: COPY
// a third, PASTE the rest). Empty for a slot with no room under its head.
struct TrackFxPickButtons {
    Rect copy;
    Rect paste;
};
[[nodiscard]] TrackFxPickButtons layout_track_fx_pick_buttons(const Rect& slot) noexcept;
// Whether ◂ / ▸ of a picked slot can move it (dotted at the ends: no wrap).
[[nodiscard]] constexpr bool track_fx_can_move(std::size_t slot, int direction) noexcept
{
    return direction < 0 ? slot > 0 : slot + 1 < track_fx_slots;
}
// The note after a move of `from` to `to` ("REVERB TO SLOT 5 · AUTOPAN TO 4
// · PAGE 5-8"; into a hole "REVERB TO SLOT 5"), and after UNDO ("UNDONE ·
// REVERB BACK TO SLOT 4"); `page`: the page turned to follow.
[[nodiscard]] std::string track_fx_move_note(const engine::FxChainStatus& after, std::size_t from, std::size_t to,
                                             bool page);
[[nodiscard]] std::string track_fx_undo_note(const engine::FxChainStatus& after, std::size_t to, bool page);

// The points the tab's spectrum wants (issue #225): POST and PRE of the
// shown track. TRACK FX shown at 220 / 400 in SPECTRUM: the tap drawn filled,
// and at 400 the other one too (dashed). In SLOTS at 400, POST while an EQ
// picture shows (its faint spectrum, ADR 0255).
struct TrackFxSpectrumWants {
    bool post = false;
    bool pre = false;
    friend bool operator==(const TrackFxSpectrumWants&, const TrackFxSpectrumWants&) = default;
};
[[nodiscard]] TrackFxSpectrumWants track_fx_spectrum_wants(bool shown, BottomHeight height, const TrackFxUi& ui,
                                                           bool eq_picture_shown) noexcept;
// The spectrum's label: "T03 POST (INTO MAIN)", "T03 PRE (BEFORE FX)"; at 400
// "· PRE DASHED" / "· POST DASHED" after it.
[[nodiscard]] std::string track_fx_spectrum_label(const std::string& track, bool pre, bool dashed_other);

// The edit strip's actions: MOVE left / right (a swap with the neighbour,
// empty or not, across the pages; not at the ends), DUPLICATE (the copy
// lands in the next slot, what was there moving one right into the first
// empty one: not without one after it), REPLACE; issue #231 (ADR 0268):
// COPY (to the app's clipboard) and PASTE (the clipboard's effect replaces
// this one: not with nothing copied). `clip`: the clipboard's type (none:
// nothing copied).
enum class TrackFxEdit : std::uint8_t { move_left, move_right, duplicate, replace, copy, paste, count };
inline constexpr std::size_t track_fx_edit_count = static_cast<std::size_t>(TrackFxEdit::count);
[[nodiscard]] std::array<std::string, track_fx_edit_count>
track_fx_edit_available(const engine::FxChainStatus& chain, std::size_t slot,
                        engine::EffectType clip = engine::EffectType::none);
// What each action does, under its name (ADR 0248: DUPLICATE says where the
// copy lands): "SWAP WITH 3", "TO 5 · PAGE 5-8", "TO SLOT 3", "TO 3 · 3-4
// MOVE ▶" (what moves one right to make room), "PICK A TYPE", "TO THE
// CLIPBOARD", "OVER REVERB"; unavailable: the reason.
[[nodiscard]] std::array<std::string, track_fx_edit_count>
track_fx_edit_details(const engine::FxChainStatus& chain, std::size_t slot,
                      engine::EffectType clip = engine::EffectType::none);
// An edit action's name: "◀ MOVE", "MOVE ▶", "DUPLICATE", "REPLACE",
// "COPY", "PASTE DELAY" ("PASTE" with nothing copied).
[[nodiscard]] std::string track_fx_edit_name(TrackFxEdit edit, engine::EffectType clip = engine::EffectType::none);
// The strips' hint line and the edit strip's note after an edit:
// "OR TAP ANOTHER EMPTY SLOT BELOW · 3 OF 8 FREE", "OR TAP A SLOT BELOW:
// FILTER MOVES THERE (SWAP)"; "FILTER MOVED TO SLOT 5, DISTORTION TO SLOT
// 4", "FILTER DUPLICATED TO SLOT 3".
[[nodiscard]] std::string track_fx_strip_hint(TrackFxUi::Mode mode, const engine::FxChainStatus& chain, std::size_t slot);
[[nodiscard]] std::string track_fx_swap_note(const engine::FxChainStatus& after, std::size_t from, std::size_t to);
[[nodiscard]] std::string track_fx_duplicate_note(const engine::FxChainStatus& after, std::size_t from);
// The moves of neighbours (slot, direction) that swap slots a and b, for
// the engine's MOVE (which moves only a filled slot): none when a == b or
// both are empty.
[[nodiscard]] std::vector<std::pair<std::size_t, int>> track_fx_swap_moves(const engine::FxChainStatus& chain,
                                                                           std::size_t a, std::size_t b);

// ---------------------------------------------------------------------------
// MIDI learn (0060: AFX 1-4 by slot, following the selected track; pinned)

struct TrackFxAction {
    enum class Kind : std::uint8_t {
        bypass, fx_on, fx_control, comp_on, comp_auto, end_knob, mute, cue, clip,
        solo, // issue #177
        mute_solo, // issue #290 (ADR 0332): cycles OFF -> MUTE -> SOLO, as the button
        page, // issue #219 (ADR 0248): PAGE, a press flips
        view, spectrum_pre, // issue #225 (ADR 0255): VIEW and PRE / POST, a press flips; the tab's
        // Issue #230 (ADR 0266): a press picks slot N (or ends its pick);
        // moves the picked slot (else the last touched) one left / right;
        // UNDO MOVE. The tab's, never pinned.
        fx_pick, move_left, move_right, move_undo,
        // Issue #231 (ADR 0268): COPY / PASTE the picked slot, else the last
        // touched. The tab's, never pinned. move_undo takes back a paste too
        // (its learn name kept; the button reads UNDO).
        copy, paste,
        fx_step, // issue #338: a press turns CHOP's step `step` over, as a tap on it
    };
    Kind kind = Kind::bypass;
    std::size_t slot = 0;             // fx_on, fx_control
    std::string key;                  // fx_control: track_fx_controls()' key
    EndCtl knob = EndCtl::level;      // end_knob
    std::size_t step = 0;             // fx_step: 0..15
    std::optional<std::size_t> track; // pinned to this engine track; none: the selected one
    friend bool operator==(const TrackFxAction&, const TrackFxAction&) = default;
};
// "trackfx_bypass", "trackfx_fx2_on", "trackfx_fx2_drive", "trackfx_comp_on",
// "trackfx_comp_auto", "trackfx_comp_thresh", "trackfx_level", "trackfx_pan",
// "trackfx_mute", "trackfx_solo" (toggles), "trackfx_mute_solo" (the button),
// "trackfx_cue", "trackfx_clip", "trackfx_page", "trackfx_view",
// "trackfx_spectrum_pre", "trackfx_fx3_pick", "trackfx_move_left",
// "trackfx_move_right", "trackfx_move_undo", "trackfx_copy",
// "trackfx_paste", "trackfx_fx2_step_05" (1-based); pinned: "trackfx_t03_fx1_on" (engine track 3, 1-based).
// PAGE, VIEW, PRE / POST, the picks, the moves, UNDO, COPY and PASTE are the
// tab's, never pinned.
[[nodiscard]] std::string track_fx_action_name(const TrackFxAction& action);
[[nodiscard]] std::optional<TrackFxAction> parse_track_fx_action(std::string_view name);
// A knob (an effect's tile, COMP's, Level, Pan): a value action.
[[nodiscard]] bool is_track_fx_value_action(std::string_view name);
// A learned control's new value on a slot of the hidden page, which its
// peek head shows for a moment instead of turning the page (ADR 0248):
// "DRIVE +18.0 DB", "SHAPE TRI".
[[nodiscard]] std::string track_fx_flash_text(const engine::FxSlotStatus& slot, std::size_t ctl, double sample_rate,
                                              ModSettingsSpan modulators = {});

// ---------------------------------------------------------------------------
// Debug (--demo-track-fx=<state>): effects and channel settings on the
// selected track (engine state), meters and GR in the view state.

struct TrackFxDemo {
    std::string name;
    std::vector<std::pair<std::size_t, engine::EffectType>> fx;               // slot, type
    std::vector<std::size_t> off;                                             // slots turned off
    std::vector<std::pair<std::size_t, std::pair<std::size_t, float>>> params; // slot, (index, mix_index or rate_source_index, value)
    bool bypass = false;
    bool comp = false;           // COMP ON (Thresh -30, Ratio 4)
    float comp_gr_db = 0.0f;     // the view state's GR
    std::optional<float> level_db;
    std::optional<float> pan;
    bool mute = false;
    bool cue = false;
    bool clip = false;           // the view state's CLIP latch
    bool meters = true;          // peaks in the view state
    TrackFxUi::Mode mode = TrackFxUi::Mode::slots;
    std::size_t strip = 0;
    std::size_t page = 0; // issue #219: the page shown
    // Issue #225: VIEW = SPECTRUM, PRE drawn filled, the readout left at
    // this frequency, and the made-up mix in the taps (--demo-spectrum).
    bool spectrum = false;
    bool pre = false;
    std::optional<double> readout_hz;
    bool demo_audio = false;
    // Issue #230: this slot picked, then moved this many slots right (the
    // flash, the note and UNDO MOVE); the demo's pick, flash and note stay.
    std::optional<std::size_t> pick;
    int pick_moves = 0;
    // Issue #231: a DELAY (FB 50%, Mix 40%) on the clipboard, and pasted
    // into this slot on the first tick (the flash, the note and UNDO held).
    std::optional<engine::EffectType> clipboard;
    std::optional<std::size_t> paste_at;
    // Issue #257: COMP slots' GR in the view state (slot, dB).
    std::vector<std::pair<std::size_t, float>> fx_gr;
    std::vector<std::size_t> gates_open; // issue #336
    // Issue #338: CHOP slots' step sounding now, and the pattern a modulator has
    // PATTERN on (-1: not modulated), made up.
    struct ChopStep {
        std::size_t slot = 0;
        int step = 0;
        int pattern = -1;
    };
    std::vector<ChopStep> chops;
    // Issue #257: the TRACKS row for the demo, named in order (empty: as it is).
    std::vector<std::string> row;
    // Issue #305: modulators in the bank (modulator, settings), their outputs
    // made up (no device needed).
    std::vector<std::pair<std::size_t, engine::ModulatorSettings>> modulators;
};
// Issue #231: the settings a new effect of `type` starts with (its
// defaults: ON, Mix, parameters), as the engine makes it.
[[nodiscard]] engine::FxSlotStatus track_fx_defaults(engine::EffectType type);
// empty, n4, tremolo, distortion, bitcrusher, filter, lofi, autopan,
// delayreverb (issue #220), eq (issue #228), comp, mix, mute, cue, clip,
// bypass, off, edit, add, replace; issue #219: n6 (6 of 8 slots: FILTER,
// DISTORTION, TREMOLO, LO-FI, AUTOPAN, a BITCRUSHER turned off; 7 and 8
// empty), n6p2 (on page 5-8), n6add (+ ADD on slot 8), n6edit (the edit
// strip on slot 4); issue #225: spec (n6 in SPECTRUM, the readout at
// 1.2 kHz, the demo's mix), specpre (the same on PRE); eq has the demo's
// mix too (its picture's faint spectrum at 400); issue #230: pick (n6 with
// slot 3 picked), pickmove (n6, slot 4 picked and moved to 5: page 5-8, the
// flash, the note and UNDO MOVE); issue #231: pasteadd (n6 with + ADD on
// slot 7 and a DELAY on the clipboard: PASTE DELAY first), pasteedit (n6edit
// with the DELAY: COPY, PASTE DELAY), pickpaste (pick with the DELAY: COPY
// and PASTE DELAY on the picked slot), pasted (n6, the DELAY pasted over
// slot 3's TREMOLO: the note and UNDO); issue #257: compfx (a COMP keyed
// from engine track 5, KICK_4 on the demo's row of 5, reducing 6.5 dB; a
// parallel COMP on SELF at Mix 50% with KEY HPF 120 Hz, 3 dB; an EQ),
// compkey (compfx with slot 1's KEY list open); issue #338: chopfx (a CHOP on
// TRANCE, one drawn by hand at 1/8 with swing, one whose PATTERN a modulator
// moves, one OFF), chopsteps (the second one's big steps), chopmod (the
// third's).
[[nodiscard]] std::optional<TrackFxDemo> parse_track_fx_demo(std::string_view name);
// The meters for the demo: slot peaks, the channel's, the last 8 bars, GR, CLIP.
void demo_track_fx_state(ViewState& state, const TrackFxDemo& demo, std::size_t track, double now_ms);

} // namespace pun::ui
