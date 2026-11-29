// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The STEP modulator (issue #113, ADR 0064, 0141): 4, 8 or 16 step values
// played one after the other, each a 1/16, 1/8, 1/4, 1/2 or a bar of the
// grid, with an optional linear fixed-time glide between them. The playing
// step is floor((beat - anchor) / length) mod count, the anchor being the
// grid's origin (FREE) or the last scene launch (SCENE). A modulator's value
// in a sub-block is its value at the sub-block's first frame.
//
// Most cases drive the matrix directly: M1 on track 0's Level, UNI at depth
// 1, so the sub-block's sum is the modulator's value.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clock.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <set>
#include <vector>

using Catch::Approx;
using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;

void set(ModulatorSettings& s, StepSetting setting, float v)
{
    s.values[static_cast<std::size_t>(setting)] = v;
}

// Step i's value in these tests: all 16 apart.
float value_of(std::size_t i)
{
    return static_cast<float>(i + 1) / 17.0f;
}

ModulatorSettings step_mod(StepCount count, std::size_t length, float glide_ms,
                           StepRetrigger retrigger = StepRetrigger::free)
{
    ModulatorSettings s = default_modulator_settings(ModType::step);
    set(s, StepSetting::count, static_cast<float>(count));
    set(s, StepSetting::length, static_cast<float>(length));
    set(s, StepSetting::glide_ms, glide_ms);
    set(s, StepSetting::retrigger, static_cast<float>(retrigger));
    for (std::size_t i = 0; i < step_max_count; ++i) {
        s.values[step_value_setting(i)] = value_of(i);
    }
    return s;
}

GridState grid_at(double beat, double bpm)
{
    GridState g;
    g.tempo_bpm = g.next_tempo_bpm = bpm;
    g.beat_position = beat;
    g.frames_to_next_beat = 0;
    return g;
}

struct Sub {
    std::int64_t frame = 0;
    float value = 0.0f;
    double beat = 0.0; // the grid's beat at the sub-block's first frame, as the matrix reads it
    int step = -1;     // the playing step after the block (the last sub-block's)
};

// The matrix with M1 on track 0's Level, UNI at depth 1. The grid's beat runs
// on across blocks at each block's tempo.
struct Rig {
    ModMatrix matrix;
    std::size_t level = 0;
    std::int64_t frame = 0;
    double beat = 0.0;

    explicit Rig(const ModulatorSettings& m1, double start_beat = 0.0) : beat(start_beat)
    {
        matrix.init(2);
        ModBank bank;
        const ModParamIndex index(2);
        ModRequest r;
        r.op = ModOp::set_modulator;
        r.modulator = 0;
        r.settings = m1;
        REQUIRE(bank.apply(r, index) == ModResult::ok);
        ModRequest a;
        a.op = ModOp::assign;
        a.modulator = 0;
        a.assignment.target = channel_address(0, ChannelParam::level);
        a.assignment.from = 0.0f;
        a.assignment.to = 1.0f;
        REQUIRE(bank.apply(a, index) == ModResult::ok);
        matrix.prepare(rate, 512, bank);
        level = matrix.index().channel(0, ChannelParam::level);
    }

    void setting(std::size_t s, float v)
    {
        ModRequest r;
        r.op = ModOp::set_setting;
        r.modulator = 0;
        r.setting = static_cast<std::uint8_t>(s);
        r.value = v;
        matrix.apply(r);
    }

    // `scenes`: absolute frames of scene launches, in order.
    std::vector<Sub> run(std::int64_t total, std::vector<std::uint32_t> sizes,
                         const std::vector<std::int64_t>& scenes = {},
                         const std::function<double(std::int64_t)>& bpm_at = {})
    {
        std::vector<Sub> out;
        const std::int64_t end = frame + total;
        std::size_t next_scene = 0;
        for (std::size_t b = 0; frame < end; ++b) {
            const auto frames =
                static_cast<std::uint32_t>(std::min<std::int64_t>(sizes[b % sizes.size()], end - frame));
            const double bpm = bpm_at ? bpm_at(frame) : 120.0;
            const double slope = bpm / (60.0 * rate);
            matrix.begin_block(frames, 0);
            matrix.set_time(0, grid_at(beat, bpm));
            while (next_scene < scenes.size() && scenes[next_scene] < frame + frames) {
                const auto at = static_cast<std::uint32_t>(scenes[next_scene++] - frame);
                matrix.advance(at);
                matrix.set_time(at, grid_at(beat + at * slope, bpm));
                matrix.scene_launch(at);
            }
            matrix.advance(frames);
            const float* o = matrix.offsets(level);
            REQUIRE(o != nullptr);
            for (std::uint32_t k = 0; k < matrix.sub_blocks(); ++k) {
                const double at = static_cast<double>(k * mod_sub_block);
                out.push_back({frame + k * mod_sub_block, o[k], beat + at * slope, -1});
            }
            out.back().step = matrix.step_index(0);
            matrix.end_block();
            frame += frames;
            beat += frames * slope;
        }
        return out;
    }
};

