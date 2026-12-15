// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The CLIP BAR (issue #85, ADR 0056): the bottom row's CONTEXT on a track
// with a sound. A step grid of the clip the selected track plays (or waits
// to play), its clip panel and the ways in: + ADD LAST and ● REC. This file
// is its plain part (no JUCE), unit tested; ClipBarComponent
// (app/src/ui/ClipBar) draws it and the view model (ViewModel::clip_bar())
// gives it the engine's clip and sends the edits.
//
// Heights (0056):
//   64   one overview lane of every step of the whole clip (the loudest note
//        per step, the playhead), the clip's name (a tap launches it), ● REC,
//        + ADD LAST, HUM and the HEIGHT tile. A tap on the lane unfolds to 220.
//   220  the clip panel, the header of tools, a ruler, 3 rows of 16 steps
//        (12 for triplets), and REC / + ADD LAST with the undo line.
//   400  5 rows and a velocity lane (6 rows with the lane off). The bar
//        grows to 400 by itself while ● REC is armed or recording and folds
//        back one bar after the pass ends (ClipBarHeight).
//
// Rows: USED (the clip's pitches and its + ROW rows, and pitches heard but
// not in the clip yet, high to low, then a dashed + ROW), SCALE (the major
// scale on sound A's root over two octaves: the engine has no scale yet) or
// KEYS (chromatic, from the root's octave); ▲ ▼ scroll them.
//
// Message thread only.

#include <pun/engine/clip.hpp>
#include <pun/engine/clip_edit.hpp>
#include <pun/engine/record.hpp>
#include <pun/ui/controls.hpp>
#include <pun/ui/frame_layout.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

struct ViewState;

namespace clip_bar {
inline constexpr int pad = 4;
inline constexpr int gap = 8;           // between the panels
inline constexpr int tile_gap = 4;
inline constexpr int header_height = 44;
inline constexpr int ruler_height = 14;
inline constexpr int row_height = 46;   // 0056: cells 66 x 46
inline constexpr int row_gap = 4;
inline constexpr int lane_height = 76;  // the velocity lane at 400
inline constexpr int cell_max = 66;     // a 1/16 cell (0056)
inline constexpr int triplet_cell_max = 88;
inline constexpr int undo_line_height = 16;
inline constexpr std::size_t max_rows = 6;
inline constexpr std::size_t max_cells = 16;
inline constexpr std::uint32_t max_undo_labels = 50; // the engine's history depth (0072)
// The clip's TEXT (issue #354).
inline constexpr int text_info_h = 14;      // the info lines' least, over its tile
inline constexpr int text_line_h = 44;      // what the line takes at 400
inline constexpr int text_done_w = 72;
inline constexpr int text_syllable_h = 20;  // a note's syllable, at its cell's bottom
} // namespace clip_bar

// Steps per page: 16, or 12 wider cells for the triplet step lengths (0056).
[[nodiscard]] std::size_t cells_per_page(engine::StepLength step) noexcept;
// Pages of the clip (at least 1) and the page holding `step`.
[[nodiscard]] std::uint32_t page_count(const engine::ClipContents& contents) noexcept;
[[nodiscard]] std::uint32_t page_of_step(engine::StepLength step, std::uint32_t clip_step) noexcept;

// The view (ADR 0190): ◀ ▶ move it by half a page, 8 steps (6 for
// triplets), so it starts on any half page. Its start is counted in half
// pages; the last view is the first that reaches the clip's end.
[[nodiscard]] std::uint32_t half_page(engine::StepLength step) noexcept;
// The views of the clip (at least 1).
[[nodiscard]] std::uint32_t view_count(const engine::ClipContents& contents) noexcept;
// The view starting on the half page that holds `clip_step` (the last view
// at most).
[[nodiscard]] std::uint32_t view_of_step(const engine::ClipContents& contents, std::uint32_t clip_step) noexcept;
// The first step of a view.
[[nodiscard]] std::uint32_t view_first_step(engine::StepLength step, std::uint32_t view) noexcept;
// The page readout: the bars in view, the first step's bar.beat to the last
// one's within the clip: "BARS 1.3–2.4", or "BAR 1.1" for one beat.
// Bars of the set's meter (ADR 0323).
[[nodiscard]] std::string view_bars(const engine::ClipContents& contents, std::uint32_t view,
                                    std::uint32_t beats_per_bar = engine::clip_beats_per_bar);

// ---------------------------------------------------------------------------
// Layout, in the bottom row's content rectangle (x and y from its corner).

