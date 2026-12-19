// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The scene store (issue #58, ADR 0074): every scene of the project, in
// order, by id. A copy of the clip store's design (clip_store.hpp, ADR 0062):
//   - control thread: create(), update(), remove(), duplicate(), move(),
//     restore(), get(). Each change builds a new immutable Scene version (or
//     only a new order) and publishes a new SceneSet snapshot: the order and
//     the current version of every scene. Scenes are shared between
//     snapshots (std::shared_ptr): a snapshot copies pointers.
//   - audio thread: acquire() at block start; the SceneSet it returns is
//     valid for that block. It looks scenes up by id (a binary search) or by
//     position (NEXT), with no allocation and no reference count touched.
//   - housekeeping thread: collect() frees the snapshots the audio thread
//     has replaced, and every scene version only they held.
//
// The audio thread must not keep a Scene pointer past the block it acquired
// it in: it keeps the scene's id and looks it up again each block.
//
// Ids start at 1 and are never reused (a removed scene's id stays free, so
// an undone delete can bring the scene back under it). An empty name
// becomes "SCENE_<id>" (SCENE_001).

#include <pun/engine/clip_store.hpp>
#include <pun/engine/scene.hpp>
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

inline constexpr std::size_t no_index = static_cast<std::size_t>(-1);

// What the audio thread sees: every scene in order, and an index by id.
// Immutable.
class SceneSet {
public:
    // `generation`: the store's publish count when it was made (issue #59).
    explicit SceneSet(std::vector<std::shared_ptr<const Scene>> ordered, std::uint32_t generation = 0);

    SceneSet(const SceneSet&) = delete;
    SceneSet& operator=(const SceneSet&) = delete;

    [[nodiscard]] std::size_t size() const noexcept { return ordered_.size(); }
    // The scene at `index` in the order (nullptr past the end). No allocation.
    [[nodiscard]] const Scene* at(std::size_t index) const noexcept
    {
        return index < ordered_.size() ? ordered_[index].get() : nullptr;
    }
    // nullptr if there is no scene with this id. No allocation.
    [[nodiscard]] const Scene* find(SceneId id) const noexcept;
    // Its position in the order (no_index if none). No allocation.
    [[nodiscard]] std::size_t index_of(SceneId id) const noexcept;
    // The store's publish count when this snapshot was made: a scene launch
    // sent after publish N finds its scene in any snapshot of generation >= N
    // unless it was deleted since (issue #59).
    [[nodiscard]] std::uint32_t generation() const noexcept { return generation_; }

private:
    std::vector<std::shared_ptr<const Scene>> ordered_;
    std::vector<std::pair<SceneId, std::uint32_t>> by_id_; // sorted by id: (id, index)
    std::uint32_t generation_ = 0;
};

// The scene's length in beats (ADR 0074, 0323): its own, or for AUTO the
// longest clip in its slots that `clips` holds, in beats (a bar of 4/4 if
// none). Audio-thread safe (no allocation); `clips` may be nullptr.
[[nodiscard]] std::uint32_t scene_beats(const SceneContents& scene, const ClipSet* clips) noexcept;
// The same in whole bars of a meter of `beats_per_bar` beats (0: 4), a part
// bar rounded up (an AUTO scene with no clips: 1): what the scene counts as
// it plays, and a SONG CHAIN step of the scene's own length (ADR 0323: chain
// steps are bars of the meter).
[[nodiscard]] std::uint32_t scene_bars(const SceneContents& scene, const ClipSet* clips,
                                       std::uint32_t beats_per_bar) noexcept;

// Issue #460 (ADR 0477): every scene, in order, as the set's UNDO holds them
// (Engine::capture_scenes / restore_scenes): the immutable versions, so a
// step holds pointers only. Equal when they hold the same scenes (ids) in
// the same order with the same contents (a new version of the same contents
// is the same).
struct ScenesPart {
    std::vector<std::shared_ptr<const Scene>> scenes; // in order, never null
    // The scene with this id (nullptr if none).
    [[nodiscard]] const std::shared_ptr<const Scene>* find(SceneId id) const noexcept;
    friend bool operator==(const ScenesPart& a, const ScenesPart& b) noexcept;
};

