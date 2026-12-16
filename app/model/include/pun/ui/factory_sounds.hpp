// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Factory sounds (issue #182, ADR 0208): the plain part, unit tested
// without a window. The library itself is a JSON file built into the app
// (assets/sounds/factory-sounds.json, read by platform::SetFile's library
// reader); the app's SoundPickerPanel (app/src/ui/SoundPicker) draws the
// picker from this.
//
// - FactorySound: one sound as the library holds it (the set's per-track
//   format: the instrument, the TRACK FX and MIDI FX chains, the sound's own
//   modulators and their assignments, track 1 being the sound's track), in
//   one of six families (issue #246: INSTRUMENTS, its sounds in groups).
// - TrackSound: what a factory sound sets on a track (the instrument, the
//   channel's TRACK FX and MIDI FX, the modulator bank), taken before the
//   picker opens so UNDO can put it back.
// - plan_factory_sound(): the TrackSound a sound makes of a track: the whole
//   instrument (tape off), both chains, its modulators in free slots of the
//   bank (none free: it loads without them and says so); the channel's
//   level, pan, MUTE, SOLO and the clips are not part of it.
// - SoundPicker: the picker's state (family tabs, the chosen sound, ◀ ▶
//   through a family, the slots its sound's modulators hold, UNDO's state).
// - layout_sound_picker(): tabs, tiles, ◀ ▶ UNDO DONE, at any size.
//
// Message thread only.

#include <pun/engine/set_state.hpp>
#include <pun/ui/frame_layout.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

// Issue #246 (ADR 0285): INSTRUMENTS, the built-in organs and choir; issue
// #245 (ADR 0288): its tab shows them in rows with the packs' sounds
// (pun/ui/instruments.hpp).
enum class SoundFamily : std::uint8_t { pads, bells_keys, basses, leads, textures, instruments };
inline constexpr std::size_t sound_family_count = 6;
inline constexpr std::array<SoundFamily, sound_family_count> sound_families{
    SoundFamily::pads,  SoundFamily::bells_keys, SoundFamily::basses,
    SoundFamily::leads, SoundFamily::textures,   SoundFamily::instruments};
// The tab's words: "PADS", "BELLS & KEYS", "BASSES", "LEADS", "TEXTURES", "INSTRUMENTS".
[[nodiscard]] std::string_view sound_family_name(SoundFamily family) noexcept;
// The library's key: "pads", "bells_keys", "basses", "leads", "textures", "instruments".
[[nodiscard]] std::string_view sound_family_key(SoundFamily family) noexcept;
[[nodiscard]] std::optional<SoundFamily> parse_sound_family(std::string_view key) noexcept;

// The INSTRUMENTS tab's rows (ADR 0285), in their order, as a sound's
// `group` names them: PIANO, ORGANS, STRINGS, CHOIR, PERCUSSION.
inline constexpr std::array<std::string_view, 5> instrument_groups{"piano", "organs", "strings", "choir",
                                                                   "percussion"};

// A factory sound's name fits a track name uncut (ui::tracks::name_max is
// 16; the row cuts past 13).
inline constexpr std::size_t factory_name_max = 13;

struct FactorySound {
    std::string name; // "VOID BASS"
    SoundFamily family = SoundFamily::pads;
    // Issue #246: the library's "group" as written ("organs", "choir": an
    // INSTRUMENTS row, instrument_groups); "" without one (the other families).
    std::string group;
    engine::SetTrack track;             // tape off
    engine::SetFxChain fx;              // the TRACK FX chain
    engine::SetMidiFxChain midi_fx;     // GLIDE where the sound uses it, else empty
    std::vector<engine::ModulatorSettings> modulators; // its own, in order (no empty ones)
    // Their assignments: `modulator` an index into `modulators`; a per-track
    // target on track 0 (the sound's track), a modulator target's slot an
    // index into `modulators` too.
    std::vector<engine::ModAssignment> assignments;
    // A sound of your own (issue #194, ADR 0223: a .punk3sound): it loads as
    // a factory one, but its tape stays as it was saved (a factory sound's
    // is off) and `family` means nothing.
    bool own = false;

