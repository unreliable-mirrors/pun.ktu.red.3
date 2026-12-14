// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The input manager (issue #6, ADR 0005, 0020): the source registry, the
// fake source end to end into an offline-rendered engine, hot-plug, the
// device-thread hand-off, and the single-producer threading design under
// concurrent MIDI and keyboard input. Platform test: links JUCE.

#include "support/fake_input_source.hpp"
#include "support/fake_midi_devices.hpp"
#include "support/offline_render.hpp"
#include "support/pump_messages.hpp"
#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/platform/computer_keyboard_source.hpp>
#include <pun/platform/input_manager.hpp>
#include <pun/platform/midi_input_source.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <juce_events/juce_events.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <vector>

using pun::engine::Command;
using pun::engine::CommandType;
using pun::engine::ControlEvent;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::platform::InputManager;
using pun::test::FakeInputSource;

namespace {

// Records every command the manager pushes, and the thread it pushed from.
struct Recorder {
    std::vector<Command> commands;
    std::set<std::thread::id> threads;
    Engine* engine = nullptr;
    int failed = 0;

    InputManager::CommandSink sink()
    {
        return [this](const Command& c) {
            commands.push_back(c);
            threads.insert(std::this_thread::get_id());
            if (engine != nullptr && !engine->push_command(c)) {
                ++failed;
                return false;
            }
            return true;
        };
    }
};

FakeInputSource& add_fake(InputManager& manager)
{
    manager.register_factory("fake", [] { return std::make_unique<FakeInputSource>(); });
    auto* source = dynamic_cast<FakeInputSource*>(manager.add_source("fake"));
    REQUIRE(source != nullptr);
    return *source;
}

bool is_on(const Command& c, int note)
{
    return c.type == CommandType::note_on && c.payload.note_on.note == note;
}

bool is_off(const Command& c, int note)
{
    return c.type == CommandType::note_off && c.payload.note_off.note == note;
}

} // namespace

TEST_CASE("a new input kind needs only its class and a factory registration", "[input][manager]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Recorder rec;
    InputManager manager(rec.sink());
    CHECK(manager.kinds().isEmpty());
    CHECK(manager.add_source("fake") == nullptr); // not registered

    FakeInputSource& fake = add_fake(manager);
    CHECK(manager.kinds() == juce::StringArray{"fake"});
    CHECK(fake.started());
    CHECK(fake.starts == 1);
    REQUIRE(manager.sources().size() == 1);
    CHECK(manager.sources()[0] == &fake);

    fake.press("key:H");
    REQUIRE(rec.commands.size() == 1);
    CHECK(is_on(rec.commands[0], 69));
    CHECK(manager.source_name(manager.last_event()->source) == "Fake");

    SECTION("add_all_sources adds one source per kind that has none")
    {
        manager.register_factory("other", [] { return std::make_unique<FakeInputSource>(); });
        manager.add_all_sources();
        CHECK(manager.sources().size() == 2);
        manager.add_all_sources();
        CHECK(manager.sources().size() == 2);
    }
}

TEST_CASE("fake source -> mapping -> command queue -> engine: a scripted press and release land at the next block",
          "[input][manager][render]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    engine.set_master_limit_on(false); // timing / bit-exact MAIN: no limiter delay (issue #51)
    engine.prepare(48000.0, 128);
    // Rooted at A4, the key pressed, so it plays as is (issue #9).
    engine.publish(pun::test::sampler_snapshot(pun::test::dc_sample(0.5f, 48000), 69, pun::test::instant_envelope()));
    Recorder rec;
    rec.engine = &engine;
    InputManager manager(rec.sink());
    FakeInputSource& fake = add_fake(manager);

    pun::test::OfflineRenderOptions mono;
    mono.channels = 1;
    const auto before = pun::test::render_offline(engine, 256, mono); // two blocks of silence
    CHECK(pun::test::all_zero(before.channels[0]));

    // Live input goes out with offset 0: it sounds from the first frame of
    // the next block the engine renders (engine sample 256).
    fake.press("key:H"); // default mapping: A4, fixed velocity 100
    const auto held = pun::test::render_offline(engine, 384, mono);
    const float expected = 0.5f * 100.0f / 127.0f;
    for (float s : held.channels[0]) {
        REQUIRE(s == Catch::Approx(expected));
    }
    CHECK(engine.voices().active_voices() == 1);

    fake.release("key:H");
    const auto after = pun::test::render_offline(engine, 128, mono);
    CHECK(pun::test::all_zero(after.channels[0])); // instant release, from the block's first frame
    CHECK(engine.voices().active_voices() == 0);
    CHECK(rec.failed == 0);
}

