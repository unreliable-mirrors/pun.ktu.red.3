// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The keymap editor (issue #201, ADR 0233): the plain part, unit tested
// without a window. The app's KeymapEditorComponent (app/src/ui/KeymapEditor)
// draws it over the SOUND block, opened by SHAPE's EDIT KEYMAP.
//
// - layout_keymap_edit(): the header (title, info line, VEL AXIS, A / B,
//   DONE; compact also the map view's ◀ ▶), the map (keys across, velocity
//   up) with its gutter of velocity bands, the key strip, the selected zone's
//   wave with its tabs and readout, the zone's fields, the actions and the
//   shared row. Compact (a block under 1200 px wide: 1280's 960 px column):
//   an overview strip over the map, 40 keys at a time, and one paged row
//   (ZONE, ZONE, SHARED) instead of the fields' grid and the shared row.
// - The map: KeyView (which keys show), VelScale (the velocity axis, LINEAR
//   or BANDS), MapTile (a zone, or a round-robin stack of zones with the same
//   ranges, as one tile), overlaps, hit-testing, the tap that cycles a
//   stack's members.
// - The selection: the zone order PREV / NEXT step through, FOLLOW PLAY.
// - The zone's fields: their ranges, readouts and edits (a new zone list;
//   the app republishes it through Keymap::make with with_keymap()).
// - Sounding zones from the playheads (Playhead::keymap_zone).
// - MIDI learn: every control is an app action ("keymap_gain"), with words
//   in the mapping table; SHAPE's EDIT KEYMAP is "keymap_edit".
//
// - The editing actions (issue #202): dragging zone edges on the map and
//   the wave's S / E / L tabs, PICK ZONE / LAYER / STACK and group edits,
//   ADD ZONE..., the drop's REPLACE / ADD AS RR, SPLIT KEY / VEL, MERGE ▶,
//   DELETE; each a new zone list, republished the same way, a step of the
//   set's UNDO (issue #457).
//
// Message thread only.

#include <pun/engine/keymap.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/ui/controls.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/set_history.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/view_state.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

namespace keymap_edit {
inline constexpr int pad = 10;              // the block's side margins (as SHAPE's)
inline constexpr int header_h = 60;         // the title and info line, the header's controls
inline constexpr int label_h = shape_ctl::label_h;
inline constexpr int row_h = shape_ctl::row_h; // a label line and a 44 px target
inline constexpr int gap = 6;
inline constexpr int overview_h = 12;       // compact: the whole keymap, the keys in view framed
inline constexpr int overview_grab = 24;    // grabbed 24 px tall
inline constexpr int strip_h = 44;          // the key strip
inline constexpr int min_map_h = 96;
inline constexpr int max_map_h = 220;
inline constexpr int gutter_wide = 76;      // the velocity bands' names
inline constexpr int gutter_compact = 64;
inline constexpr int compact_below = 1200;  // a block narrower than this is compact
inline constexpr int compact_keys = 40;     // compact: keys in view
inline constexpr int wide_first_key = 21;   // A-1 .. C7: at least these keys at 1920
inline constexpr int wide_last_key = 108;
inline constexpr int view_step = 12;        // ◀ ▶: an octave
inline constexpr int wave_w_wide = 830;     // the wave's column at 1920 (the fields beside it)
inline constexpr int column_gap = 16;
inline constexpr int field_columns = 6;     // the fields' grid at 1920 (issue #262: 5 before VARISPEED)
inline constexpr int min_field_w = 90;      // a field column at least
inline constexpr int tabs_h = 28;           // S / E / L under the wave (dragged: #202)
inline constexpr int readout_h = 18;
inline constexpr int compact_wave_h = 70;
inline constexpr int wide_wave_h = 148;
inline constexpr int shared_h = shape_controls_height(1); // SHAPE's controls, one row
inline constexpr int shared_label_w = 120;  // wide: "SHARED · ALL N ZONES"
} // namespace keymap_edit

// ---------------------------------------------------------------------------
// The controls

