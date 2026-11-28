// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// SETTINGS from the logo's set menu (issue #79, ADR 0070): the audio device,
// the MIDI inputs and the cue pair, in a window of its own. JUCE's device
// selector (the same one the utility window has; JUCE saves its choices,
// and the app saves them with the device settings) and the adapter's cue
// pair, in the bar's colours. Closing it hands the keys back to the frame.

#include <pun/platform/audio_device_adapter.hpp>

#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>

namespace pun::app {

class SettingsComponent final : public juce::Component, private juce::ChangeListener {
public:
    explicit SettingsComponent(platform::AudioDeviceAdapter& adapter);
    ~SettingsComponent() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

private:
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void update_cue();

    platform::AudioDeviceAdapter& adapter_;
    std::unique_ptr<juce::LookAndFeel_V4> look_;
    juce::AudioDeviceSelectorComponent selector_;
    juce::Label cue_label_;
    juce::ComboBox cue_pair_;
    juce::Label cue_note_;
    int cue_outputs_seen_ = -1;
};

class SettingsWindow final : public juce::DocumentWindow {
public:
    // Fitted and centred on the monitor `beside` is on (issue #99).
    SettingsWindow(const juce::String& name, platform::AudioDeviceAdapter& adapter,
                   const juce::Component* beside = nullptr);

    std::function<void()> on_close;
    void closeButtonPressed() override;
};

} // namespace pun::app
