// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Clip editing with undo / redo (issue #37, ADR 0056, 0072), and shared
// clips: copy on edit, LINKED, the uses of a clip (issue #39). Control
// thread only: the audio thread sees the results as new clip versions in
// the ClipSet it acquires each block, and as repoint commands.

#include <pun/engine/engine.hpp>

#include <algorithm>
#include <utility>

namespace pun::engine {

namespace {

ClipEditResult result(ClipEditStatus status, const std::shared_ptr<const Clip>& clip)
{
    ClipEditResult r;
    r.status = status;
    r.version = clip != nullptr ? clip->version() : 0;
    r.clip = clip != nullptr ? clip->id() : no_clip;
    return r;
}

bool holds(const TrackClip& tc, ClipId clip) noexcept
{
    return clip != no_clip && (tc.playing == clip || tc.pending == clip);
}

std::vector<std::uint32_t> without(std::vector<std::uint32_t> tracks, std::size_t track)
{
    tracks.erase(std::remove(tracks.begin(), tracks.end(), static_cast<std::uint32_t>(track)), tracks.end());
    return tracks;
}

} // namespace

bool Engine::clip_recording(ClipId clip) const
{
    if (clip == no_clip) {
        return false;
    }
    for (const RecControl& c : rec_controls_) {
        if (c.pass.active && c.pass.clip == clip) {
            return true; // taken up: recording (or ended, not yet collected)
        }
        if (c.next_clip == clip) {
            return true; // armed (pressed), not yet taken up by update_recording()
        }
    }
    return false;
}

// ---- Uses and repoints (issue #39) ---------------------------------------------

TrackClip Engine::current_track_clip(std::size_t track) const
{
    TrackClip tc = track_clip(track);
    if (track >= repoint_controls_.size()) {
        return tc;
    }
    for (const RepointSent& r : repoint_controls_[track].in_flight) {
        if (r.seq <= tc.repoints) {
            continue; // the audio thread has it: already in tc
        }
        if (tc.playing == r.from) {
            tc.playing = r.to;
        }
        if (tc.pending == r.from) {
            tc.pending = r.to;
        }
    }
    return tc;
}

std::vector<std::uint32_t> Engine::clip_tracks(ClipId clip) const
{
    std::vector<std::uint32_t> tracks;
    if (clip == no_clip) {
        return tracks;
    }
    for (std::size_t t = 0; t < players_.size(); ++t) {
        if (holds(current_track_clip(t), clip)) {
            tracks.push_back(static_cast<std::uint32_t>(t));
        }
    }
    return tracks;
}

ClipUsage Engine::clip_usage(ClipId clip) const
{
    ClipUsage u;
    u.tracks = clip_tracks(clip);
    u.scenes = clip_scene_slots(clip);
    u.linked = clip_store_.linked(clip);
    return u;
}

bool Engine::repoint(std::size_t track, ClipId from, ClipId to)
{
    if (track >= repoint_controls_.size() || track > 0xFF || to > 0xFFFFFFu) {
        return false;
    }
    if (!push_command(Command::make_repoint_clip(static_cast<std::uint8_t>(track), from, to))) {
        return false;
    }
    RepointControl& rc = repoint_controls_[track];
    rc.in_flight.push_back({++rc.sent, from, to});
    return true;
}

void Engine::prune_repoints()
{
    for (std::size_t t = 0; t < repoint_controls_.size(); ++t) {
        std::vector<RepointSent>& in_flight = repoint_controls_[t].in_flight;
        if (in_flight.empty()) {
            continue;
        }
        const std::uint32_t done = track_clip(t).repoints;
        in_flight.erase(std::remove_if(in_flight.begin(), in_flight.end(),
                                       [done](const RepointSent& r) { return r.seq <= done; }),
                        in_flight.end());
    }
}

ClipId Engine::copy_for(std::size_t track, const std::shared_ptr<const Clip>& original, ClipContents contents,
                        bool step)
{
    const bool repointed = holds(current_track_clip(track), original->id());
    const ClipId copy = clip_store_.duplicate(original->id(), std::move(contents));
    if (copy == no_clip) {
        return no_clip;
    }
    // The copy is published before its repoint is sent, so the audio thread
    // finds it in the snapshot of the block it takes the repoint in.
    if (repointed && !repoint(track, original->id(), copy)) {
        (void)clip_store_.remove(copy);
        return no_clip;
    }
    if (step) {
        clip_history_.push_copy(original, clip_store_.get(copy), track);
    }
    return copy;
}

bool Engine::back_to_original(std::size_t track, ClipId copy, ClipId original)
{
    if (holds(current_track_clip(track), copy) && !repoint(track, copy, original)) {
        return false;
    }
    dropping_.push_back(copy);
    (void)drop_unused_copies();
    return true;
}

std::size_t Engine::drop_unused_copies()
{
    prune_repoints();
    std::size_t removed = 0;
    for (std::size_t i = dropping_.size(); i-- > 0;) {
        const ClipId id = dropping_[i];
        if (clip_store_.get(id) == nullptr) {
            dropping_.erase(dropping_.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        if (clip_recording(id)) {
            continue; // REC holds it: wait
        }
        bool in_flight = false;
        bool used = false;
        for (std::size_t t = 0; t < players_.size(); ++t) {
            for (const RepointSent& r : repoint_controls_[t].in_flight) {
                in_flight = in_flight || r.from == id || r.to == id;
            }
            used = used || holds(track_clip(t), id);
        }
        used = used || !clip_scene_slots(id).empty(); // a scene slot took it up (issue #58)
        if (in_flight) {
            continue; // the audio thread may still play it: wait
        }
        if (!used) {
            (void)clip_store_.remove(id);
            clip_history_.forget(id);
            ++removed;
        }
        // (Used: another track took it up since; it stays a clip of its own.)
        dropping_.erase(dropping_.begin() + static_cast<std::ptrdiff_t>(i));
    }
    return removed;
}

// ---- Edits, undo, redo ---------------------------------------------------------

ClipEditResult Engine::edit_clip(ClipId clip, const ClipEdit& edit, bool continues_gesture, std::size_t track)
{
    const std::shared_ptr<const Clip> before = clip_store_.get(clip);
    if (before == nullptr) {
        return {};
    }
    return edit_clip_contents(clip, apply_edit(before->contents(), edit), continues_gesture, track);
}

ClipEditResult Engine::edit_clip_contents(ClipId clip, ClipContents contents, bool continues_gesture,
                                          std::size_t track)
{
    (void)drop_unused_copies();
    std::shared_ptr<const Clip> before = clip_store_.get(clip);
    if (before == nullptr) {
        return {};
    }
    if (clip_recording(clip)) {
        return result(ClipEditStatus::recording, before);
    }
    contents = normalize(std::move(contents));
    if (contents == before->contents()) {
        return result(ClipEditStatus::unchanged, before);
    }
    if (track != no_track && !clip_store_.linked(clip)) {
        ClipUsage usage = clip_usage(clip);
        if (usage.used_besides(track)) {
            // Copy on edit (ADR 0056): this use gets a copy, the others keep the original.
            const ClipId copy = copy_for(track, before, std::move(contents), true);
            if (copy == no_clip) {
                return result(ClipEditStatus::busy, before);
            }
            ClipEditResult r = result(ClipEditStatus::done, clip_store_.get(copy));
            r.original = clip;
            r.copied = true;
            r.kept_by = without(std::move(usage.tracks), track);
            r.kept_in = std::move(usage.scenes); // scene slots keep the original (issue #58)
            return r;
        }
    }
    if (!clip_store_.update(clip, std::move(contents))) {
        return {};
    }
    plan_scene_tempos(); // issue #339: its keys
    std::shared_ptr<const Clip> after = clip_store_.get(clip);
    const ClipEditResult r = result(ClipEditStatus::done, after);
    if (continues_gesture) {
        clip_history_.extend(std::move(before), std::move(after));
    } else {
        clip_history_.push(std::move(before), std::move(after));
    }
    return r;
}

ClipEditResult Engine::undo_clip(ClipId clip)
{
    (void)drop_unused_copies();
    const std::shared_ptr<const Clip> now = clip_store_.get(clip);
    if (now == nullptr) {
        clip_history_.forget(clip);
        return {};
    }
    if (clip_recording(clip)) {
        return result(ClipEditStatus::recording, now);
    }
    if (const ClipHistoryStep* next = clip_history_.next_undo(clip); next != nullptr && next->copied_from != no_clip) {
        // The step that copied a shared clip (issue #39): back to the
        // original. The copy is dropped once nothing uses it; no redo.
        const std::shared_ptr<const Clip> original = clip_store_.get(next->copied_from);
        if (original != nullptr) {
            std::optional<ClipHistoryStep> step = clip_history_.take_undo(clip);
            if (step->print) {
                // PRINT FX (issue #446): the original back on the track (at
                // once, or the print waiting lets go) and in its scene slot,
                // and the printed effects ON.
                if (holds(current_track_clip(step->track), clip) && !repoint(step->track, clip, original->id())) {
                    clip_history_.untake_undo(clip, std::move(*step));
                    return result(ClipEditStatus::busy, now);
                }
                if (step->scene != no_scene) {
                    (void)repoint_slot(step->scene, step->track, clip, original->id());
                }
                for (std::size_t s = 0; s < midi_fx_slot_count; ++s) {
                    if ((step->printed >> s & 1u) != 0) {
                        (void)set_track_midi_fx_on(step->track, s, true);
                    }
                }
                dropping_.push_back(clip);
                (void)drop_unused_copies();
            } else if (step->scene != no_scene) {
                // Copied for a scene slot (issue #58): the slot points back, and
                // the track playing the copy from that scene with it (issue #59).
                if (plays_from_scene(step->track, step->scene, clip) &&
                    !repoint(step->track, clip, original->id())) {
                    clip_history_.untake_undo(clip, std::move(*step));
                    return result(ClipEditStatus::busy, now);
                }
                (void)repoint_slot(step->scene, step->track, clip, original->id());
                dropping_.push_back(clip);
                (void)drop_unused_copies();
            } else if (!back_to_original(step->track, clip, original->id())) {
                clip_history_.untake_undo(clip, std::move(*step));
                return result(ClipEditStatus::busy, now);
            }
            clip_history_.discard_redo(clip);
            ClipEditResult r = result(ClipEditStatus::done, original);
            r.original = original->id();
            r.relinked = true;
            return r;
        }
        // The original is gone: undone as any step, in the copy.
    }
    std::optional<ClipHistoryStep> step = clip_history_.take_undo(clip);
    if (!step) {
        return result(ClipEditStatus::nothing, now);
    }
    if (!clip_store_.update(clip, step->before->contents())) {
        clip_history_.untake_undo(clip, std::move(*step));
        return {};
    }
    return result(ClipEditStatus::done, clip_store_.get(clip));
}

ClipEditResult Engine::redo_clip(ClipId clip)
{
    (void)drop_unused_copies();
    const std::shared_ptr<const Clip> now = clip_store_.get(clip);
    if (now == nullptr) {
        clip_history_.forget(clip);
        return {};
    }
    if (clip_recording(clip)) {
        return result(ClipEditStatus::recording, now);
    }
    std::optional<ClipHistoryStep> step = clip_history_.take_redo(clip);
    if (!step) {
        return result(ClipEditStatus::nothing, now);
    }
    if (!clip_store_.update(clip, step->after->contents())) {
        clip_history_.untake_redo(clip, std::move(*step));
        return {};
    }
    return result(ClipEditStatus::done, clip_store_.get(clip));
}

} // namespace pun::engine
