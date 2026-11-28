// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "support/realtime_stress.hpp"

#include <pun/engine/audio_thread_guard.hpp>
#include <pun/engine/command.hpp>
#include <pun/engine/event.hpp>
#include <pun/engine/mutex.hpp>
#include <pun/engine/snapshot_exchange.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <memory>
#include <mutex>
#include <new>
#include <thread>
#include <type_traits>
#include <vector>

using pun::engine::AudioThreadGuard;
using pun::engine::AudioThreadScope;
using pun::engine::Mutex;
using pun::test::ViolationLog;

namespace {

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324) // padded due to alignment specifier: the point of this type
#endif
struct alignas(64) OverAligned {
    char byte;
};
#ifdef _MSC_VER
#pragma warning(pop)
#endif

// Allocates and frees through every family of operator new / delete.
void allocate_every_way()
{
    int* volatile single = new int(7);
    delete single;
    int* volatile array = new int[4];
    delete[] array;
    OverAligned* volatile aligned = new OverAligned{};
    delete aligned;
    OverAligned* volatile aligned_array = new OverAligned[2];
    delete[] aligned_array;
    int* volatile nothrow = new (std::nothrow) int(1);
    delete nothrow;
}

} // namespace

#if PUN_RT_GUARD_ENABLED

TEST_CASE("guard reports allocation and deallocation inside a guarded scope", "[guard][rt-guard]")
{
    ViolationLog log;
    AudioThreadGuard guard(&ViolationLog::record, &log);
    {
        AudioThreadScope scope(guard);
        allocate_every_way();
    }
    CHECK(log.allocations == 5);
    CHECK(log.deallocations == 5);
    CHECK(log.locks == 0);

    {
        AudioThreadScope scope(guard);
        std::vector<int> v;
        v.push_back(1); // through std::allocator
    }
    CHECK(log.allocations >= 6);
    CHECK(log.deallocations >= 6);
}

TEST_CASE("guard reports a lock inside a guarded scope", "[guard][rt-guard]")
{
    ViolationLog log;
    AudioThreadGuard guard(&ViolationLog::record, &log);
    Mutex mutex;
    {
        AudioThreadScope scope(guard);
        mutex.lock();
        mutex.unlock();
        if (mutex.try_lock()) {
            mutex.unlock();
        }
        {
            std::lock_guard lock(mutex);
        }
    }
    CHECK(log.locks == 3);
    CHECK(log.allocations == 0);
}

TEST_CASE("guard is silent outside a guarded scope", "[guard][rt-guard]")
{
    ViolationLog log;
    AudioThreadGuard guard(&ViolationLog::record, &log);
    CHECK_FALSE(pun::engine::is_audio_thread());
    bool inside = false;
    {
        AudioThreadScope scope(guard);
        inside = pun::engine::is_audio_thread();
    }
    CHECK(inside);
    CHECK(log.total() == 0); // marking a thread is not itself a violation
    CHECK_FALSE(pun::engine::is_audio_thread());

    allocate_every_way();
    Mutex mutex;
    mutex.lock();
    mutex.unlock();
    CHECK(log.total() == 0);
}

TEST_CASE("guard marks only its own thread", "[guard][rt-guard]")
{
    ViolationLog log;
    AudioThreadGuard guard(&ViolationLog::record, &log);
    std::atomic<int> step{0};
    bool other_saw_audio_thread = true;

    std::thread other([&] {
        while (step.load() != 1) {
            std::this_thread::yield();
        }
        other_saw_audio_thread = pun::engine::is_audio_thread();
        allocate_every_way(); // another thread: not reported
        step.store(2);
    });

    {
        AudioThreadScope scope(guard);
        step.store(1);
        while (step.load() != 2) {
            std::this_thread::yield();
        }
    }
    other.join();
    CHECK_FALSE(other_saw_audio_thread);
    CHECK(log.total() == 0);
}

TEST_CASE("two guards on two threads report to their own handlers", "[guard][rt-guard]")
{
    // Two engine instances in one process (ADR 0007).
    ViolationLog log_a;
    ViolationLog log_b;
    AudioThreadGuard guard_a(&ViolationLog::record, &log_a);
    AudioThreadGuard guard_b(&ViolationLog::record, &log_b);

    auto render = [](const AudioThreadGuard& guard, int allocations) {
        AudioThreadScope scope(guard);
        for (int i = 0; i < allocations; ++i) {
            int* volatile p = new int(i);
            delete p;
        }
    };
    std::thread a(render, std::cref(guard_a), 3);
    std::thread b(render, std::cref(guard_b), 5);
    a.join();
    b.join();
    CHECK(log_a.allocations == 3);
    CHECK(log_b.allocations == 5);
}

