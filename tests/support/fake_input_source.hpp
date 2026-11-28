// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A scripted input source for tests (issue #6). It is a plain InputSource:
// a test registers it with InputManager::register_factory("fake", ...) like
// any other kind, which is all a new kind of input needs. Platform test
// code (links JUCE through the InputSource interface).

#include <pun/engine/control_event.hpp>
#include <pun/platform/input_source.hpp>

#include <cstdint>
#include <string_view>
#include <vector>

namespace pun::test {

class FakeInputSource final : public platform::InputSource {
public:
    [[nodiscard]] juce::String name() const override { return "Fake"; }
    [[nodiscard]] platform::InputCapabilities capabilities() const override
    {
        platform::InputCapabilities c;
        c.velocity = true;
        c.axes = true;
        c.hot_plug = true;
        return c;
    }
    void start(platform::InputSink& sink) override
    {
        sink_ = &sink;
        ++starts;
    }
    void stop() override
    {
        sink_ = nullptr;
        ++stops;
    }

    [[nodiscard]] bool started() const noexcept { return sink_ != nullptr; }

    // Message thread.
    void post(engine::ControlEvent e, std::uint32_t device = 0)
    {
        e.device = device;
        sink_->post(e);
    }
    void press(std::string_view control, float velocity = 1.0f, std::uint32_t device = 0)
    {
        post(engine::ControlEvent::press(control, velocity), device);
    }
    void release(std::string_view control, std::uint32_t device = 0)
    {
        post(engine::ControlEvent::release(control), device);
    }
    void play(const std::vector<engine::ControlEvent>& script)
    {
        for (const auto& e : script) {
            sink_->post(e);
        }
    }
    void connect(std::uint32_t device, const juce::String& name) { sink_->device_connected(device, name); }
    void disconnect(std::uint32_t device) { sink_->device_disconnected(device); }

    // One device thread at a time.
    bool post_from_device_thread(engine::ControlEvent e, std::uint32_t device = 0) noexcept
    {
        e.device = device;
        return sink_->post_from_device_thread(e);
    }

    int starts = 0;
    int stops = 0;

private:
    platform::InputSink* sink_ = nullptr;
};

} // namespace pun::test
