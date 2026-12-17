// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The MODULATORS tab (issue #120; ADR 0064, 0136-0141, 0147, 0157): the plain
// part, unit tested without a window. The app's ModulatorsComponent
// (app/src/ui/Modulators) draws it in the bottom row (F3), in lavender.
//
// - One global bank of 16 modulators, M1-M16 (0064). A tile shows its number
//   and type, its key settings, a moving trace of its output and an output
//   bar, an ON square and ASN with its target count; the selected tile is
//   the only filled one. An empty slot is a dashed "+ M3": a tap adds an LFO
//   there (the editor, #121, owns the type choice).
// - Heights: 64, a row of 16 mini tiles (number and type, the live bar, ASN
//   with its count); 220, 8 tiles of 128 x 99 in 4 x 2, paged (M1-8, M9-16);
//   400, all 16 in 4 x 4 (128 x 95). Left of the tiles a 56 px column (the
//   bank's count, PAGE at 220, HEIGHT); right of them the selected
//   modulator's editor (issue #121; layout_mod_editor).
// - Tile zones: the top left 44 px is ON, the top right 44 px ASN, the rest
//   selects. A mini tile: its lower 20 px are ASN, the rest selects (and
//   unfolds the row to 220). A tap on ASN selects the modulator and latches
//   assign mode for it (issue #125, assign_mode.hpp; the folded row's ASN
//   strip too).
// - MIDI learn (absolute, by modulator: the bank is global, 0064): app
//   actions "mod_m01_on", "mod_m01_select", "mod_m01_asn" .. "mod_m16_*",
//   and "mod_page" (presses); the editor's controls "mod_m03_lfo_rate" ..
//   (knobs: value actions and free-knob targets; choices: presses; #121).
//   Issue #128: MACRO's Knob choice "mod_m03_macro_pickup" (a press), and
//   the macro knobs K1-K8 (macro_knobs.hpp).
//
//   Issue #299: the GATE's "mod_m03_gate_on" (a press), "mod_m03_gate_low" ..
//   (knobs), and its page's toggle "mod_gate_page" (a press).
//
// Message thread only.

#include <pun/engine/input_mapping.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/ui/controls.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/panel_knobs.hpp>
#include <pun/ui/switcher.hpp>
#include <pun/ui/view_model.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

// ---------------------------------------------------------------------------
// An assignment's range (ADR 0188): FROM and TO, offsets of -1..1 of the
// target's range; TO below FROM inverts.

[[nodiscard]] constexpr engine::ModRange mod_range_of(const engine::ModAssignment& a) noexcept
{
    return {a.from, a.to};
}
constexpr void set_mod_range(engine::ModAssignment& a, const engine::ModRange& r) noexcept
{
    a.from = r.from;
    a.to = r.to;
}
// The type's default range (engine::default_mod_range) scaled so that its
// larger end is `reach`: LFO -0.4..+0.4, ENV 0..+0.4 for 0.4; a negative
// reach inverts (the demos' and tests' shorthand).
[[nodiscard]] constexpr engine::ModRange mod_range_reaching(engine::ModType type, float reach) noexcept
{
    const auto d = engine::default_mod_range(type);
    const float k = reach / d.to; // d.to is +0.25 for every type
    return {d.from * k, d.to * k};
}

// ---------------------------------------------------------------------------
// What a tile says

// "LFO", "ENV", "NOTE", "RANDOM", "STEP", "MACRO", "SCENE"; "" for none.
[[nodiscard]] std::string_view mod_type_name(engine::ModType type) noexcept;
// "M1" .. "M16".
[[nodiscard]] std::string mod_slot_name(std::size_t modulator);
// A note-driven source's track: "T03" (engine track 2), "SEL".
[[nodiscard]] std::string mod_track_text(float note_track);
// An LFO's rate: "1 BAR", "1/8T", "2 BARS D" (synced); "2.50 HZ" (FREE).
[[nodiscard]] std::string lfo_rate_text(const engine::ModulatorSettings& s);
// A STEP's step length with its feel (issue #285): "1/16", "1/8T", "1/4D".
[[nodiscard]] std::string step_length_text(const engine::ModulatorSettings& s);
// Issue #301 (ADR 0345): an entry of the type's list of synced lengths
// (engine::modulator_length_setting), as its control writes it with these
// settings: the LFO's Rate with its feel ("1/8T"; synced, whatever its mode),
// STEP's Length and RANDOM's Every without ("1/8"). "" for the other types.
[[nodiscard]] std::string mod_length_text(const engine::ModulatorSettings& s, int index);
// The key settings, one line (0064):
//   LFO     "SINE · 1 BAR", "S&H · 1/8T · NOTE T02", "TRI · 0.50 HZ · SCENE"
//   ENV     "ADSR · NOTE T03", "AD · GRID 1/4"
//   NOTE    "VEL · T03 · HOLD", "PITCH · SEL · FALL", "AT · T01"
//   RANDOM  "1/16 · SEED 42", "NOTE T03 · SEED 7"
//   STEP    "16 STEPS · 1/16", "8 STEPS · 1/8 · SCENE", "12 STEPS · 1/8T"
//   MACRO   "62% · 20 MS"
//   SCENE   "DEFAULT 40% · 300 MS" (issue #259)
//   none    ""
[[nodiscard]] std::string modulator_summary(const engine::ModulatorSettings& s);
// A tile's settings line (issue #259): SCENE's says the current scene and
// the value now ("03 CHORUS · 62%", "NO SCENE · 40%": the readout's scene
// and output); the other types' modulator_summary.
[[nodiscard]] std::string mod_tile_line(const ViewModel& model, std::size_t modulator);
// The GATE (issue #299, ADR 0343). ON (a typed modulator's): its tile is
// marked. The lines its scope draws: LOW and HIGH while the gate is ON (HIGH
// at least LOW, as the engine reads them). A type's output `v` as the gate
// puts it out, without SMOOTH (the demo's outputs).
[[nodiscard]] bool mod_gate_on(const engine::ModulatorSettings& s) noexcept;
struct ModGateLines {
    float low = 0.0f;
    float high = 0.0f;
    friend bool operator==(const ModGateLines&, const ModGateLines&) = default;
};
[[nodiscard]] std::optional<ModGateLines> mod_gate_lines(const engine::ModulatorSettings& s) noexcept;
[[nodiscard]] float mod_gated(const engine::ModulatorSettings& s, float v) noexcept;
// ASN's count: "3"; "-" for none.
[[nodiscard]] std::string mod_targets_text(std::size_t targets);
// The column's line: "9 OF 16", and "23 TGT" (assignments in the bank).
[[nodiscard]] std::string mod_bank_text(const ViewModel::ModulatorsView& view);
[[nodiscard]] std::size_t mod_typed_count(const ViewModel::ModulatorsView& view) noexcept;
// What a tap on an empty slot adds (until the editor's type choice, #121):
// an LFO, SINE over 1 bar, FREE.
[[nodiscard]] engine::ModulatorSettings new_modulator_settings();

