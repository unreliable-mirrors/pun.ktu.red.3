// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The MIDI input source (issue #6, ADR 0005, 0020) with injected messages
// and fake devices: note on/off, velocity-0 note on, CCs, pitch bend and
// pressure as control events; hot-plug (new devices, unplug releases held
// notes, reopening on return, disabling in the window). Platform test.

#include "support/fake_midi_devices.hpp"

#include <pun/engine/input_mapping.hpp>
#include <pun/platform/input_manager.hpp>
#include <pun/platform/midi_input_source.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <juce_events/juce_events.h>

#include <memory>
#include <string>
#include <vector>

using pun::engine::Command;
using pun::engine::CommandType;
using pun::engine::ControlEvent;
using pun::engine::ControlEventType;
using pun::platform::InputManager;
using pun::platform::MidiInputSource;
using pun::test::FakeMidiState;

namespace {

// Captures what the source emits, without a mapping in between.
class CaptureSink final : public pun::platform::InputSink {
public:
    void post(ControlEvent event) override { events.push_back(event); }
    bool post_from_device_thread(ControlEvent event) noexcept override
    {
        events.push_back(event); // single-threaded test
        return true;
    }
    void device_connected(std::uint32_t device, const juce::String& name) override
    {
        connected.push_back({device, name});
    }
    void device_disconnected(std::uint32_t device) override { disconnected.push_back(device); }
    void release_all() override {}

    std::vector<ControlEvent> events;
    std::vector<std::pair<std::uint32_t, juce::String>> connected;
    std::vector<std::uint32_t> disconnected;
};

std::string id_of(const ControlEvent& e)
{
    return std::string(e.control.view());
}

// A MIDI source in an input manager, recording the commands.
struct Rig {
    std::shared_ptr<FakeMidiState> state = std::make_shared<FakeMidiState>();
    std::vector<Command> commands;
    InputManager manager{[this](const Command& c) {
        commands.push_back(c);
        return true;
    }};
    MidiInputSource* midi = nullptr;

    Rig()
    {
        state->available.add(juce::MidiDeviceInfo("Keys", "keys-id"));
        state->enabled.insert("keys-id");
        manager.register_factory("midi", [s = state] {
            return std::make_unique<MidiInputSource>(std::make_unique<pun::test::FakeMidiDevices>(s));
        });
        midi = dynamic_cast<MidiInputSource*>(manager.add_source("midi"));
        REQUIRE(midi != nullptr);
    }

    void send(const juce::String& device, const juce::MidiMessage& m)
    {
        midi->handle_message(device, m);
        manager.process_pending();
    }
};

} // namespace

TEST_CASE("MIDI messages become control events with ids that keep channel and number", "[input][midi]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    auto state = std::make_shared<FakeMidiState>();
    state->available.add(juce::MidiDeviceInfo("Keys", "keys-id"));
    state->enabled.insert("keys-id");
    CaptureSink sink; // outlives the source, which reports its devices gone when destroyed
    MidiInputSource source(std::make_unique<pun::test::FakeMidiDevices>(state));
    source.start(sink);
    REQUIRE(state->callback != nullptr);
    REQUIRE(sink.connected.size() == 1);
    CHECK(sink.connected[0].second == "Keys");
    const auto key = MidiInputSource::device_key("keys-id");
    CHECK(sink.connected[0].first == key);
    CHECK(key != 0);
    CHECK(MidiInputSource::device_key("other-id") != key);

    source.handle_message("keys-id", juce::MidiMessage::noteOn(1, 60, static_cast<juce::uint8>(100)));
    source.handle_message("keys-id", juce::MidiMessage::noteOff(1, 60));
    source.handle_message("keys-id", juce::MidiMessage::noteOn(16, 61, static_cast<juce::uint8>(0))); // vel 0
    source.handle_message("keys-id", juce::MidiMessage::controllerEvent(2, 7, 127));
    source.handle_message("keys-id", juce::MidiMessage::pitchWheel(3, 0));
    source.handle_message("keys-id", juce::MidiMessage::pitchWheel(3, 8192));
    source.handle_message("keys-id", juce::MidiMessage::pitchWheel(3, 16383));
    source.handle_message("keys-id", juce::MidiMessage::channelPressureChange(4, 64));
    source.handle_message("keys-id", juce::MidiMessage::aftertouchChange(5, 70, 32));
    source.handle_message("keys-id", juce::MidiMessage::programChange(1, 3));    // ignored
    source.handle_message("keys-id", juce::MidiMessage::midiClock());            // ignored
    source.handle_message("keys-id", juce::MidiMessage::createSysExMessage("\x01\x02", 2)); // ignored

    REQUIRE(sink.events.size() == 9);
    const auto& e = sink.events;
    CHECK(e[0].type == ControlEventType::press);
    CHECK(id_of(e[0]) == "midi:ch1:note:60");
    CHECK(e[0].value == Catch::Approx(100.0f / 127.0f));
    CHECK(e[0].device == key);
    CHECK(e[0].time > 0.0); // stamped when the message had no timestamp
    CHECK(e[1].type == ControlEventType::release);
    CHECK(id_of(e[1]) == "midi:ch1:note:60");
    CHECK(e[2].type == ControlEventType::release); // velocity-0 note on
    CHECK(id_of(e[2]) == "midi:ch16:note:61");
    CHECK(e[3].type == ControlEventType::axis);
    CHECK(id_of(e[3]) == "midi:ch2:cc:7");
    CHECK(e[3].value == 1.0f);
    CHECK(e[4].type == ControlEventType::pitch);
    CHECK(id_of(e[4]) == "midi:ch3:pitch");
    CHECK(e[4].value == -1.0f);
    CHECK(e[5].value == 0.0f);
    CHECK(e[6].value == 1.0f);
    CHECK(e[7].type == ControlEventType::aftertouch);
    CHECK(id_of(e[7]) == "midi:ch4:pressure");
    CHECK(e[7].value == Catch::Approx(64.0f / 127.0f));
    CHECK(e[8].type == ControlEventType::aftertouch);
    CHECK(id_of(e[8]) == "midi:ch5:note:70");

    SECTION("a JUCE timestamp is kept")
    {
        auto m = juce::MidiMessage::noteOn(1, 62, static_cast<juce::uint8>(90));
        m.setTimeStamp(1234.5);
        source.handle_message("keys-id", m);
        CHECK(sink.events.back().time == 1234.5);
    }
    SECTION("after stop nothing is posted and devices are reported gone")
    {
        source.stop();
        CHECK(state->callback == nullptr);
        CHECK(sink.disconnected == std::vector<std::uint32_t>{key});
        source.handle_message("keys-id", juce::MidiMessage::noteOn(1, 60, static_cast<juce::uint8>(100)));
        CHECK(sink.events.size() == 9);
    }
}

