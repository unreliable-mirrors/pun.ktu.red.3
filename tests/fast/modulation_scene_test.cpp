// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The SCENE modulator (issue #258, ADR 0303): one value per scene (or
// unset: DEFAULT), the current scene being the last launched one from the
// frame its launch takes effect on. A SCENE button and the song chain count;
// single clips don't; STOP ALL, the transport stopping and every clip having
// stopped leave no current scene (DEFAULT). SMOOTH glides linearly. The
// table follows scene edits, round-trips through a set and an export
// renders with it. A modulator's value in a sub-block is its value at the
// sub-block's first frame: the engine cases render 32-frame blocks, so each
// block's output is its first frame's.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/export_render.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/scene.hpp>
#include <pun/engine/set_state.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

using Catch::Approx;
using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;
constexpr std::int64_t bar = 96000; // 120 BPM, 4/4: 3000 blocks of 32

constexpr std::size_t at(SceneModSetting s)
{
    return static_cast<std::size_t>(s);
}

ModulatorSettings scene_mod(float default_value, float smooth_ms = 0.0f)
{
    ModulatorSettings s = default_modulator_settings(ModType::scene);
    s.values[at(SceneModSetting::default_value)] = default_value;
    s.values[at(SceneModSetting::smooth_ms)] = smooth_ms;
    return s;
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

ClipContents held_bar(std::uint8_t pitch)
{
    ClipContents c;
    c.beats = 4;
    ClipNote n;
    n.pitch = pitch;
    n.start = 0;
    n.length = 3840;
    n.velocity = 100;
    c.notes.push_back(n);
    return c;
}

SceneContents scene_of(std::vector<ClipId> slots)
{
    SceneContents s;
    s.slots = std::move(slots);
    s.beats = 4;
    return s;
}

constexpr float def = 0.1f;   // DEFAULT
constexpr float val_a = 0.6f; // scene A's value
constexpr float val_b = 0.9f; // scene B's value (C: unset)

// An engine with three scenes and a SCENE modulator on M1: A plays tracks 0
// and 1, B track 0, C track 1 (unset). Rendered 32 frames at a time; each
// block's M1 output and current scene, and the events, are kept.
struct Rig {
    Engine engine{manual_config()};
    ClipId c0 = no_clip;
    ClipId c1 = no_clip;
    ClipId c2 = no_clip;
    SceneId a = no_scene;
    SceneId b = no_scene;
    SceneId c = no_scene;
    std::int64_t frame = 0;
    std::vector<float> out;
    std::vector<SceneId> scene;
    std::vector<Event> events;

    explicit Rig(float smooth_ms = 0.0f)
    {
        engine.prepare(rate, 512);
        c0 = engine.clip_store().create(held_bar(60));
        c1 = engine.clip_store().create(held_bar(62));
        c2 = engine.clip_store().create(held_bar(64));
        a = engine.create_scene(scene_of({c0, c1}));
        b = engine.create_scene(scene_of({c0}));
        c = engine.create_scene(scene_of({no_clip, c1}));
        REQUIRE(engine.set_modulator(0, scene_mod(def, smooth_ms)) == ModResult::ok);
        REQUIRE(engine.set_modulator_scene_value(0, a, val_a) == ModResult::ok);
        REQUIRE(engine.set_modulator_scene_value(0, b, val_b) == ModResult::ok);
    }

    void block()
    {
        float l[32];
        float r[32];
        float* outputs[] = {l, r};
        engine.render(nullptr, 0, outputs, 2, 32);
        out.push_back(engine.modulator_output(0));
        scene.push_back(engine.modulator_scene());
        Event e{};
        while (engine.pop_event(e)) {
            events.push_back(e);
        }
        frame += 32;
    }

    void run(std::int64_t frames)
    {
        for (const std::int64_t end = frame + frames; frame < end;) {
            block();
        }
    }

    // Renders until an event matching `match` is out; its frame.
    std::int64_t run_until(const std::function<bool(const Event&)>& match, std::int64_t limit = 4 * bar)
    {
        std::size_t seen = events.size();
        for (const std::int64_t end = frame + limit; frame < end;) {
            block();
            for (; seen < events.size(); ++seen) {
                if (match(events[seen])) {
                    return events[seen].sample_time;
                }
            }
        }
        FAIL_CHECK("no such event");
        return -1;
    }

    std::int64_t scene_event(SceneId s, SceneLaunchKind kind)
    {
        return run_until([&](const Event& e) {
            return e.type == EventType::scene_launch && e.payload.scene_launch.scene == s &&
                   e.payload.scene_launch.kind == kind;
        });
    }

    std::int64_t clip_event(std::size_t track, ClipLaunchKind kind)
    {
        return run_until([&](const Event& e) {
            return e.type == EventType::clip_launch && e.payload.clip_launch.track == track &&
                   e.payload.clip_launch.kind == kind;
        });
    }

    // The output of the block that starts at frame f (its first frame's).
    [[nodiscard]] float at_frame(std::int64_t f) const { return out[static_cast<std::size_t>(f / 32)]; }
    [[nodiscard]] SceneId scene_at(std::int64_t f) const { return scene[static_cast<std::size_t>(f / 32)]; }

    void start()
    {
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start, 0, false)));
    }
    void stop()
    {
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::stop, 0, false)));
    }
};

