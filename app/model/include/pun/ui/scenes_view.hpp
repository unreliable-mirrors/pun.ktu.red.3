// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The SCENES view (issue #88; ADR 0074, 0098-0100, 0107): the plain part,
// unit tested without a window. The app's ScenesComponent (app/src/ui/Scenes)
// draws it under the TRACKS row in SCENES (TAB).
//
// - The block is the ■ STOP row (44 px) and the scene grid under it, as wide
//   as the TRACKS row: its columns are the row's cells (152 px, the same x,
//   the same horizontal scroll), the launch column its fixed 192 px column
//   (under + ADD: STOP ALL and PUT in the ■ row).
// - Rows of 88 px (4 px apart), one per scene in the store's order, then the
//   + SCENE row; they scroll by whole rows (RowScroll). A playing or pending
//   scene, or the chain's next (issue #148), scrolled off pins a 22 px tab
//   to that edge of the launch column; no auto-scroll.
// - A cell: its clip's name, length and first bar as 16 steps, in the
//   column's (track's) colour; its state by shape: filled = sounding, the
//   armed 40% fill blinking = launch pending, fill alternating with a dashed
//   frame = stop pending, an inverted NEXT > line = being replaced, xN / LNK
//   tags = shared / linked, a double frame = recording, dashed + PUT = a PUT
//   target. A 5 px playhead along the bottom while it plays.
// - The launch column: the 60 x 88 play tile, the name, the follow line (the
//   length: "8 BARS", "AUTO 4 BARS"; ADR 0170; its TEMPO beside it, issue
//   #340), a status line (bars counted,
//   WAIT, the SONG CHAIN's STEP n, CHAIN NEXT and IN CHAIN ×N: issue #148).
// - Strips (a long press, 0052): the scene strip (name, length / AUTO,
//   TEMPO and RAMP (issue #340), quantize, + CHAIN, DUP, MOVE, the two-step
//   delete) and the cell strip (CHANGE CLIP / PICK CLIP, PUT, SHARE, the
//   clip's launch quantize, COPY, PASTE, the two-step REMOVE: issue #329),
//   each across the scene's row.
// - PUT mode: P held, or latched (a double tap, the tile): a tap on a cell points
//   it at the CLIP BAR's clip (one step of the set's UNDO, issue #460).
// - Actions (MIDI learn, the mapping): scene_launch_<n> (1-based in the
//   order), scene_slot_<n> (the rows on screen), scene_cell_<row>_<col>,
//   scene_stop_<n> (a track's ■ by position), scene_stop_all, scene_put,
//   scene_up, scene_down, scene_add, scene_tempo_down / up / now / off,
//   scene_ramp_down / up (issue #340). An empty cell's clip list (issue #328)
//   has its own: scene_list_<part> (scene_clip_list.hpp).
//
// Message thread only.

#include <pun/engine/scene.hpp>
#include <pun/ui/clip_bar.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/tracks_row.hpp>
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

namespace scenes {
inline constexpr int row_h = 88;          // 0074: 80 (a track cell) + 8
inline constexpr int row_gap = 4;
inline constexpr int row_pitch = row_h + row_gap;
inline constexpr int stop_h = 44;         // the ■ row (frame::stop_row_height)
inline constexpr int stop_gap = 8;        // between the ■ row and the grid
inline constexpr int play_w = 60;         // the ▶ tile
inline constexpr int tab_h = 22;          // a pinned tab
inline constexpr int steps = 16;          // the first bar's steps in a cell
inline constexpr int slot_keys = 8;       // Shift+1-8: the rows on screen
inline constexpr int line_h = 42;         // a strip's line (two in a row)
inline constexpr std::size_t name_max_shown = 14; // names cut with ... past this
} // namespace scenes

// ---------------------------------------------------------------------------
// Layout (block coordinates: the ■ row at y 0)

