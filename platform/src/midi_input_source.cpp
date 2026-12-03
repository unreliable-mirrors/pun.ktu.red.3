// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/midi_input_source.hpp>

#include <pun/platform/input_manager.hpp>

#include <algorithm>
#include <cstdio>
#include <string_view>

namespace pun::platform {

DeviceManagerMidi::DeviceManagerMidi(juce::AudioDeviceManager& manager)
    : manager_(manager),
      connection_(juce::MidiDeviceListConnection::make([this] {
          if (on_change) {
              on_change();
          }
      }))
{
    manager_.addChangeListener(this);
}

DeviceManagerMidi::~DeviceManagerMidi()
{
    manager_.removeChangeListener(this);
}

juce::Array<juce::MidiDeviceInfo> DeviceManagerMidi::available()
{
    return juce::MidiInput::getAvailableDevices();
}

bool DeviceManagerMidi::is_enabled(const juce::String& identifier)
{
    return manager_.isMidiInputDeviceEnabled(identifier);
}

void DeviceManagerMidi::set_enabled(const juce::String& identifier, bool enabled)
{
    manager_.setMidiInputDeviceEnabled(identifier, enabled);
}

void DeviceManagerMidi::add_callback(juce::MidiInputCallback& callback)
{
    manager_.addMidiInputDeviceCallback({}, &callback); // every enabled input
}

void DeviceManagerMidi::remove_callback(juce::MidiInputCallback& callback)
{
    // Takes the manager's MIDI callback lock: no callback runs after this.
    manager_.removeMidiInputDeviceCallback({}, &callback);
}

void DeviceManagerMidi::changeListenerCallback(juce::ChangeBroadcaster*)
{
    if (on_change) {
        on_change();
    }
}

namespace {

engine::ControlEvent event_of(engine::ControlEventType type, const char* text, float value, double time,
                              std::uint32_t device) noexcept
{
    engine::ControlEvent e;
    e.type = type;
    e.control = engine::ControlId(std::string_view(text));
    e.value = value;
    e.time = time;
    e.device = device;
    return e;
}

} // namespace

MidiInputSource::MidiInputSource(std::unique_ptr<MidiDevices> devices, bool open_every_input)
    : devices_(std::move(devices)), open_every_input_(open_every_input)
{
}

MidiInputSource::~MidiInputSource()
{
    stop();
}

InputCapabilities MidiInputSource::capabilities() const
{
    InputCapabilities c;
    c.velocity = true;
    c.axes = true;
    c.pitch = true;
    c.aftertouch = true;
    c.hot_plug = true;
    return c;
}

void MidiInputSource::start(InputSink& sink)
{
    JUCE_ASSERT_MESSAGE_THREAD
    sink_.store(&sink, std::memory_order_release);
    devices_->on_change = [this] { reconcile(); };
    reconcile();
    devices_->add_callback(*this);
}

void MidiInputSource::stop()
{
    InputSink* sink = sink_.load(std::memory_order_acquire);
    if (sink == nullptr) {
        return;
    }
    devices_->remove_callback(*this);
    devices_->on_change = nullptr;
    for (const auto& [identifier, active] : active_) {
        sink->device_disconnected(active.key);
    }
    active_.clear();
    sink_.store(nullptr, std::memory_order_release);
}

std::uint32_t MidiInputSource::device_key(const juce::String& identifier) noexcept
{
    // FNV-1a over the UTF-8 bytes; 0 is reserved for "no device".
    std::uint32_t hash = 2166136261u;
    for (auto p = identifier.toRawUTF8(); *p != 0; ++p) {
        hash ^= static_cast<std::uint8_t>(*p);
        hash *= 16777619u;
    }
    return hash == 0 ? 1u : hash;
}

void MidiInputSource::handleIncomingMidiMessage(juce::MidiInput* source, const juce::MidiMessage& message)
{
    handle_message(source != nullptr ? source->getIdentifier() : juce::String(), message);
}

void MidiInputSource::handle_message(const juce::String& identifier, const juce::MidiMessage& m) noexcept
{
    InputSink* sink = sink_.load(std::memory_order_acquire);
    if (sink == nullptr) {
        return;
    }
    const int channel = m.getChannel(); // 1..16; 0 for non-channel messages
    if (channel < 1 || channel > 16) {
        return;
    }
    // JUCE stamps device messages on its millisecond counter (seconds); a
    // message made by hand has 0.
    const double time = m.getTimeStamp() > 0.0 ? m.getTimeStamp() : input_clock_seconds();
    const std::uint32_t device = device_key(identifier);
    char id[engine::ControlId::max_length + 1];
    using Type = engine::ControlEventType;

    if (m.isNoteOn(false)) { // velocity > 0
        std::snprintf(id, sizeof id, "midi:ch%d:note:%d", channel, m.getNoteNumber());
        (void)sink->post_from_device_thread(event_of(Type::press, id, m.getFloatVelocity(), time, device));
    } else if (m.isNoteOff(true)) { // note off, or note on with velocity 0
        std::snprintf(id, sizeof id, "midi:ch%d:note:%d", channel, m.getNoteNumber());
        (void)sink->post_from_device_thread(event_of(Type::release, id, 0.0f, time, device));
    } else if (m.isController()) {
        std::snprintf(id, sizeof id, "midi:ch%d:cc:%d", channel, m.getControllerNumber());
        const float value = static_cast<float>(m.getControllerValue()) / 127.0f;
        (void)sink->post_from_device_thread(event_of(Type::axis, id, value, time, device));
    } else if (m.isPitchWheel()) {
        std::snprintf(id, sizeof id, "midi:ch%d:pitch", channel);
        const int raw = m.getPitchWheelValue() - 8192; // -8192..8191
        const float value = std::clamp(static_cast<float>(raw) / (raw < 0 ? 8192.0f : 8191.0f), -1.0f, 1.0f);
        (void)sink->post_from_device_thread(event_of(Type::pitch, id, value, time, device));
    } else if (m.isChannelPressure()) {
        std::snprintf(id, sizeof id, "midi:ch%d:pressure", channel);
        const float value = static_cast<float>(m.getChannelPressureValue()) / 127.0f;
        (void)sink->post_from_device_thread(event_of(Type::aftertouch, id, value, time, device));
    } else if (m.isAftertouch()) {
        std::snprintf(id, sizeof id, "midi:ch%d:note:%d", channel, m.getNoteNumber());
        const float value = static_cast<float>(m.getAfterTouchValue()) / 127.0f;
        (void)sink->post_from_device_thread(event_of(Type::aftertouch, id, value, time, device));
    }
}

void MidiInputSource::reconcile()
{
    JUCE_ASSERT_MESSAGE_THREAD
    InputSink* sink = sink_.load(std::memory_order_acquire);
    if (sink == nullptr || reconciling_) {
        return;
    }
    reconciling_ = true;
    const auto available = devices_->available();
    const auto present = [&](const juce::String& identifier) {
        return std::any_of(available.begin(), available.end(),
                           [&](const juce::MidiDeviceInfo& d) { return d.identifier == identifier; });
    };

    // Issue #274 (Android): an input seen for the first time is opened.
    if (open_every_input_) {
        for (const auto& info : available) {
            if (seen_.insert(info.identifier).second && !devices_->is_enabled(info.identifier)) {
                devices_->set_enabled(info.identifier, true);
            }
        }
    }

    // Inputs that were open when unplugged: open them again now they're back,
    // under the same identifier or (Android numbers a replugged device anew)
    // as a closed device of the same name that isn't open.
    for (auto it = returning_.begin(); it != returning_.end();) {
        juce::String back;
        if (present(*it)) {
            back = *it;
        } else if (const auto name = returning_names_.find(*it); name != returning_names_.end()) {
            for (const auto& info : available) {
                if (info.name == name->second && active_.find(info.identifier) == active_.end()
                    && returning_.count(info.identifier) == 0) {
                    back = info.identifier;
                    break;
                }
            }
        }
        if (back.isNotEmpty()) {
            if (!devices_->is_enabled(back)) {
                devices_->set_enabled(back, true);
            }
            returning_names_.erase(*it);
            it = returning_.erase(it);
        } else {
            ++it;
        }
    }

    // Gone or disabled: release its notes. JUCE keeps an unplugged input
    // "enabled" (and dead); close it so it can be opened again on return.
    for (auto it = active_.begin(); it != active_.end();) {
        const juce::String& identifier = it->first;
        const bool here = present(identifier);
        const bool enabled = devices_->is_enabled(identifier);
        if (here && enabled) {
            ++it;
            continue;
        }
        if (!here && enabled) {
            devices_->set_enabled(identifier, false); // after this, no more messages from it
            returning_.insert(identifier);
            returning_names_[identifier] = it->second.name;
        }
        sink->device_disconnected(it->second.key);
        it = active_.erase(it);
    }

    for (const auto& info : available) {
        if (devices_->is_enabled(info.identifier) && active_.find(info.identifier) == active_.end()) {
            const Active active{info.name, device_key(info.identifier)};
            active_.emplace(info.identifier, active);
            returning_.erase(info.identifier);
            returning_names_.erase(info.identifier);
            sink->device_connected(active.key, info.name);
        }
    }
    reconciling_ = false;
}

} // namespace pun::platform