// The trace's points in a w x h box (box coordinates, y down; 0..1 maps to
// the bottom..top row), oldest at x = 0, the newest at x = w - 1, spaced
// as if the trace were full (it grows in from the right). Integer geometry,
// for a polyline of few points.
struct TracePoint {
    int x = 0;
    int y = 0;
    friend bool operator==(const TracePoint&, const TracePoint&) = default;
};
[[nodiscard]] std::vector<TracePoint> trace_points(const ModTrace& trace, int w, int h);
// The output bar's filled height in a bar of `h` px.
[[nodiscard]] int output_bar_fill(float output, int h) noexcept;

// ---------------------------------------------------------------------------
// Layout

namespace mods {
inline constexpr int pad = 4;
inline constexpr int gap = 4;
inline constexpr int col_w = 56;     // the left column (count, PAGE, HEIGHT)
inline constexpr int col_gap = 8;
inline constexpr int tile_w = 128;
inline constexpr int tile_h = 99;     // at 220 (0064)
inline constexpr int tile_h_grown = 95; // at 400: 4 rows in 400 px
inline constexpr int zone = 44;       // ON and ASN: the smallest pressable size
inline constexpr int mini_asn_h = 20; // a mini tile's ASN strip
inline constexpr int height_w = 56;   // 64: HEIGHT at the row's right end
inline constexpr std::size_t page_size = 8;
inline constexpr std::size_t pages = 2;
inline constexpr int editor_min = 160; // narrower than this, no editor's place
// The editor (issue #121).
inline constexpr int ed_head_h = 44;    // the header row
inline constexpr int ed_name_w = 56;    // the number
inline constexpr int ed_clear_w = 88;   // the two-step CLEAR (bin; cross and check)
inline constexpr int ed_gap = 8;
inline constexpr int ed_gate_w = 72;    // the GATE tile (issue #299); 44 over CLEAR's free half where 72 px don't fit
inline constexpr int ed_type_gap = 4;
inline constexpr int ed_type_min = 40;  // a type square's width
inline constexpr int ed_type_max = 64;
inline constexpr int ed_summary_min = 100; // the header's settings line, when it fits
inline constexpr int ctl_cols = 4;      // the controls: up to 4 choices on top, 4 knobs below
inline constexpr int ctl_cols_max = 5;  // ENV: 4 on top (Mode Trigger Every Track), 5 below (A D S R Velocity); issue #122
inline constexpr int ctl_w = 80;
inline constexpr int ctl_min_w = 48;
inline constexpr int ctl_gap = 6;
inline constexpr int choice_h = 62;     // the label line (18) and a 44 px tile
inline constexpr int controls_h = 160;  // the controls' block (and the scope beside it)
inline constexpr int scope_min_w = 100;
inline constexpr int scope_max_w = 360;
inline constexpr int targets_min_w = 200; // the target list's place (#124) right of the controls
inline constexpr int targets_step_w = 280; // beside STEP's grid at 1920 (issue #124; the scope gives way)
// STEP's tap grid (issue #123): right of its 3 control columns (2 until #285).
inline constexpr int step_cols = 3;       // Count, Length, Feel on top; Glide, Retrig below (issue #285)
inline constexpr int step_ctl_min_w = 48; // the columns narrow (1280: 51 px) so 16 steps keep 18 px (issue #285)
inline constexpr int step_label_h = 18;   // the grid's label line (as a control's)
inline constexpr int step_tick_h = 6;     // under the bars: the beat marks
inline constexpr int step_gap = 2;
inline constexpr int step_min_w = 18;     // a step at 16 steps (1280 x 220; 20 px until #285)
inline constexpr int step_max_w = 32;     // the grid grows to 16 of these at most (1920)
inline constexpr int step_grid_min_w = 16 * step_min_w + 15 * step_gap; // 318
inline constexpr int step_grid_max_w = 16 * step_max_w + 15 * step_gap; // 542
// SCENE's grid (issue #259, ADR 0303): right of one control column, PAGE
// on top (two 45 px halves, ◂ ▸) and Smooth below; DEFAULT's bar first,
// then a bar per scene, the scene's number and name under it.
inline constexpr int scene_cols = 1;
inline constexpr int scene_ctl_w = 96;      // PAGE's two halves stay 44 px targets
inline constexpr int scene_names_h = 30;    // under the bars: the number and the name
inline constexpr int scene_gap = 4;
inline constexpr int scene_bar_min_w = 44;  // a bar stays a target, its label readable
inline constexpr int scene_bar_max_w = 72;  // a bar at most (the bars from the left)
inline constexpr std::size_t scene_bars_max = 16; // DEFAULT and 15 scenes on a page at most
inline constexpr int scene_grid_min_w = 300;
inline constexpr int scene_grid_max_w = 640;
} // namespace mods

