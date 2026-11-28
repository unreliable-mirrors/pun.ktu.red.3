// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Opening the audio device at startup (issue #8): the saved device first and
// alone when it works, the fallback order, devices that failed not retried
// in the session (by the adapter or by JUCE's fallback on device loss), and
// open_async: it returns at once, makes one attempt per message-loop turn
// and shows what it is trying. Fake driver types stand in for ASIO drivers
// whose hardware is absent (slow to fail). Platform test: links JUCE.

#include "support/fake_audio_device.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/platform/audio_device_adapter.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_events/juce_events.h>

#include <chrono>
#include <map>
#include <memory>
#include <vector>

using pun::engine::Engine;
using pun::platform::AudioDeviceAdapter;
using pun::platform::OpenAttempt;
using pun::test::FakeDeviceType;

namespace {

const juce::String asio = pun::platform::asio_type_name;
const juce::String exclusive = pun::platform::wasapi_exclusive_type_name;
const juce::String shared = pun::platform::wasapi_shared_type_name;

struct TypeSpec {
    juce::String name;
    juce::StringArray devices;
    bool whole_devices = false;
    juce::StringArray failing;
    int slow_ms = 0; // every device of this type takes this long to open or fail
};

// Driver types like the development machine's: two ASIO drivers installed
// with no hardware (slow to fail), WASAPI working.
std::vector<TypeSpec> absent_asio(int slow_ms = 0)
{
    return {
        {asio, {"Ableton Push", "US-122 MKII / US-144 MKII"}, true, {"Ableton Push", "US-122 MKII / US-144 MKII"},
         slow_ms},
        {exclusive, {"Speakers", "USB Interface"}, false, {}, 0},
        {shared, {"Speakers", "USB Interface"}, false, {}, 0},
    };
}

struct FakeDrivers {
    std::vector<TypeSpec> specs;
    std::map<juce::String, FakeDeviceType*> types; // owned by the device manager

    AudioDeviceAdapter::Options options(int step_delay_ms = 1)
    {
        AudioDeviceAdapter::Options o;
        o.step_delay_ms = step_delay_ms;
        o.device_types = [this](juce::OwnedArray<juce::AudioIODeviceType>& list) {
            for (const auto& spec : specs) {
                auto* type = new FakeDeviceType(spec.name, spec.devices, spec.whole_devices);
                for (const auto& name : spec.failing) {
                    type->fail_to_open(name);
                }
                if (spec.slow_ms > 0) {
                    for (const auto& name : spec.devices) {
                        type->slow_to_open(name, spec.slow_ms);
                    }
                }
                types[spec.name] = type;
                list.add(type);
            }
        };
        o.cue_device_types = {}; // issue #103: no real DirectSound in tests
        return o;
    }
    [[nodiscard]] FakeDeviceType& type(const juce::String& name) { return *types.at(name); }
};

std::unique_ptr<juce::XmlElement> saved_setup(const juce::String& type, const juce::String& device)
{
    auto xml = std::make_unique<juce::XmlElement>("DEVICESETUP");
    xml->setAttribute("deviceType", type);
    xml->setAttribute("audioOutputDeviceName", device);
    xml->setAttribute("audioInputDeviceName", device);
    return xml;
}

juce::StringArray tried(const std::vector<OpenAttempt>& attempts)
{
    juce::StringArray result;
    for (const auto& a : attempts) {
        result.add(a.type + ": " + a.output + (a.opened ? " (opened)" : " (failed)"));
    }
    return result;
}

} // namespace

TEST_CASE("without saved settings each device is tried once, in preference order", "[platform][device][startup]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    FakeDrivers drivers;
    drivers.specs = absent_asio();
    AudioDeviceAdapter adapter(engine, drivers.options());

    REQUIRE(adapter.open() == "");
    CHECK(tried(adapter.attempts())
          == juce::StringArray{"ASIO: Ableton Push (failed)", "ASIO: US-122 MKII / US-144 MKII (failed)",
                               exclusive + ": Speakers (opened)"});
    // Each absent driver was asked for once (JUCE's own default open is not
    // followed by a second try of the same device).
    CHECK(drivers.type(asio).creations("Ableton Push") == 1);
    CHECK(drivers.type(asio).creations("US-122 MKII / US-144 MKII") == 1);
    CHECK(drivers.type(shared).creations() == 0);
    CHECK(adapter.failed_this_session(asio, "Ableton Push"));
    CHECK(adapter.failed_this_session(asio, "US-122 MKII / US-144 MKII"));
    CHECK_FALSE(adapter.failed_this_session(exclusive, "Speakers"));
    CHECK(adapter.state() == nullptr); // the automatic choice is not saved
}

