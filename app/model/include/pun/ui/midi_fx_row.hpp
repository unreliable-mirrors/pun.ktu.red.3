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
// - COPY / PASTE (issue #234; ADR 0270, 0273): COPY and PASTE ARP in the
//   edit strip, PASTE ARP first in + ADD's strip, learned midifx_copy /
//   midifx_paste (the last-touched slot); a note box with UNDO over the row
//   (midifx_undo). The logic over the engine is pun/ui/fx_clipboard.hpp's
//   (MidiFxClipOps); the clipboard is the row component's.
// - What goes through: midi_fx_flow() passes the notes held now (the KEYS,
//   before MIDI FX) through the chain as the engine would, for the IN -> OUT
//   lines; the ARP's output is its step playing (the step events).
// - MIDI learn: app actions by slot that follow the selected track
//   ("midifx_fx2_gate"), or pinned to an engine track ("midifx_t03_fx1_latch");
//   knobs are value actions (a CC sets them, every move).
// - The ARP's Rate on MOD (issue #306, ADR 0348): the Rate tile is a knob
//   that picks the modulator ("source", M1..M16, rate_source.hpp) in the
//   choice's place; Feel, Gate and Swing are dimmed and keep their values.
//   A learned press on Rate steps what the tile shows: the division, or on
//   MOD the modulator.
//
// Message thread only.

#include <pun/engine/midi_fx.hpp>
#include <pun/engine/mod_matrix.hpp>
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

// Issue #306 (ADR 0348). The ARP's Rate is on MOD (false for other types).
[[nodiscard]] bool midi_fx_rate_mod(engine::MidiFxType type, const engine::MidiFxParams& params) noexcept;
// The ARP rests: its Rate is on MOD and the source is empty or OFF.
// `modulators`, here and below: the bank's settings (ModulatorsView::settings);
// empty: not known (no rest, "M9" alone).
[[nodiscard]] bool midi_fx_resting(const engine::MidiFxSlotStatus& slot,
                                   std::span<const engine::ModulatorSettings> modulators) noexcept;

// The key settings line: "UP-DN · 1/16 · 2 OCT" (on MOD "UP-DN · M9 STEP ·
// 2 OCT"), "MAJ · INV 1 · OPEN", "+7 ST" / "+1 OCT", "80 MS" / "1/16 · HOLD".
[[nodiscard]] std::string midi_fx_settings(engine::MidiFxType type, const engine::MidiFxParams& params,
                                           std::span<const engine::ModulatorSettings> modulators = {});

// GLIDE's hint (ADR 0205): an ARP or CHORD after the GLIDE in `slot` makes
// notes of its own, which don't glide: "ARP AFTER: NO GLIDE" (the first one
// that is on; "" for none, or when `slot` holds no GLIDE).
[[nodiscard]] std::string midi_fx_glide_hint(const engine::MidiFxChainStatus& chain, std::size_t slot);

// One effect tile as drawn (compared to repaint only on a change).
struct MidiFxTileLook {
    std::string name;      // "ARP"
    std::string settings;  // the key settings
    std::string now;       // what goes through now: "STEP 3/8 E4", "C3 > C3 E3 G3", "PLAY A CHORD",
                           // "RESTING" (midi_fx_resting);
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
                                               std::string_view hint = {},
                                               std::span<const engine::ModulatorSettings> modulators = {});

namespace midi_fx_row {
inline constexpr int pad = 4;        // above and below the tiles
inline constexpr int gap = 6;
inline constexpr int chain_w = 104;  // CHAIN ON / BYPASS
inline constexpr int add_w = 96;     // + ADD
inline constexpr int on_w = 44;      // the ON square's target
inline constexpr int print_w = 128;  // PRINT (issue #446): after + ADD; armed, its cross and check 64 px squares
} // namespace midi_fx_row

struct MidiFxRowLayout {
    Rect chain;
    std::array<Rect, midi_fx_slots> tiles{}; // the whole tile
    std::array<Rect, midi_fx_slots> on{};    // its ON square (44 px)
    std::array<Rect, midi_fx_slots> body{};  // the rest: tap opens, long press edits
    Rect add;                                // after the last effect; empty with 4
    Rect print;                              // issue #446: PRINT after + ADD (+ ADD's place with 4); empty: hidden
};
// The row in a `width` x 72 block (block coordinates) with `count` effects.
// Issue #446: with `print`, PRINT after + ADD (in + ADD's place with 4
// effects); left out when the row has no room for it.
[[nodiscard]] MidiFxRowLayout layout_midi_fx_row(int width, std::size_t count, bool print = false) noexcept;

