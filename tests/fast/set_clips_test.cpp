// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SETS (issue #138, ADR 0166): the clips and scenes in a set. Capture and
// restore under their own ids (the scenes' slots keep pointing where they
// did), the clamp, a restored set playing as the original does,
// opening a set stopping what plays, and the set revision.

#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

using pun::engine::ClipContents;
using pun::engine::ClipEdit;
using pun::engine::ClipId;
using pun::engine::ClipNote;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::LaunchQuantize;
using pun::engine::SamplerZone;
using pun::engine::SceneContents;
using pun::engine::SceneId;
using pun::engine::SetState;
using pun::engine::StepLength;
using pun::engine::TransportAction;

namespace {

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

void settle(Engine& engine)
{
    while (engine.render_shape_next() || engine.analyze_key_next()) {
    }
}

void render_seconds(Engine& engine, double seconds)
{
    std::vector<float> l(64), r(64);
    float* outputs[] = {l.data(), r.data()};
    const int blocks = static_cast<int>(seconds * 48000.0 / 64.0) + 1;
    for (int b = 0; b < blocks; ++b) {
        engine.render(outputs, 2, 64);
    }
}

void transport(Engine& engine, TransportAction action)
{
    REQUIRE(engine.push_command(Command::make_transport(action)));
}

struct ClipSetup {
    ClipId kicks = 0, bass = 0, hats = 0;
    SceneId intro = 0, drop = 0;
};

// Clips with every field away from its default, a gap in the ids, scenes
// pointing at them (one clip in two scenes), and an order that isn't the
// ids'. Every note at `pitch` or an octave up.
ClipSetup make_clips(Engine& e, std::uint8_t pitch = 62)
{
    ClipSetup c;
    ClipContents kicks;
    kicks.name = "KICKS";
    kicks.beats = 8;
    kicks.step = StepLength::sixteenth_triplet;
    kicks.quantize = LaunchQuantize::beat;
    kicks.rows = {72, 40};
    kicks.notes = {ClipNote{pitch, 0, 240, 110, false}, ClipNote{pitch, 960, 480, 90, true},
                   ClipNote{pitch, 2880, 160, 127, false}, ClipNote{pitch, 5000, 37, 1, true}};
    c.kicks = e.clip_store().create(kicks);
    const ClipId gone = e.clip_store().create({});
    ClipContents bass;
    bass.beats = 4;
    bass.step = StepLength::bar;
    bass.notes = {ClipNote{pitch, 480, 1200, 64, true}};
    c.bass = e.clip_store().create(bass); // CLIP_003
    REQUIRE(e.clip_store().remove(gone));
    ClipContents hats;
    hats.beats = 16;
    hats.step = StepLength::thirty_second;
    hats.quantize = LaunchQuantize::immediate;
    for (std::uint32_t i = 0; i < 16; ++i) {
        hats.notes.push_back(ClipNote{pitch, i * 960, 120, static_cast<std::uint8_t>(40 + i * 5), i % 3 == 0});
    }
    c.hats = e.clip_store().create(hats);
    REQUIRE(e.set_clip_linked(c.bass, true));

    SceneContents intro;
    intro.name = "INTRO";
    intro.slots = {c.kicks, pun::engine::no_clip, c.bass};
    intro.quantize = LaunchQuantize::immediate;
    c.intro = e.create_scene(intro);
    SceneContents drop;
    drop.slots = {c.hats, pun::engine::no_clip, c.kicks};
    drop.beats = 32;
    c.drop = e.create_scene(drop);
    REQUIRE(e.create_scene() != pun::engine::no_scene); // an empty one, last
    REQUIRE(e.move_scene(c.drop, 0)); // DROP first
    e.set_launch_quantize(LaunchQuantize::beat);
    return c;
}

// A sound on tracks 1 and 3, at the clips' pitch (no key needs the cache).
void prepare_sounds(Engine& engine)
{
    engine.prepare(48000.0, 64);
    SamplerZone zone;
    zone.sample = pun::test::sine_sample(294.0, 48000.0, 1.0, 0.4);
    zone.root_key = 62;
    zone.amp = pun::test::instant_envelope();
    auto s = std::make_unique<pun::engine::ProjectSnapshot>();
    s->zone = zone;
    engine.publish(0, std::move(s));
    zone.sample = pun::test::sine_sample(147.0, 48000.0, 1.0, 0.4);
    s = std::make_unique<pun::engine::ProjectSnapshot>();
    s->zone = zone;
    engine.publish(2, std::move(s));
    settle(engine);
}

} // namespace

