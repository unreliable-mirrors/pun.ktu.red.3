// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "SettingsWindow.h"

#include "CueOutputs.h"
#include "Theme.h"
#include "WindowPlacement.h"

#include <algorithm>
#include <utility>

namespace pun::app {

namespace {

// The selector in the bar's colours: green on violet-black, 1 px frames.
class SettingsLook final : public juce::LookAndFeel_V4 {
public:
    SettingsLook()
        : juce::LookAndFeel_V4(juce::LookAndFeel_V4::ColourScheme(
              theme::background, theme::background, theme::background, theme::dim(theme::green), theme::green,
              theme::green, theme::background, theme::green, theme::green))
    {
        setColour(juce::ComboBox::backgroundColourId, theme::background);
        setColour(juce::ComboBox::outlineColourId, theme::green);
        setColour(juce::ComboBox::textColourId, theme::green);
        setColour(juce::ComboBox::arrowColourId, theme::green);
        setColour(juce::Label::textColourId, theme::green);
        setColour(juce::TextButton::buttonColourId, theme::background);
        setColour(juce::TextButton::textColourOffId, theme::green);
        setColour(juce::ListBox::backgroundColourId, theme::background);
        setColour(juce::ListBox::outlineColourId, theme::green);
        setColour(juce::ToggleButton::textColourId, theme::green);
        setColour(juce::ToggleButton::tickColourId, theme::green);
        setColour(juce::PopupMenu::backgroundColourId, theme::background);
        setColour(juce::PopupMenu::textColourId, theme::green);
        setColour(juce::PopupMenu::highlightedBackgroundColourId, theme::green);
        setColour(juce::PopupMenu::highlightedTextColourId, theme::background);
    }
    juce::Font getComboBoxFont(juce::ComboBox&) override { return theme::font(15.0f); }
    juce::Font getLabelFont(juce::Label&) override { return theme::font(15.0f); }
    juce::Font getPopupMenuFont() override { return theme::font(15.0f); }
    juce::Font getTextButtonFont(juce::TextButton&, int) override { return theme::font(15.0f); }
};

} // namespace

SettingsComponent::SettingsComponent(platform::AudioDeviceAdapter& adapter)
    : adapter_(adapter),
      look_(std::make_unique<SettingsLook>()),
      selector_(adapter.manager(),
                0, 256, // inputs: none to all
                1, 256, // outputs
                true,   // MIDI inputs (saved with the device settings)
                false,  // MIDI output
                true,   // channels as stereo pairs
                false)  // advanced options always shown
{
    setLookAndFeel(look_.get());
    addAndMakeVisible(selector_);
    cue_label_.setText("CUE OUT", juce::dontSendNotification);
    addAndMakeVisible(cue_label_);
    cue_box_.onChange = [this] { pick(cue_box_.getSelectedId()); };
    addAndMakeVisible(cue_box_);
    cue_note_.setColour(juce::Label::textColourId, theme::lavender);
    addAndMakeVisible(cue_note_);
    adapter_.manager().addChangeListener(this);
    refresh_cue();
    setSize(640, 620);
}

SettingsComponent::~SettingsComponent()
{
    adapter_.manager().removeChangeListener(this);
    setLookAndFeel(nullptr);
}

void SettingsComponent::changeListenerCallback(juce::ChangeBroadcaster*)
{
    refresh_cue();
}

void SettingsComponent::pick(int id)
{
    if (id <= 0 || static_cast<std::size_t>(id) > cue_choices_.size()) {
        return; // nothing chosen (NEEDS 4 OUTS, a lost device)
    }
    const auto choice = cue_choices_[static_cast<std::size_t>(id - 1)];
    const juce::String error = on_pick_cue ? on_pick_cue(choice) : pick_cue(adapter_, choice);
    // A device's error is its cue problem (shown from the status too).
    pick_note_ = error.isEmpty() ? juce::String()
                 : choice.is_device() ? error.toUpperCase()
                                      : "CUE: " + error.toUpperCase();
    refresh_cue();
}

void SettingsComponent::refresh_cue()
{
    const auto view = cue_outputs_view(adapter_);
    // As MASTER's picker: NONE, the pairs, the other output devices; nothing
    // to pick with neither a pair nor another device (NEEDS 4 OUTS).
    const bool available = view.cue_available();
    auto choices = available ? ui::cue_output_choices(view) : std::vector<ui::OutputChoice>{};
    const auto same = [](const ui::OutputChoice& a, const ui::OutputChoice& b) {
        return a.pair == b.pair && a.name == b.name && a.device == b.device;
    };
    if (!std::equal(choices.begin(), choices.end(), cue_choices_.begin(), cue_choices_.end(), same)) {
        cue_choices_ = std::move(choices);
        cue_box_.clear(juce::dontSendNotification);
        for (std::size_t i = 0; i < cue_choices_.size(); ++i) {
            cue_box_.addItem(juce::String(juce::CharPointer_UTF8(cue_choices_[i].name.c_str())),
                             static_cast<int>(i) + 1);
        }
    }
    int selected = 0;
    for (std::size_t i = 0; i < cue_choices_.size(); ++i) {
        if (ui::cue_choice_selected(view, cue_choices_[i])) {
            selected = static_cast<int>(i) + 1;
            break;
        }
    }
    // Nothing selected: why ("NEEDS 4 OUTS", "NO DEVICE"), or the chosen
    // device that is not listed now (lost).
    cue_box_.setTextWhenNothingSelected(juce::String(juce::CharPointer_UTF8(ui::cue_output_text(view).c_str())));
    if (cue_box_.getSelectedId() != selected) {
        cue_box_.setSelectedId(selected, juce::dontSendNotification);
    }
    cue_box_.setEnabled(available);
    const auto problem = cue_problem_text(adapter_.status());
    const juce::String note = !problem.empty() ? juce::String(juce::CharPointer_UTF8(problem.c_str())) : pick_note_;
    if (cue_note_.getText() != note) {
        cue_note_.setText(note, juce::dontSendNotification);
    }
}

void SettingsComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    g.setColour(theme::lavender);
    g.setFont(theme::font(18.0f));
    g.drawText("SETTINGS  AUDIO DEVICE, MIDI INPUTS, CUE", getLocalBounds().reduced(16, 10).removeFromTop(24),
               juce::Justification::centredLeft, false);
}

void SettingsComponent::resized()
{
    auto area = getLocalBounds().reduced(16, 10);
    area.removeFromTop(32);
    auto cue = area.removeFromBottom(44);
    cue_label_.setBounds(cue.removeFromLeft(120));
    cue_box_.setBounds(cue.removeFromLeft(260).reduced(0, 4));
    cue.removeFromLeft(12);
    cue_note_.setBounds(cue);
    area.removeFromBottom(8);
    selector_.setBounds(area);
}

SettingsWindow::SettingsWindow(const juce::String& name, platform::AudioDeviceAdapter& adapter,
                               const juce::Component* beside)
    : juce::DocumentWindow(name + " SETTINGS", theme::background, juce::DocumentWindow::closeButton)
{
    setUsingNativeTitleBar(true);
    setContentOwned(new SettingsComponent(adapter), true);
    setResizable(true, false);
    window_placement::place_fitted(*this, getWidth(), getHeight(), beside);
    setVisible(true);
}

void SettingsWindow::closeButtonPressed()
{
    setVisible(false);
    if (on_close) {
        on_close();
    }
}

} // namespace pun::app