struct ScenesLayout {
    int width = 0;
    int height = 0;
    TracksRowLayout row; // the TRACKS row's geometry: the columns and the fixed column
    int columns = 0;     // cells on screen (the row's)
    Rect stop_all;       // the ■ row's fixed column: STOP ALL and PUT
    Rect put;
    Rect grid;           // under the ■ row: the rows
    int rows = 0;        // whole rows that fit (at least 1)
    int launch_x = 0;    // the launch column's left edge
};

[[nodiscard]] ScenesLayout layout_scenes(int width, int height) noexcept;
// The ■ tile of the column on screen `column`.
[[nodiscard]] Rect stop_rect(const ScenesLayout& layout, int column) noexcept;
// Row `row` on screen across the cells and the launch column (a strip's room).
[[nodiscard]] Rect scene_row_rect(const ScenesLayout& layout, int row) noexcept;
[[nodiscard]] Rect scene_cell_rect(const ScenesLayout& layout, int row, int column) noexcept;
[[nodiscard]] Rect launch_rect(const ScenesLayout& layout, int row) noexcept; // 192 x 88
[[nodiscard]] Rect play_rect(const ScenesLayout& layout, int row) noexcept;   // 60 x 88
[[nodiscard]] Rect info_rect(const ScenesLayout& layout, int row) noexcept;   // name, follow, status
[[nodiscard]] Rect pin_rect(const ScenesLayout& layout, bool top) noexcept;   // 192 x 22

// ---------------------------------------------------------------------------
// What the parts say

// "01" for index 0.
[[nodiscard]] std::string scene_number(std::size_t index);
// "1 BAR", "8 BARS".
[[nodiscard]] std::string bars_text(std::uint32_t bars);
// "GLOBAL", "BAR", "BEAT", "NOW" (the CLIP BAR's words; next_quantize is the CLIP BAR's).
[[nodiscard]] std::string quantize_text(engine::LaunchQuantize quantize);
// The follow line: the length, "8 BARS", "AUTO 4 BARS" (ADR 0170).
[[nodiscard]] std::string follow_text(const ViewModel::SceneRow& scene, const ViewModel::ScenesView& view);
// A scene's TEMPO (issue #340, ADR 0370): "140 BPM" (a jump), "TO 140 BPM"
// (a RAMP), empty without one.
[[nodiscard]] std::string scene_tempo_mark(const engine::SceneContents& contents);
// "02 VERSE A".
[[nodiscard]] std::string scene_title(const ViewModel::ScenesView& view, engine::SceneId scene);
// The scenes a clip is in, as SCENES numbers them (issue #368): "SC 02",
// one per scene in the order (a scene with the clip on several tracks once),
// a scene not in the store last as "SC ?".
[[nodiscard]] std::vector<std::string> scene_tags(const ViewModel::ScenesView& view,
                                                  const std::vector<engine::SceneSlot>& slots);

// The quantize point's distance in beats from the grid's last beat: bar
// (bpb - beat), beat 1, now 0.
[[nodiscard]] int beats_to_go(engine::LaunchQuantize quantize, const TransportView& transport) noexcept;

// ---------------------------------------------------------------------------
// The launch column

// next: the SONG CHAIN's next step (issue #148): a dashed frame, steady.
enum class ScenePlay : std::uint8_t { idle, playing, pending, next };

struct SceneRowLook {
    std::string number;       // "02"
    std::string name;
    std::string follow;       // "8 BARS", "AUTO 4 BARS"
    std::string tempo;        // "140 BPM", "TO 140 BPM" (issue #340); empty: none
    bool tempo_moves = false; // launching it changes the tempo (filled; else framed)
    std::string status;       // "HAND · BAR 3/8", "STEP 3 · BAR 5/16", "WAIT · NEXT BAR", "CHAIN NEXT", "IN CHAIN ×2"
    std::string status_next;  // playing: the status at the next bar, when it is known (prepared ahead, issue #150)
    bool status_dashed = false; // steady and dashed (nobody pressed it: CHAIN NEXT)
    bool status_dim = false;    // CHAIN NEXT while the chain is HELD ("NEXT ON RESUME")
    ScenePlay play = ScenePlay::idle;
    bool armed_fill = false;  // pending: the 40% fill, in the first half of the beat
    std::string play_text;    // "PLAYING", "3 TO GO", "NEXT"
    float progress = -1.0f;   // playing: bars counted of its length (0..1), -1: none
    friend bool operator==(const SceneRowLook&, const SceneRowLook&) = default;
};