enum class ClipHeaderTile : std::uint8_t {
    rows,        // USED / SCALE / KEYS
    rows_up,     // ▲ scroll the rows
    rows_down,   // ▼
    page_prev,   // ◀
    page,        // BARS 1.3–2.4 and FOLLOW (a tap toggles FOLLOW)
    page_next,   // ▶
    step,        // 1/16 ... (never moves a note)
    length,      // bars
    double_len,  // ×2
    shift_left,  // SHIFT ◀
    shift_right, // SHIFT ▶
    trans_down,  // TRANS −1
    trans_up,    // TRANS +1
    clear_all,   // CLEAR ALL, then SURE ✓
    height,      // 64 / 220 / 400
};
inline constexpr std::size_t clip_header_tiles = 15;

struct ClipBarLayout {
    BottomHeight height = BottomHeight::normal;
    // The clip panel: the name block (a tap launches or stops the clip on
    // the selected track), the info lines (usage, copy, launch), and its
    // tiles: SHARE, LAUNCH Q, HUM / NEW, KEEP, RECENT ▲. At 64: the name, and
    // HUM beside REC. HUM (issue #360, ADR 0385) sits over RECENT, among the
    // keys that make and keep clips, so none of them moved for it.
    Rect name;
    Rect info;
    Rect share;
    Rect launch_q;
    Rect hum;
    Rect new_clip;
    Rect keep;
    Rect recent;
    // The clip's TEXT (issue #354), on a track with a SPEECH sound: its tile
    // between the info lines and SHARE; at 400 the line about its syllables
    // over it. While it is typed the field, its line and DONE lie over the
    // header's tools.
    Rect text;
    Rect text_line;
    Rect text_field;
    Rect text_field_line;
    Rect text_done;
    // The grid (220, 400).
    Rect grid;                          // the whole grid area (header to the lane)
    std::array<Rect, clip_header_tiles> header{};
    Rect ruler;                         // the ruler's cells start at cells_x
    std::size_t rows = 0;               // rows that fit
    std::size_t cells = 16;             // steps per page
    int label_x = 0;
    int label_w = 0;
    int cells_x = 0;                    // x of the first cell
    int cell_w = 0;
    int row_y = 0;                      // y of the first row
    Rect lane;                          // the velocity lane (400 with the lane on); its cells line up with the grid's
    // The right panel: ● REC and + ADD LAST, the undo line, ODUB / REPL and
    // INPUT Q, UNDO and REDO, and at 400 the LANE tile. At 64: REC, + ADD
    // LAST and HEIGHT beside the overview lane.
    Rect rec;
    Rect add_last;
    Rect undo_line;
    Rect mode;
    Rect input_q;
    Rect undo;
    Rect redo;
    Rect lane_toggle;
    Rect height_tile;                   // at 64 (at 220 / 400 it is a header tile)
    Rect overview;                      // at 64: every step of the clip in one lane
    // + ADD LAST's length picker (issue #372, ADR 0404), open over the tile:
    // REC and + ADD LAST together, so its four cells are big enough to hit.
    Rect add_last_len;

    // x of cell `i` (0-based on the page): a wider gap before each beat.
    [[nodiscard]] int cell_x(std::size_t i) const noexcept;
    [[nodiscard]] Rect cell(std::size_t row, std::size_t i) const noexcept;
    [[nodiscard]] Rect label(std::size_t row) const noexcept;
    [[nodiscard]] Rect lane_cell(std::size_t i) const noexcept;
    // The cell under a point: row and column (nullopt outside the cells).
    [[nodiscard]] std::optional<std::pair<std::size_t, std::size_t>> cell_at(int x, int y) const noexcept;
};

// `width` x the height's content. `cells`: steps per page; `lane`: the
// velocity lane at 400. `text`: room for the clip's TEXT.
[[nodiscard]] ClipBarLayout layout_clip_bar(int width, BottomHeight height, std::size_t cells = 16,
                                            bool lane = true, bool text = false) noexcept;

// + ADD LAST's length picker (issue #372, ADR 0404): 1, 2, 4, 8
// (engine::add_last_lengths) left to right across `area`, tile_gap apart.
[[nodiscard]] Rect add_last_length_cell(const Rect& area, std::size_t i) noexcept;
// The length under a point of `area` (nullopt: outside, or in a gap).
[[nodiscard]] std::optional<std::uint32_t> add_last_length_at(const Rect& area, int x, int y) noexcept;
// + ADD LAST's small line: the flash aside, with no clip on the track the
// new clip's length ("NEW 2 BARS", "NEW 1 BAR · 3 HEARD"), else what was
// heard ("3 NOTES HEARD", "PLAY SOMETHING FIRST").
[[nodiscard]] std::string add_last_line(bool has_clip, std::uint32_t new_bars, std::size_t heard);
// The gap before cell i (0: none): beats wider than steps.
[[nodiscard]] int cell_gap(std::size_t i, std::size_t cells, bool compact) noexcept;

