// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The MIDI FX row (issue #84; ADR 0059, 0095, 0096, 0097): the plain part,
// unit tested without a window. The app's MidiFxRowComponent
// (app/src/ui/MidiFxRow) draws it with the 0102 primitives.
//
// - The row (72 px, in the selected track's colour): CHAIN ON / BYPASS, up
//   to 4 effect tiles in flow order (a 44 px ON square and a body of three
//   lines: the name, the key settings, what goes through it now), and a
//   dashed + ADD after the last one. The chain is kept packed from slot 0
//   (ViewModel), so tile i is slot i.
// - The detail (160 px under the row, taken from SOUND): one effect's
//   controls in a row (choice tiles, tile knobs, tap buttons), and under
//   them the ARP's step strip, the CHORD's chord or the OFFSET's IN -> OUT.
// - Chain editing: + ADD turns the row into an add strip (ARP, CHORD,
//   OFFSET, GLIDE; the new effect goes at the end, on and open); a long press or a
//   right-click on a tile turns it into the edit strip (MOVE, DUPLICATE,
//   REPLACE, the two-step delete, DONE). MidiFxRowUi is that state.
// - What goes through: midi_fx_flow() passes the notes held now (the KEYS,
//   before MIDI FX) through the chain as the engine would, for the IN -> OUT
//   lines; the ARP's output is its step playing (the step events).
// - MIDI learn: app actions by slot that follow the selected track
//   ("midifx_fx2_gate"), or pinned to an engine track ("midifx_t03_fx1_latch");
//   knobs are value actions (a CC sets them, every move).
//
// Message thread only.

#include <pun/engine/midi_fx.hpp>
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

inline constexpr std::size_t midi_fx_slots = engine::midi_fx_slot_count; // 4 (0059)

// The types + ADD offers, in order (the test effect is the utility window's).
inline constexpr std::array<engine::MidiFxType, 4> midi_fx_addable{engine::MidiFxType::arp, engine::MidiFxType::chord,
                                                                   engine::MidiFxType::offset, engine::MidiFxType::glide};

// "ARP", "CHORD", "OFFSET", "GLIDE", "TEST"; "" for none.
[[nodiscard]] std::string midi_fx_name(engine::MidiFxType type);
// The effects in the chain (packed: the slots before the first empty one).
[[nodiscard]] std::size_t midi_fx_count(const engine::MidiFxChainStatus& chain) noexcept;

// ---------------------------------------------------------------------------
// What goes through (the IN -> OUT lines)

// The notes going into each slot and coming out of it, for the notes held
// at the chain's input now (sorted, unique). An OFF slot, or the whole chain
// under BYPASS, passes them as they are. OFFSET shifts them (dropping those
// pushed off the keyboard); CHORD plays its chord on each (armed for a
// capture: as played); ARP sends the step it plays now (`steps`), else
// nothing.
struct MidiFxFlow {
    std::array<std::vector<std::uint8_t>, midi_fx_slots> in;
    std::array<std::vector<std::uint8_t>, midi_fx_slots> out;
};
[[nodiscard]] MidiFxFlow midi_fx_flow(const engine::MidiFxChainStatus& chain,
                                      const std::array<MidiFxStepView, midi_fx_slots>& steps,
                                      std::vector<std::uint8_t> held);
// "C3 E3 G3" (note_name, C3 = 60); at most `max` names, then "+N"; "-" for none.
[[nodiscard]] std::string notes_text(const std::vector<std::uint8_t>& notes, std::size_t max = 4);

// ---------------------------------------------------------------------------
// The row

// The key settings line: "UP-DN · 1/16 · 2 OCT", "MAJ · INV 1 · OPEN",
// "+7 ST" / "+1 OCT", "80 MS" / "1/16 · HOLD".
[[nodiscard]] std::string midi_fx_settings(engine::MidiFxType type, const engine::MidiFxParams& params);

// GLIDE's hint (ADR 0205): an ARP or CHORD after the GLIDE in `slot` makes
// notes of its own, which don't glide: "ARP AFTER: NO GLIDE" (the first one
// that is on; "" for none, or when `slot` holds no GLIDE).
[[nodiscard]] std::string midi_fx_glide_hint(const engine::MidiFxChainStatus& chain, std::size_t slot);

