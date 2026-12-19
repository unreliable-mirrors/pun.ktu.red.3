// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The TRACKS row's logic (issue #80; ADR 0052, 0074, 0021): plain code
// behind the row both views share, unit tested without a window. The app's
// TracksRowComponent (app/src/ui) draws it and wires it to the view model.
//
// - TrackList: which of the engine's 16 tracks are on the row, in which
//   order, with their names and colours (+ ADD enables the next one; delete
//   takes it off; MOVE swaps neighbours). Positions are what the row shows
//   (01, 02, ...); each maps to an engine track.
// - Layout: 152 x 80 cells with 6 px gaps, as many whole cells as fit
//   beside the fixed + ADD column (192 px, over the scene launch column,
//   0074), the 8 px position bar under them; at any width. Each cell's
//   MUTE/SOLO button in its top right corner (issue #290, ADR 0332).
// - RowScroll: scrolling by whole cells, bringing a track into view with
//   the fewest cells, the pinned tab for a selected track off screen.
// - cell_look(): what a cell shows for a track's engine state (frame by
//   state class, the state line, the meter and its source tag).
// - HoldLatch: a mode held (a key) or latched (a double tap, a tile); SCENES'
//   PUT (0119). The row's MUTE MODE and SOLO MODE are gone (ADR 0332).
// - Row actions: the names MIDI learn binds (track_select_3, track_add...).
// - NameTyping: typing a track's name (Ctrl+R, the edit strip's Name).
// - The edit strip's layout at any width.
//
// Message thread only.

#include <pun/engine/engine.hpp> // Engine::DuplicateError (issue #233)
#include <pun/engine/input_mapping.hpp> // drop_mode_actions (ADR 0332)
#include <pun/engine/track.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/view_state.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

namespace tracks {
inline constexpr int cell_w = 152;      // 0052
inline constexpr int cell_h = 80;
inline constexpr int gap = 6;           // between cells (the scene grid's columns too, 0074)
inline constexpr int pitch = cell_w + gap;
inline constexpr int stripe_h = 6;      // the colour stripe
inline constexpr int bar_h = 8;         // the position bar under the cells (0101: 88 = 80 + 8)
inline constexpr int fixed_w = 192;     // + ADD, over the scene launch column (0074)
// SCENES' + SCENE and CAPTURE share the launch column's width (0119).
inline constexpr int add_w = 120;
inline constexpr int side_w = fixed_w - add_w - gap; // 66
// The cell's MUTE/SOLO button (ADR 0332): the top right corner, a stage hit
// target (at least 44 x 44; the stripe is part of it), the box drawn under
// the stripe.
inline constexpr int button_w = 50;
inline constexpr int button_h = 50;
inline constexpr int pin_w = 44;        // the pinned tab of a selected track off screen (0052)
inline constexpr std::size_t colours = 8;   // 0052's palette; more tracks repeat it
inline constexpr std::size_t slot_keys = 8; // keys 1-8, SLOT 1-8: the cells on screen
inline constexpr int meter_segments = 8;
inline constexpr std::size_t name_max = 16; // a name shows cut with ... past 13 characters
} // namespace tracks

// ---------------------------------------------------------------------------
// The tracks on the row

class TrackList {
public:
    // `engine_tracks`: how many the engine has (16, capped at max_tracks).
    // The row starts with `initial` of them, engine tracks 0, 1, ... in order.
    explicit TrackList(std::size_t engine_tracks = max_tracks, std::size_t initial = 1);

