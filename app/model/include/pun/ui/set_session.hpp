// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// SETS in the app (issue #140, ADR 0166): the plain logic behind NEW,
// OPEN..., SAVE and SAVE AS..., unit tested without a window. The app's
// SetSession (app/src/ui) runs it with the file chooser, the set thread
// (platform::SetIo) and the stage-styled box.
//
// - Names and paths: the name under the logo, the .punk3 extension (ADR
//   0189; older sets are .punset and still open), the default folder.
// - The set menu's entries and the shortcuts (Ctrl+N, Ctrl+O, Ctrl+S,
//   Ctrl+Shift+S).
// - SetDirty: the unsaved dot. A set is clean at a mark (the engine's
//   set_revision() and the TRACKS row's serial, taken together); any other
//   mark has the dot.
// - SaveQueue: one save at a time; a request while one writes waits, and
//   several waiting fold into one more save.
// - UnsavedFlow: NEW, OPEN (and OPEN RECENT, #141) and quitting ask SAVE /
//   DON'T SAVE / CANCEL while the dot shows; SAVE goes on with the action
//   once the save succeeded, and a failed save stops there.
// - The TRACKS row in a set (SetState::row): which tracks, their order,
//   names and colours.
//
// Message thread only.

#include <pun/engine/set_state.hpp>
#include <pun/ui/shortcut.hpp>
#include <pun/ui/tracks_row.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

// ---------------------------------------------------------------------------
// Names and paths

inline constexpr std::string_view set_extension = ".punk3";      // new sets (ADR 0189)
inline constexpr std::string_view old_set_extension = ".punset"; // sets saved before 0189: still open
inline constexpr std::string_view untitled_set = "UNTITLED";

// The name under the logo: the file name without .punk3 or .punset, in
// capitals, or UNTITLED for an empty path.
[[nodiscard]] std::string set_display_name(const std::filesystem::path& path);
// `path` with .punk3 added when it ends in neither .punk3 nor .punset (any
// case): an older set keeps its name.
[[nodiscard]] std::filesystem::path with_set_extension(std::filesystem::path path);
// `path` with an ending .punset (any case) replaced by .punk3, else as it is:
// what SAVE AS... offers for an older set.
[[nodiscard]] std::filesystem::path with_new_set_extension(std::filesystem::path path);
// OPEN...'s file chooser filter: both extensions.
inline constexpr std::string_view open_set_filter = "*.punk3;*.punset";
// Documents\pun.ktu.red.3\sets.
[[nodiscard]] std::filesystem::path default_set_folder(const std::filesystem::path& documents);

// ---------------------------------------------------------------------------
// Files dropped on the frame (issue #342, ADR 0371)

// A set file by its name: .punk3 or .punset, any case.
[[nodiscard]] bool is_set_file(const std::filesystem::path& path);

// What a drop does: a drop holding a set opens the set only (the first, in
// the drop's order); the other files, sets or sounds, are ignored and the
// red line says how many. Without a set the files go where they did
// (sounds, instruments, packs, a GIF: the frame's own routing).
struct DropRoute {
    std::filesystem::path set; // empty: no set in the drop
    std::size_t ignored = 0;   // the other files, when a set opens

    [[nodiscard]] bool opens_set() const noexcept { return !set.empty(); }
};
[[nodiscard]] DropRoute route_drop(const std::vector<std::filesystem::path>& files);

// Said after OPENED <NAME> when a drop's other files were ignored: "" for
// none, "1 OTHER FILE IGNORED", "3 OTHER FILES IGNORED".
[[nodiscard]] std::string drop_ignored_note(std::size_t ignored);

// The frame's banner while a drop holding a set is over it (sounds show
// DROP TO LOAD on their track).
inline constexpr std::string_view drop_set_text = "DROP TO OPEN THE SET";

// ---------------------------------------------------------------------------
// The set menu and its keys

// from_set: FROM SET... (issue #450, ADR 0474): the panel, not a set of its own.
enum class SetCommand : std::uint8_t { new_set, open, save, save_as, from_set };
inline constexpr std::size_t set_command_count = 5;

// Ctrl+N, Ctrl+O, Ctrl+S, Ctrl+Shift+S (`key`: the letter, either case;
// `shortcut`: the platform's shortcut key held, Cmd on a Mac, ui::shortcut_down).
// Ctrl+Shift+O is FROM SET... (issue #450). Alt, or Shift with N, is none of them.
[[nodiscard]] std::optional<SetCommand> set_shortcut(int key, bool shortcut, bool shift, bool alt) noexcept;

struct SetMenuState {
    bool opening = false; // a set is being read, or the current one replaced
    bool asking = false;  // the unsaved box is up
};

struct SetMenuEntry {
    SetCommand command = SetCommand::new_set;
    std::string_view label;
    std::string_view shortcut;
    bool enabled = true;
};