enum class KeymapCtl : std::uint8_t {
    // The selected zone's fields.
    key_lo,      // tile: the lowest key (a note name)
    key_hi,      // tile
    root,        // tile: the root key
    fine,        // tile: -100..+100 cents
    set_root,    // tap SET ROOT: armed, the next played key becomes the root
    vel_lo,      // tile: 1-127
    vel_hi,      // tile
    gain,        // tile: -96..+24 dB
    pan,         // tile: L100..R100
    play_range,  // tap PLAY RANGE: plays the lowest key, then the highest
    round_robin, // tap: "RR 2 OF 3" (the next member), "NONE"
    loop,        // on square: the zone's loop
    xfade,       // tile: the loop's X-Fade, ms
    sample,      // tap (two columns): the sample's length; a tap replaces it (a chooser)
    varispeed,   // on square VARISPEED (issue #262, ADR 0307): the picked zones play at
                 // the pitch ratio, like tape, with no cached keys; mixed: dotted, a tap sets all
    // The actions.
    prev,        // tap ◀ PREV
    next,        // tap NEXT ▶
    follow,      // on square FOLLOW PLAY: a played key selects what sounded
    audition,    // tap AUDITION: the zone's root at its middle velocity
    aud_vel,     // tap: the key strip's velocity, PP 040 / MF 080 / FF 115
    // The header.
    vel_axis,    // choice LINEAR / BANDS
    sound,       // choice A / B: the keymap edited
    view_down,   // compact: tap ◀ (the map's keys an octave down)
    view_up,     // compact: tap ▶
    done,        // tap DONE: back to SHAPE (Esc too)
    page,        // compact: the paged row's page (ZONE 1/3 ...)
    // The editing actions (issue #202).
    pick,        // choice ZONE / LAYER / STACK: what Gain, Pan, Fine and X-Fade edit
    add,         // tap ADD ZONE...: armed, a tap on the map makes a one-key zone there
    split_key,   // tap SPLIT KEY: at the key played last (in the zone), else its middle
    split_vel,   // tap SPLIT VEL: at AUD VEL (inside the zone's range), else its middle
    merge,       // tap MERGE ▶: with the next zone of the same sample, ranges adjacent
    del,         // tap DELETE: armed, a second tap deletes the picked zones
    // UNDO is the set's (Ctrl+Z, issue #457, ADR 0481): no button here.
    count
};
inline constexpr std::size_t keymap_ctl_count = static_cast<std::size_t>(KeymapCtl::count);

struct KeymapCtlSpec {
    KeymapCtl id = KeymapCtl::key_lo;
    CtlKind kind = CtlKind::tile;
    std::string_view label; // Title Case (0102); empty: none
    std::string_view name;  // MIDI learn's app action: "keymap_" + this
};
[[nodiscard]] const KeymapCtlSpec& keymap_ctl_spec(KeymapCtl ctl) noexcept;
// A choice's choices: "LINEAR", "BANDS" (compact: "LIN", "BANDS"); "A", "B".
[[nodiscard]] std::vector<std::string> keymap_ctl_choices(KeymapCtl ctl, bool compact = false);

// ---------------------------------------------------------------------------
// Layout

// The paged row's pages (compact). EDIT (issue #202): ADD ZONE..., SPLIT
// KEY, SPLIT VEL, MERGE ▶, DELETE (PICK is in the actions row).
enum class KeymapPage : std::uint8_t { zone, zone_more, edit, shared, count };
inline constexpr int keymap_page_count = static_cast<int>(KeymapPage::count);
[[nodiscard]] std::string_view keymap_page_name(KeymapPage page) noexcept; // "ZONE", "ZONE", "EDIT", "SHARED"

struct KeymapEditLayout {
    bool compact = false;
    Rect header;
    Rect title;        // the title line and the info line under it
    Rect info;
    Rect overview;     // compact only
    Rect gutter;       // the velocity bands' names, left of the map
    Rect map;          // the tiles
    Rect strip_gutter; // "KEYS" and the AUD VEL, left of the strip
    Rect strip;        // the keys, under the map's
    Rect wave;         // the selected zone's wave
    Rect tabs;         // its S / E / L tabs
    Rect readout;
    Rect shared_label; // wide: "SHARED" and "ALL N ZONES"
    Rect shared;       // SHAPE's controls, one row (compact: only on the SHARED page)
    std::array<Rect, keymap_ctl_count> rects{}; // shown on this page; empty: not shown
    int page = 0;      // compact: clamped
    int pages = 1;
    [[nodiscard]] const Rect& rect(KeymapCtl c) const noexcept { return rects[static_cast<std::size_t>(c)]; }
};
[[nodiscard]] bool keymap_compact(int width) noexcept;
// The editor over a w x h block (1920: 1420 x 652; 1280 x 800 with the
// bottom row folded: 940 x 528), on `page` (compact).
[[nodiscard]] KeymapEditLayout layout_keymap_edit(int w, int h, int page = 0);

