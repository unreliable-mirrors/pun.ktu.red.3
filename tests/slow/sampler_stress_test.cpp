// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Long, dense polyphonic playing on the sampler (issue #4): real-time
// safety, sample lifetime under concurrent sample swaps and determinism. CPU
// figures are in render_benchmark_test.cpp (issue #7).

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/sample.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <thread>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::Sample;
using pun::test::AudioBuffer;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;
using pun::test::ViolationLog;

namespace {

// Chords and runs: bursts of note ons (often more than the pool holds),
// note offs some time later, the odd note left hanging.
Script polyphonic_script(std::int64_t frames, std::uint32_t seed)
{
    std::mt19937 rng(seed);
    Script s;
    std::int64_t t = 0;
    while (t < frames) {
        const int chord = std::uniform_int_distribution<int>(1, 24)(rng);
        for (int i = 0; i < chord; ++i) {
            const auto note = static_cast<std::uint8_t>(std::uniform_int_distribution<int>(24, 108)(rng));
            const std::int64_t on = t + std::uniform_int_distribution<std::int64_t>(0, 64)(rng);
            const std::int64_t len = std::uniform_int_distribution<std::int64_t>(1, 96000)(rng);
            s.push_back({on, Command::make_note_on(note, std::uniform_real_distribution<float>(0.05f, 1.0f)(rng))});
            if (std::uniform_int_distribution<int>(0, 9)(rng) != 0) {
                s.push_back({on + len, Command::make_note_off(note)});
            }
        }
        t += std::uniform_int_distribution<std::int64_t>(100, 12000)(rng);
    }
    std::stable_sort(s.begin(), s.end(), [](const auto& a, const auto& b) { return a.time < b.time; });
    while (!s.empty() && s.back().time >= frames) {
        s.pop_back();
    }
    return s;
}

std::shared_ptr<const Sample> stereo_sample(double rate, double seconds, double frequency)
{
    const auto frames = static_cast<std::size_t>(seconds * rate);
    return Sample::make_stereo(rate, pun::test::sine_wave(frequency, rate, frames, 0.02),
                               pun::test::sine_wave(frequency * 1.01, rate, frames, 0.02));
}

} // namespace

TEST_CASE("long dense polyphonic playing with stealing is deterministic and real-time safe", "[sampler][stress]")
{
    constexpr std::int64_t frames = 48000 * 180; // 3 minutes
    const Script script = polyphonic_script(frames, 4);
    const auto sample = stereo_sample(44100.0, 4.0, pun::test::middle_c_hz);
    // Every key the script plays is cached first (issue #9), in both engines:
    // the cache renders only when asked, so the two runs play the same.
    std::vector<std::uint8_t> keys;
    for (int k = 24; k <= 108; ++k) {
        keys.push_back(static_cast<std::uint8_t>(k));
    }

    AudioBuffer reference;
    std::uint64_t reference_steals = 0;
    {
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.prepare(48000.0, 512);
        engine.publish(pun::test::sampler_snapshot(sample, 60));
        pun::test::fill_pitch_cache(engine, keys);
        OfflineRenderOptions options;
        options.channels = 2;
        options.script = script;
        reference = pun::test::render_offline(engine, frames, options);
        reference_steals = engine.voices().steals();
    }

    // Same notes, random blocks, and a thread publishing snapshots that
    // share the same sample as fast as it can: voices start under many
    // different snapshots, which the engine must hold and retire.
    ViolationLog log;
    AudioBuffer stressed;
    std::atomic<int> published{0};
    std::uint32_t max_voices = 0;
    {
        EngineConfig config = pun::test::manual_pitch_cache({}, 0);
        config.violation_handler = &ViolationLog::record;
        config.violation_context = &log;
        config.housekeeping_period = std::chrono::milliseconds{1};
        config.snapshot_retire_capacity = 8;
        config.command_capacity = 8192;
        Engine engine(config);
        engine.prepare(48000.0, 512);
        engine.publish(pun::test::sampler_snapshot(sample, 60));
        pun::test::fill_pitch_cache(engine, keys);
        std::atomic<bool> done{false};
        std::thread publisher([&] {
            while (!done.load(std::memory_order_acquire)) {
                engine.publish(pun::test::sampler_snapshot(sample, 60));
                published.fetch_add(1, std::memory_order_relaxed);
                std::this_thread::yield();
            }
        });
        std::vector<Event> events;
        OfflineRenderOptions options;
        options.channels = 2;
        options.blocks = BlockSizes::random(1, 512, 8);
        options.script = script;
        options.events = &events;
        stressed = pun::test::render_offline(engine, frames, options);
        done.store(true, std::memory_order_release);
        publisher.join();
        for (const Event& e : events) {
            if (e.type == EventType::voice_count) {
                max_voices = std::max(max_voices, e.payload.voice_count.active_voices);
            }
        }
        CHECK(engine.voices().steals() == reference_steals);
    }

    std::printf("sampler stress: %zu commands, %llu steals, %d snapshots published, peak %u voices\n", script.size(),
                static_cast<unsigned long long>(reference_steals), published.load(), max_voices);
    CHECK(script.size() > 5000);
    CHECK(reference_steals > 1000);
    CHECK(max_voices == 64);
    CHECK(published.load() > 100);
    CHECK(pun::test::rms(reference.channels[0]) > 0.01);
    CHECK(stressed == reference);
    CHECK(log.total() == 0);
}

