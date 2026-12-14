// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The pitch envelope (issue #333, ADR 0367): each note starts AMOUNT
// semitones off and falls exponentially to its pitch, to 1% of AMOUNT at
// DECAY. A sine's measured pitch follows the curve; every sample read path
// (the root, a cached copy, a live shifter, a stretched copy, a VARISPEED
// keymap zone) and FM take it; AMOUNT 0 changes nothing, bit for bit; once
// over the voice plays at exactly its own rate; DECAY is modulatable; the
// render doesn't depend on how it is split; and none of it allocates or
// locks on the audio thread.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/keymap.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/oscillator.hpp>
#include <pun/engine/pitch_env.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

using namespace pun::engine;
using Catch::Approx;

namespace {

constexpr double rate = 48000.0;
constexpr std::uint8_t root_note = 60;
constexpr std::uint8_t up = 67;
constexpr double tone = 220.0;

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

enum class Path { root, cached, live, stretched, varispeed, glide, osc, osc_fm };

PitchEnvSettings env(double semitones, double decay_seconds)
{
    PitchEnvSettings p;
    p.semitones = semitones;
    p.decay_seconds = decay_seconds;
    return p;
}

// An engine with `path`'s sound on track 0 and the pitch envelope `pe`, settled.
std::unique_ptr<Engine> engine_for(Path path, const PitchEnvSettings& pe, ViolationHandler handler = nullptr,
                                   void* context = nullptr)
{
    EngineConfig config = manual_config();
    config.violation_handler = handler;
    config.violation_context = context;
    auto engine = std::make_unique<Engine>(config);
    engine->set_master_limit_on(false);
    engine->prepare(rate, 128);
    const auto sound = pun::test::sine_sample(tone, rate, 4.0, 0.5);
    auto s = pun::test::sampler_snapshot(sound, root_note, pun::test::instant_envelope());
    SamplerZone& z = s->zone;
    z.pitch_env = pe;
    if (path == Path::stretched) {
        z.source = sound;
        z.sample = nullptr;
        z.shape.mode = TimeMode::bars;
        z.shape.bars = 1.0; // 4 s in 2 s
        z.shape.tempo_bpm = 120.0;
        z.shape.keep_pitch = true;
    }
    if (path == Path::varispeed) {
        KeymapZone k;
        k.sample = sound;
        k.key_lo = 0;
        k.key_hi = 127;
        k.root_key = root_note;
        k.varispeed = true;
        z.keymap = Keymap::make({k});
    }
    if (path == Path::osc || path == Path::osc_fm) {
        z.osc.wave = OscWave::sine;
    }
    if (path == Path::osc_fm) { // a sine moved by a sine at its own frequency
        z.fm.ratio = 1.0;
        z.fm.amount = 0.5;
        z.fm.envelope = pun::test::instant_envelope();
        z.fm.envelope.sustain_level = 1.0f;
    }
    engine->publish(0, std::move(s));
    if (path == Path::stretched) {
        REQUIRE(engine->render_shape_next(0, SoundSlot::a));
        REQUIRE(engine->render_stretch_next(0, SoundSlot::a));
        REQUIRE(engine->shape_status(0, SoundSlot::a).playing.stretch);
    }
    if (path == Path::cached || path == Path::glide) {
        (void)pun::test::fill_pitch_cache(*engine, {up});
    }
    if (path == Path::glide) {
        REQUIRE(engine->set_track_midi_fx(0, 0, MidiFxType::glide));
        REQUIRE(engine->set_track_midi_fx_param(0, 0, GlideMidiEffect::time, 50.0f));
    }
    (void)pun::test::render_offline(*engine, 256, {});
    return engine;
}

std::vector<float> run(Engine& engine, std::int64_t frames)
{
    return pun::test::render_offline(engine, frames, {}).channels[0];
}

void start(Engine& engine, Path path)
{
    const std::uint8_t first = path == Path::cached || path == Path::live || path == Path::varispeed ? up : root_note;
    REQUIRE(engine.push_command(Command::make_note_on(first, 1.0f)));
    if (path == Path::glide) {
        (void)run(engine, 1920);
        REQUIRE(engine.push_command(Command::make_note_on(up, 1.0f)));
    }
}

// The frequency between the first and last rising zero crossings.
double frequency(std::span<const float> x)
{
    double first = -1.0;
    double last = -1.0;
    int count = -1;
    for (std::size_t i = 1; i < x.size(); ++i) {
        if (x[i - 1] < 0.0f && x[i] >= 0.0f) {
            const double at = static_cast<double>(i) - static_cast<double>(x[i]) / (static_cast<double>(x[i]) - x[i - 1]);
            first = first < 0.0 ? at : first;
            last = at;
            ++count;
        }
    }
    return count > 0 ? count * rate / (last - first) : 0.0;
}

// The pitch ratio the envelope puts a note at, `seconds` after its note on.
double expected_ratio(const PitchEnvSettings& pe, double seconds)
{
    return std::exp2(pe.semitones * std::pow(100.0, -seconds / pe.decay_seconds) / 12.0);
}

// A sine oscillator note on a bare pool from engine time 0: the output for
// `frames` frames, rendered in blocks of `block`.
struct OscRun {
    std::vector<float> out;
    double rate_after = 0.0; // the voice's rate at the end
};

OscRun osc_run(const PitchEnvSettings& pe, std::size_t frames, std::uint32_t block = 128)
{
    VoicePool pool;
    pool.prepare(rate);
    pool.set_vari(1.0);
    auto s = pun::test::sampler_snapshot(pun::test::sine_sample(tone, rate, 0.1, 0.5), root_note,
                                         pun::test::instant_envelope());
    s->zone.osc.wave = OscWave::sine;
    s->zone.pitch_env = pe;
    REQUIRE(pool.note_on(s->zone, s.get(), nullptr, root_note, 1.0f, 0) == KeySource::osc);
    OscRun r;
    r.out.assign(frames, 0.0f);
    std::vector<float> right(frames, 0.0f);
    std::size_t done = 0;
    while (done < frames) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, frames - done));
        pool.render(r.out.data() + done, right.data() + done, n, static_cast<std::int64_t>(done));
        done += n;
    }
    r.rate_after = pool.info(0).rate;
    return r;
}

} // namespace