// The scene the SONG CHAIN launches next (issue #148, ADR 0170, 0171): the
// position's next step (step or loop) while the chain plays; while HELD the
// step RESUME would play (on_resume). None when stopped, at the end, or for
// a step out of the view's range.
struct SceneChainNext {
    engine::SceneId scene = engine::no_scene;
    std::size_t step = 0;
    bool on_resume = false;
    friend bool operator==(const SceneChainNext&, const SceneChainNext&) = default;
};
[[nodiscard]] std::optional<SceneChainNext> chain_next_scene(const ViewModel::ChainView& chain,
                                                             const engine::ChainPositionEvent& position) noexcept;

// The launch column's row (issue #148: the status line). The status line's
// precedence, first that applies:
// 1. a launch waits: "WAIT · NEXT BAR" / "NEXT BEAT" / "NOW" (blinking);
//    the chain's cued step: "WAIT · STEP n";
// 2. it plays: launched by the chain (the playing step's scene, source
//    chain), "STEP n · BAR b/N" over the step's bars x repeat; else
//    "HAND · BAR b/N" over the scene's own count (HELD: the hand scene);
// 3. the chain launches it next: "CHAIN NEXT", dashed and steady; HELD:
//    "NEXT ON RESUME", dimmed;
// 4. in the chain: "IN CHAIN ×N" (`in_chain`: Engine::chain_steps_of);
// 5. "Q <quantize>".
// The chain is ViewModel::chain(), its position ViewState::chain.
[[nodiscard]] SceneRowLook scene_row_look(const ViewModel::ScenesView& view, std::size_t index, const ViewState& state,
                                          bool blink_on, const ViewModel::ChainView& chain, std::size_t in_chain);
// Without a chain.
[[nodiscard]] SceneRowLook scene_row_look(const ViewModel::ScenesView& view, std::size_t index, const ViewState& state,
                                          bool blink_on);

// ---------------------------------------------------------------------------
// A cell

enum class SceneCellKind : std::uint8_t {
    empty,        // a hairline at 20% and a dim + (invite: a dashed + CLIP; ADR 0362)
    clip,         // a solid frame
    playing,      // filled
    pending,      // the armed 40% fill blinking, the beats to go
    stop_pending, // filled and a dashed frame alternating on the beat
    replaced,     // filled, an inverted "NEXT > BASS_B" line
    recording,    // a double frame and ●
    put_target,   // dashed "+ PUT" and the clip that lands there
};

enum class SceneGlyph : std::uint8_t { none, play, wait, stop, rec };

struct SceneCellLook {
    SceneCellKind kind = SceneCellKind::empty;
    bool filled = false;      // drawn in the column's colour, text inverted
    bool dashed = false;      // the frame
    bool pending_fill = false;// the 40% fill (blink on)
    std::string name;
    std::string meta;         // "2 BARS", "1/2 · 2 BARS", "WAIT · 3 TO GO"
    std::string meta_next;    // sounding: the meta at the next bar (prepared ahead, issue #150)
    SceneGlyph glyph = SceneGlyph::none;
    std::string next;         // "NEXT > BASS_B" (replaced)
    std::string tag;          // "x3" (shared) or "LNK" (linked)
    bool tag_filled = false;  // LNK
    bool show_steps = false;
    std::array<bool, scenes::steps> steps{};
    std::uint32_t step_count = scenes::steps; // the first bar of the meter: 16 in 4/4, 12 in 3/4 (ADR 0323)
    float playhead = -1.0f;   // 0..1 across the bottom while it plays
    // Empty (ADR 0362): the newest scene's cells and the one under the
    // pointer show a dashed "+ CLIP" in the track's colour; the rest a dim +.
    bool invite = false;
    friend bool operator==(const SceneCellLook&, const SceneCellLook&) = default;
};

