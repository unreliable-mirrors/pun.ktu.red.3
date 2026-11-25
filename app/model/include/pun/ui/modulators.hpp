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
//   bank's count, PAGE at 220, HEIGHT); right of them the editor's place
//   (#121; a placeholder here).
// - Tile zones: the top left 44 px is ON, the top right 44 px ASN, the rest
//   selects. A mini tile: its lower 20 px are ASN, the rest selects (and
//   unfolds the row to 220). ASN's assign mode is #125: a tap on ASN selects
//   the modulator for now.
// - MIDI learn (absolute, by modulator: the bank is global, 0064): app
//   actions "mod_m01_on", "mod_m01_select", "mod_m01_asn" .. "mod_m16_*",
//   and "mod_page". Presses only (no value actions yet; #128 maps the rest).
//
// Message thread only.

#include <pun/engine/mod_matrix.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/view_model.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

// ---------------------------------------------------------------------------
// What a tile says

// "LFO", "ENV", "NOTE", "RANDOM", "STEP", "MACRO"; "" for none.
[[nodiscard]] std::string_view mod_type_name(engine::ModType type) noexcept;
// "M1" .. "M16".
[[nodiscard]] std::string mod_slot_name(std::size_t modulator);
// A note-driven source's track: "T03" (engine track 2), "SEL".
[[nodiscard]] std::string mod_track_text(float note_track);
// An LFO's rate: "1 BAR", "1/8T", "2 BARS D" (synced); "2.50 HZ" (FREE).
[[nodiscard]] std::string lfo_rate_text(const engine::ModulatorSettings& s);
// The key settings, one line (0064):
//   LFO     "SINE · 1 BAR", "S&H · 1/8T · NOTE T02", "TRI · 0.50 HZ · SCENE"
//   ENV     "ADSR · NOTE T03", "AD · GRID 1/4"
//   NOTE    "VEL · T03 · HOLD", "PITCH · SEL · FALL", "AT · T01"
//   RANDOM  "1/16 · SEED 42", "NOTE T03 · SEED 7"
//   STEP    "16 STEPS · 1/16", "8 STEPS · 1/8 · SCENE"
//   MACRO   "62% · 20 MS"
//   none    ""
[[nodiscard]] std::string modulator_summary(const engine::ModulatorSettings& s);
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
} // namespace mods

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

private:
    std::size_t selected_ = 0;
    std::size_t page_ = 0;
};

// A tap on a tile's zone, through the view model: ON toggles it; an empty
// slot gets new_modulator_settings(); every tap on a slot selects it. True
// when the engine took a change (false for a select only, or a refusal).
bool tap_modulator(ViewModel& model, ModulatorsUi& ui, std::size_t modulator, ModZone zone);

// ---------------------------------------------------------------------------
// MIDI learn

struct ModAction {
    enum class Kind : std::uint8_t { on, select, asn, page };
    Kind kind = Kind::select;
    std::size_t modulator = 0; // 0..15 (not for page)
    friend bool operator==(const ModAction&, const ModAction&) = default;
};
// "mod_m01_on", "mod_m16_select", "mod_m03_asn", "mod_page".
[[nodiscard]] std::string mod_action_name(const ModAction& action);
[[nodiscard]] std::optional<ModAction> parse_mod_action(std::string_view name);
// A learned press, as a tap: ON toggles, select and ASN select (an empty slot
// is not filled from MIDI), page turns. True when the engine took a change.
bool perform_mod_action(ViewModel& model, ModulatorsUi& ui, const ModAction& action);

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
};
// bank (two of each type, some off, target counts), empty, page2 (bank, M11
// selected on page 2), full (all 16 typed), off (bank, all switched off).
[[nodiscard]] std::optional<ModulatorsDemo> parse_modulators_demo(std::string_view name);
// The demo's bank and assignments into the engine (through the view model).
void demo_modulators_setup(ViewModel& model, const ModulatorsDemo& demo);
// An output for a typed modulator at `now_ms` at `bpm`, worked out from its
// settings (the engine's shapes; ENV, NOTE: a stand-in pattern).
[[nodiscard]] float demo_modulator_output(const engine::ModulatorSettings& s, std::size_t modulator, double now_ms,
                                          double bpm);

} // namespace pun::ui