const std::vector<std::vector<std::uint32_t>> block_sizes{{512}, {77}, {32, 500, 13, 128}};

std::int64_t step_of(double beat, double length, std::size_t count)
{
    const auto p = static_cast<std::int64_t>(std::floor(beat / length + 1e-9));
    const auto c = static_cast<std::int64_t>(count);
    return ((p % c) + c) % c;
}

// The glide's value `f` frames from the anchor: steps of `step_frames`, a
// glide of `glide` frames from where the last one had got to at each step.
double glided(double f, double step_frames, double glide, std::size_t count, std::int64_t first = 0)
{
    const auto c = static_cast<std::int64_t>(count);
    const auto v = [&](std::int64_t p) { return static_cast<double>(value_of(static_cast<std::size_t>(p % c))); };
    const auto last = static_cast<std::int64_t>(std::floor(f / step_frames + 1e-9));
    double from = v(first);
    double to = from;
    for (std::int64_t p = first + 1; p <= last; ++p) {
        from = step_frames < glide ? from + (to - from) * step_frames / glide : to;
        to = v(p);
    }
    const double t = f - static_cast<double>(last) * step_frames;
    return t < glide ? from + (to - from) * t / glide : to;
}

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

float render32(Engine& engine)
{
    float l[32];
    float r[32];
    float* outputs[] = {l, r};
    engine.render(nullptr, 0, outputs, 2, 32);
    Event e{};
    while (engine.pop_event(e)) {
    }
    float peak = 0.0f;
    for (const float x : l) {
        peak = std::max(peak, std::fabs(x));
    }
    return peak;
}


} // namespace

TEST_CASE("step: settings default and clamp; the lengths and the setting slots", "[modulation][step]")
{
    STATIC_REQUIRE(mod_setting_count == 20);
    const ModulatorSettings d = default_modulator_settings(ModType::step);
    const auto v = [&](StepSetting s) { return d.values[static_cast<std::size_t>(s)]; };
    CHECK(v(StepSetting::count) == static_cast<float>(StepCount::sixteen));
    CHECK(v(StepSetting::length) == 0.0f); // 1/16
    CHECK(v(StepSetting::glide_ms) == 0.0f);
    CHECK(v(StepSetting::retrigger) == static_cast<float>(StepRetrigger::free));
    for (std::size_t i = 0; i < step_max_count; ++i) {
        CHECK(d.values[step_value_setting(i)] == 0.0f);
    }
    CHECK(pun::engine::default_mod_range(ModType::step) == pun::engine::ModRange{-0.25f, 0.25f}); // ADR 0188: symmetric
    CHECK(step_value_setting(0) == 4);
    CHECK(step_value_setting(15) == 19);
    CHECK(step_count_of(StepCount::four) == 4);
    CHECK(step_count_of(StepCount::eight) == 8);
    CHECK(step_count_of(StepCount::sixteen) == 16);

    const auto clamp = [](std::size_t s, float x) {
        REQUIRE(clamp_modulator_setting(ModType::step, s, x));
        return x;
    };
    const auto at = [](StepSetting s) { return static_cast<std::size_t>(s); };
    CHECK(clamp(at(StepSetting::count), 7.0f) == 2.0f);
    CHECK(clamp(at(StepSetting::count), 0.6f) == 1.0f);
    CHECK(clamp(at(StepSetting::length), 9.0f) == 4.0f);
    CHECK(clamp(at(StepSetting::length), -1.0f) == 0.0f);
    CHECK(clamp(at(StepSetting::glide_ms), 9000.0f) == step_glide_max_ms);
    CHECK(clamp(at(StepSetting::glide_ms), 12.5f) == 12.5f);
    CHECK(clamp(at(StepSetting::retrigger), 3.0f) == 1.0f);
    CHECK(clamp(step_value_setting(0), 1.5f) == 1.0f);
    CHECK(clamp(step_value_setting(15), -0.5f) == 0.0f);
    CHECK(clamp(step_value_setting(7), 0.3f) == 0.3f);
    float x = 0.5f;
    CHECK_FALSE(clamp_modulator_setting(ModType::step, mod_setting_count, x));
    float nan = std::nanf("");
    CHECK_FALSE(clamp_modulator_setting(ModType::step, 0, nan));

    CHECK(step_length_beats(0, 4) == 0.25);
    CHECK(step_length_beats(1, 4) == 0.5);
    CHECK(step_length_beats(2, 4) == 1.0);
    CHECK(step_length_beats(3, 4) == 2.0);
    CHECK(step_length_beats(4, 3) == 3.0);

    // Through the engine: the last step value is a setting, one past is not.
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    REQUIRE(engine.set_modulator(0, step_mod(StepCount::four, 0, 0.0f)) == ModResult::ok);
    CHECK(engine.set_modulator_setting(0, step_value_setting(15), 0.75f) == ModResult::ok);
    CHECK(engine.modulation().modulator(0).values[step_value_setting(15)] == 0.75f);
    CHECK(engine.set_modulator_setting(0, mod_setting_count, 0.75f) == ModResult::invalid);
}