// A switch to `value` exactly at frame t (on a block's first frame).
void switches_at(const Rig& rig, std::int64_t t, float before, float after, SceneId scene)
{
    INFO("frame " << t);
    REQUIRE(t % 32 == 0);
    REQUIRE(t >= 32);
    CHECK(rig.at_frame(t - 32) == before);
    CHECK(rig.at_frame(t) == after);
    CHECK(rig.scene_at(t) == scene);
}

// The matrix alone, M1 on track 0's Level at FROM 0, TO 1: the sums are its
// output.
struct MatrixRig {
    ModMatrix matrix;
    ModSceneTable table;
    std::size_t level = 0;

    explicit MatrixRig(const ModulatorSettings& m1)
    {
        matrix.init(2);
        ModBank bank;
        const ModParamIndex index(2);
        ModRequest r;
        r.op = ModOp::set_modulator;
        r.modulator = 0;
        r.settings = m1;
        REQUIRE(bank.apply(r, index) == ModResult::ok);
        ModRequest x;
        x.op = ModOp::assign;
        x.modulator = 0;
        x.assignment.target = channel_address(0, ChannelParam::level);
        x.assignment.from = 0.0f;
        x.assignment.to = 1.0f;
        REQUIRE(bank.apply(x, index) == ModResult::ok);
        matrix.prepare(rate, 512, bank);
        level = matrix.index().channel(0, ChannelParam::level);
    }

    // One block of `frames`; a scene change at `change_at` (if any). The
    // block's sums, one per sub-block.
    std::vector<float> block(std::uint32_t frames, std::optional<std::pair<std::uint32_t, std::uint32_t>> change = {})
    {
        matrix.begin_block(frames, 0);
        matrix.set_scene_table(&table);
        if (change) {
            matrix.advance(change->second);
            matrix.scene_change(change->first, change->second);
        }
        matrix.advance(frames);
        const float* o = matrix.offsets(level);
        REQUIRE(o != nullptr);
        std::vector<float> sums(o, o + matrix.sub_blocks());
        matrix.end_block();
        return sums;
    }
};

} // namespace

