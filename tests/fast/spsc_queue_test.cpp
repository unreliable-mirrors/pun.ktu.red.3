// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "support/realtime_stress.hpp"

#include <pun/engine/command.hpp>
#include <pun/engine/event.hpp>
#include <pun/engine/spsc_queue.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>

using pun::engine::Command;
using pun::engine::CommandType;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::SpscQueue;

TEST_CASE("spsc queue reports its capacity and starts empty", "[spsc]")
{
    SpscQueue<int> queue(4);
    CHECK(queue.capacity() == 4);
    CHECK(queue.size_approx() == 0);

    int out = -1;
    CHECK_FALSE(queue.try_pop(out));
    CHECK(out == -1); // untouched on failure
}

TEST_CASE("spsc queue is first in, first out", "[spsc]")
{
    SpscQueue<int> queue(8);
    for (int i = 0; i < 8; ++i) {
        REQUIRE(queue.try_push(i * 10));
    }
    for (int i = 0; i < 8; ++i) {
        int out = -1;
        REQUIRE(queue.try_pop(out));
        CHECK(out == i * 10);
    }
}

TEST_CASE("spsc queue counts what was pushed and taken: a fence (issue 459)", "[spsc]")
{
    SpscQueue<int> queue(3);
    CHECK(queue.pushed() == 0);
    CHECK(queue.taken() == 0);
    int out = 0;
    for (int round = 0; round < 5; ++round) { // around the ring a few times
        REQUIRE(queue.try_push(1));
        REQUIRE(queue.try_push(2));
        const auto fence = queue.pushed();
        CHECK(queue.taken() < fence);
        REQUIRE(queue.try_pop(out));
        CHECK(queue.taken() == fence - 1);
        REQUIRE(queue.try_pop(out));
        CHECK(queue.taken() == fence);
    }
    CHECK(queue.pushed() == 10);
    REQUIRE(queue.try_push(1));
    REQUIRE(queue.try_push(2));
    REQUIRE(queue.try_push(3));
    CHECK_FALSE(queue.try_push(4)); // refused: not counted
    CHECK(queue.pushed() == 13);
    CHECK(queue.taken() == 10);
}

TEST_CASE("spsc queue reports full and leaves its contents alone", "[spsc]")
{
    SpscQueue<int> queue(3);
    CHECK(queue.can_push());
    REQUIRE(queue.try_push(1));
    REQUIRE(queue.try_push(2));
    REQUIRE(queue.try_push(3));
    CHECK(queue.size_approx() == 3);
    CHECK_FALSE(queue.can_push());
    CHECK_FALSE(queue.try_push(4)); // full: refused, not overwritten
    CHECK_FALSE(queue.try_push(5));

    int out = 0;
    REQUIRE(queue.try_pop(out));
    CHECK(out == 1);
    CHECK(queue.can_push()); // one slot freed
    REQUIRE(queue.try_push(4));
    CHECK_FALSE(queue.try_push(5));

    for (int want : {2, 3, 4}) {
        REQUIRE(queue.try_pop(out));
        CHECK(out == want);
    }
    CHECK_FALSE(queue.try_pop(out)); // empty again
    CHECK(queue.size_approx() == 0);
}

TEST_CASE("spsc queue with capacity one", "[spsc]")
{
    SpscQueue<int> queue(1);
    CHECK(queue.capacity() == 1);
    int out = 0;
    for (int i = 0; i < 10; ++i) {
        REQUIRE(queue.try_push(i));
        CHECK_FALSE(queue.try_push(i + 100));
        REQUIRE(queue.try_pop(out));
        CHECK(out == i);
        CHECK_FALSE(queue.try_pop(out));
    }
}

