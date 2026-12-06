// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The SONG CHAIN's model (issue #144, ADR 0170): the chain's steps (a scene,
// a length or the scene's, a repeat) and LOOP; the store publishing
// immutable versions; the edits with their own undo; a scene's delete taking
// its steps with it; the counts and lengths; the set revision; the chain in
// a set and its clamp.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/audio_thread_guard.hpp>
#include <pun/engine/chain.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/housekeeping_thread.hpp>
#include <pun/engine/set_state.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

using namespace pun::engine;
using pun::test::ViolationLog;

namespace {

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// The steps' scenes, in order.
std::vector<SceneId> scenes_of(const Engine& e)
{
    std::vector<SceneId> out;
    for (const ChainStep& s : e.chain().steps) {
        out.push_back(s.scene);
    }
    return out;
}

struct Setup {
    SceneId a = 0, b = 0, c = 0;
};

Setup three_scenes(Engine& e)
{
    Setup s;
    s.a = e.create_scene();
    s.b = e.create_scene();
    s.c = e.create_scene();
    return s;
}

} // namespace

TEST_CASE("chain: a step's length and repeat are clamped; a step without a scene is dropped", "[chain]")
{
    ChainStep s;
    s.scene = 1;
    s.repeat = 0;
    s.length = 999;
    s = normalize(s);
    CHECK(s.repeat == 1);
    CHECK(s.length == 256);
    s.repeat = 40;
    s.length = 0;
    s = normalize(s);
    CHECK(s.repeat == 16);
    CHECK(s.scene_length());

    ChainContents c;
    for (std::uint32_t i = 0; i < 300; ++i) {
        ChainStep step;
        step.scene = i % 5; // every fifth names no scene
        c.steps.push_back(step);
    }
    c = normalize(c);
    CHECK(c.steps.size() == 240);
    c.steps.resize(300, ChainStep{0, 1, 0, 1});
    CHECK(normalize(c).steps.size() == chain_steps_max);
}

TEST_CASE("chain store: a change publishes a new version with fresh step ids; the same contents doesn't",
          "[chain]")
{
    ChainStore store;
    CHECK(store.acquire() == nullptr);
    CHECK(store.version() == 0);
    ChainContents c;
    c.steps.push_back({0, 4, 8, 2});
    c.steps.push_back({0, 2, 0, 1});
    REQUIRE(store.set(c));
    CHECK(store.version() == 1);
    CHECK(store.changes() == 1);
    const Chain* v = store.acquire();
    REQUIRE(v != nullptr);
    CHECK(v->version() == 1);
    REQUIRE(v->size() == 2);
    CHECK(v->at(0)->id == 1);
    CHECK(v->at(1)->id == 2);
    CHECK(v->at(2) == nullptr);
    CHECK(v->steps_of(4) == 1);
    CHECK(v->index_of(2) == 1);
    CHECK(v->index_of(9) == no_index);

    CHECK_FALSE(store.set(store.contents())); // the same
    CHECK(store.changes() == 1);
    // A set's chain the same but for ids: nothing.
    CHECK_FALSE(store.assign(c));
    CHECK(store.changes() == 1);
    c.loop = true;
    REQUIRE(store.assign(c));
    CHECK(store.contents().steps[0].id == 3); // numbered afresh
    CHECK(store.acquire()->loop());
    CHECK(store.changes() == 2);
}

