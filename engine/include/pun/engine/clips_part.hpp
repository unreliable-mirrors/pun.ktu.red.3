// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The clips part of a set-wide UNDO step (issue #459, ADR 0477): a memento
// of the clip store, made of pointers. A clip is its current version (an
// immutable shared_ptr<const Clip>, so a step costs pointers, never notes)
// and its meta (LINKED, a copy's original, what a print printed); a scene
// slot is the clip it points at; a track is the clip it plays or waits to
// play (Engine::current_track_clip, with the repoints in flight).
//
// Engine::capture_clips takes every clip and slot; keep_changes then keeps
// only what a step changed, on both sides, aligned (a clip on one side only
// has a null entry on the other: it didn't exist). Engine::restore_clips
// puts one side back, only what differs between the two (see there).
//
// Equality is the clips' and the slots': the tracks are launch state, not
// set state (a launch landing while a step is made changes nothing it
// holds); restore uses them only to point a use back to the original after
// copy-on-edit (ADR 0075) or a print.
//
// Control thread only.

#include <pun/engine/clip.hpp>
#include <pun/engine/clip_store.hpp>
#include <pun/engine/scene.hpp>

#include <cstdint>
#include <memory>
#include <vector>

namespace pun::engine {

struct ClipsPartClip {
    ClipId id = no_clip;
    std::shared_ptr<const Clip> clip; // nullptr: no such clip
    ClipMeta meta;

    friend bool operator==(const ClipsPartClip& a, const ClipsPartClip& b) noexcept
    {
        return a.id == b.id && a.clip == b.clip && (a.clip == nullptr || a.meta == b.meta);
    }
};

struct ClipsPartSlot {
    SceneId scene = no_scene;
    std::uint32_t track = 0;
    ClipId clip = no_clip; // no_clip: empty

    friend bool operator==(const ClipsPartSlot&, const ClipsPartSlot&) = default;
};

struct ClipsPartTrack {
    ClipId playing = no_clip;
    ClipId pending = no_clip;

    friend bool operator==(const ClipsPartTrack&, const ClipsPartTrack&) = default;
};

struct ClipsPart {
    std::vector<ClipsPartClip> clips;   // by id
    std::vector<ClipsPartSlot> slots;   // by scene, then track (capture: the slots holding a clip)
    std::vector<ClipsPartTrack> tracks; // by track

    friend bool operator==(const ClipsPart& a, const ClipsPart& b) noexcept
    {
        return a.clips == b.clips && a.slots == b.slots;
    }
};

// Keeps in `before` and `after` only the clips and slots that differ between
// them, on both sides (a clip missing on one side: a null entry there; a
// slot: an empty one). The tracks stay whole.
void keep_changes(ClipsPart& before, ClipsPart& after);

// Folds a later step's change (`before` -> `after`, kept to their changes)
// into an earlier one (`into_before` -> `into_after`): the later's after
// wins; a clip or slot new to the earlier brings its before. Then
// keep_changes (a drag back where it started leaves nothing).
void fold_changes(ClipsPart& into_before, ClipsPart& into_after, const ClipsPart& before, const ClipsPart& after);

} // namespace pun::engine
