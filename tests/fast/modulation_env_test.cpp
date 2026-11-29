// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The ENV modulator (issue #110, ADR 0064, 0138): ADSR or AD on the amp
// envelope's curves (linear attack, AmpEnvelope::curve decay and release),
// triggered by a track's notes after its MIDI FX (retrigger from the level
// reached; release when the last held note lets go) or every 1/4, 1/2 or
// bar on the grid (the gate is half the period), with a velocity amount.
// A modulator's value in a sub-block is its value at the sub-block's first
// frame.
//
// Most cases drive the matrix directly: M1 on track 0's Level, UNI at depth
// 1, so the sub-block's sum is the envelope's value. Times in the cases are
// whole frames at 48 kHz (10 ms = 480 frames).

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/amp_envelope.hpp>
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
#include <vector>

using Catch::Approx;
using namespace pun::engine;

namespace {

constexpr double rate = 48000.0;

double curve(double p)
{
    return AmpEnvelope::curve(p);
}

void set(ModulatorSettings& s, EnvSetting setting, float v)
{
    s.values[static_cast<std::size_t>(setting)] = v;
}

// ADSR (or AD) in ms, NOTE on track 0, velocity amount 0.
ModulatorSettings env(EnvMode mode, float a_ms, float d_ms, float sustain, float r_ms)
{
    ModulatorSettings s = default_modulator_settings(ModType::env);
    set(s, EnvSetting::mode, static_cast<float>(mode));
    set(s, EnvSetting::attack_ms, a_ms);
    set(s, EnvSetting::decay_ms, d_ms);
    set(s, EnvSetting::sustain, sustain);
    set(s, EnvSetting::release_ms, r_ms);
    return s;
}

ModulatorSettings grid_env(EnvGrid division)
{
    ModulatorSettings s = env(EnvMode::adsr, 10.0f, 100.0f, 0.5f, 50.0f);
    set(s, EnvSetting::trigger, static_cast<float>(EnvTrigger::grid));
    set(s, EnvSetting::grid_division, static_cast<float>(division));
    return s;
}

struct NoteAt {
    std::int64_t frame = 0; // absolute
    std::uint32_t track = 0;
    std::uint8_t pitch = 60;
    float velocity = 1.0f;
    bool on = true;
};

// A grid at `bpm`, linear from beat `beat`.
GridState grid_at(double beat, double bpm)
{
    GridState g;
    g.tempo_bpm = g.next_tempo_bpm = bpm;
    g.beat_position = beat;
    g.frames_to_next_beat = 0;
    return g;
}

// The matrix with M1 on track 0's Level, UNI at depth 1. The grid's beat runs
// on continuously across blocks at each block's tempo.
struct Rig {
    ModMatrix matrix;
    std::size_t level = 0;
    std::int64_t frame = 0; // absolute frame of the next block
    double beat = 0.0;      // the grid's beat there

    explicit Rig(const ModulatorSettings& m1)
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

    void setting(EnvSetting s, float v)
    {
        ModRequest r;
        r.op = ModOp::set_setting;
        r.modulator = 0;
        r.setting = static_cast<std::uint8_t>(s);
        r.value = v;
        matrix.apply(r);
    }

    // Renders `total` frames in blocks of `sizes` (cycled), the notes at
    // their frames; each sub-block's (first frame, value).
    std::vector<std::pair<std::int64_t, float>> run(std::int64_t total, std::vector<std::uint32_t> sizes,
                                                    const std::vector<NoteAt>& notes = {},
                                                    const std::function<double(std::int64_t)>& bpm_at = {})
    {
        std::vector<std::pair<std::int64_t, float>> out;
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
                matrix.note(ModNote{n.track, n.pitch, n.velocity, n.on}, at);
            }
            matrix.advance(frames);
            const float* o = matrix.offsets(level);
            REQUIRE(o != nullptr);
            for (std::uint32_t k = 0; k < matrix.sub_blocks(); ++k) {
                out.emplace_back(frame + k * mod_sub_block, o[k]);
            }
            matrix.end_block();
            frame += frames;
            beat += frames * slope;
        }
        return out;
    }
};

const std::vector<std::vector<std::uint32_t>> block_sizes{{512}, {77}, {32, 500, 13, 128}};

