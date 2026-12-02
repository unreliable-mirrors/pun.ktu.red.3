// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Non-destructive trim and varispeed time (issue #11, ADR 0024-0026).

#include "support/offline_render.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/sound_shape.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <thread>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::ProjectSnapshot;
using pun::engine::read_shape;
using pun::engine::render_shape;
using pun::engine::Sample;
using pun::engine::ShapeReadout;
using pun::engine::SincTable;
using pun::engine::SoundShape;
using pun::engine::TimeMode;
using pun::test::render_seconds;
using Catch::Approx;

namespace {

constexpr double rate = 48000.0;
constexpr double tone_hz = 220.0;

// A 4-bar take at 120 BPM: 8 s, mono, a 220 Hz sine.
std::shared_ptr<const Sample> four_bar_take()
{
    return pun::test::sine_sample(tone_hz, rate, 8.0, 0.5);
}

SoundShape bars(double n, double tempo = 120.0)
{
    SoundShape s;
    s.mode = TimeMode::bars;
    s.bars = n;
    s.tempo_bpm = tempo;
    s.keep_pitch = false; // tape-style (issue #188: KEEP PITCH is stretch_render_test's)
    return s;
}

SoundShape speed(double x, std::int64_t start = 0, std::int64_t end = -1)
{
    SoundShape s;
    s.mode = TimeMode::speed;
    s.speed = x;
    s.start = start;
    s.end = end;
    return s;
}

// Engine with no background renders: pitch cache and shaper only on request.
EngineConfig manual_engine()
{
    EngineConfig config = pun::test::manual_pitch_cache();
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    return config;
}

std::unique_ptr<ProjectSnapshot> shaped(std::shared_ptr<const Sample> source, const SoundShape& shape)
{
    auto s = pun::test::sampler_snapshot(nullptr, 60, pun::test::instant_envelope());
    s->zone.source = std::move(source);
    s->zone.shape = shape;
    return s;
}

double cents(double measured, double expected)
{
    return pun::test::cents_between(measured, expected);
}

// Frequency over the middle of a channel (away from the trim edges).
double middle_frequency(std::span<const float> audio, double sample_rate)
{
    const std::size_t quarter = audio.size() / 4;
    return pun::test::estimate_frequency(audio.subspan(quarter, audio.size() / 2), sample_rate);
}

} // namespace

TEST_CASE("shape: a 4-bar take at 120 BPM set to 2 bars plays at 2x and +12 semitones")
{
    const auto take = four_bar_take();
    const ShapeReadout r = read_shape(*take, bars(2.0));
    CHECK(r.speed == Approx(2.0).margin(1e-12));
    CHECK(r.semitones == Approx(12.0).margin(1e-9));
    CHECK(r.seconds == Approx(4.0).margin(1e-12));
    CHECK(r.bars == Approx(2.0).margin(1e-12));
    CHECK_FALSE(r.as_is);

    Engine engine(manual_engine());
    engine.prepare(rate, 128);
    engine.publish(shaped(take, bars(2.0)));
    CHECK(engine.playing_sound() == nullptr); // a new source: published once rendered
    CHECK_FALSE(engine.shape_status().up_to_date);
    REQUIRE(engine.render_shape_next());
    CHECK_FALSE(engine.render_shape_next());

    const auto sound = engine.playing_sound();
    REQUIRE(sound != nullptr);
    const std::int64_t two_bars = 192000; // 4 s at 48 kHz
    CHECK(std::llabs(sound->frames() - two_bars) <= 1);
    CHECK(sound->frames() == r.frames);
    CHECK(sound->sample_rate() == rate);
    const Engine::ShapeStatus status = engine.shape_status();
    CHECK(status.up_to_date);
    CHECK(status.playing.speed == Approx(2.0).margin(1e-12));

    const double f_render = middle_frequency({sound->channel(0), static_cast<std::size_t>(sound->frames())}, rate);
    CHECK(std::abs(cents(f_render, 2.0 * tone_hz)) <= 1.0);

    // Played at the root through the engine (root 60: the sound as is).
    pun::test::OfflineRenderOptions options;
    options.channels = 1;
    options.script = {{0, Command::make_note_on(60, 1.0f)}};
    const auto out = render_seconds(engine, 1.0, options);
    const double f_played = middle_frequency(out.channels[0], rate);
    const double st = 12.0 * std::log2(f_played / tone_hz);
    std::printf("shape 2 bars: %lld frames (target %lld), rendered %+.4f cents, played %+.4f ST\n",
                static_cast<long long>(sound->frames()), static_cast<long long>(two_bars),
                cents(f_render, 2.0 * tone_hz), st);
    CHECK(std::abs(st - 12.0) <= 0.01); // +-1 cent
}

