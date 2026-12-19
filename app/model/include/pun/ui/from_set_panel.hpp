// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The FROM SET panel (issue #450, ADR 0474): the plain part, unit tested
// without a window. The app's FromSetPanel (app/src/ui/FromSetPanel) draws it
// in SHAPE's place (the frame's SOUND block) at every size.
//
//   FROM SET | DRUMS  READ ONLY  7 TRACKS · 18 CLIPS · 124 BPM    STOP  OTHER SET  CLOSE
//   Track     Sound A     Sound B     Track FX     MIDI FX     Clips
//   01 KICK   SAMPLE ...  NO B        DIST · EQ    NO MIDI FX  VERSE  FILL  DROP
//   ...                                                        (a "+N" for what doesn't fit)
//   Tap a track up top   PICKED T04 BASS · CHORUS. THE LIT KEY COPIES IT      1-4 OF 7
//   INTO 02 BASS   COPY TRACK  TRACK OVER  SOUND  TRACK FX  MIDI FX  CLIP  ALL CLIPS  ▲ ▼
//
// - Picking a set: the recent sets (newest first, this set left out, a
//   missing one dim), FILE... for a chooser.
// - One tap hears and picks (ADR 0474 item 3): the item gets a lavender
//   frame and lights the key that copies it; a sound or a clip also plays
//   (the preview, #449), TRACK FX and MIDI FX tiles only pick.
// - The copy keys (item 5): TRACK into the selected track when it's empty,
//   else the first free one (named on the key); TRACK OVER nn over the
//   selected track after the two-step confirm; SOUND, TRACK FX, MIDI FX,
//   CLIP and ALL CLIPS into the selected track. Each copy is one step of the
//   set's UNDO (Ctrl+Z / Ctrl+Y and the mappable UNDO / REDO, issue #461):
//   the panel has no UNDO key of its own (ADR 0481).
// - ▲ ▼ move the picked row (the view follows); every key, the rows and the
//   items are app actions ("fromset_...").

#include <pun/ui/frame_layout.hpp>
#include <pun/ui/from_set.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

// ---------------------------------------------------------------------------
// What is picked

enum class FromSetItem : std::uint8_t { none, track, sound_a, sound_b, track_fx, midi_fx, clip };

struct FromSetPick {
    FromSetItem item = FromSetItem::none;
    std::size_t row = 0;  // the outline's track (index into FromSetOutline::tracks)
    std::size_t clip = 0; // item clip: the index into that track's clips
    friend bool operator==(const FromSetPick&, const FromSetPick&) = default;
};

// The copy keys, in their order on the panel.
enum class FromSetKey : std::uint8_t { track, track_over, sound, track_fx, midi_fx, clip, all_clips, count };
inline constexpr std::size_t from_set_key_count = static_cast<std::size_t>(FromSetKey::count);

// The key a pick lights (none: nothing picked).
[[nodiscard]] std::optional<FromSetKey> from_set_lit_key(const FromSetPick& pick) noexcept;
// Whether a pick can be heard (a sound that is there, a clip).
[[nodiscard]] bool from_set_pick_plays(const FromSetOutline& outline, const FromSetPick& pick) noexcept;
// The pick still names something in `outline` (else: nothing picked).
[[nodiscard]] FromSetPick from_set_valid_pick(const FromSetOutline& outline, const FromSetPick& pick) noexcept;

// What this set's tracks look like to the keys: the selected track, whether
// it's on the row and empty, the first free track's place and number.
struct FromSetInto {
    std::size_t selected = 0;      // engine track
    std::string selected_number;   // "02" (its place on the row)
    std::string selected_name;     // "BASS_LOOP" (the row's name)
    bool on_row = true;
    bool empty = false;            // from_set_track_empty
    std::optional<std::size_t> free; // the first free engine track
    std::string free_number;         // "08": where it lands on the row
};

// A key's two lines ("COPY TRACK", "> NEW 08"), and whether it can act now.
struct FromSetKeyLook {
    std::string text;
    std::string detail;
    bool enabled = false;
    bool lit = false;
};
[[nodiscard]] FromSetKeyLook from_set_key_look(FromSetKey key, const FromSetOutline& outline, const FromSetPick& pick,
                                               const FromSetInto& into);