// One effect tile as drawn (compared to repaint only on a change).
struct MidiFxTileLook {
    std::string name;      // "ARP"
    std::string settings;  // the key settings
    std::string now;       // what goes through now: "STEP 3/8 E4", "C3 > C3 E3 G3", "PLAY A CHORD";
                           // GLIDE's hint when it has one ("ARP AFTER: NO GLIDE")
    bool on = true;        // off: 40% with a hollow square
    bool open = false;     // its detail is open: the only filled tile
    bool bypassed = false; // the chain is BYPASSed: the wire runs across it
    bool latch = false;    // ARP LATCH or GLIDE HOLD on: the inverted tag...
    std::string tag;       // ... "LATCH" / "HOLD"
    bool armed = false;    // CHORD waits for a played chord (the armed look)
    int steps = 0;         // ARP playing: step segments (at most 16 drawn)...
    int step = -1;         // ... and the one lit (-1: none)
    friend bool operator==(const MidiFxTileLook&, const MidiFxTileLook&) = default;
};
[[nodiscard]] MidiFxTileLook midi_fx_tile_look(const engine::MidiFxSlotStatus& slot, const MidiFxStepView& steps,
                                               const std::vector<std::uint8_t>& in,
                                               const std::vector<std::uint8_t>& out, bool open, bool bypass,
                                               std::string_view hint = {});

namespace midi_fx_row {
inline constexpr int pad = 4;        // above and below the tiles
inline constexpr int gap = 6;
inline constexpr int chain_w = 104;  // CHAIN ON / BYPASS
inline constexpr int add_w = 96;     // + ADD
inline constexpr int on_w = 44;      // the ON square's target
} // namespace midi_fx_row

struct MidiFxRowLayout {
    Rect chain;
    std::array<Rect, midi_fx_slots> tiles{}; // the whole tile
    std::array<Rect, midi_fx_slots> on{};    // its ON square (44 px)
    std::array<Rect, midi_fx_slots> body{};  // the rest: tap opens, long press edits
    Rect add;                                // after the last effect; empty with 4
};
// The row in a `width` x 72 block (block coordinates) with `count` effects.
[[nodiscard]] MidiFxRowLayout layout_midi_fx_row(int width, std::size_t count) noexcept;

// The add strip (+ ADD, or REPLACE: the row's place) and the edit strip.
struct MidiFxAddLayout {
    Rect title;                                       // "ADD" / "REPLACE 02 ARP WITH"
    std::array<Rect, midi_fx_addable.size()> types{}; // ARP, CHORD, OFFSET, GLIDE
    Rect cancel;
};
[[nodiscard]] MidiFxAddLayout layout_midi_fx_add(int width) noexcept;

// The row's modes and which detail is open (one at a time, 0059).
class MidiFxRowUi {
public:
    enum class Mode : std::uint8_t { row, add, replace, edit };

    [[nodiscard]] Mode mode() const noexcept { return mode_; }
    [[nodiscard]] std::optional<std::size_t> open() const noexcept { return open_; }
    // The slot the edit strip (or REPLACE) is for.
    [[nodiscard]] std::size_t strip_slot() const noexcept { return strip_; }

    // + ADD: the add strip (not with the chain full).
    void tap_add(std::size_t count) noexcept;
    // A tile's body: opens its detail, or closes it when open.
    void tap_body(std::size_t slot) noexcept;
    void close_detail() noexcept { open_.reset(); }
    // A long press or right-click on a tile: its edit strip.
    void long_press(std::size_t slot) noexcept;
    // REPLACE in the edit strip: the add strip, for that slot.
    void replace() noexcept;
    // CANCEL (add, replace) or DONE (edit): back to the row.
    void back() noexcept;