TEST_CASE("chain: every edit, each one undo step; undo and redo", "[chain]")
{
    Engine e(manual_config());
    const Setup s = three_scenes(e);
    const std::vector<SceneId> none;

    // append, insert
    ChainEditResult r = e.append_chain_step(s.a);
    REQUIRE(r);
    CHECK(r.index == 0);
    REQUIRE(e.append_chain_step(s.b, 8, 2));
    r = e.insert_chain_step(1, s.c);
    REQUIRE(r);
    CHECK(r.index == 1);
    REQUIRE(e.insert_chain_step(99, s.a, 0, 3).index == 3); // past the end: last
    CHECK(scenes_of(e) == std::vector<SceneId>{s.a, s.c, s.b, s.a});
    CHECK(e.chain().steps[2].length == 8);
    CHECK(e.chain().steps[2].repeat == 2);
    CHECK(e.chain().steps[3].repeat == 3);
    CHECK(e.chain_history().undo_count() == 4);
    CHECK(e.append_chain_step(999).status == ChainEditStatus::no_such_scene);
    CHECK(e.append_chain_step(no_scene).status == ChainEditStatus::no_such_scene);
    CHECK(e.chain_history().undo_count() == 4);

    // move
    const ChainStepId moved = e.chain().steps[0].id;
    r = e.move_chain_step(0, 2);
    REQUIRE(r);
    CHECK(r.index == 2);
    CHECK(scenes_of(e) == std::vector<SceneId>{s.c, s.b, s.a, s.a});
    CHECK(e.chain().steps[2].id == moved); // keeps its id
    CHECK(e.move_chain_step(2, 2).status == ChainEditStatus::unchanged);
    CHECK(e.move_chain_step(9, 0).status == ChainEditStatus::no_step);
    REQUIRE(e.move_chain_step(0, 99).index == 3); // past the end: last
    CHECK(scenes_of(e) == std::vector<SceneId>{s.b, s.a, s.a, s.c});

    // set scene
    REQUIRE(e.set_chain_step_scene(1, s.c));
    CHECK(scenes_of(e) == std::vector<SceneId>{s.b, s.c, s.a, s.c});
    CHECK(e.set_chain_step_scene(1, s.c).status == ChainEditStatus::unchanged);
    CHECK(e.set_chain_step_scene(1, 999).status == ChainEditStatus::no_such_scene);
    CHECK(e.set_chain_step_scene(4, s.a).status == ChainEditStatus::no_step);

    // set length, back to the default
    REQUIRE(e.set_chain_step_length(1, 12));
    CHECK(e.chain().steps[1].length == 12);
    REQUIRE(e.set_chain_step_length(1, 1000));
    CHECK(e.chain().steps[1].length == 256); // clamped
    REQUIRE(e.set_chain_step_length(1, ChainStep::default_length));
    CHECK(e.chain().steps[1].scene_length());
    CHECK(e.set_chain_step_length(1, ChainStep::default_length).status == ChainEditStatus::unchanged);

    // set repeat
    REQUIRE(e.set_chain_step_repeat(1, 4));
    CHECK(e.chain().steps[1].repeat == 4);
    REQUIRE(e.set_chain_step_repeat(1, 0));
    CHECK(e.chain().steps[1].repeat == 1); // clamped
    REQUIRE(e.set_chain_step_repeat(1, 99));
    CHECK(e.chain().steps[1].repeat == 16);
    CHECK(e.set_chain_step_repeat(1, 16).status == ChainEditStatus::unchanged);

    // duplicate: right after, with an id of its own
    r = e.duplicate_chain_step(0);
    REQUIRE(r);
    CHECK(r.index == 1);
    CHECK(scenes_of(e) == std::vector<SceneId>{s.b, s.b, s.c, s.a, s.c});
    CHECK(e.chain().steps[0].same_as(e.chain().steps[1]));
    CHECK(e.chain().steps[0].id != e.chain().steps[1].id);
    CHECK(e.chain().steps[0].length == 8);

    // delete
    REQUIRE(e.delete_chain_step(3));
    CHECK(scenes_of(e) == std::vector<SceneId>{s.b, s.b, s.c, s.c});
    CHECK(e.delete_chain_step(4).status == ChainEditStatus::no_step);

    // LOOP
    REQUIRE(e.set_chain_loop(true));
    CHECK(e.chain().loop);
    CHECK(e.set_chain_loop(true).status == ChainEditStatus::unchanged);

    // Undo walks every step back, redo forward again.
    const ChainContents last = e.chain();
    const std::size_t steps = e.chain_history().undo_count();
    CHECK(steps == 16);
    std::vector<ChainContents> seen{last};
    while (e.chain_history().undo_count() > 0) {
        REQUIRE(e.undo_chain());
        seen.push_back(e.chain());
    }
    CHECK(e.undo_chain().status == ChainEditStatus::nothing);
    CHECK(e.chain().steps.empty());
    CHECK_FALSE(e.chain().loop);
    CHECK(e.chain_history().redo_count() == steps);
    // Undone: the chain as it was after the edit before it.
    CHECK(seen[1].steps == last.steps);
    CHECK_FALSE(seen[1].loop);
    CHECK(scenes_of(e) == none);
    for (std::size_t i = seen.size() - 1; i-- > 0;) {
        REQUIRE(e.redo_chain());
        CHECK(e.chain() == seen[i]); // the same steps, ids and all
    }
    CHECK(e.redo_chain().status == ChainEditStatus::nothing);
    CHECK(e.chain() == last);

    // A new edit after an undo clears the redo list.
    REQUIRE(e.undo_chain());
    REQUIRE(e.delete_chain_step(0));
    CHECK(e.chain_history().redo_count() == 0);
}