// The selected modulator's editor (issue #121; 0064: inline, the 0060
// family) in the editor's place, block coordinates:
// - the header: the number, the seven type squares (LFO ENV NOTE RANDOM STEP
//   MACRO SCENE; the current one filled), the key settings when they fit,
//   the GATE tile (issue #299) and the two-step CLEAR at the right end. At
//   1280 the header is full: GATE takes the right half of CLEAR's 88 px,
//   free while CLEAR shows its bin (the left half), and hides while CLEAR is
//   armed (its check goes there);
// - below it, left: the live scope (the output's trace); right of it the
//   controls: the type's choices on top (choice tiles), its knobs below
//   (tile knobs), 4 columns;
// - the target list's place (#124): right of the controls when 200 px fit
//   (1920), else below everything at 400 (1280); none at 1280 x 220.
struct ModEditorLayout {
    Rect area;
    Rect name;
    std::array<Rect, 7> types{}; // by mod_editor_types
    Rect summary;                // empty when it doesn't fit
    Rect clear;
    Rect gate;                   // the GATE tile (issue #299); at 1280 CLEAR's right half
    Rect scope;
    Rect controls;               // the controls' block (a placeholder for STEP and an empty slot)
    int columns = mods::ctl_cols; // 4, or 5 for ENV (mod_type_columns)
    std::array<Rect, mods::ctl_cols_max> choice{}; // the top row, left to right (empty past `columns`)
    std::array<Rect, mods::ctl_cols_max> knob{};   // the row below
    Rect targets;                // the target list (issue #124); empty at 1280 x 220
    Rect grid;                   // STEP's tap grid (issue #123), SCENE's grid (#259); empty for the other types
    // 1280 x 220 (issue #124): no place for the list; the number is a TARGETS
    // toggle that shows the list here (the body: the scope, controls and
    // grid's place) instead of them. Empty where `targets` isn't.
    Rect targets_swap;
};
// `columns`: the controls' columns (mod_type_columns: 4, ENV 5); narrower than
// 80 px each when the scope would be under 100 px (ENV at 1280: 72 px).
[[nodiscard]] ModEditorLayout layout_mod_editor(const Rect& editor, BottomHeight height, int columns = mods::ctl_cols);
// The layout for a type: its columns, and for STEP (issue #123) the tap grid
// right of 3 control columns (Count, Length, Feel; 2 until issue #285):
// - 1920: the scope (120 px), the columns (80 px), the grid (456: 16 steps of
//   26 px), the target list's place (280 px) right of it; at 400 the scope,
//   the grid and the list take the body's height;
// - 1280: no scope (the grid shows the values and the playing step), the
//   columns at 51 px, the grid 319 px (16 steps of 18 px); at 400 the list's
//   place below, as for the other types.
// SCENE (issue #259) as STEP, with one 96 px column (PAGE over Smooth) and
// its grid of 300 .. 640 px (1280: 388, 1920: 612 beside a 120 px scope and
// the 280 px list).
[[nodiscard]] ModEditorLayout layout_mod_editor(const Rect& editor, BottomHeight height, engine::ModType type);
// The GATE's page (issue #299), the same for every type: 5 columns, as ENV's
// (On on top; Low, Low To, High, High To and Smooth below), with a scope.
[[nodiscard]] ModEditorLayout layout_mod_gate_page(const Rect& editor, BottomHeight height);

// STEP's tap grid inside ModEditorLayout::grid (issue #123; 0064, 0141), its
// own coordinates being the grid's: the label line on top, then one bar per
// step (`count` of them across the whole width; the steps past the count
// hidden), the beat marks under them. A bar's height is its value.
struct StepGridLayout {
    Rect label;                                       // the label line: "Steps", the touched step's value
    Rect bars;                                        // where the steps are
    std::size_t count = 0;                            // 4, 8 or 16
    std::array<Rect, engine::step_max_count> step{};  // each step's column (full height); empty past count
};
[[nodiscard]] StepGridLayout layout_step_grid(const Rect& grid, std::size_t count);
// STEP's count from its settings: 4, 8 or 16.
[[nodiscard]] std::size_t step_count_of(const engine::ModulatorSettings& s) noexcept;
// The step under x: the column holding it, a gap to the step left of it,
// clamped to the first / last step (a drag past the ends paints them); -1
// without steps.
[[nodiscard]] int step_at(const StepGridLayout& grid, int x) noexcept;
// The value at y: 1 at the bars' top row, 0 at the bottom row, clamped,
// in whole percent.
[[nodiscard]] float step_value_at(const StepGridLayout& grid, int y) noexcept;
// A bar's filled height in a column of `h` px.
[[nodiscard]] int step_bar_fill(float value, int h) noexcept;
// A beat mark under the step: every 4th step at 16 and 12, every 2nd at 8 and
// 6, each at 4 and 3 (a count's usual length: 1/16, 1/8, 1/4; ADR 0324).
[[nodiscard]] bool step_on_beat(std::size_t step, std::size_t count) noexcept;

// SCENE's grid inside ModEditorLayout::grid (issue #259, ADR 0303), its own
// coordinates being the grid's: the label line on top, the bars, the names'
// strip under them. Bar 0 is DEFAULT, bars 1.. the scenes of the page in
// view. `fit` bars fit the width (scene_bar_min_w each, at most
// scene_bars_max); each is as wide as the width over `fit`, at most
// scene_bar_max_w, from the left.
struct SceneGridLayout {
    Rect label;  // "Scenes", the touched bar's or the current scene
    Rect bars;   // where the bars are (their full height)
    Rect names;  // the strip under them
    std::size_t fit = 0;   // bars that fit: DEFAULT and fit - 1 scenes a page
    std::size_t count = 0; // bars shown: DEFAULT and the page's scenes
    std::array<Rect, mods::scene_bars_max> bar{};  // each bar's column; empty past count
    std::array<Rect, mods::scene_bars_max> name{}; // its label under it
};
// `scenes`: the scenes on the page (count = 1 + scenes, at most fit).
[[nodiscard]] SceneGridLayout layout_scene_grid(const Rect& grid, std::size_t scenes);
// Scenes a page: fit - 1 (at least 1 when anything fits).
[[nodiscard]] std::size_t scene_page_size(const SceneGridLayout& grid) noexcept;
// The bar under x: the column holding it (a gap: the bar left of it), or -1
// past the last bar or without bars. `clamp` (a drag): the first / last bar
// for x past the ends.
[[nodiscard]] int scene_bar_at(const SceneGridLayout& grid, int x, bool clamp = false) noexcept;
// The value at y: 1 at the bars' top row, 0 at the bottom, whole percent.
[[nodiscard]] float scene_value_at(const SceneGridLayout& grid, int y) noexcept;

