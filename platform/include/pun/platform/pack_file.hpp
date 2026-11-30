// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The instruments pack (issue #244, ADR 0285): `<name>.punk3pack`, a zip
// holding
//   pack.json         { "format": 1, "app": "pun.ktu.red.3",
//                       "name": "INSTRUMENTS", "version": "1.0.0",
//                       "credits": "..." (optional),
//                       "licensed_to": "..." (optional, issue #253),
//                       "sounds": [ { "name": "GRAND PIANO" (optional),
//                                     "file": "grand-piano.punk3sound",
//                                     "group": "piano" }, ... ] }
//   <file>.punk3sound one saved sound per instrument (SetFile::write_sound's
//                     format, ADR 0224), its samples Ogg Vorbis (ADR 0285)
//                     or WAV. Written stored (not deflated), so a sound is
//                     read straight from the pack; a deflated one (a pack
//                     zipped by hand) is read through memory.
//
// - "version": whole numbers with dots ("1", "1.2.0"; a JSON whole number
//   reads as its text), compared part by part (a missing part is 0).
// - "group": as written, in lower case. The app knows piano, organs,
//   strings, choir and percussion (pack_groups); another is kept, for the
//   app to place.
// - A sound's "name" is what the track takes; without one, its file's name
//   without the extension, in upper case.
// - At least one sound, at most pack_sounds_max.
// - "licensed_to" (issue #253, ADR 0297): the buyer's name a paid pack is
//   stamped with; the app shows LICENSED TO <name>. Any text: control
//   characters as spaces, trimmed, at most pack_licensed_to_max characters.
//   Nothing checks it.
//
// A pack is checked before it is installed: every sound reads (each
// decoded, one at a time, and let go). The installed copy lives in the
// packs folder (Documents\pun.ktu.red.3\packs by default) as
// `<name>-<version>.punk3pack` (lower case; characters other than a-z,
// 0-9, '.', '_' and '-' as '-'). A newer version of the same pack name (case
// ignored) replaces the older; the same version installs again (a repair);
// an older one is refused. Nothing here downloads.
//
// Any thread but the audio thread (the app installs on a worker). Nothing
// throws out of these: failures come back with a reason in capitals (as
// the set file's, for the message slot) and a detail naming what failed.

#include <pun/engine/set_state.hpp>
#include <pun/platform/set_file.hpp>

#include <array>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::platform {

// The reasons a pack's read, check or install gives.
namespace pack_reason {
inline constexpr std::string_view not_found = "PACK NOT FOUND";
// Not a zip, or a zip without pack.json.
inline constexpr std::string_view not_a_pack = "NOT A PACK";
// pack.json isn't JSON, or lacks the name, a valid version or a sound list.
inline constexpr std::string_view broken_pack_json = "BROKEN PACK.JSON";
// pack.json's format, or a sound's, is newer than this build reads.
inline constexpr std::string_view newer_version = "MADE BY A NEWER VERSION";
// pack.json names a file the zip doesn't hold.
inline constexpr std::string_view missing_sound = "A SOUND IS MISSING";
// A sound doesn't read (the detail says which and why).
inline constexpr std::string_view bad_sound = "A SOUND IS DAMAGED";
// Installing: a newer version of the same pack is installed.
inline constexpr std::string_view newer_installed = "A NEWER PACK IS INSTALLED";
inline constexpr std::string_view cant_make_folder = set_reason::cant_make_folder;
inline constexpr std::string_view cant_write = set_reason::cant_write;
} // namespace pack_reason

// pack.json's format this build reads and writes.
inline constexpr int pack_format = 1;
inline constexpr std::size_t pack_sounds_max = 1024;
// Issue #253: licensed_to's length, in characters (code points).
inline constexpr std::size_t pack_licensed_to_max = 64;
// The groups the app shows (ADR 0285), in its order.
inline constexpr std::array<std::string_view, 5> pack_groups{"piano", "organs", "strings", "choir", "percussion"};

// A sound of a pack, as pack.json lists it.
struct PackSound {
    std::string name;  // what the track takes (upper case unless written otherwise)
    std::string group; // lower case
    std::string file;  // the zip entry: "grand-piano.punk3sound"

    friend bool operator==(const PackSound&, const PackSound&) = default;
};

struct PackInfo {
    std::string name;    // "INSTRUMENTS"
    std::string version; // "1.0.0"
    std::string credits; // empty: none
    std::string licensed_to; // issue #253: the buyer's name (empty: not stamped)
    std::vector<PackSound> sounds;

    friend bool operator==(const PackInfo&, const PackInfo&) = default;
};

struct PackReadResult {
    std::optional<PackInfo> pack; // set when read
    std::string reason;           // empty when read (pack_reason)
    std::string detail;           // what failed: "GRAND PIANO: A SAMPLE IS DAMAGED"