    friend bool operator==(const FactorySound&, const FactorySound&) = default;
};

// A library entry as a factory sound: none for an unknown family or a
// track 1 without a sound. `state` is clamped (the reader's); `group` is
// kept as written.
[[nodiscard]] std::optional<FactorySound> factory_sound_of(std::string name, std::string_view family,
                                                          const engine::SetState& state, std::string group = {});

// A tile's second line: what the sound is made of, e.g. "SAW+SAW  LP  DIST  GLIDE",
// "SINE  FM  TREM", "NOISE  BP  LFO".
[[nodiscard]] std::string factory_sound_tags(const FactorySound& sound);

// What a factory sound sets on a track, and what UNDO puts back.
struct TrackSound {
    engine::SetTrack track;
    engine::SetChannel channel;       // only its fx and midi_fx are applied
    engine::SetModulators modulators; // the whole bank

    friend bool operator==(const TrackSound&, const TrackSound&) = default;
};

struct SoundPlan {
    TrackSound sound;
    std::vector<std::size_t> slots; // the bank slots the sound's modulators went into, in its order
    std::size_t dropped = 0;        // modulators left out: no free slot (or no room for their assignments)
};

// The TrackSound `sound` makes of `base` (the track as it is, with the
// picker's own modulators released, SoundPicker::release) on engine track
// `track`: the instrument and both chains are the sound's; each of its
// modulators goes into the next free slot of the bank (type none), its
// assignments retargeted to `track` and the slot, appended to the table; a
// modulator listening to notes listens to `track`. Without a free slot (or
// room for its assignments) a modulator and its assignments are left out.
[[nodiscard]] SoundPlan plan_factory_sound(const FactorySound& sound, std::size_t track, const TrackSound& base);

// The message slot's line when modulators were left out:
// "NO FREE MODULATOR: VELVET HAZE LOADED WITHOUT ITS LFO" (2+: "ITS 2 MODULATORS").
[[nodiscard]] std::string modulators_dropped_text(const FactorySound& sound, std::size_t dropped);

// ---------------------------------------------------------------------------
// Your own sounds (issue #194, ADR 0223): SAVE SOUND writes the track as
// `<sounds folder>\<category>\<name>.punk3sound` (platform::SetFile::
// write_sound); the MINE tab (#195) reads one back and loads it as a
// factory sound (plan_factory_sound).

// What a saved sound holds of engine track `track` as it is (`now`: the
// track, its channel, the whole bank): the track's sound and its channel
// (the TRACK FX and MIDI FX are what loading it applies), and the modulators
// with an assignment on `track`, with only their assignments that act on
// `track` (or on another of those modulators). As a library sound: track 1
// is the sound's, the modulators its own (M1 first, in the bank's order), a
// note-driven one listening to track 1. An assignment that follows the
// selected track, or acts on the master, is not the track's.
[[nodiscard]] engine::SetState sound_to_save(const TrackSound& now, std::size_t track);

// A saved sound's state (platform::SetFile::read_sound) as a sound to load:
// none for a track 1 without a sound. `name` is the file's.
[[nodiscard]] std::optional<FactorySound> saved_sound_of(std::string name, const engine::SetState& state);

// A name or a category as a file or folder name: upper case; A-Z, 0-9,
// space, _ - # and . kept, the rest dropped; no leading or trailing spaces
// or dots; at most saved_name_max characters; a name Windows keeps for
// itself (CON, PRN, AUX, NUL, COM1-9, LPT1-9) gets a "_". Empty: nothing usable.
inline constexpr std::size_t saved_name_max = 16;
[[nodiscard]] std::string sanitize_sound_name(std::string_view name);
// `<folder>\<category>\<name>.punk3sound` (both sanitized; empty when either is empty).
[[nodiscard]] std::filesystem::path saved_sound_path(const std::filesystem::path& folder, std::string_view category,
                                                     std::string_view name);