TEST_CASE("chain: a drag of the length or repeat folds into one undo step", "[chain]")
{
    Engine e(manual_config());
    const SceneId a = e.create_scene();
    REQUIRE(e.append_chain_step(a));
    REQUIRE(e.set_chain_step_repeat(0, 2));
    REQUIRE(e.set_chain_step_repeat(0, 3, true));
    REQUIRE(e.set_chain_step_repeat(0, 4, true));
    CHECK(e.chain_history().undo_count() == 2);
    REQUIRE(e.set_chain_step_length(0, 2, true)); // goes on folding: it made the chain now
    CHECK(e.chain_history().undo_count() == 2);
    REQUIRE(e.undo_chain());
    CHECK(e.chain().steps[0].repeat == 1);
    CHECK(e.chain().steps[0].scene_length());
    // After an undo, a "continued" gesture is a new step.
    REQUIRE(e.set_chain_step_repeat(0, 5, true));
    CHECK(e.chain_history().undo_count() == 2);
}

TEST_CASE("chain: a 257th step is refused", "[chain]")
{
    Engine e(manual_config());
    const SceneId a = e.create_scene();
    for (std::size_t i = 0; i < chain_steps_max; ++i) {
        REQUIRE(e.append_chain_step(a));
    }
    CHECK(e.append_chain_step(a).status == ChainEditStatus::full);
    CHECK(e.insert_chain_step(0, a).status == ChainEditStatus::full);
    CHECK(e.duplicate_chain_step(3).status == ChainEditStatus::full);
    CHECK(e.chain().steps.size() == chain_steps_max);
    CHECK(e.chain_steps_of(a) == chain_steps_max);
}

TEST_CASE("chain: deleting a scene removes its steps in the same undo step", "[chain]")
{
    Engine e(manual_config());
    const Setup s = three_scenes(e);
    REQUIRE(e.append_chain_step(s.a));
    REQUIRE(e.append_chain_step(s.b, 4, 2));
    REQUIRE(e.append_chain_step(s.a, 0, 3));
    REQUIRE(e.append_chain_step(s.c));
    REQUIRE(e.append_chain_step(s.b));
    const ChainContents before = e.chain();
    const std::size_t undo_steps = e.chain_history().undo_count();
    CHECK(e.chain_steps_of(s.b) == 2);

    REQUIRE(e.delete_scene(s.b));
    CHECK(scenes_of(e) == std::vector<SceneId>{s.a, s.a, s.c});
    CHECK(e.chain_steps_of(s.b) == 0);
    CHECK(e.chain_history().undo_count() == undo_steps); // not a chain undo step

    // Undoing the delete brings the scene and its steps back, at their places.
    REQUIRE(e.undo_delete_scene() == s.b);
    CHECK(e.chain() == before); // ids, lengths and repeats too
    CHECK(e.chain_steps_of(s.b) == 2);

    // A chain undo after the delete leaves the deleted scene's steps out,
    // and undoing the delete puts them back once.
    REQUIRE(e.delete_scene(s.b));
    REQUIRE(e.undo_chain()); // the last append (of b) undone: b's gone anyway
    CHECK(scenes_of(e) == std::vector<SceneId>{s.a, s.a, s.c});
    REQUIRE(e.undo_chain()); // the append of c
    CHECK(scenes_of(e) == std::vector<SceneId>{s.a, s.a});
    REQUIRE(e.undo_delete_scene() == s.b);
    CHECK(scenes_of(e) == std::vector<SceneId>{s.a, s.b, s.a, s.b});
    REQUIRE(e.redo_chain()); // the append of c again
    CHECK(scenes_of(e) == std::vector<SceneId>{s.a, s.b, s.a, s.c});

    // A scene not in the chain: the chain doesn't change.
    const auto version = e.chain_store().version();
    REQUIRE(e.delete_scene(s.c));
    REQUIRE(e.delete_scene(e.create_scene()));
    CHECK(e.chain_store().version() == version + 1); // c's step only
    REQUIRE(e.undo_delete_scene() != no_scene);
    CHECK(e.chain_store().version() == version + 1);
}

