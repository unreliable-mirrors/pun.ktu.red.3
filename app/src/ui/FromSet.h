// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// FROM SET (issue #448, ADR 0471): another set opened read-only, for
// browsing and copying from (ui::copy_from_set, pun/ui/from_set.hpp). The
// FROM SET panel (#450) and the preview (#449) hold one FromSetSource.
//
// - open(): set.json only (SetFile::read_outline): the outline the panel
//   shows, no audio decoded. The file is opened read-only, never written.
// - load(): a track's audio, decoded on demand (SetFile::read_tracks: that
//   track's samples only) and kept until close(): for a preview of its
//   sound or clips, or a copy. Off the audio thread (decoding allocates
//   and reads the file, as LOAD does); the message thread is fine for a
//   track's few samples, a loader thread for a big keymap.
// - copy(): loads what the part needs, then ui::copy_from_set.
// - close(): lets go of the outline and every sample loaded (the panel
//   closing, ADR 0471 item 7). Samples a copy put in this set stay there.
//
// Not thread-safe: one thread at a time.

#include <pun/engine/set_state.hpp>
#include <pun/platform/set_file.hpp>
#include <pun/ui/from_set.hpp>

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace pun::ui {
class ViewModel;
class TrackList;
} // namespace pun::ui

namespace pun::app {

class FromSetSource {
public:
    // Opens `path`; empty on success, else the reason (SetFile's: SET NOT
    // FOUND, NOT A ZIP, MADE BY A NEWER VERSION, ...). Closes what was open.
    std::string open(const std::filesystem::path& path);
    void close() noexcept;

    [[nodiscard]] bool is_open() const noexcept { return state_.has_value(); }
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }
    [[nodiscard]] const ui::FromSetOutline& outline() const noexcept { return outline_; }
    // The other set as read: without audio, except the tracks loaded.
    [[nodiscard]] const engine::SetState* state() const noexcept { return state_ ? &*state_ : nullptr; }
    // An older set's sends moved into slots on read (issue #222), as opening it would.
    [[nodiscard]] const platform::LegacyMigration& migrated() const noexcept { return migrated_; }

    // `track`'s audio (the other set's engine track) decoded and kept; empty
    // on success (or loaded already), else the reason (A SAMPLE IS MISSING /
    // DAMAGED, the file gone since open: SET NOT FOUND).
    std::string load(std::size_t track);
    [[nodiscard]] bool loaded(std::size_t track) const noexcept;
    // Its sound as read, with its audio once loaded (the preview's).
    [[nodiscard]] const engine::SetTrack* track(std::size_t track) const noexcept;

    // A copy into this set: the track's audio loaded first when the part
    // needs it. A failed load refuses it (`reason` says why; nothing changed).
    struct Copy {
        ui::FromSetResult result;
        std::string reason; // a load's failure, "" otherwise
    };
    Copy copy(ui::ViewModel& model, ui::TrackList& row, const ui::FromSetRequest& request);

private:
    std::filesystem::path path_;
    std::optional<engine::SetState> state_;
    ui::FromSetOutline outline_;
    platform::LegacyMigration migrated_;
    std::vector<bool> loaded_;
};

} // namespace pun::app