TEST_CASE("scene modulator: settings default, clamp and are targets", "[modulation][scene]")
{
    const ModulatorSettings d = default_modulator_settings(ModType::scene);
    CHECK(d.type == ModType::scene);
    CHECK(d.values[at(SceneModSetting::default_value)] == 0.0f);
    CHECK(d.values[at(SceneModSetting::smooth_ms)] == 0.0f);
    CHECK(default_mod_range(ModType::scene) == ModRange{0.0f, 0.25f});
    const auto clamp = [](SceneModSetting s, float x) {
        REQUIRE(clamp_modulator_setting(ModType::scene, at(s), x));
        return x;
    };
    CHECK(clamp(SceneModSetting::default_value, 1.5f) == 1.0f);
    CHECK(clamp(SceneModSetting::default_value, -0.5f) == 0.0f);
    CHECK(clamp(SceneModSetting::smooth_ms, 9000.0f) == scene_smooth_max_ms);
    CHECK(clamp(SceneModSetting::smooth_ms, 42.0f) == 42.0f);
    // Both are targets (ADR 0145): DEFAULT linear 0..1, SMOOTH a log time.
    const ModParamSpec* dv = modulator_setting_mod_spec(ModType::scene, at(SceneModSetting::default_value));
    const ModParamSpec* sm = modulator_setting_mod_spec(ModType::scene, at(SceneModSetting::smooth_ms));
    REQUIRE(dv != nullptr);
    REQUIRE(sm != nullptr);
    CHECK(dv->curve == ModCurve::linear);
    CHECK(sm->curve == ModCurve::log);
    CHECK(modulator_setting_mod_spec(ModType::scene, 2) == nullptr);
    CHECK(set_modulator_setting_count(ModType::scene) == 2);

    // Another modulator's LFO on DEFAULT is accepted, as on any setting.
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    REQUIRE(engine.set_modulator(0, scene_mod(0.5f)) == ModResult::ok);
    REQUIRE(engine.set_modulator(1, default_modulator_settings(ModType::lfo)) == ModResult::ok);
    ModAssignment x;
    x.modulator = 1;
    x.target = modulator_setting_address(0, at(SceneModSetting::default_value));
    x.from = -0.25f;
    x.to = 0.25f;
    CHECK(engine.assign_modulation(x) == ModResult::ok);
    x.target = modulator_setting_address(0, at(SceneModSetting::smooth_ms));
    CHECK(engine.assign_modulation(x) == ModResult::ok);
}

TEST_CASE("scene modulator: the per-scene value calls", "[modulation][scene]")
{
    Rig rig;
    Engine& e = rig.engine;
    CHECK(e.modulator_scene_value(0, rig.a) == val_a);
    CHECK(e.modulator_scene_value(0, rig.c) == std::nullopt); // unset
    CHECK(e.modulator_scene_values(0).size() == 2);
    CHECK(e.set_modulator_scene_value(0, rig.c, 1.7f) == ModResult::ok); // clamped
    CHECK(e.modulator_scene_value(0, rig.c) == 1.0f);
    CHECK(e.unset_modulator_scene_value(0, rig.c) == ModResult::ok);
    CHECK(e.unset_modulator_scene_value(0, rig.c) == ModResult::not_found);
    CHECK(e.modulator_scene_value(0, rig.c) == std::nullopt);
    // Refused: not a SCENE modulator, out of range, no such scene, NaN.
    CHECK(e.set_modulator_scene_value(1, rig.a, 0.5f) == ModResult::invalid);
    CHECK(e.set_modulator_scene_value(modulator_count, rig.a, 0.5f) == ModResult::invalid);
    CHECK(e.set_modulator_scene_value(0, 999, 0.5f) == ModResult::invalid);
    CHECK(e.set_modulator_scene_value(0, no_scene, 0.5f) == ModResult::invalid);
    CHECK(e.set_modulator_scene_value(0, rig.a, std::nanf("")) == ModResult::invalid);
    CHECK(e.unset_modulator_scene_value(1, rig.a) == ModResult::invalid);
    CHECK(e.modulator_scene_values(modulator_count).empty());
    // Each change is a set change; the same value again isn't.
    const auto rev = e.set_revision();
    CHECK(e.set_modulator_scene_value(0, rig.a, val_a) == ModResult::ok);
    CHECK(e.set_revision() == rev);
    CHECK(e.set_modulator_scene_value(0, rig.a, 0.3f) == ModResult::ok);
    CHECK(e.set_revision() != rev);
    // Another type, or cleared: the values go.
    REQUIRE(e.set_modulator(0, scene_mod(0.2f, 10.0f)) == ModResult::ok); // SCENE again: kept
    CHECK(e.modulator_scene_values(0).size() == 2);
    REQUIRE(e.set_modulator(0, default_modulator_settings(ModType::lfo)) == ModResult::ok);
    CHECK(e.modulator_scene_values(0).empty());
    REQUIRE(e.set_modulator(0, scene_mod(0.2f)) == ModResult::ok);
    REQUIRE(e.set_modulator_scene_value(0, rig.a, 0.5f) == ModResult::ok);
    REQUIRE(e.clear_modulator(0) == ModResult::ok);
    CHECK(e.modulator_scene_values(0).empty());
}

