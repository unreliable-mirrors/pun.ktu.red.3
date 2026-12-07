// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The selected modulator's target list (issue #124; ADR 0064, 0136, 0143,
// 0146, 0147, 0161): the plain part, unit tested without a window. The app's
// ModulatorsComponent draws it in the editor (ModEditorLayout::targets; at
// 1280 x 220 behind the TARGETS toggle, ModEditorLayout::targets_swap).
//
// - One row per assignment of the modulator, in bank order: a stripe in the
//   target's colour (its track's; the master grey, a
//   modulator's settings lavender), a short name ("T02 CUTOFF", "T05 FX2
//   DRIVE", "MASTER LEVEL", "M03 RATE"), its range in the target's units
//   ("-200 HZ .. +1.20K HZ", ADR 0188), a lavender range slider with two
//   handles, FROM and TO (-100..+100%, 0 in the middle; an inverted range
//   hatched), the current value in its units from the readout, SEL (at 400,
//   per-track domains only) and a two-step bin. A row whose target adds
//   nothing is dimmed with its reason ("EMPTY SLOT", "CHOICE", "NO TRACK",
//   "NO SOUND", "OFF"; an LFO's Rate of the mode it isn't in: "LFO IS FREE",
//   "LFO IS SYNCED"; TREMOLO's and AUTOPAN's Rate and Phase on MOD: "RATE IS
//   MOD", issue #305; the ARP's Gate and Swing too, issue #306).
// - A synced length (issue #301, ADR 0345; "M02 RATE", "M09 LENGTH", "M07
//   EVERY") reads the lengths its range reaches, as its control writes them
//   ("1/4 .. 1/16"), and as its value the one playing.
// - The range and SEL write through assign_modulation (a change; SEL is part
//   of an assignment's key, so its row moves to the bank's end), the bin
//   through remove_modulation. No adding here (assign mode, #125).
// - MIDI learn: each row's FROM and TO, "mod_sel_target_01_from" /
//   "_to" .. by row of the selected modulator (value actions, free-knob
//   targets).
//
// Message thread only.

#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/mod_readout.hpp>
#include <pun/ui/controls.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/view_model.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace pun::ui {

// ---------------------------------------------------------------------------
// Names and values

// The target's short name, `kind` the type in its slot (an EffectType for
// TRACK FX, a MidiFxType for MIDI FX, the target modulator's ModType; 0
// elsewhere; Engine::mod_target_kind):
//   sound      "T02 CUTOFF", "T02 RESO", "T02 F ENV", "T02 ATTACK", "T02 A/B BAL", "T02 B OFFSET"
//   channel    "T01 LEVEL", "T01 PAN"
//   TRACK FX   "T05 FX2 DRIVE", "T05 FX2 MIX"; an empty slot "T05 FX2 P1"
//   MIDI FX    "T03 MFX1 GATE"; an empty slot "T03 MFX1 P5"
//   track comp "T04 COMP THRESH"
//   master     "MST COMP RATIO", "LIMIT CEILING", "MASTER LEVEL"
//   modulator  "M03 RATE", "M11 VALUE", "M09 STEP 3"; an empty slot "M05 S1"
// SEL (follow_selected, per-track domains): "SEL CUTOFF" for "T02 CUTOFF".
[[nodiscard]] std::string mod_target_name(const engine::ModAddress& address, std::uint8_t kind,
                                          bool follow_selected = false);
// A value of the target in its 0..1 (the readout's base or value) in its
// units: "-6.0 DB", "-INF", "C", "L40", "1.20K HZ", "350 MS", "2.00 S",
// "62%", "+12 ST", "4.0:1", "90 DEG", "+1.5 OCT", "8 BIT"; "" when the
// address isn't a continuous parameter there. A synced length (issue #301):
// the nearest entry, as its control writes it with the target modulator's
// `settings` (the LFO's feel; nullptr: the type's defaults).
[[nodiscard]] std::string mod_target_value_text(const engine::ModAddress& address, std::uint8_t kind, float unit,
                                                const engine::ModulatorSettings* settings = nullptr);
