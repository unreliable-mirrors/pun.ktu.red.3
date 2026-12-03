// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// MIDI input (ADR 0005, 0020; issue #6): every enabled MIDI input device,
// as control events.
//
//   note on (velocity > 0)   -> press      midi:ch<1-16>:note:<0-127>  velocity / 127
//   note off, note on vel 0  -> release    midi:ch<c>:note:<n>
//   controller               -> axis       midi:ch<c>:cc:<0-127>       value / 127
//   pitch bend               -> pitch      midi:ch<c>:pitch            -1..1 (0 = centre)
//   channel pressure         -> aftertouch midi:ch<c>:pressure         value / 127
//   poly aftertouch          -> aftertouch midi:ch<c>:note:<n>         value / 127
// Anything else (clock, sysex, program change) is ignored for now. Note and
// CC numbers stay in the ids as they came ("passed through as-is"); the
// mapping decides what they do.
//
// Devices: the player enables inputs in the device window (JUCE's
// AudioDeviceManager, which saves them with the device settings). Devices
// may come and go while running: a new one shows up in the window at once;
// an enabled one that is unplugged releases its held notes, is closed, and
// is opened again when it comes back (by its identifier, or, as Android
// gives a replugged device a new one, by its name: issue #274). Disabling a device in the window also
// releases its notes. Each device is a separate `device` key in the events.
//
// Threads: MIDI messages arrive on a JUCE MIDI thread (one at a time: the
// device manager holds a lock around its MIDI callbacks) and are handed to
// the message thread through the input manager's lock-free queue. Device
// changes are handled on the message thread.

#include <pun/platform/input_source.hpp>

#include <juce_audio_devices/juce_audio_devices.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>

namespace pun::platform {

// Which MIDI inputs exist and which are open: the app's AudioDeviceManager,
// or a fake in tests. Message thread, except that the callback added with
// add_callback is called on device threads.
class MidiDevices {
public:
    virtual ~MidiDevices() = default;
    [[nodiscard]] virtual juce::Array<juce::MidiDeviceInfo> available() = 0;
    [[nodiscard]] virtual bool is_enabled(const juce::String& identifier) = 0;
    virtual void set_enabled(const juce::String& identifier, bool enabled) = 0;
    // Deliver messages from every enabled input to `callback`. After
    // remove_callback returns, no call to it is running or will start.
    virtual void add_callback(juce::MidiInputCallback& callback) = 0;
    virtual void remove_callback(juce::MidiInputCallback& callback) = 0;

    // Set by the source: called (message thread) when the device list or
    // the enabled set may have changed.
    std::function<void()> on_change;
};

// MidiDevices over a JUCE AudioDeviceManager (which must outlive it).
class DeviceManagerMidi final : public MidiDevices, private juce::ChangeListener {
public:
    explicit DeviceManagerMidi(juce::AudioDeviceManager& manager);
    ~DeviceManagerMidi() override;

    [[nodiscard]] juce::Array<juce::MidiDeviceInfo> available() override;
    [[nodiscard]] bool is_enabled(const juce::String& identifier) override;
    void set_enabled(const juce::String& identifier, bool enabled) override;
    void add_callback(juce::MidiInputCallback& callback) override;
    void remove_callback(juce::MidiInputCallback& callback) override;

private:
    void changeListenerCallback(juce::ChangeBroadcaster*) override;

    juce::AudioDeviceManager& manager_;
    juce::MidiDeviceListConnection connection_;
};

class MidiInputSource final : public InputSource, private juce::MidiInputCallback {
public:
    // `open_every_input` (Android, issue #274): an input seen for the first
    // time (at start, or plugged in) is opened at once. Android numbers a
    // device anew each time it is plugged in, so neither the saved enabled
    // inputs nor a choice in the device window outlive a replug there.
    explicit MidiInputSource(std::unique_ptr<MidiDevices> devices, bool open_every_input = false);
    ~MidiInputSource() override;

    [[nodiscard]] juce::String name() const override { return "MIDI"; }
    [[nodiscard]] InputCapabilities capabilities() const override;
    void start(InputSink& sink) override;
    void stop() override;

    // What the device callback does: decode one message from the device
    // `identifier` and hand it to the message thread. Device thread (one at
    // a time); public for tests.
    void handle_message(const juce::String& identifier, const juce::MidiMessage& message) noexcept;

    // Message thread: compare the device list and enabled set with what the
    // source knows (runs on every change notification; public for tests).
    void reconcile();

    // The `device` key events from this input carry (a hash of its JUCE
    // identifier; never 0).
    [[nodiscard]] static std::uint32_t device_key(const juce::String& identifier) noexcept;

    // Enabled devices that were unplugged and will be reopened when back.
    [[nodiscard]] const std::set<juce::String>& waiting_for_return() const noexcept { return returning_; }

private:
    void handleIncomingMidiMessage(juce::MidiInput* source, const juce::MidiMessage& message) override;

    struct Active {
        juce::String name;
        std::uint32_t key = 0;
    };

    std::unique_ptr<MidiDevices> devices_;
    std::atomic<InputSink*> sink_{nullptr};
    std::map<juce::String, Active> active_; // enabled and connected
    std::set<juce::String> returning_;
    std::map<juce::String, juce::String> returning_names_; // identifier -> name (issue #274)
    std::set<juce::String> seen_;                          // open_every_input: inputs seen so far
    bool open_every_input_ = false;
    bool reconciling_ = false;
};

} // namespace pun::platform
