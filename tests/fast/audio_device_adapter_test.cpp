// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The audio device adapter against a fake driver (issue #5): driver
// preference, engine prepare on start and on changes, the callback path
// (outputs, inputs, CPU load), no added latency, device loss, stalls,
// driver errors and settings round-trips. Platform test: links JUCE.

#include "support/fake_audio_device.hpp"
#include "support/realtime_stress.hpp"

#include <pun/engine/engine.hpp>
#include <pun/platform/audio_device_adapter.hpp>
#include <pun/platform/settings_file.hpp>
#include <pun/platform/test_tone.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_events/juce_events.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::platform::AudioDeviceAdapter;
using pun::test::FakeAudioDevice;
using pun::test::FakeDeviceType;

namespace {

struct TypeSpec {
    juce::String name;
    juce::StringArray devices;
    bool whole_devices = false;
    juce::StringArray failing;
    pun::test::FakeDeviceOptions device{}; // channel counts, latencies (issue #52: outputs)
};

// Builds the adapter's driver types from specs, remembering them (the
// device manager owns them) so a test can unplug devices.
struct FakeDrivers {
    std::vector<TypeSpec> specs;
    std::map<juce::String, FakeDeviceType*> types;

    AudioDeviceAdapter::Options options()
    {
        AudioDeviceAdapter::Options o;
        o.device_types = [this](juce::OwnedArray<juce::AudioIODeviceType>& list) {
            for (const auto& spec : specs) {
                auto* type = new FakeDeviceType(spec.name, spec.devices, spec.whole_devices, spec.device);
                for (const auto& name : spec.failing) {
                    type->fail_to_open(name);
                }
                types[spec.name] = type;
                list.add(type);
            }
        };
        o.cue_device_types = {}; // issue #103: no real DirectSound in tests
        return o;
    }
};

std::vector<TypeSpec> usual_drivers()
{
    return {
        {pun::platform::asio_type_name, {"Interface ASIO"}, true, {}},
        {pun::platform::wasapi_exclusive_type_name, {"Speakers", "USB Interface"}, false, {}},
        {pun::platform::wasapi_shared_type_name, {"Speakers", "USB Interface"}, false, {}},
    };
}

FakeAudioDevice& fake_device(AudioDeviceAdapter& adapter)
{
    auto* device = dynamic_cast<FakeAudioDevice*>(adapter.manager().getCurrentAudioDevice());
    REQUIRE(device != nullptr);
    return *device;
}

std::vector<Event> drain(Engine& engine)
{
    std::vector<Event> events;
    Event e{};
    while (engine.pop_event(e)) {
        events.push_back(e);
    }
    return events;
}

float peak(const std::vector<std::vector<float>>& channels)
{
    float p = 0.0f;
    for (const auto& c : channels) {
        for (float v : c) {
            p = std::max(p, std::abs(v));
        }
    }
    return p;
}

juce::AudioDeviceManager::AudioDeviceSetup with(AudioDeviceAdapter& adapter, double rate, int buffer,
                                                const juce::String& device = {})
{
    auto setup = adapter.manager().getAudioDeviceSetup();
    if (rate > 0.0) {
        setup.sampleRate = rate;
    }
    if (buffer > 0) {
        setup.bufferSize = buffer;
    }
    if (device.isNotEmpty()) {
        setup.outputDeviceName = device;
        setup.inputDeviceName = device;
    }
    return setup;
}

} // namespace

