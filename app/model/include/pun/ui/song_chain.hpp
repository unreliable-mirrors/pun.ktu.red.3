// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The SONG CHAIN strip (issue #146; ADR 0074, 0170, 0171): the plain part,
// unit tested without a window. The app's ChainComponent (app/src/ui/Chain)
// draws it as CONTEXT (F1) in SCENES, in the bottom row.
//
// - The line (64, and the top of 220 / 400): ▶ CHAIN (■ while the chain
//   plays), NOW · NEXT, a map of the whole song (every step a block as long
//   as its bars, the playhead at the bars played), the time (elapsed / total
//   in bars, and in m:ss at the tempo now), LOOP, RESUME with HELD (only
//   while HELD), HEIGHT.
// - 220 and 400: the step tiles under the line, as
//   wide as they play (24 px a bar: bars x repeat; at least 44 px, a target),
//   with the step's number, its scene's name, its length (◆ when the length
//   or repeat differs from the default) and, in the playing tile, the bar
//   cells as the playhead. The cued step is dashed with the 40% fill; the
//   step after the playing one is dashed (CHAIN NEXT). The strip scrolls by
//   drag or wheel, and follows the playing step (a hand scroll waits for the
//   next step).
// - At 400 (issue #147) a tap on a tile selects it, and the step edit strip
//   and the + SCENE picker are under the tiles (see "Editing at 400").
// - At 64 and 220 a tap on a step (a tile, or its block in the map) jumps to it on the
//   next bar line while the chain plays, and plays the chain from it when
//   stopped.
// - The empty chain: "+ CHAIN ON A SCENE ADDS IT", ▶ CHAIN greyed.
//
// Message thread only.

#include <pun/engine/chain.hpp>
#include <pun/engine/event.hpp>
#include <pun/engine/tempo_map.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/view_model.hpp>
#include <pun/ui/view_state.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

namespace chain {
inline constexpr int bar_px = 24;      // 0074: a bar is 24 px
inline constexpr int tile_min_w = 44;  // a target (0019's stage rules)
inline constexpr int tile_gap = 4;
inline constexpr int line_h = 44;
inline constexpr int gap = 4;          // between the line's parts
inline constexpr int pad = 8;          // above the line and under the strip (220, 400)
inline constexpr int play_w = 112;
inline constexpr int time_w = 168;
inline constexpr int loop_w = 96;
inline constexpr int resume_w = 128;
inline constexpr int height_w = 44;
inline constexpr int step_w = 136;     // + STEP / ▶ FROM SEL (issue #147)
inline constexpr int export_w = 104;   // EXPORT (issue #160): opens the panel upward
inline constexpr int now_min_w = 220;
inline constexpr int now_max_w = 420;
inline constexpr int map_min_w = 120;  // narrower: no map, NOW · NEXT takes it
inline constexpr int follow_margin = 48;
inline constexpr int cells_h = 24;     // the bar cells' row at a tile's bottom
inline constexpr const char* empty_hint = "+ CHAIN ON A SCENE ADDS IT";
} // namespace chain

// ---------------------------------------------------------------------------
// What each step plays

// Each step's bars x repeat. The playing step's from the event (its AUTO
// length as taken when it started).
[[nodiscard]] std::vector<std::uint32_t> chain_spans(const ViewModel::ChainView& chain,
                                                     const engine::ChainPositionEvent& position);
// Whether the event's step is step `index` of the chain now (by id).
[[nodiscard]] bool chain_playing_step(const ViewModel::ChainView& chain, const engine::ChainPositionEvent& position,
                                      std::size_t index) noexcept;
// The playing step's index (none: stopped, or a start cued).
[[nodiscard]] std::optional<std::size_t> chain_playing_index(const ViewModel::ChainView& chain,
                                                             const engine::ChainPositionEvent& position) noexcept;
// The cued step's index (a launch waits for the bar line).
[[nodiscard]] std::optional<std::size_t> chain_cued_index(const ViewModel::ChainView& chain,
                                                          const engine::ChainPositionEvent& position) noexcept;
