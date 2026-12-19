// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Lock-free single-producer single-consumer ring buffer (ADR 0003, issue #2).
//
// One thread pushes, one (other) thread pops. Capacity is fixed at
// construction (the only allocation); try_push on a full queue and try_pop on
// an empty one return false at once. Neither ever blocks, allocates, frees or
// throws, so both ends are safe on the audio thread.
//
// T must be trivially copyable (commands, events, raw pointers): copying a
// slot is then a plain memcpy that cannot allocate or throw.
//
// Layout: `capacity + 1` slots, one always left empty to tell full from empty
// without a shared counter. The producer owns write_index_, the consumer owns
// read_index_; each side also keeps a private cached copy of the other
// side's index and re-reads the shared one only when the cache says
// full/empty, which keeps the two cache lines from bouncing on every call.
// Each index (with its cache) sits on its own cache line.
//
// Memory ordering:
//   - Each side loads its own index relaxed (only it writes that index).
//   - try_push writes the slot, then stores write_index_ with release; the
//     consumer loads write_index_ with acquire, so the slot contents are
//     visible before it reads them.
//   - try_pop reads the slot, then stores read_index_ with release; the
//     producer loads read_index_ with acquire, so the consumer's read of a
//     slot happens before the producer overwrites it.

#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>

namespace pun::engine {

// Destructive interference size used for padding. Fixed rather than
// std::hardware_destructive_interference_size, whose value may differ
// between compilers and flags (GCC warns about it in headers); 64 bytes is
// the line size on every x86-64 and current ARM target we care about.
inline constexpr std::size_t cache_line_size = 64;

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324) // structure was padded due to alignment specifier (intended)
#endif

template <typename T>
class SpscQueue {
    static_assert(std::is_trivially_copyable_v<T>, "SpscQueue<T> requires a trivially copyable T");
    static_assert(std::is_default_constructible_v<T>, "SpscQueue<T> requires a default-constructible T");

public:
    // Allocates `capacity` usable slots (at least 1). Call off the audio thread.
    explicit SpscQueue(std::size_t capacity)
        : slot_count_((capacity == 0 ? 1 : capacity) + 1),
          slots_(std::make_unique<T[]>(slot_count_))
    {
        assert(capacity > 0 && "SpscQueue capacity must be at least 1");
    }

    SpscQueue(const SpscQueue&) = delete;
    SpscQueue& operator=(const SpscQueue&) = delete;

    // Number of items the queue holds when full.
    [[nodiscard]] std::size_t capacity() const noexcept { return slot_count_ - 1; }

    // Producer only. Returns false (and leaves the queue unchanged) when full.
    [[nodiscard]] bool try_push(const T& value) noexcept
    {
        const std::size_t write = write_index_.load(std::memory_order_relaxed);
        const std::size_t next = advance(write);
        if (next == cached_read_index_) {
            cached_read_index_ = read_index_.load(std::memory_order_acquire);
            if (next == cached_read_index_) {
                return false;
            }
        }
        slots_[write] = value;
        write_index_.store(next, std::memory_order_release);
        ++pushed_;
        return true;
    }

    // Producer only (issue #459): every item pushed so far, and how many of
    // them the consumer has taken (exact from the producer's side: it only
    // grows). A fence: once taken() reaches pushed() as it was, everything
    // pushed before has been taken.
    [[nodiscard]] std::uint64_t pushed() const noexcept { return pushed_; }
    [[nodiscard]] std::uint64_t taken() noexcept
    {
        const std::size_t read = read_index_.load(std::memory_order_acquire);
        const std::size_t write = write_index_.load(std::memory_order_relaxed);
        const std::size_t used = write >= read ? write - read : write + slot_count_ - read;
        return pushed_ - used;
    }

    // Producer only. True if a try_push right now would succeed. Exact from
    // the producer's point of view: free space only grows until it pushes.
    [[nodiscard]] bool can_push() noexcept
    {
        const std::size_t next = advance(write_index_.load(std::memory_order_relaxed));
        if (next == cached_read_index_) {
            cached_read_index_ = read_index_.load(std::memory_order_acquire);
        }
        return next != cached_read_index_;
    }

    // Producer only (issue #451): how many try_push calls in a row would
    // succeed right now. Exact from the producer's point of view, as
    // can_push: free space only grows until it pushes.
    [[nodiscard]] std::size_t free_slots() noexcept
    {
        cached_read_index_ = read_index_.load(std::memory_order_acquire);
        const std::size_t write = write_index_.load(std::memory_order_relaxed);
        const std::size_t used =
            write >= cached_read_index_ ? write - cached_read_index_ : write + slot_count_ - cached_read_index_;
        return capacity() - used;
    }

    // Consumer only. Returns false (and leaves `out` unchanged) when empty.
    [[nodiscard]] bool try_pop(T& out) noexcept
    {
        const std::size_t read = read_index_.load(std::memory_order_relaxed);
        if (read == cached_write_index_) {
            cached_write_index_ = write_index_.load(std::memory_order_acquire);
            if (read == cached_write_index_) {
                return false;
            }
        }
        out = slots_[read];
        read_index_.store(advance(read), std::memory_order_release);
        return true;
    }

    // Either side; a snapshot that may be stale by the time it returns.
    [[nodiscard]] std::size_t size_approx() const noexcept
    {
        const std::size_t write = write_index_.load(std::memory_order_acquire);
        const std::size_t read = read_index_.load(std::memory_order_acquire);
        return write >= read ? write - read : write + slot_count_ - read;
    }

private:
    [[nodiscard]] std::size_t advance(std::size_t index) const noexcept
    {
        const std::size_t next = index + 1;
        return next == slot_count_ ? 0 : next;
    }

    // Read-only after construction; shared by both sides without contention.
    const std::size_t slot_count_;
    const std::unique_ptr<T[]> slots_;

    // Producer's line.
    alignas(cache_line_size) std::atomic<std::size_t> write_index_{0};
    std::size_t cached_read_index_ = 0;
    std::uint64_t pushed_ = 0; // issue #459

    // Consumer's line. (alignas on the class pads the tail to a full line.)
    alignas(cache_line_size) std::atomic<std::size_t> read_index_{0};
    std::size_t cached_write_index_ = 0;
};

#ifdef _MSC_VER
#pragma warning(pop)
#endif

} // namespace pun::engine
