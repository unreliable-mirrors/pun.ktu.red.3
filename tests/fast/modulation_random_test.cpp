// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The RANDOM modulator (issue #112, ADR 0064, 0140): a new value at each
// note-on on a track (after its MIDI FX) or at each 1/16, 1/8, 1/4, 1/2 or bar
// of the grid, seeded, with a linear fixed-time glide. The k-th value is
// random_value(seed, modulator, k): GRID's k is the grid's period number,
// NOTE's the note-ons counted since the type (or the seed, trigger or track)
// was set. A modulator's value in a sub-block is its value at the
// sub-block's first frame.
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
#include <cmath>
#include <cstdint>
#include <functional>
#include <set>
#include <vector>

using Catch::Approx;
using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;

void set(ModulatorSettings& s, RandomSetting setting, float v)
{
    s.values[static_cast<std::size_t>(setting)] = v;
}

ModulatorSettings random_mod(RandomTrigger trigger, std::size_t division, float seed, float smoothing_ms)
{
    ModulatorSettings s = default_modulator_settings(ModType::random);
    set(s, RandomSetting::trigger, static_cast<float>(trigger));
    set(s, RandomSetting::division, static_cast<float>(division));
    set(s, RandomSetting::seed, seed);
    set(s, RandomSetting::smoothing_ms, smoothing_ms);
    return s;
}

struct NoteAt {
    std::int64_t frame = 0; // absolute
    std::uint32_t track = 0;
    std::uint8_t pitch = 60;
    bool on = true;
};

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
};

// The matrix with M1 (and optionally M2) on track 0's Level / Pan, UNI at
// depth 1. The grid's beat runs on across blocks at each block's tempo.
struct Rig {
    ModMatrix matrix;
    std::size_t level = 0;
    std::size_t pan = 0;
    std::int64_t frame = 0;
    double beat = 0.0;

    explicit Rig(const ModulatorSettings& m1, double start_beat = 0.0,
                 const ModulatorSettings* m2 = nullptr)
        : beat(start_beat)
    {
        matrix.init(2);
        ModBank bank;
        const ModParamIndex index(2);
        for (std::uint8_t m = 0; m < (m2 != nullptr ? 2 : 1); ++m) {
            ModRequest r;
            r.op = ModOp::set_modulator;
            r.modulator = m;
            r.settings = m == 0 ? m1 : *m2;
            REQUIRE(bank.apply(r, index) == ModResult::ok);
            ModRequest a;
            a.op = ModOp::assign;
            a.modulator = m;
            a.assignment.target = channel_address(0, m == 0 ? ChannelParam::level : ChannelParam::pan);
            a.assignment.from = 0.0f;
            a.assignment.to = 1.0f;
            REQUIRE(bank.apply(a, index) == ModResult::ok);
        }
        matrix.prepare(rate, 512, bank);
        level = matrix.index().channel(0, ChannelParam::level);
        pan = matrix.index().channel(0, ChannelParam::pan);
    }

    void setting(RandomSetting s, float v)
    {
        ModRequest r;
        r.op = ModOp::set_setting;
        r.modulator = 0;
        r.setting = static_cast<std::uint8_t>(s);
        r.value = v;
        matrix.apply(r);
    }

    std::vector<Sub> run(std::int64_t total, std::vector<std::uint32_t> sizes, const std::vector<NoteAt>& notes = {},
                         const std::function<double(std::int64_t)>& bpm_at = {}, std::vector<Sub>* second = nullptr)
    {
        std::vector<Sub> out;
        const std::int64_t end = frame + total;
        std::size_t next_note = 0;
        for (std::size_t b = 0; frame < end; ++b) {
            const auto frames =
                static_cast<std::uint32_t>(std::min<std::int64_t>(sizes[b % sizes.size()], end - frame));
            const double bpm = bpm_at ? bpm_at(frame) : 120.0;
            const double slope = bpm / (60.0 * rate);
            matrix.begin_block(frames, 0);
            matrix.set_time(0, grid_at(beat, bpm));
            while (next_note < notes.size() && notes[next_note].frame < frame + frames) {
                const NoteAt& n = notes[next_note++];
                const auto at = static_cast<std::uint32_t>(n.frame - frame);
                matrix.advance(at);
                matrix.set_time(at, grid_at(beat + at * slope, bpm));
                matrix.note(ModNote{n.track, n.pitch, 1.0f, n.on}, at);
            }
            matrix.advance(frames);
            const float* o = matrix.offsets(level);
            REQUIRE(o != nullptr);
            const float* o2 = second != nullptr ? matrix.offsets(pan) : nullptr;
            for (std::uint32_t k = 0; k < matrix.sub_blocks(); ++k) {
                const double at = static_cast<double>(k * mod_sub_block);
                out.push_back({frame + k * mod_sub_block, o[k], beat + at * slope});
                if (o2 != nullptr) {
                    second->push_back({frame + k * mod_sub_block, o2[k], beat + at * slope});
                }
            }
            matrix.end_block();
            frame += frames;
            beat += frames * slope;
        }
        return out;
    }
};