// The copy a key makes for the pick (none: the key can't act). TRACK OVER is
// the confirmed copy over the selected track.
[[nodiscard]] std::optional<FromSetRequest> from_set_request(FromSetKey key, const FromSetOutline& outline,
                                                             const FromSetPick& pick, const FromSetInto& into);

// "T04 BASS", "T04 BASS · CHORUS 8 BARS": the pick as the panel names it.
[[nodiscard]] std::string from_set_pick_text(const FromSetOutline& outline, const FromSetPick& pick);
// The line over the keys after a pick: "PICKED T04 BASS · CHORUS 8 BARS. THE LIT KEY COPIES IT".
[[nodiscard]] std::string from_set_picked_note(const FromSetOutline& outline, const FromSetPick& pick);
// TRACK OVER's question: "REPLACE T02 BASS_LOOP WITH T01 KICK? ✓ TO REPLACE, CTRL+Z BRINGS IT BACK".
[[nodiscard]] std::string from_set_confirm_note(const FromSetOutline& outline, const FromSetPick& pick,
                                                const FromSetInto& into);
// "7 TRACKS · 18 CLIPS · 124 BPM 4/4".
[[nodiscard]] std::string from_set_summary(const FromSetOutline& outline);
// A clip's length: "1 BAR", "8 BARS".
[[nodiscard]] std::string from_set_bars_text(std::uint32_t bars);
// A sound's kind as the tile's small line ("SAMPLE", "OSC", "KEYMAP", "SPEECH").
[[nodiscard]] std::string_view from_set_kind_text(FromSetSoundKind kind) noexcept;
// A chain's small line: "1 EFFECT", "2 EFFECTS"; and its names: "DIST · EQ".
[[nodiscard]] std::string from_set_chain_count(std::size_t effects);
[[nodiscard]] std::string from_set_chain_names(const std::vector<std::string>& effects);

// ---------------------------------------------------------------------------
// Layout

namespace from_set_panel {
inline constexpr int pad = 8;
inline constexpr int gap = 6;
inline constexpr int header_h = 44;
inline constexpr int head_h = 18;    // the column heads, the line over the keys
inline constexpr int key_h = 44;
inline constexpr int row_tall = 64;  // a panel of tall_from px or more
inline constexpr int row_short = 44;
inline constexpr int tall_from = 560;
inline constexpr int clip_w = 124;   // a clip tile
// "+N" is square: a row's height
inline constexpr int arrow_w = 44;   // ▲ ▼
inline constexpr int title_w = 120;
inline constexpr int stop_w = 88;
inline constexpr int other_w = 150;
inline constexpr int close_w = 110;
inline constexpr int file_w = 130;
} // namespace from_set_panel

enum class FromSetColumn : std::uint8_t { track, sound_a, sound_b, track_fx, midi_fx, clips, count };
inline constexpr std::size_t from_set_column_count = static_cast<std::size_t>(FromSetColumn::count);

struct FromSetPanelLayout {
    int width = 0;
    int height = 0;
    Rect title;    // FROM SET
    Rect name;     // the set's name, READ ONLY, the status: up to the buttons
    Rect stop, other_set, close; // browsing
    Rect file;                   // picking a set (with close)
    std::array<Rect, from_set_column_count> heads{}; // the column heads (x, w per column)
    int rows_y = 0;
    int row_h = from_set_panel::row_short;
    std::size_t rows_shown = 0;
    std::size_t clips_fit = 0;      // clip tiles in a row when all of its clips fit
    std::size_t clips_fit_more = 0; // and beside a "+N"
    Rect into_label; // "Tap a track up top"
    Rect into;       // INTO 02 BASS_LOOP
    Rect note;       // the line over the keys
    Rect range;      // "1-4 OF 7", over ▲ ▼
    std::array<Rect, from_set_key_count> keys{};
    Rect confirm_no, confirm_yes; // ✕ ✓, in TRACK OVER's place while it asks
    Rect up, down;
    // Picking a set: the list's head and its rows.
    Rect list_head;
    std::size_t list_shown = 0;
};