// PRINT FX (issue #446, ADR 0469): PRINT shows with a clip on the track
// (`clip`) and a printable effect (ARP, CHORD, OFFSET) ON; not under BYPASS.
[[nodiscard]] bool midi_fx_print_shown(const engine::MidiFxChainStatus& chain, bool clip) noexcept;

// Issue #234 (ADR 0270, 0273): the note box after a COPY, a PASTE or its
// UNDO, as TRACK FX's in its 64 px row (ADR 0267): 44 px tall in the row's
// middle, beside the anchor's tile (the slot the note is about; the + ADD
// place for an empty slot) on the side with more room, never over that tile
// or CHAIN: the note as wide as its text (`text_w`, squeezed to fit, gone
// under 80 px), UNDO (96 px) after it when `undo`. It lies over the other
// tiles for its few seconds. No anchor (learning: UNDO alone as a learn
// target): at the row's right end, in the 96 px column + ADD's place keeps
// free of tiles.
namespace midi_fx_row {
inline constexpr int note_h = 44;
inline constexpr int undo_w = 96;
inline constexpr int note_min_w = 80;
inline constexpr float note_font = 13.0f;
inline constexpr double copy_note_ms = 2500.0; // "ARP COPIED"
inline constexpr double undo_ms = 5000.0;      // a paste's note and UNDO
inline constexpr double undone_note_ms = 2500.0;
inline constexpr double flash_ms = 1200.0;     // the pasted tile's frame
} // namespace midi_fx_row
struct MidiFxNoteLayout {
    Rect note; // empty: no room for the text (UNDO alone)
    Rect undo; // empty without `undo`
};
[[nodiscard]] MidiFxNoteLayout layout_midi_fx_note(const MidiFxRowLayout& row, int width,
                                                   std::optional<std::size_t> anchor, int text_w, bool undo) noexcept;

// The add strip (+ ADD, or REPLACE: the row's place) and the edit strip.
// Issue #234: with `paste` (+ ADD while the MIDI FX clipboard holds an
// effect), PASTE ARP first after the title, one and a half types wide; the
// types narrow from 120 px when the row is too narrow for all of it.
struct MidiFxAddLayout {
    Rect title;                                       // "ADD" / "REPLACE 02 ARP WITH"
    Rect paste;                                       // empty without `paste`
    std::array<Rect, midi_fx_addable.size()> types{}; // ARP, CHORD, OFFSET, GLIDE
    Rect cancel;
};
[[nodiscard]] MidiFxAddLayout layout_midi_fx_add(int width, bool paste = false) noexcept;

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

    // COPY / PASTE (issue #234; ADR 0270, 0273). Hardware's COPY and PASTE
    // act on the last-touched slot: a tile's body, ON square or edit strip,
    // its detail, an effect added or pasted; + ADD touches the empty slot
    // at the chain's end (a PASTE there fills it). The note box and a
    // paste's UNDO are one step: another chain edit (add, replace, delete,
    // move, duplicate) ends them.
    // - copied(): the note ("ARP COPIED") for copy_note_ms; an offered UNDO
    //   ends (the box says one thing).
    // - pasted(): `slot` of `track` now holds `type`: the row back, the slot
    //   flashes and is the last touched, the note ("ARP PASTED OVER CHORD")
    //   and UNDO for undo_ms.
    // - undo_paste(): while offered for `track` and the pasted effect is
    //   still in its slot (validate_paste() ends it otherwise).
    // - unpasted(): after the app took it back: the flash, the note
    //   ("UNDONE · CHORD BACK IN SLOT 2") for undone_note_ms; UNDO is gone.
    [[nodiscard]] std::optional<std::size_t> last_touched() const noexcept { return touched_; }
    void touched(std::size_t slot) noexcept;
    [[nodiscard]] const std::string& note() const noexcept { return note_; }
    // The slot the note is about (the box's anchor).
    [[nodiscard]] std::optional<std::size_t> note_slot() const noexcept { return note_slot_; }
    [[nodiscard]] std::optional<std::size_t> flash() const noexcept { return flash_; }
    [[nodiscard]] bool undo_offered() const noexcept { return paste_.has_value(); }
    void copied(std::size_t slot, std::string note, double now_ms);
    void pasted(std::size_t slot, engine::MidiFxType type, std::size_t track, std::string note, double now_ms);
    struct UndoPaste {
        std::size_t track = 0;
        std::size_t slot = 0;
        engine::MidiFxType type = engine::MidiFxType::none;
    };
    [[nodiscard]] std::optional<UndoPaste> undo_paste(const engine::MidiFxChainStatus& chain, std::size_t track,
                                                      double now_ms) const noexcept;
    void unpasted(std::size_t slot, std::string note, double now_ms);
    // Every frame: UNDO ends when the pasted effect left its slot.
    void validate_paste(const engine::MidiFxChainStatus& chain) noexcept;
    // The flash, the note and UNDO end on time (`hold`, learning: the note
    // and UNDO wait). True when something ended.
    bool expire(double now_ms, bool hold) noexcept;
    // Another track shown: nothing touched, no note, flash or UNDO.
    void forget() noexcept;

