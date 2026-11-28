// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Pitches (issue #9, ADR 0024, 0027): keys other than the root pitch-shift
// the sound and keep its duration. A pitch cache renders a copy per key off
// the audio thread; a cached key plays its copy through the plain voice
// path. Un-cached keys of a zone that may play them (the selected track)
// play through a small pool of live shifters; other zones don't sound them.
// The root plays the sound as is, bit-exact with issue #4's voice.
//
// Most tests use manual_pitch_cache(): the cache renders only when the test
// asks, so what is cached when is exact.

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/amp_envelope.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/pitch_cache.hpp>
#include <pun/engine/pitch_shifter.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/voice_pool.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <thread>
#include <vector>

using pun::engine::AmpEnvelope;
using pun::engine::AmpEnvelopeSettings;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::KeySource;
using pun::engine::SincResampler;
using pun::engine::SincTable;
using pun::engine::Sample;
using pun::test::AudioBuffer;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;
using pun::test::ViolationLog;

namespace {

constexpr double rate48 = 48000.0;

// Renders `frames` more frames; script times count from where the engine is.
AudioBuffer play(Engine& engine, std::int64_t frames, Script script, std::uint32_t channels = 1,
                 BlockSizes blocks = BlockSizes::fixed(128), std::vector<Event>* events = nullptr)
{
    for (auto& c : script) {
        c.time += engine.sample_time();
    }
    OfflineRenderOptions options;
    options.channels = channels;
    options.blocks = std::move(blocks);
    options.script = std::move(script);
    options.events = events;
    return pun::test::render_offline(engine, frames, options);
}

// Engine sample time at which the voice count last dropped to 0.
std::int64_t silent_from(const std::vector<Event>& events)
{
    std::int64_t t = -1;
    for (const Event& e : events) {
        if (e.type == EventType::voice_count && e.payload.voice_count.active_voices == 0) {
            t = e.sample_time;
        }
    }
    return t;
}

std::size_t count_not_cached(const std::vector<Event>& events, std::uint8_t note)
{
    return static_cast<std::size_t>(std::count_if(events.begin(), events.end(), [note](const Event& e) {
        return e.type == EventType::key_not_cached && e.payload.key_not_cached.note == note;
    }));
}

// First frame whose 64-frame RMS reaches `fraction` of `level`.
std::int64_t onset(std::span<const float> s, double level, double fraction)
{
    for (std::size_t i = 0; i + 64 <= s.size(); ++i) {
        if (pun::test::rms(s.subspan(i, 64)) >= fraction * level) {
            return static_cast<std::int64_t>(i);
        }
    }
    return -1;
}

std::unique_ptr<pun::engine::ProjectSnapshot> zone_snapshot(std::shared_ptr<const Sample> sample, std::uint8_t root,
                                                            bool may_play_uncached,
                                                            AmpEnvelopeSettings amp = AmpEnvelopeSettings{})
{
    auto s = pun::test::sampler_snapshot(std::move(sample), root, amp);
    s->zone.may_play_uncached = may_play_uncached;
    return s;
}

} // namespace

TEST_CASE("live shifter latency and settings", "[pitch-shift][latency]")
{
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        Engine engine;
        engine.prepare(rate, 128);
        const auto& pool = engine.voices();
        CHECK(pool.live_shifter_count() == pun::engine::VoicePool::default_live_shifters);
        for (const std::uint32_t channels : {1u, 2u}) {
            const pun::engine::PitchShifter& s = pool.shifter(channels);
            REQUIRE(s.configured());
            CHECK(s.channels() == channels);
            CHECK(s.output_latency() == pool.shifter_latency());
        }
        const pun::engine::PitchShifter& s = pool.shifter(1);
        std::printf("live shifter at %.0f Hz: block %u, interval %u frames; shifter latency %u + %u = %u frames; "
                    "a live note sounds %u frames = %.2f ms after its note on\n",
                    rate, s.block_frames(), s.interval_frames(), s.input_latency(), s.library_output_latency(),
                    s.input_latency() + s.library_output_latency(), pool.shifter_latency(),
                    1000.0 * pool.shifter_latency() / rate);
    }
}