struct ModulatorsLayout {
    BottomHeight height = BottomHeight::normal;
    bool mini = false;        // 64: mini tiles
    std::size_t first = 0;    // the first modulator shown
    std::size_t shown = 0;    // how many
    std::array<Rect, engine::modulator_count> tile{}; // by modulator; empty where not shown
    Rect info;                // 220 / 400: the bank's count
    Rect page;                // 220: M1-8 / M9-16
    Rect height_tile;
    Rect editor;              // 220 / 400: the selected modulator's editor (#121)
    ModEditorLayout ed;       // its parts (empty without an editor)
};
// The tab in a `width` x `height` block (64, 220 or 400; block coordinates);
// `page` 0 or 1 (220 only).
[[nodiscard]] ModulatorsLayout layout_modulators(int width, BottomHeight height, std::size_t page);

// A tile's zones in its own coordinates (w x h).
enum class ModZone : std::uint8_t { on, asn, body };
struct ModTileZones {
    Rect on;   // empty on a mini tile
    Rect asn;
    Rect body; // the select zone's main area (taps outside ON and ASN select)
};
[[nodiscard]] ModTileZones mod_tile_zones(int w, int h, bool mini) noexcept;
[[nodiscard]] ModZone mod_tile_zone(int w, int h, bool mini, int x, int y) noexcept;

// ---------------------------------------------------------------------------
// The tab's state

class ModulatorsUi {
public:
    [[nodiscard]] std::size_t selected() const noexcept { return selected_; }
    [[nodiscard]] std::size_t page() const noexcept { return page_; }
    // Selects a modulator; the page follows it.
    void select(std::size_t modulator) noexcept;
    void set_page(std::size_t page) noexcept { page_ = page % mods::pages; }
    void next_page() noexcept { set_page(page_ + 1); }

    // The target list (issue #124): at 1280 x 220 the TARGETS toggle shows
    // the list instead of the controls (it stays open across selections);
    // the first row shown (scrolled). A new selection scrolls to the top.
    [[nodiscard]] bool targets_open() const noexcept { return targets_open_; }
    void set_targets_open(bool open) noexcept
    {
        targets_open_ = open;
        gate_open_ = gate_open_ && !open;
    }
    void toggle_targets() noexcept { set_targets_open(!targets_open_); }
    // The GATE's page (issue #299) in place of the type's settings; it stays
    // open across selections. One at a time with the TARGETS toggle's list.
    [[nodiscard]] bool gate_open() const noexcept { return gate_open_; }
    void set_gate_open(bool open) noexcept
    {
        gate_open_ = open;
        targets_open_ = targets_open_ && !open;
    }
    void toggle_gate() noexcept { set_gate_open(!gate_open_); }
    [[nodiscard]] std::size_t target_first() const noexcept { return target_first_; }
    // Scrolls by `rows` (negative: up), kept in 0..count - fit.
    void scroll_targets(int rows, std::size_t count, std::size_t fit) noexcept;
    // The next page of `fit` rows; past the end back to the top.
    void page_targets(std::size_t count, std::size_t fit) noexcept;
    // Keeps the first row in range when the list shrinks or the place changes.
    void clamp_targets(std::size_t count, std::size_t fit) noexcept;

    // SCENE's grid (issue #259, ADR 0303): the first scene (by position) on
    // the page in view, `per_page` scenes a page (scene_page_size; the
    // editor sets it as laid out). PAGE ◂ ▸ turn it (false at an end).
    [[nodiscard]] std::size_t scene_first() const noexcept { return scene_first_; }
    [[nodiscard]] std::size_t scene_per_page() const noexcept { return scene_per_page_; }
    // A new page size follows the current scene again (it may be off the page now).
    void set_scene_per_page(std::size_t per_page) noexcept
    {
        if (per_page != scene_per_page_) {
            scene_per_page_ = per_page;
            scene_followed_ = ~engine::SceneId{0};
        }
    }
    bool page_scenes(int direction, std::size_t count) noexcept;
    // The page follows the current scene (by position; none: no current
    // scene, or one the store hasn't): when it changes, the page turns to
    // show it. Then the first is kept in range when scenes go.
    void follow_scene(engine::SceneId current, std::optional<std::size_t> position, std::size_t count) noexcept;
    // The page's scenes: from scene_first(), at most per_page of `count`.
    [[nodiscard]] std::size_t scenes_shown(std::size_t count) const noexcept;

private:
    std::size_t selected_ = 0;
    std::size_t page_ = 0;
    bool targets_open_ = false;
    bool gate_open_ = false;
    std::size_t target_first_ = 0;
    std::size_t scene_first_ = 0;
    std::size_t scene_per_page_ = 1;
    engine::SceneId scene_followed_ = engine::no_scene;
    void clamp_scenes(std::size_t count) noexcept;
};

// A tap on a tile's zone, through the view model: ON toggles it; an empty
// slot gets new_modulator_settings(); every tap on a slot selects it. True
// when the engine took a change (false for a select only, or a refusal).
bool tap_modulator(ViewModel& model, ModulatorsUi& ui, std::size_t modulator, ModZone zone);

// ---------------------------------------------------------------------------
// The editor's controls (issue #121; 0136, 0137, 0140): LFO, RANDOM and
// MACRO; ENV and NOTE (issue #122; 0138, 0139); STEP's controls and its tap
// grid (issue #123; 0141). Each control is one setting of the modulator's
// type, written with set_modulator_setting.

// The type squares, left to right (SCENE the seventh, issue #259).
inline constexpr std::array<engine::ModType, 7> mod_editor_types{
    engine::ModType::lfo,  engine::ModType::env,   engine::ModType::note, engine::ModType::random,
    engine::ModType::step, engine::ModType::macro, engine::ModType::scene};

