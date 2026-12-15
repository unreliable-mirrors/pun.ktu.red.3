// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// --demo-device (issue #384): no NO AUDIO DEVICE message with the flag, and
// a made-up open device's CPU load in the view model (readout, history),
// with no device and no callbacks.

#include <pun/engine/engine.hpp>
#include <pun/ui/demo_device.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

namespace u = pun::ui;

TEST_CASE("demo device: the message slot is empty with the flag", "[ui][demo-device]")
{
    CHECK(u::demo_device::opened_message(false, false) == u::demo_device::no_device_message);
    CHECK(u::demo_device::opened_message(false, true).empty());
    CHECK(u::demo_device::opened_message(true, false).empty());
    CHECK(u::demo_device::opened_message(true, true).empty());
}

TEST_CASE("demo device: the platform's usual driver type", "[ui][demo-device]")
{
#if defined(_WIN32)
    CHECK(u::demo_device::driver_type == "Windows Audio");
#elif defined(__APPLE__)
    CHECK(u::demo_device::driver_type == "CoreAudio");
#else
    CHECK(u::demo_device::driver_type == "ALSA");
#endif
}

TEST_CASE("demo device: a plausible CPU load and a full history, without callbacks", "[ui][demo-device]")
{
    pun::engine::Engine engine; // no device: never processes a block, no callbacks
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    REQUIRE(model.state().cpu.monitor.history_size() == 0);

    model.use_demo_device();
    CHECK(model.demo_device());
    const auto& cpu = model.state().cpu;
    CHECK(cpu.monitor.history_size() == u::CpuMonitor::history_seconds);
    for (std::size_t ago = 0; ago < cpu.monitor.history_size(); ++ago) {
        CHECK(cpu.monitor.history(ago) > 0.05f);
        CHECK(cpu.monitor.history(ago) < u::cpu_high);
    }
    CHECK((model.update(0.0) & u::dirty_cpu) != 0);
    CHECK(cpu.worst > 0.05f);
    CHECK(cpu.worst < u::cpu_high);

    // Two seconds of frames: the readout moves on each second, OK throughout.
    for (int frame = 1; frame <= 120; ++frame) {
        (void)model.update(frame * (1000.0 / 60.0));
    }
    CHECK(cpu.worst > 0.05f);
    CHECK(cpu.worst < u::cpu_high);
    CHECK(cpu.monitor.level() == u::CpuLevel::ok);
    CHECK(cpu.monitor.alarm_dropouts() == 0);
    CHECK(cpu.monitor.alarms() == 0);
}

TEST_CASE("demo device: without the flag, no load is made up", "[ui][demo-device]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    CHECK_FALSE(model.demo_device());
    for (int frame = 0; frame <= 120; ++frame) {
        (void)model.update(frame * (1000.0 / 60.0));
    }
    CHECK(model.state().cpu.worst == 0.0f);
}
