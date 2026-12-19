// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "support/realtime_stress.hpp"

#include <pun/engine/audio_thread_guard.hpp>
#include <pun/engine/clip_store.hpp>
#include <pun/engine/housekeeping_thread.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

using namespace pun::engine;
using pun::test::ViolationLog;

namespace {

// Version v of the test clip: v % 8 + 1 notes, all with velocity v % 127 + 1,
// so a reader can tell a whole version from a torn one.
ClipContents version_contents(std::uint64_t v)
{
    ClipContents c;
    c.name = "LOOP";
    c.beats = 4;
    const auto count = static_cast<std::uint32_t>(v % 8 + 1);
    const auto velocity = static_cast<std::uint8_t>(v % 127 + 1);
    for (std::uint32_t i = 0; i < count; ++i) {
        c.notes.push_back({static_cast<std::uint8_t>(60 + i), i * 480, 240, velocity, false});
    }
    return c;
}

} // namespace

TEST_CASE("the clip store holds clips by id and makes a version per edit", "[clip]")
{
    ClipStore store;
    CHECK(store.acquire() == nullptr);

    const ClipId a = store.create();
    const ClipId b = store.create(version_contents(3));
    CHECK(a == 1);
    CHECK(b == 2);
    CHECK(store.size() == 2);
    CHECK(store.get(a)->name() == "CLIP_001");
    CHECK(store.get(b)->name() == "LOOP");
    CHECK(store.get(a)->version() == 1);
    CHECK(store.get(a)->notes().empty());
    CHECK(store.get(99) == nullptr);

    const std::shared_ptr<const Clip> first = store.get(b);
    CHECK(store.update(b, toggle_step(first->contents(), 72, 15)));
    const std::shared_ptr<const Clip> second = store.get(b);
    CHECK(second->version() == 2);
    CHECK(second->notes().size() == first->notes().size() + 1);
    CHECK(first->notes().size() == 4); // the published version did not change

    CHECK_FALSE(store.update(99, {}));
    CHECK(store.remove(a));
    CHECK_FALSE(store.remove(a));
    CHECK(store.get(a) == nullptr);
    const ClipId c = store.create();
    CHECK(c == 3); // ids are never reused

    const ClipSet* set = store.acquire();
    REQUIRE(set != nullptr);
    CHECK(set->size() == 2);
    CHECK(set->find(a) == nullptr);
    CHECK(set->find(b) == second.get());
    CHECK(set->find(c) == store.get(c).get());
    CHECK(set->find(no_clip) == nullptr);
}

TEST_CASE("the clip store brings a clip taken out back under its id, with its meta (issue 459)", "[clip]")
{
    ClipStore store;
    const ClipId a = store.create(version_contents(2));
    const ClipId copy = store.duplicate(a, version_contents(5));
    REQUIRE(copy != no_clip);
    CHECK(store.meta(copy).origin == a); // a copy knows its original
    CHECK(store.meta(a) == ClipMeta{});
    CHECK(store.meta(99) == ClipMeta{});

    ClipMeta m = store.meta(a);
    m.linked = true;
    CHECK(store.set_meta(a, m));
    CHECK(store.linked(a));
    CHECK_FALSE(store.set_meta(99, m));
    CHECK(store.set_print(copy, 2, 0b101));
    CHECK(store.meta(copy).print_track == 2);
    CHECK(store.meta(copy).print_slots == 0b101);

    const std::shared_ptr<const Clip> kept = store.get(copy);
    const ClipMeta kept_meta = store.meta(copy);
    REQUIRE(store.remove(copy));
    CHECK_FALSE(store.restore(nullptr, kept_meta));
    CHECK(store.restore(kept, kept_meta));
    CHECK(store.get(copy) == kept); // that very version
    CHECK(store.meta(copy) == kept_meta);
    CHECK_FALSE(store.restore(kept, kept_meta)); // held already
    const ClipSet* set = store.acquire();
    REQUIRE(set != nullptr);
    CHECK(set->find(copy) == kept.get());
    CHECK(store.create() > copy); // ids are never reused
}