TEST_CASE("scripted input plays the test sample across the keyboard at the right pitch", "[input][manager][render]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    engine.prepare(48000.0, 256);
    pun::test::publish_a440(engine);
    Recorder rec;
    rec.engine = &engine;
    InputManager manager(rec.sink());
    FakeInputSource& fake = add_fake(manager);

    const auto measure = [&](const std::vector<ControlEvent>& press, const std::vector<ControlEvent>& release) {
        fake.play(press);
        const auto audio = pun::test::render_seconds(engine, 0.4);
        fake.play(release);
        (void)pun::test::render_seconds(engine, 0.2);
        return pun::test::estimate_frequency(std::span<const float>(audio.channels[0]).subspan(2400, 12000), 48000.0);
    };

    // Keyboard A (C4), H (A4), MIDI pass-through note 76, keyboard after
    // octave down.
    double f = measure({ControlEvent::press("key:A", 1.0f)}, {ControlEvent::release("key:A")});
    CHECK(std::abs(pun::test::cents_between(f, pun::test::middle_c_hz)) < 2.0);
    f = measure({ControlEvent::press("key:H", 1.0f)}, {ControlEvent::release("key:H")});
    CHECK(std::abs(pun::test::cents_between(f, 440.0)) < 2.0);
    f = measure({ControlEvent::press("midi:ch1:note:76", 0.8f)}, {ControlEvent::release("midi:ch1:note:76")});
    CHECK(std::abs(pun::test::cents_between(f, pun::test::note_frequency(76))) < 2.0);
    f = measure({ControlEvent::press("key:Down", 1.0f), ControlEvent::press("key:H", 1.0f)},
                {ControlEvent::release("key:Down"), ControlEvent::release("key:H")});
    CHECK(std::abs(pun::test::cents_between(f, 220.0)) < 2.0);
    CHECK(engine.voices().active_voices() == 0);
}

TEST_CASE("changing the binding table changes which control plays which note", "[input][manager]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Recorder rec;
    InputManager manager(rec.sink());
    FakeInputSource& fake = add_fake(manager);

    fake.press("key:Q");
    fake.release("key:Q");
    CHECK(rec.commands.empty()); // not bound by default

    pun::engine::Mapping m;
    m.name = "test";
    m.bindings = {{"key:Q", pun::engine::play_note_action(48, 90)}};
    manager.set_mapping(m);
    fake.press("key:Q");
    fake.release("key:Q");
    fake.press("key:A"); // no longer bound
    REQUIRE(rec.commands.size() == 2);
    CHECK(is_on(rec.commands[0], 48));
    CHECK(is_off(rec.commands[1], 48));
}

