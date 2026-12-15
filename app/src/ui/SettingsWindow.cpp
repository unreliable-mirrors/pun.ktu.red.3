// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "SettingsWindow.h"

#include "CueOutputs.h"
#include "Theme.h"
#include "WindowPlacement.h"

#include <pun/engine/engine.hpp>
#include <pun/ui/demo_settings.hpp>

#include <algorithm>
#include <utility>

namespace pun::app {

namespace {

// SettingsComponent's layout (issue #391).
constexpr int content_width = 640;
constexpr int margin_x = 16;
constexpr int margin_y = 10;
constexpr int title_height = 32;
constexpr int selector_room = 3000; // more than it ever shows: it shrinks to its rows
constexpr int cue_gap = 12;         // from the last row to CUE OUT's row
constexpr int cue_row = 44;

// SettingsWindow's content: the settings at the viewport's width and their
// own height, scrolled when the window is shorter (a short screen).
class SettingsViewport final : public juce::Viewport {
public:
    void resized() override
    {
        juce::Viewport::resized();
        if (auto* c = getViewedComponent()) {
            c->setSize(getMaximumVisibleWidth(), c->getHeight());
        }
    }
};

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

// --demo-settings (issue #388): the MIDI inputs as JUCE's selector lists its
// own (a tick box and the name in each 22 px row), from
// ui::demo_settings::midi_inputs. A click changes nothing.
class DemoMidiModel final : public juce::ListBoxModel {
public:
    int getNumRows() override { return static_cast<int>(ui::demo_settings::midi_inputs.size()); }
    void paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool) override
    {
        if (row < 0 || row >= getNumRows() || list_ == nullptr) {
            return;
        }
        const auto& input = ui::demo_settings::midi_inputs[static_cast<std::size_t>(row)];
        const int x = list_->getRowHeight(); // the selector's tick column
        const float tick = static_cast<float>(height) * 0.75f;
        list_->getLookAndFeel().drawTickBox(g, *list_, static_cast<float>(x) - tick,
                                            (static_cast<float>(height) - tick) * 0.5f, tick, tick, input.on, true,
                                            true, false);
        g.setColour(list_->findColour(juce::ListBox::textColourId, true).withMultipliedAlpha(input.on ? 1.0f : 0.6f));
        g.setFont(juce::FontOptions(static_cast<float>(height) * 0.6f));
        g.drawText(juce::String(input.name.data(), input.name.size()), x + 5, 0, width - x - 5, height,
                   juce::Justification::centredLeft, false);
    }
    juce::ListBox* list_ = nullptr;
};

// --demo-settings (issue #388): a made-up driver type listing
// ui::demo_settings' devices. Its devices open at once, never run a
// callback (no thread) and touch no hardware.
class DemoAudioDevice final : public juce::AudioIODevice {
public:
    DemoAudioDevice(const juce::String& device_name, const juce::String& type_name, int outputs, int inputs)
        : juce::AudioIODevice(device_name, type_name), outputs_(outputs), inputs_(inputs)
    {
    }
    ~DemoAudioDevice() override { close(); }