enum class ModCtl : std::uint8_t {
    lfo_shape,       // choice: SINE TRI SAW SQUARE S&H
    lfo_rate_mode,   // choice: SYNC FREE
    lfo_feel,        // choice: STRAIGHT TRIPLET DOTTED (synced only)
    lfo_retrigger,   // choice: FREE NOTE SCENE
    lfo_rate,        // knob: synced, 9 steps 1/32 .. 8 BARS; FREE, 0.01 .. 40 HZ (log)
    lfo_phase,       // knob: 0 .. 360 DEG
    lfo_track,       // knob: T01 .. T16, SEL (NOTE retrigger only)
    random_trigger,  // choice: NOTE GRID
    random_division, // knob: 5 steps 1/16 .. 1 BAR (GRID only)
    random_seed,     // knob: 0 .. 9999
    random_smoothing,// knob: 0 .. 5000 MS (log from 1 ms)
    random_track,    // knob: T01 .. T16, SEL (NOTE only)
    macro_value,     // knob: 0 .. 100%
    macro_smoothing, // knob: 0 .. 10000 MS (log from 1 ms)
    // MACRO's inputs and operation (issue #441, ADR 0464).
    macro_a,         // knob: KNOB, M1 .. M16 (not itself)
    macro_a_inv,     // choice: OFF INV
    macro_op,        // choice: A+B A-B AxB A/B MIN MAX (dim with B NONE)
    macro_b,         // knob: NONE, KNOB, M1 .. M16 (not itself)
    macro_b_inv,     // choice: OFF INV (dim with B NONE)
    // ENV (issue #122; 0138).
    env_mode,        // choice: ADSR AD
    env_trigger,     // choice: NOTE GRID
    env_every,       // choice: 1/4 1/2 1 BAR (GRID only)
    env_track,       // knob: T01 .. T16, SEL (NOTE only)
    env_attack,      // knob: 0 .. 30 S (log from 1 ms)
    env_decay,       // knob: 0 .. 30 S
    env_sustain,     // knob: 0 .. 100% (ADSR only)
    env_release,     // knob: 0 .. 30 S (ADSR only)
    env_velocity,    // knob: 0 .. 100% (NOTE only: GRID peaks at 1)
    // NOTE (issue #122; 0139).
    note_source,     // choice: VELOCITY PITCH NOTE NUMBER AFTERTOUCH
    note_low,        // knob: 0 .. 127 (note names for PITCH and NOTE NUMBER)
    note_high,       // knob: 0 .. 127
    note_glide,      // knob: 0 .. 5000 MS (log from 1 ms)
    note_release,    // choice: HOLD FALL (not for AFTERTOUCH)
    note_track,      // knob: T01 .. T16, SEL
    // STEP (issue #123; 0141); its step values are the tap grid's.
    step_count,      // choice: 3 4 6 8 12 16 (ADR 0324)
    step_length,     // choice: 1/16 1/8 1/4 1/2 1 BAR
    step_feel,       // choice: STRAIGHT TRIPLET DOTTED (issue #285, ADR 0324)
    step_glide,      // knob: 0 .. 5000 MS (log from 1 ms)
    step_retrigger,  // choice: FREE SCENE
    // SCENE (issue #259; 0303); its scenes' values are the grid's bars.
    scene_default,   // knob: 0 .. 100% (the grid's DEFAULT bar; no tile of its own)
    scene_smooth,    // knob: 0 .. 5000 MS (log from 1 ms)
    // The GATE (issue #299; 0343): every type's, on its own page.
    gate_on,         // choice: OFF ON
    gate_low,        // knob: 0 .. 100%, whole percent (as STEP's values); pushes HIGH up
    gate_low_to,     // knob: 0 .. 100%
    gate_high,       // knob: 0 .. 100%; pushes LOW down
    gate_high_to,    // knob: 0 .. 100%
    gate_smooth,     // knob: 0 .. 2000 MS (log from 1 ms)
    count
};
inline constexpr std::size_t mod_ctl_count = static_cast<std::size_t>(ModCtl::count);

// The type a control belongs to; none for the GATE's (every type's).
[[nodiscard]] engine::ModType mod_ctl_type(ModCtl ctl) noexcept;
[[nodiscard]] bool mod_ctl_is_gate(ModCtl ctl) noexcept; // issue #299
// Whether a modulator of `type` has the control: its type's, or the GATE's
// for any type but none.
[[nodiscard]] bool mod_ctl_fits(ModCtl ctl, engine::ModType type) noexcept;
[[nodiscard]] bool mod_ctl_is_choice(ModCtl ctl) noexcept;
// Its learn name's part: "lfo_shape", "random_seed", "macro_value".
[[nodiscard]] std::string_view mod_ctl_key(ModCtl ctl) noexcept;
// Its label line: "Shape", "Rate", "Seed", "Smooth".
[[nodiscard]] std::string_view mod_ctl_label(ModCtl ctl) noexcept;
// The type's controls: its choices and its knobs, in the editor's order.
// Empty for none. STEP's step values are its grid's, not controls.
[[nodiscard]] std::span<const ModCtl> mod_type_choices(engine::ModType type) noexcept;
[[nodiscard]] std::span<const ModCtl> mod_type_knobs(engine::ModType type) noexcept;
[[nodiscard]] bool mod_type_has_controls(engine::ModType type) noexcept;
// Where they go: the top row (choice tiles, 62 px) and the row below (tile
// knobs). The choices on top and the knobs below, except ENV: Mode, Trigger,
// Every and Track on top (Track a knob, beside the trigger it belongs to),
// Attack, Decay, Sustain, Release and Velocity below (issue #122); STEP:
// Count and Length on top, Glide and Retrig (a choice) below (issue #123);
// SCENE: nothing on top (PAGE's place), Smooth below; its Default is the
// grid's DEFAULT bar (issue #259); MACRO (issue #441, ADR 0464): A, A Inv,
// Op, B and B Inv on top (A and B knobs), Value and Smooth below, then its
// Knob choice (PICKUP / JUMP, the app's) in the third column.
struct ModCtlRows {
    std::span<const ModCtl> top;
    std::span<const ModCtl> bottom;
};
[[nodiscard]] ModCtlRows mod_type_rows(engine::ModType type) noexcept;
// The GATE's page (issue #299): On; Low, Low To, High, High To, Smooth.
[[nodiscard]] ModCtlRows mod_gate_rows() noexcept;
// The controls' columns: 4; 5 for ENV and MACRO; 2 for STEP, 1 for SCENE (their grids
// beside them).
[[nodiscard]] int mod_type_columns(engine::ModType type) noexcept;
// The setting a control writes (LFO Rate: division when synced, free_hz in
// FREE).
[[nodiscard]] std::size_t mod_ctl_setting(ModCtl ctl, const engine::ModulatorSettings& s) noexcept;
// Dimmed (40%) where the setting isn't heard: LFO Feel in FREE, LFO Track
// unless NOTE retriggers it, RANDOM's division on NOTE, its Track on GRID;
// ENV's Every on NOTE, its Track and Velocity on GRID, Sustain and Release
// on AD; NOTE's Release on AFTERTOUCH; the GATE's knobs while it is OFF;
// MACRO's Value when neither input is KNOB, its Op and B Inv with B NONE.
[[nodiscard]] bool mod_ctl_dim(ModCtl ctl, const engine::ModulatorSettings& s) noexcept;