// The categories: the folder's subfolders, by name (none when it doesn't exist).
[[nodiscard]] std::vector<std::string> sound_categories(const std::filesystem::path& folder);
// The first category when there are none yet.
inline constexpr std::string_view default_sound_category = "MY SOUNDS";

// ---------------------------------------------------------------------------
// The picker

class SoundPicker {
public:
    explicit SoundPicker(const std::vector<FactorySound>* library = nullptr) : library_(library) {}
    void set_library(const std::vector<FactorySound>* library) noexcept;
    [[nodiscard]] const std::vector<FactorySound>& library() const noexcept;

    // Opens on `track`: `before` and `before_name` (the track's own name, ""
    // for the default) are what UNDO puts back. The tab is the family of
    // the factory sound named `current_name` (it is chosen), else the last
    // tab shown (PADS at first).
    void open(std::size_t track, TrackSound before, std::string before_name, std::string_view current_name = {});
    // DONE, UNDO or another track: closed (what is loaded stays loaded).
    void close() noexcept;
    [[nodiscard]] bool is_open() const noexcept { return open_; }
    [[nodiscard]] std::size_t track() const noexcept { return track_; }

    [[nodiscard]] SoundFamily family() const noexcept { return family_; }
    void show_family(SoundFamily family) noexcept
    {
        family_ = family;
        mine_ = false;
        pack_.clear();
    }
    // Issue #195: the MINE tab (your own sounds, OwnSounds) is shown instead
    // of a family; it stays the last tab shown for the next open.
    [[nodiscard]] bool mine() const noexcept { return mine_; }
    void show_mine() noexcept
    {
        mine_ = true;
        pack_.clear();
    }
    // Issue #253 (ADR 0297): a pack's own tab (by the pack's name) is shown
    // instead of a family ("": none); it stays the last tab shown for the
    // next open, as MINE. The family stays INSTRUMENTS under it.
    [[nodiscard]] const std::string& pack() const noexcept { return pack_; }
    void show_pack(std::string name)
    {
        family_ = SoundFamily::instruments;
        mine_ = false;
        pack_ = std::move(name);
    }
    // The library indices of a family, in the library's order.
    [[nodiscard]] std::vector<std::size_t> in_family(SoundFamily family) const;
    [[nodiscard]] std::vector<std::size_t> shown() const { return in_family(family_); }

    // The sound loaded last (none: nothing loaded since open, or the track's
    // own sound is a factory one: then that one).
    [[nodiscard]] std::optional<std::size_t> chosen() const noexcept { return chosen_; }
    // A tile tapped: `index` (into the library) is chosen and its family
    // shown. The sound to load (none for an index out of range).
    std::optional<std::size_t> pick(std::size_t index);
    // ◀ ▶ (-1 / +1): the previous / next sound of the shown family, round
    // at the ends; with none of it chosen, the last / the first.
    std::optional<std::size_t> step(int direction);
    // Issue #194: a sound of your own loaded (the MINE tab): no factory sound
    // chosen, UNDO has something to undo.
    void pick_saved() noexcept;
    // A sound was loaded since open (UNDO has something to undo).
    [[nodiscard]] bool loaded() const noexcept { return loaded_; }

    [[nodiscard]] const TrackSound& before() const noexcept { return before_; }
    [[nodiscard]] const std::string& before_name() const noexcept { return before_name_; }