// The step after the playing one, not cued (CHAIN NEXT: dashed, steady).
[[nodiscard]] std::optional<std::size_t> chain_next_index(const ViewModel::ChainView& chain,
                                                          const engine::ChainPositionEvent& position) noexcept;

// The chain's bars: the event's while it plays, else the sum of the spans.
[[nodiscard]] std::uint32_t chain_total_bars(std::span<const std::uint32_t> spans,
                                             const engine::ChainPositionEvent& position) noexcept;
// The bars played (0 while stopped).
[[nodiscard]] std::uint32_t chain_elapsed_bars(const engine::ChainPositionEvent& position) noexcept;

// ◆: the step's length differs from its scene's (`scene_bars`, AUTO now)
// or it repeats.
[[nodiscard]] bool chain_step_overridden(const ViewModel::ChainStepRow& row, std::uint32_t scene_bars) noexcept;

// ---------------------------------------------------------------------------
// Texts

// "01" for index 0.
[[nodiscard]] std::string chain_step_number(std::size_t index);
// The step's scene's name ("SCENE 03" for an unnamed one, by its place in
// the order; "GONE" when the scene is gone).
[[nodiscard]] std::string chain_step_name(const ViewModel::ChainView& chain, const ViewModel::ScenesView& scenes,
                                          std::size_t index);
// "8 BARS", "4 BARS × 2".
[[nodiscard]] std::string chain_step_meta(std::uint32_t bars, std::uint32_t repeat);
// "0:00", "2:08", "61:04": `seconds` rounded down.
[[nodiscard]] std::string clock_text(double seconds);

struct ChainTimeText {
    std::string bars;  // "BAR 012 / 128" (elapsed padded to the total's digits)
    std::string clock; // "0:24 / 4:16"
    friend bool operator==(const ChainTimeText&, const ChainTimeText&) = default;
};
// `timeline`: the chain's (ViewModel::chain_timeline; issue #339: its
// scenes' tempos and ramps are in it), in bars of `beats_per_bar`.
[[nodiscard]] ChainTimeText chain_time_text(std::uint32_t elapsed, std::uint32_t total,
                                            const engine::SongTimeline& timeline, std::uint32_t beats_per_bar);

// What the NEXT line ends with: a step, END (STOP), or LOOP (the glyph is drawn).
enum class ChainNextGlyph : std::uint8_t { none, step, end, loop };

struct ChainNowNext {
    std::string now;   // "NOW · 03 VERSE A", "CHAIN · 40 STEPS", "CUED", the empty hint
    std::string next;  // "NEXT · 04 DROP", "NEXT · END", "NEXT · LOOP", "FROM · 01 INTRO"
    ChainNextGlyph glyph = ChainNextGlyph::none;
    bool held = false; // NOW says HELD
    bool empty = false;
    friend bool operator==(const ChainNowNext&, const ChainNowNext&) = default;
};
[[nodiscard]] ChainNowNext chain_now_next(const ViewModel::ChainView& chain, const ViewModel::ScenesView& scenes,
                                          const engine::ChainPositionEvent& position);

// ---------------------------------------------------------------------------
// Layout (the bottom row's content, block coordinates)

struct ChainLineLayout {
    // resume empty unless HELD; map empty when narrow. step (issue #147): + STEP
    // at 64 and 220, ▶ FROM SEL at 400.
    // export_ (issue #160): EXPORT, between the step slot and LOOP.
    Rect play, now, map, time, loop, resume, height, step, export_;
};
[[nodiscard]] ChainLineLayout layout_chain_line(int width, int y, bool held) noexcept;

struct ChainLayout {
    int width = 0;
    BottomHeight height = BottomHeight::normal;
    ChainLineLayout line;
    Rect strip; // the tiles' viewport (empty at 64)
};
[[nodiscard]] ChainLayout layout_chain(int width, BottomHeight height, bool held) noexcept;