const std::vector<std::vector<std::uint32_t>> block_sizes{{512}, {77}, {32, 500, 13, 128}};

std::int64_t period_of(double beat, double period)
{
    return static_cast<std::int64_t>(std::floor(beat / period + 1e-9));
}

} // namespace

TEST_CASE("random: settings default and clamp; the values", "[modulation][random]")
{
    const ModulatorSettings d = default_modulator_settings(ModType::random);
    const auto v = [&](RandomSetting s) { return d.values[static_cast<std::size_t>(s)]; };
    CHECK(v(RandomSetting::trigger) == static_cast<float>(RandomTrigger::grid));
    CHECK(v(RandomSetting::division) == static_cast<float>(random_default_division));
    CHECK(v(RandomSetting::seed) == 0.0f);
    CHECK(v(RandomSetting::smoothing_ms) == 0.0f);
    CHECK(v(RandomSetting::note_track) == 0.0f);
    CHECK(pun::engine::default_mod_range(ModType::random) == pun::engine::ModRange{-0.25f, 0.25f}); // ADR 0188

    const auto clamp = [](RandomSetting s, float x) {
        REQUIRE(clamp_modulator_setting(ModType::random, static_cast<std::size_t>(s), x));
        return x;
    };
    CHECK(clamp(RandomSetting::trigger, 0.4f) == 0.0f);
    CHECK(clamp(RandomSetting::trigger, 5.0f) == 1.0f);
    CHECK(clamp(RandomSetting::division, 7.0f) == 4.0f);
    CHECK(clamp(RandomSetting::division, 1.6f) == 2.0f);
    CHECK(clamp(RandomSetting::seed, -3.0f) == 0.0f);
    CHECK(clamp(RandomSetting::seed, 12.4f) == 12.0f);
    CHECK(clamp(RandomSetting::seed, 20000.0f) == random_seed_max);
    CHECK(clamp(RandomSetting::smoothing_ms, 9000.0f) == random_smoothing_max_ms);
    CHECK(clamp(RandomSetting::smoothing_ms, 12.5f) == 12.5f);
    CHECK(clamp(RandomSetting::note_track, 300.0f) == 255.0f);
    float nan = std::nanf("");
    CHECK_FALSE(clamp_modulator_setting(ModType::random, 0, nan));

    CHECK(random_grid_beats(0, 4) == 0.25);
    CHECK(random_grid_beats(1, 4) == 0.5);
    CHECK(random_grid_beats(2, 4) == 1.0);
    CHECK(random_grid_beats(3, 4) == 2.0);
    CHECK(random_grid_beats(4, 3) == 3.0);

    // Uniform in 0..1, repeatable, and apart for other seeds, modulators and k.
    double sum = 0.0;
    std::size_t low = 0;
    std::set<float> seen;
    for (std::int64_t k = -500; k < 9500; ++k) {
        const float x = random_value(42, 3, k);
        REQUIRE(x >= 0.0f);
        REQUIRE(x < 1.0f);
        REQUIRE(x == random_value(42, 3, k));
        sum += x;
        low += x < 0.25f ? 1 : 0;
        seen.insert(x);
    }
    CHECK(sum / 10000.0 == Approx(0.5).margin(0.02));
    CHECK(low == Approx(2500).margin(150));
    CHECK(seen.size() > 9900);
    std::size_t same_seed = 0;
    std::size_t same_modulator = 0;
    for (std::int64_t k = 0; k < 1000; ++k) {
        same_seed += random_value(42, 3, k) == random_value(43, 3, k) ? 1 : 0;
        same_modulator += random_value(42, 3, k) == random_value(42, 4, k) ? 1 : 0;
    }
    CHECK(same_seed < 5);
    CHECK(same_modulator < 5);
}

