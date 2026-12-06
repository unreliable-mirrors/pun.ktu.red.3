// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A fake JUCE audio driver for headless tests of the device adapter
// (issue #5). Platform tests only (links JUCE; never include from engine
// tests).
//
// FakeDeviceType is a driver type with a list of named devices that a test
// can change (to simulate unplugging) and can make fail to open, or open
// slowly (blocking, like an ASIO driver whose hardware is absent); it
// counts how often each device was asked for. Its
// devices never run a thread: a test drives the callback by calling
// FakeAudioDevice::process, which goes through the AudioDeviceManager's own
// callback handler exactly as a real driver would.

#include <juce_audio_devices/juce_audio_devices.h>

#include <chrono>
#include <cstdint>
#include <map>
#include <thread>
#include <vector>

namespace pun::test {

struct FakeDeviceOptions {
    int input_latency = 96;
    int output_latency = 160;
    int inputs = 2;
    int outputs = 2;
    // Issue #103: what the device offers (a cue device that lacks the main rate).
    juce::Array<double> rates{44100.0, 48000.0, 96000.0};
    juce::Array<int> buffer_sizes{32, 64, 128, 256, 512};
    int default_buffer = 128;
    // Issue #288: opened at another buffer, the device opens but its
    // callback never runs (process() does nothing).
    bool runs_only_at_default_buffer = false;
};

class FakeAudioDevice final : public juce::AudioIODevice {
public:
    FakeAudioDevice(const juce::String& device_name, const juce::String& type, FakeDeviceOptions options)
        : juce::AudioIODevice(device_name, type), options_(options)
    {
    }
    ~FakeAudioDevice() override { close(); }

    juce::StringArray getOutputChannelNames() override { return names("Out", options_.outputs); }
    juce::StringArray getInputChannelNames() override { return names("In", options_.inputs); }
    juce::Array<double> getAvailableSampleRates() override { return options_.rates; }
    juce::Array<int> getAvailableBufferSizes() override { return options_.buffer_sizes; }
    int getDefaultBufferSize() override { return options_.default_buffer; }

    juce::String open(const juce::BigInteger& inputs, const juce::BigInteger& outputs, double rate,
                      int buffer) override
    {
        inputs_ = inputs;
        inputs_.setRange(options_.inputs, 256, false);
        outputs_ = outputs;
        outputs_.setRange(options_.outputs, 256, false);
        rate_ = rate > 0.0 ? rate : 48000.0;
        if (!options_.rates.isEmpty() && !options_.rates.contains(rate_)) {
            rate_ = options_.rates[0]; // a rate it lacks: its own
        }
        buffer_ = buffer > 0 ? buffer : getDefaultBufferSize();
        open_ = true;
        return {};
    }
    void close() override
    {
        stop();
        open_ = false;
    }
    bool isOpen() override { return open_; }
    void start(juce::AudioIODeviceCallback* callback) override
    {
        if (callback != nullptr && callback_ == nullptr) {
            callback->audioDeviceAboutToStart(this);
            callback_ = callback;
        }
    }
    void stop() override
    {
        if (auto* callback = callback_) {
            callback_ = nullptr;
            callback->audioDeviceStopped();
        }
    }
    bool isPlaying() override { return callback_ != nullptr; }

    // Issue #103: a driver reset (stops and starts with the same callback,
    // which hears audioDeviceAboutToStart again) and a driver error.
    void restart()
    {
        auto* callback = callback_;
        stop();
        start(callback);
    }
    void report_error(const juce::String& message)
    {
        if (callback_ != nullptr) {
            callback_->audioDeviceError(message);
        }
    }
    juce::String getLastError() override { return {}; }
    int getCurrentBufferSizeSamples() override { return buffer_; }
    double getCurrentSampleRate() override { return rate_; }
    int getCurrentBitDepth() override { return 32; }
    juce::BigInteger getActiveOutputChannels() const override { return outputs_; }
    juce::BigInteger getActiveInputChannels() const override { return inputs_; }
    int getOutputLatencyInSamples() override { return options_.output_latency; }
    int getInputLatencyInSamples() override { return options_.input_latency; }