    explicit operator bool() const noexcept { return pack.has_value(); }
};

// One sound read from a pack: its state as SetFile::read_sound gives it.
struct PackSoundRead {
    std::optional<engine::SetState> state;
    std::string name;   // the sound's (PackSound::name)
    std::string reason; // empty when read (pack_reason)
    std::string detail; // the sound's own reason (a set_reason), when damaged

    explicit operator bool() const noexcept { return state.has_value(); }
};

// A text file in the pack beside pack.json and the sounds (issue #247: the
// README), by its entry name.
struct PackTextEntry {
    std::string name; // "README.txt"
    std::string text;
};

// done of total sounds checked; called after each.
using PackProgress = std::function<void(std::size_t done, std::size_t total)>;

class PackFile {
public:
    static constexpr std::string_view extension = ".punk3pack";

    // pack.json, and that each sound it lists is in the zip (nothing
    // decoded: cheap). Reasons: PACK NOT FOUND, NOT A PACK, BROKEN
    // PACK.JSON, MADE BY A NEWER VERSION, A SOUND IS MISSING.
    [[nodiscard]] static PackReadResult read(const std::filesystem::path& path);

    // One sound, decoded now (the pack read first, or not: only `sound.file`
    // is looked at). Reasons: PACK NOT FOUND, NOT A PACK, A SOUND IS MISSING,
    // MADE BY A NEWER VERSION (the sound's format), A SOUND IS DAMAGED (with
    // the sound's own reason in `detail`).
    [[nodiscard]] static PackSoundRead read_sound(const std::filesystem::path& path, const PackSound& sound);

    // read(), then every sound read and let go, one at a time: what
    // install_pack checks. A sound's failure is the pack's, the detail
    // naming the sound.
    [[nodiscard]] static PackReadResult check(const std::filesystem::path& path, const PackProgress& progress = {});

    // Writes a pack (the pack builder's, tests'): pack.json from `info`,
    // then `sources[i]` (a .punk3sound on disk) stored as entry
    // `info.sounds[i].file`. Through `<path>.tmp` and a rename, as
    // SetFile::write. Reasons: CAN'T MAKE THE FOLDER, CAN'T WRITE THE FILE
    // (also for a source that can't be read, or sources not matching the
    // sounds one to one).
    // Issue #247: `extras` are text entries beside them (the pack's
    // README.txt), deflated; the reader leaves them alone.
    static SetWriteResult write(const std::filesystem::path& path, const PackInfo& info,
                                const std::vector<std::filesystem::path>& sources,
                                const std::vector<PackTextEntry>& extras = {});

    // pack.json's text, and a pack from it (tests).
    [[nodiscard]] static std::string to_json(const PackInfo& info);
    [[nodiscard]] static PackReadResult from_json(std::string_view json);

    // Issue #253: licensed_to as kept: control characters as spaces, trimmed,
    // cut to pack_licensed_to_max characters (never inside one), trimmed again.
    [[nodiscard]] static std::string clean_licensed_to(std::string_view text);

    // A version as written in pack.json: whole numbers with dots.
    [[nodiscard]] static bool valid_version(std::string_view version) noexcept;
    // < 0, 0, > 0 as `a` is older, the same, newer than `b` (valid ones).
    [[nodiscard]] static int compare_versions(std::string_view a, std::string_view b) noexcept;
    // The installed copy's file name: "instruments-1.0.0.punk3pack".
    [[nodiscard]] static std::string installed_file_name(const PackInfo& info);
};

// A pack in the packs folder.
struct InstalledPack {
    std::filesystem::path path;
    PackInfo info;
};

// The packs installed in `folder` (its .punk3pack files, read as
// PackFile::read: one that doesn't read is left out), one per pack name
// (the newest), by name. None for a folder that doesn't exist.
[[nodiscard]] std::vector<InstalledPack> installed_packs(const std::filesystem::path& folder);

struct PackInstallResult {
    bool ok = false;
    std::string reason; // empty when installed (pack_reason)
    std::string detail; // what failed; for A NEWER PACK IS INSTALLED, the installed version
    std::optional<InstalledPack> installed;  // the installed copy, when ok
    std::vector<std::filesystem::path> replaced; // older copies removed

    explicit operator bool() const noexcept { return ok; }
};

// Checks the pack at `pack` (PackFile::check), then copies it into `folder`
// (made if missing) as installed_file_name, through a temporary file and a
// rename, and removes older versions of the same pack. The pack checked
// and refused leaves the folder as it was. Installing the installed file
// itself only checks it.
PackInstallResult install_pack(const std::filesystem::path& pack, const std::filesystem::path& folder,
                               const PackProgress& progress = {});

// Documents\pun.ktu.red.3\packs.
[[nodiscard]] std::filesystem::path default_packs_folder();

} // namespace pun::platform