TEST_CASE("scene modulator: scene launches switch the value on the launch frame; single clips don't",
          "[modulation][scene][engine]")
{
    Rig rig;
    rig.run(3200);
    CHECK(rig.out.back() == def); // no scene yet: DEFAULT
    CHECK(rig.scene.back() == no_scene);

    // A, with PLAY: on the transport's first frame.
    REQUIRE(rig.engine.launch_scene(rig.a, LaunchQuantize::bar));
    rig.start();
    const std::int64_t ta = rig.scene_event(rig.a, SceneLaunchKind::started);
    switches_at(rig, ta, def, val_a, rig.a);

    // B on the next bar line: A's value up to it.
    rig.run(bar / 2);
    REQUIRE(rig.engine.launch_scene(rig.b, LaunchQuantize::bar));
    const std::int64_t tb = rig.scene_event(rig.b, SceneLaunchKind::started);
    CHECK(tb == ta + bar);
    switches_at(rig, tb, val_a, val_b, rig.b);

    // A single clip launched on track 2, and B's own clip stopped: B is
    // still the current scene while a clip plays.
    REQUIRE(rig.engine.launch_clip(2, rig.c2, LaunchQuantize::bar));
    const std::int64_t tc = rig.clip_event(2, ClipLaunchKind::started);
    REQUIRE(rig.engine.launch_stop(0, LaunchQuantize::bar));
    const std::int64_t ts = rig.clip_event(0, ClipLaunchKind::stopped);
    rig.run(bar / 4);
    for (std::int64_t f = tb; f < rig.frame; f += 32) {
        INFO("frame " << f);
        REQUIRE(rig.at_frame(f) == val_b);
        REQUIRE(rig.scene_at(f) == rig.b);
    }
    CHECK(tc > tb);
    CHECK(ts > tc);

    // The last clip stopped: no current scene, DEFAULT from that frame.
    REQUIRE(rig.engine.launch_stop(2, LaunchQuantize::bar));
    const std::int64_t tl = rig.clip_event(2, ClipLaunchKind::stopped);
    switches_at(rig, tl, val_b, def, no_scene);

    // C has no value of its own: DEFAULT, C current. Then A again.
    REQUIRE(rig.engine.launch_scene(rig.c, LaunchQuantize::bar));
    const std::int64_t tcc = rig.scene_event(rig.c, SceneLaunchKind::started);
    CHECK(rig.at_frame(tcc) == def);
    CHECK(rig.scene_at(tcc) == rig.c);
    REQUIRE(rig.engine.launch_scene(rig.a, LaunchQuantize::beat));
    const std::int64_t ta2 = rig.scene_event(rig.a, SceneLaunchKind::started);
    switches_at(rig, ta2, def, val_a, rig.a);

    // STOP ALL: DEFAULT where it lands.
    REQUIRE(rig.engine.stop_all(LaunchQuantize::bar));
    const std::int64_t tstop = rig.scene_event(rig.a, SceneLaunchKind::stopped);
    switches_at(rig, tstop, val_a, def, no_scene);
    rig.run(bar / 4);
    CHECK(rig.out.back() == def);
    CHECK(rig.engine.modulator_scene() == no_scene);
}

