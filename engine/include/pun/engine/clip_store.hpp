// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The clip store (issue #31, ADR 0043): every clip of the project, by id.
//
// Three roles, as SnapshotExchange (ADR 0003, 0015):
//   - control thread: create(), update(), remove(), get(). Each change
//     builds a new immutable Clip version (an edit never changes a published
//     clip) and publishes a new ClipSet snapshot: the ids and the current
//     version of every clip. Clips are shared between snapshots
//     (std::shared_ptr, structural sharing): a snapshot copies pointers,
//     never notes.
//   - audio thread: acquire() at block start; the ClipSet it returns is
//     valid for that block. It looks clips up by id (a binary search, no
//     allocation, no reference count touched).
//   - housekeeping thread: collect() frees the snapshots the audio thread
//     has replaced, and with them every clip version no other snapshot (or
//     the control side) still holds. Old versions are therefore freed there,
//     never on the audio thread.
//
// The audio thread must not keep a Clip pointer past the block it acquired
// it in: playback keeps the clip's id and its position in ticks and looks
// the clip up again each block, so an edit takes effect at a block boundary
// and a version is never read after it may have been freed.

#include <pun/engine/clip.hpp>
#include <pun/engine/snapshot_exchange.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace pun::engine {

// Copy names (ADR 0362, issue #326). A copy's name is at most this many
// bytes: a longer base is cut so the number stays visible (as track names,
// ui::tracks::name_max). Names the user gives or a set holds aren't cut.
inline constexpr std::size_t clip_copy_name_max = 16;
// The name copies of `name` are numbered after: `name` without a trailing
// " <number>" (BASS_DROP 2 -> BASS_DROP; CLIP_012 and "7" stay as they are).
[[nodiscard]] std::string copy_name_base(const std::string& name);
// "<base> <number>", the base cut (never inside a UTF-8 character, no
// trailing space) to fit clip_copy_name_max.
[[nodiscard]] std::string copy_name(const std::string& base, std::size_t number);

// What the store keeps beside a clip's contents (not in the snapshot: the
// audio thread never needs it).
struct ClipMeta {
    bool linked = false;     // LINKED (issue #39)
    std::string copy_base;   // a copy: the name its copies are named after (ADR 0362)
    // Issue #459 (set-wide UNDO): a copy's original (duplicate()), so an undo
    // can point a use back to it.
    ClipId origin = no_clip;
    // PRINT FX (issue #446, #459): the MIDI FX slots of `print_track` a print
    // printed (0: not a print), switched back ON when it is undone.
    std::uint32_t print_slots = 0;
    std::uint32_t print_track = 0;

    friend bool operator==(const ClipMeta&, const ClipMeta&) = default;
};

// What the audio thread sees: the current version of every clip, sorted by
// id. Immutable.
class ClipSet {
public:
    explicit ClipSet(std::vector<std::shared_ptr<const Clip>> clips) noexcept : clips_(std::move(clips)) {}

    ClipSet(const ClipSet&) = delete;
    ClipSet& operator=(const ClipSet&) = delete;

    // nullptr if there is no clip with this id. No allocation.
    [[nodiscard]] const Clip* find(ClipId id) const noexcept;
    [[nodiscard]] std::size_t size() const noexcept { return clips_.size(); }

private:
    std::vector<std::shared_ptr<const Clip>> clips_; // sorted by id
};

class ClipStore {
public:
    // `retire_capacity`: as SnapshotExchange.
    explicit ClipStore(std::size_t retire_capacity = 64);

    ClipStore(const ClipStore&) = delete;
    ClipStore& operator=(const ClipStore&) = delete;

    // --- control thread ---

    // A new clip, version 1. An empty name becomes "CLIP_<id>" (CLIP_001).
    ClipId create(ClipContents contents = {});

    // Replaces the clip's contents with a new version (version + 1). False if
    // there is no such clip.
    bool update(ClipId id, ClipContents contents);