TEST_CASE("a set holds every clip and scene, and restores them under their own ids", "[sets]")
{
    Engine original(manual_config());
    original.prepare(48000.0, 64);
    const ClipSetup c = make_clips(original);
    const SetState s = original.capture_set();

    REQUIRE(s.clips.size() == 3);
    CHECK(s.clips[0].id == c.kicks);
    CHECK(s.clips[1].id == c.bass);
    CHECK(s.clips[2].id == c.hats);
    CHECK(s.clips[0].contents == original.clip_store().get(c.kicks)->contents());
    CHECK(s.clips[0].contents.step == StepLength::sixteenth_triplet); // the STEP view
    CHECK(s.clips[0].contents.rows == std::vector<std::uint8_t>{72, 40});
    CHECK(s.clips[0].contents.notes.size() == 4);
    CHECK(s.clips[1].contents.name == "CLIP_003");
    CHECK(s.clips[1].linked);
    CHECK_FALSE(s.clips[0].linked);
    REQUIRE(s.scenes.size() == 3);
    CHECK(s.scenes[0].id == c.drop); // in the grid's order
    CHECK(s.scenes[1].id == c.intro);
    CHECK(s.scenes[1].contents.is_auto());
    CHECK(s.scenes[1].contents.slots.size() == original.track_count());
    CHECK(s.transport.launch_quantize == LaunchQuantize::beat);

    // Into an engine with clips and scenes of its own (other ids in use,
    // undo steps, a deleted scene): the set's replace them, under its ids.
    Engine restored(manual_config());
    restored.prepare(48000.0, 64);
    for (int i = 0; i < 6; ++i) {
        (void)restored.clip_store().create({});
        (void)restored.create_scene();
    }
    REQUIRE(restored.edit_clip(2, ClipEdit::toggle(60, 0)));
    REQUIRE(restored.delete_scene(5));
    REQUIRE(restored.restore_set(s));
    CHECK(restored.capture_set() == s);
    CHECK(restored.clip_store().size() == 3);
    CHECK(restored.scene_store().order() == std::vector<SceneId>{c.drop, c.intro, s.scenes[2].id});
    CHECK(restored.clip_linked(c.bass));
    CHECK(restored.launch_quantize() == LaunchQuantize::beat);
    // The scenes point at the same clips.
    const auto intro = restored.scene_store().get(c.intro);
    REQUIRE(intro != nullptr);
    CHECK(intro->name() == "INTRO");
    CHECK(intro->slot(0) == c.kicks);
    CHECK(intro->slot(2) == c.bass);
    CHECK(restored.clip_store().get(intro->slot(0))->contents() == original.clip_store().get(c.kicks)->contents());
    CHECK(restored.clip_store().get(intro->slot(2))->contents() == original.clip_store().get(c.bass)->contents());
    CHECK(restored.clip_usage(c.kicks).scenes.size() == 2);
    // The undo history went with the old set.
    CHECK(restored.clip_history().undo_count(2) == 0);
    CHECK(restored.deleted_scenes() == 0);
    CHECK(restored.undo_delete_scene() == pun::engine::no_scene);

    // The audio thread sees them.
    render_seconds(restored, 0.05);
    CHECK(restored.scene_length_bars(c.intro) == 2); // AUTO: its longest clip
    CHECK(restored.scene_length_bars(c.drop) == 8);

    // Restoring it again keeps every version; new clips and scenes go on
    // past the set's ids.
    const auto version = restored.clip_store().get(c.kicks)->version();
    REQUIRE(restored.restore_set(s));
    CHECK(restored.clip_store().get(c.kicks)->version() == version);
    CHECK(restored.clip_store().create({}) > c.hats);
    CHECK(restored.create_scene() > s.scenes[2].id);

    // An empty set empties the stores.
    REQUIRE(restored.restore_set(SetState{}));
    CHECK(restored.clip_store().size() == 0);
    CHECK(restored.scene_store().size() == 0);
    CHECK(restored.capture_set() == SetState{});
}