TEST_CASE("nested guard scopes restore the outer guard", "[guard][rt-guard]")
{
    ViolationLog outer_log;
    ViolationLog inner_log;
    AudioThreadGuard outer(&ViolationLog::record, &outer_log);
    AudioThreadGuard inner(&ViolationLog::record, &inner_log);
    {
        AudioThreadScope outer_scope(outer);
        {
            AudioThreadScope inner_scope(inner);
            int* volatile p = new int(1);
            delete p;
        }
        int* volatile q = new int(2);
        delete q;
    }
    CHECK(inner_log.allocations == 1);
    CHECK(outer_log.allocations == 1);
}

TEST_CASE("a handler that allocates is not re-entered", "[guard][rt-guard]")
{
    struct Counting {
        int calls = 0;
        static void handle(void* context, pun::engine::Violation) noexcept
        {
            auto& self = *static_cast<Counting*>(context);
            ++self.calls;
            std::vector<int> scratch(16); // allocates while reporting
            self.calls += scratch[0];
        }
    };
    Counting counting;
    AudioThreadGuard guard(&Counting::handle, &counting);
    int* p = nullptr;
    {
        AudioThreadScope scope(guard);
        p = new int(1);
    }
    delete p;
    CHECK(counting.calls == 1);
}

#else // release: the guard compiles out

TEST_CASE("guard compiles out in release builds", "[guard]")
{
    STATIC_REQUIRE_FALSE(pun::engine::audio_thread_guard_enabled);
    STATIC_REQUIRE(std::is_empty_v<AudioThreadGuard>);
    STATIC_REQUIRE(std::is_empty_v<AudioThreadScope>);
    STATIC_REQUIRE(std::is_trivially_destructible_v<AudioThreadScope>);
    STATIC_REQUIRE(sizeof(Mutex) == sizeof(std::mutex));
    STATIC_REQUIRE_FALSE(pun::engine::is_audio_thread()); // a constant, not a lookup

    ViolationLog log;
    AudioThreadGuard guard(&ViolationLog::record, &log);
    {
        AudioThreadScope scope(guard);
        allocate_every_way();
        Mutex mutex;
        mutex.lock();
        mutex.unlock();
    }
    CHECK(log.total() == 0);
}

#endif

TEST_CASE("push, pop and snapshot acquire run under the guard without triggering it", "[guard][spsc][snapshot][rt-guard]")
{
    using pun::engine::Command;
    using pun::engine::Event;

    ViolationLog log;
    AudioThreadGuard guard(&ViolationLog::record, &log);
    pun::engine::CommandQueue commands(4);
    pun::engine::EventQueue events(4);
    pun::engine::SnapshotExchange<int> snapshots(4);
    snapshots.publish(std::make_unique<int>(1));

    int popped = 0;
    int acquired_first = 0;
    int acquired_second = 0;
    bool full_refused = false;
    {
        AudioThreadScope scope(guard);
        Command c{};
        for (int i = 0; i < 20; ++i) { // wraps the ring several times
            (void)commands.try_push(Command::make_note_on(60, 1.0f, static_cast<std::uint32_t>(i)));
            if (commands.try_pop(c)) {
                ++popped;
            }
        }
        for (int i = 0; i < 4; ++i) {
            (void)events.try_push(Event::make_voice_count(static_cast<std::uint32_t>(i)));
        }
        full_refused = !events.try_push(Event::make_cpu_load(0.5f)) && !events.can_push();
        Event e{};
        while (events.try_pop(e)) {
        }
        (void)commands.size_approx();

        acquired_first = *snapshots.acquire();
    }
    snapshots.publish(std::make_unique<int>(2)); // writer side, outside the scope
    {
        AudioThreadScope scope(guard);
        acquired_second = *snapshots.acquire(); // retires 1 to the collector
        (void)snapshots.current();
    }
    CHECK(snapshots.collect() == 1);

    CHECK(popped == 20);
    CHECK(full_refused);
    CHECK(acquired_first == 1);
    CHECK(acquired_second == 2);
    CHECK(log.total() == 0);
}
