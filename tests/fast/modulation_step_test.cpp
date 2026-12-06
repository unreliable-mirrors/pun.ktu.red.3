// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The STEP modulator (issue #113, ADR 0064, 0141): 3, 4, 6, 8, 12 or 16 step
// values (3, 6 and 12: issue #284, ADR 0324)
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

#include <pun/engine/clip.hpp>
#include <pun/engine/clock.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/scene.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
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
    STATIC_REQUIRE(mod_type_setting_count == 21); // the 16 step values, then FEEL (issue #285)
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
    // Issue #284 (ADR 0324): 3, 6 and 12 stored after 16, offered ascending.
    CHECK(step_count_of(StepCount::three) == 3);
    CHECK(step_count_of(StepCount::six) == 6);
    CHECK(step_count_of(StepCount::twelve) == 12);
    CHECK(static_cast<int>(StepCount::four) == 0); // the old sets' values
    CHECK(static_cast<int>(StepCount::eight) == 1);
    CHECK(static_cast<int>(StepCount::sixteen) == 2);
    CHECK(static_cast<int>(StepCount::three) == 3);
    CHECK(static_cast<int>(StepCount::six) == 4);
    CHECK(static_cast<int>(StepCount::twelve) == 5);
    STATIC_REQUIRE(step_count_choices == 6);
    const std::array<std::size_t, 6> ascending{3, 4, 6, 8, 12, 16};
    for (std::size_t i = 0; i < step_count_choices; ++i) {
        CHECK(step_count_rank(step_counts_ascending[i]) == i);
        CHECK(step_count_of(step_counts_ascending[i]) == ascending[i]);
        CHECK(step_count_of_stored(static_cast<std::size_t>(step_counts_ascending[i])) == ascending[i]);
    }
    CHECK(step_count_of_stored(9) == 12); // past the last: the last stored value's

    const auto clamp = [](std::size_t s, float x) {
        REQUIRE(clamp_modulator_setting(ModType::step, s, x));
        return x;
    };
    const auto at = [](StepSetting s) { return static_cast<std::size_t>(s); };
    CHECK(clamp(at(StepSetting::count), 7.0f) == 5.0f); // 12, the last stored (ADR 0324)
    CHECK(clamp(at(StepSetting::count), 2.6f) == 3.0f);  // 3 steps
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
    for (const StepCount count : step_counts_ascending) {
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
            ModulatorSettings s = step_mod(static_cast<StepCount>(m % step_count_choices), m % 5, 10.0f * m,
                                           m % 2 == 0 ? StepRetrigger::free : StepRetrigger::scene);
            s.values[static_cast<std::size_t>(StepSetting::feel)] = static_cast<float>(m % 3); // issue #285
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

namespace {

// Issue #284 (ADR 0324): 12 x 1/16, 6 x 1/8 and 3 x 1/4 are one 3/4 bar.
struct BarCount {
    StepCount count;
    std::size_t length;
};
constexpr std::array<BarCount, 3> bar_counts{{{StepCount::twelve, 0}, {StepCount::six, 1}, {StepCount::three, 2}}};

// An engine at 48 kHz, 32-frame blocks (one sub-block each), M1 a STEP of
// `bc` (step i's value value_of(i)) on track 0's Level.
std::unique_ptr<Engine> step_engine(const BarCount& bc, StepRetrigger retrigger)
{
    auto engine = std::make_unique<Engine>(manual_config());
    engine->prepare(rate, 32);
    REQUIRE(engine->set_modulator(0, step_mod(bc.count, bc.length, 0.0f, retrigger)) == ModResult::ok);
    ModAssignment a;
    a.modulator = 0;
    a.target = channel_address(0, ChannelParam::level);
    a.from = 0.0f;
    a.to = 0.5f;
    REQUIRE(engine->assign_modulation(a) == ModResult::ok);
    return engine;
}

// Renders one 32-frame block; true if a scene started in it.
bool block32(Engine& engine)
{
    float l[32];
    float r[32];
    float* outputs[] = {l, r};
    engine.render(nullptr, 0, outputs, 2, 32);
    bool started = false;
    Event e{};
    while (engine.pop_event(e)) {
        started = started || (e.type == EventType::scene_launch &&
                               e.payload.scene_launch.kind == pun::engine::SceneLaunchKind::started);
    }
    return started;
}

// Checks one block: the playing step is the step of the block's first
// frame counted from the bar line `bar_line` (beats), in bars of 3 beats;
// right after each bar line it is step 1. Blocks within a hair of a step
// boundary are skipped (the frame's beat is a double). Counts the bar lines.
void check_in_bar(const Engine& engine, const BarCount& bc, double bar_line, std::size_t& bars)
{
    const double beat = engine.grid_beat_position() - bar_line; // the block's first frame
    const double len = step_length_beats(bc.length, 3);
    const auto n = static_cast<std::int64_t>(step_count_of(bc.count));
    REQUIRE(static_cast<double>(n) * len == 3.0); // one 3/4 bar
    const double in_bar = beat - 3.0 * std::floor(beat / 3.0 + 1e-9);
    const double in_step = in_bar - len * std::floor(in_bar / len + 1e-9);
    if (in_step < 1e-6 || len - in_step < 1e-6) {
        return;
    }
    const auto expected = static_cast<int>(std::floor(in_bar / len + 1e-9));
    INFO("beat " << beat << " from the bar line, " << in_bar << " into the bar");
    REQUIRE(engine.modulator_step(0) == expected);
    REQUIRE(engine.modulator_output(0) == value_of(static_cast<std::size_t>(expected)));
    if (in_bar < len && in_bar < 2.0 / 750.0) { // the first block after a bar line
        ++bars;
    }
}

ClipContents one_bar_clip(std::uint8_t pitch)
{
    ClipContents c;
    c.beats = 4;
    ClipNote note;
    note.pitch = pitch;
    note.start = 0;
    note.length = 240;
    note.velocity = 127;
    c.notes = {note};
    return c;
}

} // namespace

TEST_CASE("step: 12 x 1/16, 6 x 1/8 and 3 x 1/4 loop on each 3/4 bar line, FREE from the start, SCENE from a launch",
          "[modulation][step][meter][engine]")
{
    for (const BarCount& bc : bar_counts) {
        CAPTURE(step_count_of(bc.count), bc.length);
        // FREE, in 3/4 from the first bar line: step 1 on every bar line.
        {
            auto engine = step_engine(bc, StepRetrigger::free);
            REQUIRE(engine->push_command(Command::make_set_beats_per_bar(3)));
            REQUIRE(engine->push_command(Command::make_transport(TransportAction::start)));
            std::size_t bars = 0;
            for (int b = 0; b < 18000; ++b) { // 576000 frames: 24 beats, 8 bars of 3/4
                (void)block32(*engine);
                REQUIRE(engine->beats_per_bar() == 3);
                REQUIRE(engine->meter_beat() == 0);
                check_in_bar(*engine, bc, 0.0, bars);
            }
            CHECK(bars >= 7);
        }
        // SCENE, after a change to 3/4 mid-play (from beat 4, so bar lines
        // at 4, 7, 10 ...): a scene launched on the 3/4 bar at beat 7 starts
        // step 1 there, and the pattern meets every bar line after it.
        {
            auto engine = step_engine(bc, StepRetrigger::scene);
            engine->publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 480000), 60,
                                                           pun::test::instant_envelope()));
            const ClipId clip = engine->clip_store().create(one_bar_clip(60));
            SceneContents contents;
            contents.slots = {clip};
            const SceneId scene = engine->create_scene(contents);
            const auto gen = engine->scene_store().generation();
            REQUIRE(engine->push_command(Command::make_transport(TransportAction::start)));
            std::size_t bars = 0;
            std::int64_t frame = 0;
            std::int64_t started_at = -1;
            for (int b = 0; b < 24000; ++b, frame += 32) { // 32 beats
                if (frame == 9984) {
                    REQUIRE(engine->push_command(Command::make_set_beats_per_bar(3))); // lands on beat 4
                }
                if (frame == 150016) {
                    REQUIRE(engine->push_command(Command::make_launch_scene(scene, gen, LaunchQuantize::bar)));
                }
                if (block32(*engine) && started_at < 0) {
                    started_at = frame;
                }
                if (started_at >= 0) {
                    check_in_bar(*engine, bc, 7.0, bars);
                }
            }
            CHECK(engine->beats_per_bar() == 3);
            CHECK(engine->meter_beat() == 4);
            CHECK(started_at == 7 * 24000); // the 3/4 bar line at beat 7
            CHECK(bars >= 7);
        }
    }
}