TEST_CASE("spsc queue wraps around its ring", "[spsc]")
{
    SpscQueue<std::uint32_t> queue(5);
    std::uint32_t next_in = 0;
    std::uint32_t next_out = 0;
    std::uint32_t out = 0;

    // Varying fill levels so the indices wrap at every possible offset.
    for (int round = 0; round < 200; ++round) {
        const int fill = 1 + round % 5;
        for (int i = 0; i < fill; ++i) {
            REQUIRE(queue.try_push(next_in++));
        }
        CHECK(queue.size_approx() == static_cast<std::size_t>(fill));
        const int drain = fill - (round % 2); // sometimes leave one behind
        for (int i = 0; i < drain; ++i) {
            REQUIRE(queue.try_pop(out));
            REQUIRE(out == next_out++);
        }
        while (queue.try_pop(out)) {
            REQUIRE(out == next_out++);
        }
    }
    CHECK(next_in == next_out);
    CHECK(next_in > 5 * 50); // wrapped many times
}

TEST_CASE("command queue carries every command type intact", "[spsc][command]")
{
    using pun::engine::TransportAction;
    static_assert(Command::make_note_on(60, 0.5f, 12).payload.note_on.note == 60);

    pun::engine::CommandQueue queue(4);
    REQUIRE(queue.try_push(Command::make_note_on(60, 0.75f, 17)));
    REQUIRE(queue.try_push(Command::make_note_off(60, 99)));
    REQUIRE(queue.try_push(Command::make_set_parameter(42, -3.5f, 5)));
    REQUIRE(queue.try_push(Command::make_transport(TransportAction::start)));
    CHECK_FALSE(queue.try_push(Command::make_note_off(1)));

    Command c{};
    REQUIRE(queue.try_pop(c));
    CHECK(c.type == CommandType::note_on);
    CHECK(c.sample_offset == 17);
    CHECK(c.payload.note_on.note == 60);
    CHECK(c.payload.note_on.velocity == 0.75f);

    REQUIRE(queue.try_pop(c));
    CHECK(c.type == CommandType::note_off);
    CHECK(c.sample_offset == 99);
    CHECK(c.payload.note_off.note == 60);

    REQUIRE(queue.try_pop(c));
    CHECK(c.type == CommandType::set_parameter);
    CHECK(c.sample_offset == 5);
    CHECK(c.payload.set_parameter.parameter == 42);
    CHECK(c.payload.set_parameter.value == -3.5f);

    REQUIRE(queue.try_pop(c));
    CHECK(c.type == CommandType::transport);
    CHECK(c.sample_offset == 0);
    CHECK(c.payload.transport.action == TransportAction::start);
}

TEST_CASE("event queue carries every event type intact", "[spsc][event]")
{
    pun::engine::EventQueue queue(2);
    REQUIRE(queue.try_push(Event::make_voice_count(13)));
    REQUIRE(queue.try_push(Event::make_cpu_load(0.25f)));

    Event e{};
    REQUIRE(queue.try_pop(e));
    CHECK(e.type == EventType::voice_count);
    CHECK(e.payload.voice_count.active_voices == 13);
    REQUIRE(queue.try_pop(e));
    CHECK(e.type == EventType::cpu_load);
    CHECK(e.payload.cpu_load.load == 0.25f);
}

TEST_CASE("spsc queue indices live on separate cache lines", "[spsc]")
{
    STATIC_REQUIRE(alignof(SpscQueue<int>) >= pun::engine::cache_line_size);
    STATIC_REQUIRE(sizeof(SpscQueue<int>) % pun::engine::cache_line_size == 0);
    STATIC_REQUIRE(sizeof(SpscQueue<int>) >= 3 * pun::engine::cache_line_size);
}

TEST_CASE("spsc queue short stress: two threads, no loss or reordering", "[spsc][stress][rt-guard]")
{
    for (std::size_t capacity : {std::size_t{1}, std::size_t{16}, std::size_t{1024}}) {
        const auto result = pun::test::run_command_queue_stress(capacity, 200'000);
        INFO("capacity " << capacity);
        CHECK(result.received == 200'000);
        CHECK(result.mismatches == 0);
        CHECK(result.consumer_violations == 0);
    }
}