// ---------------------------------------------------------------------------
// The map

// The keys across the map: `count` keys from `first`.
struct KeyView {
    int first = keymap_edit::wide_first_key;
    int count = keymap_edit::wide_last_key - keymap_edit::wide_first_key + 1;
    [[nodiscard]] int last() const noexcept { return first + count - 1; }
    [[nodiscard]] bool holds(int key) const noexcept { return key >= first && key <= last(); }
    friend bool operator==(const KeyView&, const KeyView&) = default;
};
// Wide: A-1 .. C7, widened to every zone's keys.
[[nodiscard]] KeyView wide_key_view(std::span<const engine::KeymapZone> zones) noexcept;
// Compact: 40 keys from `first`, kept inside 0..127.
[[nodiscard]] KeyView compact_key_view(int first) noexcept;
// Compact: `view` moved (least) so keys lo..hi show (as many as fit, from lo).
[[nodiscard]] KeyView key_view_showing(const KeyView& view, int lo, int hi) noexcept;
// The view the editor opens with: wide_key_view, or compact around the zone's keys.
[[nodiscard]] KeyView initial_key_view(std::span<const engine::KeymapZone> zones, bool compact,
                                       std::size_t selected) noexcept;

// A key's left edge on `area` (the map or the strip; key `view.last() + 1`
// is the right edge), and the key under x (none outside).
[[nodiscard]] int key_x(const Rect& area, const KeyView& view, int key) noexcept;
[[nodiscard]] std::optional<int> key_at(const Rect& area, const KeyView& view, int x) noexcept;

// The velocity axis: LINEAR (1-127 to scale) or BANDS (the zones' velocity
// ranges as equal bands). LINEAR by default at 1920, BANDS compact.
enum class VelAxis : std::uint8_t { linear, bands };
[[nodiscard]] constexpr VelAxis default_vel_axis(bool compact) noexcept
{
    return compact ? VelAxis::bands : VelAxis::linear;
}
struct VelScale {
    VelAxis axis = VelAxis::linear;
    std::vector<int> edges{0, 127}; // the band edges: 0, every vel_lo - 1 and vel_hi, 127
};
[[nodiscard]] VelScale vel_scale(std::span<const engine::KeymapZone> zones, VelAxis axis);
// The y of velocity v's top on the map (v = 0: the map's bottom, 127: its top).
[[nodiscard]] double vel_y(const Rect& map, const VelScale& scale, int v) noexcept;
struct VelBand {
    int lo = 1;
    int hi = 127;
    friend bool operator==(const VelBand&, const VelBand&) = default;
};
[[nodiscard]] std::vector<VelBand> vel_bands(const VelScale& scale);
// "001-063".
[[nodiscard]] std::string vel_band_text(const VelBand& band);

// A zone whose sample isn't there (none, or no frames): a dashed red tile.
[[nodiscard]] bool zone_missing(const engine::KeymapZone& zone) noexcept;

// One tile: a zone, or a round-robin stack (zones of one group, group != 0,
// with the same key and velocity ranges), members in zone order.
struct MapTile {
    std::vector<std::uint16_t> zones;
    int key_lo = 0;
    int key_hi = 127;
    int vel_lo = 1;
    int vel_hi = 127;
    int root = 60; // the first member's
    bool missing = false; // any member's sample missing
    bool varispeed = false; // any member VARISPEED (issue #262): a small V mark
    [[nodiscard]] bool stack() const noexcept { return zones.size() > 1; }
    [[nodiscard]] bool holds(std::size_t zone) const noexcept;
    friend bool operator==(const MapTile&, const MapTile&) = default;
};
[[nodiscard]] std::vector<MapTile> map_tiles(std::span<const engine::KeymapZone> zones);
[[nodiscard]] std::optional<std::size_t> tile_of_zone(std::span<const MapTile> tiles, std::size_t zone) noexcept;
// The tile on the map (inside `map`, the keys outside the view cut off);
// none when none of its keys show.
[[nodiscard]] std::optional<Rect> tile_rect(const Rect& map, const KeyView& view, const VelScale& scale,
                                            const MapTile& tile) noexcept;