TEST_CASE("scene modulator: the transport stopping gives DEFAULT; the scene starting again gives its value",
          "[modulation][scene][engine]")
{
    Rig rig;
    rig.run(320);
    REQUIRE(rig.engine.launch_scene(rig.b, LaunchQuantize::bar));
    rig.start();
    const std::int64_t tb = rig.scene_event(rig.b, SceneLaunchKind::started);
    switches_at(rig, tb, def, val_b, rig.b);
    rig.run(bar / 3);
    rig.stop(); // at the next block's first frame
    const std::int64_t stop_at = rig.frame;
    rig.block();
    CHECK(rig.at_frame(stop_at - 32) == val_b);
    CHECK(rig.at_frame(stop_at) == def);
    CHECK(rig.scene_at(stop_at) == no_scene);
    rig.run(3200);
    CHECK(rig.out.back() == def);
    // PLAY again: the parked scene starts with the transport, and counts.
    rig.start();
    const std::int64_t again = rig.scene_event(rig.b, SceneLaunchKind::started);
    switches_at(rig, again, def, val_b, rig.b);
}

TEST_CASE("scene modulator: the song chain's steps switch the value on their bar lines", "[modulation][scene][engine]")
{
    Rig rig;
    REQUIRE(rig.engine.append_chain_step(rig.a, 1, 1));
    REQUIRE(rig.engine.append_chain_step(rig.c, 1, 1));
    REQUIRE(rig.engine.append_chain_step(rig.b, 2, 1));
    rig.run(320);
    REQUIRE(rig.engine.play_chain(0));
    const std::int64_t ta = rig.scene_event(rig.a, SceneLaunchKind::started);
    switches_at(rig, ta, def, val_a, rig.a);
    const std::int64_t tc = rig.scene_event(rig.c, SceneLaunchKind::started);
    CHECK(tc == ta + bar);
    switches_at(rig, tc, val_a, def, rig.c);
    const std::int64_t tb = rig.scene_event(rig.b, SceneLaunchKind::started);
    CHECK(tb == tc + bar);
    switches_at(rig, tb, def, val_b, rig.b);
    // B's two bars, then the chain ends and the transport stops: DEFAULT.
    rig.run(2 * bar + 3200);
    CHECK(rig.at_frame(tb + 2 * bar - 32) == val_b);
    CHECK(rig.out.back() == def);
    CHECK(rig.scene.back() == no_scene);
}

TEST_CASE("scene modulator: SMOOTH glides linearly from the launch frame", "[modulation][scene][engine]")
{
    Rig rig(100.0f); // 4800 frames
    rig.run(320);
    REQUIRE(rig.engine.launch_scene(rig.a, LaunchQuantize::bar));
    rig.start();
    const std::int64_t ta = rig.scene_event(rig.a, SceneLaunchKind::started);
    rig.run(bar / 2);
    REQUIRE(rig.engine.launch_scene(rig.b, LaunchQuantize::bar));
    const std::int64_t tb = rig.scene_event(rig.b, SceneLaunchKind::started);
    rig.run(bar / 2);
    const auto glide = [](float from, float to, std::int64_t t) {
        return t >= 4800 ? static_cast<double>(to)
                         : static_cast<double>(from) + (static_cast<double>(to) - from) * static_cast<double>(t) / 4800.0;
    };
    for (std::int64_t f = ta; f < ta + 6000; f += 32) {
        INFO("frame " << f);
        REQUIRE(rig.at_frame(f) == Approx(glide(def, val_a, f - ta)).margin(1e-5));
    }
    for (std::int64_t f = tb - 64; f < tb + 6000; f += 32) {
        INFO("frame " << f);
        REQUIRE(rig.at_frame(f) == Approx(f < tb ? val_a : glide(val_a, val_b, f - tb)).margin(1e-5));
    }
    // STOP ALL glides to DEFAULT too.
    REQUIRE(rig.engine.stop_all(LaunchQuantize::bar));
    const std::int64_t ts = rig.scene_event(rig.b, SceneLaunchKind::stopped);
    rig.run(6000);
    for (std::int64_t f = ts; f < ts + 6000; f += 32) {
        INFO("frame " << f);
        REQUIRE(rig.at_frame(f) == Approx(glide(val_b, def, f - ts)).margin(1e-5));
    }
}