    // After the chain changed (the ViewModel call succeeded):
    void added(std::size_t slot) noexcept;      // at the end: on and open, the row back
    void replaced(std::size_t slot) noexcept;   // the new one open, the row back
    void removed(std::size_t slot) noexcept;    // the later ones moved left
    void moved(std::size_t slot, int direction) noexcept; // the strip and the detail follow it
    void duplicated(std::size_t slot) noexcept; // the copy after it; later ones moved right
    // Every frame: a detail or strip on a slot that is empty now closes
    // (another track selected, the chain changed elsewhere).
    void validate(std::size_t count) noexcept;

private:
    Mode mode_ = Mode::row;
    std::optional<std::size_t> open_;
    std::size_t strip_ = 0;
};

// The edit strip's actions, in order, and which are possible now: MOVE
// left / right (not at the ends), DUPLICATE (not with the chain full),
// REPLACE.
enum class MidiFxEdit : std::uint8_t { move_left, move_right, duplicate, replace, count };
inline constexpr std::size_t midi_fx_edit_count = static_cast<std::size_t>(MidiFxEdit::count);
struct MidiFxEditAvailable {
    std::array<std::string, midi_fx_edit_count> reason{}; // empty: available
};
[[nodiscard]] MidiFxEditAvailable midi_fx_edit_available(std::size_t slot, std::size_t count);

// ---------------------------------------------------------------------------
// The detail's controls

enum class FxCtlKind : std::uint8_t { choice, tile, tap };

struct MidiFxCtlSpec {
    std::string_view key;   // MIDI learn's name ("gate"); unique across the types
    std::string_view label; // Title Case (0102)
    FxCtlKind kind = FxCtlKind::choice;
    int width = 72;         // px; every control is label_h + 44 tall
};
// The controls of an effect type in the order shown (none for none / TEST).
[[nodiscard]] std::span<const MidiFxCtlSpec> midi_fx_controls(engine::MidiFxType type) noexcept;
// The index of `key` among the type's controls.
[[nodiscard]] std::optional<std::size_t> midi_fx_control_index(engine::MidiFxType type, std::string_view key) noexcept;
[[nodiscard]] std::vector<std::string> midi_fx_ctl_choices(engine::MidiFxType type, std::size_t ctl);
[[nodiscard]] ValueSpec midi_fx_ctl_value_spec(engine::MidiFxType type, std::size_t ctl);

// What one control shows.
struct MidiFxCtlState {
    int index = 0;       // choices
    float value = 0.0f;  // tiles, in the ValueSpec's units
    bool active = false; // a latched LATCH, an armed CAPTURE: inverted
    bool dim = false;    // 40%: not in use (Strum in ms while synced)
    std::string text;    // a tap button's word; a tile's readout when set (GLIDE's Time synced: "1/16")
    friend bool operator==(const MidiFxCtlState&, const MidiFxCtlState&) = default;
};
[[nodiscard]] MidiFxCtlState midi_fx_ctl_state(engine::MidiFxType type, std::size_t ctl,
                                               const engine::MidiFxParams& params);

// The parameter writes (index, value) for a control set by the player.
using MidiFxWrites = std::vector<std::pair<std::size_t, float>>;
[[nodiscard]] MidiFxWrites midi_fx_set_choice(engine::MidiFxType type, std::size_t ctl, int index);
[[nodiscard]] MidiFxWrites midi_fx_set_value(engine::MidiFxType type, std::size_t ctl, float value);
// A tap: CAPTURE arms or disarms, OFFSET's -1 / +1 / 0 nudge (by an octave
// in OCTAVES).
[[nodiscard]] MidiFxWrites midi_fx_tap(engine::MidiFxType type, std::size_t ctl, const engine::MidiFxParams& params);

namespace midi_fx_detail {
inline constexpr int label_h = 18;          // the label line (0102)
inline constexpr int row_h = label_h + 44;  // the controls' row
inline constexpr int top = 8;
inline constexpr int head_w = 104;          // "FX 2" / "ARP" / ON on the left
inline constexpr int gap = 6;
inline constexpr int strip_gap = 8;         // between the controls and the strip
inline constexpr int bottom = 8;
} // namespace midi_fx_detail

