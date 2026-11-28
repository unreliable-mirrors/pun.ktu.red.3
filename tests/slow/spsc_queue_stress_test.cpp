// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Long SPSC stress: millions of commands between a producer and a consumer
// thread (marked as the audio thread), checked for loss, duplication and
// reordering. Prints throughput when run directly.

#include "support/realtime_stress.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstdio>

TEST_CASE("spsc queue long stress: millions of items, no loss or reordering", "[spsc][stress]")
{
    struct Run {
        std::size_t capacity;
        std::uint64_t count;
    };
    // Tiny capacities keep the queue flipping between full and empty (most
    // index contention); the large one measures throughput.
    for (const Run run : {Run{1, 2'000'000}, Run{8, 5'000'000}, Run{1024, 20'000'000}}) {
        const auto r = pun::test::run_command_queue_stress(run.capacity, run.count);
        std::printf("spsc stress: capacity %5zu, %9llu items in %.3f s = %.1f M items/s\n", run.capacity,
                    static_cast<unsigned long long>(r.received), r.seconds, r.items_per_second() / 1e6);
        INFO("capacity " << run.capacity);
        CHECK(r.received == run.count);
        CHECK(r.mismatches == 0);
        CHECK(r.consumer_violations == 0);
    }
}
