// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The SONG CHAIN's model (issue #144, ADR 0170): one chain per engine and
// set, an ordered list of up to 256 steps and a LOOP flag. A step names a
// scene (a scene can appear in many steps), a length in bars (0: the
// scene's own) and a repeat (x1..x16); it plays for length x repeat bars.
// Playing it is #145.
//
// The store follows the scene store's design (scene_store.hpp):
//   - control thread: set() / assign() / contents(). Each change publishes
//     a new immutable Chain (the steps and LOOP, with a version) through a
//     SnapshotExchange.
//   - audio thread: acquire() at block start; the Chain it returns is valid
//     for that block. Reading it (at, size, steps_of, index_of) allocates
//     nothing.
//   - housekeeping thread: collect() frees the replaced versions.
//
// Steps have ids of their own (from 1, never reused by the store), so a
// step keeps its identity through moves and edits: the player (#145) follows
// the playing step by id. A set doesn't keep them: opening one numbers its
// steps afresh.
//
// Undo (ChainHistory) is the chain's own: one history for the one chain,
// the last 50 edits, as the scene history is one per scene.

#include <pun/engine/scene_store.hpp>
#include <pun/engine/snapshot_exchange.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <vector>

namespace pun::engine {



using ChainStepId = std::uint32_t;
inline constexpr ChainStepId no_chain_step = 0;

// The most steps a chain holds.
inline constexpr std::size_t chain_steps_max = 256;

struct ChainStep {
    static constexpr std::uint32_t default_length = 0; // the scene's own length
    static constexpr std::uint32_t max_length = 256; // bars of the set's meter (ADR 0323)
    static constexpr std::uint32_t repeat_min = 1;
    static constexpr std::uint32_t repeat_max = 16;

    ChainStepId id = no_chain_step; // the store's (0: give it one)
    SceneId scene = no_scene;
    std::uint32_t length = default_length; // bars; 0: the scene's
    std::uint32_t repeat = 1;

    [[nodiscard]] bool scene_length() const noexcept { return length == default_length; } // the scene's own
    // Scene, length and repeat alike (the id aside).
    [[nodiscard]] bool same_as(const ChainStep& o) const noexcept
    {
        return scene == o.scene && length == o.length && repeat == o.repeat;
    }
    friend bool operator==(const ChainStep&, const ChainStep&) = default;
};

struct ChainContents {
    std::vector<ChainStep> steps; // in playing order
    bool loop = false;            // after the last step: back to step 1 (else STOP)

    // Steps (ids aside) and LOOP alike.
    [[nodiscard]] bool same_as(const ChainContents& o) const noexcept;
    friend bool operator==(const ChainContents&, const ChainContents&) = default;
};

// Normalisation: a repeat is clamped to 1..16, a length to 0..256 (0 stays
// the default); a step naming no scene (0) is dropped; past 256 steps the
// rest are dropped.
[[nodiscard]] ChainStep normalize(ChainStep step) noexcept;
[[nodiscard]] ChainContents normalize(ChainContents contents);

// One immutable version of the chain. Built on the control thread; the
// audio thread reads it through acquire().
class Chain {
public:
    Chain(std::uint64_t version, ChainContents contents);

    Chain(const Chain&) = delete;
    Chain& operator=(const Chain&) = delete;

    // 0 for the empty chain before any change, +1 for every change.
    [[nodiscard]] std::uint64_t version() const noexcept { return version_; }
    [[nodiscard]] bool loop() const noexcept { return contents_.loop; }
    [[nodiscard]] std::size_t size() const noexcept { return contents_.steps.size(); }
    // The step at `index` (nullptr past the end). No allocation.
    [[nodiscard]] const ChainStep* at(std::size_t index) const noexcept
    {
        return index < contents_.steps.size() ? &contents_.steps[index] : nullptr;
    }
    [[nodiscard]] std::span<const ChainStep> steps() const noexcept { return contents_.steps; }
    [[nodiscard]] const ChainContents& contents() const noexcept { return contents_; }
    // How many steps name `scene` (IN CHAIN xN). No allocation.
    [[nodiscard]] std::size_t steps_of(SceneId scene) const noexcept;
    // The step's position (no_index if none). No allocation.
    [[nodiscard]] std::size_t index_of(ChainStepId id) const noexcept;

private:
    std::uint64_t version_;
    ChainContents contents_;
};

// How many steps of `steps` name `scene`.
[[nodiscard]] std::size_t chain_steps_of(std::span<const ChainStep> steps, SceneId scene) noexcept;

// A step's length in bars (one pass, before its repeat): its own, or the
// scene's in whole bars of `beats_per_bar` (scene_bars: for AUTO, the
// longest clip in its slots that `clips` holds, 1 if none; a part bar
// rounded up, ADR 0323). 0 if the step takes the scene's length and `scenes`
// doesn't hold that scene. Audio-thread safe (no allocation); `scenes` and
// `clips` may be nullptr.
[[nodiscard]] std::uint32_t chain_step_bars(const ChainStep& step, const SceneSet* scenes, std::uint32_t beats_per_bar,
                                            const ClipSet* clips) noexcept;

class ChainStore {
public:
    // `retire_capacity`: as SnapshotExchange.
    explicit ChainStore(std::size_t retire_capacity = 64);