TEST_CASE("chain: a step's effective length is its own or its scene's, AUTO from the clips", "[chain]")
{
    Engine e(manual_config());
    ClipContents two;
    two.beats = 8;
    const ClipId c2 = e.clip_store().create(two);
    ClipContents six;
    six.beats = 24;
    const ClipId c6 = e.clip_store().create(six);
    SceneContents fixed;
    fixed.beats = 32;
    const SceneId eight = e.create_scene(fixed);
    SceneContents automatic;
    automatic.slots = {c2, c6};
    const SceneId autos = e.create_scene(automatic);
    const SceneId empty = e.create_scene(); // AUTO, no clips: 1

    REQUIRE(e.append_chain_step(eight));
    REQUIRE(e.append_chain_step(eight, 3));
    REQUIRE(e.append_chain_step(autos));
    REQUIRE(e.append_chain_step(autos, 5, 4));
    REQUIRE(e.append_chain_step(empty));
    CHECK(e.chain_step_bars(0) == 8);
    CHECK(e.chain_step_bars(1) == 3);
    CHECK(e.chain_step_bars(2) == 6);
    CHECK(e.chain_step_bars(3) == 5); // one pass: the repeat isn't in it
    CHECK(e.chain_step_bars(4) == 1);
    CHECK(e.chain_step_bars(5) == 0); // no such step

    // AUTO follows the clips.
    REQUIRE(e.set_scene_slot(autos, 1, no_clip));
    CHECK(e.chain_step_bars(2) == 2);

    // The audio thread's helper: from the snapshots, the same answers.
    const ClipSet* clips = e.clip_store().acquire();
    const SceneSet* scenes = e.scene_store().acquire();
    const Chain* chain = e.chain_store().acquire();
    REQUIRE(chain != nullptr);
    CHECK(chain_step_bars(*chain->at(0), scenes, 4, clips) == 8);
    CHECK(chain_step_bars(*chain->at(1), scenes, 4, clips) == 3);
    CHECK(chain_step_bars(*chain->at(2), scenes, 4, clips) == 2);
    CHECK(chain_step_bars(*chain->at(3), scenes, 4, clips) == 5);
    CHECK(chain_step_bars(*chain->at(4), scenes, 4, clips) == 1);
    CHECK(chain_step_bars(*chain->at(2), nullptr, 4, clips) == 0); // no scene to ask
    CHECK(chain_step_bars(*chain->at(1), nullptr, 4, nullptr) == 3);
}

TEST_CASE("chain: the count of steps per scene (IN CHAIN xN)", "[chain]")
{
    Engine e(manual_config());
    const Setup s = three_scenes(e);
    CHECK(e.chain_steps_of(s.a) == 0);
    REQUIRE(e.append_chain_step(s.a));
    REQUIRE(e.append_chain_step(s.b));
    REQUIRE(e.duplicate_chain_step(0));
    REQUIRE(e.append_chain_step(s.a));
    CHECK(e.chain_steps_of(s.a) == 3);
    CHECK(e.chain_steps_of(s.b) == 1);
    CHECK(e.chain_steps_of(s.c) == 0);
    CHECK(e.chain_steps_of(no_scene) == 0);
    REQUIRE(e.set_chain_step_scene(0, s.c));
    CHECK(e.chain_steps_of(s.a) == 2);
    CHECK(e.chain_steps_of(s.c) == 1);
}