// The key x velocity box of a range (as tile_rect).
[[nodiscard]] std::optional<Rect> range_rect(const Rect& map, const KeyView& view, const VelScale& scale, int key_lo,
                                             int key_hi, int vel_lo, int vel_hi) noexcept;

// Two tiles whose ranges share keys and velocities (a stack's members are
// one tile, not an overlap): hatched.
struct Overlap {
    std::size_t a = 0; // tiles, a < b
    std::size_t b = 0;
    int key_lo = 0;
    int key_hi = 0;
    int vel_lo = 0;
    int vel_hi = 0;
    friend bool operator==(const Overlap&, const Overlap&) = default;
};
[[nodiscard]] std::vector<Overlap> map_overlaps(std::span<const MapTile> tiles);
[[nodiscard]] std::size_t missing_count(std::span<const engine::KeymapZone> zones) noexcept;

// The tile under (x, y): `on_top` first (the selected one is drawn last),
// then the others from the last drawn. None off the tiles.
[[nodiscard]] std::optional<std::size_t> hit_tile(const Rect& map, const KeyView& view, const VelScale& scale,
                                                  std::span<const MapTile> tiles, int x, int y,
                                                  std::optional<std::size_t> on_top = std::nullopt);
// A tap on a tile: its first member, or (the selected zone one of a stack's)
// the next member, wrapping.
[[nodiscard]] std::uint16_t tap_tile(const MapTile& tile, std::optional<std::size_t> selected) noexcept;
// ■□□: a stack's members, the shown one filled ("" for a single zone).
[[nodiscard]] std::string stack_marks(const MapTile& tile, std::optional<std::size_t> shown);

// ---------------------------------------------------------------------------
// The selection

// PREV / NEXT's order: by velocity range, then keys, then zone.
[[nodiscard]] std::vector<std::uint16_t> zone_order(std::span<const engine::KeymapZone> zones);
[[nodiscard]] std::size_t step_zone(std::span<const engine::KeymapZone> zones, std::size_t selected, int delta);
// Its place in the order, 1-based ("ZONE 012/120").
[[nodiscard]] std::size_t zone_position(std::span<const engine::KeymapZone> zones, std::size_t selected);

// The zones a key at MIDI velocity `vel` plays (their ranges hold it).
[[nodiscard]] std::vector<std::uint16_t> zones_at(std::span<const engine::KeymapZone> zones, int key, int vel);
// FOLLOW PLAY: of the zones a key plays, a sounding one (the round-robin
// member that took the note), else the first; none when none holds it.
[[nodiscard]] std::optional<std::uint16_t> follow_zone(std::span<const engine::KeymapZone> zones, int key, int vel,
                                                       const std::vector<bool>& sounding);

// The zones of `slot`'s keymap sounding on `track` now (the playheads'
// keymap_zone), one flag per zone.
[[nodiscard]] std::vector<bool> sounding_zones(const PlayheadsView& heads, std::size_t track, engine::SoundSlot slot,
                                               std::size_t zone_count);
// The keys sounding on `track` (the playheads' notes), for the key strip.
[[nodiscard]] std::vector<int> sounding_keys(const PlayheadsView& heads, std::size_t track);

// AUD VEL: 40 / 80 / 115, a tap the next; "PP 040", "MF 080", "FF 115".
inline constexpr std::array<int, 3> aud_vels{40, 80, 115};
[[nodiscard]] int next_aud_vel(int vel) noexcept;
[[nodiscard]] std::string aud_vel_text(int vel);

// ---------------------------------------------------------------------------
// The fields