TEST_CASE("app actions reach the app; the learn intercept takes events before the mapping (issue #79)",
          "[input][manager]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Recorder rec;
    pun::engine::Mapping m = pun::engine::default_mapping();
    m.bindings.insert(m.bindings.begin(), {"key:Q", pun::engine::app_action("click")});
    InputManager manager(rec.sink(), m);
    FakeInputSource& fake = add_fake(manager);
    std::vector<std::string> actions;
    manager.on_app_action = [&](const pun::engine::AppAction& a) {
        actions.push_back(a.name + (a.pressed ? " down" : " up"));
    };

    fake.press("key:Q");
    fake.release("key:Q");
    CHECK(rec.commands.empty());
    REQUIRE(actions.size() == 2);
    CHECK(actions[0] == "click down");
    CHECK(actions[1] == "click up");

    // While the intercept takes events, nothing is mapped or played.
    std::vector<std::string> seen;
    manager.intercept = [&](const pun::engine::ControlEvent& e) {
        seen.emplace_back(e.control.view());
        return true;
    };
    fake.press("key:A");
    fake.press("key:Q");
    CHECK(rec.commands.empty());
    CHECK(actions.size() == 2);
    CHECK(seen == std::vector<std::string>{"key:A", "key:Q"});

    // Back to normal: key A plays.
    manager.intercept = nullptr;
    fake.release("key:A");
    fake.press("key:A");
    REQUIRE(rec.commands.size() == 1);
    CHECK(is_on(rec.commands[0], 60));
}

TEST_CASE("hot-plug: devices are listed, and one going away releases only its own notes", "[input][manager]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Recorder rec;
    InputManager manager(rec.sink());
    FakeInputSource& fake = add_fake(manager);

    fake.connect(1, "Keys One");
    fake.connect(2, "Keys Two");
    REQUIRE(manager.devices().size() == 2);
    CHECK(manager.devices()[0].name == "Keys One");
    CHECK(manager.devices()[0].source == "Fake");

    fake.press("midi:ch1:note:40", 1.0f, 1);
    fake.press("midi:ch1:note:41", 1.0f, 1);
    fake.press("midi:ch1:note:50", 1.0f, 2);
    rec.commands.clear();

    fake.disconnect(1);
    REQUIRE(rec.commands.size() == 2);
    CHECK(is_off(rec.commands[0], 40));
    CHECK(is_off(rec.commands[1], 41));
    REQUIRE(manager.devices().size() == 1);
    CHECK(manager.devices()[0].name == "Keys Two");
    CHECK(manager.mapper().held_count() == 1);

    SECTION("destroying the manager stops its sources and releases what is held")
    {
        rec.commands.clear();
        {
            InputManager other(rec.sink());
            FakeInputSource& f = add_fake(other);
            f.press("key:A");
            f.press("key:S");
        }
        REQUIRE(rec.commands.size() == 4);
        CHECK(is_off(rec.commands[2], 60));
        CHECK(is_off(rec.commands[3], 62));
    }
}

TEST_CASE("device-thread events wake the message thread, keep their order, and map before a disconnect",
          "[input][manager][threads]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Recorder rec;
    InputManager manager(rec.sink());
    FakeInputSource& fake = add_fake(manager);
    fake.connect(9, "Device");

    std::thread device([&] {
        for (int i = 0; i < 100; ++i) {
            const auto t = pun::platform::input_clock_seconds();
            (void)fake.post_from_device_thread(ControlEvent::press("midi:ch1:note:" + std::to_string(i), 1.0f, t), 9);
        }
    });
    device.join();
    // Nothing is mapped on the device thread: the AsyncUpdater does it on
    // the message thread.
    CHECK(rec.commands.empty());
    REQUIRE(pun::test::pump_messages_until([&] { return rec.commands.size() == 100; }, std::chrono::seconds(5)));
    for (int i = 0; i < 100; ++i) {
        REQUIRE(is_on(rec.commands[static_cast<std::size_t>(i)], i));
    }
    CHECK(rec.threads == std::set<std::thread::id>{std::this_thread::get_id()});
    const auto latency = manager.latency(fake);
    CHECK(latency.count == 100);
    CHECK(latency.max_ms >= 0.0);
    CHECK(latency.max_ms < 5000.0);

    // Events still waiting when their device goes away are mapped first, so
    // the release covers them.
    rec.commands.clear();
    (void)fake.post_from_device_thread(ControlEvent::press("midi:ch1:note:120", 1.0f), 9);
    fake.disconnect(9);
    CHECK(manager.mapper().held_count() == 0);
    REQUIRE(rec.commands.size() == 102); // the note on, then note offs for 0..99 and 120
    CHECK(is_on(rec.commands[0], 120));
    CHECK(manager.stats().dropped_events == 0);
}

