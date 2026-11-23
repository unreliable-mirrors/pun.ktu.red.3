#pragma once

// A fake JUCE audio driver for headless tests of the device adapter
// (issue #5). Platform tests only (links JUCE; never include from engine
// tests).
//
// FakeDeviceType is a driver type with a list of named devices that a test
// can change (to simulate unplugging) and can make fail to open. Its
// devices never run a thread: a test drives the callback by calling
// FakeAudioDevice::process, which goes through the AudioDeviceManager's own
// callback handler exactly as a real driver would.

#include <juce_audio_devices/juce_audio_devices.h>

#include <cstdint>
#include <vector>

namespace pun::test {

struct FakeDeviceOptions {
    int input_latency = 96;
    int output_latency = 160;
    int inputs = 2;
    int outputs = 2;
};

class FakeAudioDevice final : public juce::AudioIODevice {
public:
    FakeAudioDevice(const juce::String& name, const juce::String& type, FakeDeviceOptions options)
        : juce::AudioIODevice(name, type), options_(options)
    {
    }
    ~FakeAudioDevice() override { close(); }

    juce::StringArray getOutputChannelNames() override { return names("Out", options_.outputs); }
    juce::StringArray getInputChannelNames() override { return names("In", options_.inputs); }
    juce::Array<double> getAvailableSampleRates() override { return {44100.0, 48000.0, 96000.0}; }
    juce::Array<int> getAvailableBufferSizes() override { return {32, 64, 128, 256, 512}; }
    int getDefaultBufferSize() override { return 128; }

    juce::String open(const juce::BigInteger& inputs, const juce::BigInteger& outputs, double rate,
                      int buffer) override
    {
        inputs_ = inputs;
        inputs_.setRange(options_.inputs, 256, false);
        outputs_ = outputs;
        outputs_.setRange(options_.outputs, 256, false);
        rate_ = rate > 0.0 ? rate : 48000.0;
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
        if (callback_ != nullptr) {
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
        if (!devices_.contains(name) || failing_.contains(name)) {
            return nullptr; // "cannot open"
        }
        return new FakeAudioDevice(name, getTypeName(), options_);
    }

    void fail_to_open(const juce::String& name) { failing_.add(name); }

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
    bool whole_;
    FakeDeviceOptions options_;
};

} // namespace pun::test
