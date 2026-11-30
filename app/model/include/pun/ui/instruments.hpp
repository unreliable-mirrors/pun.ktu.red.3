// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The INSTRUMENTS tab of SOUNDS... (issue #245, ADR 0285, 0288): the plain
// part, unit tested without a window. The app's SoundPickerPanel draws it
// (layout_instruments, in factory_sounds.hpp) and fills the pack sounds from
// platform::installed_packs.
//
// - Rows by group, in instrument_groups' order (PIANO, ORGANS, STRINGS,
//   CHOIR, PERCUSSION): the installed packs' sounds first (in their
//   pack.json order, the packs by name), then the built-in INSTRUMENTS
//   family's (in the library's order). A row with nothing in it isn't shown.
//   A group the app doesn't know (a newer pack's) gets a row of its own
//   after the five, titled with its name in upper case ("" : MORE).
// - ◀ ▶ step through the tab in row order, round at the ends.
// - The texts: the wide tile without a pack, the install's progress and
//   its note.
//
// Message thread only.

#include <pun/ui/factory_sounds.hpp>

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

// A sound of an installed pack, as the tab lists it.
struct PackSoundEntry {
    std::string name;    // "GRAND PIANO": what the tile shows and the track takes
    std::string group;   // "piano" (lower case, as the pack's reader keeps it)
    std::string pack;    // "INSTRUMENTS 1.0": the tile's second line
    std::size_t pack_index = 0;  // which installed pack
    std::size_t sound_index = 0; // which of its sounds

    friend bool operator==(const PackSoundEntry&, const PackSoundEntry&) = default;
};

// A tile of the tab: a built-in sound (its library index) or a pack's (an
// index into the pack sounds).
struct InstrumentItem {
    bool pack = false;
    std::size_t index = 0;

    friend bool operator==(const InstrumentItem&, const InstrumentItem&) = default;
};

struct InstrumentRow {
    std::string group; // "piano"
    std::string title; // "PIANO"
    std::vector<InstrumentItem> items;

    friend bool operator==(const InstrumentRow&, const InstrumentRow&) = default;
};

// "piano" -> "PIANO" ... ; another group in upper case; "" -> "MORE".
[[nodiscard]] std::string instrument_group_title(std::string_view group);

// The tab's rows (only those with something in them).
[[nodiscard]] std::vector<InstrumentRow> instrument_rows(const std::vector<FactorySound>& library,
                                                         const std::vector<PackSoundEntry>& pack);
// Every item, row after row: the order ◀ ▶ step in (and the tiles').
[[nodiscard]] std::vector<InstrumentItem> instrument_order(const std::vector<InstrumentRow>& rows);
// How many items each row holds (layout_instruments' rows).
[[nodiscard]] std::vector<std::size_t> instrument_row_sizes(const std::vector<InstrumentRow>& rows);
// ◀ ▶ (-1 / +1) from `current`: the previous / next item, round at the
// ends; without a current one in the order, the last / the first. None for
// an empty order or a direction of 0.
[[nodiscard]] std::optional<InstrumentItem> step_instrument(const std::vector<InstrumentItem>& order,
                                                            std::optional<InstrumentItem> current, int direction);
// Where `item` is in the order (none: not in it).
[[nodiscard]] std::optional<std::size_t> instrument_place(const std::vector<InstrumentItem>& order,
                                                          InstrumentItem item);

// ---------------------------------------------------------------------------
// The pack's texts

// The wide tile without a pack (ADR 0285; the pack's name, ADR 0294).
inline constexpr std::string_view pack_tile_text =
    "BASIC INSTRUMENTS PACK: FREE AT pun.ktu.red/3 \xc2\xb7 DROP IT HERE";
// The chooser's filter.
inline constexpr std::string_view pack_file_patterns = "*.punk3pack";
// A file ending .punk3pack (any case).
[[nodiscard]] bool is_pack_file(const std::filesystem::path& path);
// A version as the notes show it: trailing ".0" parts dropped down to two
// ("1.0.0" -> "1.0", "1.2.0" -> "1.2", "2" -> "2", "1.0.3" stays).
[[nodiscard]] std::string pack_version_text(std::string_view version);
// "INSTRUMENTS 1.0" (the tile's second line, the notes).
[[nodiscard]] std::string pack_title_text(std::string_view name, std::string_view version);
// "INSTRUMENTS 1.0 INSTALLED · 18 SOUNDS" (1 SOUND).
[[nodiscard]] std::string pack_installed_text(std::string_view name, std::string_view version, std::size_t sounds);
// "INSTALLING PUN-BASIC-INSTRUMENTS-1.0.0.PUNK3PACK..." (before the check counts),
// then "INSTALLING PACK: CHECKED 5/18 SOUNDS".
[[nodiscard]] std::string pack_installing_text(const std::filesystem::path& path);
[[nodiscard]] std::string pack_checking_text(std::size_t done, std::size_t total);
// "PACK NOT INSTALLED: A SOUND IS DAMAGED · GRAND PIANO: A SAMPLE IS DAMAGED"
// (no detail: the reason alone).
[[nodiscard]] std::string pack_not_installed_text(std::string_view reason, std::string_view detail);

} // namespace pun::ui