// ---------------------------------------------------------------------------
// Rows

enum class RowsMode : std::uint8_t { used, scale, keys };
inline constexpr std::size_t rows_mode_count = 3;
[[nodiscard]] std::string_view rows_mode_name(RowsMode mode) noexcept; // USED, SCALE, KEYS

struct ClipRow {
    std::uint8_t pitch = 60;
    bool plus = false;   // the dashed + ROW (USED): takes the next key held
    bool heard = false;  // USED: a pitch heard but not in the clip (its label dashed)
    friend bool operator==(const ClipRow&, const ClipRow&) = default;
};

// Every row of the mode, high to low (+ ROW last in USED). `heard`: pitches
// played in the last clip length, not in the clip. `root`: sound A's root.
[[nodiscard]] std::vector<ClipRow> clip_rows(const engine::ClipContents& contents, RowsMode mode, std::uint8_t root,
                                             const std::vector<engine::ClipNote>& heard);
// The first row shown when a mode or clip is new: USED the top, SCALE the
// top (two octaves fit nowhere), KEYS the root's octave's B.
[[nodiscard]] std::size_t initial_row_offset(const std::vector<ClipRow>& rows, RowsMode mode,
                                             std::uint8_t root) noexcept;

// ---------------------------------------------------------------------------
// Cells

enum class StepKind : std::uint8_t {
    off,
    start,    // a note starts in this step
    tie,      // a note started earlier still sounds (joined across the gap)
    heard,    // played in the last clip length, not in the clip: dashed with □
    past_end, // the clip is shorter than the page: dotted, no target
};

// A cell's place in its note's run (ADR 0153): a note is one bar from its
// start through its last tie. `none`: no note in the cell.
enum class RunPlace : std::uint8_t {
    none,
    alone,  // a one-step note: its own box
    start,  // the first cell of a longer run: open to the right
    middle, // joined on both sides
    end,    // the last cell: open to the left
};
[[nodiscard]] constexpr bool joined_left(RunPlace p) noexcept { return p == RunPlace::middle || p == RunPlace::end; }
[[nodiscard]] constexpr bool joined_right(RunPlace p) noexcept { return p == RunPlace::start || p == RunPlace::middle; }

struct StepLook {
    StepKind kind = StepKind::off;
    std::uint8_t velocity = 0;
    bool accent = false;
    bool on_grid = true;
    bool playhead = false;  // the step playing: a green outline
    bool sounding = false;  // its note sounds now (the whole run): inverted, the name in its first cell
    bool dashed_row = false; // the + ROW row
    RunPlace run = RunPlace::none;
    bool open_left = false;  // the first cell, carrying on a note from the page before: no left edge, no start mark
    bool open_right = false; // the last cell, its note going on to the next page: no right edge
    friend bool operator==(const StepLook&, const StepLook&) = default;
};

// Gives each cell of a row's page its place in a note's run, and spreads
// `sounding` over the run of a sounding cell. `continues_right`: the step
// after the page's last cell is a tie of the same note (row_cells calls it).
void mark_runs(std::vector<StepLook>& cells, bool continues_right) noexcept;

// The cells of one row in view: `cells` steps from `first_step` (any half
// page, ADR 0190; 0153's open edges are the view's). `playhead`: the step
// playing (nullopt: none); `sounding`: the row's pitch sounds now.
[[nodiscard]] std::vector<StepLook> row_cells(const engine::ClipContents& contents, const ClipRow& row,
                                              std::uint32_t first_step, std::size_t cells,
                                              const std::vector<engine::ClipNote>& heard,
                                              std::optional<std::uint32_t> playhead, bool sounding);
// The step a note shown in `step` starts in (a tie walks back to its
// start; nullopt: no note there).
[[nodiscard]] std::optional<std::uint32_t> note_start_step(const engine::ClipContents& contents, std::uint8_t pitch,
                                                           std::uint32_t step);
// The velocity of the note starting in `step` (0: none).
[[nodiscard]] std::uint8_t step_velocity(const engine::ClipContents& contents, std::uint8_t pitch,
                                         std::uint32_t step);
// The overview lane (64): every step of the clip, the loudest note starting
// in it (0: none; a tie shows 1 when nothing starts there).
[[nodiscard]] std::vector<std::uint8_t> overview_lane(const engine::ClipContents& contents);

// The drag on a cell (0056): the first 8 px decide, sideways sets the length
// in steps, up or down the velocity.
struct CellDrag {
    static constexpr float decide_px = 8.0f;
    static constexpr float velocity_px = 150.0f; // the whole range
    enum class Axis : std::uint8_t { none, length, velocity };
    Axis axis = Axis::none;
    std::uint8_t pitch = 60;
    std::uint32_t start_step = 0;    // the note's start
    std::uint32_t first_length = 1;  // in steps, at the press
    std::uint32_t grab_step = 0;     // the step pressed (of the clip)
    std::uint8_t first_velocity = 100;
    bool sent = false;               // an edit went out (later ones continue the gesture)