// Per-track domains: sound, MIDI FX, TRACK FX, channel, track compressor.
[[nodiscard]] bool mod_target_per_track(const engine::ModAddress& address) noexcept;

// ---------------------------------------------------------------------------
// The range (ADR 0188)

// An end (FROM or TO) on the slider: -1..1 over 0..1 (0 in the middle), and
// back in whole percent.
[[nodiscard]] float mod_offset_normal(float offset) noexcept;
[[nodiscard]] float mod_offset_from_normal(float normal) noexcept;
// "+25%", "-40%", "0%".
[[nodiscard]] std::string mod_offset_text(float offset);
// A range in percent, short (assign mode's chips): one-sided "+25%"
// (0..+25%), "-25%" (0..-25%); else "-25..+25%", "-10..+40%", "+25..-25%"
// (inverted). ASCII only (the stage font).
[[nodiscard]] std::string mod_range_percent_text(const engine::ModRange& range);
// An end in the target's units, as an offset from `base` (the readout's
// base, 0..1): the change it makes to the value, "-200 HZ", "+1.20K HZ",
// "+6.0 DB", "-35%", "+12 ST"; "0" for none. The end is clamped to the
// target's range (what it reaches). A dB target at or from -INF reads the
// value it reaches ("-INF", "-12.0 DB"). Without a base, or for an address
// that isn't a continuous parameter there, the percent ("+25%"). "0" too
// where the end, clamped, changes nothing. A synced length (issue #301): the
// length it reaches, at 0 too ("1/4"; `settings` as above).
[[nodiscard]] std::string mod_offset_unit_text(const engine::ModAddress& address, std::uint8_t kind,
                                               std::optional<float> base, float offset,
                                               const engine::ModulatorSettings* settings = nullptr);
// FROM .. TO in units: "-200 HZ .. +1.20K HZ"; a synced length "1/4 .. 1/16".
[[nodiscard]] std::string mod_range_unit_text(const engine::ModAddress& address, std::uint8_t kind,
                                              std::optional<float> base, const engine::ModRange& range,
                                              const engine::ModulatorSettings* settings = nullptr);

// ---------------------------------------------------------------------------
// Rows

enum class ModStripe : std::uint8_t { track, master, modulator }; // the returns went (issue #221)

struct ModTargetRow {
    engine::ModAssignment assignment{}; // as in the bank
    std::string name;
    std::string value;     // the current value in units (the readout's); "" before one
    std::string range;     // FROM .. TO in units from the readout's base (percent before one)
    bool known = false;    // from a readout
    bool active = true;
    std::string reason;    // inactive: "EMPTY SLOT", "CHOICE", "NO TRACK", "NO SOUND", "OFF",
                           // "LFO IS FREE", "LFO IS SYNCED" (issue #301), "RATE IS MOD" (issue #305)
    bool per_track = false; // SEL offered
    ModStripe stripe = ModStripe::track;
    std::size_t track = 0; // the stripe's track (SEL: the selected one)
    std::uint8_t kind = 0;
};

// What a row needs besides the bank: the engine's tracks and the selected
// one (SEL before a readout).
struct ModTargetContext {
    std::size_t track_count = 16;
    std::size_t selected_track = 0;
    // Issue #301, for a modulator's setting: the target modulator's settings
    // (the LFO's mode, the lengths' texts and base before a readout) and the
    // synced length it plays (ModulatorsView::length).
    const engine::ModulatorSettings* modulator = nullptr;
    int length = -1;
    bool rate_mod = false; // issue #305, #306: the target's TRACK FX or MIDI FX slot has its Rate on MOD
};
// One row from its assignment, the readout's entry for it (nullptr before
// one) and the type in the target's slot (the readout's kind when there is
// one).
[[nodiscard]] ModTargetRow mod_target_row(const engine::ModAssignment& assignment,
                                          const engine::ModAssignmentReadout* readout, std::uint8_t kind,
                                          const ModTargetContext& context);