TEST_CASE("pitch envelope: DECAY is the time to 1% of AMOUNT; the settings clamp", "[pitch-env]")
{
    const PitchEnvTargets t = pitch_env_targets(env(24.0, 0.1), rate);
    CHECK(pitch_env_ratio(t, 0.0) == Approx(4.0));
    CHECK(std::log2(pitch_env_ratio(t, 0.1 * rate)) * 12.0 == Approx(0.24).epsilon(1e-9));
    CHECK(std::log2(pitch_env_ratio(t, 0.2 * rate)) * 12.0 == Approx(0.0024).epsilon(1e-9));
    CHECK(pitch_env_ratio(t, 0.4 * rate) == 1.0); // over: exactly 1
    CHECK(pitch_env_ratio(pitch_env_targets(env(-12.0, 0.05), rate), 0.0) == Approx(0.5));
    CHECK(pitch_env_ratio(pitch_env_targets(env(0.0, 0.05), rate), 0.0) == 1.0);

    PitchEnvSettings wild = env(99.0, 0.0);
    clamp_pitch_env(wild);
    CHECK(wild.semitones == 48.0);
    CHECK(wild.decay_seconds == 0.001);
    wild = env(-99.0, 7.0);
    clamp_pitch_env(wild);
    CHECK(wild.semitones == -48.0);
    CHECK(wild.decay_seconds == 2.0);
    wild = env(std::nan(""), std::nan(""));
    clamp_pitch_env(wild);
    CHECK(wild == PitchEnvSettings{});
    CHECK_FALSE(PitchEnvSettings{}.on());
}