TEST_CASE("scene modulator: a change mid sub-block is heard from the next one; table and DEFAULT edits from the next "
          "sub-block",
          "[modulation][scene]")
{
    MatrixRig rig(scene_mod(0.2f));
    rig.table.values[0] = {{5, 0.8f}, {9, 0.4f}};
    CHECK(rig.block(128) == std::vector<float>{0.2f, 0.2f, 0.2f, 0.2f});
    // Scene 5 at frame 40: sub-block 1 already ran; heard from sub-block 2.
    CHECK(rig.block(128, std::make_pair(5u, 40u)) == std::vector<float>{0.2f, 0.2f, 0.8f, 0.8f});
    CHECK(rig.matrix.scene() == 5);
    // On a sub-block's first frame: from it.
    CHECK(rig.block(128, std::make_pair(9u, 64u)) == std::vector<float>{0.8f, 0.8f, 0.4f, 0.4f});
    // An unset scene: DEFAULT. None: DEFAULT.
    CHECK(rig.block(64, std::make_pair(3u, 0u)) == std::vector<float>{0.2f, 0.2f});
    CHECK(rig.block(64, std::make_pair(5u, 0u)) == std::vector<float>{0.8f, 0.8f});
    // A new table (a value set from the controls) is heard at once.
    rig.table.values[0] = {{5, 0.3f}};
    CHECK(rig.block(64) == std::vector<float>{0.3f, 0.3f});
    CHECK(rig.block(64, std::make_pair(0u, 0u)) == std::vector<float>{0.2f, 0.2f});
    // A new DEFAULT, with no scene: from the next sub-block.
    ModRequest r;
    r.op = ModOp::set_setting;
    r.modulator = 0;
    r.setting = static_cast<std::uint8_t>(at(SceneModSetting::default_value));
    r.value = 0.7f;
    rig.matrix.apply(r);
    CHECK(rig.block(64) == std::vector<float>{0.7f, 0.7f});

    // SMOOTH from a launch mid sub-block: the glide starts at the launch's
    // frame (1 ms: 48 frames).
    MatrixRig glide(scene_mod(0.0f, 1.0f));
    glide.table.values[0] = {{5, 0.96f}};
    const std::vector<float> g = glide.block(128, std::make_pair(5u, 8u));
    REQUIRE(g.size() == 4);
    CHECK(g[0] == 0.0f);
    CHECK(g[1] == Approx(0.96 * 24.0 / 48.0).margin(1e-6)); // frame 32: 24 frames in
    CHECK(g[2] == Approx(0.96).margin(1e-6));               // frame 64: landed
}

TEST_CASE("scene modulator: values follow scene edits", "[modulation][scene][engine]")
{
    Rig rig;
    Engine& e = rig.engine;
    REQUIRE(e.set_modulator(3, scene_mod(0.0f)) == ModResult::ok);
    REQUIRE(e.set_modulator_scene_value(3, rig.b, 0.25f) == ModResult::ok);

    // Duplicated: the copy takes the original's values (both modulators).
    const SceneId copy = e.duplicate_scene(rig.b);
    REQUIRE(copy != no_scene);
    CHECK(e.modulator_scene_value(0, copy) == val_b);
    CHECK(e.modulator_scene_value(3, copy) == 0.25f);
    const SceneId copy_c = e.duplicate_scene(rig.c); // unset stays unset
    CHECK(e.modulator_scene_value(0, copy_c) == std::nullopt);

    // Moved and cleared: kept.
    REQUIRE(e.move_scene(rig.a, 3));
    CHECK(e.modulator_scene_value(0, rig.a) == val_a);
    REQUIRE(e.edit_scene(rig.a, scene_of({no_clip, no_clip})).status == SceneEditStatus::done);
    CHECK(e.modulator_scene_value(0, rig.a) == val_a);

    // Deleted: gone (from both); the set's UNDO (its scenes and modulators
    // parts) brings it back.
    const auto scenes = e.capture_scenes();
    const auto modulators = e.capture_modulators();
    REQUIRE(e.delete_scene(rig.b));
    CHECK(e.modulator_scene_value(0, rig.b) == std::nullopt);
    CHECK(e.modulator_scene_value(3, rig.b) == std::nullopt);
    CHECK(e.modulator_scene_values(0).size() == 2); // A and the copy
    REQUIRE(e.restore_scenes(scenes));
    REQUIRE(e.restore_modulator_bank(modulators));
    CHECK(e.modulator_scene_value(0, rig.b) == val_b);
    CHECK(e.modulator_scene_value(3, rig.b) == 0.25f);

    // The audio thread hears the edits: the copy plays with B's value; a
    // deleted scene's value is gone where it plays on.
    rig.run(320);
    REQUIRE(e.launch_scene(copy, LaunchQuantize::bar));
    rig.start();
    const std::int64_t t = rig.scene_event(copy, SceneLaunchKind::started);
    switches_at(rig, t, def, val_b, copy);
    REQUIRE(e.delete_scene(copy));
    rig.run(3200);
    CHECK(rig.out.back() == def);
}