TEST_CASE("a saved device that works opens first and nothing else is probed", "[platform][device][startup]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    FakeDrivers drivers;
    drivers.specs = absent_asio(200);
    AudioDeviceAdapter adapter(engine, drivers.options());
    const auto saved = saved_setup(shared, "USB Interface");

    REQUIRE(adapter.open(saved.get()) == "");
    CHECK(tried(adapter.attempts()) == juce::StringArray{shared + ": USB Interface (opened)"});
    CHECK(adapter.attempts()[0].saved);
    CHECK(drivers.type(asio).creations() == 0);
    CHECK(drivers.type(exclusive).creations() == 0);
    CHECK(drivers.type(shared).creations() == 1);
    CHECK(adapter.status().output_device == "USB Interface");
    REQUIRE(adapter.state() != nullptr);
    CHECK(adapter.state()->getStringAttribute("audioOutputDeviceName") == "USB Interface");
}

TEST_CASE("a saved device that fails: its driver's default, then the preference order; the saved setup stays "
          "the player's choice",
          "[platform][device][startup]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    FakeDrivers drivers;
    drivers.specs = absent_asio();
    AudioDeviceAdapter adapter(engine, drivers.options());
    const auto saved = saved_setup(asio, "US-122 MKII / US-144 MKII");

    REQUIRE(adapter.open(saved.get()) == "");
    CHECK(tried(adapter.attempts())
          == juce::StringArray{"ASIO: US-122 MKII / US-144 MKII (failed)", "ASIO: Ableton Push (failed)",
                               exclusive + ": Speakers (opened)"});
    CHECK(drivers.type(asio).creations("US-122 MKII / US-144 MKII") == 1);
    CHECK(drivers.type(asio).creations("Ableton Push") == 1);

    // Unplugged at this start: next start tries the interface first again.
    auto state = adapter.state();
    REQUIRE(state != nullptr);
    CHECK(state->isEquivalentTo(saved.get(), false));

    SECTION("until the player picks something else")
    {
        auto setup = adapter.manager().getAudioDeviceSetup();
        setup.outputDeviceName = setup.inputDeviceName = "USB Interface";
        REQUIRE(adapter.manager().setAudioDeviceSetup(setup, true) == "");
        auto picked = adapter.state();
        REQUIRE(picked != nullptr);
        CHECK(picked->getStringAttribute("deviceType") == exclusive);
        CHECK(picked->getStringAttribute("audioOutputDeviceName") == "USB Interface");
    }
    SECTION("a saved WASAPI device that is gone falls back to that driver's default device")
    {
        Engine other;
        FakeDrivers more;
        more.specs = absent_asio();
        more.specs[2].devices = {"Speakers"};
        AudioDeviceAdapter fallback(other, more.options());
        const auto gone = saved_setup(shared, "USB Interface");
        REQUIRE(fallback.open(gone.get()) == "");
        CHECK(fallback.status().type_name == shared);
        CHECK(fallback.status().output_device == "Speakers");
        CHECK(more.type(asio).creations() == 0);
    }
}

TEST_CASE("devices that failed are not retried in the session; the player can still pick them",
          "[platform][device][startup]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    FakeDrivers drivers;
    drivers.specs = absent_asio();
    AudioDeviceAdapter adapter(engine, drivers.options());
    const auto saved = saved_setup(asio, "US-122 MKII / US-144 MKII");
    REQUIRE(adapter.open(saved.get()) == "");
    REQUIRE(adapter.status().type_name == exclusive);
    auto& asio_type = drivers.type(asio);
    REQUIRE(asio_type.creations() == 2);

    SECTION("opening again goes straight to the device that works")
    {
        adapter.close();
        const auto before = adapter.attempts().size();
        REQUIRE(adapter.open(saved.get()) == "");
        CHECK(adapter.attempts().size() == before + 1);
        CHECK(adapter.attempts().back().type == exclusive);
        CHECK(asio_type.creations() == 2);
    }
    SECTION("JUCE's fallback when the device in use disappears does not retry them")
    {
        // JUCE reopens the player's saved choice (ASIO) when the open device
        // leaves its list; the failed ASIO devices are refused at once.
        drivers.type(exclusive).remove_device("Speakers");
        adapter.manager().dispatchPendingMessages();
        CHECK(asio_type.creations() == 2);
        CHECK(adapter.status().problem.contains("Device lost: Speakers"));
    }
    SECTION("the player picks the interface after plugging it in")
    {
        asio_type.open_again("US-122 MKII / US-144 MKII");
        adapter.close(); // (switching types with a device open waits 1.5 s in JUCE)
        adapter.manager().setCurrentAudioDeviceType(asio, true); // the selector: default device (absent)
        CHECK(asio_type.creations("Ableton Push") > 1);          // the player's pick reaches the driver
        auto setup = adapter.manager().getAudioDeviceSetup();
        setup.outputDeviceName = setup.inputDeviceName = "US-122 MKII / US-144 MKII";
        REQUIRE(adapter.manager().setAudioDeviceSetup(setup, true) == "");
        adapter.manager().dispatchPendingMessages();
        CHECK(adapter.status().output_device == "US-122 MKII / US-144 MKII");
        CHECK_FALSE(adapter.failed_this_session(asio, "US-122 MKII / US-144 MKII"));
        CHECK(adapter.failed_this_session(asio, "Ableton Push"));
    }
}