    // Decides the axis once the pointer moved decide_px (from the press).
    Axis decide(float dx, float dy) noexcept;
    // The length for a pointer `steps` cells right of the press (at least 1).
    [[nodiscard]] std::uint32_t length_for(int steps) const noexcept;
    // The length for a pointer over the clip's step `step` (in any view,
    // ADR 0190), up to the clip's end (`clip_steps` steps).
    [[nodiscard]] std::uint32_t length_at(std::uint32_t step, std::uint32_t clip_steps) const noexcept;
    // The velocity for a pointer `dy` px below the press (up is louder).
    [[nodiscard]] std::uint8_t velocity_for(float dy) const noexcept;

    // ADR 0365: a velocity drag's value for `dy` (velocity_for), kept as
    // the one the VEL tag shows.
    std::uint8_t move_velocity(float dy) noexcept;
    // The value the tag shows: while a velocity drag lasts and has moved
    // (nullopt: no tag).
    [[nodiscard]] std::optional<std::uint8_t> tag_velocity() const noexcept;
    // The drag ends (or a new press starts one): the tag goes.
    void end() noexcept { *this = CellDrag{}; }

private:
    std::uint8_t shown_ = 0; // the value last moved to (0: none yet)
};

// ADR 0365: the tag a velocity drag shows over the dragged cell, "VEL 96".
namespace clip_bar {
inline constexpr int tag_w = 96;
inline constexpr int tag_h = 30;
inline constexpr int tag_gap = 2;       // between the tag and its cell
inline constexpr float tag_text_px = 20.0f; // stage-readable (at least 14)
} // namespace clip_bar
struct VelocityTag {
    Rect box;          // in the bar
    std::string text;  // "VEL 96"
};
[[nodiscard]] std::string velocity_tag_text(std::uint8_t velocity);
// The tag of `cell` (a grid or lane cell, in the bar): centred above it, or
// below it when there's no room above within the rows (the grid's rows from
// row_y, then the lane); kept inside the grid's width and its rows' height.
[[nodiscard]] VelocityTag velocity_tag(const ClipBarLayout& layout, Rect cell, std::uint8_t velocity);

// A length drag held at the grid's edge (ADR 0190): after hold_ms there the
// view moves on by half a page, and again after every hold_ms more.
class EdgeHold {
public:
    static constexpr double hold_ms = 400.0;
    // Each pointer move and each frame. `edge`: +1 at the grid's last
    // column (with a view after it), -1 at its first (with the note's start
    // before it), 0 elsewhere. The view's move due now: +1, -1 or 0.
    int update(int edge, double now_ms) noexcept;
    void reset() noexcept { edge_ = 0; }
    [[nodiscard]] int edge() const noexcept { return edge_; }

private:
    int edge_ = 0;
    double since_ms_ = 0.0;
};

// ---------------------------------------------------------------------------
// Text

[[nodiscard]] std::string_view step_name(engine::StepLength step) noexcept;        // 1/16, 1/8T...
[[nodiscard]] std::string_view quantize_name(engine::LaunchQuantize q) noexcept;   // GLOBAL, BAR, BEAT, NOW
// The step lengths and lengths the STEP and LENGTH tiles cycle through.
// 1/4, 1/2 and 1 BAR come after 1/8 (ADR 0152).
inline constexpr std::array<engine::StepLength, 9> step_cycle{
    engine::StepLength::sixteenth,      engine::StepLength::eighth,
    engine::StepLength::quarter,        engine::StepLength::half,
    engine::StepLength::bar,
    engine::StepLength::thirty_second,  engine::StepLength::eighth_triplet,
    engine::StepLength::sixteenth_triplet, engine::StepLength::thirty_second_triplet};
inline constexpr std::array<std::uint32_t, 5> length_cycle{1, 2, 4, 8, 16};
inline constexpr std::array<engine::LaunchQuantize, 4> quantize_cycle{
    engine::LaunchQuantize::project, engine::LaunchQuantize::bar, engine::LaunchQuantize::beat,
    engine::LaunchQuantize::immediate};
