// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Atomic snapshot swap with deferred freeing (ADR 0003, issue #2).
//
// Three roles, one thread each:
//   - writer (UI/control thread): builds a new immutable snapshot and
//     publish()es it. May allocate and lock.
//   - reader (audio thread): calls acquire() at the start of every block and
//     uses the returned snapshot for the whole block. Never blocks,
//     allocates or frees.
//   - collector (housekeeping thread): calls collect() periodically; it is
//     the only place snapshots are deleted while the exchange is running.
//
// How a snapshot moves:
//   publish(p):  pending_.exchange(p). If that returned an older pending
//                snapshot, the reader never took it; it goes to the writer's
//                graveyard (a Mutex-guarded vector; both the writer and the
//                collector may lock) and is freed by the next collect().
//   acquire():   if pending_ is set and the retire queue has room, push the
//                current snapshot onto the retire queue (SPSC, reader ->
//                collector) and take pending_ with exchange(nullptr). If the
//                retire queue is full, keep the current snapshot and try
//                again next block: the reader never frees and never waits.
//   collect():   pops the retire queue and empties the graveyard, deleting
//                every snapshot it finds.
//
// Ownership is exclusive at every step: whoever exchanges a pointer out of
// pending_ owns it, so no snapshot is ever visible to two owners.
//
// Memory ordering:
//   - publish() exchanges with release: the snapshot's construction (by the
//     writer) happens before any reader that obtains the pointer reads it.
//     It needs no acquire: the only value it can get back is one the writer
//     itself stored (the reader only ever stores nullptr).
//   - acquire() first loads pending_ relaxed as a cheap "anything new?"
//     test, then exchanges with acquire, pairing with publish()'s release.
//     Once the reader sees non-null it stays non-null until the reader
//     exchanges it, because only the reader stores nullptr.
//   - The retire queue's release/acquire (see spsc_queue.hpp) orders the
//     reader's last use of a snapshot before collect() deletes it.
//
// The pointer returned by acquire() / current() stays valid until the next
// acquire() on the reader thread. Destroy the exchange only after the reader
// and collector have stopped; the destructor frees whatever is left.

#include <pun/engine/mutex.hpp>
#include <pun/engine/spsc_queue.hpp>

#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace pun::engine {

template <typename T>
class SnapshotExchange {
public:
    // `retire_capacity`: how many replaced snapshots may wait for the
    // collector before the reader starts deferring swaps.
    explicit SnapshotExchange(std::size_t retire_capacity = 64) : retired_(retire_capacity) {}

    SnapshotExchange(const SnapshotExchange&) = delete;
    SnapshotExchange& operator=(const SnapshotExchange&) = delete;

    ~SnapshotExchange()
    {
        delete current_;
        delete pending_.load(std::memory_order_acquire);
        collect();
    }

    // Writer thread only. Ignores nullptr.
    void publish(std::unique_ptr<const T> snapshot)
    {
        if (!snapshot) {
            return;
        }
        std::unique_ptr<const T> superseded(pending_.exchange(snapshot.release(), std::memory_order_release));
        if (superseded) {
            std::lock_guard lock(graveyard_mutex_);
            graveyard_.push_back(superseded.get()); // if this throws, the writer frees it
            superseded.release();
        }
    }

    // Reader (audio) thread only, at block start. Returns the snapshot to use
    // for this block (nullptr until the first publish has been picked up).
    [[nodiscard]] const T* acquire() noexcept
    {
        if (pending_.load(std::memory_order_relaxed) == nullptr) {
            return current_;
        }
        if (current_ != nullptr && !retired_.try_push(current_)) {
            return current_; // collector is behind: swap next block
        }
        current_ = pending_.exchange(nullptr, std::memory_order_acquire);
        return current_;
    }

    // Reader thread only. Like acquire(), but the snapshot it replaces is
    // not retired: it is handed to the caller through `replaced` (nullptr if
    // nothing was replaced), who keeps using it as long as it needs to and
    // then passes it to retire(). The caller must have room to hold it
    // before calling. For readers whose work outlives a block (voices that
    // keep playing a sample from the snapshot they started under).
    [[nodiscard]] const T* acquire_keeping_replaced(const T*& replaced) noexcept
    {
        replaced = nullptr;
        if (pending_.load(std::memory_order_relaxed) == nullptr) {
            return current_;
        }
        replaced = current_;
        current_ = pending_.exchange(nullptr, std::memory_order_acquire);
        return current_;
    }

    // Reader thread only. Hands a snapshot obtained through
    // acquire_keeping_replaced() to the collector. False if the retire queue
    // is full: the caller keeps it and tries again later (never waits).
    [[nodiscard]] bool retire(const T* snapshot) noexcept { return retired_.try_push(snapshot); }

    // Reader thread only: the snapshot the last acquire() returned.
    [[nodiscard]] const T* current() const noexcept { return current_; }

    // Collector (housekeeping) thread only. Frees every replaced snapshot
    // handed over so far; returns how many it freed.
    std::size_t collect()
    {
        std::size_t freed = 0;
        const T* retired = nullptr;
        while (retired_.try_pop(retired)) {
            delete retired;
            ++freed;
        }
        std::vector<const T*> graveyard;
        {
            std::lock_guard lock(graveyard_mutex_);
            graveyard.swap(graveyard_);
        }
        for (const T* superseded : graveyard) {
            delete superseded;
            ++freed;
        }
        return freed;
    }

private:
    std::atomic<const T*> pending_{nullptr}; // writer -> reader handoff
    const T* current_ = nullptr;             // owned by the reader thread
    SpscQueue<const T*> retired_;            // reader -> collector
    Mutex graveyard_mutex_;                  // writer <-> collector, never the reader
    std::vector<const T*> graveyard_;
};

} // namespace pun::engine