TEST_CASE("shape: speed 1.500 gives the matching duration and +7.02 ST")
{
    const auto take = four_bar_take();
    const ShapeReadout r = read_shape(*take, speed(1.5));
    CHECK(r.speed == 1.5);
    CHECK(r.seconds == Approx(8.0 / 1.5));
    CHECK(r.bars == Approx(4.0 / 1.5)); // at the setting's 120 BPM
    CHECK(std::round(r.semitones * 100.0) / 100.0 == Approx(7.02));
    CHECK(r.frames == 256000);

    // The same speed set as a duration, in seconds and in bars.
    SoundShape secs;
    secs.mode = TimeMode::seconds;
    secs.seconds = 8.0 / 1.5;
    CHECK(read_shape(*take, secs).speed == Approx(1.5).margin(1e-12));
    CHECK(read_shape(*take, bars(4.0 / 1.5)).speed == Approx(1.5).margin(1e-12));
    // Bars use the tempo stored with the setting: 4 bars at 60 BPM is 16 s.
    CHECK(read_shape(*take, bars(4.0, 60.0)).speed == Approx(0.5).margin(1e-12));
    CHECK(read_shape(*take, speed(1.5)).bars == Approx(4.0 / 1.5));
    SoundShape slow_tempo = speed(1.5);
    slow_tempo.tempo_bpm = 60.0;
    CHECK(read_shape(*take, slow_tempo).bars == Approx(2.0 / 1.5));

    const SincTable table;
    const auto sound = render_shape(*take, r, table);
    CHECK(sound->frames() == r.frames);
    const double f = middle_frequency({sound->channel(0), static_cast<std::size_t>(sound->frames())}, rate);
    std::printf("shape 1.5x: %+.4f cents off +7.0196 ST\n", cents(f, 1.5 * tone_hz));
    CHECK(std::abs(cents(f, 1.5 * tone_hz)) <= 1.0);
}

TEST_CASE("shape: trim is a setting; the source stays whole")
{
    std::vector<float> ramp(4000);
    for (std::size_t i = 0; i < ramp.size(); ++i) {
        ramp[i] = static_cast<float>(i) / 4000.0f;
    }
    const auto source = Sample::make_stereo(rate, ramp, ramp);

    const ShapeReadout r = read_shape(*source, speed(1.0, 1000, 2000));
    CHECK(r.start == 1000);
    CHECK(r.end == 2000);
    CHECK(r.frames == 1000);
    CHECK_FALSE(r.as_is);
    const SincTable table;
    const auto trimmed = render_shape(*source, r, table);
    REQUIRE(trimmed->frames() == 1000);
    REQUIRE(trimmed->channel_count() == 2);
    for (std::int64_t i = 0; i < 1000; ++i) {
        REQUIRE(trimmed->channel(0)[i] == ramp[static_cast<std::size_t>(1000 + i)]); // speed 1: the frames exactly
        REQUIRE(trimmed->channel(1)[i] == ramp[static_cast<std::size_t>(1000 + i)]);
    }
    CHECK(source->frames() == 4000);

    // Clamping, the whole source, invalid values.
    CHECK(read_shape(*source, speed(1.0)).as_is);
    CHECK(read_shape(*source, speed(1.0, -5, 99999)).as_is);
    const ShapeReadout one = read_shape(*source, speed(1.0, 5000, 10));
    CHECK(one.start == 3999);
    CHECK(one.end == 4000);
    CHECK(read_shape(*source, speed(100.0)).speed == SoundShape::max_speed);
    CHECK(read_shape(*source, speed(0.0)).speed == 1.0);
    CHECK(read_shape(*source, bars(-1.0)).speed == 1.0);

    // The whole source at speed 1 is played as is, with no render.
    Engine engine(manual_engine());
    engine.prepare(rate, 128);
    engine.publish(shaped(source, speed(1.0)));
    CHECK(engine.playing_sound() == source);
    CHECK_FALSE(engine.render_shape_next());
    CHECK(engine.shape_status().up_to_date);
}

TEST_CASE("shape: changing it while a note sounds keeps the note; new notes use the new render")
{
    const auto take = pun::test::sine_sample(tone_hz, rate, 2.0, 0.5);
    pun::test::OfflineRenderOptions options;
    options.channels = 1;

    // Reference: shape A all along.
    Engine reference(manual_engine());
    reference.prepare(rate, 128);
    reference.publish(shaped(take, speed(1.25)));
    REQUIRE(reference.render_shape_next());
    options.script = {{0, Command::make_note_on(60, 1.0f)}};
    const auto ref_a = render_seconds(reference, 0.25, options);
    options.script = {};
    for (int i = 0; i < 20; ++i) {
        (void)pun::test::render_offline(reference, 128, options);
    }
    const auto ref_b = render_seconds(reference, 0.25, options);

    Engine engine(manual_engine());
    engine.prepare(rate, 128);
    engine.publish(shaped(take, speed(1.25)));
    REQUIRE(engine.render_shape_next());
    options.script = {{0, Command::make_note_on(60, 1.0f)}};
    const auto out_a = render_seconds(engine, 0.25, options);
    // While it sounds: move S/E and the speed, many times, rendering some.
    // The last setting is kept as published: 0.75 + 0.01 * i computed here
    // may round otherwise than the constant 0.75 + 0.01 * 19 (Clang fuses
    // the multiply and add on arm64, issue #268).
    SoundShape last_setting;
    for (int i = 0; i < 20; ++i) {
        last_setting = speed(0.75 + 0.01 * i, 100 * i, 90000 - 100 * i);
        engine.publish(shaped(take, last_setting));
        if (i % 5 == 0) {
            REQUIRE(engine.render_shape_next());
        }
        options.script = {};
        (void)pun::test::render_offline(engine, 128, options); // the audio thread picks it up
    }
    REQUIRE(engine.render_shape_next()); // the last setting
    const auto out_b = render_seconds(engine, 0.25, options);
    CHECK(out_a.channels[0] == ref_a.channels[0]);
    CHECK(out_b.channels[0] == ref_b.channels[0]); // the sounding note is untouched

    // A new note plays the last render.
    const ShapeReadout last = read_shape(*take, last_setting);
    CHECK(engine.shape_status().playing.same_render(last));
    const std::int64_t t = engine.sample_time();
    options.script = {{t, Command::make_note_off(60)}, {t + 64, Command::make_note_on(60, 1.0f)}};
    const auto out_c = render_seconds(engine, 0.5, options);
    const std::span<const float> c(out_c.channels[0]);
    const double f = pun::test::estimate_frequency(c.subspan(4800, 14400), rate);
    CHECK(std::abs(cents(f, tone_hz * last.speed)) <= 1.0);
}