[[nodiscard]] engine::StepLength next_step(engine::StepLength step) noexcept;
// LENGTH (ADR 0323): the next length of the cycle, in whole bars of the
// set's meter, longer than `beats` (a part bar: the next whole one), after
// the longest the first; in beats.
[[nodiscard]] std::uint32_t next_length(std::uint32_t beats, std::uint32_t beats_per_bar) noexcept;
[[nodiscard]] engine::LaunchQuantize next_quantize(engine::LaunchQuantize q) noexcept;
// A clip's length in bars of the set's meter, a part bar rounded up (ADR 0323).
[[nodiscard]] constexpr std::uint32_t clip_bars(const engine::ClipContents& contents,
                                                std::uint32_t beats_per_bar = engine::clip_beats_per_bar) noexcept
{
    return engine::bars_holding(contents.beats, beats_per_bar);
}
// A length in beats read in bars of the meter (ADR 0323): whole bars "2 BARS",
// "1 BAR"; otherwise a fraction, "1 1/3 BARS", "3/4 BAR" (the UI font, OCR A,
// has no fraction glyphs: ⅓ and ¾ are written out).
[[nodiscard]] std::string length_text(std::uint32_t beats, std::uint32_t beats_per_bar);
// The step that ends a bar of the meter (its next step starts one): the
// grid's bar lines (ADR 0323), every 3 or 4 beats.
[[nodiscard]] bool step_ends_bar(engine::StepLength step, std::uint32_t clip_step, std::uint32_t beats_per_bar) noexcept;

// "4 BARS · 1/16 · 24 NOTES", in bars of the set's meter.
[[nodiscard]] std::string clip_info(const engine::ClipContents& contents,
                                    std::uint32_t beats_per_bar = engine::clip_beats_per_bar);
// "BAR 1.3" for a step of the clip (bar.beat, 1-based, bars of the meter).
[[nodiscard]] std::string step_position(engine::StepLength step, std::uint32_t clip_step,
                                        std::uint32_t beats_per_bar = engine::clip_beats_per_bar);
// What a gesture is called on the undo line: "TAP G3 1.3", "×2", "SHIFT ▶".
[[nodiscard]] std::string edit_label(const engine::ClipEdit& edit, engine::StepLength step,
                                     std::uint32_t beats_per_bar = engine::clip_beats_per_bar);
// The REC tile's state line: "STARTS AT BAR LINE", "ARMED · 3 TO GO",
// "REC · ODUB", "STOPPING · 2 TO GO".
[[nodiscard]] std::string rec_state_text(bool armed, bool recording, bool stopping, std::uint32_t beats_left,
                                         engine::RecordMode mode);

// ---------------------------------------------------------------------------
// The bar's own state (not the engine's): rows, paging, the armed + ROW and
// CLEAR ALL, the record options, the undo line's names.

class ClipBarUi {
public:
    static constexpr double clear_timeout_ms = 4000.0;

    // A different clip is shown (another track, NEW, a copy): rows and page
    // start over. Undo names stay with their clip.
    void clip_changed(engine::ClipId clip) noexcept;
    // The same clip under a new id (a copy an edit made, the original an
    // undo went back to): rows and page stay.
    void continue_with(engine::ClipId clip) noexcept { clip_ = clip; }
    [[nodiscard]] engine::ClipId clip() const noexcept { return clip_; }

    // Rows.
    [[nodiscard]] RowsMode rows_mode() const noexcept { return rows_mode_; }
    void next_rows_mode() noexcept;
    void set_rows_mode(RowsMode mode) noexcept;
    [[nodiscard]] std::size_t row_offset() const noexcept { return row_offset_; }
    // Scrolls by `delta` rows within `rows` (with `visible` shown).
    void scroll_rows(int delta, std::size_t rows, std::size_t visible) noexcept;
    void set_row_offset(std::size_t offset) noexcept { row_offset_ = offset; offset_set_ = true; }
    // The offset is set once per clip and mode (initial_row_offset), then kept.
    [[nodiscard]] bool row_offset_set() const noexcept { return offset_set_; }
    // The rows the grid shows: `visible` from the offset (clamped).
    [[nodiscard]] std::size_t clamp_offset(std::size_t rows, std::size_t visible) noexcept;

    // The view and FOLLOW (ADR 0190; FOLLOW on by default, ◀ ▶ turn it
    // off). The view's start, in half pages (view_first_step).
    [[nodiscard]] std::uint32_t view() const noexcept { return view_; }
    [[nodiscard]] std::uint32_t first_step(engine::StepLength step) const noexcept
    {
        return view_first_step(step, view_);
    }
    [[nodiscard]] bool follow() const noexcept { return follow_; }
    void toggle_follow() noexcept { follow_ = !follow_; }
    // ◀ ▶: half a page; wraps; FOLLOW off.
    void view_by(int delta, std::uint32_t views) noexcept;
    // The edge hold's move: half a page, no wrap; FOLLOW off. False: the
    // view was at that end.
    bool move_view(int delta, std::uint32_t views) noexcept;
    // Each frame: FOLLOW keeps the view while the playhead (a step of the
    // clip) is in it; when the playhead leaves, the view starts where it is.
    void update_view(const engine::ClipContents& contents, std::optional<std::uint32_t> playhead) noexcept;