    juce::StringArray getOutputChannelNames() override { return names("Output", outputs_); }
    juce::StringArray getInputChannelNames() override { return names("Input", inputs_); }
    juce::Array<double> getAvailableSampleRates() override
    {
        juce::Array<double> rates;
        for (const double r : ui::demo_settings::sample_rates) {
            rates.add(r);
        }
        return rates;
    }
    juce::Array<int> getAvailableBufferSizes() override
    {
        juce::Array<int> sizes;
        for (const int b : ui::demo_settings::buffer_sizes) {
            sizes.add(b);
        }
        return sizes;
    }
    int getDefaultBufferSize() override { return ui::demo_device::buffer_size; }
    juce::String open(const juce::BigInteger& inputs, const juce::BigInteger& outputs, double rate,
                      int buffer) override
    {
        active_in_ = inputs;
        active_in_.setRange(inputs_, 256, false);
        active_out_ = outputs;
        active_out_.setRange(outputs_, 256, false);
        rate_ = rate > 0.0 ? rate : ui::demo_device::sample_rate;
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
    int getCurrentBitDepth() override { return 24; }
    juce::BigInteger getActiveOutputChannels() const override { return active_out_; }
    juce::BigInteger getActiveInputChannels() const override { return active_in_; }
    int getOutputLatencyInSamples() override { return 0; }
    int getInputLatencyInSamples() override { return 0; }

private:
    static juce::StringArray names(const juce::String& prefix, int count)
    {
        juce::StringArray result;
        for (int i = 0; i < count; ++i) {
            result.add(prefix + " " + juce::String(i + 1));
        }
        return result;
    }

    int outputs_;
    int inputs_;
    juce::BigInteger active_in_;
    juce::BigInteger active_out_;
    double rate_ = ui::demo_device::sample_rate;
    int buffer_ = ui::demo_device::buffer_size;
    bool open_ = false;
    juce::AudioIODeviceCallback* callback_ = nullptr;
};

class DemoDeviceType final : public juce::AudioIODeviceType {
public:
    explicit DemoDeviceType(const juce::String& name) : juce::AudioIODeviceType(name) {}

