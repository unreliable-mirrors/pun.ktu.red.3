// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Shared multi-threaded stress drivers for the SPSC queue and the snapshot
// exchange. The fast suite runs them briefly, the slow suite for long.

#include <pun/engine/audio_thread_guard.hpp>
#include <pun/engine/command.hpp>
#include <pun/engine/housekeeping_thread.hpp>
#include <pun/engine/snapshot_exchange.hpp>
#include <pun/engine/spsc_queue.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <thread>

namespace pun::test {

// Counts guard violations without allocating (the handler runs on the
// marked thread; read the counts after joining it).
struct ViolationLog {
    int allocations = 0;
    int deallocations = 0;
    int locks = 0;

    [[nodiscard]] int total() const noexcept { return allocations + deallocations + locks; }

    static void record(void* context, engine::Violation violation) noexcept
    {
        auto& log = *static_cast<ViolationLog*>(context);
        switch (violation) {
        case engine::Violation::allocation: ++log.allocations; break;
        case engine::Violation::deallocation: ++log.deallocations; break;
        case engine::Violation::lock: ++log.locks; break;
        }
    }
};

struct QueueStressResult {
    std::uint64_t received = 0;
    std::uint64_t mismatches = 0; // lost, duplicated, reordered or corrupted items
    int consumer_violations = 0;
    double seconds = 0.0;

    [[nodiscard]] double items_per_second() const noexcept
    {
        return seconds > 0.0 ? static_cast<double>(received) / seconds : 0.0;
    }
};

// One producer pushes sequence numbers 0..count-1 encoded as commands, one
// consumer (marked as the audio thread) pops and checks each against the
// next expected one. Any loss, duplication or reordering shows up as a
// mismatch because every item carries its own sequence number.
inline QueueStressResult run_command_queue_stress(std::size_t capacity, std::uint64_t count)
{
    using engine::Command;
    engine::CommandQueue queue(capacity);
    QueueStressResult result;
    ViolationLog log;
    std::atomic<bool> go{false};

    auto encode = [](std::uint64_t i) {
        return Command::make_note_on(static_cast<std::uint8_t>(i % 128), static_cast<float>(i % 1000),
                                     static_cast<std::uint32_t>(i));
    };

    std::thread consumer([&] {
        engine::AudioThreadGuard guard(&ViolationLog::record, &log);
        while (!go.load(std::memory_order_acquire)) {
        }
        engine::AudioThreadScope scope(guard);
        std::uint64_t expected = 0;
        Command c{};
        while (expected < count) {
            if (!queue.try_pop(c)) {
                std::this_thread::yield();
                continue;
            }
            const Command want = encode(expected);
            if (c.type != want.type || c.sample_offset != want.sample_offset ||
                c.payload.note_on.note != want.payload.note_on.note ||
                c.payload.note_on.velocity != want.payload.note_on.velocity) {
                ++result.mismatches;
                // Resynchronise on the received sequence number so one bad
                // item counts once, not for the rest of the run.
                expected = c.sample_offset;
            }
            ++expected;
            ++result.received;
        }
        // Anything still in the queue is a duplicate or extra item.
        while (queue.try_pop(c)) {
            ++result.mismatches;
        }
    });

    const auto start = std::chrono::steady_clock::now();
    go.store(true, std::memory_order_release);
    for (std::uint64_t i = 0; i < count; ++i) {
        const Command c = encode(i);
        while (!queue.try_push(c)) {
            std::this_thread::yield();
        }
    }
    consumer.join();
    result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    result.consumer_violations = log.total();
    return result;
}

// Snapshot stress --------------------------------------------------------

enum class ThreadRole { other, writer, reader, housekeeping };

// Test-only per-thread tag so a snapshot's destructor knows which thread
// freed it.
inline thread_local ThreadRole tl_thread_role = ThreadRole::other;

struct SnapshotCounters {
    std::atomic<int> created{0};
    std::atomic<int> freed_on_housekeeping{0};
    std::atomic<int> freed_on_reader{0};
    std::atomic<int> freed_on_writer{0};
    std::atomic<int> freed_elsewhere{0};

    [[nodiscard]] int freed() const noexcept
    {
        return freed_on_housekeeping + freed_on_reader + freed_on_writer + freed_elsewhere;
    }
};

struct TestSnapshot {
    static constexpr std::uint32_t alive = 0x5AFE5AFEu;
    static constexpr std::uint32_t dead = 0xDEADDEADu;