// The readout entry of an assignment (same modulator, target and SEL), or
// nullptr.
[[nodiscard]] const engine::ModAssignmentReadout* find_mod_readout(const ViewModel::ModulatorsView& view,
                                                                   const engine::ModAssignment& assignment) noexcept;
// A modulator's assignments in bank order.
[[nodiscard]] std::vector<engine::ModAssignment> mod_assignments_of(const ViewModel::ModulatorsView& view,
                                                                    std::size_t modulator);
// Its rows, through the view model (kinds, tracks, the readout).
[[nodiscard]] std::vector<ModTargetRow> mod_target_rows(const ViewModel& model, std::size_t modulator);

// ---------------------------------------------------------------------------
// Writes (through the view model). `row` is the row in bank order of the
// modulator's assignments. False when there is no such row, or the engine
// refused.

// The range (ADR 0188), each end clamped to -1..1 and kept in whole percent.
// FROM = TO = 0 is not written (false): the list never removes a row under a
// drag or a knob; its bin does. True without a write when nothing changed.
bool set_mod_target_range(ViewModel& model, std::size_t modulator, std::size_t row, const engine::ModRange& range);
// One end, the other kept.
bool set_mod_target_end(ViewModel& model, std::size_t modulator, std::size_t row, ModHandle handle, float offset);
// SEL on / off: the assignment with the other flag (same range) replaces
// it, at the bank's end; refused when that one exists already, or for a
// global domain.
bool toggle_mod_target_sel(ViewModel& model, std::size_t modulator, std::size_t row);
bool remove_mod_target(ViewModel& model, std::size_t modulator, std::size_t row);

// MIDI learn's FROM / TO (ModAction::Kind::target, of the selected
// modulator, its handle): set from 0..1, and read for the free knob (none:
// no such row).
bool perform_mod_target_value(ViewModel& model, const ModulatorsUi& ui, const ModAction& action, float normal);
[[nodiscard]] std::optional<float> mod_target_normal(const ViewModel& model, const ModulatorsUi& ui,
                                                     const ModAction& action);

// ---------------------------------------------------------------------------
// The range slider (ADR 0188): two handles, FROM and TO, on a track of
// -100..+100% (0 in the middle). A press grabs the handle within grab_px of
// it (the nearer one; on one place, TO right of it and FROM left), between
// the handles both (a drag moves the range, its width kept), outside them
// the nearer handle. A drag moves what it grabbed by the pointer's travel
// (relative, no jump): the track's width is 200%. The handles may cross (an
// inverted range).

enum class ModRangeGrab : std::uint8_t { none, from, to, both };

// An end's x on the track (its centre line).
[[nodiscard]] int mod_range_x(const Rect& track, float offset) noexcept;
[[nodiscard]] ModRangeGrab mod_range_grab(const Rect& track, const engine::ModRange& range, int x) noexcept;
// The range after a drag of `dx` px (`fine`: a quarter as far) from `start`:
// whole percent, each end in -1..1; both keeps TO - FROM.
[[nodiscard]] engine::ModRange mod_range_drag(const Rect& track, const engine::ModRange& start, ModRangeGrab grab,
                                              int dx, bool fine = false) noexcept;
// A handle's rect on the track (the full row height `zone`, grab_px each
// side): the free knob's outline, a handle's learn target.
[[nodiscard]] Rect mod_range_handle_rect(const Rect& track, const Rect& zone, float offset) noexcept;
// MIDI learn's halves of the slider zone: split half way between the
// handles, each handle's side (FROM left when they are on one place).
struct ModRangeHalves {
    Rect from;
    Rect to;
};
[[nodiscard]] ModRangeHalves mod_range_learn_halves(const Rect& track, const Rect& zone,
                                                    const engine::ModRange& range) noexcept;

// ---------------------------------------------------------------------------
// Layout