TEST_CASE("cached and live keys play at 2^((note - root) / 12) within 5 cents and keep the duration",
          "[pitch-shift][pitch]")
{
    // Root 60, notes 48, 55, 67, 72: the patched library (issues #31-#33),
    // through the cache's full-quality render and through a live shifter.
    const auto sample = pun::test::sine_sample(pun::test::middle_c_hz, rate48, 2.0, 0.5);
    double worst[2] = {0.0, 0.0};
    for (const bool cached : {true, false}) {
        for (const int note : {60, 48, 55, 67, 72}) {
            Engine engine(pun::test::manual_pitch_cache({}, 0));
            engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
            engine.prepare(rate48, 128);
            const std::uint32_t latency = engine.voices().shifter_latency();
            pun::test::publish_sampler(engine, sample, 60);
            if (cached) {
                pun::test::fill_pitch_cache(engine, {static_cast<std::uint8_t>(note)});
            }
            std::vector<Event> events;
            AudioBuffer out = play(engine, 128, {{0, Command::make_note_on(static_cast<std::uint8_t>(note), 1.0f)}}, 1,
                                   BlockSizes::fixed(128), &events);
            const KeySource expected_source = note == 60 ? KeySource::root : cached ? KeySource::cached : KeySource::live;
            CHECK(engine.voices().info(0).source == expected_source);
            const AudioBuffer rest = play(engine, 3 * 48000 - 128, {}, 1, BlockSizes::fixed(128), &events);
            out.channels[0].insert(out.channels[0].end(), rest.channels[0].begin(), rest.channels[0].end());
            const auto steady = std::span<const float>(out.channels[0]).subspan(9600, 24000);
            const double expected = pun::test::middle_c_hz * std::exp2((note - 60) / 12.0);
            const double measured = pun::test::peak_frequency(steady, rate48, expected / 1.06, expected * 1.06);
            const double cents = pun::test::cents_between(measured, expected);
            const std::int64_t duration = silent_from(events);
            INFO((cached ? "cached" : "live") << " note " << note << ": expected " << expected << " Hz, measured "
                                             << measured << " Hz, " << cents << " cents; duration " << duration
                                             << " frames");
            CHECK(std::fabs(cents) < 5.0);
            worst[cached ? 0 : 1] = std::max(worst[cached ? 0 : 1], std::fabs(cents));
            if (note == 60 || cached) {
                CHECK(duration == 96000); // the cache keeps the duration exactly
            } else {
                CHECK(duration == 96000 + latency); // as long, starting `latency` late
            }
            CHECK(pun::test::all_zero(
                std::span<const float>(out.channels[0]).subspan(static_cast<std::size_t>(duration))));
        }
    }
    std::printf("pitch: worst error over notes 48-72 (root 60): cached %.4f cents, live %.4f cents\n", worst[0],
                worst[1]);
}

TEST_CASE("fine tune shifts every key, the root included, by the given cents", "[pitch-shift][pitch]")
{
    const auto sample = pun::test::sine_sample(pun::test::middle_c_hz, rate48, 2.0, 0.5);
    for (const double tune : {25.0, -50.0}) {
        for (const int note : {60, 64}) {
            for (const bool cached : {true, false}) {
                Engine engine(pun::test::manual_pitch_cache({}, 0));
                engine.prepare(rate48, 256);
                pun::test::publish_sampler(engine, sample, 60, {}, tune);
                if (cached) {
                    pun::test::fill_pitch_cache(engine, {static_cast<std::uint8_t>(note)});
                }
                const AudioBuffer out =
                    play(engine, 60000, {{0, Command::make_note_on(static_cast<std::uint8_t>(note), 1.0f)}});
                CHECK(engine.voices().info(0).source == (cached ? KeySource::cached : KeySource::live));
                const double expected = pun::test::middle_c_hz * std::exp2((note - 60 + tune / 100.0) / 12.0);
                const double measured =
                    pun::test::peak_frequency(std::span<const float>(out.channels[0]).subspan(9600, 24000), rate48,
                                              expected / 1.06, expected * 1.06);
                INFO("tune " << tune << " note " << note << (cached ? " cached" : " live") << " measured " << measured);
                CHECK(std::fabs(pun::test::cents_between(measured, expected)) < 5.0);
            }
        }
    }
}

