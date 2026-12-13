// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A scene cell's clip list (issue #328, ADR 0362): the plain part, unit
// tested without a window. The app's SceneClipList (app/src/ui/SceneClipList)
// draws it over the frame when an empty cell is tapped.
//
// - Sections, in order (each pickable row once):
//   1. + NEW CLIP: an empty clip, 1 bar of the set's meter;
//   2. this track's clips: those on the track (playing or waiting) first,
//      then those in its column of a scene, by the first scene, then the
//      rest ("NOT IN A SCENE");
//   3. every other clip in the set, under a header per track (the row's
//      order); a clip goes under the first track it is used on, clips used
//      on no track of the row under NOT ON A TRACK;
//   4. RECENT CLIPS from the library, newest first, with their age.
//   An empty section is left out (its jump chip is unavailable).
// - Rows: a colour stripe, the name, a sub line (length, track, IN THIS
//   CELL NOW), the first bar as 16 steps (12 in 3/4) and where it is used
//   ("▶ IN 03·05", "NOT IN A SCENE", the age). RECENT rows show their note
//   count instead of the steps (the library lists no notes).
// - Placement: anchored to the cell, below it, or above with no room
//   below; aligned with its left edge, or its right edge near the frame's
//   right edge. 480 px wide (520 at 1920), 5 rows of 56 px (7 at 1920),
//   fewer when neither side has the room.
// - The cursor (the controller's): moves by rows, jumps by sections; the
//   list scrolls to keep it in view under the pinned section header.
// - A pick (pick_clip_into): a clip from the set: the cell points at it,
//   shared (0075); NEW: a new empty clip; RECENT: the loaded contents as a
//   new clip. One scene undo step. Nothing launches, unless the scene is
//   playing: then the cell launches at its quantize, as a tap on it does.
// - HEAR (issue #330, ClipListHear below): a row's clip looped with the
//   cell track's sound before picking it.
//
// Message thread only.

#include <pun/engine/clip.hpp>
#include <pun/engine/scene.hpp>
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

namespace scene_list {
inline constexpr int row_h = 56;       // a pickable row
inline constexpr int title_h = 48;     // scene, track, CLOSE
inline constexpr int chips_h = 50;     // NEW · T0x · TRACKS · RECENT
inline constexpr int foot_h = 40;      // the controller's hint and the count
inline constexpr int section_h = 30;   // a section's header (pinned while scrolling)
inline constexpr int group_h = 28;     // a track's header under OTHER TRACKS
inline constexpr int border = 2;       // the frame, in the track's colour
inline constexpr int gap = 4;          // between the cell and the list
inline constexpr int margin = 8;       // from the frame's edges
inline constexpr int close_w = 88;
inline constexpr int min_rows = 2;
inline constexpr std::size_t where_max = 3; // scenes named in "IN 03·05·07", then "+N"
inline constexpr int hear_w = 80;     // a row's HEAR button at its right end (issue #330; a 44 px target and more)
// 520 px and 7 rows at 1920 wide and up; 480 and 5 below.
[[nodiscard]] int width_for(int frame_width) noexcept;
[[nodiscard]] int rows_for(int frame_width) noexcept;
// The whole list's height with `rows` rows showing.
[[nodiscard]] int height_for(int rows) noexcept;
} // namespace scene_list

enum class ClipListSection : std::uint8_t { new_clip, this_track, other_tracks, recent };
inline constexpr std::size_t clip_list_sections = 4;
enum class ClipPickKind : std::uint8_t { new_clip, set_clip, recent };

// A track as the TRACKS row shows it (in the row's order).
struct ClipListTrack {
    std::size_t engine_track = 0;
    std::string number;  // "T02"
    std::string name;    // "BASS", empty while it has its default name
    std::uint8_t colour = 0;
    // "T02 BASS", or "T02".
    [[nodiscard]] std::string label() const { return name.empty() ? number : number + " " + name; }
};

