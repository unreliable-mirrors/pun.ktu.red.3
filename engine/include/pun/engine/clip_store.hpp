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

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace pun::engine {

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

    std::map<ClipId, std::shared_ptr<const Clip>> clips_;
    ClipId next_id_ = 1;
    SnapshotExchange<ClipSet> exchange_;
};

} // namespace pun::engine