    // + ROW: armed by a tap, it takes the next key held.
    [[nodiscard]] bool plus_row_armed() const noexcept { return plus_row_armed_; }
    void arm_plus_row(bool armed) noexcept { plus_row_armed_ = armed; }
    // CLEAR ALL: the first tap arms (SURE ✓), the second clears; 4 s back.
    [[nodiscard]] bool clear_armed() const noexcept { return clear_armed_; }
    // True when this tap is the confirming one.
    bool tap_clear(double now_ms) noexcept;
    // Each frame: the clear's timeout, and a row label's hold.
    void update(double now_ms) noexcept;
    void disarm_clear() noexcept { clear_armed_ = false; }

    // Clear one row (issue #370, ADR 0404): a row's note label held
    // row_hold_ms without moving arms it (red, CLEAR ROW?); a tap on that
    // label then clears the row. A press anywhere else, Esc or another clip
    // disarms it. Every row mode; never the dashed + ROW.
    static constexpr double row_hold_ms = EdgeHold::hold_ms; // the bar's hold time
    enum class LabelTap : std::uint8_t {
        none,  // nothing: the press that armed, or a drag
        touch, // a plain tap on a row's label (the lane shows the row)
        clear, // the tap on the armed label: clear the row (disarmed now)
    };
    // A press on a row's label (`plus`: the dashed + ROW, no hold). Another
    // row's CLEAR ROW? disarms; on the armed label nothing is timed.
    void label_down(std::uint8_t pitch, bool plus, double now_ms) noexcept;
    // The press moved past the slop: a drag, no hold.
    void label_moved() noexcept { held_.reset(); }
    // The press let go (`tap`: the release was a tap): what it does.
    LabelTap label_up(bool tap) noexcept;
    // The row armed (nullopt: none).
    [[nodiscard]] std::optional<std::uint8_t> row_clear_armed() const noexcept { return row_armed_; }
    // A label press is timing its hold.
    [[nodiscard]] bool row_holding() const noexcept { return held_.has_value(); }
    void disarm_row() noexcept
    {
        row_armed_.reset();
        held_.reset();
        armed_by_press_ = false;
    }

    // + ADD LAST's length (issue #372, ADR 0404): a tap on + ADD LAST adds;
    // a press held add_last_hold_ms without moving opens the picker (1, 2,
    // 4, 8) and its release does nothing more. With the picker open a tap
    // on a length picks it and closes the picker; a press elsewhere or Esc
    // closes it (close_add_last_picker). The length itself is the set's
    // (the engine's), not kept here.
    static constexpr double add_last_hold_ms = EdgeHold::hold_ms; // the bar's hold time
    enum class AddLastTap : std::uint8_t {
        none, // nothing: the press that opened the picker, a drag, or the picker open
        add,  // a plain tap: + ADD LAST
    };
    void add_last_down(double now_ms) noexcept;
    void add_last_moved() noexcept { add_last_held_.reset(); } // a drag: no hold
    AddLastTap add_last_up(bool tap) noexcept;
    // A release on the open picker (`tap`: the release was a tap; `bars`:
    // the length under it). The length picked (the picker closes), or
    // nullopt (the press that opened it, a drag, or off a length).
    std::optional<std::uint32_t> add_last_pick(bool tap, std::optional<std::uint32_t> bars) noexcept;
    [[nodiscard]] bool add_last_picker_open() const noexcept { return add_last_open_; }
    [[nodiscard]] bool add_last_holding() const noexcept { return add_last_held_.has_value(); }
    void close_add_last_picker() noexcept
    {
        add_last_open_ = false;
        add_last_held_.reset();
        add_last_opened_by_press_ = false;
    }

    // ● REC's options for the next arm; INPUT Q on: to the clip's step.
    [[nodiscard]] engine::RecordMode rec_mode() const noexcept { return rec_mode_; }
    void toggle_rec_mode() noexcept;
    [[nodiscard]] bool input_quantize() const noexcept { return input_q_; }
    void toggle_input_quantize() noexcept { input_q_ = !input_q_; }
    // The velocity lane at 400 (on by default) and the row it shows (the
    // row last touched).
    [[nodiscard]] bool lane() const noexcept { return lane_; }
    void toggle_lane() noexcept { lane_ = !lane_; }
    [[nodiscard]] std::optional<std::uint8_t> lane_pitch() const noexcept { return lane_pitch_; }
    void touch_row(std::uint8_t pitch) noexcept { lane_pitch_ = pitch; }

