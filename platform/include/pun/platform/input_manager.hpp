// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The input manager (ADR 0005, 0020; issue #6): a registry of input source
// factories, the sources it created, the mapping, and the one place that
// pushes input commands to the engine.
//
// Single producer: the engine's command queue has exactly one producer
// thread, the message thread, and it is this class (the app has nothing
// else pushing commands). Sources on the message thread (computer
// keyboard) are mapped and pushed at once. Sources whose events arrive on a
// device thread (MIDI) hand them over through a lock-free SPSC queue per
// source; an AsyncUpdater wakes the message thread, which maps and pushes
// them. Nothing here runs on the audio thread.
//
// Timing: commands go out with sample offset 0 (as soon as possible, ADR
// 0016). Each event keeps the device's timestamp; latency() reports how long
// after it the command was pushed. ADR 0020 describes how timestamps would
// become sample offsets later.
//
// Hot-plug: sources report devices coming and going; a device that goes
// away releases the notes it held. devices() lists what is connected.

#include <pun/engine/command.hpp>
#include <pun/engine/control_event.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/engine/spsc_queue.hpp>
#include <pun/platform/input_source.hpp>

#include <juce_events/juce_events.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace pun::platform {

// Seconds on the clock control events are stamped with (JUCE's
// high-resolution millisecond counter / 1000, the same base as JUCE's MIDI
// timestamps).
[[nodiscard]] double input_clock_seconds() noexcept;

class InputManager final : private juce::AsyncUpdater {
public:
    // Pushes one command to the engine (Engine::push_command); false if the
    // queue is full. Called on the message thread only.
    using CommandSink = std::function<bool(const engine::Command&)>;

    struct Options {
        // Events per source waiting for the message thread: about 1.3 s of
        // a DIN MIDI port at full rate (3125 messages/s) while the message
        // thread is busy. A full queue drops events (counted).
        std::size_t device_queue_capacity = 4096;
    };

    // Event time -> command pushed, for one source.
    struct Latency {
        std::uint64_t count = 0;
        double last_ms = 0.0;
        double max_ms = 0.0;
        double total_ms = 0.0;
        [[nodiscard]] double mean_ms() const noexcept { return count > 0 ? total_ms / static_cast<double>(count) : 0.0; }
    };

    struct Stats {
        std::uint64_t events = 0;           // control events mapped
        std::uint64_t commands = 0;         // commands pushed
        std::uint64_t dropped_commands = 0; // engine queue full
        std::uint64_t dropped_events = 0;   // a device hand-off queue was full
    };

    struct Device {
        juce::String source;
        std::uint32_t device = 0;
        juce::String name;
    };

    // Message thread.
    explicit InputManager(CommandSink sink, engine::Mapping mapping = engine::default_mapping());
    InputManager(CommandSink sink, engine::Mapping mapping, Options options);
    // Stops every source and releases every held note.
    ~InputManager() override;

    InputManager(const InputManager&) = delete;
    InputManager& operator=(const InputManager&) = delete;

    // A new kind of input: one factory. Registering a kind again replaces
    // its factory (sources already created are kept).
    void register_factory(const juce::String& kind, InputSourceFactory factory);
    [[nodiscard]] juce::StringArray kinds() const;

    // Creates and starts a source of a registered kind. nullptr if the kind
    // is unknown or its factory made nothing. The manager owns the source.
    InputSource* add_source(const juce::String& kind);
    // One source of every registered kind that has none yet.
    void add_all_sources();
    [[nodiscard]] std::vector<InputSource*> sources() const;

    void set_mapping(engine::Mapping mapping);
    [[nodiscard]] const engine::InputMapper& mapper() const noexcept { return mapper_; }

    // Maps everything waiting in the device hand-off queues. Runs on its
    // own on the message thread after a device thread posts; tests call it.
    void process_pending();

    // As if `from` had posted `event` on the message thread (scripted input).
    void post(InputSource& from, engine::ControlEvent event);

    // Releases every held note (all sources).
    void release_all();

    // Issue #79: app actions (PLAY, TAP... bound by MIDI learn) go to this
    // callback, on the message thread, in event order. It may change the
    // mapping only later (callAsync), not from inside the call.
    std::function<void(const engine::AppAction&)> on_app_action;
    // Issue #79 (MIDI learn): sees every event before the mapping; returning
    // true consumes it (it is not mapped). The same rule about the mapping.
    std::function<bool(const engine::ControlEvent&)> intercept;

    [[nodiscard]] std::vector<Device> devices() const;
    [[nodiscard]] Stats stats() const noexcept;
    [[nodiscard]] Latency latency(const InputSource& source) const;
    [[nodiscard]] std::optional<engine::ControlEvent> last_event() const noexcept { return last_event_; }
    [[nodiscard]] juce::String source_name(std::uint32_t source) const;

private:
    class Slot;

    void handleAsyncUpdate() override { process_pending(); }
    void drain(Slot& slot);
    void map(Slot& slot, const engine::ControlEvent& event);
    void push_pending(Slot* slot, double event_time);
    [[nodiscard]] Slot* slot_of(const InputSource& source) const;

    CommandSink sink_;
    Options options_;
    engine::InputMapper mapper_;
    std::map<juce::String, InputSourceFactory> factories_;
    std::vector<std::unique_ptr<Slot>> slots_;
    std::vector<engine::Command> scratch_;
    std::vector<engine::AppAction> app_scratch_;
    Stats stats_;
    std::optional<engine::ControlEvent> last_event_;
    std::atomic<std::uint64_t> dropped_events_{0};
};

} // namespace pun::platform
