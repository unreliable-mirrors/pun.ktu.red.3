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

// ---- Set-wide UNDO's clips part (issue #459) -----------------------------------

ClipsPart Engine::capture_clips() const
{
    ClipsPart p;
    const std::vector<ClipId> ids = clip_store_.ids();
    p.clips.reserve(ids.size());
    for (const ClipId id : ids) {
        p.clips.push_back({id, clip_store_.get(id), clip_store_.meta(id)});
    }
    std::vector<SceneId> scenes = scene_store_.order();
    std::sort(scenes.begin(), scenes.end());
    for (const SceneId id : scenes) {
        const std::shared_ptr<const Scene> s = scene_store_.get(id);
        for (std::size_t t = 0; s != nullptr && t < s->slot_count(); ++t) {
            if (s->slot(t) != no_clip) {
                p.slots.push_back({id, static_cast<std::uint32_t>(t), s->slot(t)});
            }
        }
    }
    p.tracks.reserve(players_.size());
    for (std::size_t t = 0; t < players_.size(); ++t) {
        const TrackClip tc = current_track_clip(t);
        p.tracks.push_back({tc.playing, tc.pending});
    }
    return p;
}

namespace {

const ClipsPartClip* find_clip(const ClipsPart& p, ClipId id) noexcept
{
    const auto it = std::lower_bound(p.clips.begin(), p.clips.end(), id,
                                     [](const ClipsPartClip& c, ClipId x) { return c.id < x; });
    return it != p.clips.end() && it->id == id ? &*it : nullptr;
}

const ClipsPartSlot* find_slot(const ClipsPart& p, SceneId scene, std::uint32_t track) noexcept
{
    for (const ClipsPartSlot& s : p.slots) {
        if (s.scene == scene && s.track == track) {
            return &s;
        }
    }
    return nullptr;
}

bool has_clip(const ClipsPartClip* c) noexcept { return c != nullptr && c->clip != nullptr; }

} // namespace