// A RECENT CLIPS entry (the clip library's, platform::RecentClip).
struct ClipListRecent {
    std::string name;
    std::uint32_t beats = 4;
    std::uint32_t notes = 0;
    std::int64_t kept_at_unix_ms = 0;
};

struct ClipListInput {
    const ViewModel::ScenesView* view = nullptr; // scenes, the tracks' clips
    std::vector<ViewModel::SceneClip> clips;     // every clip in the set (ViewModel::set_clips)
    std::vector<ClipListTrack> tracks;           // the row's tracks, in its order
    engine::SceneId scene = engine::no_scene;    // the cell
    std::size_t track = 0;                       // its engine track
    engine::ClipId current = engine::no_clip;    // the cell's clip (CHANGE CLIP, #329): marked
    std::vector<ClipListRecent> recent;          // newest first
    std::int64_t now_unix_ms = 0;
    std::uint32_t meter = engine::clip_beats_per_bar; // the set's beats a bar
};

// Colours of rows and headers: a track's palette index, or one of these.
inline constexpr int clip_list_green = -1;    // NEW, OTHER TRACKS, NOT ON A TRACK
inline constexpr int clip_list_lavender = -2; // RECENT CLIPS

struct ClipListRow {
    ClipPickKind kind = ClipPickKind::new_clip;
    ClipListSection section = ClipListSection::new_clip;
    engine::ClipId clip = engine::no_clip; // set_clip
    std::size_t recent = 0;                // recent: the entry's index
    std::string name;
    std::string sub;    // "2 BARS", "T03 · 2 BARS", "EMPTY · 1 BAR · 4/4", "LIBRARY · 2 BARS", "IN THIS CELL NOW"
    std::string where;  // "▶ IN 03·05", "IN 02", "NOT IN A SCENE", "2 DAYS AGO"
    int colour = clip_list_green;
    bool show_steps = false;
    std::array<bool, 16> steps{};
    std::uint32_t step_count = 16;
    std::uint32_t notes = 0; // recent: shown instead of the steps
    bool on_track = false;   // playing or waiting on the cell's track
    bool current = false;    // the cell's clip now: dimmed, a pick changes nothing
    friend bool operator==(const ClipListRow&, const ClipListRow&) = default;
};

// What the list body shows from the top, with its y in the body.
struct ClipListItem {
    enum class Kind : std::uint8_t { section, group, row };
    Kind kind = Kind::row;
    ClipListSection section = ClipListSection::new_clip;
    std::string label;      // a header's
    int colour = clip_list_green;
    std::size_t row = 0;    // Kind::row: the index into rows
    int y = 0;
    int h = 0;
    friend bool operator==(const ClipListItem&, const ClipListItem&) = default;
};

struct ClipList {
    std::string title;     // "SCENE 07 · T02 BASS", "CHANGE CLIP · SCENE 03 · T02 BASS"
    std::string sub;       // what a pick does
    std::string anchor;    // "PICKING" / "CHANGING" (the cell's word; the arrow is drawn)
    std::string anchor_sub; // "SCENE 07 · T02"
    std::vector<ClipListRow> rows;   // the pickable rows, in order
    std::vector<ClipListItem> items; // headers and rows
    int content_h = 0;               // the body's whole height
    std::array<std::optional<std::size_t>, clip_list_sections> starts{}; // a section's first row
    std::array<std::string, clip_list_sections> chips{};                 // NEW, T02, TRACKS, RECENT

    [[nodiscard]] ClipListSection section_of(std::size_t row) const noexcept;
    // The row at `y` in the body (headers: none).
    [[nodiscard]] std::optional<std::size_t> row_at(int y) const noexcept;
    // The item of row `row`.
    [[nodiscard]] const ClipListItem* item_of(std::size_t row) const noexcept;
    // The row the list opens on: the cell's clip when marked, else 0.
    [[nodiscard]] std::size_t first_cursor() const noexcept;
};

[[nodiscard]] ClipList build_clip_list(const ClipListInput& input);