TEST_CASE("random: GRID changes exactly at the divisions, across tempo changes, at any block size",
          "[modulation][random]")
{
    const double tempos[] = {120.0, 97.3, 174.0, 60.0, 133.7};
    const auto bpm_at = [&](std::int64_t f) { return tempos[(f / 20000) % 5]; };
    for (std::size_t division = 0; division < random_division_count; ++division) {
        for (const auto& sizes : block_sizes) {
            INFO("division " << division << ", first block size " << sizes[0]);
            Rig rig(random_mod(RandomTrigger::grid, division, 7.0f, 0.0f));
            CHECK_FALSE(rig.matrix.hears_notes());
            const double period = random_grid_beats(division, 4);
            std::set<std::int64_t> periods;
            for (const Sub& s : rig.run(400000, sizes, {}, bpm_at)) {
                INFO("frame " << s.frame << ", beat " << s.beat);
                const std::int64_t p = period_of(s.beat, period);
                periods.insert(p);
                REQUIRE(s.value == random_value(7, 0, p));
            }
            CHECK(periods.size() >= 5);
        }
    }
}

TEST_CASE("random: GRID smoothing glides from each boundary's frame, and repeats from any start",
          "[modulation][random]")
{
    // 1/16 at 120 BPM: 6000 frames; 100 ms: 4800 frames.
    for (const auto& sizes : block_sizes) {
        INFO("first block size " << sizes[0]);
        Rig rig(random_mod(RandomTrigger::grid, 0, 1234.0f, 100.0f));
        const auto out = rig.run(60000, sizes);
        for (const Sub& s : out) {
            INFO("frame " << s.frame);
            const std::int64_t p = s.frame / 6000;
            const double t = static_cast<double>(s.frame - p * 6000);
            const double to = random_value(1234, 0, p);
            const double expected =
                p == 0 ? to : t < 4800.0 ? random_value(1234, 0, p - 1) + (to - random_value(1234, 0, p - 1)) * t / 4800.0
                                         : to;
            REQUIRE(s.value == Approx(expected).margin(1e-5));
        }
    }
    // Started mid-song (beat 37.3, in 1/16 number 149): that period's value at
    // once, then the same glides as a render from the start.
    Rig rig(random_mod(RandomTrigger::grid, 0, 1234.0f, 100.0f), 37.3);
    const double offset = 37.3 / 0.25 * 6000.0; // frames from the origin
    for (const Sub& s : rig.run(30000, {77})) {
        const double f = static_cast<double>(s.frame) + offset;
        const auto p = static_cast<std::int64_t>(std::floor(f / 6000.0 + 1e-9));
        const double t = f - static_cast<double>(p) * 6000.0;
        const double to = random_value(1234, 0, p);
        const double from = random_value(1234, 0, p - 1);
        const double expected = p == 149 ? to : t < 4800.0 ? from + (to - from) * t / 4800.0 : to;
        REQUIRE(s.value == Approx(expected).margin(1e-4));
    }
}