struct SceneCellContext {
    bool blink_on = false;    // the first half of the beat
    bool put = false;         // PUT mode
    engine::ClipId put_clip = engine::no_clip;
    // The cell under the pointer (ADR 0362: it invites a pick); npos: none.
    std::size_t hover_scene = static_cast<std::size_t>(-1);
    std::size_t hover_track = static_cast<std::size_t>(-1);
};

[[nodiscard]] SceneCellLook scene_cell_look(const ViewModel::ScenesView& view, std::size_t scene_index,
                                            std::size_t track, const ViewState& state, const SceneCellContext& context);

// The ■ tile of a track: lit while it plays, STOP WAIT (blink) while a stop
// waits; dim while idle.
struct StopLook {
    bool lit = false;
    bool waiting = false;
    friend bool operator==(const StopLook&, const StopLook&) = default;
};
[[nodiscard]] StopLook stop_look(const ViewModel::ScenesView& view, std::size_t track, const ViewState& state) noexcept;

// ---------------------------------------------------------------------------
// Scrolling: the pinned tabs

// next: the chain's next step (issue #148), steady and dashed; on_resume:
// HELD, the step RESUME plays (dimmed).
enum class ScenePinKind : std::uint8_t { playing, pending, next };
struct ScenePin {
    std::size_t index = 0;
    ScenePinKind kind = ScenePinKind::playing;
    bool on_resume = false;
    friend bool operator==(const ScenePin&, const ScenePin&) = default;
};
struct ScenePins {
    std::optional<ScenePin> top;
    std::optional<ScenePin> bottom;
};
// Scenes above the rows on screen pin to the top, below to the bottom;
// playing first, then pending, then next (a scene already playing or
// pending isn't pinned again as next).
[[nodiscard]] ScenePins scene_pins(const RowScroll& scroll, int rows, std::optional<std::size_t> playing,
                                   std::optional<std::size_t> pending, std::optional<std::size_t> next,
                                   bool next_on_resume = false);
// "02 VERSE A · PLAYING", "· WAIT", "· CHAIN NEXT", "· ON RESUME" (the arrow is drawn).
[[nodiscard]] std::string pin_text(const ViewModel::ScenesView& view, const ScenePin& pin);

// ---------------------------------------------------------------------------
// Scene edits (new contents from the strip's taps)

// Length - / +: whole bars of the set's meter (ADR 0323; from AUTO: from its
// length now, in bars), as many as fit in SceneContents::max_beats.
[[nodiscard]] engine::SceneContents with_length(engine::SceneContents contents, std::uint32_t length_now, int delta,
                                              std::uint32_t beats_per_bar = engine::clip_beats_per_bar);
// AUTO on (bars 0) or off (its length now).
[[nodiscard]] engine::SceneContents with_auto(engine::SceneContents contents, std::uint32_t length_now,
                                            std::uint32_t beats_per_bar = engine::clip_beats_per_bar);
[[nodiscard]] engine::SceneContents with_next_quantize(engine::SceneContents contents);
// TEMPO (issue #340): a BPM (20-300, to 0.01), none, or a step of 1 (fine:
// 0.1) from its own, or from the tempo playing now while it has none.
[[nodiscard]] engine::SceneContents with_tempo(engine::SceneContents contents, double bpm);
[[nodiscard]] engine::SceneContents without_tempo(engine::SceneContents contents);
[[nodiscard]] engine::SceneContents with_tempo_step(engine::SceneContents contents, double now_bpm, int direction, bool fine);
// RAMP: a bar less or more (OFF, 1-16); a tap on the value goes to the next
// of OFF, 1, 2, 4, 8, 16.
[[nodiscard]] engine::SceneContents with_ramp_step(engine::SceneContents contents, int delta);
[[nodiscard]] engine::SceneContents with_next_ramp(engine::SceneContents contents);

