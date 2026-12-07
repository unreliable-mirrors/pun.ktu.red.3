// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// VARI (issue #296, ADR 0340, 0341): a track's live, tape-style speed. x2
// plays an octave up at twice the speed on every read path (the root, a
// cached copy, SPEED's render, a stretched copy, a VARISPEED keymap zone, a
// live shifter, GLIDE's slide and landing, CHANNELS L) and an oscillator and
// its FM; a held note bends live, with no step in the output, over 20 ms; at
// x1 nothing changes, bit for bit; an LFO sweeps it, clamped; RESUME starts
// where the moved tape is; the set state holds it; and none of it allocates
// or locks on the audio thread.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/keymap.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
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

enum class Path { root, cached, live, speed, stretched, varispeed, glide, channel_l, osc, osc_glide, osc_fm };

// An engine with `path`'s sound on track 0, settled.
std::unique_ptr<Engine> engine_for(Path path, ViolationHandler handler = nullptr, void* context = nullptr)
{
    EngineConfig config = manual_config();
    config.violation_handler = handler;
    config.violation_context = context;
    auto engine = std::make_unique<Engine>(config);
    engine->set_master_limit_on(false);
    engine->prepare(rate, 128);
    const auto n = static_cast<std::size_t>(4.0 * rate);
    const auto sound = path == Path::channel_l
                           ? Sample::make_stereo(rate, pun::test::sine_wave(tone, rate, n, 0.5),
                                                 pun::test::sine_wave(tone * 1.5, rate, n, 0.5))
                           : pun::test::sine_sample(tone, rate, 4.0, 0.5);
    auto s = pun::test::sampler_snapshot(sound, root_note, pun::test::instant_envelope());
    SamplerZone& z = s->zone;
    if (path == Path::channel_l) {
        z.shape.channels = SoundChannels::left;
    }
    if (path == Path::speed || path == Path::stretched) {
        z.source = sound;
        z.sample = nullptr;
        z.shape.mode = path == Path::speed ? TimeMode::speed : TimeMode::bars;
        z.shape.speed = 1.5;
        z.shape.bars = 1.0; // 4 s in 2 s
        z.shape.tempo_bpm = 120.0;
        z.shape.keep_pitch = path == Path::stretched;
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
    if (path == Path::osc || path == Path::osc_glide || path == Path::osc_fm) {
        z.osc.wave = OscWave::sine;
    }
    if (path == Path::osc_fm) { // a sine moved by a sine at its own frequency
        z.fm.ratio = 1.0;
        z.fm.amount = 0.5;
        z.fm.envelope = pun::test::instant_envelope();
        z.fm.envelope.sustain_level = 1.0f;
    }
    engine->publish(0, std::move(s));
    if (path == Path::speed || path == Path::stretched) {
        REQUIRE(engine->render_shape_next(0, SoundSlot::a));
    }
    if (path == Path::stretched) {
        REQUIRE(engine->render_stretch_next(0, SoundSlot::a));
        REQUIRE(engine->shape_status(0, SoundSlot::a).playing.stretch);
    }
    if (path == Path::cached || path == Path::glide) {
        (void)pun::test::fill_pitch_cache(*engine, {up});
    }
    if (path == Path::glide || path == Path::osc_glide) {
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
    if (path == Path::glide || path == Path::osc_glide) {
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

float biggest_step(std::span<const float> x)
{
    float d = 0.0f;
    for (std::size_t i = 1; i < x.size(); ++i) {
        d = std::max(d, std::abs(x[i] - x[i - 1]));
    }
    return d;
}

ModAssignment sweep(float from, float to)
{
    ModAssignment a;
    a.modulator = 0;
    a.target = sound_address(0, SoundParam::vari);
    a.from = from;
    a.to = to;
    return a;
}

ModulatorSettings lfo(float hz)
{
    ModulatorSettings s = default_modulator_settings(ModType::lfo);
    s.values[static_cast<std::size_t>(LfoSetting::rate_mode)] = static_cast<float>(LfoRateMode::free);
    s.values[static_cast<std::size_t>(LfoSetting::free_hz)] = hz;
    return s;
}

} // namespace

TEST_CASE("VARI: x2 is an octave up and x0.5 an octave down on every read path, and a held note bends to it",
          "[vari][sampler]")
{
    const Path path = GENERATE(Path::root, Path::cached, Path::live, Path::speed, Path::stretched, Path::varispeed,
                               Path::glide, Path::channel_l, Path::osc, Path::osc_glide, Path::osc_fm);
    const float vari = GENERATE(2.0f, 0.5f);
    CAPTURE(static_cast<int>(path), vari);
    const auto plain = engine_for(path);
    start(*plain, path);
    (void)run(*plain, 9600);
    const double unmoved = frequency(run(*plain, 9600));
    REQUIRE(unmoved > 100.0);

    // Set before the note.
    const auto before = engine_for(path);
    REQUIRE(before->set_track_vari(0, vari));
    (void)run(*before, 1920);
    start(*before, path);
    (void)run(*before, 9600);
    CHECK(frequency(run(*before, 9600)) == Approx(unmoved * vari).epsilon(0.004));

    // And under a held note: there within 20 ms (a live shifter: + its lead).
    const auto held = engine_for(path);
    start(*held, path);
    (void)run(*held, 9600);
    REQUIRE(held->set_track_vari(0, vari));
    (void)run(*held, 4096);
    CHECK(frequency(run(*held, 9600)) == Approx(unmoved * vari).epsilon(0.004));
    if (path == Path::live) {
        CHECK(held->voices().info(0).source == KeySource::live);
    }
    if (path == Path::glide) { // landed on the copy, at VARI
        CHECK(held->voices().info(0).source == KeySource::cached);
    }
    // Back to x1: exactly the rate it had.
    REQUIRE(held->set_track_vari(0, 1.0f));
    (void)run(*held, 4096);
    CHECK(held->track_vari_now(0) == 1.0f);
    CHECK(held->voices().info(0).rate == plain->voices().info(0).rate);
}

TEST_CASE("VARI: a one-shot ends in half the time at x2, its envelope's times as they were", "[vari][sampler]")
{
    const bool live = GENERATE(false, true);
    CAPTURE(live);
    const auto length = [&](float vari) {
        Engine engine(manual_config());
        REQUIRE(engine.set_track_vari(0, vari));
        engine.prepare(rate, 128);
        engine.publish(0, pun::test::sampler_snapshot(pun::test::sine_sample(tone, rate, 0.5, 0.5), root_note,
                                                      pun::test::instant_envelope()));
        (void)run(engine, 128);
        REQUIRE(engine.push_command(Command::make_note_on(live ? up : root_note, 1.0f)));
        std::int64_t n = 0;
        do {
            (void)run(engine, 16);
            n += 16;
        } while (engine.voices().active_voices() > 0 && n < 96000);
        return static_cast<double>(n);
    };
    VoicePool pool;
    pool.prepare(rate);
    const double latency = live ? pool.shifter_latency() : 0.0;
    CHECK(length(1.0f) == Approx(24000.0 + latency).margin(32.0));
    CHECK(length(2.0f) == Approx(12000.0 + latency).margin(32.0));
    CHECK(length(0.5f) == Approx(48000.0 + latency).margin(32.0));

    // A release takes its own time.
    const auto release = [](float vari) {
        Engine engine(manual_config());
        REQUIRE(engine.set_track_vari(0, vari));
        engine.prepare(rate, 128);
        AmpEnvelopeSettings amp = pun::test::instant_envelope();
        amp.release_seconds = 0.1;
        engine.publish(0, pun::test::sampler_snapshot(pun::test::sine_sample(tone, rate, 4.0, 0.5), root_note, amp));
        REQUIRE(engine.push_command(Command::make_note_on(root_note, 1.0f)));
        (void)run(engine, 1280);
        REQUIRE(engine.push_command(Command::make_note_off(root_note)));
        int blocks = 0;
        while (engine.voices().active_voices() > 0 && blocks < 1000) {
            (void)run(engine, 16);
            ++blocks;
        }
        return blocks;
    };
    CHECK(release(4.0f) == release(1.0f));
}

TEST_CASE("VARI: a turned knob is a 20 ms ramp, linear in pitch, with no step in the sound", "[vari][sampler]")
{
    VoicePool pool;
    pool.prepare(rate);
    pool.set_vari(1.0);
    std::vector<float> l(16);
    std::vector<float> r(16);
    std::int64_t t = 0;
    const auto step = [&] {
        pool.render(l.data(), r.data(), 16, t);
        t += 16;
        return std::log2(pool.vari());
    };
    CHECK(step() == 0.0);
    pool.set_vari(4.0);
    for (int i = 1; i < 60; ++i) {
        CHECK(step() == Approx(2.0 * i / 60.0).margin(1e-9));
    }
    (void)step();
    CHECK(pool.vari() == 4.0);
    pool.set_vari(100.0); // clamped
    for (int i = 0; i < 60; ++i) {
        (void)step();
    }
    CHECK(pool.vari() == 4.0);

    const Path path = GENERATE(Path::root, Path::cached, Path::live, Path::glide, Path::osc);
    CAPTURE(static_cast<int>(path));
    const auto engine = engine_for(path);
    start(*engine, path);
    (void)run(*engine, 9600);
    REQUIRE(engine->set_track_vari(0, 2.0f));
    const std::vector<float> moving = run(*engine, 4096);
    // No frame-to-frame step over the settled octave's steepest slope.
    CHECK(biggest_step(moving) < 1.1f * biggest_step(run(*engine, 4096)));
}

TEST_CASE("VARI: at x1 the sound is the same bit for bit, before and after a move", "[vari][sampler]")
{
    const Path path = GENERATE(Path::root, Path::cached, Path::live, Path::varispeed, Path::glide, Path::osc, Path::osc_fm);
    CAPTURE(static_cast<int>(path));
    const auto play = [&](Engine& engine) {
        start(engine, path);
        return run(engine, 19200);
    };
    const auto untouched = engine_for(path);
    (void)run(*untouched, 8192);
    const std::vector<float> want = play(*untouched);
    const auto moved = engine_for(path);
    REQUIRE(moved->set_track_vari(0, 3.3f));
    (void)run(*moved, 4096);
    REQUIRE(moved->set_track_vari(0, 1.0f));
    (void)run(*moved, 4096);
    CHECK(play(*moved) == want);
}

TEST_CASE("VARI: the sound is the same however the render is split", "[vari][sampler]")
{
    const Path path = GENERATE(Path::root, Path::live, Path::varispeed, Path::osc_glide, Path::osc_fm);
    CAPTURE(static_cast<int>(path));
    const auto play = [&](std::uint32_t piece) {
        const auto engine = engine_for(path);
        REQUIRE(engine->set_modulator(0, lfo(3.0f)) == ModResult::ok);
        REQUIRE(engine->assign_modulation(sweep(-0.3f, 0.3f)) == ModResult::ok);
        (void)run(*engine, 128);
        start(*engine, path);
        // The blocks stay 128 frames; note offs of a silent key split the voices' renders in them.
        pun::test::OfflineRenderOptions options;
        for (std::int64_t t = piece; piece > 0 && t < 9600; t += piece) {
            options.script.push_back({engine->sample_time() + t, Command::make_note_off(5)});
        }
        return pun::test::render_offline(*engine, 9600, options).channels[0];
    };
    CHECK(play(0) == play(77));
}

TEST_CASE("VARI: an LFO sweeps it, clamped to x0.25..x4", "[vari][modulation]")
{
    const auto engine = engine_for(Path::osc);
    start(*engine, Path::osc);
    REQUIRE(engine->set_track_vari(0, 2.0f));
    REQUIRE(engine->set_modulator(0, lfo(2.0f)) == ModResult::ok);
    REQUIRE(engine->assign_modulation(sweep(-1.0f, 1.0f)) == ModResult::ok);
    (void)run(*engine, 2048);
    float lo = 10.0f;
    float hi = 0.0f;
    for (int i = 0; i < 400; ++i) { // over a second
        (void)run(*engine, 128);
        lo = std::min(lo, engine->track_vari_now(0));
        hi = std::max(hi, engine->track_vari_now(0));
        CHECK(engine->voices().info(0).rate == Approx(261.6256 / rate * engine->track_vari_now(0)).epsilon(1e-4));
    }
    CHECK(lo == Approx(0.25f));
    CHECK(hi == Approx(4.0f));
    CHECK(engine->track_vari(0) == 2.0f); // the base stays
    REQUIRE(engine->clear_modulator(0) == ModResult::ok);
    (void)run(*engine, 2048);
    CHECK(engine->track_vari_now(0) == 2.0f);

    // A semitone is 1/48 of the range.
    CHECK(mod_to_unit(sound_param_spec(SoundParam::vari), 1.0f) == 0.5f);
    CHECK(mod_from_unit(sound_param_spec(SoundParam::vari), 0.5f + 12.0f / 48.0f) == Approx(2.0f));
}

TEST_CASE("VARI: RESUME starts where the moved tape is", "[vari][tape]")
{
    const bool live = GENERATE(false, true);
    CAPTURE(live);
    VoicePool pool(4, 2, 2);
    pool.prepare(rate);
    const auto s = pun::test::sampler_snapshot(pun::test::sine_sample(tone, rate, 4.0, 0.5), root_note, pun::test::instant_envelope());
    s->zone.tape.on = true;
    s->zone.tape.length_seconds = 4.0;
    s->zone.tape.mode = TapeMode::resume;
    s->zone.may_play_uncached = true;
    const std::uint8_t key = live ? up : root_note;
    std::vector<float> l(128);
    std::vector<float> r(128);
    pool.set_vari(1.0);
    pool.set_loop(s->zone);
    REQUIRE(pool.note_on(s->zone, s.get(), nullptr, key, 1.0f, 0) == (live ? KeySource::live : KeySource::root));
    std::int64_t t = 0;
    for (int b = 0; b < 375; ++b) { // 1 s: up and down between x0.5 and x2, then x1.5
        pool.set_vari(b < 300 ? std::exp2(std::sin(b * 0.05)) : 1.5);
        pool.render(l.data(), r.data(), 128, t);
        t += 128;
    }
    // A live key's path is what a strike hears from shifter_latency() on.
    const double at = pool.info(0).position + (live ? pool.shifter_latency() * 1.5 : 0.0);
    CHECK(pool.key_position(key, t) == Approx(at).margin(2.0));
}

TEST_CASE("VARI: the setter clamps, counts as a set change, and the set state holds it", "[vari][sets]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 128);
    CHECK(engine.track_vari(0) == 1.0f);
    const std::uint64_t revision = engine.set_revision();
    REQUIRE(engine.set_track_vari(0, 1.0f));
    CHECK(engine.set_revision() == revision);
    REQUIRE(engine.set_track_vari(3, 9.0f));
    CHECK(engine.track_vari(3) == 4.0f);
    CHECK(engine.set_revision() > revision);
    REQUIRE(engine.set_track_vari(0, 0.0f));
    CHECK(engine.track_vari(0) == 0.25f);
    CHECK_FALSE(engine.set_track_vari(0, std::numeric_limits<float>::quiet_NaN()));
    CHECK_FALSE(engine.set_track_vari(engine.track_count(), 1.0f));
    const SetState saved = engine.capture_set();
    Engine other(manual_config());
    other.prepare(rate, 128);
    REQUIRE(other.restore_set(saved));
    CHECK(other.track_vari(0) == 0.25f);
    CHECK(other.track_vari(1) == 1.0f);
    CHECK(other.track_vari(3) == 4.0f);
    REQUIRE(other.reset_track(3));
    CHECK(other.track_vari(3) == 1.0f);
}

TEST_CASE("the sinc resampler reads a pair of channels as one by one", "[resampler][vari]")
{
    const SincTable table;
    const SincResampler sinc(table);
    const auto a = pun::test::sine_sample(3000.0, rate, 0.02, 0.5);
    const auto b = pun::test::sine_sample(5111.0, rate, 0.02, 0.5);
    // Not bit for bit: on arm64 the compiler fuses multiply-adds differently in
    // the two loops.
    constexpr float tolerance = 1e-6f;
    for (const double speed : {0.5, 1.0, 1.01, 1.7, -2.0, 4.0}) {
        for (double p = -0.9; p < 960.0; p += 7.37) {
            float l = 0.0f;
            float r = 0.0f;
            sinc.read_pair(a->channel(0), b->channel(0), p, speed, l, r);
            REQUIRE(std::abs(l - sinc.read(a->channel(0), p, speed)) <= tolerance);
            REQUIRE(std::abs(r - sinc.read(b->channel(0), p, speed)) <= tolerance);
        }
    }
}

TEST_CASE("VARI: moving it under notes on every read path does not allocate or lock",
          "[vari][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        for (const Path path : {Path::root, Path::cached, Path::live, Path::varispeed, Path::glide, Path::channel_l,
                                Path::osc_fm}) {
            pun::test::ViolationLog log;
            const auto engine = engine_for(path, &pun::test::ViolationLog::record, &log);
            REQUIRE(engine->set_modulator(0, lfo(5.0f)) == ModResult::ok);
            start(*engine, path);
            for (int i = 0; i < 20; ++i) {
                REQUIRE(engine->set_track_vari(0, 0.25f + 0.19f * static_cast<float>(i)));
                if (i == 10) {
                    REQUIRE(engine->assign_modulation(sweep(-0.5f, 0.5f)) == ModResult::ok);
                }
                (void)run(*engine, 512);
            }
            CHECK(log.total() == 0);
        }
    }
}
