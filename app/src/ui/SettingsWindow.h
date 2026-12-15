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

// Its height is its content's (issue #391): JUCE's selector sets its own
// height to what it shows, and CUE OUT goes right under its last row (the
// MIDI inputs); the component then sets its own height to end below CUE OUT
// (whatever the number of channels and MIDI inputs), and calls
// on_height_changed when that changes later (another driver type, device or
// MIDI input). Its width is its parent's to set.
class SettingsComponent final : public juce::Component,
                                private juce::ChangeListener,
                                private juce::AsyncUpdater {
public:
    // `demo_midi` (--demo-settings, issue #388): the MIDI inputs listed are
    // ui::demo_settings::midi_inputs, drawn as the selector draws its own,
    // never the system's (nothing is enabled or opened by a click).
    explicit SettingsComponent(platform::AudioDeviceAdapter& adapter, bool demo_midi = false);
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
    // For tests: the demo's MIDI list (nullptr without demo_midi).
    [[nodiscard]] const juce::ListBox* demo_midi_list() const noexcept { return demo_midi_list_.get(); }
    // For tests: the bottom of the device panel's last row (the MIDI inputs'
    // list), in this component's coordinates; CUE OUT's row starts below it.
    [[nodiscard]] int panel_bottom() const;
    [[nodiscard]] const juce::Label& cue_label() const noexcept { return cue_label_; }

    // Called when the content's height changes after construction (the
    // window fits itself to it).
    std::function<void()> on_height_changed;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void childBoundsChanged(juce::Component* child) override;

private:
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void handleAsyncUpdate() override;
    void pick(int id);
    void place_demo_midi();

    bool laying_out_ = false;

    platform::AudioDeviceAdapter& adapter_;
    std::unique_ptr<juce::LookAndFeel_V4> look_;
    juce::AudioDeviceSelectorComponent selector_;
    std::unique_ptr<juce::ListBoxModel> demo_midi_model_; // --demo-settings (issue #388)
    std::unique_ptr<juce::ListBox> demo_midi_list_;
    std::unique_ptr<juce::Label> demo_midi_label_;
    juce::Label cue_label_;
    juce::ComboBox cue_box_;
    juce::Label cue_note_;
    std::vector<ui::OutputChoice> cue_choices_; // in the box now
    juce::String pick_note_;                    // the last pick's error, if any
};

class SettingsWindow final : public juce::DocumentWindow {
public:
    // Fitted and centred on the monitor `beside` is on (issue #99): as tall
    // as its content (issue #391), which scrolls only when the work area is
    // shorter.
    SettingsWindow(const juce::String& name, platform::AudioDeviceAdapter& adapter,
                   const juce::Component* beside = nullptr);

    [[nodiscard]] SettingsComponent& content() noexcept { return *content_; }

    std::function<void()> on_close;
    void closeButtonPressed() override;

private:
    // The content's height changed: the window follows it, kept inside its
    // monitor's work area.
    void fit_height();

    SettingsComponent* content_ = nullptr; // in the window's viewport, which owns it
};

// Debug (--demo-settings, issue #388, ADR 0402): SETTINGS as a picture
// inside the frame, so --snapshot shows it (a window of its own is not in
// the frame's snapshot): a title strip like the window's and the real
// SettingsComponent on made-up drivers (its own engine and device adapter;
// the devices are ui::demo_settings', never run a callback and touch no
// hardware), the demo's MIDI inputs, CUE OUT on outputs 3/4. Centred in its
// parent.
class DemoSettingsPicture final : public juce::Component {
public:
    explicit DemoSettingsPicture(const juce::String& name);
    ~DemoSettingsPicture() override;

    [[nodiscard]] SettingsComponent& content() noexcept { return *content_; }
    [[nodiscard]] platform::AudioDeviceAdapter& adapter() noexcept { return *adapter_; }

    void paint(juce::Graphics& g) override;
    void resized() override;
    void parentHierarchyChanged() override;
    void parentSizeChanged() override;
    void childBoundsChanged(juce::Component* child) override;

private:
    void centre();

    juce::String title_;
    std::unique_ptr<engine::Engine> engine_;
    std::unique_ptr<platform::AudioDeviceAdapter> adapter_;
    std::unique_ptr<SettingsComponent> content_;
};

} // namespace pun::app