TEST_CASE("step: hard steps change exactly at the boundaries, every count and length, across tempo changes, at any "
          "block size",
          "[modulation][step]")
{
    const double tempos[] = {120.0, 97.3, 174.0, 60.0, 133.7};
    const auto bpm_at = [&](std::int64_t f) { return tempos[(f / 20000) % 5]; };
    for (const StepCount count : {StepCount::four, StepCount::eight, StepCount::sixteen}) {
        const std::size_t n = step_count_of(count);
        for (std::size_t length = 0; length < step_length_count; ++length) {
            for (const auto& sizes : block_sizes) {
                INFO("count " << n << ", length " << length << ", first block size " << sizes[0]);
                Rig rig(step_mod(count, length, 0.0f));
                CHECK_FALSE(rig.matrix.hears_notes());
                const double beats = step_length_beats(length, 4);
                std::set<std::int64_t> steps;
                const auto out = rig.run(400000, sizes, {}, bpm_at);
                for (const Sub& s : out) {
                    INFO("frame " << s.frame << ", beat " << s.beat);
                    const std::int64_t i = step_of(s.beat, beats, n);
                    steps.insert(i);
                    REQUIRE(s.value == value_of(static_cast<std::size_t>(i)));
                    if (s.step >= 0) {
                        REQUIRE(s.step == i);
                    }
                }
                // 400000 frames at these tempos: about 16 beats; every step
                // played, up to the number of steps that fit.
                const auto fit = static_cast<std::size_t>(std::floor(out.back().beat / beats + 1e-9)) + 1;
                CHECK(out.back().beat > 15.0);
                CHECK(steps.size() == std::min(n, fit));
            }
        }
    }
}

TEST_CASE("step: the glide starts at each boundary's frame, and is cut short by the next step", "[modulation][step]")
{
    // 1/16 at 120 BPM: 6000 frames. 50 ms: 2400 frames (lands); 200 ms: 9600
    // (each step starts from where the last glide had got to).
    for (const float glide_ms : {50.0f, 200.0f}) {
        for (const auto& sizes : block_sizes) {
            INFO("glide " << glide_ms << " ms, first block size " << sizes[0]);
            Rig rig(step_mod(StepCount::four, 0, glide_ms));
            for (const Sub& s : rig.run(80000, sizes)) {
                INFO("frame " << s.frame);
                REQUIRE(s.value == Approx(glided(static_cast<double>(s.frame), 6000.0, glide_ms * 48.0, 4))
                                       .margin(1e-5));
            }
        }
    }
}