// A tile's range (keys and the root 0-127, Fine -100..+100, velocities
// 1-127, Gain -96..+24 dB, Pan -1..+1, X-Fade 0-2000 ms).
[[nodiscard]] ValueSpec keymap_value_spec(KeymapCtl ctl);
// A tile's value for a zone (none for other controls).
[[nodiscard]] std::optional<float> keymap_value(const engine::KeymapZone& zone, KeymapCtl ctl) noexcept;
// A tile's readout: keys as notes ("C#3"), "+05 CT", "064", "+2.0 DB", "C" /
// "L30" / "R30", "120 MS".
[[nodiscard]] std::string keymap_value_text(KeymapCtl ctl, float value);
// The zones with zone k's tile set to `value` (as the knob moved it: keys
// rounded, Key Lo kept at or under Key Hi and Vel Lo under Vel Hi, the zone
// clamped by clamp_keymap_zone). Only zone k changes; other controls leave
// them as they are.
[[nodiscard]] std::vector<engine::KeymapZone> set_keymap_value(std::span<const engine::KeymapZone> zones,
                                                               std::size_t k, KeymapCtl ctl, float value);
// The loop on or off (first on: all of S..E).
[[nodiscard]] std::vector<engine::KeymapZone> set_keymap_loop(std::span<const engine::KeymapZone> zones,
                                                              std::size_t k, bool on);
// SET ROOT: the played key.
[[nodiscard]] std::vector<engine::KeymapZone> set_keymap_root(std::span<const engine::KeymapZone> zones,
                                                              std::size_t k, int key);
// REPLACE...: zone k plays `sample`, all of it (S..E the whole sample, the
// loop off); its ranges, root, tune, gain, pan and group stay.
[[nodiscard]] std::vector<engine::KeymapZone> replace_keymap_sample(std::span<const engine::KeymapZone> zones,
                                                                    std::size_t k,
                                                                    std::shared_ptr<const engine::Sample> sample);
// Round Robin's word: "RR 2 OF 3" (zone k's place in its stack), "NONE".
[[nodiscard]] std::string round_robin_text(std::span<const MapTile> tiles, std::size_t k);
// Round Robin's tap: the stack's next member (k itself alone).
[[nodiscard]] std::size_t next_in_stack(std::span<const MapTile> tiles, std::size_t k);
// Sample's word: "48 KHZ MONO 00:00.250", "MISSING: REPLACE...".
[[nodiscard]] std::string sample_text(const engine::KeymapZone& zone);

// The zone's region as the wave shows it: S, E (resolved), the loop.
struct ZoneWave {
    std::int64_t frames = 0;
    double rate = 48000.0;
    std::int64_t start = 0;
    std::int64_t end = 0;
    bool loop = false;
    std::int64_t loop_start = 0;
    std::int64_t loop_end = 0;
    double crossfade_frames = 0.0; // the X-Fade's frames before the loop's end
};
[[nodiscard]] ZoneWave zone_wave(const engine::KeymapZone& zone) noexcept;

// ---------------------------------------------------------------------------
// Editing (issue #202, ADR 0233)

// PICK: what an edit of Gain, Pan, Fine or X-Fade reaches. ZONE: the
// selected zone; LAYER: every zone with its velocity range; STACK: its
// round-robin stack (its tile's members). Picked zones are outlined.
enum class KeymapPick : std::uint8_t { zone, layer, stack };
[[nodiscard]] std::vector<std::uint16_t> picked_zones(std::span<const engine::KeymapZone> zones,
                                                      std::span<const MapTile> tiles, std::size_t selected,
                                                      KeymapPick pick);
// Gain, Pan, Fine, X-Fade: a group edit moves every picked zone by the same
// offset from its own value.
[[nodiscard]] bool keymap_group_ctl(KeymapCtl ctl) noexcept;
// Key Lo / Hi, Root, SET ROOT, Vel Lo / Hi: with more than one zone picked
// they read "ZONE ONLY" and an edit is refused.
[[nodiscard]] bool keymap_zone_only(KeymapCtl ctl) noexcept;
inline constexpr std::string_view zone_only_text = "ZONE ONLY";
// The group edit: `base` (the zones as the gesture began) with the selected
// zone's tile set to `value` (as set_keymap_value rounds it) and every other
// picked zone moved by the same offset from its own value in `base`, each
// clamped to the range. A control that isn't a group control: the selected
// zone alone (set_keymap_value).
[[nodiscard]] std::vector<engine::KeymapZone> group_keymap_value(std::span<const engine::KeymapZone> base,
                                                                 std::span<const std::uint16_t> picked,
                                                                 std::size_t selected, KeymapCtl ctl, float value);