TEST_CASE("the root key plays the sound as is, bit-exact with the rate-based voice", "[pitch-shift][bypass]")
{
    // The reference is issue #4's voice written out: the sample read with
    // the zone's default resampler (windowed sinc since issue #10) at
    // rate = sample rate / engine rate, times
    // envelope x velocity, with the ~1 ms fade at the end of the sample.
    for (const double sample_rate : {48000.0, 44100.0}) {
        INFO("sample at " << sample_rate << " Hz");
        const auto wave = pun::test::sine_wave(331.0, sample_rate, 20000, 0.7, 0.3);
        const auto sample = Sample::make_mono(sample_rate, wave);
        const AmpEnvelopeSettings amp; // defaults: 2 ms attack, 200 ms release
        const float velocity = 0.8f;
        const std::int64_t on = 100;
        const std::int64_t off = 15000;

        Engine engine;
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(rate48, 128);
        pun::test::publish_sampler(engine, sample, 60, amp);
        const AudioBuffer out =
            play(engine, 24000, {{on, Command::make_note_on(60, velocity)}, {off, Command::make_note_off(60)}}, 1,
                 BlockSizes::random(1, 128, 5));

        std::vector<float> expected(24000, 0.0f);
        AmpEnvelope env;
        env.start(amp, rate48);
        const SincTable table;
        const SincResampler resampler(table);
        const double rate = sample_rate / rate48;
        const double end = static_cast<double>(sample->frames());
        const double declick = 48.0;
        double position = 0.0;
        for (std::int64_t t = on; t < 24000; ++t) {
            if (t == off) {
                env.release();
            }
            const float e = env.next();
            if (env.idle()) {
                break;
            }
            const double remaining = (end - position) * (1.0 / rate);
            float gain = e * velocity;
            if (remaining < declick) {
                gain *= static_cast<float>(remaining * (1.0 / declick));
            }
            const float s = resampler.read(sample->channel(0), position, rate) * gain;
            expected[static_cast<std::size_t>(t)] = (s + s) * 0.5f * 1.0f;
            position += rate;
            if (position >= end) {
                break;
            }
        }
        std::size_t mismatches = 0;
        for (std::size_t i = 0; i < expected.size(); ++i) {
            mismatches += out.channels[0][i] != expected[i] ? 1u : 0u;
        }
        CHECK(mismatches == 0);
        CHECK(pun::test::rms(out.channels[0]) > 0.1);
    }
}

TEST_CASE("a cached key starts at its note on and matches its copy bit-exactly", "[pitch-shift][cache]")
{
    for (const bool stereo : {false, true}) {
        INFO((stereo ? "stereo" : "mono"));
        const auto sample = stereo ? Sample::make_stereo(rate48, pun::test::sine_wave(300.0, rate48, 20000, 0.5),
                                                         pun::test::sine_wave(450.0, rate48, 20000, 0.5))
                                   : pun::test::sine_sample(300.0, rate48, 20000.0 / rate48, 0.5);
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
        engine.prepare(rate48, 128);
        pun::test::publish_sampler(engine, sample, 60, pun::test::instant_envelope());
        pun::test::fill_pitch_cache(engine, {67});
        const auto copy = engine.pitch_cache().copy(67);
        REQUIRE(copy != nullptr);
        CHECK(copy->frames() == sample->frames());
        CHECK(copy->channel_count() == sample->channel_count());
        CHECK(copy->sample_rate() == sample->sample_rate());

        constexpr std::int64_t on = 1000;
        AudioBuffer out = play(engine, 2000, {{on, Command::make_note_on(67, 1.0f)}}, 2, BlockSizes::random(1, 128, 21));
        CHECK(engine.voices().info(0).source == KeySource::cached);
        CHECK(engine.voices().info(0).sample == copy.get());
        const AudioBuffer rest = play(engine, 22000, {}, 2, BlockSizes::random(1, 128, 22));
        for (std::uint32_t c = 0; c < 2; ++c) {
            out.channels[c].insert(out.channels[c].end(), rest.channels[c].begin(), rest.channels[c].end());
        }
        for (std::uint32_t c = 0; c < 2; ++c) {
            const auto s = std::span<const float>(out.channels[c]);
            CHECK(pun::test::all_zero(s.subspan(0, on)));
            CHECK(s[on] == copy->channel(c)[0]); // no added delay
            // Every frame up to the ~1 ms fade at the end is the copy's.
            const std::size_t plain = static_cast<std::size_t>(copy->frames()) - engine.voices().declick_frames();
            std::size_t mismatches = 0;
            for (std::size_t i = 0; i < plain; ++i) {
                mismatches += s[on + i] != copy->channel(c)[i] ? 1u : 0u;
            }
            CHECK(mismatches == 0);
            CHECK(pun::test::all_zero(s.subspan(static_cast<std::size_t>(on + copy->frames()))));
        }
    }
}