TEST_CASE("swapping to new samples while voices play frees every sample on housekeeping", "[sampler][stress]")
{
    struct Counters {
        std::atomic<int> created{0};
        std::atomic<int> freed{0};
        std::atomic<int> freed_on_audio_thread{0};
    } counters;
    auto make_sample = [&counters](std::uint32_t seed) {
        std::mt19937 rng(seed);
        const auto frames = static_cast<std::size_t>(std::uniform_int_distribution<int>(100, 96000)(rng));
        const auto audio = pun::test::sine_wave(std::uniform_real_distribution<double>(100.0, 1000.0)(rng), 48000.0,
                                                frames, 0.02);
        const std::span<const float> channels[] = {audio};
        counters.created.fetch_add(1);
        return std::shared_ptr<const Sample>(new Sample(48000.0, channels), [&counters](const Sample* s) {
            if (pun::engine::is_audio_thread()) {
                counters.freed_on_audio_thread.fetch_add(1);
            }
            delete s;
            counters.freed.fetch_add(1);
        });
    };

    constexpr std::int64_t frames = 48000 * 60;
    ViolationLog log;
    std::atomic<int> published{0};
    {
        EngineConfig config;
        config.violation_handler = &ViolationLog::record;
        config.violation_context = &log;
        config.housekeeping_period = std::chrono::milliseconds{1};
        config.snapshot_retire_capacity = 4;
        config.command_capacity = 8192;
        config.voices = 32;
        Engine engine(config);
        engine.prepare(48000.0, 256);
        engine.publish(pun::test::sampler_snapshot(make_sample(0), 60));
        std::atomic<bool> done{false};
        std::thread publisher([&] {
            std::uint32_t seed = 1;
            while (!done.load(std::memory_order_acquire)) {
                engine.publish(pun::test::sampler_snapshot(make_sample(seed++), 60));
                published.fetch_add(1, std::memory_order_relaxed);
                std::this_thread::yield();
            }
        });
        OfflineRenderOptions options;
        options.channels = 2;
        options.blocks = BlockSizes::random(1, 256, 21);
        options.script = polyphonic_script(frames, 77);
        (void)pun::test::render_offline(engine, frames, options);
        done.store(true, std::memory_order_release);
        publisher.join();
    }
    std::printf("sample swaps: %d snapshots with new samples published while playing\n", published.load());
    CHECK(published.load() > 50);
    CHECK(counters.freed.load() == counters.created.load());
    CHECK(counters.freed_on_audio_thread.load() == 0);
    CHECK(log.total() == 0);
}
