// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Scenes: model and store (issue #58, ADR 0004, 0074). A scene is a row of
// slots (one per track, a clip id or empty) with a name, a length (bars or
// AUTO) and a launch quantize (ADR 0170: no THEN, GO TO or repeat). The store publishes them by
// snapshot like the clip store; the set's UNDO (ADR 0477) puts them back;
// slots count as uses of their clips (copy on edit, ADR 0075).

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/audio_thread_guard.hpp>
#include <pun/engine/clip_edit.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/housekeeping_thread.hpp>
#include <pun/engine/scene.hpp>
#include <pun/engine/scene_store.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

using namespace pun::engine;
using pun::test::ViolationLog;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint32_t block = 128;

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 12);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

ClipContents clip_of(std::uint32_t bars, std::uint8_t pitch = 60)
{
    ClipContents c;
    c.beats = bars * 4;
    c.notes = {ClipNote{pitch, 0, 480, 100, false}};
    return c;
}

std::vector<SceneId> order_of(const SceneSet& set)
{
    std::vector<SceneId> ids;
    for (std::size_t i = 0; i < set.size(); ++i) {
        ids.push_back(set.at(i)->id());
    }
    return ids;
}

template <typename BeforeBlock>
void render(Engine& engine, std::vector<float>& out, std::size_t blocks, BeforeBlock&& before_block)
{
    std::vector<float> right(block);
    for (std::size_t b = 0; b < blocks; ++b) {
        before_block(b);
        const std::size_t at = out.size();
        out.resize(at + block);
        float* outputs[2] = {out.data() + at, right.data()};
        engine.render(nullptr, 0, outputs, 2, block);
        Event e{};
        while (engine.pop_event(e)) {
        }
    }
}

} // namespace

TEST_CASE("scene: contents are normalised", "[scene]")
{
    SceneContents c;
    c.beats = 4000;
    c.slots = {1, 2, 3};
    SceneContents n = normalize(c, 5);
    CHECK(n.beats == SceneContents::max_beats);
    CHECK(n.slots == std::vector<ClipId>{1, 2, 3, no_clip, no_clip});
    CHECK(normalize(c, 2).slots == std::vector<ClipId>{1, 2});
    c.beats = SceneContents::auto_beats;
    n = normalize(c);
    CHECK(n.is_auto());
    CHECK(n.slots.size() == 3); // the slot count stays without a track count

    const Scene s(7, 1, c);
    CHECK(s.slot(1) == 2);
    CHECK(s.slot(9) == no_clip);
}

TEST_CASE("scene store: create, update, duplicate, move, remove, restore; snapshots in order", "[scene]")
{
    SceneStore store;
    const SceneId a = store.create();
    const SceneId b = store.create();
    const SceneId c = store.create({}, 0); // at the front
    CHECK(a == 1);
    CHECK(b == 2);
    CHECK(store.get(a)->name() == "SCENE_001");
    CHECK(store.order() == std::vector<SceneId>{c, a, b});

    SceneContents edited = store.get(a)->contents();
    edited.beats = 32;
    edited.quantize = LaunchQuantize::beat;
    REQUIRE(store.update(a, edited));
    CHECK(store.get(a)->version() == 2);
    CHECK(store.get(a)->contents() == edited);

    // Duplicate: right after its source, named in the family, a new id.
    const SceneId d = store.duplicate(a);
    CHECK(d == 4);
    CHECK(store.order() == std::vector<SceneId>{c, a, d, b});
    CHECK(store.get(d)->name() == "SCENE_001B");
    CHECK(store.get(d)->version() == 1);
    CHECK(store.get(d)->contents().beats == 32);
    const SceneId e = store.duplicate(d);
    CHECK(store.get(e)->name() == "SCENE_001C");
    CHECK(store.order() == std::vector<SceneId>{c, a, d, e, b});

    REQUIRE(store.move(b, 0));
    CHECK(store.order() == std::vector<SceneId>{b, c, a, d, e});
    REQUIRE(store.move(b, 99)); // past the end: last
    CHECK(store.order() == std::vector<SceneId>{c, a, d, e, b});

    const std::shared_ptr<const Scene> kept = store.get(a);
    REQUIRE(store.remove(a));
    CHECK_FALSE(store.remove(a));
    CHECK(store.get(a) == nullptr);
    CHECK(store.order() == std::vector<SceneId>{c, d, e, b});
    CHECK(store.create() == 6); // ids are never reused
    REQUIRE(store.restore(kept, 1));
    CHECK_FALSE(store.restore(kept, 1)); // the id is in use
    CHECK(store.get(a) == kept);
    CHECK(store.order() == std::vector<SceneId>{c, a, d, e, b, 6});

    const SceneSet* set = store.acquire();
    REQUIRE(set != nullptr);
    CHECK(order_of(*set) == store.order());
    CHECK(set->find(a) == kept.get());
    CHECK(set->index_of(b) == 4);
    CHECK(set->find(99) == nullptr);
    CHECK(set->index_of(99) == no_index);
    CHECK(set->at(99) == nullptr);
}