TEST_CASE("open_async returns at once and lets the message loop run between attempts",
          "[platform][device][startup]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    FakeDrivers drivers;
    drivers.specs = absent_asio(150); // each absent ASIO driver blocks 150 ms
    AudioDeviceAdapter adapter(engine, drivers.options(5));

    juce::StringArray shown; // what the window would show while opening
    adapter.on_change = [&] {
        const auto s = adapter.status();
        if (s.opening && s.trying.isNotEmpty() && !shown.contains(s.trying)) {
            shown.add(s.trying);
        }
    };
    int turns = 0;        // messages posted during an attempt and run before the next one
    bool interleaved = true;
    std::size_t attempts_seen = 0;
    adapter.on_attempt = [&](const OpenAttempt&) {
        if (turns != static_cast<int>(attempts_seen)) {
            interleaved = false;
        }
        ++attempts_seen;
        juce::MessageManager::callAsync([&turns] { ++turns; });
    };
    int finished = 0;
    juce::String finish_error = "not called";
    adapter.on_open_finished = [&](const juce::String& error) {
        ++finished;
        finish_error = error;
    };

    const auto start = std::chrono::steady_clock::now();
    adapter.open_async();
    const auto returned = std::chrono::steady_clock::now() - start;
    CHECK(returned < std::chrono::milliseconds(100)); // no driver touched yet
    CHECK(adapter.opening());
    CHECK(adapter.status().opening);
    CHECK_FALSE(adapter.status().open);
    CHECK(drivers.type(asio).creations() == 0);

    REQUIRE(pun::test::pump_messages_until([&] { return !adapter.opening(); }, std::chrono::seconds(10)));
    CHECK(finished == 1);
    CHECK(finish_error == "");
    CHECK(adapter.status().open);
    CHECK_FALSE(adapter.status().opening);
    CHECK(adapter.status().type_name == exclusive);
    CHECK(tried(adapter.attempts())
          == juce::StringArray{"ASIO: Ableton Push (failed)", "ASIO: US-122 MKII / US-144 MKII (failed)",
                               exclusive + ": Speakers (opened)"});
    CHECK(interleaved);
    CHECK(turns == 3);
    CHECK(shown
          == juce::StringArray{"ASIO: Ableton Push", "ASIO: US-122 MKII / US-144 MKII", exclusive + ": Speakers"});
    for (const auto& a : adapter.attempts()) {
        if (a.type == asio) {
            CHECK(a.ms >= 140.0); // timed per attempt
        }
    }
    CHECK(engine.is_prepared());
}

TEST_CASE("a device the player picks while opening ends the automatic choice", "[platform][device][startup]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    FakeDrivers drivers;
    drivers.specs = absent_asio(50);
    AudioDeviceAdapter adapter(engine, drivers.options(5));
    int finished = 0;
    adapter.on_open_finished = [&](const juce::String&) { ++finished; };

    adapter.open_async();
    adapter.manager().setCurrentAudioDeviceType(shared, true); // the player, through the selector
    REQUIRE(adapter.status().open);
    REQUIRE(pun::test::pump_messages_until([&] { return !adapter.opening(); }, std::chrono::seconds(5)));
    CHECK(finished == 1);
    CHECK(adapter.attempts().empty());
    CHECK(drivers.type(asio).creations() == 0);
    CHECK(adapter.status().type_name == shared);
    CHECK(adapter.state() != nullptr); // the player's pick is saved
}

TEST_CASE("open_async with nothing that opens ends with an error", "[platform][device][startup]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    FakeDrivers drivers;
    drivers.specs = {{shared, {"Speakers"}, false, {"Speakers"}, 0}};
    AudioDeviceAdapter adapter(engine, drivers.options(1));
    juce::String finish_error;
    adapter.on_open_finished = [&](const juce::String& error) { finish_error = error; };
    adapter.open_async();
    REQUIRE(pun::test::pump_messages_until([&] { return !adapter.opening(); }, std::chrono::seconds(5)));
    CHECK(finish_error.isNotEmpty());
    CHECK_FALSE(adapter.status().open);
    CHECK(adapter.attempts().size() == 1);
}