    [[nodiscard]] std::size_t count() const noexcept { return order_.size(); }
    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] bool full() const noexcept { return order_.size() >= capacity_; }

    // Position on the row (0-based) to engine track, and back.
    [[nodiscard]] std::size_t engine_track(std::size_t position) const noexcept;
    [[nodiscard]] std::optional<std::size_t> position_of(std::size_t engine_track) const noexcept;

    // + ADD: the lowest engine track not on the row goes at the end, in the
    // first palette colour no track on the row uses (else the next in turn).
    // Its position, or nothing when all are on.
    std::optional<std::size_t> add();
    // Puts a given engine track at the end (a track selected from elsewhere).
    std::optional<std::size_t> enable(std::size_t engine_track);
    // DUPLICATE (issue #233, ADR 0268): the lowest engine track not on the
    // row (the one add() would take), or nothing when all are on.
    [[nodiscard]] std::optional<std::size_t> free_track() const noexcept;
    // Puts `engine_track` (not on the row yet) right after `position`, in the
    // first palette colour no track on the row uses (as add()). Its
    // position, or nothing (on the row already, out of range).
    std::optional<std::size_t> insert_after(std::size_t position, std::size_t engine_track);
    // Takes the track at `position` off the row (its name goes too).
    bool remove(std::size_t position);
    // MOVE ◀ ▶: swaps with the neighbour (-1 / +1). The new position, or
    // nothing at an end.
    std::optional<std::size_t> move(std::size_t position, int direction);
    // Issue #458: the engine tracks left to right; and the row as an undo
    // leaves it (tracks past the capacity or repeated are left out; a track
    // taken off loses its name, as remove).
    [[nodiscard]] const std::vector<std::size_t>& order() const noexcept { return order_; }
    void set_order(const std::vector<std::size_t>& order);

    // Name: a rename, or "TRACK NN" (its position) until renamed. An empty
    // rename goes back to the default.
    void rename(std::size_t engine_track, std::string name);
    [[nodiscard]] std::string name(std::size_t position) const;
    [[nodiscard]] bool renamed(std::size_t engine_track) const noexcept;
    [[nodiscard]] const std::string& custom_name(std::size_t engine_track) const noexcept;

    void set_colour(std::size_t engine_track, std::uint8_t colour) noexcept;
    [[nodiscard]] std::uint8_t colour(std::size_t engine_track) const noexcept;
    [[nodiscard]] std::uint8_t colour_at(std::size_t position) const noexcept
    {
        return colour(engine_track(position));
    }

    // Changes with every change (for repainting).
    [[nodiscard]] std::uint32_t serial() const noexcept { return serial_; }
    // Issue #140: becomes `other` (an opened set's row); the serial moves on
    // from this one's, so whatever watches it sees a change.
    void replace(TrackList other) noexcept
    {
        const std::uint32_t before = serial_;
        *this = std::move(other);
        serial_ += before + 1u;
    }

private:
    [[nodiscard]] std::uint8_t free_colour() const noexcept;

    std::size_t capacity_;
    std::vector<std::size_t> order_;
    std::array<std::string, max_tracks> names_{};
    std::array<std::uint8_t, max_tracks> colours_{};
    std::uint32_t serial_ = 0;
};

// "05" for position 4.
[[nodiscard]] std::string track_number(std::size_t position);
// Cut to `max` characters with "..." when longer (0052: names cut at 13).
[[nodiscard]] std::string cut_name(const std::string& name, std::size_t max = 13);

// DUPLICATE (issue #233, ADR 0268, 0269).
// - The copy's name: the name of the track at `position` plus " 2" (" 3",
//   ... while a track on the row has that name), the base cut (and its
//   trailing spaces dropped) so the whole fits in 16 characters.
// - The notes: "BASS DUPLICATED · MUTED", plus " · 2 MODULATIONS NOT
//   COPIED" when assignments found no room; "16 TRACKS IN USE" with every
//   engine track on the row; the engine's refusals ("CAN'T DUPLICATE WHILE
//   RECORDING"; queue_full: the copy may be partial).
[[nodiscard]] std::string duplicate_name(const TrackList& list, std::size_t position);
[[nodiscard]] std::string duplicate_note(const std::string& name, std::size_t mod_dropped);
[[nodiscard]] std::string tracks_in_use_note(const TrackList& list);
[[nodiscard]] std::string duplicate_refusal(engine::Engine::DuplicateError error);

// ---------------------------------------------------------------------------
// Layout (in the row's own coordinates; the row is the column's width x 88)