// Choices.
[[nodiscard]] std::span<const std::string_view> mod_ctl_choices(ModCtl ctl) noexcept;
[[nodiscard]] int mod_ctl_index(ModCtl ctl, const engine::ModulatorSettings& s) noexcept;

// Knobs: the tile's range (in its own units: steps, Hz in 0..1 of the
// engine's log scale, %, ms in 0..1 of the log scale), its value from the
// settings, the setting a tile value writes, and its readout ("1/8T",
// "2.50 HZ", "90 DEG", "T02", "SEL", "42", "300 MS", "1.5 S", "50%"; NOTE's
// Low / High "C3" (note_name, C3 = 60) for PITCH and NOTE NUMBER, "100" for
// VELOCITY and AFTERTOUCH).
[[nodiscard]] ValueSpec mod_ctl_spec(ModCtl ctl, const engine::ModulatorSettings& s);
[[nodiscard]] float mod_ctl_value(ModCtl ctl, const engine::ModulatorSettings& s) noexcept;
[[nodiscard]] float mod_ctl_setting_value(ModCtl ctl, const engine::ModulatorSettings& s, float value) noexcept;
[[nodiscard]] std::string mod_ctl_text(ModCtl ctl, const engine::ModulatorSettings& s, float value);

// Writes, through the view model's set_modulator_setting. False when the
// modulator isn't of the control's type, or the engine refused. The GATE's
// Low moved above High takes High along, and High below Low takes Low
// (issue #299), whatever moves it.
bool set_mod_ctl(ViewModel& model, std::size_t modulator, ModCtl ctl, float value); // a knob, tile units
bool set_mod_choice(ViewModel& model, std::size_t modulator, ModCtl ctl, int index);
// The setting value a choice's `index` writes (STEP's Count stores the count).
[[nodiscard]] float mod_choice_setting_value(ModCtl ctl, int index) noexcept;
bool press_mod_choice(ViewModel& model, std::size_t modulator, ModCtl ctl); // the next choice, wrapping
// A type's settings when the type square is tapped: its defaults, ON kept.
[[nodiscard]] engine::ModulatorSettings mod_type_settings(engine::ModType type, bool on);
// The type square: set_modulator with the type's defaults, ON and the GATE
// kept (engine::modulator_settings_as; the assignments stay); the same type
// again changes nothing (false). An empty slot gets the type, on. A type
// with a Track setting (LFO, ENV, NOTE, RANDOM) starts on the selected track,
// fixed (T01..T16, not SEL; ADR 0411).
bool set_mod_type(ViewModel& model, std::size_t modulator, engine::ModType type);

// STEP's step values (issue #123): step `step` (0..15, also past the count:
// kept, not played) to `value` (0..1). False when the modulator isn't a STEP,
// the step is out of range, or the engine refused; true without a write when
// the step already has the value.
bool set_mod_step(ViewModel& model, std::size_t modulator, std::size_t step, float value);
[[nodiscard]] std::optional<float> mod_step_value(const ViewModel& model, std::size_t modulator, std::size_t step);

// A press and drag on the tap grid: the press sets the step under the
// pointer to the pointer's height; a drag sets each step it enters, and the
// steps it skipped (a fast swipe) on the line between the two points. The
// touched step is the last one set.
class StepPainter {
public:
    // False when the modulator isn't a STEP or has no steps laid out. A
    // point above or below the bars is clamped (the label line is 100%).
    bool press(ViewModel& model, std::size_t modulator, const StepGridLayout& grid, int x, int y);
    // While pressed: the steps from the last one to the one under (x, y).
    bool drag(ViewModel& model, std::size_t modulator, const StepGridLayout& grid, int x, int y);
    void release() noexcept { down_ = false; }
    [[nodiscard]] bool down() const noexcept { return down_; }
    [[nodiscard]] int touched() const noexcept { return last_step_; } // -1 before a press
    void reset() noexcept { *this = StepPainter{}; }

private:
    bool down_ = false;
    int last_step_ = -1;
    float last_value_ = 0.0f;
};

// SCENE's per-scene values (issue #259, ADR 0303), through the view model:
// the value of scene `scene` in modulator `modulator` (0..1), none when it
// is unset (it sends DEFAULT then) or the modulator isn't a SCENE.
[[nodiscard]] std::optional<float> mod_scene_value(const ViewModel& model, std::size_t modulator, engine::SceneId scene);
// Sets it (true without a write when it has the value already); unsets it
// (true when it was set). False when the modulator isn't a SCENE, the scene
// isn't the engine's, or the engine refused.
bool set_mod_scene(ViewModel& model, std::size_t modulator, engine::SceneId scene, float value);
bool unset_mod_scene(ViewModel& model, std::size_t modulator, engine::SceneId scene);
// The scene at `position` in the scenes' order; none past the end.
[[nodiscard]] std::optional<engine::SceneId> scene_at(const ViewModel& model, std::size_t position);
// The current scene's position in the order (the readout's scene); none: no
// current scene.
[[nodiscard]] std::optional<std::size_t> current_scene_position(const ViewModel& model);
// DEFAULT's value (0..1; the height of the DEFAULT bar and of every unset
// one); 0 for a modulator that isn't a SCENE.
[[nodiscard]] float mod_scene_default(const ViewModel& model, std::size_t modulator) noexcept;
// "03 CHORUS" (the scene's number in the order and its name), "DEFAULT".
[[nodiscard]] std::string scene_bar_name(const ViewModel& model, std::size_t position);

