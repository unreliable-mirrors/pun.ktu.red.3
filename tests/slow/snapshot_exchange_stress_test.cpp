// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Long snapshot stress: a writer publishes hundreds of thousands of
// snapshots while a reader (marked as the audio thread) acquires and checks
// them and the housekeeping thread frees the replaced ones.

#include "support/realtime_stress.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdio>

TEST_CASE("snapshot exchange long stress: no broken snapshot, all freed by housekeeping", "[snapshot][stress]")
{
    for (const std::size_t retire_capacity : {std::size_t{1}, std::size_t{64}}) {
        const auto r = pun::test::run_snapshot_stress(200'000, retire_capacity);
        std::printf("snapshot stress: retire capacity %2zu, %d published, %llu acquires, %llu swaps seen, %.3f s\n",
                    retire_capacity, r.published, static_cast<unsigned long long>(r.acquires),
                    static_cast<unsigned long long>(r.swaps_seen), r.seconds);
        INFO("retire capacity " << retire_capacity);
        CHECK(r.broken == 0);
        CHECK(r.regressions == 0);
        CHECK(r.reader_violations == 0);
        CHECK(r.created == r.published);
        CHECK(r.freed_on_reader == 0);
        CHECK(r.freed_on_writer == 0);
        CHECK(r.freed_on_housekeeping == r.published - 1);
        CHECK(r.freed_at_teardown == 1);
    }
}