// Issue #285 (ADR 0324): STEP's FEEL, straight, triplet (x 2/3) or dotted
// (x 3/2) on the step length, as the LFO's.

namespace {

ModulatorSettings step_feel(StepCount count, std::size_t length, LfoFeel feel)
{
    ModulatorSettings s = step_mod(count, length, 0.0f);
    set(s, StepSetting::feel, static_cast<float>(feel));
    return s;
}

} // namespace

TEST_CASE("step: FEEL is a setting after the step values; straight by default, a choice of three",
          "[modulation][step]")
{
    STATIC_REQUIRE(static_cast<std::size_t>(StepSetting::feel) == 20);
    STATIC_REQUIRE(static_cast<std::size_t>(StepSetting::feel) == step_value_setting(step_max_count));
    STATIC_REQUIRE(static_cast<std::size_t>(StepSetting::feel) == mod_type_setting_count - 1);
    const auto feel = static_cast<std::size_t>(StepSetting::feel);
    CHECK(default_modulator_settings(ModType::step).values[feel] == static_cast<float>(LfoFeel::straight));
    const auto clamp = [&](float x) {
        REQUIRE(clamp_modulator_setting(ModType::step, feel, x));
        return x;
    };
    CHECK(clamp(5.0f) == 2.0f); // dotted
    CHECK(clamp(0.6f) == 1.0f); // triplet
    CHECK(clamp(-1.0f) == 0.0f);
    // Not a target (a choice, as LENGTH and the LFO's FEEL).
    CHECK(modulator_setting_mod_spec(ModType::step, feel) == nullptr);
    CHECK(modulator_setting_mod_spec(ModType::step, step_value_setting(15)) != nullptr);

    // The lengths: x 2/3 and x 3/2, as lfo_cycle_beats.
    for (std::size_t length = 0; length < step_length_count; ++length) {
        for (const std::uint32_t bar : {3u, 4u}) {
            const double straight = step_length_beats(length, bar);
            CHECK(step_length_beats(length, LfoFeel::straight, bar) == straight);
            CHECK(step_length_beats(length, LfoFeel::triplet, bar) == Approx(straight * 2.0 / 3.0));
            CHECK(step_length_beats(length, LfoFeel::dotted, bar) == Approx(straight * 1.5));
        }
    }
    CHECK(step_length_beats(1, LfoFeel::triplet, 4) == Approx(1.0 / 3.0)); // 1/8T
    CHECK(step_length_beats(2, LfoFeel::triplet, 4) == Approx(2.0 / 3.0)); // 1/4T
    CHECK(step_length_beats(0, LfoFeel::dotted, 4) == 0.375);              // 1/16D
    CHECK(step_length_beats(2, LfoFeel::dotted, 4) == 1.5);                // 1/4D
    CHECK(step_length_beats(4, LfoFeel::dotted, 3) == 4.5);                // a 3/4 bar dotted

    // Through the engine: a setting like the others.
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    REQUIRE(engine.set_modulator(0, step_mod(StepCount::four, 0, 0.0f)) == ModResult::ok);
    CHECK(engine.set_modulator_setting(0, feel, 1.0f) == ModResult::ok);
    CHECK(engine.modulation().modulator(0).values[feel] == 1.0f);
}

