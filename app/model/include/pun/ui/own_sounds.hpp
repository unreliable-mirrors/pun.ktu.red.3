// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Your own sounds in the SOUNDS... picker's MINE tab (issue #195, ADR 0223):
// the plain part, unit tested without a window. SAVE SOUND (issue #194)
// writes `<sounds folder>\<category>\<name>.punk3sound`; the app's
// SoundPickerPanel draws MINE from this.
//
// - list_own_sounds(): the folder's categories (its subfolders) and the
//   sounds in them, by name only: a file is read when it is loaded (the
//   listing runs off the message thread). A file that isn't a zip at all is
//   known broken at once (its first 4 bytes); the rest show up on a tap.
// - rename_own_sound() / delete_own_sound(): the file operations.
// - OwnSounds: MINE's state: the listing, the category shown (none: ALL),
//   the chosen sound, ◀ ▶ through the shown category (skipping the ones known
//   broken), the page of tiles, broken files and their reasons.
//
// Message thread only, except list_own_sounds (any thread).

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

struct OwnSound {
    std::string name;     // the file's name without .punk3sound, upper case: the tile's and the track's
    std::string category; // its folder's name, as it is
    std::filesystem::path path;
    std::string reason;   // why it can't load (empty: not known broken)

    [[nodiscard]] bool broken() const noexcept { return !reason.empty(); }
    friend bool operator==(const OwnSound&, const OwnSound&) = default;
};

struct OwnSoundListing {
    std::filesystem::path folder;
    std::vector<std::string> categories; // the subfolders, by name
    std::vector<OwnSound> sounds;        // by category, then name

    friend bool operator==(const OwnSoundListing&, const OwnSoundListing&) = default;
};

// The folder's categories and sounds (files ending .punk3sound, any case,
// directly in a category; files right in the folder aren't listed). None
// when it doesn't exist.
[[nodiscard]] OwnSoundListing list_own_sounds(const std::filesystem::path& folder);

// The empty folder's hint (no sound in any category).
inline constexpr std::string_view own_sounds_empty_hint = "SAVE SOUND IN SHAPE TO ADD YOURS";

namespace own_reason {
inline constexpr std::string_view no_name = "TYPE A NAME FIRST";
inline constexpr std::string_view name_taken = "THAT NAME IS TAKEN IN ITS CATEGORY";
inline constexpr std::string_view cant_rename = "CAN'T RENAME THE FILE";
inline constexpr std::string_view cant_delete = "CAN'T DELETE THE FILE";
inline constexpr std::string_view not_found = "SOUND NOT FOUND";
} // namespace own_reason

struct OwnFileResult {
    bool ok = false;
    std::string reason;         // own_reason, when not ok
    std::filesystem::path path; // the file now (a rename's new path)

    explicit operator bool() const noexcept { return ok; }
};

// Renames the file in its category: `name` is sanitized (sanitize_sound_name);
// a name another file has there already is refused.
[[nodiscard]] OwnFileResult rename_own_sound(const std::filesystem::path& path, std::string_view name);
[[nodiscard]] OwnFileResult delete_own_sound(const std::filesystem::path& path);

class OwnSounds {
public:
    // A new listing (a refresh): the category shown and the chosen sound stay
    // where they still are (by name, by path); reasons already found for a
    // file that is still there stay too.
    void set_listing(OwnSoundListing listing);
    [[nodiscard]] const OwnSoundListing& listing() const noexcept { return listing_; }
    [[nodiscard]] bool empty() const noexcept { return listing_.sounds.empty(); }

    // The category shown: an index into listing().categories, none: ALL.
    [[nodiscard]] std::optional<std::size_t> category() const noexcept { return category_; }
    void show_category(std::optional<std::size_t> category);
    // The listing's indices of the shown category's sounds, in order.
    [[nodiscard]] std::vector<std::size_t> shown() const;

    // The chosen sound (tapped, stepped to, renamed): an index into the listing.
    [[nodiscard]] std::optional<std::size_t> chosen() const noexcept { return chosen_; }
    // A tile tapped: `index` chosen. The sound to load: none when it is
    // known broken (or out of range).
    std::optional<std::size_t> pick(std::size_t index);
    // ◀ ▶ (-1 / +1): the previous / next sound of the shown category, round
    // at the ends, past the ones known broken; with none of it chosen, the
    // last / the first. None: nothing to load.
    std::optional<std::size_t> step(int direction);
    // A file found broken when read: never loaded, its tile dimmed.
    void mark_broken(std::size_t index, std::string reason);

    // After the file operations: the sound renamed (its name and path; the
    // list sorted again, chosen follows it) or deleted (chosen gone).
    void renamed(std::size_t index, const std::filesystem::path& path);
    void removed(std::size_t index);

    // The page of tiles: `per_page` a full page's tiles.
    [[nodiscard]] std::size_t page() const noexcept { return page_; }
    [[nodiscard]] std::size_t pages(std::size_t per_page) const;
    void next_page(std::size_t per_page);
    // The page that holds the chosen sound (when it is shown).
    void follow(std::size_t per_page);
    // The shown sounds on the page.
    [[nodiscard]] std::vector<std::size_t> on_page(std::size_t per_page) const;

private:
    void sort();

    OwnSoundListing listing_;
    std::optional<std::size_t> category_;
    std::optional<std::size_t> chosen_;
    std::size_t page_ = 0;
};

} // namespace pun::ui
