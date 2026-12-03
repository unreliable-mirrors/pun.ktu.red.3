// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The audio input's run-time permission (issue #274, ADR 0320) with an
// injected system: granted from the start, asked once when SOUND IN needs
// the input, granted or refused, answered later or at once; and the
// device adapter opening without its inputs until it is granted. The
// startup clock's /proc parse (Linux, Android). Platform test.

#include "support/fake_audio_device.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/platform/audio_device_adapter.hpp>
#include <pun/platform/input_permission.hpp>
#include <pun/platform/process_clock.hpp>

#include <catch2/catch_test_macros.hpp>

#include <functional>
#include <memory>

using pun::platform::InputPermission;

namespace {

// One fake driver type with one interface of 2 inputs and 2 outputs.
pun::platform::AudioDeviceAdapter::Options fake_options(bool inputs_allowed)
{
    pun::platform::AudioDeviceAdapter::Options o;
    o.device_types = [](juce::OwnedArray<juce::AudioIODeviceType>& list) {
        list.add(new pun::test::FakeDeviceType("Fake", juce::StringArray{"Interface"}));
    };
    o.cue_device_types = {};
    o.step_delay_ms = 1;
    o.inputs_allowed = inputs_allowed;
    return o;
}

struct FakeSystem {
    bool granted = false;
    int requests = 0;
    std::function<void(bool)> pending;
    bool answer_at_once = false;
    bool answer = true;

    InputPermission::System system()
    {
        InputPermission::System s;
        s.granted = [this] { return granted; };
        s.request = [this](std::function<void(bool)> a) {
            ++requests;
            if (answer_at_once) {
                granted = answer;
                a(answer);
            } else {
                pending = std::move(a);
            }
        };
        return s;
    }
    void reply(bool yes)
    {
        granted = yes;
        auto a = std::move(pending);
        pending = {};
        a(yes);
    }
};

} // namespace

TEST_CASE("input permission granted from the start: nothing is asked", "[platform][permission]")
{
    FakeSystem sys;
    sys.granted = true;
    InputPermission p(sys.system());
    CHECK(p.granted());
    CHECK(p.need());
    CHECK(sys.requests == 0);
}

TEST_CASE("input permission is asked once, the first time the input is needed", "[platform][permission]")
{
    FakeSystem sys;
    InputPermission p(sys.system());
    CHECK(p.state() == InputPermission::State::not_asked);
    std::vector<bool> answers;
    p.on_answer = [&](bool g) { answers.push_back(g); };

    SECTION("granted")
    {
        CHECK_FALSE(p.need());
        CHECK(p.state() == InputPermission::State::asking);
        CHECK_FALSE(p.need()); // still asking: not again
        CHECK(sys.requests == 1);
        sys.reply(true);
        CHECK(p.granted());
        CHECK(answers == std::vector<bool>{true});
        CHECK(p.need());
        CHECK(sys.requests == 1);
    }
    SECTION("refused: silent, and not asked again in this run")
    {
        (void)p.need();
        sys.reply(false);
        CHECK(p.refused());
        CHECK(answers == std::vector<bool>{false});
        CHECK_FALSE(p.need());
        CHECK(sys.requests == 1);
    }
    SECTION("answered at once (off Android)")
    {
        sys.answer_at_once = true;
        CHECK(p.need());
        CHECK(p.granted());
        CHECK(answers == std::vector<bool>{true});
    }
    SECTION("allowed in the system's settings before it was asked")
    {
        sys.granted = true;
        CHECK(p.need());
        CHECK(sys.requests == 0);
        CHECK(answers == std::vector<bool>{true});
    }
}

TEST_CASE("input permission answered after it is gone: nothing happens", "[platform][permission]")
{
    FakeSystem sys;
    {
        InputPermission p(sys.system());
        p.on_answer = [](bool) { FAIL("answered after destruction"); };
        (void)p.need();
    }
    sys.reply(true);
}

TEST_CASE("JUCE's system grants the input off Android", "[platform][permission]")
{
    InputPermission p(InputPermission::juce_system());
    CHECK(p.granted());
}

TEST_CASE("without the input permission the device opens without inputs, then with them", "[platform][permission]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    pun::platform::AudioDeviceAdapter adapter(engine, fake_options(false));
    REQUIRE(adapter.open().isEmpty());
    CHECK(adapter.status().open);
    CHECK(adapter.status().input_channels == 0);
    CHECK(adapter.status().output_channels == 2);

    adapter.set_inputs_allowed(true);
    CHECK(pun::test::pump_messages_until([&] { return !adapter.opening() && adapter.status().open; },
                                         std::chrono::seconds(5)));
    CHECK(adapter.status().open);
    CHECK(adapter.status().input_channels == 2);
}

TEST_CASE("a saved setup opens without its inputs, and is still saved with them", "[platform][permission]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    // The player's choice as JUCE saves it: the interface, inputs and all.
    auto saved = std::make_unique<juce::XmlElement>("DEVICESETUP");
    saved->setAttribute("deviceType", "Fake");
    saved->setAttribute("audioOutputDeviceName", "Interface");
    saved->setAttribute("audioInputDeviceName", "Interface");
    saved->setAttribute("audioDeviceRate", 48000.0);
    saved->setAttribute("audioDeviceBufferSize", 128);
    saved->setAttribute("audioDeviceInChans", "11");
    pun::platform::AudioDeviceAdapter adapter(engine, fake_options(false));
    REQUIRE(adapter.open(saved.get()).isEmpty());
    CHECK(adapter.status().input_channels == 0);
    CHECK(adapter.attempts().front().saved);
    const auto state = adapter.state();
    REQUIRE(state != nullptr);
    CHECK(state->getStringAttribute("audioInputDeviceName") == saved->getStringAttribute("audioInputDeviceName"));
}

TEST_CASE("the process's start in /proc/self/stat", "[platform][clock]")
{
    using pun::platform::proc_stat_start_ticks;
    // Field 22 (starttime) after the command name in parentheses.
    const std::string stat = "1234 (red.ktu.pun3) S 600 600 0 0 -1 1077952832 10 0 0 0 5 3 0 0 10 -10 30 0 "
                             "987654 2000000 100 18446744073709551615";
    CHECK(proc_stat_start_ticks(stat) == 987654u);
    // A name with spaces and a ')' of its own.
    const std::string odd = "1 (a) b (c)) R 1 1 1 0 -1 0 0 0 0 0 0 0 0 0 20 0 1 0 42 100 1";
    CHECK(proc_stat_start_ticks(odd) == 42u);
    CHECK_FALSE(proc_stat_start_ticks("1 (short) S 1 2 3").has_value());
    CHECK_FALSE(proc_stat_start_ticks("no parentheses at all").has_value());
    CHECK_FALSE(proc_stat_start_ticks("1 (x) S 1 1 1 0 -1 0 0 0 0 0 0 0 0 0 20 0 1 0 nope 1").has_value());
    // The clock itself: after the start, and on.
    const double a = pun::platform::ms_since_process_start();
    CHECK(a >= 0.0);
    CHECK(pun::platform::ms_since_process_start() >= a);
}
