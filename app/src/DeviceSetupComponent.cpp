#include "DeviceSetupComponent.h"

#include <pun/platform/test_tone.hpp>

#include <algorithm>
#include <cmath>

namespace pun::app {

namespace {

juce::String ms(double value)
{
    return juce::String(value, 2) + " ms";
}

juce::String percent(float load)
{
    return juce::String(100.0 * load, 1) + "%";
}

// Names of the active input channels, in the order the callback gets them.
juce::StringArray active_input_names(juce::AudioDeviceManager& manager)
{
    juce::StringArray names;
    if (auto* device = manager.getCurrentAudioDevice()) {
        const auto all = device->getInputChannelNames();
        const auto active = device->getActiveInputChannels();
        for (int i = 0; i < all.size(); ++i) {
            if (active[i]) {
                names.add(all[i]);
            }
        }
    }
    return names;
}

} // namespace

void InputMeter::set_levels(const std::array<float, EngineReadout::max_meter_channels>& levels,
                            juce::StringArray names)
{
    levels_ = levels;
    names_ = std::move(names);
    repaint();
}

void InputMeter::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colours::black);
    const int count = std::min(names_.size(), static_cast<int>(levels_.size()));
    if (count == 0) {
        g.setColour(juce::Colours::grey);
        g.drawText("No input channels open", getLocalBounds(), juce::Justification::centred);
        return;
    }
    const int row = getHeight() / count;
    for (int c = 0; c < count; ++c) {
        auto bar = juce::Rectangle<int>(0, c * row, getWidth(), row).reduced(2);
        const auto label = bar.removeFromLeft(160);
        const float level = levels_[static_cast<std::size_t>(c)];
        // dBFS scale, -60 .. 0
        const float db = level > 0.0f ? 20.0f * std::log10(level) : -100.0f;
        const float fraction = juce::jlimit(0.0f, 1.0f, (db + 60.0f) / 60.0f);
        g.setColour(juce::Colours::darkgrey);
        g.fillRect(bar);
        g.setColour(level >= 0.99f ? juce::Colours::red : juce::Colours::limegreen);
        g.fillRect(bar.withWidth(juce::roundToInt(static_cast<float>(bar.getWidth()) * fraction)));
        g.setColour(juce::Colours::white);
        g.drawText(names_[c] + "  " + (level > 0.0f ? juce::String(db, 1) + " dB" : juce::String("-inf")), label,
                   juce::Justification::centredLeft);
    }
}

DeviceSetupComponent::DeviceSetupComponent(engine::Engine& engine, platform::AudioDeviceAdapter& adapter)
    : engine_(engine),
      adapter_(adapter),
      selector_(adapter.manager(),
                0, 256,  // inputs: none to all
                1, 256,  // outputs
                false,   // MIDI inputs: issue #6
                false,   // MIDI output
                true,    // channels as stereo pairs (mono when the device has an odd one)
                false)   // advanced options always shown
{
    addAndMakeVisible(selector_);

    status_.setJustificationType(juce::Justification::topLeft);
    status_.setFont(juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), 14.0f, juce::Font::plain));
    addAndMakeVisible(status_);

    addAndMakeVisible(meter_);

    test_note_.onStateChange = [this] { play_test_note(test_note_.isDown()); };
    addAndMakeVisible(test_note_);

    window_start_ms_ = juce::Time::getMillisecondCounterHiRes();
    startTimerHz(30);
    update_status();
}

DeviceSetupComponent::~DeviceSetupComponent()
{
    stopTimer();
}

void DeviceSetupComponent::resized()
{
    auto area = getLocalBounds().reduced(8);
    test_note_.setBounds(area.removeFromBottom(32).removeFromLeft(260));
    area.removeFromBottom(8);
    meter_.setBounds(area.removeFromBottom(64));
    area.removeFromBottom(8);
    status_.setBounds(area.removeFromBottom(130));
    selector_.setBounds(area);
}

