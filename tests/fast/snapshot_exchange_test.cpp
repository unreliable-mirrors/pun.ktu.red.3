// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "support/realtime_stress.hpp"

#include <pun/engine/housekeeping_thread.hpp>
#include <pun/engine/snapshot_exchange.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

using pun::engine::SnapshotExchange;
using pun::test::SnapshotCounters;
using pun::test::TestSnapshot;

namespace {

std::unique_ptr<TestSnapshot> make(SnapshotCounters& counters, std::uint64_t id)
{
    return std::make_unique<TestSnapshot>(counters, id);
}

} // namespace

TEST_CASE("snapshot exchange hands over the latest snapshot at acquire", "[snapshot]")
{
    SnapshotCounters counters;
    {
        SnapshotExchange<TestSnapshot> exchange(4);
        CHECK(exchange.acquire() == nullptr);

        exchange.publish(make(counters, 1));
        CHECK(exchange.current() == nullptr); // not seen until the next block
        const TestSnapshot* first = exchange.acquire();
        REQUIRE(first != nullptr);
        CHECK(first->id == 1);
        CHECK(exchange.acquire() == first); // nothing new: same snapshot

        exchange.publish(make(counters, 2));
        exchange.publish(make(counters, 3)); // supersedes 2 before the reader saw it
        const TestSnapshot* third = exchange.acquire();
        REQUIRE(third != nullptr);
        CHECK(third->id == 3);
        CHECK(exchange.current() == third);

        CHECK(counters.freed() == 0); // nothing freed outside collect()
        CHECK(exchange.collect() == 2); // 1 (retired by the reader) and 2 (superseded)
        CHECK(counters.freed() == 2);
        CHECK(exchange.collect() == 0);
    }
    CHECK(counters.created == 3);
    CHECK(counters.freed() == 3); // the destructor freed the current one
}

TEST_CASE("snapshot exchange defers the swap while the retire queue is full", "[snapshot]")
{
    SnapshotCounters counters;
    SnapshotExchange<TestSnapshot> exchange(1);

    exchange.publish(make(counters, 1));
    REQUIRE(exchange.acquire()->id == 1);
    exchange.publish(make(counters, 2));
    REQUIRE(exchange.acquire()->id == 2); // 1 fills the retire queue
    exchange.publish(make(counters, 3));
    CHECK(exchange.acquire()->id == 2); // no room to retire 2: keep it
    CHECK(exchange.acquire()->id == 2);

    CHECK(exchange.collect() == 1);
    CHECK(exchange.acquire()->id == 3); // room again: swap goes through
    CHECK(exchange.collect() == 1);
}

TEST_CASE("snapshot exchange frees everything it still holds on destruction", "[snapshot]")
{
    SnapshotCounters counters;
    {
        SnapshotExchange<TestSnapshot> exchange(4);
        exchange.publish(make(counters, 1));
        (void)exchange.acquire();
        exchange.publish(make(counters, 2));
        (void)exchange.acquire(); // 1 waits in the retire queue
        exchange.publish(make(counters, 3));
        exchange.publish(make(counters, 4)); // 3 waits in the graveyard, 4 pending
    }
    CHECK(counters.created == 4);
    CHECK(counters.freed() == 4);
}

TEST_CASE("housekeeping thread runs its task periodically, on wake and once at stop", "[snapshot][housekeeping]")
{
    std::atomic<int> runs{0};
    std::atomic<bool> on_own_thread{true};
    const auto test_thread = std::this_thread::get_id();
    {
        pun::engine::HousekeepingThread housekeeper(
            [&] {
                if (std::this_thread::get_id() == test_thread) {
                    on_own_thread = false;
                }
                runs.fetch_add(1);
            },
            std::chrono::milliseconds{1});
        CHECK(housekeeper.id() != test_thread);
        while (runs.load() < 3) {
            std::this_thread::yield();
        }

        // A long period: only wake() (or the stop) can make it run again.
        std::atomic<int> sleepy_runs{0};
        {
            pun::engine::HousekeepingThread sleepy([&] { sleepy_runs.fetch_add(1); }, std::chrono::hours{1});
            while (sleepy_runs.load() < 1) {
                std::this_thread::yield();
            }
            sleepy.wake();
            while (sleepy_runs.load() < 2) {
                std::this_thread::yield();
            }
        }
        CHECK(sleepy_runs.load() == 3); // first pass, the wake, the final pass at stop
    }
    CHECK(on_own_thread);
}

TEST_CASE("snapshot exchange short concurrent test: reader never sees a broken snapshot", "[snapshot][stress][rt-guard]")
{
    const auto r = pun::test::run_snapshot_stress(2000, 4);
    CHECK(r.broken == 0);
    CHECK(r.regressions == 0);
    CHECK(r.reader_violations == 0);
    CHECK(r.swaps_seen > 0);
    CHECK(r.created == r.published);
    CHECK(r.freed_on_reader == 0);
    CHECK(r.freed_on_writer == 0);
    // Every replaced snapshot was freed by housekeeping; only the reader's
    // last current one is left for the exchange's destructor.
    CHECK(r.freed_on_housekeeping == r.published - 1);
    CHECK(r.freed_at_teardown == 1);
}