    // The bank slots the loaded sound's modulators hold (set after each load).
    void set_slots(std::vector<std::size_t> slots) { slots_ = std::move(slots); }
    [[nodiscard]] const std::vector<std::size_t>& slots() const noexcept { return slots_; }
    // `bank` with those slots as they were before the picker opened (empty)
    // and their assignments gone: the bank a next sound (or UNDO) starts from.
    [[nodiscard]] engine::SetModulators release(engine::SetModulators bank) const;

private:
    const std::vector<FactorySound>* library_ = nullptr;
    bool open_ = false;
    std::size_t track_ = 0;
    SoundFamily family_ = SoundFamily::pads;
    bool mine_ = false;
    std::string pack_; // issue #253: the pack tab shown ("": none)
    std::optional<std::size_t> chosen_;
    bool loaded_ = false;
    TrackSound before_;
    std::string before_name_;
    std::vector<std::size_t> slots_;
};

// ---------------------------------------------------------------------------
// Layout (in the panel's coordinates: it covers the SOUND block)

namespace sound_picker {
inline constexpr int pad = 8;
inline constexpr int gap = 8;
// SOUNDS · the track · the sound loaded; issue #194: 28 -> 44, SAVE SOUND
// (save_w) at its right.
inline constexpr int header_h = 44;
inline constexpr int save_w = 168;
inline constexpr int import_w = 140; // issue #199: IMPORT..., left of SAVE SOUND
inline constexpr int tab_h = 44;     // the families (issue #195: 52 -> 44, room for MINE's row)
inline constexpr int bar_h = 60;     // ◀ ▶ ... UNDO DONE
inline constexpr int arrow_w = 96;
inline constexpr int undo_w = 132;
inline constexpr int done_w = 132;
inline constexpr int tile_min_w = 168;
inline constexpr int tile_min_h = 60;
inline constexpr int tile_max_h = 140;
inline constexpr int columns_max = 6;
// Issue #195, the MINE tab: a second row (the categories: ALL first; MORE
// when they don't all fit; PAGE when the tiles don't; RENAME and DELETE at
// its right).
inline constexpr int category_h = 44;
inline constexpr int category_gap = 4; // between the tabs and the row
inline constexpr int category_min_w = 112;
inline constexpr int category_max_w = 200;
inline constexpr int more_w = 96;
inline constexpr int page_w = 104;
inline constexpr int manage_w = 120; // RENAME, DELETE
// Issue #245 (ADR 0288): INSTALL PACK... in the header, left of IMPORT...;
// the INSTRUMENTS tab's rows: a title at the left, the row's tiles after it
// on lines as tall as the room lets them (min..max). A row whose tiles don't
// fit at row_tile_min_w goes on over more lines; lines that don't fit at
// row_min_h go on a next page (PAGE in the bar, left of UNDO).
inline constexpr int install_w = 172;
// Issue #394 (ADR 0416): GET VOICES... left of INSTALL PACK..., on the INSTRUMENTS
// tab only (the header's text gives it its room).
inline constexpr int get_voices_w = 160;
inline constexpr int row_title_w = 140;
inline constexpr int row_min_h = 44;
inline constexpr int row_max_h = 120;
inline constexpr int row_tile_min_w = 120;
inline constexpr int row_tile_max_w = 280;
// Issue #253 (ADR 0297): a tab per pack between INSTRUMENTS and MINE. Every
// tab shares the row evenly while each is at least tab_min_w wide; past
// that, the pack tabs that fit at tab_min_w are shown (at least one) with
// MORE (more_packs_w) after them, which shows the next ones. A pack's tab
// has a header line (its name and version, LICENSED TO <name>) above its
// rows.
inline constexpr int tab_min_w = 96;
inline constexpr int more_packs_w = 96;
inline constexpr int tab_line_h = 28;
} // namespace sound_picker

// Issue #253: the pack tabs on the tab row: how many, and the first one
// shown when they don't all fit (MORE steps it on).
struct PickerTabs {
    std::size_t packs = 0;
    std::size_t first_pack = 0;
};