TEST_CASE("the cache renders played keys first, then requested keys, then outward from the root",
          "[pitch-shift][cache]")
{
    const auto sample = pun::test::sine_sample(220.0, rate48, 0.1, 0.5);
    Engine engine(pun::test::manual_pitch_cache({}, 3));
    engine.prepare(rate48, 128);
    pun::test::publish_sampler(engine, sample, 60);
    auto& cache = engine.pitch_cache();
    const std::uint8_t requested[] = {72, 50};
    engine.request_pitch_keys(requested);

    REQUIRE(cache.render_next());
    REQUIRE(cache.render_next());
    REQUIRE(cache.render_next()); // 72, 50, then +1
    CHECK(cache.render_order() == std::vector<std::uint8_t>{72, 50, 61});

    // A key played while not cached is cached next: 80 (live) and 40 (live).
    (void)play(engine, 256, {{0, Command::make_note_on(80, 1.0f)}, {10, Command::make_note_on(40, 1.0f)}});
    CHECK(engine.voices().info(0).source == KeySource::live);
    REQUIRE(cache.render_next());
    REQUIRE(cache.render_next());
    // Both played; nearest the root first (80 and 40 are both 20 away: the lower one).
    CHECK(cache.render_order() == std::vector<std::uint8_t>{72, 50, 61, 40, 80});

    // Then outward: -1, +2, -2, +3, -3; the root itself needs no copy.
    CHECK(pun::test::fill_pitch_cache(engine) == 5);
    CHECK(cache.render_order() == std::vector<std::uint8_t>{72, 50, 61, 40, 80, 59, 62, 58, 63, 57});
    CHECK_FALSE(cache.render_next());
    CHECK(cache.stats().cached_keys == 10);
    CHECK(cache.copy(60) == nullptr);

    // Played keys that are already cached are not rendered again.
    (void)play(engine, 256, {{0, Command::make_note_on(61, 1.0f)}, {1, Command::make_note_on(60, 1.0f)}});
    CHECK_FALSE(cache.render_next());
}

TEST_CASE("a zone without the flag plays cached keys only; un-cached keys are reported, not sounded",
          "[pitch-shift][cache]")
{
    const auto sample = pun::test::sine_sample(220.0, rate48, 0.5, 0.5);
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.prepare(rate48, 128);
    engine.publish(zone_snapshot(sample, 60, false));

    std::vector<Event> events;
    AudioBuffer out = play(engine, 4800, {{0, Command::make_note_on(67, 1.0f)}, {0, Command::make_note_on(60, 0.0f)}},
                           1, BlockSizes::fixed(128), &events);
    CHECK(pun::test::all_zero(out.channels[0]));
    CHECK(engine.voices().active_voices() == 0);
    CHECK(count_not_cached(events, 67) == 1);
    CHECK(engine.keys_not_cached() == 1);

    // The root always sounds.
    out = play(engine, 4800, {{0, Command::make_note_on(60, 1.0f)}});
    CHECK(engine.voices().info(0).source == KeySource::root);
    CHECK(pun::test::rms(out.channels[0]) > 0.1);

    // The reported key is rendered next, and then plays.
    REQUIRE(engine.pitch_cache().render_next());
    CHECK(engine.pitch_cache().render_order() == std::vector<std::uint8_t>{67});
    events.clear();
    out = play(engine, 4800, {{0, Command::make_note_off(60)}, {0, Command::make_note_on(67, 1.0f)}}, 1,
               BlockSizes::fixed(128), &events);
    CHECK(count_not_cached(events, 67) == 0);
    CHECK(engine.voices().info(1).source == KeySource::cached);
    CHECK(pun::test::rms(std::span<const float>(out.channels[0]).subspan(2400)) > 0.1);
}