// A press and drag on SCENE's grid, as StepPainter on STEP's: the press
// sets the bar under the pointer (DEFAULT's setting, or the scene's value)
// to the pointer's height; a drag sets each bar it enters, and the ones it
// skipped on the line between. Bars count from DEFAULT (0); bar k > 0 is
// the scene at position first + k - 1. The touched bar is the last one set.
class ScenePainter {
public:
    // False when the modulator isn't a SCENE or the press isn't on a bar.
    bool press(ViewModel& model, std::size_t modulator, const SceneGridLayout& grid, std::size_t first, int x, int y);
    bool drag(ViewModel& model, std::size_t modulator, const SceneGridLayout& grid, std::size_t first, int x, int y);
    // A double-click: the scene bar under x back to unset (DEFAULT has no
    // unset). True when it was set.
    static bool unset(ViewModel& model, std::size_t modulator, const SceneGridLayout& grid, std::size_t first, int x);
    void release() noexcept { down_ = false; }
    [[nodiscard]] bool down() const noexcept { return down_; }
    [[nodiscard]] int touched() const noexcept { return last_bar_; } // -1 before a press
    // The touched bar's scene position (none: DEFAULT, or nothing touched).
    [[nodiscard]] std::optional<std::size_t> touched_position() const noexcept;
    void reset() noexcept { *this = ScenePainter{}; }

private:
    bool set_bar(ViewModel& model, std::size_t modulator, std::size_t bar, float value) const;
    bool down_ = false;
    int last_bar_ = -1;
    std::size_t first_ = 0;
    float last_value_ = 0.0f;
};

// ---------------------------------------------------------------------------
// MIDI learn

// The target list's range slider handles (ADR 0188).
enum class ModHandle : std::uint8_t { from, to };

struct ModAction {
    // target (issue #124, ADR 0188): FROM or TO (`handle`) of the selected
    // modulator's row `row`;
    // targets: the TARGETS toggle (1280 x 220).
    // pickup (issue #128): MACRO's Knob choice, PICKUP / JUMP (an app-side
    // setting, Mapping::macro_jump; macro_knobs.hpp).
    // type (issue #242, ADR 0279): the editor's type squares as one choice
    // (by mod_editor_types), for the panel knobs; a learned press does
    // nothing.
    // scene (issue #259, ADR 0303): SCENE's bar of the scene at position
    // `step` in the scenes' order (a value action); scene_page: PAGE ◂
    // (`step` 0) or ▸ (1) on SCENE's grid (presses, not by modulator).
    // gate_page (issue #299): the GATE tile, its page or back (a press, not
    // by modulator).
    enum class Kind : std::uint8_t { on, select, asn, page, ctl, step, target, targets, pickup, type, scene, scene_page, gate_page };
    Kind kind = Kind::select;
    std::size_t modulator = 0; // 0..15 (not for page, target, targets, scene_page)
    ModCtl ctl = ModCtl::count; // ctl only
    std::size_t step = 0;       // step: STEP's step value 0..15 (issue #123); scene: the scene's position; scene_page: 0 ◂, 1 ▸
    std::size_t row = 0;        // target only: the row in bank order, 0..255
    ModHandle handle = ModHandle::to; // target only
    friend bool operator==(const ModAction&, const ModAction&) = default;
};
// "mod_m01_on", "mod_m16_select", "mod_m03_asn", "mod_page"; the editor's
// controls by modulator (absolute, as the tiles): "mod_m03_lfo_rate",
// "mod_m07_random_seed", "mod_m11_macro_value", "mod_m03_env_attack",
// "mod_m06_note_low", "mod_m09_step_glide"; STEP's step values
// "mod_m09_step_v01" .. "mod_m09_step_v16" (value actions, free-knob targets);
// the target list's range handles by row of the selected modulator,
// "mod_sel_target_01_from", "mod_sel_target_01_to" .. (value actions,
// free-knob targets; issue #124, ADR 0188; the old "mod_sel_target_01_depth"
// parses as _to), and "mod_targets" (a press: the TARGETS toggle). Issue
// #128: MACRO's Knob choice "mod_m03_macro_pickup" (a press toggles PICKUP /
// JUMP). Issue #242: the type squares "mod_m03_type" (panel knobs only).
// Issue #259: SCENE's Default and Smooth "mod_m13_scene_default",
// "mod_m13_scene_smooth" (value actions), its bars by the scene's position
// "mod_m13_scene_v01" .. (value actions; "_v100" past 99), and PAGE ◂ ▸
// "mod_scene_prev", "mod_scene_next" (presses). Issue #299: the GATE's
// "mod_m03_gate_on" (a press), "mod_m03_gate_low", "_low_to", "_high",
// "_high_to", "_smooth" (value actions), and its page "mod_gate_page".
[[nodiscard]] std::string mod_action_name(const ModAction& action);
[[nodiscard]] std::optional<ModAction> parse_mod_action(std::string_view name);
// A mapping saved before ADR 0188 binds "mod_sel_target_NN_depth": renamed
// to "mod_sel_target_NN_to". Returns how many were renamed.
std::size_t migrate_mod_depth_actions(engine::Mapping& mapping);
// A knob: a value action (a CC sets it on every move), and a free knob's
// target. The choices are presses.
[[nodiscard]] bool is_mod_value_action(std::string_view name);
// A learned press, as a tap: ON toggles, select and ASN select (an empty slot
// is not filled from MIDI), page turns, a choice moves to its next choice.
// True when the engine took a change.
bool perform_mod_action(ViewModel& model, ModulatorsUi& ui, const ModAction& action);
// A learned knob (or a free knob) at `normal` (0..1 along the tile). False
// when it isn't a knob or the modulator isn't of its type.
bool perform_mod_value(ViewModel& model, const ModAction& action, float normal);
// A knob's 0..1 now; none when the modulator isn't of its type (the free
// knob's target is gone).
[[nodiscard]] std::optional<float> mod_knob_normal(const ViewModel& model, const ModAction& action);

// ---------------------------------------------------------------------------
// Panel knobs (issue #238, ADR 0275, 0276): the editor is one panel, the
// open (selected) modulator's.