struct TracksRowLayout {
    int width = 0;
    int visible = 0;    // whole cells that fit
    Rect cells;         // the area the cells scroll in (visible cells wide)
    Rect position_bar;  // under the cells, as wide
    Rect add;           // + ADD: the whole fixed column (ADR 0332: the modes' room)
};

[[nodiscard]] TracksRowLayout layout_tracks_row(int width) noexcept;
// The cell in slot `slot` (0: the leftmost on screen).
[[nodiscard]] Rect cell_rect(const TracksRowLayout& layout, int slot) noexcept;
// A cell's MUTE/SOLO button (ADR 0332), in the cell's own coordinates: a
// tap there cycles the track's state; the rest of the cell selects.
[[nodiscard]] Rect cell_button_rect() noexcept;
// The box drawn for it (under the stripe), in the cell's coordinates.
[[nodiscard]] Rect cell_button_box() noexcept;

// ---------------------------------------------------------------------------
// Scrolling by whole cells

enum class PinSide : std::uint8_t { none, left, right };

class RowScroll {
public:
    [[nodiscard]] std::size_t offset() const noexcept { return offset_; }
    // Keeps the offset in range for `count` tracks with `visible` cells.
    void clamp(std::size_t count, int visible) noexcept;
    // By `cells` (negative: left), clamped. True when it moved.
    bool scroll(int cells, std::size_t count, int visible) noexcept;
    // The fewest whole cells that bring `position` on screen, landing it at
    // the near edge (0052: a jump, never a half cell). True when it moved.
    bool bring_into_view(std::size_t position, std::size_t count, int visible) noexcept;
    void set_offset(std::size_t offset, std::size_t count, int visible) noexcept;

    [[nodiscard]] bool on_screen(std::size_t position, int visible) const noexcept;
    // Where the selected track's tab pins (none while it is on screen).
    [[nodiscard]] PinSide pin(std::size_t selected, std::size_t count, int visible) const noexcept;

private:
    std::size_t offset_ = 0;
};

// The position bar: one segment per track across the bar, in its colour;
// on screen solid, off screen 40%; the selected one twice as tall.
struct BarSegment {
    Rect r;
    std::size_t position = 0;
    bool on_screen = true;
    bool selected = false;
};
[[nodiscard]] std::vector<BarSegment> position_bar(const TracksRowLayout& layout, std::size_t count,
                                                   const RowScroll& scroll, std::size_t selected);
// The track under x on the bar (row coordinates), if any.
[[nodiscard]] std::optional<std::size_t> position_at(const TracksRowLayout& layout, std::size_t count, int x) noexcept;

// ---------------------------------------------------------------------------
// What a cell shows (0052's canvas, board 1)

enum class CellFrame : std::uint8_t {
    dashed,  // no sound yet (empty, or listening)
    solid,   // a sound
    doubled, // recording a MIDI clip (or armed to), in the track's own colour
    dotted,  // the source is lost (its channel isn't on the device)
    error,   // red: something failed (a take that could not be copied)
};

enum class CellGlyph : std::uint8_t {
    none,
    play, // ▶ a clip playing
    wait, // ▷ a clip launch pending
    rec,  // ● recording, or REC armed
    stop, // ■ a stop pending
};

struct CellContext {
    bool selected = false;
    bool blink_on = false;       // the first half of the beat (0021: hard on / off)
    int input_channels = -1;     // the device's active inputs (-1: unknown)
    bool any_solo = false;       // some track is soloed (ViewState::any_solo)
};