TEST_CASE("a flagged zone plays un-cached keys live until cached, then from the cache on the next note",
          "[pitch-shift][cache]")
{
    const auto sample = pun::test::sine_sample(220.0, rate48, 1.0, 0.5);
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.prepare(rate48, 128);
    engine.publish(zone_snapshot(sample, 60, true));

    std::vector<Event> events;
    (void)play(engine, 4800, {{0, Command::make_note_on(67, 1.0f)}}, 1, BlockSizes::fixed(128), &events);
    CHECK(engine.voices().info(0).source == KeySource::live);
    CHECK(engine.voices().live_shifters_in_use() == 1);
    CHECK(count_not_cached(events, 67) == 0); // it sounds: not reported as lost

    // Cached while the live note holds: the note stays live...
    REQUIRE(engine.pitch_cache().render_next());
    CHECK(engine.pitch_cache().render_order() == std::vector<std::uint8_t>{67});
    const AudioBuffer held = play(engine, 4800, {});
    CHECK(engine.voices().info(0).source == KeySource::live);
    CHECK(pun::test::rms(held.channels[0]) > 0.1);

    // ...and the next note on the key plays the copy.
    (void)play(engine, 9600, {{0, Command::make_note_off(67)}, {4800, Command::make_note_on(67, 1.0f)}});
    std::size_t cached_voices = 0;
    for (std::size_t i = 0; i < engine.voices().voice_count(); ++i) {
        const auto info = engine.voices().info(i);
        if (info.stage != AmpEnvelope::Stage::idle && info.note == 67) {
            CHECK(info.source == KeySource::cached);
            ++cached_voices;
        }
    }
    CHECK(cached_voices == 1);
    CHECK(engine.voices().live_shifters_in_use() == 0);
}

TEST_CASE("when every live shifter is busy, an un-cached key is not sounded", "[pitch-shift][cache]")
{
    const auto sample = pun::test::sine_sample(220.0, rate48, 1.0, 0.5);
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.live_shifters = 2;
    Engine engine(config);
    engine.prepare(rate48, 128);
    AmpEnvelopeSettings amp; // the 30 ms Release this test was written for (ADR 0195 made 200 ms the default)
    amp.release_seconds = 0.030;
    engine.publish(zone_snapshot(sample, 60, true, amp));
    std::vector<Event> events;
    (void)play(engine, 2048,
               {{0, Command::make_note_on(62, 1.0f)},
                {1, Command::make_note_on(64, 1.0f)},
                {2, Command::make_note_on(65, 1.0f)},
                {3, Command::make_note_on(60, 1.0f)}},
               1, BlockSizes::fixed(128), &events);
    CHECK(engine.voices().active_voices() == 3); // two live, the root
    CHECK(engine.voices().live_shifters_in_use() == 2);
    CHECK(count_not_cached(events, 65) == 1);
    // A freed shifter is used again.
    (void)play(engine, 4800, {{0, Command::make_note_off(62)}, {3000, Command::make_note_on(65, 1.0f)}}, 1,
               BlockSizes::fixed(128), &events);
    CHECK(engine.voices().live_shifters_in_use() == 2);
    CHECK(count_not_cached(events, 65) == 1);
}