void DeviceSetupComponent::play_test_note(bool down)
{
    if (down == note_down_) {
        return;
    }
    note_down_ = down;
    const auto command = down ? engine::Command::make_note_on(platform::test_tone_note, 0.8f, 0)
                              : engine::Command::make_note_off(platform::test_tone_note, 0);
    (void)engine_.push_command(command);
}

void DeviceSetupComponent::drain_events()
{
    engine::Event e{};
    while (engine_.pop_event(e)) {
        switch (e.type) {
        case engine::EventType::input_level: {
            const auto c = e.payload.input_level.channel;
            if (c < EngineReadout::max_meter_channels) {
                const float peak = e.payload.input_level.peak;
                readout_.input_peak[c] = std::max(readout_.input_peak[c], peak);
                readout_.input_max[c] = std::max(readout_.input_max[c], peak);
            }
            ++readout_.input_events;
            break;
        }
        case engine::EventType::cpu_load: {
            const float load = e.payload.cpu_load.load;
            readout_.cpu_last = load;
            readout_.cpu_peak_window = std::max(readout_.cpu_peak_window, load);
            readout_.cpu_peak_ever = std::max(readout_.cpu_peak_ever, load);
            ++readout_.cpu_events;
            break;
        }
        case engine::EventType::voice_count:
            readout_.voices = e.payload.voice_count.active_voices;
            readout_.voices_max = std::max(readout_.voices_max, readout_.voices);
            break;
        case engine::EventType::playhead:
        case engine::EventType::transport:
            break;
        }
    }
}

void DeviceSetupComponent::timerCallback()
{
    const double now = juce::Time::getMillisecondCounterHiRes();
    adapter_.poll(now);
    drain_events();
    if (now - window_start_ms_ >= 1000.0) {
        readout_.cpu_peak_shown = readout_.cpu_peak_window;
        readout_.cpu_peak_window = 0.0f;
        window_start_ms_ = now;
    }
    meter_.set_levels(readout_.input_peak, active_input_names(adapter_.manager()));
    for (float& level : readout_.input_peak) {
        level *= 0.85f; // meter fall-back, ~25 dB per second at 30 Hz
    }
    update_status();
    if (on_tick) {
        on_tick();
    }
}

void DeviceSetupComponent::update_status()
{
    const auto s = adapter_.status();
    juce::String text;
    if (s.open) {
        text << "Driver: " << s.type_name << "    Output: " << s.output_device;
        if (s.input_device.isNotEmpty() && s.input_device != s.output_device) {
            text << "    Input: " << s.input_device;
        }
        text << "\n";
        text << "Rate: " << juce::String(s.sample_rate, 0) << " Hz    Buffer: " << s.buffer_size << " samples ("
             << ms(s.to_ms(s.buffer_size)) << ")\n";
        text << "Reported latency: input " << s.input_latency << " samples (" << ms(s.to_ms(s.input_latency))
             << "), output " << s.output_latency << " samples (" << ms(s.to_ms(s.output_latency)) << ")\n";
        text << "Channels: " << s.input_channels << " in, " << s.output_channels << " out    Xruns: "
             << (s.xruns >= 0 ? juce::String(s.xruns) : juce::String("n/a")) << "    Monitoring: off\n";
    } else {
        text << "No audio device open" << (s.type_name.isNotEmpty() ? " (" + s.type_name + ")" : juce::String())
             << ". Pick a driver type and device above.\n\n\n\n";
    }
    text << "Engine CPU: " << percent(readout_.cpu_last) << "    peak (last second): "
         << percent(readout_.cpu_peak_shown) << "    Voices: " << static_cast<int>(readout_.voices)
         << "    Dropped events: " << static_cast<juce::int64>(engine_.dropped_events()) << "\n";
    if (s.stalled) {
        text << "Problem: the device stopped calling back (unplugged?). Pick another device.\n";
    }
    if (s.problem.isNotEmpty()) {
        text << "Problem: " << s.problem << "\n";
    }
    status_.setText(text, juce::dontSendNotification);
}

} // namespace pun::app