struct CellLook {
    CellFrame frame = CellFrame::dashed;
    int frame_px = 1;           // 4 while STOP ARMED blinks on, and for the double frame
    bool stripe = true;         // the colour stripe (off in STOP ARMED's off half)
    bool selected = false;      // filled: the only filled cell in the row
    CellGlyph glyph = CellGlyph::none;
    std::string state;          // NO SOURCE, LISTENING, ARMED, IDLE F#2, CLIP_012 05/16, REC, MUTED...
    std::string state_next;     // a playing clip: the state at the next step (prepared ahead, issue #150)
    bool state_alarm = false;   // the red inverted state line (an error)
    bool state_lavender = false;// NO SIGNAL: lavender, not red
    int beats = 0;              // the countdown squares (ARMED): how many
    int beats_lit = 0;          // and how many are filled (beats left)
    bool meter = true;          // false: no meter (empty, no signal)
    bool meter_source = false;  // the meter shows the source (no sound yet), not the output
    int meter_lit = 0;          // 0..8 segments
    bool meter_over = false;    // the last segment red: over 0 dB
    bool meter_hollow = false;  // muted: the signal is there but not reaching MAIN
    std::string hint;           // where there is no meter: TAP · SET SOURCE, - - - - -
    std::string source_tag;     // IN 1-2, IN 3, MST; empty for none
    bool source_lost = false;   // the tag gets ∅
    bool muted = false;         // the engine's mute (the hollow meter, MUTED)
    bool soloed = false;        // the engine's solo (issue #177)
    // The MUTE/SOLO button (ADR 0332): empty (OFF), a filled M or a filled
    // S; both on shows M.
    MuteSolo button = MuteSolo::off;
    // Silenced by another track's solo (some track soloed, not this one, and
    // it is not muted): the cell and its meter dim, never red (ADR 0203).
    bool solo_dim = false;
    friend bool operator==(const CellLook&, const CellLook&) = default;
};

[[nodiscard]] CellLook cell_look(const TrackView& track, const CellContext& context);
// ADR 0203's dim rule: some track soloed, not this one, and not muted.
[[nodiscard]] bool solo_silenced(const TrackView& track, bool any_solo) noexcept;

// Lit segments for a peak (linear): -48, -36, -24, -18, -12, -6, -3 and
// over 0 dB; the 8th is the red one.
[[nodiscard]] int meter_segments_lit(float peak) noexcept;
// "IN 1-2", "IN 3", "MST", "" (none). Channels count from 1.
[[nodiscard]] std::string source_text(const engine::TrackSource& source);
// An input source whose channels the device doesn't have (inputs known).
[[nodiscard]] bool source_lost(const engine::TrackSource& source, int input_channels) noexcept;
// "CLIP_012" for clip 12.
[[nodiscard]] std::string clip_text(std::uint32_t clip);

// The sources the edit strip offers, in order: NONE, each input and each
// neighbouring pair of the device's inputs (at least 2), MST.
[[nodiscard]] std::vector<engine::TrackSource> source_choices(int input_channels);
// The next choice after `current` (wrapping; an unknown one goes to the first).
[[nodiscard]] engine::TrackSource next_source(const engine::TrackSource& current, int input_channels);

// ---------------------------------------------------------------------------
// A mode held or latched (0052's MUTE MODE gesture, now SCENES' PUT, 0119):
// hold the key, or latch it (a double tap, or the tile); a press while
// latched unlatches it.

class HoldLatch {
public:
    static constexpr double double_tap_ms = 400.0;

    void key_down(double now_ms) noexcept;
    void key_up(double now_ms) noexcept;
    void toggle_latch() noexcept; // the tile, a learned control
    void exit() noexcept;

    [[nodiscard]] bool active() const noexcept { return held_ || latched_; }
    [[nodiscard]] bool latched() const noexcept { return latched_; }
    [[nodiscard]] bool held() const noexcept { return held_; }

private:
    bool held_ = false;
    bool latched_ = false;
    bool was_latched_ = false; // latched when this press began: the press unlatches
    double last_down_ms_ = -1.0e9;
};

// ---------------------------------------------------------------------------
// Row actions (MIDI learn and the mapping's "app" actions, as the bar's)