// A tile or a map block: along x (content coordinates from 0).
struct ChainSpan {
    int x = 0;
    int w = 0;
    [[nodiscard]] constexpr int right() const noexcept { return x + w; }
    friend bool operator==(const ChainSpan&, const ChainSpan&) = default;
};

// The tiles: 24 px a bar (at least 44), 4 px apart.
[[nodiscard]] std::vector<ChainSpan> layout_chain_tiles(std::span<const std::uint32_t> spans);
[[nodiscard]] int chain_content_width(std::span<const ChainSpan> tiles) noexcept;
// Bar cell `index` of `cells` in a tile (content coordinates, 2 px apart).
[[nodiscard]] ChainSpan chain_bar_cell(const ChainSpan& tile, std::uint32_t cells, std::uint32_t index) noexcept;
// The tile under content x (none: a gap or past the end).
[[nodiscard]] std::optional<std::size_t> chain_tile_at(std::span<const ChainSpan> tiles, int x) noexcept;

// The map: every step in proportion to its bars across `width` (at least
// 1 px each; 1 px apart when there are 6 px or more a step).
[[nodiscard]] std::vector<ChainSpan> layout_chain_map(std::span<const std::uint32_t> spans, int width);
// The playhead's x in the map (bars played of the total).
[[nodiscard]] int chain_map_playhead(std::uint32_t elapsed, std::uint32_t total, int width) noexcept;
// The step whose block is nearest x (a tap; none for the empty chain).
[[nodiscard]] std::optional<std::size_t> chain_map_step_at(std::span<const ChainSpan> blocks, int x) noexcept;

// Scrolling (pixels): kept within the content.
[[nodiscard]] int clamp_chain_scroll(int offset, int content, int viewport) noexcept;
// The offset that keeps `tile` in view, or, for a tile wider than the view,
// `focus` (the playing bar cell, content coordinates). Unchanged while it
// is in view (48 px from either edge); otherwise it goes a quarter of the
// view in from the left (less for a tile that would not fit), so the steps
// after it show.
[[nodiscard]] int follow_chain_scroll(int offset, const ChainSpan& tile, std::optional<ChainSpan> focus, int content,
                                      int viewport) noexcept;

// ---------------------------------------------------------------------------
// Looks

enum class ChainTileState : std::uint8_t {
    idle,
    playing, // filled; the bar cells
    cued,    // a launch waits: dashed with the 40% fill, "CUED · NEXT BAR"
    next,    // the step after the playing one: dashed (CHAIN NEXT)
};

struct ChainTileLook {
    std::string number; // "03"
    std::string name;   // the scene's
    std::string meta;   // "8 BARS × 2"
    std::string tempo;  // its scene's TEMPO (issue #340): "140 BPM", "TO 140 BPM" (a ramp); empty: none
    std::string tempo_short; // "140", where that doesn't fit
    bool diamond = false;
    ChainTileState state = ChainTileState::idle;
    std::string status;      // "BAR 3/8 · 1/2", "HELD", "CUED · NEXT BAR", "NEXT", "END" ...
    std::string status_next; // playing: the status at the next bar within the step (prepared ahead, issue #150)
    std::uint32_t cells = 0; // the playing tile's bar cells (bars x repeat)
    int bar = -1;            // the playing cell (bars before it are played)
    bool held = false;
    bool selected = false; // at 400: outlined (issue #147)
    friend bool operator==(const ChainTileLook&, const ChainTileLook&) = default;
};
[[nodiscard]] ChainTileLook chain_tile_look(const ViewModel::ChainView& chain, const ViewModel::ScenesView& scenes,
                                            const engine::ChainPositionEvent& position, std::size_t index);

struct ChainHeadLook {
    bool playing = false; // ■ (the chain plays, HELD included)
    bool empty = false;   // ▶ CHAIN greyed
    bool held = false;    // RESUME shows, HELD marked
    bool loop = false;
    friend bool operator==(const ChainHeadLook&, const ChainHeadLook&) = default;
};
[[nodiscard]] ChainHeadLook chain_head_look(const ViewModel::ChainView& chain,
                                            const engine::ChainPositionEvent& position) noexcept;

