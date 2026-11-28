// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "support/offline_render.hpp"
#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <thread>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::ProjectSnapshot;
using pun::engine::TransportAction;
using pun::test::AudioBuffer;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;
using pun::test::ViolationLog;

namespace {

// Dense random script: a command every few dozen samples on average.
Script random_script(std::int64_t frames, std::uint32_t seed)
{
    std::mt19937 rng(seed);
    Script s;
    s.push_back({0, Command::make_transport(TransportAction::start)});
    std::int64_t t = 0;
    while (true) {
        t += std::uniform_int_distribution<std::int64_t>(0, 80)(rng);
        if (t >= frames) {
            break;
        }
        const auto note = static_cast<std::uint8_t>(std::uniform_int_distribution<int>(30, 100)(rng));
        switch (std::uniform_int_distribution<int>(0, 9)(rng)) {
        case 0: s.push_back({t, Command::make_set_tempo(std::uniform_real_distribution<double>(40.0, 240.0)(rng))}); break;
        case 1: s.push_back({t, Command::make_transport(TransportAction::stop)}); break;
        case 2: s.push_back({t, Command::make_transport(TransportAction::start)}); break;
        case 3:
        case 4:
        case 5: s.push_back({t, Command::make_note_off(note)}); break;
        default: s.push_back({t, Command::make_note_on(note, 0.5f)}); break;
        }
    }
    return s;
}

} // namespace

TEST_CASE("long render with dense commands and concurrent snapshot swaps is real-time safe and deterministic",
          "[engine][stress]")
{
    constexpr std::int64_t frames = 48000 * 120; // 2 minutes
    const Script script = random_script(frames, 2024);
    const auto sample = pun::test::a440_sample();
    // Every key the script plays is cached first (issue #9), in both engines.
    std::vector<std::uint8_t> keys;
    for (int k = 30; k <= 100; ++k) {
        keys.push_back(static_cast<std::uint8_t>(k));
    }

    AudioBuffer reference;
    {
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.prepare(48000.0, 512);
        engine.publish(pun::test::sampler_snapshot(sample, 69));
        pun::test::fill_pitch_cache(engine, keys);
        OfflineRenderOptions options;
        options.channels = 2;
        options.script = script;
        reference = pun::test::render_offline(engine, frames, options);
    }

    ViolationLog log;
    AudioBuffer stressed;
    std::atomic<int> published{0};
    {
        EngineConfig config = pun::test::manual_pitch_cache({}, 0);
        config.violation_handler = &ViolationLog::record;
        config.violation_context = &log;
        config.housekeeping_period = std::chrono::milliseconds{1};
        config.snapshot_retire_capacity = 8;
        config.command_capacity = 8192;
        Engine engine(config);
        engine.prepare(48000.0, 512);
        engine.publish(pun::test::sampler_snapshot(sample, 69));
        pun::test::fill_pitch_cache(engine, keys);

        std::atomic<bool> done{false};
        std::thread publisher([&] {
            while (!done.load(std::memory_order_acquire)) {
                // Same sample and settings: output unchanged whenever the swap lands.
                engine.publish(pun::test::sampler_snapshot(sample, 69));
                published.fetch_add(1, std::memory_order_relaxed);
                std::this_thread::yield();
            }
        });
        OfflineRenderOptions options;
        options.channels = 2;
        options.blocks = BlockSizes::random(1, 512, 77);
        options.script = script;
        stressed = pun::test::render_offline(engine, frames, options);
        done.store(true, std::memory_order_release);
        publisher.join();
    }

    CHECK(script.size() > 100000);
    CHECK(published.load() > 100);
    CHECK(pun::test::rms(reference.channels[0]) > 0.05);
    CHECK(stressed == reference);
    CHECK(log.total() == 0);
}

TEST_CASE("offline render runs much faster than real time", "[engine][benchmark]")
{
    Engine engine;
    engine.prepare(48000.0, 128);
    pun::test::publish_a440(engine);
    OfflineRenderOptions options;
    options.channels = 2;
    options.blocks = BlockSizes::fixed(128);
    options.script = {{0, Command::make_note_on(69, 0.5f)}};
    pun::test::OfflineRenderStats stats;
    (void)pun::test::render_seconds(engine, 60.0, options, &stats);
    const double factor = stats.realtime_factor(48000.0);
    std::printf("offline render: 60 s stereo at 48 kHz / 128 in %.3f s = %.0fx real time\n", stats.wall_seconds,
                factor);
    CHECK(factor > 1.0);
}