struct MidiFxDetailLayout {
    Rect head;                  // the effect's name, its slot, ON / OFF
    std::vector<Rect> controls; // in midi_fx_controls() order
    Rect strip;                 // the step strip, the chord, IN -> OUT
};
// The detail of an effect of `type` in a `width` x 160 block (block
// coordinates). Controls narrower than their width only when the block
// is (never under 44 px).
[[nodiscard]] MidiFxDetailLayout layout_midi_fx_detail(int width, engine::MidiFxType type);

// The ARP's step strip: one segment per step of the pattern (a window of at
// most `max` around the step playing), with the pitch seen there.
struct StepSegment {
    int index = 0;            // in the pattern
    std::string note;         // "" when not seen yet
    bool lit = false;         // the step playing
    friend bool operator==(const StepSegment&, const StepSegment&) = default;
};
[[nodiscard]] std::vector<StepSegment> step_segments(const MidiFxStepView& steps, std::size_t max = 16);

// The detail's strip lines for the CHORD and the OFFSET (and the ARP's
// line over its segments): e.g. "IN C3  >  OUT C3 E3 G3", "CHORD 0 4 7";
// GLIDE's: "MONO · SLIDE 80 MS", then its hint (midi_fx_glide_hint) in
// place of IN -> OUT when it has one.
[[nodiscard]] std::vector<std::string> midi_fx_strip_lines(const engine::MidiFxSlotStatus& slot,
                                                           const MidiFxStepView& steps,
                                                           const std::vector<std::uint8_t>& in,
                                                           const std::vector<std::uint8_t>& out,
                                                           std::string_view hint = {});

// ---------------------------------------------------------------------------
// MIDI learn (0059: SEL FX 1-4 and their controls follow the selected track
// by slot; a mapping can be pinned to one track)

struct MidiFxAction {
    enum class Kind : std::uint8_t { bypass, add, on, open, control };
    Kind kind = Kind::bypass;
    std::size_t slot = 0;              // on, open, control
    std::string key;                   // control: midi_fx_controls()' key
    std::optional<std::size_t> track;  // pinned to this engine track; none: the selected one
    friend bool operator==(const MidiFxAction&, const MidiFxAction&) = default;
};
// "midifx_bypass", "midifx_add", "midifx_fx2_on", "midifx_fx2_open",
// "midifx_fx2_gate"; pinned: "midifx_t03_fx2_latch" (engine track 3, 1-based).
[[nodiscard]] std::string midi_fx_action_name(const MidiFxAction& action);
[[nodiscard]] std::optional<MidiFxAction> parse_midi_fx_action(std::string_view name);
// A knob (Gate, Swing, Strum, Vel Tilt, Offset, Time): learned as a value action.
[[nodiscard]] bool is_midi_fx_value_action(std::string_view name);

// ---------------------------------------------------------------------------
// Debug (--demo-midi-fx=<state>): a chain on the selected track, the detail
// or a strip open, an arp's steps in the view state.

struct MidiFxDemo {
    std::string name;
    std::vector<engine::MidiFxType> chain;          // added in order
    std::vector<std::pair<std::size_t, bool>> off;  // slots turned off
    std::vector<std::pair<std::size_t, std::pair<std::size_t, float>>> params; // slot, (index, value)
    bool bypass = false;
    std::optional<std::size_t> open;                // the detail open on this slot
    MidiFxRowUi::Mode mode = MidiFxRowUi::Mode::row; // edit / add / replace
    std::size_t strip = 0;
    bool steps = false;                             // slot 0's arp stepping (the view state)
    std::vector<std::uint8_t> keys;                 // the KEYS held
};
// empty, n1, n2, n3, n4, arp, chord, armed, offset, off, bypass, latch, edit, add, replace,
// glide (GLIDE, then an ARP: the hint).
[[nodiscard]] std::optional<MidiFxDemo> parse_midi_fx_demo(std::string_view name);
// The arp's steps for the demo (an UP-DN C3 E3 G3 2 OCT, 1/16 at 120 BPM).
void demo_midi_fx_steps(ViewState& state, std::size_t track, double now_ms);

} // namespace pun::ui