TEST_CASE("old clip versions are freed by housekeeping, not by the audio thread", "[clip][rt-guard]")
{
    ClipStore store;
    const ClipId id = store.create(version_contents(1));
    ViolationLog log;
    AudioThreadGuard guard(&ViolationLog::record, &log);

    const ClipSet* set = nullptr;
    {
        AudioThreadScope scope(guard);
        set = store.acquire();
    }
    REQUIRE(set->find(id)->version() == 1);

    std::weak_ptr<const Clip> v1 = store.get(id);
    store.update(id, version_contents(2));
    store.update(id, version_contents(3)); // supersedes v2 before the audio thread saw it
    CHECK_FALSE(v1.expired());    // the audio thread's snapshot still holds v1

    {
        AudioThreadScope scope(guard);
        set = store.acquire(); // v3; the v1 snapshot goes to the retire queue
        CHECK(set->find(id)->version() == 3);
        CHECK(set->find(id)->notes().size() == 4);
    }
    CHECK(log.total() == 0);
    CHECK_FALSE(v1.expired()); // nothing freed outside collect()

    CHECK(store.collect() == 2); // the v1 snapshot (retired) and the v2 one (superseded)
    CHECK(v1.expired());
    CHECK(store.get(id)->version() == 3);
}

TEST_CASE("publishing clip versions while a clip plays doesn't glitch or allocate on the audio thread", "[clip][rt-guard]")
{
    constexpr std::uint64_t edits = 3000;
    ClipStore store(8);
    const ClipId id = store.create(version_contents(1));

    std::atomic<bool> stop{false};
    ViolationLog log;
    std::uint64_t blocks = 0;
    std::uint64_t torn = 0;       // a version whose notes don't match it
    std::uint64_t backwards = 0;  // a version older than one already played
    std::uint64_t unsorted = 0;
    std::uint64_t notes_played = 0;
    std::uint64_t last_version = 0;
    std::atomic<std::uint64_t> seen{0}; // last_version, for the main thread

    std::thread audio([&] {
        AudioThreadGuard guard(&ViolationLog::record, &log);
        AudioThreadScope scope(guard);
        ClipTick position = 0;
        constexpr ClipTick block_ticks = 37; // an odd block, so windows fall everywhere
        while (!stop.load(std::memory_order_acquire)) {
            const ClipSet* set = store.acquire();
            const Clip* clip = set != nullptr ? set->find(id) : nullptr;
            if (clip == nullptr) {
                continue;
            }
            const std::uint64_t v = clip->version();
            backwards += v < last_version ? 1 : 0;
            last_version = v;
            seen.store(v, std::memory_order_release);
            const auto notes = clip->notes();
            const auto velocity = static_cast<std::uint8_t>(v % 127 + 1);
            torn += notes.size() != v % 8 + 1 ? 1 : 0;
            for (std::size_t i = 1; i < notes.size(); ++i) {
                unsorted += notes[i - 1].start > notes[i].start ? 1 : 0;
            }
            // Play the notes starting in this block's window, the way
            // playback will: scan from the first one at the window's start.
            const ClipTick end = position + block_ticks;
            for (std::size_t i = clip->first_note_at_or_after(position); i < notes.size() && notes[i].start < end;
                 ++i) {
                torn += notes[i].velocity != velocity ? 1 : 0;
                ++notes_played;
            }
            position = end >= clip->length_ticks() ? 0 : end;
            ++blocks;
        }
    });

    std::vector<std::weak_ptr<const Clip>> versions;
    {
        HousekeepingThread housekeeping([&] { store.collect(); }, std::chrono::milliseconds{1});
        for (std::uint64_t v = 2; v <= edits; ++v) {
            versions.push_back(store.get(id));
            store.update(id, version_contents(v));
            if (v % 64 == 0) {
                std::this_thread::yield();
            }
        }
        // Until the audio thread has seen the last one (issue #156: a fixed
        // 20 ms wasn't always enough under load).
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{30};
        while (seen.load(std::memory_order_acquire) != edits && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        stop.store(true, std::memory_order_release);
        audio.join();
    } // housekeeping runs once more and stops
    store.collect();

    CHECK(log.total() == 0);
    CHECK(blocks > 0);
    CHECK(notes_played > 0);
    CHECK(torn == 0);
    CHECK(backwards == 0);
    CHECK(unsorted == 0);
    CHECK(last_version == edits);
    std::size_t alive = 0;
    for (const auto& w : versions) {
        alive += w.expired() ? 0 : 1;
    }
    // The audio thread's current snapshot holds the last version only; every
    // older one has been freed.
    CHECK(alive == 0);
    CHECK(store.get(id)->version() == edits);
}