TEST_CASE("pitch envelope: a sine at +24 / 100 ms starts two octaves up and is on its note by DECAY", "[pitch-env][oscillator]")
{
    const PitchEnvSettings pe = env(24.0, 0.1);
    const OscRun r = osc_run(pe, static_cast<std::size_t>(0.4 * rate));
    const double f0 = osc_frequency(static_cast<double>(root_note));
    // Every period's frequency on the curve, at the period's middle.
    std::vector<double> crossings;
    for (std::size_t i = 1; i < r.out.size(); ++i) {
        if (r.out[i - 1] < 0.0f && r.out[i] >= 0.0f) {
            crossings.push_back(static_cast<double>(i) -
                                static_cast<double>(r.out[i]) / (static_cast<double>(r.out[i]) - r.out[i - 1]));
        }
    }
    REQUIRE(crossings.size() > 100);
    double first = 0.0;
    double at_decay = 0.0;
    double late = 0.0;
    for (std::size_t k = 1; k < crossings.size(); ++k) {
        const double f = rate / (crossings[k] - crossings[k - 1]);
        const double mid = 0.5 * (crossings[k] + crossings[k - 1]) / rate;
        CAPTURE(k, mid);
        CHECK(f == Approx(f0 * expected_ratio(pe, mid)).epsilon(0.01));
        if (k == 1) {
            first = f;
        }
        if (at_decay == 0.0 && mid >= 0.1) {
            at_decay = f;
        }
        if (mid >= 0.3) {
            late = f;
        }
    }
    CHECK(first / f0 > 3.6); // ~4x at the start (the first period ends ~1.5 ms in)
    CHECK(first / f0 < 4.0);
    CHECK(at_decay == Approx(f0 * std::exp2(0.24 / 12.0)).epsilon(0.003)); // 0.24 st off at DECAY
    CHECK(late == Approx(f0).epsilon(0.001));
    // Over: exactly the note's own rate.
    CHECK(r.rate_after == osc_run(PitchEnvSettings{}, r.out.size()).rate_after);

    // Down: -12 starts an octave below.
    const OscRun down = osc_run(env(-12.0, 2.0), 4800);
    CHECK(frequency(std::span<const float>(down.out).first(960)) / f0 == Approx(0.5).epsilon(0.04));
}

TEST_CASE("pitch envelope: the sound is the same however the render is split", "[pitch-env][oscillator]")
{
    const PitchEnvSettings pe = env(-30.0, 0.05);
    const auto n = static_cast<std::size_t>(0.2 * rate);
    CHECK(osc_run(pe, n, 128).out == osc_run(pe, n, 37).out);
}

TEST_CASE("pitch envelope: every read path and FM start AMOUNT up and land on the note's own rate",
          "[pitch-env][sampler]")
{
    const Path path = GENERATE(Path::root, Path::cached, Path::live, Path::stretched, Path::varispeed, Path::osc,
                               Path::osc_fm);
    CAPTURE(static_cast<int>(path));
    const PitchEnvSettings pe = env(12.0, 0.2);
    const auto plain = engine_for(path, PitchEnvSettings{});
    start(*plain, path);
    (void)run(*plain, 9600);
    const double unmoved = frequency(run(*plain, 9600));
    REQUIRE(unmoved > 100.0);

    const auto dropped = engine_for(path, pe);
    start(*dropped, path);
    VoicePool pool;
    pool.prepare(rate);
    const auto skip = static_cast<std::int64_t>(path == Path::live ? pool.shifter_latency() : 0) + 480;
    (void)run(*dropped, skip);
    const double early = frequency(run(*dropped, 960)) / unmoved; // 10-30 ms after the sound begins
    if (path == Path::live) { // the shifter's input runs ahead: roughly
        CHECK(early > 1.3);
        CHECK(early < 2.0);
    } else {
        CHECK(early == Approx(expected_ratio(pe, 0.02)).epsilon(0.04));
    }
    // A second on (5 x DECAY: over), at the pitch and rate it would have without.
    (void)run(*dropped, 48000 - skip - 960);
    (void)run(*plain, 48000 - 19200);
    CHECK(frequency(run(*dropped, 4800)) == Approx(unmoved).epsilon(0.002));
    (void)run(*plain, 4800);
    CHECK(dropped->voices().info(0).rate == plain->voices().info(0).rate);
}