TEST_CASE("shape: a burst of 1000 settings renders exactly the last; old sounds are freed")
{
    const auto take = four_bar_take();

    SECTION("manual: one render for the burst")
    {
        Engine engine(manual_engine());
        engine.prepare(rate, 128);
        engine.publish(shaped(take, speed(1.5)));
        REQUIRE(engine.render_shape_next());
        pun::test::OfflineRenderOptions options;
        options.script = {{engine.sample_time(), Command::make_note_on(60, 1.0f)},
                          {engine.sample_time() + 256, Command::make_note_off(60)}};
        (void)render_seconds(engine, 0.1, options); // the voices played it
        std::weak_ptr<const Sample> first = engine.playing_sound();
        REQUIRE_FALSE(first.expired());

        for (int i = 0; i < 1000; ++i) {
            engine.publish(shaped(take, speed(0.5 + 0.001 * i, i, 300000 + i)));
        }
        REQUIRE(engine.render_shape_next());
        CHECK_FALSE(engine.render_shape_next());
        const Engine::ShapeStatus s = engine.shape_status();
        CHECK(s.renders.renders == 2);
        CHECK(s.renders.coalesced == 999);
        CHECK(s.up_to_date);
        CHECK(s.playing.same_render(read_shape(*take, speed(0.5 + 0.001 * 999, 999, 300999))));

        // The audio thread swaps; housekeeping frees the old sound (the
        // debug guard would trap a free on the audio thread).
        options.script = {};
        (void)render_seconds(engine, 0.05, options);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!first.expired() && std::chrono::steady_clock::now() < deadline) {
            (void)render_seconds(engine, 0.01, options);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(first.expired());
    }

    SECTION("background: renders coalesce, the last setting wins")
    {
        Engine engine(pun::test::manual_pitch_cache());
        engine.prepare(rate, 128);
        for (int i = 0; i < 1000; ++i) {
            engine.publish(shaped(take, speed(1.1 + 0.001 * i)));
        }
        REQUIRE(engine.wait_for_shape(std::chrono::seconds(30)));
        const Engine::ShapeStatus s = engine.shape_status();
        CHECK(s.up_to_date);
        CHECK(s.requested.speed == 1.1 + 0.001 * 999);
        CHECK(s.playing.speed == 1.1 + 0.001 * 999);
        CHECK(engine.playing_sound()->frames() == s.requested.frames);
        CHECK(s.renders.renders + s.renders.coalesced == 1000);
        CHECK(s.renders.renders < 1000);
        std::printf("burst of 1000: %llu renders, %llu coalesced\n",
                    static_cast<unsigned long long>(s.renders.renders),
                    static_cast<unsigned long long>(s.renders.coalesced));
    }
}

TEST_CASE("shape: other snapshot changes go live with the current render")
{
    const auto take = four_bar_take();
    Engine engine(manual_engine());
    engine.prepare(rate, 128);
    engine.publish(shaped(take, speed(2.0)));
    REQUIRE(engine.render_shape_next());
    const auto at_2x = engine.playing_sound();

    // A new speed waits for its render; the old render keeps playing.
    engine.publish(shaped(take, speed(1.5)));
    CHECK(engine.playing_sound() == at_2x);
    CHECK_FALSE(engine.shape_status().up_to_date);
    CHECK(engine.shape_status().requested.speed == 1.5);
    // Back to 2x before it renders: nothing to render, the waiting job is dropped.
    engine.publish(shaped(take, speed(2.0)));
    CHECK(engine.shape_status().up_to_date);
    CHECK_FALSE(engine.render_shape_next());

    // Without a source, the zone's sample plays as given.
    auto plain = pun::test::sampler_snapshot(take);
    engine.publish(std::move(plain));
    CHECK(engine.playing_sound() == take);
    CHECK_FALSE(engine.shape_status().shaping);
}