TEST_CASE("a sound change during playback: no glitch, old copies play until replaced, freed off the audio thread",
          "[pitch-shift][cache][lifetime][rt-guard]")
{
    const auto old_sound = pun::test::sine_sample(220.0, rate48, 1.0, 0.5);
    const auto new_sound = pun::test::sine_sample(330.0, rate48, 1.0, 0.5);
    const AmpEnvelopeSettings amp = pun::test::instant_envelope();
    const Script note = {{100, Command::make_note_on(67, 1.0f)}};

    // Reference: the old sound's cached key, nothing changes.
    AudioBuffer reference;
    {
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.prepare(rate48, 128);
        engine.publish(zone_snapshot(old_sound, 60, false, amp));
        pun::test::fill_pitch_cache(engine, {67});
        reference = play(engine, 60000, note);
    }

    ViolationLog log;
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.violation_handler = &ViolationLog::record;
    config.violation_context = &log;
    Engine engine(config);
    engine.prepare(rate48, 128);
    engine.publish(zone_snapshot(old_sound, 60, false, amp));
    pun::test::fill_pitch_cache(engine, {67});
    std::weak_ptr<const Sample> old_copy = engine.pitch_cache().copy(67);
    REQUIRE_FALSE(old_copy.expired());

    // The sound changes ~10000 frames in, while the note plays its copy; the
    // cache renders the new copy of 67 meanwhile (on this thread).
    std::vector<float> out = play(engine, 9984, note).channels[0];
    engine.publish(zone_snapshot(new_sound, 60, false, amp));
    std::vector<float> part = play(engine, 20096 - 9984, {}).channels[0];
    out.insert(out.end(), part.begin(), part.end());
    CHECK(engine.pitch_cache().stats().stale_keys == 1);
    REQUIRE(engine.pitch_cache().render_next()); // the new 67
    CHECK(engine.pitch_cache().render_order() == std::vector<std::uint8_t>{67});
    part = play(engine, 60000 - 20096, {}).channels[0];
    out.insert(out.end(), part.begin(), part.end());
    CHECK(out == reference.channels[0]); // the playing note never noticed
    CHECK(log.total() == 0);

    // The old copy is gone from the cache, and freed once housekeeping has run.
    CHECK(engine.pitch_cache().stats().stale_keys == 0);
    CHECK(engine.pitch_cache().copy(67) != old_copy.lock());
    (void)play(engine, 256, {});
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!old_copy.expired() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(old_copy.expired());
    CHECK(engine.held_pitch_sets() == 0);
}

TEST_CASE("after a sound change an unflagged zone plays the old copy until the new one is ready",
          "[pitch-shift][cache]")
{
    const auto old_sound = pun::test::sine_sample(220.0, rate48, 0.5, 0.5);
    const auto new_sound = pun::test::sine_sample(330.0, rate48, 0.5, 0.5);
    Engine engine(pun::test::manual_pitch_cache({}, 0));
    engine.prepare(rate48, 128);
    engine.publish(zone_snapshot(old_sound, 60, false));
    pun::test::fill_pitch_cache(engine, {67, 64});
    const auto old67 = engine.pitch_cache().copy(67);

    engine.publish(zone_snapshot(new_sound, 60, false));
    (void)play(engine, 256, {{0, Command::make_note_on(67, 1.0f)}});
    CHECK(engine.voices().info(0).source == KeySource::stale);
    CHECK(engine.voices().info(0).sample == old67.get());

    // 67 (played) first, then 64; then the root needs nothing, so the
    // cache is complete and nothing old is left.
    CHECK(pun::test::fill_pitch_cache(engine) == 2);
    CHECK(engine.pitch_cache().render_order() == std::vector<std::uint8_t>{67, 64});
    (void)play(engine, 256, {{0, Command::make_note_off(67)}, {1, Command::make_note_on(67, 1.0f)}});
    CHECK(engine.voices().info(1).source == KeySource::cached);
    CHECK(engine.voices().info(1).sample == engine.pitch_cache().copy(67).get());

    // A new root invalidates too.
    engine.publish(zone_snapshot(new_sound, 62, false));
    CHECK(engine.pitch_cache().stats().cached_keys == 0);
    CHECK(engine.pitch_cache().stats().stale_keys == 2);
    // The same sound again does not.
    engine.publish(zone_snapshot(new_sound, 62, false));
    CHECK(engine.pitch_cache().stats().stale_keys == 2);
}