    // One device callback of `frames` frames, every active input channel
    // filled with `input_value`. Returns the active output channels.
    std::vector<std::vector<float>> process(int frames, float input_value = 0.0f)
    {
        const int ins = inputs_.countNumberOfSetBits();
        const int outs = outputs_.countNumberOfSetBits();
        std::vector<std::vector<float>> in(static_cast<std::size_t>(ins),
                                           std::vector<float>(static_cast<std::size_t>(frames), input_value));
        std::vector<std::vector<float>> out(static_cast<std::size_t>(outs),
                                            std::vector<float>(static_cast<std::size_t>(frames), -2.0f));
        std::vector<const float*> in_ptrs;
        std::vector<float*> out_ptrs;
        for (auto& c : in) {
            in_ptrs.push_back(c.data());
        }
        for (auto& c : out) {
            out_ptrs.push_back(c.data());
        }
        const bool runs = !options_.runs_only_at_default_buffer || buffer_ == options_.default_buffer;
        if (callback_ != nullptr && runs) {
            callback_->audioDeviceIOCallbackWithContext(in_ptrs.data(), ins, out_ptrs.data(), outs, frames, {});
        }
        return out;
    }

private:
    static juce::StringArray names(const juce::String& prefix, int count)
    {
        juce::StringArray result;
        for (int i = 0; i < count; ++i) {
            result.add(prefix + " " + juce::String(i + 1));
        }
        return result;
    }

    FakeDeviceOptions options_;
    juce::BigInteger inputs_;
    juce::BigInteger outputs_;
    double rate_ = 48000.0;
    int buffer_ = 128;
    bool open_ = false;
    juce::AudioIODeviceCallback* callback_ = nullptr;
};

class FakeDeviceType final : public juce::AudioIODeviceType {
public:
    // `whole_devices`: inputs and outputs are one device (like ASIO), else
    // separate lists (like WASAPI).
    FakeDeviceType(const juce::String& name, juce::StringArray devices, bool whole_devices = false,
                   FakeDeviceOptions options = {})
        : juce::AudioIODeviceType(name), devices_(std::move(devices)), whole_(whole_devices), options_(options)
    {
    }

    void scanForDevices() override {}
    juce::StringArray getDeviceNames(bool) const override { return devices_; }
    int getDefaultDeviceIndex(bool) const override { return 0; }
    int getIndexOfDevice(juce::AudioIODevice* device, bool) const override
    {
        return device != nullptr ? devices_.indexOf(device->getName()) : -1;
    }
    bool hasSeparateInputsAndOutputs() const override { return !whole_; }
    juce::AudioIODevice* createDevice(const juce::String& output_name, const juce::String& input_name) override
    {
        const juce::String name = output_name.isNotEmpty() ? output_name : input_name;
        ++creations_[name];
        if (const auto slow = slow_.find(name); slow != slow_.end()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(slow->second));
        }
        if (!devices_.contains(name) || failing_.contains(name)) {
            return nullptr; // "cannot open"
        }
        const auto own = device_options_.find(name);
        return new FakeAudioDevice(name, getTypeName(), own != device_options_.end() ? own->second : options_);
    }

    void fail_to_open(const juce::String& name) { failing_.add(name); }
    // Issue #103: `name` opens with these options instead of the type's.
    void set_device_options(const juce::String& name, FakeDeviceOptions options) { device_options_[name] = options; }
    void open_again(const juce::String& name) { failing_.removeString(name); }

    // Opening (or failing to open) `name` blocks for `ms` milliseconds.
    void slow_to_open(const juce::String& name, int ms) { slow_[name] = ms; }

    // How often createDevice was called for `name`.
    [[nodiscard]] int creations(const juce::String& name) const
    {
        const auto it = creations_.find(name);
        return it != creations_.end() ? it->second : 0;
    }
    [[nodiscard]] int creations() const
    {
        int n = 0;
        for (const auto& [name, count] : creations_) {
            n += count;
        }
        return n;
    }

    // Simulates plugging a device in.
    void add_device(const juce::String& name)
    {
        devices_.add(name);
        callDeviceChangeListeners();
    }

    // Simulates unplugging: the device leaves the list and listeners hear of it.
    void remove_device(const juce::String& name)
    {
        devices_.removeString(name);
        callDeviceChangeListeners();
    }

private:
    juce::StringArray devices_;
    juce::StringArray failing_;
    std::map<juce::String, int> slow_;
    std::map<juce::String, int> creations_;
    std::map<juce::String, FakeDeviceOptions> device_options_;
    bool whole_;
    FakeDeviceOptions options_;
};

} // namespace pun::test