// In the panel's own coordinates (its bounds: the frame's SOUND block).
[[nodiscard]] FromSetPanelLayout layout_from_set_panel(int width, int height) noexcept;
// Row `shown` (0: the first shown) of the browse grid, in column `column`
// (clips: the whole clip area).
[[nodiscard]] Rect from_set_cell(const FromSetPanelLayout& layout, std::size_t shown, FromSetColumn column) noexcept;
// A recent set's row in the picking list.
[[nodiscard]] Rect from_set_list_row(const FromSetPanelLayout& layout, std::size_t shown) noexcept;

// A row's clip tiles: which clips show from `offset`, and the "+N".
struct FromSetClipTiles {
    std::size_t first = 0;
    std::size_t count = 0;
    std::size_t hidden = 0; // N of "+N" (0: no "+N")
    std::vector<Rect> tiles;
    Rect more;
};
[[nodiscard]] FromSetClipTiles from_set_clip_tiles(const FromSetPanelLayout& layout, std::size_t shown,
                                                   std::size_t clips, std::size_t offset);
// The offset after a tap on "+N" (wraps to the first).
[[nodiscard]] std::size_t from_set_next_clip_offset(const FromSetPanelLayout& layout, std::size_t clips,
                                                    std::size_t offset) noexcept;
// The offset that shows clip `clip` (kept when it shows already).
[[nodiscard]] std::size_t from_set_offset_showing(const FromSetPanelLayout& layout, std::size_t clips,
                                                  std::size_t offset, std::size_t clip) noexcept;
// The first row shown so that `row` is in view (kept when it is).
[[nodiscard]] std::size_t from_set_first_showing(std::size_t first, std::size_t shown, std::size_t rows,
                                                 std::size_t row) noexcept;
// "1-4 OF 7" ("" when there are no rows).
[[nodiscard]] std::string from_set_range_text(std::size_t first, std::size_t shown, std::size_t rows);

// ---------------------------------------------------------------------------
// MIDI learn: every part is a press ("fromset_..."). fromset_open opens the
// panel (and closes it when open); the rest act while it is open.
// fromset_undo is gone with the UNDO key (issue #461): a mapping file that
// still names it no longer resolves.

enum class FromSetCtl : std::uint8_t {
    open,
    stop,
    other_set,
    close,
    file,
    copy_track,
    track_over,
    confirm,
    cancel,
    copy_sound,
    copy_track_fx,
    copy_midi_fx,
    copy_clip,
    copy_all_clips,
    row_up,
    row_down,
    pick_track,
    pick_sound_a,
    pick_sound_b,
    pick_track_fx,
    pick_midi_fx,
    pick_clip, // the next clip of the picked row
    count
};
inline constexpr std::size_t from_set_ctl_count = static_cast<std::size_t>(FromSetCtl::count);
[[nodiscard]] std::string_view from_set_action_name(FromSetCtl ctl) noexcept;
[[nodiscard]] std::optional<FromSetCtl> parse_from_set_action(std::string_view name) noexcept;
// The copy key behind a control (none: not a key).
[[nodiscard]] std::optional<FromSetKey> from_set_ctl_key(FromSetCtl ctl) noexcept;
[[nodiscard]] FromSetCtl from_set_key_ctl(FromSetKey key) noexcept;
// What a learn tap at (x, y) picks: browsing (`browsing`) or picking a set.
[[nodiscard]] std::optional<FromSetCtl> from_set_ctl_at(const FromSetPanelLayout& layout, bool browsing, int x,
                                                        int y) noexcept;
// What a learned control's frame and tag go around (empty: not on screen).
[[nodiscard]] Rect from_set_ctl_rect(const FromSetPanelLayout& layout, bool browsing, FromSetCtl ctl) noexcept;

// ---------------------------------------------------------------------------
// The demo (--demo-from-set): a made-up set like the mockup's, to be written
// to a file and opened (seven tracks of every kind, chains, clips).

[[nodiscard]] engine::SetState demo_from_set_state();

} // namespace pun::ui