    ChainStore(const ChainStore&) = delete;
    ChainStore& operator=(const ChainStore&) = delete;

    // --- control thread ---

    // The chain becomes `contents` (normalised; a step with id 0 gets a new
    // id). True, with a new version published, if anything changed (ids
    // included); false for the same contents (nothing published or
    // counted).
    bool set(ChainContents contents);
    // SETS (ADR 0166, 0170). Opening a set: the chain becomes `contents`,
    // its steps numbered afresh (their ids ignored). If the steps (ids
    // aside) and LOOP are what the store holds already, nothing changes:
    // false.
    bool assign(ChainContents contents);

    [[nodiscard]] const ChainContents& contents() const noexcept { return contents_; }
    [[nodiscard]] std::uint64_t version() const noexcept { return version_; }
    [[nodiscard]] std::size_t size() const noexcept { return contents_.steps.size(); }
    [[nodiscard]] std::size_t steps_of(SceneId scene) const noexcept
    {
        return chain_steps_of(contents_.steps, scene);
    }
    // Any thread: counts every change (as SceneStore::changes; the engine's
    // set revision adds it).
    [[nodiscard]] std::uint64_t changes() const noexcept { return changes_.load(std::memory_order_acquire); }

    // --- audio thread ---

    // At block start: the version to use for this block (nullptr before the
    // first change: an empty chain).
    [[nodiscard]] const Chain* acquire() noexcept { return exchange_.acquire(); }

    // --- housekeeping thread ---

    std::size_t collect() { return exchange_.collect(); }

private:
    void publish();

    ChainContents contents_;
    std::uint64_t version_ = 0;
    ChainStepId next_id_ = 1;
    std::atomic<std::uint64_t> changes_{0};
    SnapshotExchange<Chain> exchange_;
};

// Undo / redo of chain edits: the last 50, for the session only. Control
// thread. A step holds the chain before the edit and the one it made;
// undo puts `before` back (the engine drops the steps whose scene has gone
// since), redo `after`. A new edit clears the redo list; past the depth the
// oldest step is dropped. A drag (extend) folds into the last step while
// that step made the current chain and nothing was undone since.
struct ChainHistoryStep {
    ChainContents before;
    ChainContents after;
};

class ChainHistory {
public:
    static constexpr std::size_t default_depth = 50;

    explicit ChainHistory(std::size_t depth = default_depth) : depth_(depth < 1 ? 1 : depth) {}

    void push(ChainContents before, ChainContents after);
    void extend(ChainContents before, ChainContents after);
    std::optional<ChainHistoryStep> take_undo();
    std::optional<ChainHistoryStep> take_redo();
    [[nodiscard]] std::size_t undo_count() const noexcept { return undo_.size(); }
    [[nodiscard]] std::size_t redo_count() const noexcept { return redo_.size(); }
    void clear() noexcept
    {
        undo_.clear();
        redo_.clear();
    }
    [[nodiscard]] std::size_t depth() const noexcept { return depth_; }

private:
    std::deque<ChainHistoryStep> undo_; // oldest first
    std::vector<ChainHistoryStep> redo_; // the next redo last
    std::size_t depth_;
};

// The result of a chain edit, undo or redo (Engine::append_chain_step ...).
enum class ChainEditStatus : std::uint8_t {
    done,      // a new version published, one undo step
    unchanged, // the edit changes nothing: no version, no undo step
    no_such_scene, // the step would name a scene that doesn't exist: refused
    no_step,   // no step at that index
    full,      // the chain holds 256 steps already
    nothing,   // undo / redo: no step to take
};

struct ChainEditResult {
    ChainEditStatus status = ChainEditStatus::no_step;
    std::size_t index = no_index; // the step made, moved or edited (no_index: none)
    std::uint64_t version = 0;                        // the chain's version now

    [[nodiscard]] explicit operator bool() const noexcept { return status == ChainEditStatus::done; }
};

} // namespace pun::engine
