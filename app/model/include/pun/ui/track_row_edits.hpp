// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The TRACKS row's edits as steps of the set's UNDO (issue #458, ADR 0477):
// + ADD, DUPLICATE, DELETE, MOVE, a name and a colour. The row is the app's
// (TrackList), the tracks the engine's; each edit is one transaction around
// both, so an undo puts back the row's part (a track put on or taken off,
// its place, name and colour), MASTER's spectrum overlay with it, and what
// the engine's side changed (the track's instrument, the channels, the
// modulators, the clips and the scene slots). The row the history holds
// (SetHistory::attach) is the one these edit. Message thread only.

#include <pun/engine/engine.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace pun::ui {

class TrackList;
class ViewModel;

// + ADD: the lowest engine track not on the row goes at the end, clean and
// listening on IN 1-2 (ADD TRACK 03). Its position; nothing when the row
// is full (nothing changed).
std::optional<std::size_t> add_row_track(ViewModel& model, TrackList& row);

// DUPLICATE (issue #233, ADR 0268): the track at `position` into the engine
// track `dst` (the row's free_track()), right after it, named "BASS 2"
// ("DUPLICATE TRACK 03"). A refusal changes nothing; a queue_full copy is
// kept (the copy may be partial).
struct RowDuplicate {
    engine::Engine::DuplicateTrackResult result;
    std::optional<std::size_t> position; // the copy's on the row
};
RowDuplicate duplicate_row_track(ViewModel& model, TrackList& row, std::size_t position, std::size_t dst);

// DELETE: the track at `position` is reset (its sound, channel, slots, the
// modulation aimed at it...) and taken off the row ("DELETE TRACK 03").
// False (nothing changed) out of range or for the last track.
bool delete_row_track(ViewModel& model, TrackList& row, std::size_t position);

// MOVE ◀ ▶ ("MOVE TRACK 03"; a run of moves of one track is one step). The
// new position, or nothing at an end.
std::optional<std::size_t> move_row_track(ViewModel& model, TrackList& row, std::size_t position, int direction);

// A name ("RENAME TRACK 03"; empty: back to the default) and a colour
// ("COLOUR TRACK 03"; a run of taps on one track's colour is one step).
// Inside another edit's step (a sound naming its track) they join it.
void rename_row_track(ViewModel& model, TrackList& row, std::size_t engine_track, std::string name);
void colour_row_track(ViewModel& model, TrackList& row, std::size_t engine_track, std::uint8_t colour);

// A selection landing on a track that isn't on the row puts it there: not a
// step (a side effect of the selection, which isn't one; ADR 0477 item 6).
std::optional<std::size_t> enable_row_track(ViewModel& model, TrackList& row, std::size_t engine_track);

} // namespace pun::ui