// "mod_m03".
[[nodiscard]] std::string mod_panel_id(std::size_t modulator);
// Its controls in reading order, each with its kind (issue #242, ADR 0279:
// the choices join the knobs): the type squares in the header (a choice of
// the 6 types, "mod_m03_type"), then the top row left to right (choices and
// knobs), then STEP's steps (its grid starts in the top row, right of the
// choices; the steps up to its count), then the row below. LFO: Type, Shape,
// Rate Mode, Feel, Retrig, Rate, Phase, Track; ENV: Type, Mode, Trigger,
// Every, Track, Attack, Decay, Sustain, Release, Velocity; NOTE: Type,
// Source, Release, Low, High, Glide, Track; RANDOM: Type, Trigger, Division,
// Seed, Smooth, Track; MACRO: Type, A, A Inv, Op, B, B Inv (issue #441),
// Value, Smooth, Knob (PICKUP / JUMP, issue #128);
// STEP: Type, Count, Length, the steps, Glide, Retrig; SCENE (issue
// #259, ADR 0303): Type, Default, Smooth, then the bars of the scenes in
// view (`scenes_shown` from position `scene_first`; PAGE stays off). CLEAR,
// the TARGETS toggle and the target list stay off. Its id is mod_panel_id;
// no areas or rects (the component adds them). No controls for an empty
// slot (no panel). `gate` (issue #299): the GATE's page is shown: Type, then
// On, Low, Low To, High, High To, Smooth.
[[nodiscard]] KnobPanel mod_knob_panel(std::size_t modulator, const engine::ModulatorSettings& s,
                                       std::size_t scene_first = 0, std::size_t scenes_shown = 0, bool gate = false);

// ---------------------------------------------------------------------------
// Debug (--demo-modulators=<state>): a bank in the engine, outputs drawn
// from the settings (no audio device needed), MODULATORS latched.

struct ModulatorsDemo {
    std::string name;
    std::array<engine::ModulatorSettings, engine::modulator_count> bank{}; // none: left empty
    std::vector<engine::ModAssignment> assignments;
    std::size_t selected = 0;
    std::size_t page = 0;
    bool outputs = true; // the overlay's outputs
    bool targets = false; // issue #124: T05 FX2 DISTORTION and T03 MFX1 ARP added; the TARGETS toggle open
    bool gate = false;    // issue #299: the GATE's page open
    std::size_t target_first = 0; // the list scrolled (targets-end: to its last rows)
    // Issue #125: assign mode latched for this modulator, on this tab (none:
    // MODULATORS). Issue #126: the bracket demos' tab too.
    std::optional<std::size_t> assign;
    std::optional<Tab> assign_tab;
    // Issue #259: scenes made in the engine (by name), SCENE values by
    // position for the selected modulator, and the current scene the
    // overlay shows (by position; none: no current scene).
    std::vector<std::string> scenes;
    std::vector<std::pair<std::size_t, float>> scene_values;
    std::optional<std::size_t> scene_now;
};
// bank (two of each type, some off, target counts), empty, page2 (bank, M11
// selected on page 2), full (all 16 typed), off (bank, all switched off);
// the editor (issue #121) on the bank with a type selected: lfo (M2), random
// (M7), macro (M11), macro-op (M11: M2 x INV M3; issue #441), env (M3: ADSR
// on NOTE T01), note (M6: PITCH C1-C5, SEL,
// FALL; issue #122), step (M9: 16 steps of 1/16, a pattern; issue #123);
// the target list (issue #124): targets (M1, 14 targets of every domain:
// active, an empty slot, a choice, SEL), targets-step (M9 with them),
// targets-end (as targets, scrolled to the last rows); assign mode (issue
// #125): assign (M1 assigning, M3 ENV selected: its knobs outlined, two of
// them assigned), assign-fx (M1 on TRACK FX: T01 FX2 DRIVE -40%, FX4 CUTOFF
// +60%; with --demo-track-fx=n4), assign-shape (M3 on CONTEXT: T01 CUTOFF
// +60%; with --demo-shape), assign-master (M1 on MASTER: DELAY FDBK +35%);
// brackets on the targets (issue #126): brackets (TRACK FX, with
// --demo-track-fx=n4: two on Drive, MAX on Cutoff, a dashed one, four on a
// Mix, MIN on Level), brackets-shape (SHAPE, with --demo-shape),
// brackets-master (MASTER), brackets-busy (all 16 on 17 TRACK FX targets);
// SCENE (issue #259): scene (M13 a SCENE, 10 scenes, 03 CHORUS current),
// scene-page2 (as scene, 09 BRIDGE current: the page follows it at 1280),
// scene-none (as scene, no current scene: DEFAULT lit); the GATE (issue
// #299): gate (M1 an LFO gated 30 / 70%, M9 and M11 gated too; its page
// open), gate-step (as gate, M9 selected, the page closed); synced lengths as
// targets (issue #301): lengths (M11 at 62% on M2's, M7's and M9's lengths
// and M1's FREE Rate; M2 LFO selected), lengths-random (M7), lengths-step
// (M9), lengths-targets (M11's target list), lengths-assign (M11 assigning,
// M9 selected).
[[nodiscard]] std::optional<ModulatorsDemo> parse_modulators_demo(std::string_view name);
// The demo's bank and assignments into the engine (through the view model),
// its scenes and SCENE values.
void demo_modulators_setup(ViewModel& model, const ModulatorsDemo& demo);
// The overlay's current scene (issue #259): the demo's scene_now as the
// readout's scene, and each SCENE modulator's output from it.
void demo_scene_overlay(ViewModel::ModulatorsView& view, const ViewModel::ScenesView& scenes,
                        const ModulatorsDemo& demo);
// An output for a typed modulator at `now_ms` at `bpm`, worked out from its
// settings (the engine's shapes; ENV, NOTE: a stand-in pattern), gated
// (mod_gated).
// Issue #441: in its bank, a MACRO with inputs worked out from theirs.
[[nodiscard]] float demo_modulator_output(std::span<const engine::ModulatorSettings, engine::modulator_count> bank,
                                          std::size_t modulator, double now_ms, double bpm);
[[nodiscard]] float demo_modulator_output(const engine::ModulatorSettings& s, std::size_t modulator, double now_ms,
                                          double bpm);
// A STEP's playing step at `now_ms` (the readout's `step`); -1 for the other
// types.
[[nodiscard]] int demo_modulator_step(const engine::ModulatorSettings& s, double now_ms, double bpm);

} // namespace pun::ui