// VARISPEED (issue #262, ADR 0307, 0308): the picked zones' flag (PICK ZONE /
// LAYER / STACK). Mixed: the square dotted; a tap sets every picked zone, on
// when it was off or mixed, off when on. A VARISPEED zone plays its sample
// at the pitch ratio: the pitch cache keeps no copies of its keys.
enum class SwitchState : std::uint8_t { off, on, mixed };
[[nodiscard]] SwitchState varispeed_state(std::span<const engine::KeymapZone> zones,
                                          std::span<const std::uint16_t> picked) noexcept;
[[nodiscard]] constexpr bool varispeed_after_tap(SwitchState now) noexcept { return now != SwitchState::on; }
[[nodiscard]] std::vector<engine::KeymapZone> set_keymap_varispeed(std::span<const engine::KeymapZone> zones,
                                                                   std::span<const std::uint16_t> picked, bool on);
// "VARISPEED ON · 3 ZONES PLAY LIKE TAPE, NO CACHED KEYS", "VARISPEED OFF · 1
// ZONE · KEYS BETWEEN ROOTS FROM THE CACHE".
[[nodiscard]] std::string varispeed_text(bool on, std::size_t zones);
// The readout's part for a VARISPEED zone (it has no cached keys).
inline constexpr std::string_view varispeed_readout = "VARISPEED: NO CACHED KEYS";

// The result of an editing action: the new zones and the zone selected after
// it, or (ok false) the zones unchanged and why, both with the message line.
struct KeymapEdit {
    bool ok = false;
    std::vector<engine::KeymapZone> zones;
    std::size_t selected = 0;
    std::string message;
};
// "THE KEYMAP IS FULL: 256 ZONES".
[[nodiscard]] std::string keymap_full_text();

// Dragging a zone's edges on the map. The selected tile's edges are grabbed
// 44 px wide (22 px either side of the edge; on a narrow tile the nearest
// edge); key edges snap to the key boundaries, velocity edges to the bands'
// edges within 8 px, else to whole velocities. Overlaps are allowed.
enum class ZoneEdge : std::uint8_t { none, key_lo, key_hi, vel_lo, vel_hi };
inline constexpr int edge_grab = 44;
inline constexpr int vel_snap_px = 8;
[[nodiscard]] ZoneEdge hit_edge(const Rect& map, const KeyView& view, const VelScale& scale, const MapTile& tile, int x,
                                int y) noexcept;
// The velocity (0-127) whose top is nearest y on the map (vel_y's inverse).
[[nodiscard]] int vel_at(const Rect& map, const VelScale& scale, int y) noexcept;
// The edge's value with the pointer at (x, y): a key (Key Lo: the key right
// of the nearest boundary; Key Hi: the key left of it) or a velocity (Vel Hi:
// the top's; Vel Lo: one above the bottom's), snapped.
[[nodiscard]] int edge_value_at(const Rect& map, const KeyView& view, const VelScale& scale, ZoneEdge edge, int x,
                                int y) noexcept;
// `base` with `members` (a tile's zones: a stack moves as one) given `edge`
// at `value`, kept at or inside the other edge (lo <= hi).
[[nodiscard]] std::vector<engine::KeymapZone> drag_zone_edge(std::span<const engine::KeymapZone> base,
                                                             std::span<const std::uint16_t> members, ZoneEdge edge,
                                                             int value);
// "KEY HI D4", "VEL LO 033".
[[nodiscard]] std::string edge_text(ZoneEdge edge, int value);

