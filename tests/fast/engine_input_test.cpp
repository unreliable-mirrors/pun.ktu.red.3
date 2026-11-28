// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The render overload with input buffers and the adapter-facing helpers
// (issue #5): input levels reach the event queue, inputs are not monitored,
// and the caller's CPU load goes out as an event.

#include "support/realtime_stress.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::test::ViolationLog;

namespace {

std::vector<Event> drain(Engine& engine)
{
    std::vector<Event> events;
    Event e{};
    while (engine.pop_event(e)) {
        events.push_back(e);
    }
    return events;
}

std::vector<Event> of_type(const std::vector<Event>& events, EventType type)
{
    std::vector<Event> out;
    for (const Event& e : events) {
        if (e.type == type) {
            out.push_back(e);
        }
    }
    return out;
}

} // namespace

TEST_CASE("render with inputs posts one input level per channel and engine block", "[engine][input]")
{
    Engine engine;
    engine.prepare(48000.0, 64);

    std::vector<float> in_l(100, 0.0f);
    std::vector<float> in_r(100, 0.0f);
    in_l[10] = -0.75f; // block 0 (frames 0..63)
    in_l[70] = 0.25f;  // block 1 (frames 64..99)
    in_r[63] = 0.5f;
    const float* inputs[] = {in_l.data(), in_r.data(), nullptr};
    std::vector<float> out_l(100);
    std::vector<float> out_r(100);
    float* outputs[] = {out_l.data(), out_r.data()};

    // 100 frames against a 64-frame maximum: a contract violation in debug,
    // so render it as two calls the way the device adapter does.
    engine.render(inputs, 3, outputs, 2, 64);
    const float* inputs_b[] = {in_l.data() + 64, in_r.data() + 64, nullptr};
    float* outputs_b[] = {out_l.data() + 64, out_r.data() + 64};
    engine.render(inputs_b, 3, outputs_b, 2, 36);

    const auto levels = of_type(drain(engine), EventType::input_level);
    REQUIRE(levels.size() == 4); // two channels (the null one is skipped) x two blocks
    CHECK(levels[0].payload.input_level.channel == 0);
    CHECK(levels[0].payload.input_level.peak == 0.75f);
    CHECK(levels[0].sample_time == 0);
    CHECK(levels[1].payload.input_level.channel == 1);
    CHECK(levels[1].payload.input_level.peak == 0.5f);
    CHECK(levels[2].payload.input_level.channel == 0);
    CHECK(levels[2].payload.input_level.peak == 0.25f);
    CHECK(levels[2].sample_time == 64);
    CHECK(levels[3].payload.input_level.peak == 0.0f);
}

TEST_CASE("an engine block split inside one render call posts levels for its own frames", "[engine][input]")
{
    Engine engine;
    engine.prepare(48000.0, 32);
    std::vector<float> in(32, 0.0f);
    in[31] = 1.0f;
    const float* inputs[] = {in.data()};
    std::vector<float> out(32);
    float* outputs[] = {out.data()};
    engine.render(inputs, 1, outputs, 1, 16);
    engine.render(inputs, 1, outputs, 1, 32);
    const auto levels = of_type(drain(engine), EventType::input_level);
    REQUIRE(levels.size() == 2);
    CHECK(levels[0].payload.input_level.peak == 0.0f);
    CHECK(levels[1].payload.input_level.peak == 1.0f);
    CHECK(levels[1].sample_time == 16);
}

TEST_CASE("inputs are not monitored: output is the same with or without them", "[engine][input]")
{
    auto run = [](bool with_inputs) {
        Engine engine;
        pun::test::publish_a440(engine);
        engine.prepare(48000.0, 128);
        REQUIRE(engine.push_command(Command::make_note_on(69, 0.8f)));
        std::vector<float> in(128, 0.9f);
        const float* inputs[] = {in.data(), in.data()};
        std::vector<float> out_l(128 * 8);
        std::vector<float> out_r(128 * 8);
        for (std::uint32_t b = 0; b < 8; ++b) {
            float* outputs[] = {out_l.data() + b * 128, out_r.data() + b * 128};
            if (with_inputs) {
                engine.render(inputs, 2, outputs, 2, 128);
            } else {
                engine.render(outputs, 2, 128);
            }
        }
        const auto events = drain(engine);
        CHECK(of_type(events, EventType::input_level).size() == (with_inputs ? 16u : 0u));
        return std::vector<std::vector<float>>{out_l, out_r};
    };
    CHECK(run(true) == run(false));
}

TEST_CASE("post_cpu_load puts the caller's measurement on the event queue", "[engine][input]")
{
    Engine engine;
    engine.prepare(48000.0, 64);
    engine.post_cpu_load(0.25f, 1234);
    const auto loads = of_type(drain(engine), EventType::cpu_load);
    REQUIRE(loads.size() == 1);
    CHECK(loads[0].payload.cpu_load.load == 0.25f);
    CHECK(loads[0].sample_time == 1234);
}

TEST_CASE("render with inputs before prepare writes silence and posts nothing", "[engine][input]")
{
    Engine engine;
    std::vector<float> in(16, 0.5f);
    const float* inputs[] = {in.data()};
    std::vector<float> out(16, 1.0f);
    float* outputs[] = {out.data()};
    engine.render(inputs, 1, outputs, 1, 16);
    CHECK(out == std::vector<float>(16, 0.0f));
    CHECK(drain(engine).empty());
}

TEST_CASE("render with inputs runs under the audio-thread guard without violations", "[engine][input][realtime][rt-guard]")
{
    ViolationLog log;
    {
        EngineConfig config;
        config.violation_handler = &ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        pun::test::publish_a440(engine);
        engine.prepare(48000.0, 128);
        std::vector<float> in(128, 0.1f);
        const float* inputs[] = {in.data(), in.data()};
        std::vector<float> out_l(128);
        std::vector<float> out_r(128);
        float* outputs[] = {out_l.data(), out_r.data()};
        for (int i = 0; i < 500; ++i) {
            if (i % 10 == 0) {
                (void)engine.push_command(Command::make_note_on(static_cast<std::uint8_t>(50 + i % 30), 0.5f));
            }
            {
                pun::engine::AudioThreadScope scope(engine.audio_thread_guard());
                engine.render(inputs, 2, outputs, 2, 128);
                engine.post_cpu_load(0.1f, engine.sample_time());
            }
            (void)drain(engine);
        }
    }
    CHECK(log.total() == 0);
}