TEST_CASE("the adapter opens the most preferred driver type that has a working device", "[platform][device]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    FakeDrivers drivers;

    SECTION("ASIO first")
    {
        drivers.specs = usual_drivers();
        AudioDeviceAdapter adapter(engine, drivers.options());
        REQUIRE(adapter.open() == "");
        CHECK(adapter.status().type_name == pun::platform::asio_type_name);
        CHECK(adapter.status().output_device == "Interface ASIO");
    }
    SECTION("WASAPI exclusive when ASIO has no device")
    {
        drivers.specs = usual_drivers();
        drivers.specs[0].devices.clear();
        AudioDeviceAdapter adapter(engine, drivers.options());
        REQUIRE(adapter.open() == "");
        CHECK(adapter.status().type_name == pun::platform::wasapi_exclusive_type_name);
    }
    SECTION("each ASIO driver in turn, then WASAPI shared when exclusive fails")
    {
        drivers.specs = usual_drivers();
        drivers.specs[0].devices = {"Unplugged ASIO", "Second ASIO"};
        drivers.specs[0].failing = {"Unplugged ASIO"};
        {
            AudioDeviceAdapter adapter(engine, drivers.options());
            REQUIRE(adapter.open() == "");
            CHECK(adapter.status().output_device == "Second ASIO");
        }
        drivers.specs[0].failing.add("Second ASIO");
        drivers.specs[1].failing = {"Speakers", "USB Interface"};
        AudioDeviceAdapter adapter(engine, drivers.options());
        REQUIRE(adapter.open() == "");
        CHECK(adapter.status().type_name == pun::platform::wasapi_shared_type_name);
        CHECK(adapter.status().output_device == "Speakers");
    }
    SECTION("an error when nothing opens")
    {
        drivers.specs = {{pun::platform::wasapi_shared_type_name, {"Speakers"}, false, {"Speakers"}}};
        AudioDeviceAdapter adapter(engine, drivers.options());
        CHECK(adapter.open() != "");
        CHECK_FALSE(adapter.status().open);
    }
}

TEST_CASE("the adapter prepares the engine on start and reports the driver's figures", "[platform][device]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    FakeDrivers drivers;
    drivers.specs = usual_drivers();
    AudioDeviceAdapter adapter(engine, drivers.options());
    REQUIRE(adapter.open() == "");

    auto& device = fake_device(adapter);
    CHECK(engine.is_prepared());
    CHECK(engine.sample_rate() == device.getCurrentSampleRate());
    CHECK(engine.max_block_size() == static_cast<std::uint32_t>(device.getCurrentBufferSizeSamples()));
    CHECK(adapter.prepares() == 1);

    const auto s = adapter.status();
    CHECK(s.open);
    CHECK(s.input_latency == 96);
    CHECK(s.output_latency == 160);
    CHECK(s.input_channels == 2);
    CHECK(s.output_channels == 2);
    CHECK(s.buffer_size == device.getCurrentBufferSizeSamples());
    CHECK(s.to_ms(s.output_latency) == 1000.0 * 160 / s.sample_rate);
}

TEST_CASE("the device callback renders the engine with no added latency", "[platform][device]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    FakeDrivers drivers;
    drivers.specs = usual_drivers();
    AudioDeviceAdapter adapter(engine, drivers.options());
    REQUIRE(adapter.open() == "");
    auto& device = fake_device(adapter);
    const int frames = device.getCurrentBufferSizeSamples();

    // Nothing plays until a snapshot with a sample is published.
    REQUIRE(engine.push_command(Command::make_note_on(pun::platform::test_tone_root_key, 0.8f)));
    CHECK(peak(device.process(frames)) == 0.0f);
    REQUIRE(engine.push_command(Command::make_note_off(pun::platform::test_tone_root_key)));
    CHECK(peak(device.process(frames)) == 0.0f);

    engine.publish(pun::platform::make_test_tone_snapshot());
    CHECK(peak(device.process(frames)) == 0.0f); // picks up the snapshot, still silent

    // A command posted before a callback is heard in that callback.
    REQUIRE(engine.push_command(Command::make_note_on(pun::platform::test_tone_root_key, 0.8f, 0)));
    const auto out = device.process(frames);
    REQUIRE(out.size() == 2);
    const std::vector<std::vector<float>> first_frames{{out[0].begin(), out[0].begin() + 4}};
    CHECK(peak(first_frames) > 0.0f); // sounds from the first frames (the tone starts at sin 0)
    CHECK(peak(out) > 0.01f);
    CHECK(peak(out) < 1.0f);
    CHECK(out[0] == out[1]); // mono sample on both channels
    CHECK(adapter.callbacks() == 4);
}