TEST_CASE("the background cache fills +-24 keys by itself and frees everything on shutdown", "[pitch-shift][cache]")
{
    const auto sample = pun::test::sine_sample(220.0, rate48, 0.15, 0.5);
    std::weak_ptr<const Sample> some_copy;
    {
        Engine engine; // the default: the cache has its own thread
        engine.prepare(rate48, 128);
        pun::test::publish_sampler(engine, sample, 60);
        REQUIRE(engine.pitch_cache().wait_until_idle(std::chrono::seconds(60)));
        const auto stats = engine.pitch_cache().stats();
        CHECK(stats.cached_keys == 48);
        CHECK(stats.cached_bytes == 48 * static_cast<std::size_t>(sample->frames()) * sizeof(float));
        some_copy = engine.pitch_cache().copy(84);
        REQUIRE_FALSE(some_copy.expired());
        (void)play(engine, 256, {{0, Command::make_note_on(84, 1.0f)}, {0, Command::make_note_on(36, 1.0f)}});
        CHECK(engine.voices().info(0).source == KeySource::cached);
        CHECK(engine.voices().info(1).source == KeySource::cached);
        std::printf("background cache: 48 keys of %.2f s in %.3f s (%.1f ms per key, this build)\n",
                    static_cast<double>(sample->frames()) / rate48, stats.total_render_seconds,
                    1000.0 * stats.total_render_seconds / 48.0);
    }
    CHECK(some_copy.expired());
}

TEST_CASE("a live note starts after the shifter latency; root and cached keys are not delayed",
          "[pitch-shift][latency]")
{
    // A sine with an instant start: find where each note reaches half its
    // steady level.
    const auto sample = pun::test::sine_sample(pun::test::middle_c_hz, rate48, 1.0, 0.5);
    std::int64_t root_onset = 0;
    for (const int note : {60, 67, 53}) {
        for (const bool cached : {false, true}) {
            Engine engine(pun::test::manual_pitch_cache({}, 0));
            engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
            engine.prepare(rate48, 128);
            const auto latency = static_cast<std::int64_t>(engine.voices().shifter_latency());
            const std::uint32_t interval = engine.voices().shifter(1).interval_frames();
            pun::test::publish_sampler(engine, sample, 60, pun::test::instant_envelope());
            if (cached) {
                pun::test::fill_pitch_cache(engine, {static_cast<std::uint8_t>(note)});
            }
            const AudioBuffer out =
                play(engine, 24000, {{1000, Command::make_note_on(static_cast<std::uint8_t>(note), 1.0f)}});
            const auto s = std::span<const float>(out.channels[0]);
            const double level = pun::test::rms(s.subspan(12000, 4800));
            const std::int64_t half = onset(s, level, 0.5) + 32; // centre of the 64-frame window
            const std::int64_t first = onset(s, level, 0.01) + 32;
            std::printf("note %d (%s): first sound (1%%) at +%lld, half level at +%lld frames after the note on "
                        "(shifter latency %lld)\n",
                        note, note == 60 ? "root" : cached ? "cached" : "live", static_cast<long long>(first - 1000),
                        static_cast<long long>(half - 1000), static_cast<long long>(latency));
            CHECK(s[999] == 0.0f);
            if (note == 60) {
                root_onset = half;
                CHECK(std::llabs(half - 1000) <= 32);
            } else if (cached) {
                CHECK(std::llabs(half - root_onset) <= 32);
            } else {
                CHECK(std::llabs(half - (root_onset + latency)) <= static_cast<std::int64_t>(interval));
            }
        }
    }
}

TEST_CASE("live and cached voices are bit-identical for any block sizes", "[pitch-shift][determinism]")
{
    const auto sample = Sample::make_stereo(44100.0, pun::test::sine_wave(220.0, 44100.0, 30000, 0.4),
                                            pun::test::sine_wave(330.0, 44100.0, 30000, 0.4));
    for (const bool cache_some : {false, true}) {
        auto render = [&](BlockSizes blocks) {
            EngineConfig config = pun::test::manual_pitch_cache({}, 0);
            config.voices = 4;
            Engine engine(config);
            engine.prepare(rate48, 512);
            pun::test::publish_sampler(engine, sample, 60);
            if (cache_some) {
                pun::test::fill_pitch_cache(engine, {64, 48});
            }
            return play(engine, 40000,
                        {{10, Command::make_note_on(64, 0.9f)},
                         {333, Command::make_note_on(55, 0.7f)},
                         {5000, Command::make_note_on(72, 0.5f)},
                         {7000, Command::make_note_on(60, 0.5f)},
                         {9000, Command::make_note_off(64)},
                         {9001, Command::make_note_on(48, 0.6f)}, // steals
                         {20000, Command::make_note_on(61, 0.6f)}},
                        2, std::move(blocks));
        };
        const AudioBuffer a = render(BlockSizes::fixed(512));
        const AudioBuffer b = render(BlockSizes::random(1, 512, 99));
        const AudioBuffer c = render(BlockSizes::fixed(1));
        CHECK(a.channels == b.channels);
        CHECK(a.channels == c.channels);
        CHECK(pun::test::rms(a.channels[0]) > 0.05);
    }
}