TEST_CASE("step: 12 x 1/8T and 6 x 1/4T loop on each 4/4 bar line, across tempo changes, at any block size",
          "[modulation][step]")
{
    const double tempos[] = {120.0, 97.3, 174.0, 60.0, 133.7};
    const auto bpm_at = [&](std::int64_t f) { return tempos[(f / 20000) % 5]; };
    const std::vector<std::pair<StepCount, std::size_t>> cases{{StepCount::twelve, 1}, {StepCount::six, 2}};
    for (const auto& [count, length] : cases) {
        const std::size_t n = step_count_of(count);
        const double len = step_length_beats(length, LfoFeel::triplet, 4);
        REQUIRE(static_cast<double>(n) * len == Approx(4.0)); // one 4/4 bar
        for (const auto& sizes : block_sizes) {
            INFO("count " << n << ", length " << length << ", first block size " << sizes[0]);
            Rig rig(step_feel(count, length, LfoFeel::triplet));
            std::set<std::int64_t> steps;
            const auto out = rig.run(600000, sizes, {}, bpm_at);
            for (const Sub& s : out) {
                // The step counted from the sub-block's bar line: step 1
                // right after each bar line, step n at its end.
                const double in_bar = s.beat - 4.0 * std::floor(s.beat / 4.0 + 1e-9);
                const double in_step = in_bar - len * std::floor(in_bar / len + 1e-9);
                if (in_step < 1e-6 || len - in_step < 1e-6) {
                    continue; // a hair from a boundary
                }
                const auto expected = static_cast<std::int64_t>(std::floor(in_bar / len + 1e-9));
                INFO("frame " << s.frame << ", beat " << s.beat << ", " << in_bar << " into the bar");
                REQUIRE(expected < static_cast<std::int64_t>(n));
                REQUIRE(s.value == value_of(static_cast<std::size_t>(expected)));
                steps.insert(expected);
            }
            CHECK(steps.size() == n);
            CHECK(out.back().beat > 20.0); // 5 bars and more
        }
    }
}