    // The undo line: what each undo step of a clip was, newest last. The
    // engine's history (0072) is the truth: `undo_count` / `redo_count` are
    // its counts; a step the bar didn't make shows as EDIT.
    void pushed(engine::ClipId clip, std::string label);   // a new step (redo cleared); a drag's later edits fold in
    void undone(engine::ClipId clip);
    void redone(engine::ClipId clip);
    // A copy's first step (0075): its label and the copy's names.
    void copied(engine::ClipId copy, std::string label, std::string original, std::vector<std::string> kept_by);
    // "UNDO → TAP G3 1.3 · 4 STEPS", "NOTHING TO UNDO".
    [[nodiscard]] std::string undo_line(engine::ClipId clip, std::size_t undo_count) const;
    // The copy a clip is (0075): "COPY OF CLIP_012 · T04 KEEPS CLIP_012".
    [[nodiscard]] std::string copy_line(engine::ClipId clip) const;
    void forget_copy(engine::ClipId clip);
    // Issue #140: another set was opened: the undo names and copies go (its
    // history is gone), CLEAR ALL and + ROW disarm.
    void forget_set() noexcept
    {
        labels_.clear();
        copies_.clear();
        clear_armed_ = false;
        plus_row_armed_ = false;
        disarm_row();
        close_add_last_picker();
    }

private:
    engine::ClipId clip_ = engine::no_clip;
    RowsMode rows_mode_ = RowsMode::used;
    std::size_t row_offset_ = 0;
    bool offset_set_ = false;
    std::uint32_t view_ = 0;
    bool follow_ = true;
    bool plus_row_armed_ = false;
    bool clear_armed_ = false;
    double clear_armed_ms_ = 0.0;
    struct LabelHold {
        std::uint8_t pitch = 60;
        double since_ms = 0.0;
    };
    std::optional<LabelHold> held_;        // a label press timing its hold
    std::optional<std::uint8_t> row_armed_; // CLEAR ROW? on this row
    bool armed_by_press_ = false;           // the press still down armed it: its release does nothing
    std::optional<double> add_last_held_;   // + ADD LAST pressed at (timing its hold; issue #372)
    bool add_last_open_ = false;            // the length picker is open
    bool add_last_opened_by_press_ = false; // the press still down opened it: its release does nothing
    engine::RecordMode rec_mode_ = engine::RecordMode::overdub;
    bool input_q_ = true;
    bool lane_ = true;
    std::optional<std::uint8_t> lane_pitch_;
    struct Labels {
        std::vector<std::string> undo;
        std::vector<std::string> redo;
    };
    std::map<engine::ClipId, Labels> labels_;
    struct CopyInfo {
        std::string original;
        std::vector<std::string> kept_by;
    };
    std::map<engine::ClipId, CopyInfo> copies_;
};

// ---------------------------------------------------------------------------
// The bottom row's height (0056): chosen with the HEIGHT tile; grows to 400
// by itself while ● REC is armed or recording on the selected track and
// folds back one bar (of the grid) after the pass ends. The HEIGHT tile
// while grown picks a height and ends the growing. The frame sets the room
// (issue #95): what shows is at most the frame's bottom_limit, and REC grows
// the row only where rec_grows (not on a short window); the choice is kept.

class ClipBarHeight {
public:
    explicit ClipBarHeight(BottomHeight chosen = BottomHeight::normal) noexcept : chosen_(chosen) {}
    // Each frame. `rec`: REC armed or recording on the selected track (and
    // the CLIP BAR is CONTEXT); `grid_beat`: the grid's beat count now.
    void update(bool rec, std::uint64_t grid_beat, std::uint32_t beats_per_bar) noexcept;
    // The frame's room (bottom_limit, rec_grows). Without growth a grown row
    // folds back at once.
    void set_room(BottomHeight limit, bool rec_grows) noexcept;
    [[nodiscard]] BottomHeight shown() const noexcept
    {
        const auto h = grown_ ? BottomHeight::grown : chosen_;
        return static_cast<int>(h) < static_cast<int>(limit_) ? h : limit_;
    }
    [[nodiscard]] BottomHeight chosen() const noexcept { return chosen_; }
    [[nodiscard]] BottomHeight limit() const noexcept { return limit_; }
    [[nodiscard]] bool grown() const noexcept { return grown_; }
    // HEIGHT: 64 -> 220 -> 400 -> 64 (from what shows; 400 only within the
    // limit, else 220 -> 64).
    void next() noexcept;
    void set(BottomHeight height) noexcept { chosen_ = height; grown_ = false; fold_at_.reset(); }

private:
    BottomHeight chosen_;
    BottomHeight limit_ = BottomHeight::grown;
    bool rec_grows_ = true;
    bool grown_ = false;
    std::optional<std::uint64_t> fold_at_;
};