private:
    void end_note() noexcept;

    Mode mode_ = Mode::row;
    std::optional<std::size_t> open_;
    std::size_t strip_ = 0;
    // Issue #234.
    std::optional<std::size_t> touched_;
    std::string note_;
    std::optional<std::size_t> note_slot_;
    double note_until_ = 0.0;
    std::optional<std::size_t> flash_;
    double flash_until_ = 0.0;
    std::optional<UndoPaste> paste_;
};

// The edit strip's actions, in order, and which are possible now: MOVE
// left / right (not at the ends), DUPLICATE (not with the chain full),
// REPLACE; issue #234 (ADR 0270): COPY (to the MIDI FX clipboard) and PASTE
// (the clipboard's effect replaces this one: not with nothing copied).
// `clip`: the clipboard's type (none: nothing copied).
enum class MidiFxEdit : std::uint8_t { move_left, move_right, duplicate, replace, copy, paste, count };
inline constexpr std::size_t midi_fx_edit_count = static_cast<std::size_t>(MidiFxEdit::count);
struct MidiFxEditAvailable {
    std::array<std::string, midi_fx_edit_count> reason{}; // empty: available
};
[[nodiscard]] MidiFxEditAvailable midi_fx_edit_available(std::size_t slot, std::size_t count,
                                                         engine::MidiFxType clip = engine::MidiFxType::none);
// An edit action's name: "◀ MOVE", "MOVE ▶", "DUPLICATE", "REPLACE", "COPY",
// "PASTE ARP" ("PASTE" with nothing copied).
[[nodiscard]] std::string midi_fx_edit_name(MidiFxEdit edit, engine::MidiFxType clip = engine::MidiFxType::none);
// Issue #234: the settings a new effect of `type` starts with (ON, its
// parameters), as the engine makes it.
[[nodiscard]] engine::MidiFxSlotStatus midi_fx_defaults(engine::MidiFxType type);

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
    bool dim = false;    // 40%: not in use (Strum in ms while synced; the ARP's Feel, Gate, Swing on MOD)
    std::string text;    // a tap button's word; a tile's readout when set (GLIDE's Time synced: "1/16";
                         // the ARP's source: "M9 STEP")
    friend bool operator==(const MidiFxCtlState&, const MidiFxCtlState&) = default;
};
[[nodiscard]] MidiFxCtlState midi_fx_ctl_state(engine::MidiFxType type, std::size_t ctl,
                                               const engine::MidiFxParams& params,
                                               std::span<const engine::ModulatorSettings> modulators = {});

// The parameter writes (index, value) for a control set by the player.
using MidiFxWrites = std::vector<std::pair<std::size_t, float>>;
[[nodiscard]] MidiFxWrites midi_fx_set_choice(engine::MidiFxType type, std::size_t ctl, int index);
[[nodiscard]] MidiFxWrites midi_fx_set_value(engine::MidiFxType type, std::size_t ctl, float value);
// A learned press on a choice: the next option, round to the first; the
// ARP's Rate on MOD: the next modulator (issue #306); its Rate slider on
// SYNC (issue #437): the next step, round to 1 BAR.
[[nodiscard]] MidiFxWrites midi_fx_press_choice(engine::MidiFxType type, std::size_t ctl,
                                                const engine::MidiFxParams& params);
