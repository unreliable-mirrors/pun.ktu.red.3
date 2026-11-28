// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "SettingsWindow.h"

#include "Theme.h"
#include "WindowPlacement.h"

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
    cue_label_.setText("CUE PAIR", juce::dontSendNotification);
    addAndMakeVisible(cue_label_);
    cue_pair_.onChange = [this] {
        const int id = cue_pair_.getSelectedId();
        if (id <= 0) {
            return; // NEEDS 4 OUTS
        }
        const juce::String error = adapter_.set_cue_pair(id - 1); // id 1: none
        cue_note_.setText(error.isNotEmpty() ? "CUE: " + error : juce::String(), juce::dontSendNotification);
    };
    addAndMakeVisible(cue_pair_);
    cue_note_.setColour(juce::Label::textColourId, theme::lavender);
    addAndMakeVisible(cue_note_);
    adapter_.manager().addChangeListener(this);
    update_cue();
    setSize(640, 620);
}

SettingsComponent::~SettingsComponent()
{
    adapter_.manager().removeChangeListener(this);
    setLookAndFeel(nullptr);
}

void SettingsComponent::changeListenerCallback(juce::ChangeBroadcaster*)
{
    update_cue();
}

void SettingsComponent::update_cue()
{
    const auto s = adapter_.status();
    const int outputs = s.open ? s.device_outputs : 0;
    if (outputs != cue_outputs_seen_) {
        cue_outputs_seen_ = outputs;
        cue_pair_.clear(juce::dontSendNotification);
        if (s.cue_available) {
            cue_pair_.addItem("NONE", 1);
            for (int p = 1; 2 * p + 2 <= outputs; ++p) {
                cue_pair_.addItem("OUT " + juce::String(2 * p + 1) + "/" + juce::String(2 * p + 2), p + 1);
            }
        } else {
            cue_pair_.setTextWhenNothingSelected("NEEDS 4 OUTS");
        }
    }
    if (s.cue_available && cue_pair_.getSelectedId() != s.cue_pair + 1) {
        cue_pair_.setSelectedId(s.cue_pair + 1, juce::dontSendNotification);
    }
    cue_pair_.setEnabled(s.cue_available);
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
    cue_pair_.setBounds(cue.removeFromLeft(200).reduced(0, 4));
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