TEST_CASE("scene modulator: the values round-trip through a set; a set without them has none",
          "[modulation][scene][sets]")
{
    Rig rig;
    REQUIRE(rig.engine.set_modulator(5, scene_mod(0.4f, 25.0f)) == ModResult::ok);
    REQUIRE(rig.engine.set_modulator_scene_value(5, rig.c, 0.05f) == ModResult::ok);
    const SetState s = rig.engine.capture_set();
    CHECK(s.modulators.slots[0].type == ModType::scene);
    CHECK(s.modulators.scene_values[0] == std::vector<ModSceneValue>{{rig.a, val_a}, {rig.b, val_b}});
    CHECK(s.modulators.scene_values[5] == std::vector<ModSceneValue>{{rig.c, 0.05f}});

    Engine other(manual_config());
    other.prepare(rate, 512);
    REQUIRE(other.restore_set(s));
    CHECK(other.modulator_scene_value(0, rig.a) == val_a);
    CHECK(other.modulator_scene_value(0, rig.b) == val_b);
    CHECK(other.modulator_scene_value(5, rig.c) == 0.05f);
    CHECK(other.capture_set() == s);

    // Without them (an older set, or a sound's bank): every scene unset.
    SetState bare = s;
    for (auto& v : bare.modulators.scene_values) {
        v.clear();
    }
    REQUIRE(other.restore_set(bare));
    CHECK(other.modulator_scene_values(0).empty());
    CHECK(other.modulator_scene_values(5).empty());

    // A value naming a scene the set doesn't hold is dropped.
    SetState stray = s;
    stray.modulators.scene_values[0].push_back({rig.c + 100, 0.5f});
    clamp_set_state(stray);
    CHECK(stray.modulators.scene_values[0].size() == 2);
}

TEST_CASE("scene modulator: an export renders the scenes' values", "[modulation][scene][export]")
{
    // Track 0 holds a DC note; M1 (SCENE) pulls its Level down by its value:
    // A 0 (none), B 0.5. The chain plays A then B, a bar each (1 s at 240 BPM).
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 480000), 60,
                                                  pun::test::instant_envelope()));
    const ClipId dc = engine.clip_store().create(held_bar(60));
    const SceneId a = engine.create_scene(scene_of({dc}));
    const SceneId b = engine.create_scene(scene_of({dc}));
    REQUIRE(engine.append_chain_step(a, 1, 1));
    REQUIRE(engine.append_chain_step(b, 1, 1));
    REQUIRE(engine.set_modulator(0, scene_mod(0.0f)) == ModResult::ok);
    ModAssignment x;
    x.modulator = 0;
    x.target = channel_address(0, ChannelParam::level);
    x.from = 0.0f;
    x.to = -1.0f;
    REQUIRE(engine.assign_modulation(x) == ModResult::ok);
    REQUIRE(engine.set_modulator_scene_value(0, b, 0.5f) == ModResult::ok);
    SetState set = engine.capture_set();
    set.transport.tempo_bpm = 240.0;

    struct Sink final : ExportSink {
        bool write(const ExportBlock& block) override
        {
            left.insert(left.end(), block.master.left, block.master.left + block.frames);
            return true;
        }
        std::vector<float> left;
    };
    const auto render = [](const SetState& state) {
        ExportSettings s;
        s.range = ExportRange::song();
        s.tail = ExportTail::off();
        s.sample_rate = rate;
        s.pitch_range_semitones = 0;
        ExportRender exporter(state, s);
        Sink sink;
        const ExportResult r = exporter.run(sink);
        REQUIRE(r.status == ExportStatus::done);
        return sink.left;
    };
    const auto level = [](const std::vector<float>& v, std::size_t from, std::size_t to) {
        float p = 0.0f;
        for (std::size_t i = from; i < to && i < v.size(); ++i) {
            p = std::max(p, std::abs(v[i]));
        }
        return p;
    };
    const std::vector<float> with = render(set);
    REQUIRE(with.size() >= 96000);
    // The middle of each bar (past the channel's smoothing).
    const float bar_a = level(with, 24000, 40000);
    const float bar_b = level(with, 72000, 88000);
    CHECK(bar_a > 0.05f);
    CHECK(bar_b < 0.8f * bar_a);

    // Without B's value: both bars alike (DEFAULT 0).
    SetState flat = set;
    flat.modulators.scene_values[0].clear();
    const std::vector<float> without = render(flat);
    CHECK(level(without, 72000, 88000) == Approx(bar_a).margin(1e-4));
    CHECK(level(without, 24000, 40000) == Approx(bar_a).margin(1e-4));
    // And it repeats bit for bit.
    CHECK(render(set) == with);
}

