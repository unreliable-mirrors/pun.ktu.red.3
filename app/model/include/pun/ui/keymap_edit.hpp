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
// The editing actions (drag edges, add, split, merge, delete, round-robin
// drop, group edits, undo) are issue #202; they work on the same zone lists
// (KeymapEdit's `zones`) and republish the same way.
//
// Message thread only.

#include <pun/engine/keymap.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/ui/controls.hpp>
#include <pun/ui/frame_layout.hpp>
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
inline constexpr int field_columns = 5;     // the fields' grid at 1920
inline constexpr int tabs_h = 28;           // S / E / L under the wave (shown, not dragged: #202)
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

// The paged row's pages (compact).
enum class KeymapPage : std::uint8_t { zone, zone_more, shared, count };
inline constexpr int keymap_page_count = static_cast<int>(KeymapPage::count);
[[nodiscard]] std::string_view keymap_page_name(KeymapPage page) noexcept; // "ZONE", "ZONE", "SHARED"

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
// Text

// "A · KEYMAP · GRAND 88 · 120 ZONES OF 256"; compact "A · KEYMAP · GRAND 88 · 120 Z".
[[nodiscard]] std::string keymap_title(engine::SoundSlot slot, std::string_view name, std::size_t zones,
                                       bool compact);
// "SPEED 1: NO STRETCH, SLICES OR WARP · 3 OVERLAPS (HATCHED) · 1 SAMPLE
// MISSING"; compact "SPEED 1 · 3 OVERLAPS · 1 MISSING". Nothing missing:
// that part left out; no overlaps: "NO OVERLAPS".
[[nodiscard]] std::string keymap_info(std::size_t overlaps, std::size_t missing, bool compact);
// The line under the wave: "ZONE 012/120 · C3-D3 · VEL 001-032 · ROOT C#3
// +00 CT · LOOP OFF", then " · OVERLAPS D3" when another tile shares its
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