    TestSnapshot(SnapshotCounters& c, std::uint64_t snapshot_id) : counters(&c), id(snapshot_id)
    {
        for (std::size_t i = 0; i < values.size(); ++i) {
            values[i] = id * 1000003u + i;
        }
        magic = alive;
        counters->created.fetch_add(1, std::memory_order_relaxed);
    }

    ~TestSnapshot()
    {
        magic = dead;
        switch (tl_thread_role) {
        case ThreadRole::housekeeping: counters->freed_on_housekeeping.fetch_add(1); break;
        case ThreadRole::reader: counters->freed_on_reader.fetch_add(1); break;
        case ThreadRole::writer: counters->freed_on_writer.fetch_add(1); break;
        case ThreadRole::other: counters->freed_elsewhere.fetch_add(1); break;
        }
    }

    TestSnapshot(const TestSnapshot&) = delete;
    TestSnapshot& operator=(const TestSnapshot&) = delete;

    // False for a half-built or freed snapshot (MSVC's debug heap also
    // overwrites freed blocks, and ASan traps the read outright).
    [[nodiscard]] bool intact() const noexcept
    {
        if (magic != alive) {
            return false;
        }
        for (std::size_t i = 0; i < values.size(); ++i) {
            if (values[i] != id * 1000003u + i) {
                return false;
            }
        }
        return true;
    }

    SnapshotCounters* counters;
    std::uint64_t id;
    std::array<std::uint64_t, 32> values{};
    std::uint32_t magic = 0;
};

struct SnapshotStressResult {
    int published = 0;
    std::uint64_t acquires = 0;
    std::uint64_t swaps_seen = 0;
    std::uint64_t broken = 0;      // half-built or freed snapshot observed
    std::uint64_t regressions = 0; // id went backwards
    int reader_violations = 0;
    int created = 0;
    int freed_on_housekeeping = 0;
    int freed_on_reader = 0;
    int freed_on_writer = 0;
    int freed_at_teardown = 0;
    double seconds = 0.0;
};

// A writer publishes snapshots 1..count as fast as it can; a reader (marked
// as the audio thread) acquires in a loop until it has seen the last one; a
// housekeeping thread collects every millisecond. A small retire queue
// makes the reader hit the "collector is behind" path too.
inline SnapshotStressResult run_snapshot_stress(int count, std::size_t retire_capacity)
{
    SnapshotStressResult result;
    result.published = count;
    SnapshotCounters counters;
    ViolationLog log;
    {
        engine::SnapshotExchange<TestSnapshot> exchange(retire_capacity);
        auto housekeeper = std::make_unique<engine::HousekeepingThread>(
            [&exchange] {
                tl_thread_role = ThreadRole::housekeeping;
                exchange.collect();
            },
            std::chrono::milliseconds{1});

        const auto start = std::chrono::steady_clock::now();
        std::thread reader([&] {
            tl_thread_role = ThreadRole::reader;
            engine::AudioThreadGuard guard(&ViolationLog::record, &log);
            const auto last = static_cast<std::uint64_t>(count);
            std::uint64_t seen = 0;
            while (seen < last) {
                engine::AudioThreadScope block(guard); // one "render block"
                const TestSnapshot* s = exchange.acquire();
                ++result.acquires;
                if (s == nullptr) {
                    continue;
                }
                if (!s->intact()) {
                    ++result.broken;
                }
                if (s->id < seen) {
                    ++result.regressions;
                }
                if (s->id != seen) {
                    ++result.swaps_seen;
                }
                seen = s->id;
            }
        });

        std::thread writer([&] {
            tl_thread_role = ThreadRole::writer;
            for (int i = 1; i <= count; ++i) {
                exchange.publish(std::make_unique<TestSnapshot>(counters, static_cast<std::uint64_t>(i)));
                if (i % 64 == 0) {
                    std::this_thread::yield();
                }
            }
        });

        writer.join();
        reader.join();
        result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        housekeeper.reset(); // final collect on the housekeeping thread
        result.freed_on_housekeeping = counters.freed_on_housekeeping;
        result.freed_on_reader = counters.freed_on_reader;
        result.freed_on_writer = counters.freed_on_writer;
    } // exchange destroyed here: frees the reader's current snapshot
    result.created = counters.created;
    result.freed_at_teardown = counters.freed_elsewhere;
    result.reader_violations = log.total();
    return result;
}

} // namespace pun::test