TEST_CASE("input levels and CPU load from the callback reach the event queue", "[platform][device]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    FakeDrivers drivers;
    drivers.specs = usual_drivers();
    AudioDeviceAdapter adapter(engine, drivers.options());
    REQUIRE(adapter.open() == "");
    auto& device = fake_device(adapter);
    (void)drain(engine);

    const auto out = device.process(device.getCurrentBufferSizeSamples(), 0.5f);
    CHECK(peak(out) == 0.0f); // monitoring is off: the input is not heard

    std::vector<Event> levels;
    std::vector<Event> loads;
    for (const Event& e : drain(engine)) {
        if (e.type == EventType::input_level) {
            levels.push_back(e);
        } else if (e.type == EventType::cpu_load) {
            loads.push_back(e);
        }
    }
    REQUIRE(levels.size() == 2);
    CHECK(levels[0].payload.input_level.channel == 0);
    CHECK(levels[0].payload.input_level.peak == 0.5f);
    CHECK(levels[1].payload.input_level.channel == 1);
    CHECK(levels[1].payload.input_level.peak == 0.5f);
    REQUIRE(loads.size() == 1);
    CHECK(loads[0].payload.cpu_load.load >= 0.0f);
    CHECK(loads[0].sample_time == 0);
}

TEST_CASE("changing buffer size, rate or device while running re-prepares the engine", "[platform][device]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.publish(pun::platform::make_test_tone_snapshot());
    FakeDrivers drivers;
    drivers.specs = usual_drivers();
    drivers.specs[0].devices.clear(); // start on WASAPI exclusive
    AudioDeviceAdapter adapter(engine, drivers.options());
    REQUIRE(adapter.open() == "");
    REQUIRE(engine.push_command(Command::make_note_on(pun::platform::test_tone_root_key, 0.8f)));
    (void)fake_device(adapter).process(128);

    REQUIRE(adapter.manager().setAudioDeviceSetup(with(adapter, 0.0, 256), true) == "");
    CHECK(engine.max_block_size() == 256);
    CHECK(adapter.prepares() == 2);
    CHECK(engine.sample_time() == 0); // prepare restarts engine time
    REQUIRE(engine.push_command(Command::make_note_on(pun::platform::test_tone_root_key, 0.8f)));
    CHECK(peak(fake_device(adapter).process(256)) > 0.0f);

    REQUIRE(adapter.manager().setAudioDeviceSetup(with(adapter, 96000.0, 32), true) == "");
    CHECK(engine.sample_rate() == 96000.0);
    CHECK(engine.max_block_size() == 32);
    REQUIRE(engine.push_command(Command::make_note_on(pun::platform::test_tone_root_key, 0.8f)));
    CHECK(peak(fake_device(adapter).process(32)) > 0.0f);

    REQUIRE(adapter.manager().setAudioDeviceSetup(with(adapter, 0.0, 0, "USB Interface"), true) == "");
    CHECK(adapter.status().output_device == "USB Interface");
    CHECK(adapter.prepares() == 4);
    REQUIRE(engine.push_command(Command::make_note_on(pun::platform::test_tone_root_key, 0.8f)));
    CHECK(peak(fake_device(adapter).process(adapter.status().buffer_size)) > 0.0f);
}

