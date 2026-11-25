#pragma once

// The selected modulator's target list (issue #124; ADR 0064, 0136, 0143,
// 0146, 0147, 0161): the plain part, unit tested without a window. The app's
// ModulatorsComponent draws it in the editor (ModEditorLayout::targets; at
// 1280 x 220 behind the TARGETS toggle, ModEditorLayout::targets_swap).
//
// - One row per assignment of the modulator, in bank order: a stripe in the
//   target's colour (its track's; the master and the returns grey, a
//   modulator's settings lavender), a short name ("T02 CUTOFF", "T05 FX2
//   DRIVE", "MASTER LEVEL", "M03 RATE"), the current value in its units
//   from the readout, a lavender depth slider (-100..+100%, 0 in the
//   middle), BI / UNI, SEL (at 400, per-track domains only) and a two-step
//   bin. A row whose target adds nothing is dimmed with its reason ("EMPTY
//   SLOT", "CHOICE", "NO TRACK", "NO SOUND", "OFF").
// - Depth, polarity and SEL write through assign_modulation (a change; SEL
//   is part of an assignment's key, so its row moves to the bank's end), the
//   bin through remove_modulation. No adding here (assign mode, #125).
// - MIDI learn: each row's depth, "mod_sel_target_01_depth" .. by row of the
//   selected modulator (value actions, free-knob targets).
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
//   channel    "T01 LEVEL", "T01 PAN", "T01 SEND A"
//   TRACK FX   "T05 FX2 DRIVE", "T05 FX2 MIX"; an empty slot "T05 FX2 P1"
//   MIDI FX    "T03 MFX1 GATE"; an empty slot "T03 MFX1 P5"
//   track comp "T04 COMP THRESH"
//   returns    "DELAY FDBK", "REVERB SIZE", "RET A LEVEL", "RET B LEVEL"
//   master     "MST COMP RATIO", "LIMIT CEILING", "MASTER LEVEL"
//   modulator  "M03 RATE", "M11 VALUE", "M09 STEP 3"; an empty slot "M05 S1"
// SEL (follow_selected, per-track domains): "SEL CUTOFF" for "T02 CUTOFF".
[[nodiscard]] std::string mod_target_name(const engine::ModAddress& address, std::uint8_t kind,
                                          bool follow_selected = false);
// A value of the target in its 0..1 (the readout's base or value) in its
// units: "-6.0 DB", "-INF", "C", "L40", "1.20K HZ", "350 MS", "2.00 S",
// "62%", "+12 ST", "4.0:1", "90 DEG", "+1.5 OCT", "8 BIT"; "" when the
// address isn't a continuous parameter there.
[[nodiscard]] std::string mod_target_value_text(const engine::ModAddress& address, std::uint8_t kind, float unit);
// Per-track domains: sound, MIDI FX, TRACK FX, channel, track compressor.
[[nodiscard]] bool mod_target_per_track(const engine::ModAddress& address) noexcept;

// ---------------------------------------------------------------------------
// Depth

// The slider: -1..1 over 0..1 (0 in the middle), and back in whole percent.
[[nodiscard]] float mod_depth_normal(float depth) noexcept;
[[nodiscard]] float mod_depth_from_normal(float normal) noexcept;
// "+25%", "-40%", "0%".
[[nodiscard]] std::string mod_depth_text(float depth);

// ---------------------------------------------------------------------------
// Rows

enum class ModStripe : std::uint8_t { track, master, returns, modulator };

struct ModTargetRow {
    engine::ModAssignment assignment{}; // as in the bank
    std::string name;
    std::string value;     // the current value in units (the readout's); "" before one
    bool known = false;    // from a readout
    bool active = true;
    std::string reason;    // inactive: "EMPTY SLOT", "CHOICE", "NO TRACK", "NO SOUND", "OFF"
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

bool set_mod_target_depth(ViewModel& model, std::size_t modulator, std::size_t row, float depth);
bool toggle_mod_target_polarity(ViewModel& model, std::size_t modulator, std::size_t row);
// SEL on / off: the assignment with the other flag (same depth and
// polarity) replaces it, at the bank's end; refused when that one exists
// already, or for a global domain.
bool toggle_mod_target_sel(ViewModel& model, std::size_t modulator, std::size_t row);
bool remove_mod_target(ViewModel& model, std::size_t modulator, std::size_t row);

// MIDI learn's depth (ModAction::Kind::target, of the selected modulator):
// set from 0..1, and read for the free knob (none: no such row).
bool perform_mod_target_value(ViewModel& model, const ModulatorsUi& ui, const ModAction& action, float normal);
[[nodiscard]] std::optional<float> mod_target_normal(const ViewModel& model, const ModulatorsUi& ui,
                                                     const ModAction& action);

// ---------------------------------------------------------------------------
// Layout

namespace mod_targets {
inline constexpr int head_h = 26;     // "TARGETS 3" and, when rows overflow, the pager
inline constexpr int row_h = 44;      // one row: the smallest pressable height
inline constexpr int stripe_w = 6;
inline constexpr int toggle_w = 44;   // BI / UNI, SEL, the bin
inline constexpr int gap = 2;
inline constexpr int text_h = 16;     // the name and value line over the slider's bar
inline constexpr int pager_w = 96;    // "4-6 OF 9 ▼" at the head's right end
inline constexpr std::size_t max_rows = 8; // 340 px at 400: 7
inline constexpr int slider_min_w = 60;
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
// (when shown), BI / UNI; the rest after the stripe is the slider's zone
// (the name and value line on top, the depth bar below). Armed, the bin is
// the check (confirm) and the toggle left of it the cross (cancel).
struct ModTargetRowLayout {
    Rect stripe;
    Rect slider;   // the drag zone (text line and bar)
    Rect text;     // the name and value line
    Rect bar;      // the depth bar
    Rect polarity;
    Rect sel;      // empty when not shown
    Rect bin;
    Rect cross;    // armed
    Rect check;    // armed (the bin's place)
};
[[nodiscard]] ModTargetRowLayout layout_mod_target_row(const Rect& row, bool sel);

enum class ModRowZone : std::uint8_t { none, slider, polarity, sel, bin, cross, check };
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