TEST_CASE("MIDI notes and CCs reach the engine commands through the default mapping", "[input][midi]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Rig rig;
    rig.send("keys-id", juce::MidiMessage::noteOn(1, 64, static_cast<juce::uint8>(127)));
    rig.send("keys-id", juce::MidiMessage::controllerEvent(1, 80, 64));
    rig.send("keys-id", juce::MidiMessage::pitchWheel(1, 12288));
    rig.send("keys-id", juce::MidiMessage::noteOn(1, 64, static_cast<juce::uint8>(0)));
    REQUIRE(rig.commands.size() == 4);
    CHECK(rig.commands[0].type == CommandType::note_on);
    CHECK(rig.commands[0].payload.note_on.note == 64);
    CHECK(rig.commands[0].payload.note_on.velocity == 1.0f);
    CHECK(rig.commands[1].type == CommandType::set_parameter);
    CHECK(rig.commands[1].payload.set_parameter.parameter == pun::engine::midi_cc_parameter_base + 80);
    CHECK(rig.commands[2].payload.set_parameter.parameter == pun::engine::midi_pitch_parameter);
    CHECK(rig.commands[2].payload.set_parameter.value == Catch::Approx(4096.0f / 8191.0f));
    CHECK(rig.commands[3].type == CommandType::note_off); // velocity 0 = note off
    CHECK(rig.commands[3].payload.note_off.note == 64);
}