TEST_CASE("losing the device is reported and another can be picked", "[platform][device]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    FakeDrivers drivers;
    drivers.specs = {{pun::platform::wasapi_shared_type_name, {"USB Interface", "Speakers"}, false, {}}};
    AudioDeviceAdapter adapter(engine, drivers.options());
    int changes = 0;
    adapter.on_change = [&changes] { ++changes; };
    REQUIRE(adapter.open() == "");
    REQUIRE(adapter.status().output_device == "USB Interface");
    adapter.manager().dispatchPendingMessages();
    CHECK(adapter.status().problem.isEmpty());

    SECTION("a device the player chose: JUCE falls back to the driver's default device")
    {
        REQUIRE(adapter.manager().setAudioDeviceSetup(with(adapter, 0.0, 256), true) == "");
        adapter.manager().dispatchPendingMessages();
        drivers.types[pun::platform::wasapi_shared_type_name]->remove_device("USB Interface");
        adapter.manager().dispatchPendingMessages();
        const auto s = adapter.status();
        CHECK(s.problem.contains("Device lost: USB Interface"));
        CHECK(s.problem.contains("Now using Speakers"));
        REQUIRE(s.open);
        CHECK(peak(fake_device(adapter).process(s.buffer_size)) == 0.0f); // runs
        CHECK(changes > 0);
    }
    SECTION("an automatic choice, or no device left: nothing open until the player picks one")
    {
        auto* type = drivers.types[pun::platform::wasapi_shared_type_name];
        type->remove_device("Speakers"); // not the open one: nothing lost
        adapter.manager().dispatchPendingMessages();
        CHECK(adapter.status().problem.isEmpty());
        type->remove_device("USB Interface");
        adapter.manager().dispatchPendingMessages();
        const auto s = adapter.status();
        CHECK_FALSE(s.open);
        CHECK(s.problem.contains("Device lost: USB Interface"));
        CHECK(s.problem.contains("No device open"));

        // The player picks another device: the problem clears.
        drivers.types[pun::platform::wasapi_shared_type_name]->add_device("Headphones");
        adapter.manager().dispatchPendingMessages();
        auto setup = adapter.manager().getAudioDeviceSetup();
        setup.outputDeviceName = setup.inputDeviceName = "Headphones";
        REQUIRE(adapter.manager().setAudioDeviceSetup(setup, true) == "");
        adapter.manager().dispatchPendingMessages();
        CHECK(adapter.status().open);
        CHECK(adapter.status().problem.isEmpty());
        CHECK(engine.is_prepared());
    }
}

TEST_CASE("a device that stops calling back shows as stalled", "[platform][device]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    FakeDrivers drivers;
    drivers.specs = usual_drivers();
    AudioDeviceAdapter adapter(engine, drivers.options());
    REQUIRE(adapter.open() == "");
    auto& device = fake_device(adapter);

    adapter.poll(0.0);
    (void)device.process(128);
    adapter.poll(1000.0);
    CHECK_FALSE(adapter.status().stalled);
    adapter.poll(2000.0);
    CHECK_FALSE(adapter.status().stalled); // 1000 ms without callbacks: under the timeout
    adapter.poll(2600.0);
    CHECK(adapter.status().stalled);
    (void)device.process(128);
    adapter.poll(2700.0);
    CHECK_FALSE(adapter.status().stalled);
}