// What the scene strip's TEMPO and RAMP say. RAMP is dimmed while TEMPO is
// OFF (it does nothing then; its value is kept).
struct SceneTempoLook {
    std::string tempo; // "TEMPO 140", "TEMPO OFF"
    std::string ramp;  // "RAMP 4 BARS", "RAMP OFF"
    bool on = false;
    bool ramp_min = false, ramp_max = false;
    friend bool operator==(const SceneTempoLook&, const SceneTempoLook&) = default;
};
[[nodiscard]] SceneTempoLook scene_tempo_look(const engine::SceneContents& contents);
// What an edit, an undo or a redo did to them: "TEMPO 140", "TEMPO OFF",
// "RAMP 4 BARS", both ("TEMPO 140 · RAMP OFF"); empty: neither.
[[nodiscard]] std::string scene_tempo_change(const engine::SceneContents& before, const engine::SceneContents& after);

// ---------------------------------------------------------------------------
// The strips (row coordinates: the row is the scene's, 88 px tall)

struct SceneStripLayout {
    // Line 1
    // Issue #340 (ADR 0370): TEMPO - / value / + / USE NOW / OFF and RAMP - /
    // value / + on line 1; the launch quantize went to line 2.
    Rect name, len_minus, len, len_plus, auto_len;
    Rect tempo_minus, tempo, tempo_plus, tempo_now, tempo_off, ramp_minus, ramp, ramp_plus;
    // Line 2
    Rect quantize, chain, dup, move_up, move_down, del, done; // no UNDO / REDO (ADR 0481)
    Rect in_chain; // issue #147: "IN CHAIN ×3" beside the delete (when the scene is in the chain)
};
[[nodiscard]] SceneStripLayout layout_scene_strip(int width) noexcept;

// Line 1: the info and DONE. Line 2 (issue #329, ADR 0362): CHANGE CLIP /
// PICK CLIP first, then PUT, SHARE, Q, COPY, PASTE and the two-step REMOVE
// (was CLEAR; its two halves 66 px each). Every part at least 44 x 42.
struct CellStripLayout {
    Rect info;    // scene, track, clip, length, uses
    Rect change, put, share, quantize, copy, paste, remove, done;
};
[[nodiscard]] CellStripLayout layout_cell_strip(int width) noexcept;

// What the cell strip's words say (issue #329, ADR 0362). A full cell:
// CHANGE CLIP (opens the clip list with the cell's clip marked IN THIS CELL
// NOW) and REMOVE (the two steps, one scene undo step). An empty cell: PICK
// CLIP (the list, as a tap on the cell), REMOVE dimmed.
struct CellStripLook {
    bool full = false;
    engine::ClipId clip = engine::no_clip; // the cell's clip (the list's `current`)
    std::string change;                    // "CHANGE CLIP" / "PICK CLIP"
    std::string remove = "REMOVE";
    bool remove_available = false;
    friend bool operator==(const CellStripLook&, const CellStripLook&) = default;
};
[[nodiscard]] CellStripLook cell_strip_look(const ViewModel::ScenesView& view, engine::SceneId scene, std::size_t track);

// "SCENE 04 DROP · T02 · BASS_DROP · 4 BARS · USED BY 2".
[[nodiscard]] std::string cell_info(const ViewModel::ScenesView& view, engine::SceneId scene, std::size_t track,
                                    const std::string& track_label);

// ---------------------------------------------------------------------------
// MIDI learn and the mapping

enum class SceneActionKind : std::uint8_t {
    launch,    // scene_launch_<n>: 1-based in the order (pads: a set list)
    slot,      // scene_slot_<n>: the row n on screen (Shift+1-8)
    cell,      // scene_cell_<row>_<col>: on screen (pad grids)
    stop,      // scene_stop_<n>: a track's ■ by its position on the row
    stop_all,  // scene_stop_all (Ctrl+.)
    put,       // scene_put: latches PUT
    up,        // scene_up / scene_down: scroll a row
    down,
    add,       // scene_add: + SCENE (Ctrl+I)
    // Issue #340: the open scene strip's scene, else the one playing.
    tempo_down, // scene_tempo_down / scene_tempo_up: 1 BPM
    tempo_up,
    tempo_now,  // scene_tempo_now: USE NOW
    tempo_off,  // scene_tempo_off
    ramp_down,  // scene_ramp_down / scene_ramp_up: a bar
    ramp_up,
};
inline constexpr std::size_t scene_action_kinds = static_cast<std::size_t>(SceneActionKind::ramp_up) + 1;