TEST_CASE("scene modulator: launches, edits, the chain and stops don't allocate or lock",
          "[modulation][scene][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 48000), 60,
                                                      pun::test::instant_envelope()));
        const ClipId c0 = engine.clip_store().create(held_bar(60));
        const ClipId c1 = engine.clip_store().create(held_bar(62));
        std::vector<SceneId> scenes;
        for (int i = 0; i < 4; ++i) {
            scenes.push_back(engine.create_scene(scene_of({i % 2 == 0 ? c0 : no_clip, c1})));
        }
        REQUIRE(engine.append_chain_step(scenes[0], 1, 1));
        REQUIRE(engine.append_chain_step(scenes[1], 1, 1));
        for (std::uint8_t m = 0; m < 4; ++m) {
            REQUIRE(engine.set_modulator(m, scene_mod(0.1f * m, 5.0f * m)) == ModResult::ok);
            ModAssignment x;
            x.modulator = m;
            x.target = channel_address(0, static_cast<ChannelParam>(m % channel_param_count));
            x.from = 0.0f;
            x.to = 0.3f;
            REQUIRE(engine.assign_modulation(x) == ModResult::ok);
        }
        float l[512];
        float r[512];
        float* outputs[] = {l, r};
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start, 0, false)));
        for (int round = 0; round < 400; ++round) {
            const auto m = static_cast<std::size_t>(round % 4);
            const SceneId s = scenes[static_cast<std::size_t>(round) % scenes.size()];
            REQUIRE(engine.set_modulator_scene_value(m, s, static_cast<float>(round % 7) / 7.0f) == ModResult::ok);
            if (round % 11 == 3) {
                (void)engine.unset_modulator_scene_value(m, s);
            }
            if (round % 5 == 0) {
                REQUIRE(engine.launch_scene(s, round % 10 == 0 ? LaunchQuantize::immediate : LaunchQuantize::beat));
            }
            if (round % 37 == 20) {
                REQUIRE(engine.stop_all(LaunchQuantize::immediate));
            }
            if (round % 53 == 30) {
                REQUIRE(engine.launch_stop(0, LaunchQuantize::immediate));
                REQUIRE(engine.launch_stop(1, LaunchQuantize::immediate));
            }
            if (round == 100 || round == 300) {
                REQUIRE(engine.play_chain(0));
            }
            if (round % 97 == 60) {
                REQUIRE(engine.push_command(Command::make_transport(TransportAction::stop, 0, false)));
                REQUIRE(engine.push_command(Command::make_transport(TransportAction::start, 0, false)));
            }
            engine.render(nullptr, 0, outputs, 2, round % 3 == 0 ? 512u : 77u);
            Event e{};
            while (engine.pop_event(e)) {
            }
            (void)engine.modulator_scene();
        }
        CHECK(log.total() == 0);
    }
}