    void scanForDevices() override {}
    juce::StringArray getDeviceNames(bool inputs) const override
    {
        juce::StringArray names;
        if (inputs) {
            for (const auto d : ui::demo_settings::input_devices) {
                names.add(juce::String(d.data(), d.size()));
            }
        } else {
            for (const auto d : ui::demo_settings::output_devices) {
                names.add(juce::String(d.data(), d.size()));
            }
        }
        return names;
    }
    int getDefaultDeviceIndex(bool) const override { return 0; }
    int getIndexOfDevice(juce::AudioIODevice* device, bool inputs) const override
    {
        return device != nullptr ? getDeviceNames(inputs).indexOf(device->getName()) : -1;
    }
    bool hasSeparateInputsAndOutputs() const override { return true; }
    juce::AudioIODevice* createDevice(const juce::String& output, const juce::String& input) override
    {
        const juce::String name = output.isNotEmpty() ? output : input;
        if (!getDeviceNames(false).contains(name) && !getDeviceNames(true).contains(name)) {
            return nullptr;
        }
        const int outputs = output.isEmpty() ? 0 : ui::demo_settings::outputs_of(output.toStdString());
        const int inputs = input.isEmpty() ? 0 : ui::demo_device::input_channels;
        return new DemoAudioDevice(name, getTypeName(), outputs, inputs);
    }
};

} // namespace

SettingsComponent::SettingsComponent(platform::AudioDeviceAdapter& adapter, bool demo_midi)
    : adapter_(adapter),
      look_(std::make_unique<SettingsLook>()),
      selector_(adapter.manager(),
                0, 256,     // inputs: none to all
                1, 256,     // outputs
                !demo_midi, // MIDI inputs (saved with the device settings); the demo draws its own
                false,      // MIDI output
                true,       // channels as stereo pairs
                false)      // advanced options always shown
{
    setLookAndFeel(look_.get());
    addAndMakeVisible(selector_);
    if (demo_midi) {
        auto model = std::make_unique<DemoMidiModel>();
        demo_midi_list_ = std::make_unique<juce::ListBox>(juce::String(), model.get());
        model->list_ = demo_midi_list_.get();
        demo_midi_model_ = std::move(model);
        demo_midi_list_->setOutlineThickness(1);
        demo_midi_list_->setRowHeight(22);
        addAndMakeVisible(*demo_midi_list_);
        demo_midi_label_ = std::make_unique<juce::Label>(juce::String(), "Active MIDI inputs:");
        demo_midi_label_->setJustificationType(juce::Justification::topRight);
        demo_midi_label_->attachToComponent(demo_midi_list_.get(), true);
    }
    cue_label_.setText("CUE OUT", juce::dontSendNotification);
    addAndMakeVisible(cue_label_);
    cue_box_.onChange = [this] { pick(cue_box_.getSelectedId()); };
    addAndMakeVisible(cue_box_);
    cue_note_.setColour(juce::Label::textColourId, theme::lavender);
    addAndMakeVisible(cue_note_);
    adapter_.manager().addChangeListener(this);
    refresh_cue();
    setSize(content_width, 600); // resized() then sets the height to the content's
}

SettingsComponent::~SettingsComponent()
{
    cancelPendingUpdate();
    adapter_.manager().removeChangeListener(this);
    setLookAndFeel(nullptr);
}

void SettingsComponent::changeListenerCallback(juce::ChangeBroadcaster*)
{
    refresh_cue();
    triggerAsyncUpdate(); // the selector may list more or fewer rows now
}

void SettingsComponent::handleAsyncUpdate()
{
    resized();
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
    if (laying_out_) {
        return;
    }
    laying_out_ = true;
    auto area = getLocalBounds().reduced(margin_x, margin_y);
    area.removeFromTop(title_height);
    // JUCE's selector sets its own height to what it shows (its resized()
    // ends in setSize(width, its last row + one item)); given room enough
    // here, its MIDI list gets its full height (up to 8 rows, then it
    // scrolls). CUE OUT goes right under the last row (issue #391; it sat at
    // the bottom of a fixed 620 px, leaving the selector's unused room empty).
    selector_.setBounds(area.getX(), area.getY(), area.getWidth(), selector_room);
    place_demo_midi();
    auto cue = juce::Rectangle<int>(area.getX(), panel_bottom() + cue_gap, area.getWidth(), cue_row);
    cue_label_.setBounds(cue.removeFromLeft(120));
    cue_box_.setBounds(cue.removeFromLeft(260).reduced(0, 4));
    cue.removeFromLeft(12);
    cue_note_.setBounds(cue);
    const int wanted = cue_label_.getBottom() + margin_y;
    laying_out_ = false;
    if (getHeight() != wanted) {
        setSize(getWidth(), wanted); // resized() again: the same layout
        if (on_height_changed) {
            on_height_changed();
        }
    }
}

int SettingsComponent::panel_bottom() const
{
    if (demo_midi_list_ != nullptr) {
        return demo_midi_list_->getBottom();
    }
    if (const auto* list = selector_.getMidiInputSelectorListBox(); list != nullptr && list->isVisible()) {
        return selector_.getY() + list->getBottom();
    }
    return selector_.getBottom() - selector_.getItemHeight(); // its last row (it ends one item below)
}

void SettingsComponent::childBoundsChanged(juce::Component* child)
{
    if (child == &selector_ && !laying_out_) {
        // The selector changed its own height (another device or driver
        // type): lay out again, after it has finished its own layout.
        triggerAsyncUpdate();
    }
}

void SettingsComponent::place_demo_midi()
{
    if (demo_midi_list_ == nullptr) {
        return;
    }
    // Where the selector puts its own list: in its right column, below the
    // device's settings (it ends one item, 24 px, below the last).
    const auto s = selector_.getBounds();
    const int rows = std::max(2, demo_midi_list_->getListBoxModel()->getNumRows());
    demo_midi_list_->setBounds(s.getX() + selector_.proportionOfWidth(0.35f), s.getBottom() - 24,
                               selector_.proportionOfWidth(0.6f), rows * demo_midi_list_->getRowHeight() + 2);
}

DemoSettingsPicture::DemoSettingsPicture(const juce::String& name)
    : title_(name + " SETTINGS"),
      engine_(std::make_unique<engine::Engine>())
{
    platform::AudioDeviceAdapter::Options options;
    options.device_types = [](juce::OwnedArray<juce::AudioIODeviceType>& types) {
        // Windows Audio first: it opens (ui::demo_device::driver_type).
        types.add(new DemoDeviceType(platform::wasapi_shared_type_name));
        types.add(new DemoDeviceType(platform::wasapi_exclusive_type_name));
    };
    options.cue_device_types = [](juce::OwnedArray<juce::AudioIODeviceType>&) {};
    options.step_delay_ms = 0;
    adapter_ = std::make_unique<platform::AudioDeviceAdapter>(*engine_, options);
    (void)adapter_->open();
    (void)adapter_->set_cue_pair(ui::demo_settings::cue_pair);
    content_ = std::make_unique<SettingsComponent>(*adapter_, true);
    addAndMakeVisible(*content_);
    setSize(content_->getWidth() + 2, content_->getHeight() + 34);
}

DemoSettingsPicture::~DemoSettingsPicture()
{
    content_.reset();
    adapter_.reset(); // closes the made-up device before the engine goes
    engine_.reset();
}

void DemoSettingsPicture::paint(juce::Graphics& g)
{
    // The window's frame and title bar, in the bar's colours.
    g.fillAll(theme::background);
    auto bar = getLocalBounds().reduced(1).removeFromTop(32);
    g.setColour(theme::dim(theme::green));
    g.fillRect(bar.removeFromBottom(1));
    g.setColour(theme::green);
    g.setFont(theme::font(15.0f));
    g.drawText(title_, bar.reduced(12, 0), juce::Justification::centredLeft, false);
    g.drawText("X", bar.removeFromRight(44), juce::Justification::centred, false);
    g.setColour(theme::lavender);
    g.drawRect(getLocalBounds(), 1);
}

void DemoSettingsPicture::resized()
{
    content_->setBounds(getLocalBounds().reduced(1).withTrimmedTop(32));
}

void DemoSettingsPicture::parentHierarchyChanged() { centre(); }
void DemoSettingsPicture::parentSizeChanged() { centre(); }

void DemoSettingsPicture::childBoundsChanged(juce::Component* child)
{
    // The content set its own height (issue #391): the picture follows it.
    if (child == content_.get() && content_->getHeight() + 34 != getHeight()) {
        setSize(getWidth(), content_->getHeight() + 34);
        centre();
    }
}

void DemoSettingsPicture::centre()
{
    if (auto* parent = getParentComponent()) {
        setCentrePosition(parent->getLocalBounds().getCentre());
    }
}

SettingsWindow::SettingsWindow(const juce::String& name, platform::AudioDeviceAdapter& adapter,
                               const juce::Component* beside)
    : juce::DocumentWindow(name + " SETTINGS", theme::background, juce::DocumentWindow::closeButton)
{
    setUsingNativeTitleBar(true);
    auto settings = std::make_unique<SettingsComponent>(adapter); // its content's height
    content_ = settings.get();
    auto view = std::make_unique<SettingsViewport>();
    view->setScrollBarsShown(true, false);
    view->setViewedComponent(settings.release(), true);
    view->setSize(content_->getWidth(), content_->getHeight());
    setContentOwned(view.release(), true);
    setResizable(true, false);
    window_placement::place_fitted(*this, getWidth(), getHeight(), beside);
    content_->on_height_changed = [this] { fit_height(); };
    setVisible(true);
}

void SettingsWindow::fit_height()
{
    auto* view = getContentComponent();
    if (view == nullptr) {
        return;
    }
    const int border = getHeight() - view->getHeight();
    int height = content_->getHeight() + border;
    int y = getY();
    if (const auto* display = juce::Desktop::getInstance().getDisplays().getDisplayForRect(getScreenBounds())) {
        // Inside the work area with the native frame; scrolled beyond that.
        const auto frame = window_placement::frame_of(*this);
        const auto work = display->userBounds.getSmallestIntegerContainer();
        const int top = work.getY() + frame.top;
        const int bottom = work.getBottom() - frame.bottom;
        height = std::min(height, bottom - top);
        y = std::max(top, std::min(y, bottom - height));
    }
    setBounds(getX(), y, getWidth(), height);
}

void SettingsWindow::closeButtonPressed()
{
    setVisible(false);
    if (on_close) {
        on_close();
    }
}

} // namespace pun::app
