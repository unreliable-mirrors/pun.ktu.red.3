// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// SETTINGS from the logo's set menu (issue #79, ADR 0070): the audio device,
// the MIDI inputs and CUE OUT, in a window of its own. JUCE's device
// selector (the same one the utility window has; JUCE saves its choices,
// and the app saves them with the device settings) and the adapter's cue
// output, in the bar's colours. Closing it hands the keys back to the frame.
//
// CUE OUT (issue #287, ADR 0128, 0132): the same choices as MASTER's picker
// (NONE, the device's pairs, the other output devices), the same pick
// (on_pick_cue: the app's, which saves the device settings), and the cue
// device's problem in the note beside it. It follows the adapter: a choice
// made in MASTER shows here at the next refresh_cue (the app's poll, or a
// device change).

#include <pun/platform/audio_device_adapter.hpp>
#include <pun/ui/master_tab.hpp>

#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace pun::app {

class SettingsComponent final : public juce::Component, private juce::ChangeListener {
public:
    explicit SettingsComponent(platform::AudioDeviceAdapter& adapter);
    ~SettingsComponent() override;

    // A pick from CUE OUT; returns the adapter's error (empty: none). The app
    // sets it to MASTER's pick (it saves the device settings); unset: pick_cue
    // alone.
    std::function<juce::String(const ui::OutputChoice& choice)> on_pick_cue;

    // The box and the note as the adapter is now (also a choice made in MASTER).
    void refresh_cue();

    // For tests: the box (item id i + 1 is cue_choices()[i]) and the note.
    [[nodiscard]] juce::ComboBox& cue_box() noexcept { return cue_box_; }
    [[nodiscard]] const juce::Label& cue_note() const noexcept { return cue_note_; }
    [[nodiscard]] const std::vector<ui::OutputChoice>& cue_choices() const noexcept { return cue_choices_; }

    void paint(juce::Graphics& g) override;
    void resized() override;

private:
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void pick(int id);

    platform::AudioDeviceAdapter& adapter_;
    std::unique_ptr<juce::LookAndFeel_V4> look_;
    juce::AudioDeviceSelectorComponent selector_;
    juce::Label cue_label_;
    juce::ComboBox cue_box_;
    juce::Label cue_note_;
    std::vector<ui::OutputChoice> cue_choices_; // in the box now
    juce::String pick_note_;                    // the last pick's error, if any
};

class SettingsWindow final : public juce::DocumentWindow {
public:
    // Fitted and centred on the monitor `beside` is on (issue #99).
    SettingsWindow(const juce::String& name, platform::AudioDeviceAdapter& adapter,
                   const juce::Component* beside = nullptr);

    [[nodiscard]] SettingsComponent& content() noexcept
    {
        return *static_cast<SettingsComponent*>(getContentComponent());
    }

    std::function<void()> on_close;
    void closeButtonPressed() override;
};

} // namespace pun::app