// The wave's S / E / L tabs (dragged as in SHAPE): 44 px wide in the tabs
// row, centred on their frame, kept inside it; grabbed 44 px tall (the row
// and the wave's bottom 16 px). S stays before E; the loop inside S..E and
// at least min_loop_frames long. On a tie the loop's tabs win (they sit on
// S and E when the loop is first switched on).
enum class ZoneMarker : std::uint8_t { none, start, end, loop_start, loop_end };
inline constexpr std::int64_t min_loop_frames = 64;
[[nodiscard]] Rect zone_tab_rect(const Rect& tabs, const Rect& wave, std::int64_t frames, double frame) noexcept;
[[nodiscard]] ZoneMarker hit_zone_tab(const Rect& tabs, const Rect& wave, const ZoneWave& w, int x, int y) noexcept;
// The frame under x on the wave (the whole sample across it).
[[nodiscard]] std::int64_t wave_frame_at(const Rect& wave, const ZoneWave& w, int x) noexcept;
[[nodiscard]] std::vector<engine::KeymapZone> drag_zone_marker(std::span<const engine::KeymapZone> zones,
                                                               std::size_t k, ZoneMarker marker, std::int64_t frame);
[[nodiscard]] std::string_view zone_marker_name(ZoneMarker marker) noexcept; // "START", "END", "LOOP START", "LOOP END"

// ADD ZONE...: a one-key zone at `key` (its root there, velocity 1-127)
// playing all of `sample`, appended and selected. Refused at 256 zones.
[[nodiscard]] KeymapEdit add_keymap_zone(std::span<const engine::KeymapZone> zones, int key,
                                         std::shared_ptr<const engine::Sample> sample);
// A sample dropped onto zone k: REPLACE (replace_keymap_sample) or ADD AS
// RR: a new zone with k's ranges, root, tune, gain and pan playing all of
// `sample`, in k's round-robin group (a new group for k and it when k has
// none), after the stack's last member; selected. Refused at 256 zones.
[[nodiscard]] KeymapEdit add_round_robin(std::span<const engine::KeymapZone> zones, std::size_t k,
                                         std::shared_ptr<const engine::Sample> sample);
// SPLIT KEY: every picked zone (with its whole stack) that holds `key` above
// its Key Lo becomes two zones, Key Lo..key - 1 and key..Key Hi, with the same
// sample, root and the rest (the new one right after it). Without a key (or
// one outside the selected zone, or at its Key Lo), the selected zone's
// middle. Refused for a one-key zone, or past 256 zones.
[[nodiscard]] KeymapEdit split_keymap_key(std::span<const engine::KeymapZone> zones, std::span<const MapTile> tiles,
                                          std::span<const std::uint16_t> picked, std::size_t selected,
                                          std::optional<int> key);
// SPLIT VEL: the same across velocity: Vel Lo..vel - 1 and vel..Vel Hi; `vel`
// (AUD VEL) when inside the selected zone's range above its Vel Lo, else its
// middle.
[[nodiscard]] KeymapEdit split_keymap_vel(std::span<const engine::KeymapZone> zones, std::span<const MapTile> tiles,
                                          std::span<const std::uint16_t> picked, std::size_t selected,
                                          std::optional<int> vel);
// MERGE ▶: the selected zone (and each member of its stack) joins the next
// zone with the same sample and group whose ranges are adjacent: the same
// velocity range starting at Key Hi + 1 first, else the same keys starting
// at Vel Hi + 1. The selected zone's settings stay; the other is removed.
[[nodiscard]] KeymapEdit merge_keymap_next(std::span<const engine::KeymapZone> zones, std::span<const MapTile> tiles,
                                           std::size_t selected);
// DELETE (the second tap): the picked zones go; the next zone in PREV / NEXT's
// order is selected. Refused when none would be left.
[[nodiscard]] KeymapEdit delete_keymap_zones(std::span<const engine::KeymapZone> zones,
                                             std::span<const std::uint16_t> picked, std::size_t selected);
// "DELETE 3 ZONES? TAP AGAIN".
[[nodiscard]] std::string delete_armed_text(std::size_t count);