TEST_CASE("chain: every change bumps the set revision; a no-op doesn't", "[chain][sets]")
{
    Engine e(manual_config());
    const Setup s = three_scenes(e);
    auto rev = e.set_revision();
    const auto bumped = [&] {
        const auto now = e.set_revision();
        const bool changed = now != rev;
        rev = now;
        return changed;
    };

    REQUIRE(e.append_chain_step(s.a));
    CHECK(bumped());
    REQUIRE(e.insert_chain_step(0, s.b));
    CHECK(bumped());
    REQUIRE(e.move_chain_step(0, 1));
    CHECK(bumped());
    (void)e.move_chain_step(1, 1);
    CHECK_FALSE(bumped());
    REQUIRE(e.set_chain_step_scene(0, s.c));
    CHECK(bumped());
    (void)e.set_chain_step_scene(0, s.c);
    CHECK_FALSE(bumped());
    (void)e.set_chain_step_scene(0, 999); // refused
    CHECK_FALSE(bumped());
    REQUIRE(e.set_chain_step_length(0, 4));
    CHECK(bumped());
    (void)e.set_chain_step_length(0, 4);
    CHECK_FALSE(bumped());
    REQUIRE(e.set_chain_step_repeat(0, 3));
    CHECK(bumped());
    (void)e.set_chain_step_repeat(0, 3);
    CHECK_FALSE(bumped());
    REQUIRE(e.duplicate_chain_step(0));
    CHECK(bumped());
    REQUIRE(e.delete_chain_step(0));
    CHECK(bumped());
    (void)e.delete_chain_step(9);
    CHECK_FALSE(bumped());
    REQUIRE(e.set_chain_loop(true));
    CHECK(bumped());
    (void)e.set_chain_loop(true);
    CHECK_FALSE(bumped());
    REQUIRE(e.undo_chain());
    CHECK(bumped());
    REQUIRE(e.redo_chain());
    CHECK(bumped());
    (void)e.redo_chain(); // nothing to redo
    CHECK_FALSE(bumped());
}

TEST_CASE("chain: a set holds the chain; restoring it assigns it and clears its undo", "[chain][sets]")
{
    Engine original(manual_config());
    original.prepare(48000.0, 64);
    const Setup s = three_scenes(original);
    REQUIRE(original.append_chain_step(s.b, 8, 2));
    REQUIRE(original.append_chain_step(s.a));
    REQUIRE(original.append_chain_step(s.b, 0, 16));
    REQUIRE(original.append_chain_step(s.c, 256, 1));
    REQUIRE(original.set_chain_loop(true));

    const SetState set = original.capture_set();
    REQUIRE(set.chain.steps.size() == 4);
    CHECK(set.chain.loop);
    CHECK(set.chain.steps[0] == SetChainStep{s.b, 8, 2});
    CHECK(set.chain.steps[1] == SetChainStep{s.a, 0, 1});
    CHECK(set.chain.steps[2] == SetChainStep{s.b, 0, 16});
    CHECK(set.chain.steps[3] == SetChainStep{s.c, 256, 1});

    Engine opened(manual_config());
    opened.prepare(48000.0, 64);
    const SceneId other = opened.create_scene();
    REQUIRE(opened.append_chain_step(other));
    REQUIRE(opened.chain_history().undo_count() == 1);
    const auto rev = opened.set_revision();
    REQUIRE(opened.restore_set(set));
    CHECK(opened.set_revision() != rev);
    CHECK(opened.capture_set() == set);
    CHECK(opened.chain_history().undo_count() == 0);
    CHECK(opened.undo_chain().status == ChainEditStatus::nothing);
    CHECK(opened.chain_steps_of(s.b) == 2);
    CHECK(opened.chain_step_bars(0) == 8);
    REQUIRE(opened.chain_store().acquire() != nullptr);
    CHECK(opened.chain_store().acquire()->size() == 4);

    // The same set again changes nothing.
    const auto after = opened.set_revision();
    const auto version = opened.chain_store().version();
    REQUIRE(opened.restore_set(set));
    CHECK(opened.set_revision() == after);
    CHECK(opened.chain_store().version() == version);

    // An empty set empties the chain.
    REQUIRE(opened.restore_set(SetState{}));
    CHECK(opened.chain().steps.empty());
    CHECK_FALSE(opened.chain().loop);
}