// Issue #437 (ADR 0459): the control an action on `ctl` reaches: the ARP's
// Rate on MOD is its source (the same slider picks the modulator); else `ctl`.
[[nodiscard]] std::size_t midi_fx_acting_control(engine::MidiFxType type, std::size_t ctl,
                                                 const engine::MidiFxParams& params) noexcept;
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
    std::vector<Rect> controls; // in midi_fx_controls() order; empty: not shown (the ARP's Rate or its source)
    Rect strip;                 // the step strip, the chord, IN -> OUT
};
// The detail of an effect of `type` in a `width` x 160 block (block
// coordinates). Controls narrower than their width only when the block
// is (never under 44 px). `rate_mod` (midi_fx_rate_mod): the ARP's source
// in its Rate's place.
[[nodiscard]] MidiFxDetailLayout layout_midi_fx_detail(int width, engine::MidiFxType type, bool rate_mod = false);
// Issue #236 (ADR 0275): a slot's controls on panel knobs, as indices into
// midi_fx_controls(): its tile knobs and (issue #239, ADR 0279) its choices
// in the order shown (the taps left out: CAPTURE, the nudges). The slot's
// panel puts its ON before them. The ARP's Rate, or with `rate_mod` its
// source, is on the same knob (issue #306).
[[nodiscard]] std::vector<std::size_t> midi_fx_knob_controls(engine::MidiFxType type, bool rate_mod = false);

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
// OFFSET's first: "SHIFT +7 ST · SLIDE 80 MS" (ADR 0358);
// GLIDE's: "MONO · SLIDE 80 MS", then its hint (midi_fx_glide_hint) in
// place of IN -> OUT when it has one; the ARP's on MOD names the modulator
// it waits for, or why it rests ("M3 IS OFF: THE ARP RESTS").
[[nodiscard]] std::vector<std::string> midi_fx_strip_lines(const engine::MidiFxSlotStatus& slot,
                                                           const MidiFxStepView& steps,
                                                           const std::vector<std::uint8_t>& in,
                                                           const std::vector<std::uint8_t>& out,
                                                           std::string_view hint = {},
                                                           std::span<const engine::ModulatorSettings> modulators = {});

// ---------------------------------------------------------------------------
// MIDI learn (0059: SEL FX 1-4 and their controls follow the selected track
// by slot; a mapping can be pinned to one track)

struct MidiFxAction {
    // Issue #234 (ADR 0270): copy, paste (the last-touched slot) and undo
    // (a paste's); the selected track's, never pinned.
    // Issue #446: print (PRINT FX, two steps: a learned press arms it, the
    // next confirms), the selected track's, never pinned.
    enum class Kind : std::uint8_t { bypass, add, on, open, control, copy, paste, undo, print };
    Kind kind = Kind::bypass;
    std::size_t slot = 0;              // on, open, control
    std::string key;                   // control: midi_fx_controls()' key
    std::optional<std::size_t> track;  // pinned to this engine track; none: the selected one
    friend bool operator==(const MidiFxAction&, const MidiFxAction&) = default;
};
// "midifx_bypass", "midifx_add", "midifx_fx2_on", "midifx_fx2_open",
// "midifx_fx2_gate"; pinned: "midifx_t03_fx2_latch" (engine track 3, 1-based);
// "midifx_copy", "midifx_paste", "midifx_undo", "midifx_print" (never pinned).
[[nodiscard]] std::string midi_fx_action_name(const MidiFxAction& action);
[[nodiscard]] std::optional<MidiFxAction> parse_midi_fx_action(std::string_view name);
// A knob (Gate, Swing, Velocity, the ARP's source, Strum, Vel Tilt, Offset, Slide, Time): learned as a value
// action.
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
    // Issue #234: an ARP (UP-DN, 2 OCT, Gate 75%) on the MIDI FX clipboard,
    // and pasted into this slot on the first tick (the flash, the note and
    // UNDO held).
    std::optional<engine::MidiFxType> clipboard;
    std::optional<std::size_t> paste_at;
    // Issue #306: modulators in the bank (modulator, settings), their outputs
    // made up (as TrackFxDemo's).
    std::vector<std::pair<std::size_t, engine::ModulatorSettings>> modulators;
    // Issue #446: a clip on the track (C3 E3 G3 held over a bar, launched),
    // so PRINT shows; `print_armed`: PRINT armed (its cross and check).
    bool clip = false;
    bool print_armed = false;
};
// empty, n1, n2, n3, n4, arp, chord, armed, offset, off, bypass, latch, edit, add, replace,
// glide (GLIDE, then an ARP: the hint); issue #234: pasteadd (n2 with + ADD
// and an ARP on the clipboard: PASTE ARP first), pasteedit (edit with it:
// COPY, PASTE ARP), pasted (n3, the ARP pasted over slot 2's CHORD: the note
// beside it and UNDO), pasted4 (n4, pasted over slot 4: the note before it);
// issue #306: arpmod (an ARP on M9, a STEP), arpmodoff (on M3, OFF: resting);
// issue #446: print (an ARP and a clip: PRINT after + ADD), printarmed (PRINT
// armed), print4 (n4 and a clip: PRINT in + ADD's place).
[[nodiscard]] std::optional<MidiFxDemo> parse_midi_fx_demo(std::string_view name);
// The arp's steps for the demo (an UP-DN C3 E3 G3 2 OCT, 1/16 at 120 BPM).
void demo_midi_fx_steps(ViewState& state, std::size_t track, double now_ms);

} // namespace pun::ui