TEST_CASE("scene: AUTO length is the longest clip in the slots", "[scene]")
{
    ClipStore clips;
    const ClipId two = clips.create(clip_of(2));
    const ClipId eight = clips.create(clip_of(8));
    const ClipSet* set = clips.acquire();
    SceneContents s;
    s.slots = {two, no_clip, eight, 99};
    CHECK(scene_bars(s, set, 4) == 8);
    s.slots = {};
    CHECK(scene_bars(s, set, 4) == 1);
    CHECK(scene_bars(s, nullptr, 4) == 1);
    s.beats = 12;
    s.slots = {eight};
    CHECK(scene_bars(s, set, 4) == 3);
}

TEST_CASE("scene store: old versions are freed by housekeeping; a reader never sees a torn or older scene",
          "[scene][rt-guard]")
{
    SceneStore store;
    SceneContents first;
    first.slots.assign(16, no_clip);
    const SceneId id = store.create(first);
    constexpr std::uint64_t edits = 3000;
    std::atomic<bool> stop{false};
    ViolationLog log;
    std::uint64_t torn = 0;
    std::uint64_t backwards = 0;
    std::uint64_t reads = 0;
    std::uint64_t last_version = 0;
    std::atomic<std::uint64_t> seen{0}; // last_version, for the main thread

    std::thread audio([&] {
        AudioThreadGuard guard(&ViolationLog::record, &log);
        AudioThreadScope scope(guard);
        while (!stop.load(std::memory_order_acquire)) {
            const SceneSet* set = store.acquire();
            const Scene* s = set != nullptr ? set->find(id) : nullptr;
            if (s == nullptr) {
                continue;
            }
            const std::uint64_t v = s->version();
            backwards += v < last_version ? 1 : 0;
            last_version = v;
            seen.store(v, std::memory_order_release);
            // Every slot of version v holds v; the length is v % 99 + 1.
            for (std::size_t t = 0; t < s->slot_count(); ++t) {
                torn += s->slot(t) != (v == 1 ? no_clip : static_cast<ClipId>(v)) ? 1 : 0;
            }
            torn += v > 1 && s->contents().beats != (v % 99 + 1) * 4 ? 1 : 0;
            torn += set->at(set->index_of(id)) != s ? 1 : 0;
            ++reads;
        }
    });

    std::vector<std::weak_ptr<const Scene>> versions;
    {
        HousekeepingThread housekeeping([&] { store.collect(); }, std::chrono::milliseconds{1});
        for (std::uint64_t v = 2; v <= edits; ++v) {
            versions.push_back(store.get(id));
            SceneContents c;
            c.slots.assign(16, static_cast<ClipId>(v));
            c.beats = (static_cast<std::uint32_t>(v % 99 + 1)) * 4;
            c.name = "S";
            store.update(id, c);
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
    }
    store.collect();

    CHECK(log.total() == 0);
    CHECK(reads > 0);
    CHECK(torn == 0);
    CHECK(backwards == 0);
    CHECK(last_version == edits);
    std::size_t alive = 0;
    for (const auto& w : versions) {
        alive += w.expired() ? 0 : 1;
    }
    CHECK(alive == 0);
}

TEST_CASE("scene: create, edit, duplicate, delete, reorder; the set's UNDO puts scenes back", "[scene][engine]")
{
    Engine engine(manual_config());
    const std::size_t tracks = engine.track_count();
    const ClipId x = engine.clip_store().create(clip_of(2));
    const ClipId y = engine.clip_store().create(clip_of(4));

    const SceneId a = engine.create_scene();
    const SceneId b = engine.create_scene();
    REQUIRE(engine.scene_store().get(a)->slot_count() == tracks);
    CHECK(engine.scene_length_bars(a) == 1); // AUTO, empty
    const ScenesPart empty = engine.capture_scenes();

    // PUT, and edits of every field: a new version each.
    REQUIRE(engine.set_scene_slot(a, 0, x));
    REQUIRE(engine.set_scene_slot(a, 3, y));
    CHECK(engine.scene_length_bars(a) == 4);
    SceneContents c = engine.scene_store().get(a)->contents();
    c.name = "VERSE";
    c.beats = 32;
    c.quantize = LaunchQuantize::beat;
    REQUIRE(engine.edit_scene(a, c));
    CHECK(engine.scene_length_bars(a) == 8);
    REQUIRE(engine.set_scene_slot(b, 1, x));
    const ScenesPart edited = engine.capture_scenes();
    const std::uint64_t edited_version = engine.scene_store().get(a)->version();

    // Refused or unchanged: no version.
    CHECK(engine.set_scene_slot(a, 0, 999).status == SceneEditStatus::no_such_clip);
    CHECK(engine.set_scene_slot(a, tracks, x).status == SceneEditStatus::no_such_clip);
    CHECK(engine.edit_scene(a, c).status == SceneEditStatus::unchanged);
    CHECK(engine.edit_scene(99, c).status == SceneEditStatus::no_such_scene);
    CHECK(engine.scene_store().get(a)->version() == edited_version);

    // A drag: a version per move (folding them is the app's, issue #466).
    REQUIRE(engine.edit_scene(a, [&] { auto d = c; d.beats = 12; return d; }()));
    REQUIRE(engine.edit_scene(a, [&] { auto d = c; d.beats = 16; return d; }(), true));
    CHECK(engine.scene_store().get(a)->contents().beats == 16);
    CHECK(engine.scene_store().get(a)->version() == edited_version + 2);
    const ScenesPart dragged = engine.capture_scenes();

    // The set's UNDO (its scenes part): back, back again, and on again.
    REQUIRE(engine.restore_scenes(edited));
    CHECK(engine.scene_store().get(a)->contents() == c);
    REQUIRE(engine.restore_scenes(empty));
    CHECK(engine.scene_store().get(a)->contents().name == "SCENE_001");
    CHECK(engine.scene_store().get(a)->contents().is_auto());
    CHECK(engine.scene_store().get(a)->slot(0) == no_clip);
    CHECK(engine.scene_store().get(b)->slot(1) == no_clip);
    CHECK_FALSE(engine.restore_scenes(empty)); // nothing to change
    REQUIRE(engine.restore_scenes(dragged));
    CHECK(engine.scene_store().get(a)->contents().beats == 16);
    CHECK(engine.scene_store().get(b)->slot(1) == x);
    const std::uint64_t version = engine.scene_store().get(a)->version();
    CHECK(version == edited_version + 5); // versions only go up

    // Duplicate: right after, same contents.
    const SceneId d = engine.duplicate_scene(a);
    CHECK(engine.scene_store().order() == std::vector<SceneId>{a, d, b});
    CHECK(engine.scene_store().get(d)->slot(3) == y);
    CHECK(engine.scene_store().get(d)->contents().beats == 16);

    // Reorder.
    REQUIRE(engine.move_scene(b, 0));
    CHECK(engine.scene_store().order() == std::vector<SceneId>{b, a, d});

    // Delete, and the set's UNDO: back at their places, under their ids.
    const ScenesPart kept = engine.capture_scenes();
    REQUIRE(engine.delete_scene(a));
    CHECK(engine.scene_store().get(a) == nullptr);
    CHECK(engine.scene_store().order() == std::vector<SceneId>{b, d});
    REQUIRE(engine.delete_scene(b));
    CHECK_FALSE(engine.delete_scene(b));
    REQUIRE(engine.restore_scenes(kept));
    CHECK(engine.scene_store().order() == std::vector<SceneId>{b, a, d});
    CHECK(engine.scene_store().get(a)->version() == version); // that very version

    SECTION("a slot whose clip went while the scene was deleted comes back empty")
    {
        const ClipId z = engine.clip_store().create(clip_of(1));
        REQUIRE(engine.set_scene_slot(d, 5, z));
        const ScenesPart with_z = engine.capture_scenes();
        REQUIRE(engine.delete_scene(d));
        REQUIRE(engine.clip_store().remove(z));
        REQUIRE(engine.restore_scenes(with_z));
        CHECK(engine.scene_store().get(d)->slot(5) == no_clip);
        CHECK(engine.scene_store().get(d)->slot(3) == y);
    }
}

TEST_CASE("scene: slots count as clip uses; an edit from a track copies and leaves the slot on the original",
          "[scene][engine][shared-clip]")
{
    Engine engine(manual_config());
    const ClipId x = engine.clip_store().create(clip_of(1));
    const SceneId a = engine.create_scene();
    const SceneId b = engine.create_scene();
    REQUIRE(engine.set_scene_slot(a, 2, x));
    REQUIRE(engine.set_scene_slot(b, 0, x));
    REQUIRE(engine.set_scene_slot(b, 1, x));

    ClipUsage u = engine.clip_usage(x);
    CHECK(u.tracks.empty());
    CHECK(u.scenes == std::vector<SceneSlot>{{a, 2}, {b, 0}, {b, 1}});
    CHECK(u.uses() == 3);
    CHECK(u.shared());
    CHECK(u.used_besides(std::size_t{4}));
    CHECK(u.used_besides(SceneSlot{a, 2}));

    // One slot only: an edit from that cell is in place.
    const ClipId solo = engine.clip_store().create(clip_of(1, 62));
    REQUIRE(engine.set_scene_slot(a, 5, solo));
    CHECK_FALSE(engine.clip_usage(solo).used_besides(SceneSlot{a, 5}));
    ClipEditResult r = engine.edit_scene_clip(a, 5, ClipEdit::transpose_by(1));
    REQUIRE(r);
    CHECK_FALSE(r.copied);
    CHECK(r.clip == solo);
    CHECK(engine.clip_store().get(solo)->version() == 2);

    // An edit from track 4 (it uses nothing yet, a CLIP BAR edit): a copy;
    // every slot keeps the original.
    r = engine.edit_clip(x, ClipEdit::transpose_by(2), false, 4);
    REQUIRE(r);
    CHECK(r.copied);
    CHECK(r.original == x);
    CHECK(r.kept_in == std::vector<SceneSlot>{{a, 2}, {b, 0}, {b, 1}});
    CHECK(engine.clip_store().get(x)->version() == 1);
    CHECK(engine.scene_store().get(a)->slot(2) == x);

    // With no track named the clip itself is edited, as before (#39).
    REQUIRE(engine.edit_clip(x, ClipEdit::transpose_by(1)));
    CHECK(engine.clip_store().get(x)->version() == 2);
}

TEST_CASE("scene: an edit from a scene cell copies for that slot and repoints it; undo points it back",
          "[scene][engine][shared-clip]")
{
    Engine engine(manual_config());
    const ClipId x = engine.clip_store().create(clip_of(1));
    const SceneId a = engine.create_scene();
    const SceneId b = engine.create_scene();
    REQUIRE(engine.set_scene_slot(a, 0, x));
    REQUIRE(engine.set_scene_slot(b, 0, x));
    const ClipsPart before = engine.capture_clips();

    ClipEditResult r = engine.edit_scene_clip(a, 0, ClipEdit::transpose_by(5));
    REQUIRE(r);
    CHECK(r.copied);
    CHECK(r.original == x);
    const ClipId copy = r.clip;
    CHECK(copy != x);
    CHECK(engine.clip_store().get(copy)->name() == engine.clip_store().get(x)->name() + " 2");
    CHECK(engine.clip_store().get(copy)->notes()[0].pitch == 65);
    CHECK(engine.clip_store().get(x)->version() == 1); // untouched for its other uses
    CHECK(r.kept_in == std::vector<SceneSlot>{{b, 0}});
    CHECK(engine.scene_store().get(a)->slot(0) == copy);
    CHECK(engine.scene_store().get(b)->slot(0) == x);

    // The drag goes on in the copy (now used by the slot alone).
    r = engine.edit_scene_clip(a, 0, ClipEdit::transpose_by(1), true);
    REQUIRE(r);
    CHECK_FALSE(r.copied);
    CHECK(r.clip == copy);

    // The set's UNDO (its clips part): the slot points back at the
    // original; the copy goes.
    std::vector<ClipId> let_go;
    REQUIRE(engine.restore_clips(engine.capture_clips(), before, let_go));
    CHECK(let_go == std::vector<ClipId>{copy});
    CHECK(engine.scene_store().get(a)->slot(0) == x);
    CHECK(engine.let_go_clip(copy) == Engine::ClipLetGo::gone);
    CHECK(engine.clip_store().get(copy) == nullptr);
    CHECK(engine.clip_usage(x).scenes.size() == 2);

    SECTION("a LINKED clip is edited in place from a cell")
    {
        REQUIRE(engine.set_clip_linked(x, true));
        r = engine.edit_scene_clip(a, 0, ClipEdit::transpose_by(1));
        REQUIRE(r);
        CHECK_FALSE(r.copied);
        CHECK(engine.scene_store().get(a)->slot(0) == x);
        CHECK(engine.clip_store().get(x)->notes()[0].pitch == 61);
    }
    SECTION("a copy another slot took up stays")
    {
        const ClipsPart unedited = engine.capture_clips();
        r = engine.edit_scene_clip(a, 0, ClipEdit::transpose_by(3));
        REQUIRE(r.copied);
        const ClipId c2 = r.clip;
        const ClipsPart edited = engine.capture_clips();
        REQUIRE(engine.set_scene_slot(b, 1, c2));
        let_go.clear();
        REQUIRE(engine.restore_clips(edited, unedited, let_go));
        CHECK(engine.scene_store().get(a)->slot(0) == x);
        CHECK(engine.scene_store().get(b)->slot(1) == c2);
        CHECK(let_go == std::vector<ClipId>{c2});
        CHECK(engine.let_go_clip(c2) == Engine::ClipLetGo::used);
        CHECK(engine.clip_store().get(c2) != nullptr);
    }
}

TEST_CASE("scene: publishing scenes while clips play doesn't change a sample or allocate on the audio thread",
          "[scene][engine][realtime][rt-guard]")
{
    // The same render twice: once alone, once with scene edits, duplicates,
    // moves and deletes published between (and during, on another thread)
    // the blocks.
    std::vector<float> outs[2];
    ViolationLog log;
    for (int k = 0; k < 2; ++k) {
        EngineConfig config = manual_config();
        config.violation_handler = &ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, block);
        engine.publish(0, pun::test::sampler_snapshot(pun::test::sine_sample(220.0, rate, 2.0, 0.25), 60,
                                                      pun::test::instant_envelope()));
        ClipContents c;
        c.beats = 4;
        c.notes = {ClipNote{60, 0, 960, 100, false}, ClipNote{67, 1920, 960, 100, false}};
        const ClipId id = engine.clip_store().create(c);
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        REQUIRE(engine.push_command(Command::make_play_clip(0, id)));
        std::atomic<bool> stop{false};
        std::atomic<std::uint32_t> rounds{0}; // the editor's finished rounds
        std::thread editor;
        if (k == 1) {
            editor = std::thread([&] {
                std::uint32_t n = 0;
                while (!stop.load(std::memory_order_acquire)) {
                    const SceneId s = engine.create_scene();
                    (void)engine.set_scene_slot(s, n % 8, id);
                    SceneContents sc = engine.scene_store().get(s)->contents();
                    sc.beats = (n % 7 + 1) * 4;
                    (void)engine.edit_scene(s, sc);
                    const SceneId d = engine.duplicate_scene(s);
                    (void)engine.move_scene(d, 0);
                    if (n % 3 == 0) {
                        (void)engine.delete_scene(s);
                    }
                    while (engine.scene_store().size() > 24) { // keep the set small
                        (void)engine.delete_scene(engine.scene_store().order().back());
                    }
                    ++n;
                    rounds.store(n, std::memory_order_release);
                }
            });
        }
        // Issue #156: under load the editor thread could start only after
        // the whole render (no scene ever published during it). Every 32
        // blocks the render waits until the editor has finished another
        // round since the last wait (as soon as it has; it keeps editing
        // while the blocks render), so edits land throughout.
        std::uint32_t seen = 0;
        bool editor_kept_up = true;
        const auto wait_for_editor = [&](std::size_t b) {
            if (k != 1 || b % 32 != 0 || !editor_kept_up) {
                return;
            }
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (rounds.load(std::memory_order_acquire) == seen) {
                if (std::chrono::steady_clock::now() > deadline) {
                    editor_kept_up = false;
                    return;
                }
                std::this_thread::yield();
            }
            seen = rounds.load(std::memory_order_acquire);
        };
        render(engine, outs[k], static_cast<std::size_t>(2.0 * rate / block), wait_for_editor);
        stop.store(true, std::memory_order_release);
        if (editor.joinable()) {
            editor.join();
        }
        if (k == 1) {
            CHECK(editor_kept_up);
            CHECK(rounds.load() >= 24); // a round before each of the 24 waits
            CHECK(engine.scene_store().size() > 0);
        }
    }
    REQUIRE(outs[0].size() == outs[1].size());
    CHECK(outs[0] == outs[1]);
    float peak = 0.0f;
    for (const float v : outs[1]) {
        peak = std::max(peak, std::fabs(v));
    }
    CHECK(peak > 0.1f);
    CHECK(log.total() == 0);
}