// ADSR 480 / 4800 / 0.5 / 2400 frames: the level `t` frames after a trigger
// from 0, while held.
double held(double t, double peak = 1.0, double sustain = 0.5)
{
    if (t < 0.0) {
        return 0.0;
    }
    if (t < 480.0) {
        return peak * t / 480.0;
    }
    if (t < 5280.0) {
        return sustain * peak + (peak - sustain * peak) * curve((t - 480.0) / 4800.0);
    }
    return sustain * peak;
}

double released(double r, double from)
{
    return r < 2400.0 ? from * curve(r / 2400.0) : 0.0;
}

} // namespace

TEST_CASE("env: settings default and clamp", "[modulation][env]")
{
    const ModulatorSettings d = default_modulator_settings(ModType::env);
    const auto v = [&](EnvSetting s) { return d.values[static_cast<std::size_t>(s)]; };
    CHECK(v(EnvSetting::mode) == 0.0f); // ADSR
    CHECK(v(EnvSetting::attack_ms) == env_default_attack_ms);
    CHECK(v(EnvSetting::decay_ms) == env_default_decay_ms);
    CHECK(v(EnvSetting::sustain) == env_default_sustain);
    CHECK(v(EnvSetting::release_ms) == env_default_release_ms);
    CHECK(v(EnvSetting::trigger) == 0.0f); // NOTE
    CHECK(v(EnvSetting::grid_division) == 0.0f);
    CHECK(v(EnvSetting::velocity) == 0.0f);
    CHECK(v(EnvSetting::note_track) == 0.0f);
    CHECK(pun::engine::default_mod_range(ModType::env) == pun::engine::ModRange{0.0f, 0.25f}); // ADR 0188

    const auto clamp = [](EnvSetting s, float x) {
        REQUIRE(clamp_modulator_setting(ModType::env, static_cast<std::size_t>(s), x));
        return x;
    };
    CHECK(clamp(EnvSetting::mode, 1.4f) == 1.0f);
    CHECK(clamp(EnvSetting::mode, 7.0f) == 1.0f);
    CHECK(clamp(EnvSetting::attack_ms, -5.0f) == 0.0f);
    CHECK(clamp(EnvSetting::decay_ms, 40000.0f) == env_max_ms);
    CHECK(clamp(EnvSetting::release_ms, 123.5f) == 123.5f);
    CHECK(clamp(EnvSetting::sustain, 1.5f) == 1.0f);
    CHECK(clamp(EnvSetting::velocity, -0.5f) == 0.0f);
    CHECK(clamp(EnvSetting::trigger, 3.0f) == 1.0f);
    CHECK(clamp(EnvSetting::grid_division, 2.6f) == 2.0f);
    CHECK(clamp(EnvSetting::note_track, 300.0f) == 255.0f);
    float nan = std::nanf("");
    CHECK_FALSE(clamp_modulator_setting(ModType::env, 0, nan));
    CHECK(env_grid_beats(EnvGrid::quarter, 4) == 1.0);
    CHECK(env_grid_beats(EnvGrid::half, 4) == 2.0);
    CHECK(env_grid_beats(EnvGrid::bar, 3) == 3.0);
}

