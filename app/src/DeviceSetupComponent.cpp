#include "DeviceSetupComponent.h"

#include <pun/engine/input_mapping.hpp>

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

juce::String note_name(int note)
{
    static const char* const names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    if (note < 0 || note > 127) {
        return "-";
    }
    return juce::String(names[note % 12]) + juce::String(note / 12 - 1);
}

juce::String describe(const engine::ControlEvent& e)
{
    juce::String text(e.control.view().data(), e.control.view().size());
    switch (e.type) {
    case engine::ControlEventType::press: text << " press " << juce::String(e.value, 2); break;
    case engine::ControlEventType::release: text << " release"; break;
    case engine::ControlEventType::axis: text << " axis " << juce::String(e.value, 2); break;
    case engine::ControlEventType::pitch: text << " pitch " << juce::String(e.value, 2); break;
    case engine::ControlEventType::aftertouch: text << " aftertouch " << juce::String(e.value, 2); break;
    }
    return text;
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

DeviceSetupComponent::DeviceSetupComponent(engine::Engine& engine, platform::AudioDeviceAdapter& adapter,
                                           platform::InputManager& inputs)
    : engine_(engine),
      adapter_(adapter),
      inputs_(inputs),
      selector_(adapter.manager(),
                0, 256,  // inputs: none to all
                1, 256,  // outputs
                true,    // MIDI inputs (issue #6; saved with the device settings)
                false,   // MIDI output
                true,    // channels as stereo pairs (mono when the device has an odd one)
                false)   // advanced options always shown
{
    addAndMakeVisible(selector_);

    const auto mono = juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), 14.0f, juce::Font::plain);
    status_.setJustificationType(juce::Justification::topLeft);
    status_.setFont(mono);
    addAndMakeVisible(status_);

    addAndMakeVisible(meter_);

    play_.setJustificationType(juce::Justification::topLeft);
    play_.setFont(mono);
    addAndMakeVisible(play_);

    // Clicking the window's background takes keyboard focus back from the
    // selector's lists, so the arrow keys shift the octave again.
    setWantsKeyboardFocus(true);

    window_start_ms_ = juce::Time::getMillisecondCounterHiRes();
    startTimerHz(30);
    update_status();
}

DeviceSetupComponent::~DeviceSetupComponent()
{
    stopTimer();
}

void DeviceSetupComponent::paint(juce::Graphics&)
{
    if (!painted_) {
        painted_ = true;
        if (on_first_paint) {
            on_first_paint();
        }
    }
}

void DeviceSetupComponent::resized()
{
    auto area = getLocalBounds().reduced(8);
    play_.setBounds(area.removeFromBottom(80));
    area.removeFromBottom(8);
    meter_.setBounds(area.removeFromBottom(64));
    area.removeFromBottom(8);
    status_.setBounds(area.removeFromBottom(130));
    selector_.setBounds(area);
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
    } else if (s.opening) {
        // The device opens after the window is shown (issue #8). A driver
        // whose hardware is absent can hold the window for its own attempt.
        text << juce::String(juce::CharPointer_UTF8("Opening audio device\xe2\x80\xa6"));
        if (s.trying.isNotEmpty()) {
            text << " trying " << s.trying;
        }
        text << "\n\n\n\n";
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
    update_play_text();
}

void DeviceSetupComponent::update_play_text()
{
    const auto& mapper = inputs_.mapper();
    const int low = engine::default_keyboard_base_note + 12 * mapper.octave();
    juce::String text;
    text << "Play (mapping \"" << juce::String(mapper.mapping().name) << "\"): keys A W S E D F T G Y H U J = "
         << note_name(low) << ".." << note_name(low + 11) << ", Up/Down = octave (" << (mapper.octave() >= 0 ? "+" : "")
         << mapper.octave() << ")\n";
    juce::StringArray midi;
    for (const auto& d : inputs_.devices()) {
        midi.add(d.name);
    }
    text << "MIDI inputs on: " << (midi.isEmpty() ? juce::String("none (tick them above)") : midi.joinIntoString(", "))
         << "\n";
    text << "Held notes: " << static_cast<int>(mapper.held_count());
    if (const auto e = inputs_.last_event()) {
        text << "    Last: " << describe(*e) << " (" << inputs_.source_name(e->source) << ")";
    }
    text << "\n";
    for (auto* source : inputs_.sources()) {
        const auto l = inputs_.latency(*source);
        if (l.count > 0) {
            text << source->name() << " event->command: " << juce::String(l.mean_ms(), 3) << " ms mean, "
                 << juce::String(l.max_ms, 3) << " ms max    ";
        }
    }
    const auto stats = inputs_.stats();
    if (stats.dropped_commands + stats.dropped_events > 0) {
        text << "Dropped input: " << static_cast<juce::int64>(stats.dropped_events) << " events, "
             << static_cast<juce::int64>(stats.dropped_commands) << " commands";
    }
    play_.setText(text, juce::dontSendNotification);
}

} // namespace pun::app