struct SoundPickerLayout {
    Rect header;
    Rect save;               // SAVE SOUND (issue #194), at the header's right
    Rect import_file;        // IMPORT... (issue #199), left of SAVE SOUND
    Rect install_pack;       // INSTALL PACK... (issue #245), left of IMPORT...
    Rect get_voices;         // GET VOICES... (issue #394), left of INSTALL PACK...; INSTRUMENTS only
    Rect body;              // between the tabs and the bar (issue #199: the import's box covers it)
    std::array<Rect, sound_family_count> tabs{};
    Rect mine;               // MINE (issue #195), after the families
    std::vector<Rect> tiles; // the shown family's, in order (one that doesn't fit: empty)
    int columns = 1;
    Rect prev;               // ◀
    Rect next;               // ▶
    Rect line;               // between ▶ and UNDO: what was loaded, a message
    Rect undo;
    Rect done;
    // MINE only (layout_mine): the category row and the page of tiles.
    std::vector<Rect> categories; // ALL, then each category (one not shown: empty)
    Rect more;                    // the next categories (empty: they all fit)
    Rect page;                    // the next page of tiles (empty: one page)
    Rect rename;
    Rect del;
    Rect hint;                    // the grid's room (the empty folder's hint)
    std::size_t per_page = 0;     // tiles on a full page (INSTRUMENTS: lines)
    std::size_t pages = 1;
    // INSTRUMENTS only (layout_instruments; `tiles` every item's in the
    // tab's order, empty off the page, `page` PAGE in the bar).
    std::vector<Rect> row_titles;       // each row's title, on its first line on the page (empty: off it)
    std::vector<std::size_t> item_page; // the page each item is on
    Rect pack_tile;                     // the wide tile without a pack (empty: a pack, or off the page)
    std::size_t pack_tile_page = 0;
    // Issue #253: each pack's tab (one not on the row: empty), MORE (empty:
    // they all fit), how many pack tabs the row shows at once, and on a
    // pack's tab (layout_pack_tab) its header line.
    std::vector<Rect> pack_tabs;
    Rect more_packs;
    std::size_t packs_shown = 0;
    Rect tab_line;
};

// Issue #253: the first pack tab of the row's window that holds pack
// `pack` when `shown` fit at once (windows of `shown` from the first).
[[nodiscard]] std::size_t pack_tabs_first(std::size_t pack, std::size_t shown) noexcept;
// MORE: the next window's first (round to the first after the last).
[[nodiscard]] std::size_t pack_tabs_more(std::size_t first, std::size_t shown, std::size_t packs) noexcept;

[[nodiscard]] SoundPickerLayout layout_sound_picker(int width, int height, std::size_t tiles,
                                                    PickerTabs tabs = {});

// The MINE tab (issue #195): `sounds` in the shown category, page `page`
// of them (its tiles only: at most per_page), `categories` of yours with
// the row starting at `first_category` (MORE steps it on). The category row
// is left out (empty rects) when the block is too low for it.
[[nodiscard]] SoundPickerLayout layout_mine(int width, int height, std::size_t sounds, std::size_t page,
                                            std::size_t categories, std::size_t first_category,
                                            PickerTabs tabs = {});

// The INSTRUMENTS tab (issue #245, ADR 0288): `rows` the items of each row
// (instrument_row_sizes), `pack_tile` the wide tile after them (no pack
// installed), page `page` of the lines.
[[nodiscard]] SoundPickerLayout layout_instruments(int width, int height, const std::vector<std::size_t>& rows,
                                                   bool pack_tile, std::size_t page, PickerTabs tabs = {});

// A pack's tab (issue #253): as INSTRUMENTS' rows (no wide tile), under
// its header line (tab_line, tab_line_h high), where the line costs the
// rows no line on a page (else tab_line is empty: the panel shows a stamped
// pack's LICENSED TO <name> in the picker's header instead).
[[nodiscard]] SoundPickerLayout layout_pack_tab(int width, int height, const std::vector<std::size_t>& rows,
                                                std::size_t page, PickerTabs tabs = {});

} // namespace pun::ui