TEST_CASE("step: DOTTED steps are 1 1/2 times as long; 3 x 1/4D loop every 4 1/2 beats", "[modulation][step]")
{
    for (std::size_t length = 0; length < step_length_count; ++length) {
        for (const LfoFeel feel : {LfoFeel::dotted, LfoFeel::triplet}) {
            INFO("length " << length << ", feel " << static_cast<int>(feel));
            Rig rig(step_feel(StepCount::sixteen, length, feel));
            const double beats = step_length_beats(length, feel, 4);
            for (const Sub& s : rig.run(400000, {77})) { // about 16 beats at 120
                INFO("frame " << s.frame << ", beat " << s.beat);
                REQUIRE(s.value == value_of(static_cast<std::size_t>(step_of(s.beat, beats, 16))));
            }
        }
    }
    // 3 x 1/4D: 1.5 beats each, the pattern again at 4.5, 9, 13.5 beats
    // (36000 frames a step at 120).
    Rig rig(step_feel(StepCount::three, 2, LfoFeel::dotted));
    const auto out = rig.run(48000 * 8, {512});
    for (const Sub& s : out) {
        const double in_loop = s.beat - 4.5 * std::floor(s.beat / 4.5 + 1e-9);
        const double in_step = in_loop - 1.5 * std::floor(in_loop / 1.5 + 1e-9);
        if (in_step < 1e-6 || 1.5 - in_step < 1e-6) {
            continue;
        }
        INFO("beat " << s.beat);
        REQUIRE(s.value == value_of(static_cast<std::size_t>(std::floor(in_loop / 1.5 + 1e-9))));
    }
    CHECK(out.back().beat > 15.0);
}

TEST_CASE("step: a FEEL change is heard from the next sub-block, the step the grid is in under the new length",
          "[modulation][step]")
{
    Rig rig(step_mod(StepCount::sixteen, 1, 0.0f)); // 1/8: 12000 frames at 120
    (void)rig.run(30000, {512});                     // beat 1.25 at most: step 2
    const auto straight = rig.run(512, {512});
    CHECK(straight.back().step == static_cast<int>(step_of(straight.back().beat, 0.5, 16)));
    rig.setting(static_cast<std::size_t>(StepSetting::feel), static_cast<float>(LfoFeel::triplet));
    const auto triplet = rig.run(512, {512});
    const double t = 1.0 / 3.0;
    CHECK(triplet.front().value == value_of(static_cast<std::size_t>(step_of(triplet.front().beat, t, 16))));
    CHECK(triplet.back().step == static_cast<int>(step_of(triplet.back().beat, t, 16)));
    CHECK(triplet.back().step != straight.back().step);
    rig.setting(static_cast<std::size_t>(StepSetting::feel), static_cast<float>(LfoFeel::dotted));
    const auto dotted = rig.run(512, {512});
    CHECK(dotted.front().value == value_of(static_cast<std::size_t>(step_of(dotted.front().beat, 0.75, 16))));
    CHECK(dotted.back().step == static_cast<int>(step_of(dotted.back().beat, 0.75, 16)));
}