namespace mod_targets {
inline constexpr int head_h = 26;     // "TARGETS 3" and, when rows overflow, the pager
inline constexpr int row_h = 44;      // one row: the smallest pressable height
inline constexpr int stripe_w = 6;
inline constexpr int toggle_w = 44;   // SEL, the bin; armed, the cross
inline constexpr int gap = 2;
inline constexpr int text_h = 16;     // the name and range line over the slider's bar
inline constexpr int pager_w = 96;    // "4-6 OF 9 ▼" at the head's right end
inline constexpr std::size_t max_rows = 8; // 340 px at 400: 7
inline constexpr int slider_min_w = 60;
inline constexpr int value_w = 56;    // the current value right of the track
inline constexpr int track_h = 12;    // the track's bar (the handles stand taller)
inline constexpr int grab_px = 16;    // a handle's reach each side
inline constexpr int handle_w = 8;    // a handle's drawn width
} // namespace mod_targets

struct ModTargetListLayout {
    Rect area;
    Rect head;   // the label line
    Rect pager;  // its right end: a tap shows the next rows
    std::size_t fit = 0;  // rows that fit
    std::array<Rect, mod_targets::max_rows> row{}; // top to bottom; empty past fit
};
[[nodiscard]] ModTargetListLayout layout_mod_target_list(const Rect& area);

// A row's parts (its own coordinates as given). Right to left: the bin, SEL
// (when shown); the rest after the stripe is the slider's zone (the name and
// range line on top, the bar below: the track, the current value right of
// it). Armed, the bin is the check (confirm) and the 44 px left of it the
// cross (cancel): SEL's place, or the slider zone's right end.
struct ModTargetRowLayout {
    Rect stripe;
    Rect slider;   // the drag zone (text line and bar)
    Rect text;     // the name and range line
    Rect bar;      // the bar line
    Rect track;    // the range slider's track (-100..+100%)
    Rect value;    // the current value, right of the track
    Rect sel;      // empty when not shown
    Rect bin;
    Rect cross;    // armed
    Rect check;    // armed (the bin's place)
};
[[nodiscard]] ModTargetRowLayout layout_mod_target_row(const Rect& row, bool sel);

enum class ModRowZone : std::uint8_t { none, slider, sel, bin, cross, check };
[[nodiscard]] ModRowZone mod_target_row_zone(const ModTargetRowLayout& row, bool armed, int x, int y) noexcept;

// SEL shows at 400 (0064), for a per-track target.
[[nodiscard]] bool mod_target_sel_shown(BottomHeight height, const ModTargetRow& row) noexcept;

// The head's texts: "TARGETS" with the count ("3"), the pager "1-3 OF 7"
// (empty when every row fits); the empty list's line.
[[nodiscard]] std::string mod_target_pager_text(std::size_t first, std::size_t fit, std::size_t count);
inline constexpr std::string_view mod_targets_empty_text = "NO TARGETS \xc2\xb7 TAP ASN TO ASSIGN";

// The two-step bin of one row at a time: a tap on a row's bin arms it (and
// disarms any other); the check removes; the cross, or 4 s, cancels.
class ModTargetBin {
public:
    void arm(std::size_t row, double now_ms) noexcept;
    // True when the armed row's check was tapped in time (it is then reset).
    bool confirm(std::size_t row, double now_ms) noexcept;
    void cancel() noexcept { del_.reset(); }
    // Times out; true when it fell back.
    bool update(double now_ms) noexcept { return del_.update(now_ms); }
    [[nodiscard]] std::optional<std::size_t> armed() const noexcept
    {
        return del_.state() == TwoStepDelete::State::armed ? std::optional<std::size_t>(row_) : std::nullopt;
    }
    void reset() noexcept { del_.reset(); }

private:
    TwoStepDelete del_;
    std::size_t row_ = 0;
};

// ---------------------------------------------------------------------------
// Debug (--demo-modulators): readouts for the overlay (no audio device):
// each assignment active where its target has a spec, a base worked out
// from its address (or ase_of's, issue #126: what a control on screen
// shows), the value its modulator's output adds, the range and its clipping.
using DemoModBase = std::function<std::optional<float>(const engine::ModAddress& resolved, std::uint8_t kind)>;
void demo_mod_readouts(ViewModel::ModulatorsView& view, const std::function<std::uint8_t(const engine::ModAddress&)>& kind,
                       std::size_t selected_track, const DemoModBase& base_of = {});

} // namespace pun::ui