TEST_CASE("step: a render started mid-song plays the grid's step at once, and repeats", "[modulation][step]")
{
    // Beat 37.3: 1/16 number 149, step 149 mod 16 = 5; its value lands at once.
    for (const auto& sizes : block_sizes) {
        INFO("first block size " << sizes[0]);
        Rig rig(step_mod(StepCount::sixteen, 0, 0.0f), 37.3);
        const auto out = rig.run(100000, sizes);
        CHECK(out.front().value == value_of(5));
        for (const Sub& s : out) {
            REQUIRE(s.value == value_of(static_cast<std::size_t>(step_of(s.beat, 0.25, 16))));
        }
    }
    // With a glide: the first value lands, then the glides of a render from
    // the start (the anchor is the grid's origin).
    Rig rig(step_mod(StepCount::eight, 1, 100.0f), 37.3); // 1/8: 12000 frames, step 74 (2 of 8)
    const double offset = 37.3 / 0.5 * 12000.0;            // frames from the origin
    const auto out = rig.run(60000, {77});
    CHECK(out.front().value == value_of(2));
    for (const Sub& s : out) {
        INFO("frame " << s.frame);
        const double f = static_cast<double>(s.frame) + offset;
        REQUIRE(s.value == Approx(glided(f, 12000.0, 4800.0, 8, 74)).margin(1e-4));
    }
}

TEST_CASE("step: a tapped value, the count and the length are heard from the next sub-block", "[modulation][step]")
{
    Rig rig(step_mod(StepCount::four, 2, 0.0f)); // 1/4: 24000 frames
    (void)rig.run(3000, {512});
    // The playing step's value: from the next sub-block.
    rig.setting(step_value_setting(0), 0.9f);
    for (const Sub& s : rig.run(20000, {512})) {
        REQUIRE(s.value == 0.9f);
    }
    // Another step's value is heard when it plays.
    rig.setting(step_value_setting(1), 0.1f);
    const auto next = rig.run(10000, {512}); // to 33000: step 1 from 24000
    CHECK(next.front().value == 0.9f);
    CHECK(next.back().value == 0.1f);
    CHECK(next.back().step == 1);
    // A shorter length: the step the grid is in under it (beat 1.375, 1/16
    // number 5 -> step 1 of 4).
    rig.setting(static_cast<std::size_t>(StepSetting::length), 0.0f);
    const auto shorter = rig.run(512, {512});
    CHECK(shorter.front().value == 0.1f);
    CHECK(shorter.back().step == 1);
    // 8 steps: 1/16 number 5 is step 5 now.
    rig.setting(static_cast<std::size_t>(StepSetting::count), static_cast<float>(StepCount::eight));
    const auto longer = rig.run(512, {512});
    CHECK(longer.front().value == value_of(5));
    CHECK(longer.back().step == 5);
}

TEST_CASE("step: SCENE starts at step 1 at each scene launch; FREE ignores them", "[modulation][step]")
{
    // A launch at frame 33100 (mid sub-block): step 1 from the next
    // sub-block, then every 6000 frames from the launch.
    const std::int64_t launch = 33100;
    for (const auto& sizes : block_sizes) {
        INFO("first block size " << sizes[0]);
        Rig rig(step_mod(StepCount::four, 0, 0.0f, StepRetrigger::scene));
        for (const Sub& s : rig.run(80000, sizes, {launch})) {
            INFO("frame " << s.frame);
            if (s.frame < launch) {
                REQUIRE(s.value == value_of(static_cast<std::size_t>(step_of(s.beat, 0.25, 4))));
            } else {
                const auto i = static_cast<std::size_t>(((s.frame - launch) / 6000) % 4);
                REQUIRE(s.value == value_of(i));
            }
        }
    }
    Rig free(step_mod(StepCount::four, 0, 0.0f));
    for (const Sub& s : free.run(80000, {77}, {launch})) {
        REQUIRE(s.value == value_of(static_cast<std::size_t>(step_of(s.beat, 0.25, 4))));
    }
    // With a glide: from the launch's frame.
    Rig glide(step_mod(StepCount::four, 0, 50.0f, StepRetrigger::scene));
    for (const Sub& s : glide.run(40000, {128}, {launch})) {
        INFO("frame " << s.frame);
        if (s.frame >= launch + 32) {
            // Before the launch: step 1 (1/16 number 5, landed).
            const double t = static_cast<double>(s.frame - launch);
            const double expected = t < 2400.0 ? value_of(1) + (value_of(0) - value_of(1)) * t / 2400.0
                                                : glided(t, 6000.0, 2400.0, 4);
            REQUIRE(s.value == Approx(expected).margin(1e-5));
        }
    }
}