enum class RowActionKind : std::uint8_t {
    select,       // SELECT NN: absolute, by position (pads)
    mute,         // MUTE NN: toggles the mute
    solo,         // SOLO NN (issue #177): toggles the solo
    mute_solo,    // MUTE/SOLO NN (issue #290, ADR 0332): cycles, as the cell's button
    slot,         // SLOT 1-8: the cells on screen (8-pad controllers with banks)
    prev,         // [
    next,         // ]
    scroll_left,  // Shift+[ : 8 cells
    scroll_right, // Shift+]
    add,          // + ADD, Ctrl+T
    mute_selected,// Ctrl+M
    edit,         // the selected track's edit strip
    duplicate,    // DUPLICATE the selected track, Ctrl+D (issue #233)
};

struct RowAction {
    RowActionKind kind = RowActionKind::select;
    int n = 0; // 1-based track position or slot, for select, mute, solo, mute_solo and slot
    friend bool operator==(const RowAction&, const RowAction&) = default;
};

// "track_select_3", "track_mute_12", "track_solo_12", "track_mute_solo_12",
// "track_slot_1", "track_prev", "track_next", "track_scroll_left",
// "track_scroll_right", "track_add", "track_mute_selected", "track_edit",
// "track_duplicate". "track_mute_mode" and "track_solo_mode" are gone (ADR
// 0332): they don't parse.
[[nodiscard]] std::string row_action_name(const RowAction& action);
[[nodiscard]] std::optional<RowAction> parse_row_action(std::string_view name);

// ADR 0332: drops a mapping's bindings to the removed MUTE MODE and SOLO
// MODE ("track_mute_mode", "track_solo_mode"). Returns how many went (0:
// the mapping is as it was).
std::size_t drop_mode_actions(engine::Mapping& mapping);

// ---------------------------------------------------------------------------
// Typing a name (Ctrl+R, or a tap on Name): starts from the current name;
// upper case A-Z, 0-9, space, _ - . #, at most 16 characters. Enter keeps
// it (empty: back to the default), Esc drops it.

class NameTyping {
public:
    void begin(std::string current);
    bool key(char c); // false when refused
    void backspace() noexcept;
    [[nodiscard]] std::string commit(); // ends it; the typed name, trimmed
    void cancel() noexcept;

    [[nodiscard]] bool active() const noexcept { return active_; }
    [[nodiscard]] const std::string& text() const noexcept { return text_; }

private:
    bool active_ = false;
    std::string text_;
};

// ---------------------------------------------------------------------------
// The edit strip (0052): the row turns into the track's controls, in the
// row's own height: DONE, Name, Colour (8 swatches where they fit, else
// one tile that cycles), Source, Monitor, MUTE/SOLO (ADR 0332: one button
// for the two), Move ◀ ▶, DUPLICATE (issue #233), two-step delete.

struct EditStripLayout {
    Rect done;
    Rect name;
    bool swatches = false;           // the 8 swatches; else `colour` cycles
    Rect colour;
    std::array<Rect, tracks::colours> swatch{};
    Rect source;
    Rect monitor;
    Rect mute_solo;                  // ADR 0332: OFF / MUTE / SOLO
    Rect move_left;
    Rect move_right;
    Rect dup;                        // DUPLICATE (issue #233)
    Rect del;                      // two 44 px cells (bin; then cross and check)
    int label_y = 0;                 // the labels' line, above the controls
};

[[nodiscard]] EditStripLayout layout_edit_strip(int width, int height) noexcept;

// ---------------------------------------------------------------------------
// Debug (--demo-tracks): 14 tracks in every state the row shows (playing,
// recording, STOP ARMED, muted, listening, source lost, error, empty,
// launch and stop pending, analyzing, idle), with moving meters, written
// over the state after each update. Not engine state: for snapshots and
// the frame timing only.

inline constexpr std::size_t demo_track_count = 14;
[[nodiscard]] const char* demo_track_name(std::size_t track) noexcept;
void demo_track_states(ViewState& state, double now_ms);
// --demo-solo (issue #177): on top of the demo, tracks 01 and 04 soloed, for
// snapshots and the frame timing.
void demo_solo_states(ViewState& state) noexcept;

} // namespace pun::ui