TEST_CASE("pitch envelope: AMOUNT 0 renders bit for bit as without it, whatever DECAY", "[pitch-env][sampler]")
{
    const Path path =
        GENERATE(Path::root, Path::cached, Path::live, Path::varispeed, Path::glide, Path::osc, Path::osc_fm);
    CAPTURE(static_cast<int>(path));
    const auto play = [&](const PitchEnvSettings& pe) {
        const auto engine = engine_for(path, pe);
        start(*engine, path);
        return run(*engine, 19200);
    };
    const std::vector<float> want = play(PitchEnvSettings{});
    CHECK(play(env(0.0, 0.001)) == want);
    CHECK(play(env(0.0, 2.0)) == want);
    CHECK(play(env(5.0, 0.1)) != want);
}

TEST_CASE("pitch envelope: DECAY is modulatable; a held note follows it", "[pitch-env][modulation]")
{
    const auto engine = engine_for(Path::osc, env(24.0, 2.0));
    ModulatorSettings macro = default_modulator_settings(ModType::macro);
    macro.values[static_cast<std::size_t>(MacroSetting::value)] = 1.0f;
    macro.values[static_cast<std::size_t>(MacroSetting::smoothing_ms)] = 0.0f;
    REQUIRE(engine->set_modulator(0, macro) == ModResult::ok);
    ModAssignment a;
    a.modulator = 0;
    a.target = sound_address(0, SoundParam::pitch_decay);
    a.from = 0.0f;
    a.to = -1.0f; // all the way down: 1 ms
    REQUIRE(engine->assign_modulation(a) == ModResult::ok);
    (void)run(*engine, 1024);
    const auto unmodulated = engine_for(Path::osc, env(24.0, 2.0));
    start(*engine, Path::osc);
    start(*unmodulated, Path::osc);
    const double f0 = osc_frequency(static_cast<double>(root_note));
    (void)run(*engine, 960);
    (void)run(*unmodulated, 960);
    CHECK(frequency(run(*engine, 960)) == Approx(f0).epsilon(0.002)); // 20 ms on: over
    CHECK(frequency(run(*unmodulated, 960)) / f0 > 3.5); // still near two octaves up

    // The specs: AMOUNT -48..+48 linear, DECAY 1 ms..2 s.
    CHECK(mod_from_unit(sound_param_spec(SoundParam::pitch_env), 0.75f) == Approx(24.0f));
    CHECK(mod_from_unit(sound_param_spec(SoundParam::pitch_decay), 1.0f) == Approx(2.0f));
    CHECK(mod_to_unit(sound_param_spec(SoundParam::pitch_decay), 0.001f) == 0.0f);
}

TEST_CASE("pitch envelope: the set state holds it; an empty track has AMOUNT 0", "[pitch-env][sets]")
{
    SetTrack t;
    CHECK(t.pitch_env == PitchEnvSettings{});
    t.pitch_env = env(-7.5, 0.25);
    const SamplerZone z = zone_of(t);
    CHECK(z.pitch_env == t.pitch_env);
    CHECK(set_track_of(z).pitch_env == t.pitch_env);
    t.pitch_env = env(77.0, -1.0);
    clamp_set_track(t);
    CHECK(t.pitch_env == env(48.0, 0.001));
}

TEST_CASE("pitch envelope: notes on every read path with it don't allocate or lock",
          "[pitch-env][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        for (const Path path : {Path::root, Path::cached, Path::live, Path::stretched, Path::varispeed, Path::glide,
                                Path::osc_fm}) {
            pun::test::ViolationLog log;
            const auto engine = engine_for(path, env(36.0, 0.03), &pun::test::ViolationLog::record, &log);
            ModulatorSettings lfo = default_modulator_settings(ModType::lfo);
            REQUIRE(engine->set_modulator(0, lfo) == ModResult::ok);
            for (int i = 0; i < 12; ++i) {
                start(*engine, path);
                if (i == 6) {
                    ModAssignment a;
                    a.modulator = 0;
                    a.target = sound_address(0, SoundParam::pitch_env);
                    a.from = -0.2f;
                    a.to = 0.2f;
                    REQUIRE(engine->assign_modulation(a) == ModResult::ok);
                }
                (void)run(*engine, 1024);
            }
            CHECK(log.total() == 0);
        }
    }
}