// The strip's scroll: follows the playing step until a hand scroll, which
// holds it until the next step starts.
class ChainFollow {
public:
    // A hand scroll (drag, wheel).
    void hand_scrolled() noexcept { held_ = true; }
    // A new position: true when the strip should follow now (the step
    // changed, or not held by a hand scroll).
    bool update(const engine::ChainPositionEvent& position) noexcept;
    [[nodiscard]] bool held() const noexcept { return held_; }

private:
    std::uint32_t step_id_ = 0;
    bool held_ = false;
};

// ---------------------------------------------------------------------------
// Editing at 400 (issue #147; ADR 0074, 0170)
//
// - A tap on a step selects it (outlined); a tap on the selected step
//   deselects it. At 64 and 220 a tap still jumps (or plays from it).
// - Under the tiles, the step edit strip for the selected step: MOVE ◀ ▶,
//   its scene (a tap turns the picker to "the scene of this step"), LEN - /
//   value / + and DEFAULT (the scene's own), REPEAT - / ×N / +, DUP, the
//   two-step delete, and an info line. The values are tapped (one undo step
//   each) or dragged (one undo step for the drag).
// - Under it, the + SCENE picker: the scenes in order, two lines, paged
//   when they don't fit. A tap appends the scene, or inserts it after the
//   selection; in the scene mode it sets the selected step's scene.
// - ▶ FROM SEL (in the line, at 400) plays from the selected step.

namespace chain {
inline constexpr int edit_y = static_cast<int>(BottomHeight::normal); // the edit strip's line, under 220's tiles
inline constexpr int picker_y = edit_y + line_h + pad;                // the picker's two lines
inline constexpr int picker_line_gap = 4;
inline constexpr int move_w = 72;
inline constexpr int scene_min_w = 160;
inline constexpr int scene_max_w = 300;
inline constexpr int step_button_w = 44; // - and +
inline constexpr int len_w = 104;
inline constexpr int default_w = 104;
inline constexpr int repeat_w = 72;
inline constexpr int dup_w = 64;
inline constexpr int delete_w = 88;
inline constexpr int info_min_w = 160;
inline constexpr int pick_label_w = 136;
inline constexpr int pick_tile_w = 152;
inline constexpr int pick_page_w = 66;
inline constexpr int drag_bar_px = 24;    // a length drag: a bar every 24 px (the tiles' scale)
inline constexpr int drag_repeat_px = 32; // a repeat drag: one every 32 px
} // namespace chain

struct ChainEditLayout {
    Rect hint; // no step selected (or the empty chain): the whole line
    Rect move_left, move_right, scene, len_minus, len, len_plus, len_default, rep_minus, rep, rep_plus, dup, del;
    Rect info; // empty when narrow
};
// The edit strip's line (block coordinates, at 400).
[[nodiscard]] ChainEditLayout layout_chain_edit(int width) noexcept;

struct ChainPickerLayout {
    Rect label;             // "+ SCENE" / "AT END", "AFTER 05"; or "SCENE OF" / "STEP 05"
    Rect prev, next;        // paging (empty when every scene fits)
    std::vector<Rect> tiles; // this page's scenes, in order
    std::size_t first = 0;   // the page's first scene
    std::size_t page = 0;    // clamped
    std::size_t pages = 1;
    std::size_t per_page = 0;
};
// The picker under the edit strip (block coordinates): `scenes` scenes,
// page `page`.
[[nodiscard]] ChainPickerLayout layout_chain_picker(int width, std::size_t scenes, std::size_t page);