class SceneStore {
public:
    // `retire_capacity`: as SnapshotExchange.
    explicit SceneStore(std::size_t retire_capacity = 64);

    SceneStore(const SceneStore&) = delete;
    SceneStore& operator=(const SceneStore&) = delete;

    // --- control thread ---

    // A new scene, version 1, at position `at` in the order (past the end:
    // last). An empty name becomes "SCENE_<id>".
    SceneId create(SceneContents contents = {}, std::size_t at = no_index);
    // Replaces the scene's contents with a new version (version + 1). False
    // if there is no such scene.
    bool update(SceneId id, SceneContents contents);
    // False if there is no such scene.
    bool remove(SceneId id);
    // A copy of `of` (new id, version 1, the same contents) right after it.
    // Named after it plus the first free letter B..Z (SCENE_002 ->
    // SCENE_002B; a copy of SCENE_002B -> SCENE_002C; past Z, +26 ...).
    // no_scene if there is no `of`.
    SceneId duplicate(SceneId of);
    // Moves the scene to position `to` in the order (past the end: last).
    // False if there is no such scene.
    bool move(SceneId id, std::size_t to);
    // Puts back a scene removed earlier, the same version under its own id,
    // at position `at` (an undone delete). False if the id is in use or
    // `scene` is null.
    bool restore(std::shared_ptr<const Scene> scene, std::size_t at);

    // The current version (nullptr if none).
    [[nodiscard]] std::shared_ptr<const Scene> get(SceneId id) const;
    [[nodiscard]] std::size_t size() const noexcept { return order_.size(); }
    // The ids in order.
    [[nodiscard]] const std::vector<SceneId>& order() const noexcept { return order_; }
    // The scene's position (no_index if none).
    [[nodiscard]] std::size_t index_of(SceneId id) const noexcept;
    // How many snapshots were published (SceneSet::generation of the latest).
    [[nodiscard]] std::uint32_t generation() const noexcept { return generation_; }

    // SETS (issue #138, ADR 0166). Opening a set: the store holds exactly
    // `scenes` (id and contents), in this order, in one publish. A scene
    // already holding the same contents keeps its version; one with other
    // contents gets a new version, a new id version 1 (an empty name named
    // as create() names it). Scenes not listed are removed. Ids must be
    // non-zero; a repeated id is skipped. True if anything changed.
    bool assign(const std::vector<std::pair<SceneId, SceneContents>>& scenes);
    // Any thread: counts every change to what the store holds (a scene made,
    // removed, moved or its contents changed). A new version with the same
    // contents, or a move to where it is, doesn't count. The engine's set
    // revision adds it (Engine::set_revision).
    [[nodiscard]] std::uint64_t changes() const noexcept { return changes_.load(std::memory_order_acquire); }

    // --- audio thread ---

    // At block start: the snapshot to use for this block (nullptr before the
    // first change).
    [[nodiscard]] const SceneSet* acquire() noexcept { return exchange_.acquire(); }

    // --- housekeeping thread ---

    // Frees replaced snapshots (and the scene versions only they held).
    std::size_t collect() { return exchange_.collect(); }

private:
    void publish();
    void insert(SceneId id, std::size_t at);
    void changed() noexcept { changes_.fetch_add(1, std::memory_order_acq_rel); }

    std::map<SceneId, std::shared_ptr<const Scene>> scenes_;
    std::map<SceneId, std::string> copy_base_; // a copy: the name its copies are named after
    std::vector<SceneId> order_;
    SceneId next_id_ = 1;
    std::uint32_t generation_ = 0;
    std::atomic<std::uint64_t> changes_{0};
    SnapshotExchange<SceneSet> exchange_;
};

} // namespace pun::engine