TEST_CASE("env: ADSR at the frame, held at the sustain, released on note-off, at any block size",
          "[modulation][env]")
{
    for (const auto& sizes : block_sizes) {
        INFO("first block size " << sizes[0]);
        Rig rig(env(EnvMode::adsr, 10.0f, 100.0f, 0.5f, 50.0f));
        CHECK(rig.matrix.hears_notes());
        const std::int64_t on = 1000;
        const std::int64_t off = 20013;
        const auto out = rig.run(30000, sizes, {{on, 0, 60, 1.0f, true}, {off, 0, 60, 0.0f, false}});
        for (const auto& [f, v] : out) {
            INFO("frame " << f);
            const double t = static_cast<double>(f - on);
            const double expected = f < off ? held(t) : released(static_cast<double>(f - off), 0.5);
            REQUIRE(v == Approx(expected).margin(1e-5));
        }
        CHECK(out.back().second == 0.0f);
    }
    // The sustain is read live; a release cut short in the attack starts from
    // the level the attack reached.
    Rig rig(env(EnvMode::adsr, 10.0f, 100.0f, 0.5f, 50.0f));
    (void)rig.run(9600, {512}, {{0, 0, 60, 1.0f, true}});
    rig.setting(EnvSetting::sustain, 0.8f);
    for (const auto& [f, v] : rig.run(512, {512})) {
        REQUIRE(v == Approx(0.8f));
    }
    const std::int64_t off = rig.frame;
    for (const auto& [f, v] : rig.run(4000, {512}, {{off, 0, 60, 0.0f, false}})) {
        REQUIRE(v == Approx(released(static_cast<double>(f - off), 0.8)).margin(1e-5));
    }
    const std::int64_t at = rig.frame + 100;
    const auto out = rig.run(4000, {77}, {{at, 0, 62, 1.0f, true}, {at + 240, 0, 62, 0.0f, false}});
    for (const auto& [f, v] : out) {
        // From 0, 240 frames up the attack: released from 0.5.
        const double expected = f < at + 240 ? held(static_cast<double>(f - at))
                                             : released(static_cast<double>(f - at - 240), 0.5);
        REQUIRE(v == Approx(expected).margin(1e-5));
    }
}

TEST_CASE("env: AD rises and falls to 0 and ignores note-offs", "[modulation][env]")
{
    for (const auto& sizes : block_sizes) {
        Rig rig(env(EnvMode::ad, 10.0f, 100.0f, 0.5f, 50.0f));
        const std::int64_t on = 333;
        for (const auto& [f, v] : rig.run(8000, sizes, {{on, 0, 60, 1.0f, true}, {on + 1500, 0, 60, 0.0f, false}})) {
            const double t = static_cast<double>(f - on);
            const double expected = t < 0.0 ? 0.0 : t < 480.0 ? t / 480.0 : t < 5280.0 ? curve((t - 480.0) / 4800.0) : 0.0;
            REQUIRE(v == Approx(expected).margin(1e-5));
        }
    }
}

TEST_CASE("env: overlapping notes retrigger from the level; the last note-off releases", "[modulation][env]")
{
    for (const auto& sizes : block_sizes) {
        INFO("first block size " << sizes[0]);
        Rig rig(env(EnvMode::adsr, 10.0f, 100.0f, 0.5f, 50.0f));
        const std::int64_t a = 1000;
        const std::int64_t b = 10000;     // in the sustain, at 0.5
        const std::int64_t a_off = 15000; // b still held
        const std::int64_t b_off = 20000;
        const std::int64_t c = 21000;     // in the release
        const double at_c = released(1000.0, 0.5);
        const std::vector<NoteAt> notes{{a, 0, 60, 1.0f, true},       {b, 0, 64, 1.0f, true},
                                        {a_off, 0, 60, 0.0f, false},  {18000, 0, 70, 0.0f, false}, // never held
                                        {b_off, 0, 64, 0.0f, false},  {c, 0, 67, 1.0f, true}};
        for (const auto& [f, v] : rig.run(30000, sizes, notes)) {
            INFO("frame " << f);
            double expected = 0.0;
            if (f < b) {
                expected = held(static_cast<double>(f - a));
            } else if (f < b_off) {
                // From 0.5, at the attack's slope: 240 frames to the peak.
                const double t = static_cast<double>(f - b);
                expected = t < 240.0 ? 0.5 + t / 480.0 : held(t + 240.0);
            } else if (f < c) {
                expected = released(static_cast<double>(f - b_off), 0.5);
            } else {
                const double t = static_cast<double>(f - c);
                const double attack = 480.0 * (1.0 - at_c);
                expected = t < attack ? at_c + t / 480.0 : held(t - attack + 480.0);
            }
            REQUIRE(v == Approx(expected).margin(1e-5));
        }
    }
}

TEST_CASE("env: the velocity amount scales the peak", "[modulation][env]")
{
    struct Case {
        float amount;
        float velocity;
        double peak;
    };
    for (const Case c : {Case{1.0f, 0.5f, 0.5}, Case{0.5f, 0.0f, 0.5}, Case{0.0f, 0.1f, 1.0}, Case{0.25f, 1.0f, 1.0}}) {
        INFO("amount " << c.amount << ", velocity " << c.velocity);
        ModulatorSettings s = env(EnvMode::adsr, 10.0f, 100.0f, 0.5f, 50.0f);
        set(s, EnvSetting::velocity, c.amount);
        Rig rig(s);
        for (const auto& [f, v] : rig.run(8000, {77}, {{500, 0, 60, c.velocity, true}})) {
            REQUIRE(v == Approx(held(static_cast<double>(f - 500), c.peak)).margin(1e-5));
        }
    }
}