// ---------------------------------------------------------------------------
// MIDI learn: every tile is an app action that follows the selected track
// (clip_rec, clip_add_last, clip_undo, ...). Pressed: acts.

enum class ClipBarAction : std::uint8_t {
    rec, add_last, undo, redo, launch, new_clip, keep, recent, share, launch_q,
    rows, rows_up, rows_down, page_prev, page_next, follow, step, length,
    double_len, shift_left, shift_right, trans_down, trans_up, clear_all,
    mode, input_q, height, lane, recent_prev, recent_next, recent_load,
    hum, // issue #360: opens and closes the HUM panel (ADR 0385)
    text, // issue #354: the cursor in the clip's TEXT, and out of it
};
inline constexpr std::size_t clip_bar_action_count = 33;
[[nodiscard]] std::string_view clip_bar_action_name(ClipBarAction action) noexcept;
[[nodiscard]] std::optional<ClipBarAction> parse_clip_bar_action(std::string_view name) noexcept;
// The action of a header tile.
[[nodiscard]] ClipBarAction header_action(ClipHeaderTile tile) noexcept;

// ---------------------------------------------------------------------------
// RECENT CLIPS (0043, 0073): opens upward over the centre row; 56 px rows.

struct RecentClipRow {
    std::string name;
    std::uint32_t bars = 1;
    std::uint32_t notes = 0;
    std::int64_t kept_at_unix_ms = 0;
};
struct RecentClipsLayout {
    Rect title;
    Rect close;
    std::vector<Rect> rows;
    std::size_t first = 0; // the first entry shown
};
inline constexpr int recent_clip_row_height = 56;
[[nodiscard]] RecentClipsLayout layout_recent_clips(Rect area, std::size_t entries, std::size_t highlight);
// "12 MIN AGO", "TODAY 14:02", "3 DAYS AGO".
[[nodiscard]] std::string kept_when(std::int64_t kept_at_unix_ms, std::int64_t now_unix_ms);

// ---------------------------------------------------------------------------
// Debug (--demo-clip-bar=<state>): a sound and a clip on the selected track
// (engine state), the view state's playhead, REC and heard notes.

struct ClipBarDemo {
    std::string name;
    bool empty = false;      // an empty clip (NEW)
    bool playing = false;    // the playhead runs, notes sound
    bool armed = false;      // ● REC armed (beat squares count down)
    bool recording = false;  // ● REC recording
    bool linked = false;     // used by two tracks, LINKED
    bool copy = false;       // used by two tracks; an edit copied it
    bool recent = false;     // RECENT CLIPS open
    bool undo = false;       // a few edits to undo
    bool heard = false;      // notes heard, not in the clip
    // ADR 0365: a velocity drag held on a note, its VEL tag showing:
    // "veldrag" on a grid cell, "veldrag-lane" on the lane (with --bottom=400).
    bool vel_drag = false;
    bool vel_drag_lane = false;
    // Issue #370 (ADR 0404): "clearrow", a row's label held: CLEAR ROW?.
    bool clear_row = false;
    // Issue #372 (ADR 0404): "addlastlen", + ADD LAST held: its length
    // picker open, on a track with no clip (the tile reads NEW n BARS).
    bool add_last_len = false;
    // Issue #354: a SPEECH sound, its words on the notes. "text" playing,
    // "textdefault" the sound's own, "textmany" / "textfew" more / fewer
    // syllables than notes, "textja" kana, "textphrase" PHRASE, "textedit"
    // and "textjaedit" the field open.
    bool speech = false;
    bool phrase = false;
    bool typing = false;
    bool japanese = false;
    std::string text;       // the clip's
    std::string sound_text; // the sound's own
    // The demo clip's STEP: "quarter", "half" and "bar" show "steps" at
    // 1/4, 1/2 and 1 BAR (ADR 0152).
    engine::StepLength step = engine::StepLength::sixteenth;
};
[[nodiscard]] std::optional<ClipBarDemo> parse_clip_bar_demo(std::string_view name);
// The demo clip: 4 bars of C3 D#3 G3 A#3 (24 notes, as the 0056 canvas).
[[nodiscard]] engine::ClipContents demo_clip_contents();
[[nodiscard]] std::vector<engine::ClipNote> demo_heard_notes();
[[nodiscard]] std::vector<RecentClipRow> demo_recent_clip_rows(std::int64_t now_unix_ms);
// The view state's side of the demo (run after every update).
void demo_clip_bar_state(ViewState& state, const ClipBarDemo& demo, const engine::ClipContents& contents,
                         engine::ClipId clip, std::size_t track, double now_ms);

} // namespace pun::ui