TEST_CASE("step: through the engine, the steps move a track's Level on the beat", "[modulation][step][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    CHECK(engine.modulator_step(0) == -1);
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 960000), 60,
                                                  pun::test::instant_envelope()));
    ModulatorSettings s = step_mod(StepCount::four, 2, 0.0f); // a step per beat
    const std::array<float, 4> values{0.0f, 0.2f, 0.4f, 0.6f};
    for (std::size_t i = 0; i < 4; ++i) {
        s.values[step_value_setting(i)] = values[i];
    }
    REQUIRE(engine.set_modulator(0, s) == ModResult::ok);
    ModAssignment a;
    a.modulator = 0;
    a.target = channel_address(0, ChannelParam::level);
    a.from = 0.0f;
    a.to = -1.0f; // pulls track 0 down by the step's value
    REQUIRE(engine.assign_modulation(a) == ModResult::ok);
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    std::array<float, 4> peaks{};
    std::set<int> played;
    for (int b = 0; b < 6000; ++b) { // 4 s: 8 beats at 120 BPM
        const float peak = render32(engine);
        const double beat = engine.grid_beat_position(); // the block's first frame
        INFO("block " << b << ", beat " << beat);
        const auto i = static_cast<std::size_t>(step_of(beat, 1.0, 4));
        REQUIRE(engine.modulator_output(0) == values[i]);
        REQUIRE(engine.modulator_step(0) == static_cast<int>(i));
        played.insert(engine.modulator_step(0));
        if (b >= 3000) {
            peaks[i] = peak; // the second time round, long after the channel smoothing
        }
    }
    CHECK(played.size() == 4);
    // A bigger step value pulls the level further down.
    CHECK(peaks[0] > 0.2f);
    for (std::size_t i = 1; i < 4; ++i) {
        CHECK(peaks[i] < peaks[i - 1]);
    }
}

TEST_CASE("step: running, tapped and retriggered does not allocate or lock",
          "[modulation][step][engine][realtime][rt-guard]")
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
        for (std::uint8_t m = 0; m < 8; ++m) {
            const ModulatorSettings s = step_mod(static_cast<StepCount>(m % 3), m % 5, 10.0f * m,
                                                 m % 2 == 0 ? StepRetrigger::free : StepRetrigger::scene);
            REQUIRE(engine.set_modulator(m, s) == ModResult::ok);
            ModAssignment a;
            a.modulator = m;
            a.target = channel_address(0, static_cast<ChannelParam>(m % pun::engine::channel_param_count));
            a.from = 0.0f;
            a.to = 0.3f;
            REQUIRE(engine.assign_modulation(a) == ModResult::ok);
        }
        float l[512];
        float r[512];
        float* outputs[] = {l, r};
        for (int round = 0; round < 300; ++round) {
            const auto m = static_cast<std::uint8_t>(round % 8);
            const auto setting = static_cast<std::size_t>(round % static_cast<int>(mod_setting_count));
            REQUIRE(engine.set_modulator_setting(m, setting, static_cast<float>(round % 3) * 0.4f) == ModResult::ok);
            const auto pitch = static_cast<std::uint8_t>(60 + round % 5);
            const auto at = static_cast<std::uint32_t>(round * 7 % 300);
            REQUIRE(engine.push_command(Command::make_note_on(pitch, 0.7f, at, 0)));
            REQUIRE(engine.push_command(Command::make_note_off(pitch, at + 50, 0)));
            if (round % 20 == 9) {
                REQUIRE(engine.push_command(Command::make_set_tempo(90.0 + round)));
            }
            engine.render(nullptr, 0, outputs, 2, round % 3 == 0 ? 512u : 77u);
            Event e{};
            while (engine.pop_event(e)) {
            }
            (void)engine.modulator_step(m);
        }
        CHECK(log.total() == 0);
    }
}