TEST_CASE("device settings survive a restart through the settings file", "[platform][device]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    const juce::TemporaryFile temp(".xml");
    const pun::platform::SettingsFile settings(temp.getFile());
    FakeDrivers drivers;
    drivers.specs = usual_drivers();
    drivers.specs[0].devices.clear(); // WASAPI shared only (switching types waits 1.5 s in JUCE)
    drivers.specs[1].devices.clear();

    {
        Engine engine;
        AudioDeviceAdapter adapter(engine, drivers.options());
        REQUIRE(adapter.open() == "");
        CHECK(adapter.state() == nullptr); // an automatic choice is not the player's setting

        REQUIRE(adapter.manager().setAudioDeviceSetup(with(adapter, 44100.0, 64, "USB Interface"), true) == "");
        auto state = adapter.state();
        REQUIRE(state != nullptr);
        REQUIRE(settings.save(*state));
    }

    auto loaded = settings.load();
    REQUIRE(loaded != nullptr);
    Engine engine;
    AudioDeviceAdapter adapter(engine, drivers.options());
    REQUIRE(adapter.open(loaded.get()) == "");
    const auto s = adapter.status();
    CHECK(s.type_name == pun::platform::wasapi_shared_type_name);
    CHECK(s.output_device == "USB Interface");
    CHECK(s.sample_rate == 44100.0);
    CHECK(s.buffer_size == 64);
    CHECK(engine.max_block_size() == 64);

    SECTION("a saved device that is gone falls back to that driver's default")
    {
        drivers.specs[2].devices = {"Speakers"};
        Engine other;
        AudioDeviceAdapter fallback(other, drivers.options());
        REQUIRE(fallback.open(loaded.get()) == "");
        CHECK(fallback.status().type_name == pun::platform::wasapi_shared_type_name);
        CHECK(fallback.status().output_device == "Speakers");
    }
}

TEST_CASE("CUE: a 4-output device opens the cue pair, the engine writes CUE there, and it is saved",
          "[platform][device][cue]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    FakeDrivers drivers;
    pun::test::FakeDeviceOptions four;
    four.outputs = 4;
    drivers.specs = {{pun::platform::wasapi_shared_type_name, {"Interface"}, false, {}, four}};
    Engine engine;
    REQUIRE(engine.set_cue_mix(0.0f)); // CUE alone in the cue pair
    REQUIRE(engine.set_track_cue(0, true));
    AudioDeviceAdapter adapter(engine, drivers.options());
    REQUIRE(adapter.open() == "");
    auto s = adapter.status();
    CHECK(s.device_outputs == 4);
    CHECK(s.cue_available);
    CHECK(s.output_channels == 2); // only MAIN until a pair is picked
    CHECK_FALSE(s.cue_live);

    REQUIRE(adapter.set_cue_pair(1) == "");
    s = adapter.status();
    CHECK(s.output_channels == 4);
    CHECK(s.cue_pair == 1);
    CHECK(s.cue_live);
    CHECK(engine.cue_output() == 2);

    engine.publish(pun::platform::make_test_tone_snapshot());
    auto& device = fake_device(adapter);
    (void)device.process(128); // picks up the snapshot
    REQUIRE(engine.push_command(Command::make_note_on(pun::platform::test_tone_root_key, 0.8f, 0)));
    std::vector<std::vector<float>> out;
    for (int i = 0; i < 20; ++i) { // past the 20 ms move to CUE
        out = device.process(128);
    }
    REQUIRE(out.size() == 4);
    CHECK(peak({out[0], out[1]}) == 0.0f); // the cued track is not on MAIN
    CHECK(peak({out[2], out[3]}) > 0.01f);
    CHECK(engine.cue_live());

    auto state = adapter.state();
    REQUIRE(state != nullptr); // picking the pair made the setup the player's
    CHECK(state->getIntAttribute("cuePair") == 1);
    Engine other;
    AudioDeviceAdapter again(other, drivers.options());
    REQUIRE(again.open(state.get()) == "");
    CHECK(again.cue_pair() == 1);
    CHECK(again.status().output_channels == 4);
    CHECK(other.cue_output() == 2);

    SECTION("pair 0 turns cue off")
    {
        REQUIRE(adapter.set_cue_pair(0) == "");
        CHECK(engine.cue_output() == Engine::cue_output_none);
        CHECK_FALSE(adapter.status().cue_live);
    }
}