struct SceneAction {
    SceneActionKind kind = SceneActionKind::launch;
    int n = 0;
    int m = 0; // cell: the column
    friend bool operator==(const SceneAction&, const SceneAction&) = default;
};

[[nodiscard]] std::string scene_action_name(const SceneAction& action);
[[nodiscard]] std::optional<SceneAction> parse_scene_action(std::string_view name);

// ---------------------------------------------------------------------------
// Debug (--demo-scenes=<state>): scenes and clips in the engine, the tracks'
// clips and launches in the polled view and the view state.

struct ScenesDemo {
    std::string name;
    bool scenes = true;        // false: none (only + SCENE)
    int playing = -1;          // the scene playing (index), -1: none
    int pending = -1;          // a scene launch waiting
    bool cells = false;        // a cell launched alone, one waiting, one recording
    int scroll_rows = 0;
    int scroll_cells = 0;
    bool put = false;          // PUT latched with a clip in the CLIP BAR
    int strip_scene = -1;      // the scene strip open on this scene
    int cell_strip_scene = -1; // the cell strip open on (scene, cell_strip_track)
    int cell_strip_track = 1;  // its engine track (cellstripempty: DROP's empty T05)
    // Issue #328 (ADR 0362): an empty scene added last (the newest: its
    // cells invite a pick), and the clip list open on a cell.
    bool new_scene = false;
    int pick_scene = -1;       // the list open on this scene's cell (-1: none)
    int pick_track = 1;        // its engine track; -1: the row's last empty cell on screen
    int pick_cursor = 0;       // the controller's cursor
    // Issue #330: HEAR running on the cursor's row of the open list, on CUE
    // or on MAIN.
    bool pick_hear = false;
    bool hear_on_cue = true;
    // Issue #340: scenes with TEMPO and RAMP, and the tempo playing.
    bool tempo = false;        // BUILD, DROP, BREAK, VERSE B, DROP 2 have one
    double tempo_now = 120.0;  // the scene's that plays
    double ramp_to = 0.0;      // the tempo moves to this from tempo_now, over and over (0: no ramp)
};
// empty, grid, playing, pending, cell, scrolled, put, strip, cellstrip (on
// DROP's T02: CHANGE CLIP, REMOVE), cellstripempty (on DROP's empty T05:
// PICK CLIP, REMOVE dimmed; issue #329), pick (the list on the newest scene's T02, opening upward), pickedge (on
// OUTRO's last empty cell on screen: right-aligned at 1280), hear (pick with
// HEAR playing on CUE on the cursor's row), hearmain (the same on MAIN),
// tempo (issue #340: scenes with a TEMPO, BUILD ramping from 120 to 140),
// tempodown (BREAK ramping down to 96), temposcene (DROP playing at its 140,
// the set at 120), tempostrip (the strip open on BREAK, TEMPO and RAMP on),
// tempostripoff (on VERSE A, TEMPO OFF, while DROP plays).
[[nodiscard]] std::optional<ScenesDemo> parse_scenes_demo(std::string_view name);
// Clips and scenes into the engine (through the view model), and the CLIP
// BAR's clip for PUT: the clip ids made.
struct ScenesDemoSetup {
    std::vector<engine::ClipId> clips;
    std::vector<engine::SceneId> scenes;
    engine::ClipId put_clip = engine::no_clip;
};
ScenesDemoSetup demo_scenes_setup(ViewModel& model, const ScenesDemo& demo);
// The polled view's track clips and launch state for the demo.
void demo_scenes_view(ViewModel::ScenesView& view, const ScenesDemo& demo, const ScenesDemoSetup& setup);
// The view state: transport, the tracks' clips and steps, the playing scene's
// position, from the time.
void demo_scenes_state(ViewState& state, const ViewModel::ScenesView& view, const ScenesDemo& demo, double now_ms);

} // namespace pun::ui