TEST_CASE("random: same seed, same sequence; other seeds and modulators differ; a new seed redraws",
          "[modulation][random]")
{
    const ModulatorSettings a = random_mod(RandomTrigger::grid, 0, 99.0f, 20.0f);
    std::vector<Sub> m2a;
    std::vector<Sub> m2b;
    Rig one(a, 0.0, &a);
    Rig two(a, 0.0, &a);
    const auto x = one.run(50000, {77}, {}, {}, &m2a);
    const auto y = two.run(50000, {77}, {}, {}, &m2b);
    REQUIRE(x.size() == y.size());
    std::size_t m1_vs_m2 = 0;
    for (std::size_t i = 0; i < x.size(); ++i) {
        REQUIRE(x[i].value == y[i].value);
        REQUIRE(m2a[i].value == m2b[i].value);
        m1_vs_m2 += x[i].value == m2a[i].value ? 1 : 0;
    }
    CHECK(m1_vs_m2 < x.size() / 20); // the modulator is in the hash
    Rig other(random_mod(RandomTrigger::grid, 0, 100.0f, 20.0f));
    const auto z = other.run(50000, {77});
    std::size_t same = 0;
    for (std::size_t i = 0; i < x.size(); ++i) {
        same += x[i].value == z[i].value ? 1 : 0;
    }
    CHECK(same < x.size() / 20);

    // A new seed mid-period glides to that period's value under the new seed.
    Rig rig(random_mod(RandomTrigger::grid, 2, 5.0f, 0.0f)); // 1/4: 24000 frames
    (void)rig.run(3000, {512});
    rig.setting(RandomSetting::seed, 6.0f);
    for (const Sub& s : rig.run(20000, {512})) {
        REQUIRE(s.value == random_value(6, 0, 0));
    }
}

TEST_CASE("random: NOTE draws at each note-on of its track, smoothed, at any block size", "[modulation][random]")
{
    for (const float smoothing : {0.0f, 50.0f}) {
        for (const auto& sizes : block_sizes) {
            INFO("smoothing " << smoothing << ", first block size " << sizes[0]);
            ModulatorSettings s = random_mod(RandomTrigger::note, 0, 321.0f, smoothing);
            set(s, RandomSetting::note_track, 1.0f);
            Rig rig(s);
            CHECK(rig.matrix.hears_notes());
            const std::vector<std::int64_t> ons{1000, 9013, 20000, 20500, 33333};
            std::vector<NoteAt> notes;
            for (const std::int64_t on : ons) {
                notes.push_back({on, 1, 60, true});
                notes.push_back({on + 200, 1, 60, false}); // note-offs draw nothing
                notes.push_back({on + 300, 0, 62, true});  // other tracks are ignored
                notes.push_back({on + 301, 5, 62, true});
            }
            std::sort(notes.begin(), notes.end(), [](const NoteAt& l, const NoteAt& r) { return l.frame < r.frame; });
            const double glide = smoothing * 48.0;
            for (const Sub& x : rig.run(40000, sizes, notes)) {
                INFO("frame " << x.frame);
                std::size_t n = 0;
                while (n < ons.size() && ons[n] <= x.frame) {
                    ++n;
                }
                double expected = 0.5; // before the first note
                if (n > 0) {
                    const double to = random_value(321, 0, static_cast<std::int64_t>(n - 1));
                    const double t = static_cast<double>(x.frame - ons[n - 1]);
                    double from = 0.5;
                    if (n > 1) {
                        // Where the last glide had got to (20000 -> 20500 is cut short).
                        const double prev_to = random_value(321, 0, static_cast<std::int64_t>(n - 2));
                        const double prev_t = static_cast<double>(ons[n - 1] - ons[n - 2]);
                        double prev_from = 0.5;
                        if (n > 2) {
                            prev_from = random_value(321, 0, static_cast<std::int64_t>(n - 3)); // landed
                        }
                        from = prev_t < glide ? prev_from + (prev_to - prev_from) * prev_t / glide : prev_to;
                    }
                    expected = t < glide ? from + (to - from) * t / glide : to;
                }
                REQUIRE(x.value == Approx(expected).margin(1e-5));
            }
        }
    }
    // A new seed starts the count afresh.
    Rig rig(random_mod(RandomTrigger::note, 0, 1.0f, 0.0f));
    (void)rig.run(4000, {128}, {{100, 0, 60, true}, {2000, 0, 60, true}});
    rig.setting(RandomSetting::seed, 2.0f);
    const auto out = rig.run(4000, {128}, {{rig.frame + 1000, 0, 60, true}});
    CHECK(out.back().value == random_value(2, 0, 0));
}

