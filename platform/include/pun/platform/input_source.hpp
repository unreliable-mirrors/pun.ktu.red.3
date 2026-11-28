// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Input sources (ADR 0005, 0020; issue #6): one adapter per device kind,
// turning raw device data into normalized control events
// (pun/engine/control_event.hpp). A new kind of input is one new
// InputSource class plus a factory registered with the InputManager;
// nothing else changes (the engine never sees devices, only commands).
//
// Threads: start() and stop() run on the message thread. A source posts
// events through the InputSink it was started with, either
//   - post(): on the message thread (the computer keyboard), mapped at once;
//   - post_from_device_thread(): from one device thread at a time (MIDI),
//     lock-free and allocation-free, mapped on the message thread shortly
//     after.
// A source uses one of the two for all its events, so they stay in order.
// After stop() returns, the source posts nothing.

#include <pun/engine/control_event.hpp>

#include <juce_core/juce_core.h>

#include <cstdint>
#include <functional>
#include <memory>

namespace pun::platform {

struct InputCapabilities {
    bool velocity = false;   // presses carry a velocity
    bool axes = false;       // knobs, faders, CCs
    bool pitch = false;      // pitch bend
    bool aftertouch = false; // channel or poly pressure
    bool hot_plug = false;   // devices come and go while running
};

class InputSink {
public:
    virtual ~InputSink() = default;

    // Message thread. The event is mapped and its commands pushed before
    // this returns. `event.source` is set by the sink.
    virtual void post(engine::ControlEvent event) = 0;

    // One device thread at a time (calls must not overlap; a lock the
    // device API holds around its callbacks is enough). Never blocks or
    // allocates. False if the hand-off queue is full (the event is lost and
    // counted).
    virtual bool post_from_device_thread(engine::ControlEvent event) noexcept = 0;

    // Message thread: a device of this source appeared or went away. A
    // device going away releases every note it holds (after mapping any of
    // its events still waiting in the hand-off queue).
    virtual void device_connected(std::uint32_t device, const juce::String& name) = 0;
    virtual void device_disconnected(std::uint32_t device) = 0;

    // Message thread: release every note this source holds (focus loss).
    virtual void release_all() = 0;
};

class InputSource {
public:
    virtual ~InputSource() = default;

    [[nodiscard]] virtual juce::String name() const = 0;
    [[nodiscard]] virtual InputCapabilities capabilities() const = 0;

    // Message thread. The sink outlives the source's started period.
    virtual void start(InputSink& sink) = 0;
    virtual void stop() = 0;
};

// Creates a source of one kind (message thread). Context the source needs
// (a device manager, a window) is captured by the factory.
using InputSourceFactory = std::function<std::unique_ptr<InputSource>()>;

} // namespace pun::platform
