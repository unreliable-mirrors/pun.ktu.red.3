// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// MIDI devices for MidiInputSource tests (issue #6): a list of "connected"
// inputs and an enabled set the test controls, instead of the OS and
// JUCE's AudioDeviceManager. Platform test code.

#include <pun/platform/midi_input_source.hpp>

#include <memory>
#include <set>

namespace pun::test {

struct FakeMidiState {
    juce::Array<juce::MidiDeviceInfo> available;
    std::set<juce::String> enabled;
    juce::MidiInputCallback* callback = nullptr;
    int enable_calls = 0;
    int disable_calls = 0;
    platform::MidiDevices* devices = nullptr; // to send change notifications

    void plug(const juce::String& identifier, const juce::String& name, bool enable)
    {
        available.add(juce::MidiDeviceInfo(name, identifier));
        if (enable) {
            enabled.insert(identifier);
        }
        notify();
    }
    void unplug(const juce::String& identifier)
    {
        available.removeIf([&](const juce::MidiDeviceInfo& d) { return d.identifier == identifier; });
        // Like JUCE: the input stays "enabled" (and dead) after an unplug.
        notify();
    }
    void set_enabled_by_player(const juce::String& identifier, bool enable)
    {
        if (enable) {
            enabled.insert(identifier);
        } else {
            enabled.erase(identifier);
        }
        notify();
    }
    void notify()
    {
        if (devices != nullptr && devices->on_change) {
            devices->on_change();
        }
    }
};

class FakeMidiDevices final : public platform::MidiDevices {
public:
    explicit FakeMidiDevices(std::shared_ptr<FakeMidiState> state) : state_(std::move(state)) { state_->devices = this; }
    ~FakeMidiDevices() override { state_->devices = nullptr; }

    [[nodiscard]] juce::Array<juce::MidiDeviceInfo> available() override { return state_->available; }
    [[nodiscard]] bool is_enabled(const juce::String& identifier) override
    {
        return state_->enabled.count(identifier) > 0;
    }
    void set_enabled(const juce::String& identifier, bool enabled) override
    {
        if (enabled) {
            ++state_->enable_calls;
            state_->enabled.insert(identifier);
        } else {
            ++state_->disable_calls;
            state_->enabled.erase(identifier);
        }
        state_->notify(); // as JUCE would (asynchronously); the source must cope with re-entry
    }
    void add_callback(juce::MidiInputCallback& callback) override { state_->callback = &callback; }
    void remove_callback(juce::MidiInputCallback&) override { state_->callback = nullptr; }

private:
    std::shared_ptr<FakeMidiState> state_;
};

} // namespace pun::test