// The cursor: `delta` rows on, clamped to the list.
[[nodiscard]] std::size_t clip_list_move(const ClipList& list, std::size_t cursor, int delta) noexcept;
// SHIFT + turn: the next section's first row (dir > 0), or back to this
// section's first row, or the previous section's when already there.
[[nodiscard]] std::size_t clip_list_jump(const ClipList& list, std::size_t cursor, int dir) noexcept;
// The first row of a section (a chip); nullopt when it is empty.
[[nodiscard]] std::optional<std::size_t> clip_list_start(const ClipList& list, ClipListSection section) noexcept;
// The body's scroll (0..content_h - body_h) that shows row `cursor` whole,
// under the pinned section header, moving as little as it can.
[[nodiscard]] int clip_list_scroll_for(const ClipList& list, std::size_t cursor, int scroll, int body_h) noexcept;
[[nodiscard]] int clip_list_clamp_scroll(const ClipList& list, int scroll, int body_h) noexcept;
// The section header pinned at the body's top at `scroll` (none at 0 or
// when the header is where it would be anyway).
[[nodiscard]] const ClipListItem* clip_list_pinned(const ClipList& list, int scroll) noexcept;

// "IN 03·05", "IN 01·02·04 +2", "NOT IN A SCENE".
[[nodiscard]] std::string clip_where(const ViewModel::ScenesView& view, engine::ClipId clip);

// ---------------------------------------------------------------------------
// Placement (frame coordinates)

struct ClipListPlacement {
    Rect list;
    Rect bridge;            // 4 px in the track's colour between the cell and the list
    int rows = 0;           // rows showing in the body
    bool down = true;       // below the cell
    bool right_aligned = false;
    friend bool operator==(const ClipListPlacement&, const ClipListPlacement&) = default;
};
// `cell` in frame coordinates; the frame `frame_w` x `frame_h`.
[[nodiscard]] ClipListPlacement place_clip_list(Rect cell, int frame_w, int frame_h) noexcept;

// The list's parts (list coordinates: its top left at 0, 0).
struct ClipListLayout {
    Rect title;
    Rect close;
    std::array<Rect, clip_list_sections> chips{};
    Rect body;
    Rect foot;
};
[[nodiscard]] ClipListLayout layout_clip_list(int width, int rows) noexcept;

// A row's parts (row coordinates, 56 px tall): the stripe, the name and sub
// lines, the 16 steps (6 x 12, 8 apart), where it is used and, at the right
// end, `hear_w` px for a per-row button (HEAR, issue #330; 0: none).
struct ClipRowLayout {
    Rect stripe, text, steps, where, hear;
};
[[nodiscard]] ClipRowLayout layout_clip_row(int width, int hear_w = 0) noexcept;

// ---------------------------------------------------------------------------
// The controller (MIDI learn, the mapping): scene_list_<part>.

enum class ClipListAction : std::uint8_t {
    turn,    // scene_list_turn: a knob or encoder (a value action), each 1/127 a row
    prev,    // scene_list_prev / scene_list_next: a row (SHIFT held: a section)
    next,
    pick,    // scene_list_pick: the encoder's push
    shift,   // scene_list_shift: held, turns jump sections
    close,   // scene_list_close
    jump_new,     // scene_list_new, scene_list_track, scene_list_tracks, scene_list_recent: the chips
    jump_track,
    jump_tracks,
    jump_recent,
    hear,    // scene_list_hear: HEAR on the cursor's row, or stops it (issue #330)
};
inline constexpr std::size_t clip_list_action_count = 11;
[[nodiscard]] std::string_view clip_list_action_name(ClipListAction action) noexcept;
[[nodiscard]] std::optional<ClipListAction> parse_clip_list_action(std::string_view name) noexcept;
[[nodiscard]] bool is_clip_list_value_action(std::string_view name) noexcept; // scene_list_turn