TEST_CASE("MIDI hot-plug: new devices, unplug releases held notes, replug reopens", "[input][midi]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Rig rig;
    REQUIRE(rig.manager.devices().size() == 1);

    // A device plugged in while running shows up; once enabled (in the
    // device window) it plays, no restart.
    rig.state->plug("pads-id", "Pads", false);
    CHECK(rig.manager.devices().size() == 1);
    rig.state->set_enabled_by_player("pads-id", true);
    REQUIRE(rig.manager.devices().size() == 2);
    rig.send("pads-id", juce::MidiMessage::noteOn(10, 36, static_cast<juce::uint8>(100)));
    rig.send("keys-id", juce::MidiMessage::noteOn(1, 60, static_cast<juce::uint8>(100)));
    rig.send("keys-id", juce::MidiMessage::noteOn(1, 64, static_cast<juce::uint8>(100)));
    REQUIRE(rig.commands.size() == 3);
    rig.commands.clear();

    // Unplugging the keys while holding notes releases exactly its notes,
    // closes the dead input and waits for it to come back.
    rig.state->unplug("keys-id");
    REQUIRE(rig.commands.size() == 2);
    CHECK(rig.commands[0].type == CommandType::note_off);
    CHECK(rig.commands[0].payload.note_off.note == 60);
    CHECK(rig.commands[1].payload.note_off.note == 64);
    CHECK(rig.manager.mapper().held_count() == 1); // the pad's note
    CHECK(rig.state->enabled.count("keys-id") == 0);
    CHECK(rig.midi->waiting_for_return().count("keys-id") == 1);
    REQUIRE(rig.manager.devices().size() == 1);
    CHECK(rig.manager.devices()[0].name == "Pads");

    // Plugged back in: opened again and playing.
    rig.commands.clear();
    rig.state->plug("keys-id", "Keys", false);
    CHECK(rig.state->enabled.count("keys-id") == 1);
    CHECK(rig.midi->waiting_for_return().empty());
    CHECK(rig.manager.devices().size() == 2);
    rig.send("keys-id", juce::MidiMessage::noteOn(1, 67, static_cast<juce::uint8>(100)));
    REQUIRE(rig.commands.size() == 1);
    CHECK(rig.commands[0].payload.note_on.note == 67);

    SECTION("disabling a device in the window releases its notes and does not reopen it")
    {
        rig.commands.clear();
        rig.state->set_enabled_by_player("pads-id", false);
        REQUIRE(rig.commands.size() == 1);
        CHECK(rig.commands[0].payload.note_off.note == 36);
        CHECK(rig.midi->waiting_for_return().count("pads-id") == 0);
        CHECK(rig.manager.devices().size() == 1);
    }
    SECTION("messages queued from a device before its unplug are mapped before the release")
    {
        rig.commands.clear();
        rig.midi->handle_message("keys-id", juce::MidiMessage::noteOn(1, 69, static_cast<juce::uint8>(100)));
        rig.state->unplug("keys-id"); // no process_pending in between
        REQUIRE(rig.commands.size() == 3);
        CHECK(rig.commands[0].type == CommandType::note_on);
        CHECK(rig.commands[0].payload.note_on.note == 69);
        CHECK(rig.manager.mapper().held_count() == 1);
    }
}

TEST_CASE("MIDI replug under a new identifier (Android) reopens the input by its name", "[input][midi]")
{
    // Issue #274: Android numbers a device anew each time it is plugged in.
    juce::ScopedJuceInitialiser_GUI juce_init;
    auto state = std::make_shared<FakeMidiState>();
    state->available.add(juce::MidiDeviceInfo("Keys", "128"));
    state->enabled.insert("128");
    CaptureSink sink;
    MidiInputSource source(std::make_unique<pun::test::FakeMidiDevices>(state));
    source.start(sink);
    REQUIRE(sink.connected.size() == 1);

    state->unplug("128");
    CHECK(source.waiting_for_return().count("128") == 1);
    CHECK(sink.disconnected.size() == 1);

    // Another device of another name doesn't take its place.
    state->plug("256", "Pads", false);
    CHECK(state->enabled.count("256") == 0);
    CHECK(source.waiting_for_return().count("128") == 1);

    // The keys come back as 384: opened, connected under the new identifier.
    state->plug("384", "Keys", false);
    CHECK(state->enabled.count("384") == 1);
    CHECK(source.waiting_for_return().empty());
    REQUIRE(sink.connected.size() == 2);
    CHECK(sink.connected[1].first == MidiInputSource::device_key("384"));
    CHECK(sink.connected[1].second == "Keys");
    source.stop();
}

TEST_CASE("MIDI with every input opened (Android) opens each input once, when first seen", "[input][midi]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    auto state = std::make_shared<FakeMidiState>();
    state->available.add(juce::MidiDeviceInfo("Keys", "128")); // there at start, not enabled
    CaptureSink sink;
    MidiInputSource source(std::make_unique<pun::test::FakeMidiDevices>(state), true);
    source.start(sink);
    CHECK(state->enabled.count("128") == 1);
    REQUIRE(sink.connected.size() == 1);

    state->plug("256", "Pads", false); // plugged in while running
    CHECK(state->enabled.count("256") == 1);
    CHECK(sink.connected.size() == 2);

    // Closed by the player in the device window: stays closed.
    state->set_enabled_by_player("256", false);
    CHECK(state->enabled.count("256") == 0);
    state->notify();
    CHECK(state->enabled.count("256") == 0);
    source.stop();
}

TEST_CASE("MIDI without opening every input leaves a new input closed", "[input][midi]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    auto state = std::make_shared<FakeMidiState>();
    state->available.add(juce::MidiDeviceInfo("Keys", "keys-id"));
    CaptureSink sink;
    MidiInputSource source(std::make_unique<pun::test::FakeMidiDevices>(state));
    source.start(sink);
    CHECK(state->enabled.empty());
    CHECK(sink.connected.empty());
    source.stop();
}