TEST_CASE("a full hand-off queue or a full engine queue is counted, not hidden", "[input][manager]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    SECTION("hand-off queue")
    {
        Recorder rec;
        InputManager::Options options;
        options.device_queue_capacity = 4;
        InputManager manager(rec.sink(), pun::engine::default_mapping(), options);
        FakeInputSource& fake = add_fake(manager);
        int accepted = 0;
        for (int i = 0; i < 10; ++i) {
            accepted += fake.post_from_device_thread(ControlEvent::press("midi:ch1:note:" + std::to_string(i), 1.0f))
                            ? 1
                            : 0;
        }
        CHECK(accepted == 4);
        CHECK(manager.stats().dropped_events == 6);
        manager.process_pending();
        CHECK(rec.commands.size() == 4);
    }
    SECTION("engine queue")
    {
        EngineConfig config;
        config.command_capacity = 2;
        Engine engine(config);
        Recorder rec;
        rec.engine = &engine;
        InputManager manager(rec.sink());
        FakeInputSource& fake = add_fake(manager);
        fake.press("key:A");
        fake.press("key:S");
        fake.press("key:D");
        CHECK(manager.stats().commands == 2);
        CHECK(manager.stats().dropped_commands == 1);
    }
}

TEST_CASE("concurrent MIDI and keyboard input: one producer, nothing lost or reordered, no audio-thread violations",
          "[input][manager][threads][rt-guard]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::test::ViolationLog violations;
    EngineConfig config;
    config.command_capacity = 1 << 16; // never full here: the test is about order and loss in the hand-off
    config.violation_handler = &pun::test::ViolationLog::record;
    config.violation_context = &violations;
    Engine engine(config);
    engine.prepare(48000.0, 64);
    pun::test::publish_a440(engine);

    Recorder rec;
    rec.engine = &engine;
    // Room for every MIDI message (6000), as the engine's queue above: the
    // sender keeps to the clock, so on a busy machine, with this thread off
    // the CPU for 200 ms, the default 4096 fill up and the manager drops the
    // rest, as it should (the test above covers that).
    InputManager::Options options;
    options.device_queue_capacity = 1 << 13;
    InputManager manager(rec.sink(), pun::engine::default_mapping(), options);

    auto midi_state = std::make_shared<pun::test::FakeMidiState>();
    midi_state->available.add(juce::MidiDeviceInfo("Fake Keys", "fake-keys"));
    midi_state->enabled.insert("fake-keys");
    manager.register_factory("midi", [midi_state] {
        return std::make_unique<pun::platform::MidiInputSource>(
            std::make_unique<pun::test::FakeMidiDevices>(midi_state));
    });
    std::set<int> keys_down;
    pun::platform::ComputerKeyboardSource::Hooks hooks;
    hooks.is_key_down = [&](int code) { return keys_down.count(code) > 0; };
    hooks.text_input_focused = [] { return false; };
    hooks.app_in_foreground = [] { return true; };
    manager.register_factory("keyboard", [hooks] {
        return std::make_unique<pun::platform::ComputerKeyboardSource>(nullptr, hooks);
    });
    auto* midi = dynamic_cast<pun::platform::MidiInputSource*>(manager.add_source("midi"));
    auto* keyboard = dynamic_cast<pun::platform::ComputerKeyboardSource*>(manager.add_source("keyboard"));
    REQUIRE(midi != nullptr);
    REQUIRE(keyboard != nullptr);
    REQUIRE(midi_state->callback != nullptr);
    REQUIRE(manager.devices().size() == 1);

    std::atomic<bool> stop_audio{false};
    std::thread audio([&] {
        std::vector<float> l(64), r(64);
        float* out[] = {l.data(), r.data()};
        while (!stop_audio.load(std::memory_order_acquire)) {
            engine.render(out, 2, 64);
        }
    });

    constexpr int midi_pairs = 3000;
    constexpr int key_pairs = 600;
    static_assert(2 * midi_pairs <= 1 << 13);
    // The MIDI thread sends at 20,000 messages a second (over six times a
    // DIN port's maximum) while the message thread plays keys and handles
    // the hand-off between them, as the app's message loop would.
    std::atomic<bool> midi_done{false};
    std::thread midi_thread([&] {
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < midi_pairs; ++i) {
            while (std::chrono::steady_clock::now() < start + std::chrono::microseconds(100) * i) {
                std::this_thread::yield();
            }
            const int note = i % 60; // keyboard notes are 60..71
            const auto velocity = static_cast<juce::uint8>(i % 127 + 1);
            midi->handle_message("fake-keys", juce::MidiMessage::noteOn(1, note, velocity));
            midi->handle_message("fake-keys", juce::MidiMessage::noteOff(1, note));
        }
        midi_done.store(true, std::memory_order_release);
    });

    const std::string layout = "AWSEDFTGYHUJ";
    for (int i = 0; i < key_pairs; ++i) {
        const int code = layout[static_cast<std::size_t>(i) % layout.size()];
        keys_down.insert(code);
        (void)keyboard->keyPressed(juce::KeyPress(code), nullptr);
        (void)keyboard->keyPressed(juce::KeyPress(code), nullptr); // OS repeat: filtered
        keys_down.erase(code);
        (void)keyboard->keyStateChanged(false, nullptr);
        if (!midi_done.load(std::memory_order_acquire)) {
            (void)pun::test::pump_messages_until([] { return false; }, std::chrono::microseconds(500));
        }
    }
    // The rest of the MIDI, handed over while it arrives. The waits are long:
    // they end as soon as everything is there.
    CHECK(pun::test::pump_messages_until([&] { return midi_done.load(std::memory_order_acquire); },
                                         std::chrono::seconds(60)));
    midi_thread.join();
    const auto all_seen = [&] {
        return rec.commands.size() == static_cast<std::size_t>(2 * midi_pairs + 2 * key_pairs);
    };
    CHECK(pun::test::pump_messages_until(all_seen, std::chrono::seconds(60)));
    // Let the engine take everything off the queue, then stop it.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    stop_audio.store(true, std::memory_order_release);
    audio.join();

    CHECK(rec.threads == std::set<std::thread::id>{std::this_thread::get_id()}); // exactly one producer
    CHECK(rec.failed == 0);
    CHECK(manager.stats().dropped_events == 0);
    CHECK(manager.stats().dropped_commands == 0);

    // Per source, in order: split the recorded commands by note range.
    std::vector<Command> from_midi, from_keys;
    for (const auto& c : rec.commands) {
        const int note = c.type == CommandType::note_on ? c.payload.note_on.note : c.payload.note_off.note;
        (note < 60 ? from_midi : from_keys).push_back(c);
    }
    REQUIRE(from_midi.size() == 2 * midi_pairs);
    REQUIRE(from_keys.size() == 2 * key_pairs);
    for (int i = 0; i < midi_pairs; ++i) {
        const auto& on = from_midi[static_cast<std::size_t>(2 * i)];
        const auto& off = from_midi[static_cast<std::size_t>(2 * i + 1)];
        REQUIRE(is_on(on, i % 60));
        REQUIRE(on.payload.note_on.velocity == Catch::Approx(static_cast<float>(i % 127 + 1) / 127.0f));
        REQUIRE(is_off(off, i % 60));
    }
    for (int i = 0; i < key_pairs; ++i) {
        const int note = 60 + i % 12;
        REQUIRE(is_on(from_keys[static_cast<std::size_t>(2 * i)], note));
        REQUIRE(is_off(from_keys[static_cast<std::size_t>(2 * i + 1)], note));
    }
    CHECK(violations.total() == 0);
}