TEST_CASE("CUE: a 2-output device reports cue as unavailable and changes nothing", "[platform][device][cue]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    FakeDrivers drivers;
    drivers.specs = {{pun::platform::wasapi_shared_type_name, {"Speakers"}, false, {}}};
    Engine engine;
    REQUIRE(engine.set_track_cue(0, true));
    AudioDeviceAdapter adapter(engine, drivers.options());
    REQUIRE(adapter.open() == "");
    REQUIRE(adapter.set_cue_pair(1) == "");
    const auto s = adapter.status();
    CHECK(s.device_outputs == 2);
    CHECK_FALSE(s.cue_available);
    CHECK_FALSE(s.cue_live);
    CHECK(s.output_channels == 2);
    CHECK(engine.cue_output() == Engine::cue_output_none);

    engine.publish(pun::platform::make_test_tone_snapshot());
    auto& device = fake_device(adapter);
    (void)device.process(128);
    REQUIRE(engine.push_command(Command::make_note_on(pun::platform::test_tone_root_key, 0.8f, 0)));
    const auto out = device.process(128);
    REQUIRE(out.size() == 2);
    CHECK(peak(out) > 0.01f); // the cued track stays on MAIN
    CHECK_FALSE(engine.cue_live());
}

TEST_CASE("a missing or broken settings file loads as nothing", "[platform][device]")
{
    const juce::TemporaryFile temp(".xml");
    const pun::platform::SettingsFile settings(temp.getFile());
    CHECK(settings.load() == nullptr);
    REQUIRE(temp.getFile().replaceWithText("not <xml"));
    CHECK(settings.load() == nullptr);
}

TEST_CASE("the device callback runs under the engine's audio-thread guard without violations",
          "[platform][device][realtime][rt-guard]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::test::ViolationLog log;
    {
        EngineConfig config;
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.publish(pun::platform::make_test_tone_snapshot());
        FakeDrivers drivers;
        drivers.specs = usual_drivers();
        AudioDeviceAdapter adapter(engine, drivers.options());
        REQUIRE(adapter.open() == "");
        auto& device = fake_device(adapter);
        for (int i = 0; i < 300; ++i) {
            if (i % 7 == 0) {
                (void)engine.push_command(Command::make_note_on(static_cast<std::uint8_t>(48 + i % 24), 0.7f));
            }
            if (i % 11 == 0) {
                (void)engine.push_command(Command::make_note_off(static_cast<std::uint8_t>(48 + (i / 2) % 24)));
            }
            (void)device.process(128, 0.25f);
            (void)drain(engine);
        }
    }
    CHECK(log.total() == 0);
}

TEST_CASE("the default driver types are ASIO (when built with it), WASAPI exclusive, WASAPI shared; on Linux "
          "ALSA, then JACK (when built with it)",
          "[platform][device]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    juce::OwnedArray<juce::AudioIODeviceType> types;
    pun::platform::create_default_device_types(types);
    juce::StringArray names;
    for (auto* t : types) {
        names.add(t->getTypeName());
    }
    juce::StringArray expected;
#if JUCE_WINDOWS
    if (pun::platform::asio_enabled()) {
        expected.add(pun::platform::asio_type_name);
    }
    expected.add(pun::platform::wasapi_exclusive_type_name);
    expected.add(pun::platform::wasapi_shared_type_name);
#elif JUCE_LINUX
    expected.add(pun::platform::alsa_type_name);
#if JUCE_JACK
    expected.add(pun::platform::jack_type_name);
#endif
#elif JUCE_MAC
    expected.add(pun::platform::coreaudio_type_name);
#elif JUCE_ANDROID
    expected.add(pun::platform::oboe_type_name);
#endif
    CHECK(names == expected);
}

TEST_CASE("the test tone is a quiet pitched sample at the test note", "[platform]")
{
    const auto snapshot = pun::platform::make_test_tone_snapshot();
    REQUIRE(snapshot->zone.sample != nullptr);
    CHECK(snapshot->zone.root_key == pun::platform::test_tone_root_key);
    const auto& sample = *snapshot->zone.sample;
    float p = 0.0f;
    for (std::int64_t i = 0; i < sample.frames(); ++i) {
        p = std::max(p, std::abs(sample.channel(0)[i]));
    }
    CHECK(p > 0.1f);
    CHECK(p < 0.5f);
}