TEST_CASE("64 cached voices and a busy live pool run under the audio-thread guard", "[pitch-shift][realtime][rt-guard]")
{
    for (const bool stereo : {false, true}) {
        INFO((stereo ? "stereo" : "mono"));
        ViolationLog log;
        EngineConfig config = pun::test::manual_pitch_cache({}, 0);
        config.violation_handler = &ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate48, 128);
        const auto sample =
            stereo ? Sample::make_stereo(44100.0, pun::test::sine_wave(440.0, 44100.0, 22050, 0.02),
                                         pun::test::sine_wave(445.0, 44100.0, 22050, 0.02))
                   : pun::test::sine_sample(440.0, 44100.0, 0.5, 0.02);
        pun::test::publish_sampler(engine, sample, 100);
        std::vector<std::uint8_t> keys;
        for (std::uint8_t k = 30; k < 94; ++k) {
            keys.push_back(k);
        }
        CHECK(pun::test::fill_pitch_cache(engine, keys) == 64);
        Script script;
        for (std::uint32_t i = 0; i < 64; ++i) {
            script.push_back(
                {static_cast<std::int64_t>(i), Command::make_note_on(static_cast<std::uint8_t>(30 + i), 0.5f)});
        }
        // Then more notes than voices: stealing between cached voices, and
        // un-cached keys (below 30) taking and giving back live shifters.
        for (std::uint32_t i = 0; i < 200; ++i) {
            script.push_back({static_cast<std::int64_t>(6000 + i * 97),
                              Command::make_note_on(static_cast<std::uint8_t>(10 + (i * 7) % 70), 0.5f)});
        }
        std::vector<Event> events;
        (void)play(engine, 30000, script, 2, BlockSizes::random(1, 128, 3), &events);
        std::uint32_t max_voices = 0;
        for (const Event& e : events) {
            if (e.type == EventType::voice_count) {
                max_voices = std::max(max_voices, e.payload.voice_count.active_voices);
            }
        }
        CHECK(max_voices == 64);
        CHECK(engine.voices().steals() > 100);
        CHECK(log.total() == 0);
    }
}

TEST_CASE("render_pitch_shifted keeps rate, channels and length; a short sound is padded, not dropped",
          "[pitch-shift][render]")
{
    for (const std::int64_t frames : {std::int64_t{100}, std::int64_t{48000}}) {
        INFO(frames << " frames");
        const auto sample = Sample::make_stereo(44100.0, pun::test::sine_wave(300.0, 44100.0, frames, 0.5),
                                                pun::test::sine_wave(200.0, 44100.0, frames, 0.5));
        const auto copy = pun::engine::render_pitch_shifted(*sample, 7.0);
        REQUIRE(copy != nullptr);
        CHECK(copy->frames() == frames);
        CHECK(copy->channel_count() == 2);
        CHECK(copy->sample_rate() == 44100.0);
        CHECK(pun::test::rms(std::span<const float>(copy->channel(0), static_cast<std::size_t>(frames))) > 0.01);
        // The same input renders the same copy (fixed seed).
        const auto again = pun::engine::render_pitch_shifted(*sample, 7.0);
        CHECK(std::equal(copy->channel(1), copy->channel(1) + frames, again->channel(1)));
    }
    const auto sample = pun::test::sine_sample(300.0, 48000.0, 1.0, 0.5);
    CHECK(pun::engine::render_pitch_shifted(*sample, 3.0, {}, [] { return true; }) == nullptr);
}