TEST_CASE("restoring a set clamps its clips and scenes", "[sets]")
{
    SetState s;
    s.clips.resize(4);
    s.clips[0].id = 9;
    s.clips[0].contents.beats = 4000;
    s.clips[0].contents.notes = {ClipNote{200, 0, 10, 100, false}, ClipNote{60, 0, 10, 0, false}};
    s.clips[1].id = 0; // no id: dropped
    s.clips[2].id = 3;
    s.clips[3].id = 9; // a second 9: dropped
    s.clips[3].contents.name = "SECOND";
    s.scenes.resize(4);
    s.scenes[0].id = 4;
    s.scenes[0].contents.slots = {9, 5, 3}; // no clip 5
    s.scenes[0].contents.beats = 3996;
    s.scenes[1].id = pun::engine::set_id_max + 1u; // out of range: dropped
    s.scenes[2].id = 2;
    s.scenes[2].contents.slots.resize(pun::engine::set_tracks_max + 5);
    s.scenes[3].id = 4; // a second 4: dropped
    s.transport.launch_quantize = LaunchQuantize::project;
    pun::engine::clamp_set_state(s);

    REQUIRE(s.clips.size() == 2);
    CHECK(s.clips[0].id == 3); // sorted by id
    CHECK(s.clips[0].contents.name == "CLIP_003");
    CHECK(s.clips[1].id == 9);
    CHECK(s.clips[1].contents.name == "CLIP_009");
    CHECK(s.clips[1].contents.beats == ClipContents::max_beats);
    REQUIRE(s.clips[1].contents.notes.size() == 1); // pitch 200 dropped
    CHECK(s.clips[1].contents.notes[0].velocity == 1);
    REQUIRE(s.scenes.size() == 2);
    CHECK(s.scenes[0].id == 4);
    CHECK(s.scenes[0].contents.name == "SCENE_004");
    CHECK(s.scenes[0].contents.slots == std::vector<ClipId>{9, 0, 3});
    CHECK(s.scenes[0].contents.beats == SceneContents::max_beats);
    CHECK(s.scenes[1].contents.slots.size() == pun::engine::set_tracks_max);
    CHECK(s.transport.launch_quantize == LaunchQuantize::bar);

    // An engine fits the slots to its tracks.
    Engine engine;
    REQUIRE(engine.restore_set(s));
    const auto scene = engine.scene_store().get(4);
    REQUIRE(scene != nullptr);
    CHECK(scene->slot_count() == engine.track_count());
    CHECK(scene->slot(0) == 9);
    CHECK(scene->slot(2) == 3);
}