// The selected step: by its id, so it stays with the step through moves and
// edits.
class ChainSelection {
public:
    // At 400: a tap selects the step, or deselects the selected one.
    void tap(const ViewModel::ChainView& chain, std::size_t index) noexcept;
    // Selects step `index` (none, or past the end: no selection).
    void select(const ViewModel::ChainView& chain, std::optional<std::size_t> index) noexcept;
    void clear() noexcept { id_ = engine::no_chain_step; }
    // After the chain changed: the step by its id. A step that is gone gives
    // way to the one now at its place (the last, past the end); none for
    // the empty chain.
    void follow(const ViewModel::ChainView& chain) noexcept;
    [[nodiscard]] std::optional<std::size_t> index(const ViewModel::ChainView& chain) const noexcept;
    [[nodiscard]] engine::ChainStepId id() const noexcept { return id_; }

private:
    engine::ChainStepId id_ = engine::no_chain_step;
    std::size_t index_ = 0; // where it was last seen
};

// What a tap in the picker does.
enum class ChainPickerMode : std::uint8_t {
    add,   // + SCENE: append, or insert after the selection
    scene, // the selected step's scene
};
struct ChainPickerLabel {
    std::string top;    // "+ SCENE", "SCENE OF"
    std::string bottom; // "AT END", "AFTER 05", "STEP 05"
    friend bool operator==(const ChainPickerLabel&, const ChainPickerLabel&) = default;
};
[[nodiscard]] ChainPickerLabel chain_picker_label(ChainPickerMode mode, std::optional<std::size_t> selected);
// Where + SCENE puts a step: after the selection, else at the end.
[[nodiscard]] std::size_t chain_insert_at(const ViewModel::ChainView& chain, std::optional<std::size_t> selected) noexcept;

// - / + on a step's length: from its bars now (the scene's when DEFAULT),
// 1..256; on its repeat: 1..16.
[[nodiscard]] std::uint32_t chain_length_after(const ViewModel::ChainStepRow& row, int delta) noexcept;
[[nodiscard]] std::uint32_t chain_repeat_after(const ViewModel::ChainStepRow& row, int delta) noexcept;
// A drag on a value: whole steps from the travel (right or up is more),
// `px` a step, towards zero.
[[nodiscard]] int chain_drag_steps(float travel_px, int px) noexcept;

struct ChainEditLook {
    bool shown = false;   // a step is selected: the controls; else the hint
    std::string hint;     // "TAP A STEP TO EDIT IT ...", the empty chain's
    std::string scene;    // "05 · DROP": the step's number and its scene's name
    std::string len;      // "LEN 8"
    bool len_default = false;
    std::string rep;      // "×2"
    std::string info;     // "STEP 05 / 40 · FROM BAR 033 · 16 BARS"
    bool first = false, last = false;   // MOVE ◀ / ▶ unavailable
    bool len_min = false, len_max = false;
    bool rep_min = false, rep_max = false;
    bool full = false;    // DUP unavailable (256 steps)
    friend bool operator==(const ChainEditLook&, const ChainEditLook&) = default;
};
[[nodiscard]] ChainEditLook chain_edit_look(const ViewModel::ChainView& chain, const ViewModel::ScenesView& scenes,
                                            std::optional<std::size_t> selected);

// The heights (0074, 0170): + CHAIN on a scene, + STEP and a long press on a
// step grow the chain to 400; ▶ CHAIN folds it to 64.
enum class ChainHeightCause : std::uint8_t { add_chain, add_step, long_press, play_chain };
[[nodiscard]] BottomHeight chain_height_after(ChainHeightCause cause, BottomHeight now) noexcept;

// How many steps name the scene, and the scene's two-step delete's note
// ("IN CHAIN ×3"; empty when it is in no step).
[[nodiscard]] std::size_t chain_uses(const ViewModel::ChainView& chain, engine::SceneId scene) noexcept;
[[nodiscard]] std::string in_chain_text(std::size_t uses);

// Undo in SCENES (issue #147): Ctrl+Z / Ctrl+Y go to the side touched last.
// A scene or cell edit, or opening a scene or cell strip, touches the scene
// side (the last edited scene's undo, as 0119); a chain edit, + CHAIN, or
// selecting a step at 400 touches the chain (its one history). Nothing
// touched yet: the scene side ("NOTHING TO UNDO"). Ctrl+Shift+Z stays the
// scene delete's undo.
enum class UndoSide : std::uint8_t { scene, chain };
class ScenesUndoFocus {
public:
    void touched(UndoSide side) noexcept { side_ = side; }
    void reset() noexcept { side_ = UndoSide::scene; }
    [[nodiscard]] UndoSide target() const noexcept { return side_; }

private:
    UndoSide side_ = UndoSide::scene;
};