// Issue #457 (ADR 0477): every edit is a step of the set's UNDO, of the
// track's instrument, named "KEYMAP GAIN 03 A" (the control's word, the
// track, the keymap's sound). A knob turned (`gesture`: its press, or a MIDI
// run) merges into one step; taps, choices and ON squares never merge.
[[nodiscard]] UndoTag keymap_undo_tag(KeymapCtl ctl, std::size_t track, engine::SoundSlot slot,
                                      std::uint64_t gesture = 0);
// An edge dragged on the map ("KEYMAP KEY HI 03 A") or a wave tab ("KEYMAP
// LOOP START 03 A"): one step a drag (`gesture`: its press).
[[nodiscard]] UndoTag keymap_edge_undo_tag(ZoneEdge edge, std::size_t track, engine::SoundSlot slot,
                                           std::uint64_t gesture);
[[nodiscard]] UndoTag keymap_marker_undo_tag(ZoneMarker marker, std::size_t track, engine::SoundSlot slot,
                                             std::uint64_t gesture);
// ADD ZONE... and the drop's ADD AS RR, when the file lands.
[[nodiscard]] UndoTag keymap_add_undo_tag(bool round_robin, std::size_t track, engine::SoundSlot slot);

// ---------------------------------------------------------------------------
// Text

// "A · KEYMAP · GRAND 88 · 120 ZONES OF 256"; compact "A · KEYMAP · GRAND 88 · 120 Z".
[[nodiscard]] std::string keymap_title(engine::SoundSlot slot, std::string_view name, std::size_t zones,
                                       bool compact);
// "SPEED 1: NO STRETCH, SLICES OR WARP · 3 OVERLAPS (HATCHED) · 1 SAMPLE
// MISSING"; compact "SPEED 1 · 3 OVERLAPS · 1 MISSING". Nothing missing:
// that part left out; no overlaps: "NO OVERLAPS".
[[nodiscard]] std::string keymap_info(std::size_t overlaps, std::size_t missing, bool compact);
// The line under the wave: "ZONE 012/120 · C3-D3 · VEL 001-032 · ROOT C#3
// +00 CT · LOOP OFF", " · VARISPEED: NO CACHED KEYS" on a VARISPEED zone,
// then " · OVERLAPS D3" when another tile shares its
// keys and velocities, " · SAMPLE MISSING: REPLACE..." (red: missing()).
struct ZoneReadout {
    std::string text;
    std::string warning; // red
};
[[nodiscard]] ZoneReadout zone_readout(std::span<const engine::KeymapZone> zones, std::span<const MapTile> tiles,
                                       std::span<const Overlap> overlaps, std::size_t k);

// ---------------------------------------------------------------------------
// Republishing

// The keymap `slot` plays in `zone` (an oscillator wins: none).
[[nodiscard]] const engine::Keymap* edited_keymap(const engine::SamplerZone& zone, engine::SoundSlot slot) noexcept;
// `zone` with `slot`'s keymap made from `zones` (Keymap::make); with no zone
// left, `zone` as it is.
[[nodiscard]] engine::SamplerZone with_keymap(const engine::SamplerZone& zone, engine::SoundSlot slot,
                                              std::vector<engine::KeymapZone> zones);

// ---------------------------------------------------------------------------
// MIDI learn

inline constexpr std::string_view keymap_edit_action = "keymap_edit"; // SHAPE's EDIT KEYMAP
[[nodiscard]] std::string keymap_action_name(KeymapCtl ctl);
struct KeymapAction {
    std::optional<KeymapCtl> ctl; // none: EDIT KEYMAP
    friend bool operator==(const KeymapAction&, const KeymapAction&) = default;
};
[[nodiscard]] std::optional<KeymapAction> parse_keymap_action(std::string_view name);
// The tiles: learned as value actions (a CC sets them).
[[nodiscard]] bool is_keymap_value_action(std::string_view name);
// Every keymap action, EDIT KEYMAP first (the tests read their words).
[[nodiscard]] std::vector<std::string> keymap_action_names();

// ---------------------------------------------------------------------------
// Debug (--demo-keymap)

// The demo's playheads on `track`: a chord moving through the demo keymap
// (shape.hpp's "keymap"), each playhead naming its zone (keymap_zone).
void demo_keymap_state(ViewState& state, const engine::SamplerZone& zone, std::size_t track, double now_ms);

} // namespace pun::ui