TEST_CASE("opening a set stops what plays", "[sets]")
{
    Engine engine(manual_config());
    prepare_sounds(engine);
    ClipContents other;
    other.notes = {ClipNote{62, 0, 960, 100, false}};
    const ClipId id = engine.clip_store().create(other);
    SceneContents sc;
    sc.slots = {id, id, id};
    const SceneId playing = engine.create_scene(sc);
    REQUIRE(engine.launch_scene(playing, LaunchQuantize::immediate));
    transport(engine, TransportAction::start);
    render_seconds(engine, 0.5);
    REQUIRE(engine.track_clip(0).playing == id);
    REQUIRE(engine.scene_launch_state().playing == playing);

    Engine source(manual_config());
    source.prepare(48000.0, 64);
    (void)make_clips(source);
    const SetState s = source.capture_set();
    REQUIRE(engine.restore_set(s));
    render_seconds(engine, 0.1);
    for (std::size_t t = 0; t < engine.track_count(); ++t) {
        CHECK(engine.track_clip(t).playing == pun::engine::no_clip);
        CHECK(engine.track_clip(t).pending == pun::engine::no_clip);
    }
    CHECK(engine.scene_launch_state().playing == pun::engine::no_scene);
    CHECK_FALSE(engine.scene_launch_state().waiting());
    render_seconds(engine, 4.0); // no follow action launches anything
    CHECK(engine.track_clip(0).playing == pun::engine::no_clip);

    // Opened while stopped: nothing waits for PLAY either.
    REQUIRE(engine.launch_scene(s.scenes[0].id));
    render_seconds(engine, 0.1);
    transport(engine, TransportAction::stop);
    render_seconds(engine, 0.1);
    REQUIRE(engine.track_clip(0).current() != pun::engine::no_clip); // parked, waiting for PLAY
    REQUIRE(engine.restore_set(s));
    render_seconds(engine, 0.1);
    transport(engine, TransportAction::start);
    render_seconds(engine, 0.5);
    for (std::size_t t = 0; t < engine.track_count(); ++t) {
        CHECK(engine.track_clip(t).current() == pun::engine::no_clip);
    }
    CHECK(engine.capture_set() == s);
}

TEST_CASE("a restored set's clips and scenes play as the original's do", "[sets]")
{
    const auto run = [](Engine& engine, SceneId scene) {
        REQUIRE(engine.launch_scene(scene));
        transport(engine, TransportAction::start);
        std::vector<float> out, l(64), r(64);
        float* outputs[] = {l.data(), r.data()};
        for (int i = 0; i < 10500; ++i) { // 14 s: INTRO (AUTO: 2 bars, 4 s) loops
            engine.render(outputs, 2, 64);
            out.insert(out.end(), l.begin(), l.end());
            out.insert(out.end(), r.begin(), r.end());
        }
        return out;
    };

    Engine original(manual_config());
    prepare_sounds(original);
    const ClipSetup c = make_clips(original, 62);

    Engine restored(manual_config());
    prepare_sounds(restored);
    REQUIRE(restored.restore_set(original.capture_set()));
    CHECK(restored.capture_set() == original.capture_set());

    const auto a = run(original, c.intro);
    const auto b = run(restored, c.intro);
    REQUIRE(a.size() == b.size());
    float peak = 0.0f;
    for (const float v : a) {
        peak = std::max(peak, std::abs(v));
    }
    CHECK(peak > 0.1f); // the clips play
    CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
    CHECK(original.scene_launch_state().playing == c.intro); // INTRO plays on: no follow action (ADR 0170)
    CHECK(restored.scene_launch_state().playing == c.intro);
}