TEST_CASE("env: notes on other tracks are ignored", "[modulation][env]")
{
    ModulatorSettings s = env(EnvMode::adsr, 10.0f, 100.0f, 0.5f, 50.0f);
    set(s, EnvSetting::note_track, 1.0f);
    Rig rig(s);
    const auto out = rig.run(12000, {128},
                             {{100, 0, 60, 1.0f, true}, {200, 5, 61, 1.0f, true}, {3000, 1, 62, 1.0f, true},
                              {4000, 0, 60, 0.0f, false}});
    for (const auto& [f, v] : out) {
        REQUIRE(v == Approx(held(static_cast<double>(f - 3000))).margin(1e-5));
    }
}

TEST_CASE("env: GRID triggers on the grid's divisions, the gate half the period, across tempo changes",
          "[modulation][env]")
{
    const double tempos[] = {120.0, 97.3, 174.0, 60.0, 133.7};
    for (const EnvGrid division : {EnvGrid::quarter, EnvGrid::half, EnvGrid::bar}) {
        for (const auto& sizes : block_sizes) {
            INFO("division " << static_cast<int>(division) << ", first block size " << sizes[0]);
            Rig rig(grid_env(division));
            CHECK_FALSE(rig.matrix.hears_notes());
            // The tempo changes every 20000 frames (at a block's start).
            const auto bpm_at = [&](std::int64_t f) { return tempos[(f / 20000) % 5]; };
            const double half = 0.5 * env_grid_beats(division, 4);
            // The boundaries' frames, worked out from the same tempo map.
            std::vector<std::pair<double, bool>> edges; // (frame, trigger)
            const auto out = rig.run(400000, sizes, {}, bpm_at);
            {
                // Replays the blocks' beats to find each half-period's frame.
                std::int64_t f = 0;
                double beat = 0.0;
                std::int64_t next = 0;
                for (std::size_t b = 0; f < 400000; ++b) {
                    const std::int64_t n = std::min<std::int64_t>(sizes[b % sizes.size()], 400000 - f);
                    const double slope = bpm_at(f) / (60.0 * rate);
                    while (static_cast<double>(next) * half < beat + static_cast<double>(n) * slope) {
                        edges.emplace_back(static_cast<double>(f) + (static_cast<double>(next) * half - beat) / slope,
                                           next % 2 == 0);
                        ++next;
                    }
                    f += n;
                    beat += static_cast<double>(n) * slope;
                }
            }
            REQUIRE(edges.size() >= 8);
            std::size_t triggers = 0;
            double trigger = -1.0;
            double release = -1.0;
            std::size_t e = 0;
            for (const auto& [f, v] : out) {
                while (e < edges.size() && edges[e].first <= static_cast<double>(f) + 1e-6) {
                    (edges[e].second ? trigger : release) = edges[e].first;
                    triggers += edges[e].second ? 1 : 0;
                    ++e;
                }
                INFO("frame " << f);
                double expected = 0.0;
                if (trigger >= 0.0) {
                    const double t = std::max(static_cast<double>(f) - trigger, 0.0);
                    expected = release > trigger ? released(static_cast<double>(f) - release, held(release - trigger))
                                                 : held(t);
                }
                REQUIRE(v == Approx(expected).margin(2e-5));
            }
            CHECK(triggers >= 4);
        }
    }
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

// Renders 32 frames; the peak of the left channel.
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

TEST_CASE("env: through the engine, a track's notes shape another track's Level", "[modulation][env][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 96000), 60,
                                                  pun::test::instant_envelope()));
    engine.publish(1, pun::test::sampler_snapshot(pun::test::dc_sample(0.0f, 96000), 60,
                                                  pun::test::instant_envelope()));
    ModulatorSettings s = env(EnvMode::adsr, 10.0f, 100.0f, 0.5f, 50.0f);
    set(s, EnvSetting::note_track, 1.0f);
    REQUIRE(engine.set_modulator(0, s) == ModResult::ok);
    ModAssignment a;
    a.modulator = 0;
    a.target = channel_address(0, ChannelParam::level);
    a.from = 0.0f;
    a.to = -1.0f; // the envelope pulls track 0 down
    REQUIRE(engine.assign_modulation(a) == ModResult::ok);
    // Track 0 sounds throughout; its own note does not trigger the ENV.
    REQUIRE(engine.push_command(Command::make_note_on(60, 1.0f, 0, 0)));
    std::int64_t on = 0;
    std::int64_t off = 0;
    float before = 0.0f;
    float sustained = 0.0f;
    float after = 0.0f;
    for (int b = 0; b < 1500; ++b) {
        const std::int64_t start = static_cast<std::int64_t>(b) * 32;
        if (b == 100) {
            REQUIRE(engine.push_command(Command::make_note_on(64, 1.0f, 11, 1)));
            on = start + 11;
        }
        if (b == 800) {
            REQUIRE(engine.push_command(Command::make_note_off(64, 20, 1)));
            off = start + 20;
        }
        const float peak = render32(engine);
        if (b == 100 || b == 800) {
            continue; // the block's first frame is before the note
        }
        const double expected = b < 100 ? 0.0
                                : b < 800 ? held(static_cast<double>(start - on))
                                          : released(static_cast<double>(start - off), 0.5);
        REQUIRE(engine.modulator_output(0) == Approx(expected).margin(1e-5));
        if (b == 90) {
            before = peak;
        }
        if (b == 700) {
            sustained = peak;
        }
        if (b == 1400) {
            after = peak;
        }
    }
    CHECK(before > 0.1f);
    CHECK(sustained < before * 0.1f); // Level 0 dB pulled down by 0.5 of its 0..1 range: about -33 dB
    CHECK(after == Approx(before).margin(1e-4));
}