    // False if there is no such clip.
    bool remove(ClipId id);

    // The current version (nullptr if none). Holding it keeps that version
    // alive, on the control side.
    [[nodiscard]] std::shared_ptr<const Clip> get(ClipId id) const;
    [[nodiscard]] std::size_t size() const noexcept { return clips_.size(); }

    // Shared clips (issue #39, ADR 0056). A copy of `of` for one use: a new
    // clip (version 1) with `contents`. Unless `contents` renames it, it is
    // named copy_name(base, n) with the first free n from 2 (ADR 0362,
    // issue #326): BASS_DROP -> BASS_DROP 2, BASS_DROP 3; a copy of
    // BASS_DROP 2 -> BASS_DROP 3 (the base is the one the original was
    // copied from, else copy_name_base of its name). Every copy the engine
    // makes goes through here (copy on edit from a track or a scene slot,
    // DUPLICATE track).
    // A copy is never LINKED. no_clip if there is no `of`.
    ClipId duplicate(ClipId of, ClipContents contents);
    // LINKED (issue #39): edits change every use of the clip, never copy.
    // Not part of the contents (not undone with them; not in the snapshot:
    // the audio thread never needs it). False if there is no such clip.
    bool set_linked(ClipId id, bool linked);
    [[nodiscard]] bool linked(ClipId id) const;
    // Issue #459 (set-wide UNDO). The clip's meta (a default one for a clip
    // with nothing set, or no such clip); set_meta replaces it (false: no
    // such clip; LINKED switched counts as a change).
    [[nodiscard]] ClipMeta meta(ClipId id) const;
    bool set_meta(ClipId id, const ClipMeta& meta);
    // PRINT FX: what `id` printed (ClipMeta::print_slots).
    bool set_print(ClipId id, std::uint32_t track, std::uint32_t slots);
    // A clip taken out brought back under its id: `clip` itself (that
    // version) and its meta, in one publish. False (nothing changed) for a
    // null clip, id 0, or an id the store holds.
    bool restore(std::shared_ptr<const Clip> clip, const ClipMeta& meta);

    // SETS (issue #138, ADR 0166). Every clip's id, ascending.
    [[nodiscard]] std::vector<ClipId> ids() const;
    // Opening a set: the store holds exactly `clips` (id and contents), in
    // one publish. A clip already holding the same contents keeps its
    // version; one with other contents gets a new version, a new id version
    // 1 (an empty name named as create() names it). Clips not listed are
    // removed. Ids must be non-zero; a repeated id is skipped. New clips go
    // on from past the highest id. True if anything changed.
    bool assign(const std::vector<std::pair<ClipId, ClipContents>>& clips);
    // Any thread: counts every change to what the store holds (a clip made
    // or removed, its contents changed, LINKED switched). A new version with
    // the same contents, or LINKED set to what it is, doesn't count. The
    // engine's set revision adds it (Engine::set_revision).
    [[nodiscard]] std::uint64_t changes() const noexcept { return changes_.load(std::memory_order_acquire); }

    // --- audio thread ---

    // At block start: the snapshot to use for this block (nullptr before the
    // first change).
    [[nodiscard]] const ClipSet* acquire() noexcept { return exchange_.acquire(); }

    // --- housekeeping thread ---

    // Frees replaced snapshots (and the clip versions only they held).
    // Returns how many snapshots it freed.
    std::size_t collect() { return exchange_.collect(); }

private:
    void publish();
    void changed() noexcept { changes_.fetch_add(1, std::memory_order_acq_rel); }

    std::map<ClipId, std::shared_ptr<const Clip>> clips_;
    std::map<ClipId, ClipMeta> meta_; // only clips with something set
    ClipId next_id_ = 1;
    std::atomic<std::uint64_t> changes_{0};
    SnapshotExchange<ClipSet> exchange_;
};

} // namespace pun::engine