TEST_CASE("edits to clips and scenes bump the set revision; the same value again doesn't", "[sets]")
{
    Engine engine(manual_config());
    engine.prepare(48000.0, 64);
    auto rev = engine.set_revision();
    const auto bumped = [&] {
        const auto now = engine.set_revision();
        const bool changed = now != rev;
        rev = now;
        return changed;
    };

    const ClipId clip = engine.clip_store().create({});
    CHECK(bumped());
    REQUIRE(engine.edit_clip(clip, ClipEdit::toggle(60, 2)));
    CHECK(bumped());
    REQUIRE(engine.edit_clip(clip, ClipEdit::velocity_of(60, 2, 77)));
    CHECK(bumped());
    (void)engine.edit_clip(clip, ClipEdit::velocity_of(60, 2, 77)); // unchanged
    CHECK_FALSE(bumped());
    REQUIRE(engine.edit_clip(clip, ClipEdit::accent_of(60, 2, true)));
    CHECK(bumped());
    ClipContents contents = engine.clip_store().get(clip)->contents();
    REQUIRE(engine.clip_store().update(clip, contents)); // a new version, the same contents
    CHECK_FALSE(bumped());
    contents.step = StepLength::eighth; // the STEP view
    REQUIRE(engine.edit_clip_contents(clip, contents));
    CHECK(bumped());
    REQUIRE(engine.undo_clip(clip));
    CHECK(bumped());
    REQUIRE(engine.set_clip_linked(clip, true));
    CHECK(bumped());
    REQUIRE(engine.set_clip_linked(clip, true));
    CHECK_FALSE(bumped());
    engine.set_launch_quantize(LaunchQuantize::beat);
    CHECK(bumped());
    engine.set_launch_quantize(LaunchQuantize::beat);
    CHECK_FALSE(bumped());

    const SceneId a = engine.create_scene();
    CHECK(bumped());
    const SceneId b = engine.create_scene();
    CHECK(bumped());
    REQUIRE(engine.set_scene_slot(a, 1, clip));
    CHECK(bumped());
    CHECK_FALSE(engine.set_scene_slot(a, 1, clip)); // unchanged
    CHECK_FALSE(bumped());
    SceneContents sc = engine.scene_store().get(a)->contents();
    sc.beats = 16;
    REQUIRE(engine.edit_scene(a, sc));
    CHECK(bumped());
    REQUIRE(engine.move_scene(b, 0));
    CHECK(bumped());
    REQUIRE(engine.move_scene(b, 0)); // where it is
    CHECK_FALSE(bumped());
    REQUIRE(engine.duplicate_scene(a) != pun::engine::no_scene);
    CHECK(bumped());
    REQUIRE(engine.delete_scene(b));
    CHECK(bumped());
    REQUIRE(engine.undo_delete_scene() == b);
    CHECK(bumped());

    // Playing them changes nothing.
    REQUIRE(engine.launch_scene(a));
    transport(engine, TransportAction::start);
    render_seconds(engine, 0.5);
    CHECK_FALSE(bumped());

    // Restoring what the engine holds changes nothing; another set does.
    REQUIRE(engine.restore_set(engine.capture_set()));
    CHECK_FALSE(bumped());
    SetState other = engine.capture_set();
    other.clips[0].contents.notes[0].velocity = 12;
    REQUIRE(engine.restore_set(other));
    CHECK(bumped());
    other.scenes.pop_back();
    REQUIRE(engine.restore_set(other));
    CHECK(bumped());
    REQUIRE(engine.restore_set(other));
    CHECK_FALSE(bumped());

    REQUIRE(engine.clip_store().remove(clip));
    CHECK(bumped());
}

TEST_CASE("+ ADD LAST's length is set state: captured, restored, marks the set changed (issue #372)", "[sets][clips]")
{
    Engine e;
    CHECK(e.add_last_bars() == 2);
    CHECK(e.capture_set().transport.add_last_bars == 2);
    const auto rev = e.set_revision();
    e.set_add_last_bars(8);
    CHECK(e.add_last_bars() == 8);
    CHECK(e.set_revision() != rev);
    const auto rev8 = e.set_revision();
    e.set_add_last_bars(8); // no change: no bump
    CHECK(e.set_revision() == rev8);
    e.set_add_last_bars(3); // not a length: 2
    CHECK(e.add_last_bars() == 2);
    e.set_add_last_bars(4);
    const SetState s = e.capture_set();
    CHECK(s.transport.add_last_bars == 4);

    Engine restored;
    REQUIRE(restored.restore_set(s));
    CHECK(restored.add_last_bars() == 4);
    // A default set (an older one, read) puts it back to 2.
    REQUIRE(restored.restore_set(SetState{}));
    CHECK(restored.add_last_bars() == 2);

    SetState odd;
    odd.transport.add_last_bars = 5;
    pun::engine::clamp_set_state(odd);
    CHECK(odd.transport.add_last_bars == 2);
}