// A knob's turns as rows: the first message only sets where it is; each
// later one moves by (new - old) * 127 rows, the remainder kept.
class ClipListTurn {
public:
    // `value` 0..1. Rows to move (0 for the first message).
    int turn(float value) noexcept;
    void reset() noexcept { last_ = -1.0f; }

private:
    float last_ = -1.0f;
};

// ---------------------------------------------------------------------------
// A pick

struct ClipPickResult {
    bool changed = false;  // the cell's slot changed (one scene undo step)
    bool launched = false; // the scene plays: the cell launched at its quantize
    engine::ClipId clip = engine::no_clip;
};
// Puts `row`'s clip into the cell. `loaded`: a RECENT row's contents (read
// from the library); a RECENT row without it changes nothing. `meter`: the
// set's beats a bar (NEW's length).
ClipPickResult pick_clip_into(ViewModel& model, engine::SceneId scene, std::size_t track, const ClipListRow& row,
                              const engine::ClipContents* loaded, std::uint32_t meter);

// ---------------------------------------------------------------------------
// HEAR (issue #330, ADR 0362): a row's clip looped with the cell track's
// sound, on CUE when there is one, else on MAIN (the engine's HEAR player).
//
// - Rows of the set's clips have HEAR. NEW has none (it is empty), nor
//   have RECENT rows (their clip isn't in the set until a pick loads it).
// - One at a time: a HEAR on another row replaces it; on the row hearing,
//   it stops.
// - It stops when the list closes, at a pick, and when the engine stops it
//   (STOP ALL, PANIC, its clip removed): the status it had goes off.
// - A start the engine never answers (no audio running) is let go after
//   answer_ms.

[[nodiscard]] bool clip_list_can_hear(const ClipListRow& row) noexcept;

// A row's HEAR button: none, ▷ HEAR, waiting for the next bar, ■ HEAR.
enum class ClipHearLook : std::uint8_t { none, idle, waiting, playing };

class ClipListHear {
public:
    static constexpr double answer_ms = 2000.0;
    enum class Result : std::uint8_t { none, started, stopped, refused };

    // A tap on `row`'s HEAR, or scene_list_hear on it: starts it with
    // `track`'s sound, or stops it when `row` is the one hearing. `cue_live`:
    // where it will play until the engine says.
    Result toggle(ViewModel& model, std::size_t track, const ClipListRow& row, bool cue_live, double now_ms);
    // The list closes, a pick: stops it. True when one ran.
    bool stop(ViewModel& model);
    // Once per frame: follows the engine's status. True when what shows
    // changed (the state, CUE / MAIN, or it ended).
    bool poll(const engine::HearStatus& status, double now_ms) noexcept;

    [[nodiscard]] bool active() const noexcept { return clip_ != engine::no_clip; }
    [[nodiscard]] engine::ClipId clip() const noexcept { return clip_; }
    [[nodiscard]] std::size_t track() const noexcept { return track_; }
    [[nodiscard]] bool playing() const noexcept { return active() && state_ == engine::HearState::playing; }
    [[nodiscard]] bool on_cue() const noexcept { return on_cue_; }
    [[nodiscard]] ClipHearLook look(const ClipListRow& row) const noexcept;
    // The list's foot while it runs: "HEARING BASS_A ON CUE",
    // "BASS_A FROM THE NEXT BAR ON CUE", "HEARING BASS_A ON MAIN · THE
    // AUDIENCE HEARS IT"; empty when off.
    [[nodiscard]] std::string line(std::string_view name) const;
    // On MAIN: the foot warns.
    [[nodiscard]] bool warns() const noexcept { return active() && !on_cue_; }

private:
    void clear() noexcept;

    engine::ClipId clip_ = engine::no_clip;
    std::size_t track_ = 0;
    engine::HearState state_ = engine::HearState::waiting;
    bool on_cue_ = false;
    bool seen_ = false; // the engine's status has shown it
    double asked_ms_ = 0.0;
};

} // namespace pun::ui