TEST_CASE("env: through the engine, GRID fires on the beat", "[modulation][env][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    ModulatorSettings s = env(EnvMode::ad, 0.0f, 400.0f, 0.5f, 50.0f);
    set(s, EnvSetting::trigger, static_cast<float>(EnvTrigger::grid));
    REQUIRE(engine.set_modulator(0, s) == ModResult::ok);
    const double frames_per_beat = 60.0 * rate / engine.tempo_bpm();
    std::size_t fired = 0;
    for (int b = 0; b < 3000; ++b) {
        (void)render32(engine);
        const double beat = engine.grid_beat_position(); // the block's first frame
        INFO("block " << b << ", beat " << beat);
        const double t = (beat - std::floor(beat + 1e-9)) * frames_per_beat;
        const double expected = t < 19200.0 ? curve(t / 19200.0) : 0.0;
        REQUIRE(engine.modulator_output(0) == Approx(expected).margin(1e-3));
        fired += engine.modulator_output(0) == 1.0f ? 1 : 0;
    }
    CHECK(fired >= 3);
}

TEST_CASE("env: running, retriggered and changed does not allocate or lock",
          "[modulation][env][engine][realtime][rt-guard]")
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
            ModulatorSettings s = env(m % 2 == 0 ? EnvMode::adsr : EnvMode::ad, 5.0f * m, 50.0f, 0.4f, 30.0f);
            set(s, EnvSetting::trigger, static_cast<float>(m % 3 == 0 ? EnvTrigger::grid : EnvTrigger::note));
            set(s, EnvSetting::grid_division, static_cast<float>(m % 3));
            set(s, EnvSetting::velocity, 0.5f);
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
            REQUIRE(engine.set_modulator_setting(m, static_cast<std::size_t>(round % 9),
                                                 static_cast<float>(round % 3)) == ModResult::ok);
            const auto pitch = static_cast<std::uint8_t>(60 + round % 5);
            REQUIRE(engine.push_command(Command::make_note_on(pitch, 0.7f, static_cast<std::uint32_t>(round * 7 % 300), 0)));
            REQUIRE(engine.push_command(Command::make_note_off(pitch, static_cast<std::uint32_t>(round * 7 % 300 + 50), 0)));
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