TEST_CASE("chain: the clamp drops steps naming missing scenes, clamps the rest and caps the chain", "[chain][sets]")
{
    SetState s;
    s.scenes.push_back({4, {}});
    s.scenes.push_back({9, {}});
    s.chain.loop = true;
    s.chain.steps.push_back({4, 0, 0});    // repeat 0 -> 1
    s.chain.steps.push_back({5, 2, 2});    // no scene 5: dropped
    s.chain.steps.push_back({9, 999, 40}); // -> 256, 16
    s.chain.steps.push_back({0, 1, 1});    // no scene: dropped
    for (int i = 0; i < 300; ++i) {
        s.chain.steps.push_back({9, 1, 1});
    }
    clamp_set_state(s);
    REQUIRE(s.chain.steps.size() == chain_steps_max);
    CHECK(s.chain.loop);
    CHECK(s.chain.steps[0] == SetChainStep{4, 0, 1});
    CHECK(s.chain.steps[1] == SetChainStep{9, 256, 16});
    CHECK(s.chain.steps[2] == SetChainStep{9, 1, 1});

    // A scene the clamp drops takes its steps with it.
    SetState t;
    t.scenes.push_back({0, {}}); // no id: dropped
    t.scenes.push_back({3, {}});
    t.chain.steps.push_back({0, 0, 1});
    t.chain.steps.push_back({3, 0, 1});
    clamp_set_state(t);
    REQUIRE(t.chain.steps.size() == 1);
    CHECK(t.chain.steps[0].scene == 3);

    // Restoring an unclamped chain clamps it.
    Engine e(manual_config());
    e.prepare(48000.0, 64);
    SetState u;
    u.scenes.push_back({2, {}});
    u.chain.steps.push_back({2, 300, 0});
    u.chain.steps.push_back({7, 1, 1});
    REQUIRE(e.restore_set(u));
    REQUIRE(e.chain().steps.size() == 1);
    CHECK(e.chain().steps[0].length == 256);
    CHECK(e.chain().steps[0].repeat == 1);
}

TEST_CASE("chain store: a reader never sees a torn or older chain, and never allocates", "[chain][rt-guard]")
{
    ChainStore store;
    constexpr std::uint32_t edits = 1500;
    std::atomic<bool> stop{false};
    ViolationLog log;
    std::uint64_t torn = 0;
    std::uint64_t backwards = 0;
    std::uint64_t reads = 0;

    std::thread audio([&] {
        AudioThreadGuard guard(&ViolationLog::record, &log);
        AudioThreadScope scope(guard);
        std::uint64_t last = 0;
        while (!stop.load(std::memory_order_acquire)) {
            const Chain* c = store.acquire();
            if (c == nullptr) {
                continue;
            }
            const std::uint64_t v = c->version();
            backwards += v < last ? 1 : 0;
            last = v;
            // Version v holds v % 200 + 1 steps, each naming scene v, repeat v % 16 + 1.
            torn += c->size() != v % 200 + 1 ? 1 : 0;
            for (const ChainStep& s : c->steps()) {
                torn += s.scene != v || s.repeat != v % 16 + 1 ? 1 : 0;
            }
            torn += c->steps_of(static_cast<SceneId>(v)) != c->size() ? 1 : 0;
            torn += chain_step_bars(*c->at(0), nullptr, 4, nullptr) != 2 ? 1 : 0;
            ++reads;
        }
    });

    {
        HousekeepingThread housekeeping([&] { store.collect(); }, std::chrono::milliseconds{1});
        for (std::uint32_t v = 1; v <= edits; ++v) {
            ChainContents c;
            c.steps.assign(v % 200 + 1, ChainStep{0, v, 2, v % 16 + 1});
            REQUIRE(store.set(c));
            if (v % 64 == 0) {
                std::this_thread::sleep_for(std::chrono::microseconds{200});
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
        stop.store(true, std::memory_order_release);
        audio.join();
    }
    store.collect();
    CHECK(log.total() == 0);
    CHECK(torn == 0);
    CHECK(backwards == 0);
    CHECK(reads > 0);
}