// NEW, OPEN..., SAVE, SAVE AS..., in the menu's order (above SETTINGS), and
// FROM SET... (issue #450: the menu shows it after OPEN RECENT).
// All greyed while a set opens or the box asks; otherwise all enabled (a
// SAVE while one writes waits its turn). The shortcuts as the platform writes
// them: "CTRL+N", or "CMD+N" on a Mac (issue #269); the second form follows
// ui::key_platform().
[[nodiscard]] std::array<SetMenuEntry, set_command_count> set_menu_entries(const SetMenuState& state, KeyPlatform platform) noexcept;
[[nodiscard]] std::array<SetMenuEntry, set_command_count> set_menu_entries(const SetMenuState& state) noexcept;

// ---------------------------------------------------------------------------
// The unsaved dot

struct SetMark {
    std::uint64_t engine = 0; // Engine::set_revision()
    std::uint32_t row = 0;    // TrackList::serial()
    std::uint32_t overlay = 0; // SpectrumOverlay::serial() (issue #226)
    friend bool operator==(const SetMark&, const SetMark&) = default;
};

class SetDirty {
public:
    // Opened, new or saved: clean at `mark` (for a save, the mark at its
    // capture: a change made while it wrote keeps the dot).
    void mark_clean(SetMark mark) noexcept
    {
        clean_ = mark;
        forced_ = false;
    }
    // Dirty whatever the mark (a recovered set, #142), until the next clean.
    void force_dirty() noexcept { forced_ = true; }
    [[nodiscard]] bool dirty(SetMark now) const noexcept { return forced_ || !(now == clean_); }
    [[nodiscard]] SetMark clean() const noexcept { return clean_; }

private:
    SetMark clean_;
    bool forced_ = false;
};

// ---------------------------------------------------------------------------
// One save at a time

struct SaveRequest {
    std::filesystem::path path;
    bool continues = false; // the unsaved box's SAVE: its action waits for this save
    friend bool operator==(const SaveRequest&, const SaveRequest&) = default;
};

class SaveQueue {
public:
    // A save asked for: the one to start now (nothing is writing), or none
    // (it waits; a waiting one is replaced by it, keeping `continues`).
    [[nodiscard]] std::optional<SaveRequest> request(SaveRequest r);
    // The write finished: the waiting save to start now, if any.
    [[nodiscard]] std::optional<SaveRequest> finished();
    [[nodiscard]] bool writing() const noexcept { return writing_; }
    [[nodiscard]] const std::optional<SaveRequest>& waiting() const noexcept { return waiting_; }

private:
    bool writing_ = false;
    std::optional<SaveRequest> waiting_;
};

// ---------------------------------------------------------------------------
// The unsaved box

enum class SetAction : std::uint8_t { none, new_set, open, open_recent, quit };
enum class UnsavedChoice : std::uint8_t { save, dont_save, cancel };

class UnsavedFlow {
public:
    enum class Step : std::uint8_t {
        none,    // nothing to do (cancelled, a failed save, or busy)
        ask,     // show the box
        save,    // save the set (SAVE AS... when untitled), then call saved()
        proceed, // run action() now
    };
    struct Result {
        Step step = Step::none;
        SetAction action = SetAction::none;
        friend bool operator==(const Result&, const Result&) = default;
    };

    // An action that would close the set: proceed at once when clean, else
    // ask. While the box asks or its save runs, another request is ignored.
    Result request(SetAction action, bool dirty);
    // The box's answer: SAVE (Enter) saves, DON'T SAVE goes on, CANCEL (Esc)
    // drops the action.
    Result choose(UnsavedChoice choice);
    // The box's save finished: on success the action goes on; a failed save
    // (or SAVE AS... cancelled) stops, and the set stays.
    Result saved(bool ok);

    [[nodiscard]] bool asking() const noexcept { return phase_ == Phase::asking; }
    [[nodiscard]] bool saving() const noexcept { return phase_ == Phase::saving; }
    [[nodiscard]] bool busy() const noexcept { return phase_ != Phase::idle; }
    [[nodiscard]] SetAction action() const noexcept { return action_; }

private:
    enum class Phase : std::uint8_t { idle, asking, saving };
    Result done(Step step);
    Phase phase_ = Phase::idle;
    SetAction action_ = SetAction::none;
};

// The box's text: "UNSAVED CHANGES IN <NAME>" and what the action is.
[[nodiscard]] std::string unsaved_title(std::string_view name);
[[nodiscard]] std::string_view unsaved_detail(SetAction action) noexcept;

// ---------------------------------------------------------------------------
// The TRACKS row in a set

// The row as a set holds it (present).
[[nodiscard]] engine::SetRow row_of(const TrackList& list);
// The row for an opened set: its row when it has one (tracks past the
// engine's left out; an empty row gets track 1), else the tracks from 1 up
// to the last one that holds anything (a sound, a channel setting, a scene
// slot), at least one, with the default names and colours.
[[nodiscard]] TrackList row_list(const engine::SetState& state, std::size_t engine_tracks = max_tracks);

} // namespace pun::ui