bool Engine::restore_clips(const ClipsPart& from_given, const ClipsPart& to_given, std::vector<ClipId>& let_go)
{
    prune_repoints();
    ClipsPart from = from_given;
    ClipsPart to = to_given;
    const auto by_id = [](const ClipsPartClip& a, const ClipsPartClip& b) { return a.id < b.id; };
    std::sort(from.clips.begin(), from.clips.end(), by_id);
    std::sort(to.clips.begin(), to.clips.end(), by_id);

    // The clips this step changed (a clip on one side only: none on the other).
    std::vector<ClipId> ids;
    for (const ClipsPart* p : {&from, &to}) {
        for (const ClipsPartClip& c : p->clips) {
            ids.push_back(c.id);
        }
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    std::erase_if(ids, [&](ClipId id) {
        const ClipsPartClip* f = find_clip(from, id);
        const ClipsPartClip* t = find_clip(to, id);
        if (!has_clip(f) && !has_clip(t)) {
            return true;
        }
        return has_clip(f) && has_clip(t) && *f == *t;
    });
    for (const ClipId id : ids) {
        if (clip_recording(id)) {
            return false; // ADR 0072: a pass into it is armed or recording; it waits
        }
    }

    // A clip and its copy (or print) are related: a use goes across.
    const auto origin_of = [&](ClipId id) {
        if (const ClipsPartClip* t = find_clip(to, id); has_clip(t)) {
            return t->meta.origin;
        }
        if (const ClipsPartClip* f = find_clip(from, id); has_clip(f)) {
            return f->meta.origin;
        }
        return clip_store_.meta(id).origin;
    };
    const auto related = [&](ClipId a, ClipId b) {
        return a != no_clip && b != no_clip && a != b && (origin_of(a) == b || origin_of(b) == a);
    };
    const auto there_after = [&](ClipId id) {
        if (const ClipsPartClip* t = find_clip(to, id); t != nullptr) {
            return t->clip != nullptr;
        }
        return clip_store_.get(id) != nullptr;
    };

    // The tracks to point across (a track that still holds the clip).
    struct Move {
        std::size_t track = 0;
        ClipId was = no_clip;
        ClipId now = no_clip;
    };
    std::vector<Move> moves;
    const std::size_t n = std::min({from.tracks.size(), to.tracks.size(), players_.size()});
    for (std::size_t t = 0; t < n && t <= 0xFF; ++t) {
        const TrackClip held = current_track_clip(t);
        const std::pair<ClipId, ClipId> pairs[] = {{from.tracks[t].playing, to.tracks[t].playing},
                                                   {from.tracks[t].pending, to.tracks[t].pending}};
        for (const auto& [a, b] : pairs) {
            if (!related(a, b) || !there_after(b) || b > 0xFFFFFFu || (held.playing != a && held.pending != a)) {
                continue;
            }
            const bool dup = std::any_of(moves.begin(), moves.end(),
                                         [&](const Move& m) { return m.track == t && m.was == a; });
            if (!dup) {
                moves.push_back({t, a, b});
            }
        }
    }
    // All or nothing: room for every repoint first (one producer, this
    // thread: the room only grows until it pushes).
    if (!moves.empty() && commands_.free_slots() < moves.size()) {
        return false;
    }

    // The clips `to` has: back under their ids, their contents, their meta.
    for (const ClipId id : ids) {
        const ClipsPartClip* t = find_clip(to, id);
        if (!has_clip(t)) {
            continue;
        }
        const std::shared_ptr<const Clip> now = clip_store_.get(id);
        if (now == nullptr) {
            (void)clip_store_.restore(t->clip, t->meta);
            continue;
        }
        if (now != t->clip && !(now->contents() == t->clip->contents())) {
            (void)clip_store_.update(id, t->clip->contents());
        }
        if (!(clip_store_.meta(id) == t->meta)) {
            (void)clip_store_.set_meta(id, t->meta);
        }
    }
    for (const Move& m : moves) {
        (void)repoint(m.track, m.was, m.now);
    }
    // The scene slots: a slot that holds `from`'s clip still takes `to`'s
    // (a copy or a print pointed across; a clip put in or taken out, as FROM
    // SET's copies do, issue #461), when `to`'s clip is there by now.
    std::vector<std::pair<SceneId, std::uint32_t>> slot_list;
    for (const ClipsPart* p : {&from, &to}) {
        for (const ClipsPartSlot& s : p->slots) {
            slot_list.emplace_back(s.scene, s.track);
        }
    }
    std::sort(slot_list.begin(), slot_list.end());
    slot_list.erase(std::unique(slot_list.begin(), slot_list.end()), slot_list.end());
    for (const auto& [scene, track] : slot_list) {
        const ClipsPartSlot* f = find_slot(from, scene, track);
        const ClipsPartSlot* t = find_slot(to, scene, track);
        const ClipId a = f != nullptr ? f->clip : no_clip;
        const ClipId b = t != nullptr ? t->clip : no_clip;
        if (a != b && (b == no_clip || there_after(b))) {
            (void)repoint_slot(scene, track, a, b);
        }
    }
    // PRINT FX (issue #446): a print taken back switches what it printed ON
    // again; one put back switches it OFF.
    for (const ClipId id : ids) {
        const ClipsPartClip* f = find_clip(from, id);
        const ClipsPartClip* t = find_clip(to, id);
        const bool was = has_clip(f);
        const bool will = has_clip(t);
        const ClipMeta& m = was ? f->meta : t->meta;
        if (was == will || m.print_slots == 0) {
            continue;
        }
        for (std::size_t s = 0; s < midi_fx_slot_count; ++s) {
            if ((m.print_slots >> s & 1u) != 0) {
                (void)set_track_midi_fx_on(m.print_track, s, was);
            }
        }
    }
    // The clips `from` has and `to` hasn't: the caller lets them go once
    // nothing uses them.
    for (const ClipId id : ids) {
        if (!has_clip(find_clip(to, id)) && clip_store_.get(id) != nullptr) {
            let_go.push_back(id);
        }
    }
    plan_scene_tempos(); // issue #339: their keys
    return true;
}

Engine::ClipLetGo Engine::let_go_clip(ClipId clip)
{
    prune_repoints();
    if (clip == no_clip || clip_store_.get(clip) == nullptr) {
        return ClipLetGo::gone;
    }
    if (clip_recording(clip) || !clip_scene_slots(clip).empty()) {
        return ClipLetGo::used;
    }
    std::vector<std::size_t> waiting; // tracks only waiting for it, with nothing playing
    for (std::size_t t = 0; t < players_.size(); ++t) {
        for (const RepointSent& r : repoint_controls_[t].in_flight) {
            if (r.from == clip || r.to == clip) {
                return ClipLetGo::used; // the audio thread may still play it
            }
        }
        const TrackClip raw = track_clip(t);
        const TrackClip held = current_track_clip(t);
        if (raw.playing == clip || held.playing == clip) {
            return ClipLetGo::used; // it plays: nothing stops (ADR 0477 item 7)
        }
        if (raw.pending == clip || held.pending == clip) {
            if (held.playing != no_clip) {
                return ClipLetGo::used; // cancelling would stop what plays: it waits its turn
            }
            waiting.push_back(t);
        }
    }
    if (!waiting.empty()) {
        for (const std::size_t t : waiting) {
            (void)launch_stop(t); // nothing plays on it: the launch is cancelled
        }
        return ClipLetGo::cancelled;
    }
    (void)clip_store_.remove(clip);
    clip_history_.forget(clip);
    std::erase(dropping_, clip);
    plan_scene_tempos();
    return ClipLetGo::gone;
}

} // namespace pun::engine