// ---------------------------------------------------------------------------
// MIDI learn and the mapping (issue #149; ADR 0170)
//
// The chain's learnable actions, by stable names saved in the mapping file:
// chain_play (▶ CHAIN, as its tap: plays the chain from step 1, ■ while it
// plays), chain_stop (■: the transport's STOP), chain_resume, chain_loop
// (toggles), chain_next / chain_previous (the jump to the next / previous
// step on the next bar line) and chain_play_from_sel (▶ FROM SEL: plays from
// the selected step). A press acts; a release does nothing.
//
// In MIDI learn the line is laid out as if HELD (RESUME shows to be learned)
// and its parts pick actions instead of acting: ▶ CHAIN splits into ▶ and ■,
// NOW · NEXT into ◀ PREV and NEXT ▶ (next and previous have no button of
// their own), and ▶ FROM SEL (400 only) picks chain_play_from_sel. The map,
// the tiles, + STEP and HEIGHT have no action and do nothing.

// Issue #160: export_panel (EXPORT: opens or closes the panel) and render
// (the panel's RENDER: starts an export with the panel's choices), acted on
// by the app (ChainPerformed::app).
enum class ChainAction : std::uint8_t { play, stop, resume, loop, next, previous, play_from_sel, export_panel, render };
inline constexpr std::size_t chain_action_count = 9;

[[nodiscard]] std::string_view chain_action_name(ChainAction action) noexcept;
[[nodiscard]] std::optional<ChainAction> parse_chain_action(std::string_view name) noexcept;

struct ChainLearnHit {
    Rect rect;
    ChainAction action = ChainAction::play;
    friend bool operator==(const ChainLearnHit&, const ChainLearnHit&) = default;
};
// The learn targets of a layout made for MIDI learn (layout_chain with
// held: true). `editing`: at 400, ▶ FROM SEL.
[[nodiscard]] std::vector<ChainLearnHit> chain_learn_hits(const ChainLayout& layout, bool editing);

enum class ChainPerformed : std::uint8_t {
    done,
    ignored,      // a release, or the command was not taken
    empty,        // ▶ CHAIN on the empty chain
    no_selection, // ▶ FROM SEL without a selected step
    app,          // EXPORT, RENDER (issue #160): the app acts on it
};
// What a learned control does, through the view model's commands (as the
// part's tap would). `selected`: the selected step (▶ FROM SEL).
ChainPerformed perform_chain_action(ViewModel& model, ChainAction action, bool pressed,
                                    std::optional<std::size_t> selected);

// ---------------------------------------------------------------------------
// Debug (--demo-chain=<state>): a chain over the scenes demo's scenes, its
// position in the view state from the time.

struct ChainDemo {
    std::string name;
    std::size_t steps = 40; // 0: the empty chain
    bool playing = true;
    bool held = false;
    bool cued = false;      // a jump waits for the bar line
    bool loop = false;
    int scroll = -1;        // the strip scrolled by hand to this px (-1: follows)
    int select = -1;        // issue #147: the step selected at 400 (-1: none)
};
// playing, held, cued, stopped, empty, loop, scrolled, edit (step 6 selected).
[[nodiscard]] std::optional<ChainDemo> parse_chain_demo(std::string_view name);
// The chain's steps over `scenes` (lengths and repeats varied, a few ◆).
void demo_chain_setup(ViewModel& model, std::span<const engine::SceneId> scenes, const ChainDemo& demo);
// The position from the time (120 BPM, 4/4: a bar every 2 s), into state.chain.
void demo_chain_state(ViewState& state, const ViewModel::ChainView& chain, const ChainDemo& demo, double now_ms);

} // namespace pun::ui