namespace {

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

TEST_CASE("random: through the engine, GRID and NOTE move a track's Level", "[modulation][random][engine]")
{
    SECTION("GRID on the beat")
    {
        Engine engine(manual_config());
        engine.prepare(rate, 512);
        REQUIRE(engine.set_modulator(0, random_mod(RandomTrigger::grid, 2, 77.0f, 0.0f)) == ModResult::ok);
        ModAssignment a;
        a.modulator = 0;
        a.target = channel_address(0, ChannelParam::level);
        a.from = -0.5f;
        a.to = 0.5f;
        REQUIRE(engine.assign_modulation(a) == ModResult::ok);
        std::set<std::int64_t> beats;
        for (int b = 0; b < 3000; ++b) {
            (void)render32(engine);
            const double beat = engine.grid_beat_position(); // the block's first frame
            INFO("block " << b << ", beat " << beat);
            const std::int64_t p = period_of(beat, 1.0);
            beats.insert(p);
            REQUIRE(engine.modulator_output(0) == random_value(77, 0, p));
        }
        CHECK(beats.size() >= 3);
    }
    SECTION("NOTE: track 1's notes redraw track 0's Level")
    {
        Engine engine(manual_config());
        engine.prepare(rate, 512);
        engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 96000), 60,
                                                      pun::test::instant_envelope()));
        engine.publish(1, pun::test::sampler_snapshot(pun::test::dc_sample(0.0f, 96000), 60,
                                                      pun::test::instant_envelope()));
        ModulatorSettings s = random_mod(RandomTrigger::note, 0, 4.0f, 0.0f);
        set(s, RandomSetting::note_track, 1.0f);
        REQUIRE(engine.set_modulator(0, s) == ModResult::ok);
        ModAssignment a;
        a.modulator = 0;
        a.target = channel_address(0, ChannelParam::level);
        a.from = 0.0f;
        a.to = -1.0f; // pulls track 0 down by the value
        REQUIRE(engine.assign_modulation(a) == ModResult::ok);
        REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0))); // track 0 sounds; not heard
        std::vector<float> peaks;
        std::size_t drawn = 0;
        for (int b = 0; b < 1200; ++b) {
            if (b % 300 == 100) {
                REQUIRE(engine.push_command(Command::make_note_on(64, 1.0f, 5, 1)));
                REQUIRE(engine.push_command(Command::make_note_off(64, 20, 1)));
            }
            const float peak = render32(engine);
            if (b % 300 == 100) {
                ++drawn;
                continue; // the block's first frame is before the note
            }
            const float expected = drawn == 0 ? 0.5f : random_value(4, 0, static_cast<std::int64_t>(drawn - 1));
            REQUIRE(engine.modulator_output(0) == expected);
            if (b % 300 == 299 || b == 90) {
                peaks.push_back(peak);
            }
        }
        // Before any note: 0.5 pulls Level 0 dB half its range down; each
        // note's value changes the level (darker for a bigger value).
        REQUIRE(peaks.size() == 5);
        CHECK(peaks[0] > 0.0f);
        for (std::size_t i = 1; i < peaks.size(); ++i) {
            const float v = random_value(4, 0, static_cast<std::int64_t>(i - 1));
            const float prev = i == 1 ? 0.5f : random_value(4, 0, static_cast<std::int64_t>(i - 2));
            if (std::abs(v - prev) > 0.02f && v < 0.85f && prev < 0.85f) { // above 0.909: -inf, silent
                CHECK((peaks[i] < peaks[i - 1]) == (v > prev));
            }
        }
    }
}

TEST_CASE("random: running, triggered and changed does not allocate or lock",
          "[modulation][random][engine][realtime][rt-guard]")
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
            const ModulatorSettings s = random_mod(m % 2 == 0 ? RandomTrigger::grid : RandomTrigger::note, m % 5,
                                                   static_cast<float>(m * 11), 10.0f * m);
            REQUIRE(engine.set_modulator(m, s) == ModResult::ok);
            ModAssignment a;
            a.modulator = m;
            a.target = channel_address(0, static_cast<ChannelParam>(m % pun::engine::channel_param_count));
            a.from = -0.3f;
            a.to = 0.3f;
            REQUIRE(engine.assign_modulation(a) == ModResult::ok);
        }
        float l[512];
        float r[512];
        float* outputs[] = {l, r};
        for (int round = 0; round < 300; ++round) {
            const auto m = static_cast<std::uint8_t>(round % 8);
            REQUIRE(engine.set_modulator_setting(m, static_cast<std::size_t>(round % 5),
                                                 static_cast<float>(round % 3)) == ModResult::ok);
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
        }
        CHECK(log.total() == 0);
    }
}
