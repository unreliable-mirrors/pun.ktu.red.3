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
// - 220 (and 400 until #147's edit strip): the step tiles under the line, as
//   wide as they play (24 px a bar: bars x repeat; at least 44 px, a target),
//   with the step's number, its scene's name, its length (◆ when the length
//   or repeat differs from the default) and, in the playing tile, the bar
//   cells as the playhead. The cued step is dashed with the 40% fill; the
//   step after the playing one is dashed (CHAIN NEXT). The strip scrolls by
//   drag or wheel, and follows the playing step (a hand scroll waits for the
//   next step).
// - A tap on a step (a tile, or its block in the map) jumps to it on the
//   next bar line while the chain plays, and plays the chain from it when
//   stopped.
// - The empty chain: "+ CHAIN ON A SCENE ADDS IT", ▶ CHAIN greyed.
//
// Message thread only.

#include <pun/engine/chain.hpp>
#include <pun/engine/event.hpp>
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
// A number of bars as m:ss at `tempo_bpm` and `beats_per_bar`.
[[nodiscard]] std::string bars_clock(std::uint32_t bars, double tempo_bpm, std::uint32_t beats_per_bar);

struct ChainTimeText {
    std::string bars;  // "BAR 012 / 128" (elapsed padded to the total's digits)
    std::string clock; // "0:24 / 4:16"
    friend bool operator==(const ChainTimeText&, const ChainTimeText&) = default;
};
[[nodiscard]] ChainTimeText chain_time_text(std::uint32_t elapsed, std::uint32_t total, double tempo_bpm,
                                            std::uint32_t beats_per_bar);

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
    Rect play, now, map, time, loop, resume, height; // resume empty unless HELD; map empty when narrow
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
    bool diamond = false;
    ChainTileState state = ChainTileState::idle;
    std::string status;      // "BAR 3/8 · 1/2", "HELD", "CUED · NEXT BAR", "NEXT", "END" ...
    std::uint32_t cells = 0; // the playing tile's bar cells (bars x repeat)
    int bar = -1;            // the playing cell (bars before it are played)
    bool held = false;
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
};
// playing, held, cued, stopped, empty, loop.
[[nodiscard]] std::optional<ChainDemo> parse_chain_demo(std::string_view name);
// The chain's steps over `scenes` (lengths and repeats varied, a few ◆).
void demo_chain_setup(ViewModel& model, std::span<const engine::SceneId> scenes, const ChainDemo& demo);
// The position from the time (120 BPM, 4/4: a bar every 2 s), into state.chain.
void demo_chain_state(ViewState& state, const ViewModel::ChainView& chain, const ChainDemo& demo, double now_ms);

} // namespace pun::ui
