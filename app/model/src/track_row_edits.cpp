// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/track_row_edits.hpp>

#include <pun/ui/set_history.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <utility>

namespace pun::ui {

std::optional<std::size_t> add_row_track(ViewModel& model, TrackList& row)
{
    const auto track = row.free_track();
    if (!track) {
        return std::nullopt;
    }
    SetHistory::Transaction step(model.history(), track_undo_label("ADD TRACK", *track), UndoScope::of_whole_track(*track));
    const auto position = row.enable(*track);
    if (position) {
        // A new track starts clean (issue #172) and listens on IN 1-2 (0052),
        // monitor off, not muted.
        (void)model.new_track(*track);
    }
    return position;
}

RowDuplicate duplicate_row_track(ViewModel& model, TrackList& row, std::size_t position, std::size_t dst)
{
    RowDuplicate d;
    if (position >= row.count() || row.position_of(dst)) {
        d.result.error = engine::Engine::DuplicateError::out_of_range;
        return d;
    }
    const std::size_t src = row.engine_track(position);
    const std::string name = duplicate_name(row, position);
    SetHistory::Transaction step(model.history(), track_undo_label("DUPLICATE TRACK", src), UndoScope::of_whole_track(dst));
    d.result = model.duplicate_track(src, dst);
    if (!d.result.ok && d.result.error != engine::Engine::DuplicateError::queue_full) {
        return d; // refused: nothing changed
    }
    d.position = row.insert_after(position, dst);
    if (d.position) {
        row.rename(dst, name);
    }
    return d;
}

bool delete_row_track(ViewModel& model, TrackList& row, std::size_t position)
{
    if (position >= row.count() || row.count() <= 1) {
        return false;
    }
    const std::size_t track = row.engine_track(position);
    SetHistory::Transaction step(model.history(), track_undo_label("DELETE TRACK", track), UndoScope::of_whole_track(track));
    // The track goes quiet, stops listening and loses its sound; its engine
    // track is free for the next + ADD (issue #92). The overlay lets go of
    // it in the same step (SetHistory).
    (void)model.delete_track(track);
    return row.remove(position);
}

std::optional<std::size_t> move_row_track(ViewModel& model, TrackList& row, std::size_t position, int direction)
{
    if (position >= row.count()) {
        return std::nullopt;
    }
    const std::size_t track = row.engine_track(position);
    SetHistory::Transaction step(model.history(), track_undo_label("MOVE TRACK", track), UndoScope::of_row(),
                                 merge_key("row.move", track));
    return row.move(position, direction);
}

void rename_row_track(ViewModel& model, TrackList& row, std::size_t engine_track, std::string name)
{
    SetHistory::Transaction step(model.history(), track_undo_label("RENAME TRACK", engine_track), UndoScope::of_row());
    row.rename(engine_track, std::move(name));
}

void colour_row_track(ViewModel& model, TrackList& row, std::size_t engine_track, std::uint8_t colour)
{
    SetHistory::Transaction step(model.history(), track_undo_label("COLOUR TRACK", engine_track), UndoScope::of_row(),
                                 merge_key("row.colour", engine_track));
    row.set_colour(engine_track, colour);
}

std::optional<std::size_t> enable_row_track(ViewModel& model, TrackList& row, std::size_t engine_track)
{
    SetHistory::NotAStep selection(model.history()); // follows the selection (ADR 0477 item 6)
    return row.enable(engine_track);
}

} // namespace pun::ui
