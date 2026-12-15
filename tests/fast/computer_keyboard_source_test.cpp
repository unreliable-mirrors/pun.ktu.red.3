// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The computer keyboard source (issue #6, ADR 0005, 0019, 0020) with
// synthetic key events: layout, repeat filtering, octave keys, the text
// field rule, focus loss and missed key-ups, and the event -> command
// latency of the path. Platform test: links JUCE.

#include <pun/engine/input_mapping.hpp>
#include <pun/platform/computer_keyboard_source.hpp>
#include <pun/platform/input_manager.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

using pun::engine::Command;
using pun::engine::CommandType;
using pun::platform::ComputerKeyboardSource;
using pun::platform::InputManager;

namespace {

// A keyboard source in an input manager, with the OS key state, text focus
// and foreground state under the test's control.
struct Rig {
    std::vector<Command> commands;
    std::set<int> down;
    bool text_focused = false;
    bool foreground = true;
    InputManager manager{[this](const Command& c) {
        commands.push_back(c);
        return true;
    }};
    ComputerKeyboardSource* keys = nullptr;

    Rig()
    {
        ComputerKeyboardSource::Hooks hooks;
        hooks.is_key_down = [this](int code) { return down.count(code) > 0; };
        hooks.text_input_focused = [this] { return text_focused; };
        hooks.app_in_foreground = [this] { return foreground; };
        manager.register_factory("keyboard",
                                 [hooks] { return std::make_unique<ComputerKeyboardSource>(nullptr, hooks); });
        keys = dynamic_cast<ComputerKeyboardSource*>(manager.add_source("keyboard"));
        REQUIRE(keys != nullptr);
    }

    bool press(int code, juce::ModifierKeys mods = {})
    {
        down.insert(code);
        return keys->keyPressed(juce::KeyPress(code, mods, 0), nullptr);
    }
    void release(int code)
    {
        down.erase(code);
        (void)keys->keyStateChanged(false, nullptr);
    }
    [[nodiscard]] std::vector<int> notes_on() const
    {
        std::vector<int> notes;
        for (const auto& c : commands) {
            if (c.type == CommandType::note_on) {
                notes.push_back(c.payload.note_on.note);
            }
        }
        return notes;
    }
    [[nodiscard]] std::size_t count(CommandType type) const
    {
        return static_cast<std::size_t>(
            std::count_if(commands.begin(), commands.end(), [type](const Command& c) { return c.type == type; }));
    }
};

} // namespace

TEST_CASE("keys are named by their character; arrows and digits too", "[input][keyboard]")
{
    CHECK(ComputerKeyboardSource::control_for('A') == "key:A");
    CHECK(ComputerKeyboardSource::control_for('a') == "key:A");
    CHECK(ComputerKeyboardSource::control_for('7') == "key:7");
    CHECK(ComputerKeyboardSource::control_for(juce::KeyPress::upKey) == "key:Up");
    CHECK(ComputerKeyboardSource::control_for(juce::KeyPress::downKey) == "key:Down");
    CHECK(ComputerKeyboardSource::control_for(juce::KeyPress::escapeKey) == "key:Escape"); // issue #53
    CHECK(ComputerKeyboardSource::control_for(juce::KeyPress::spaceKey).isEmpty());
    CHECK(ComputerKeyboardSource::control_for(juce::KeyPress::F1Key).isEmpty());
}

TEST_CASE("the default layout plays A W S E D F T G Y H U J as C4..B4 at velocity 100", "[input][keyboard]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Rig rig;
    const std::string layout = "AWSEDFTGYHUJ";
    for (char key : layout) {
        CHECK(rig.press(key));
        rig.release(key);
    }
    std::vector<int> expected;
    for (int n = 60; n < 72; ++n) {
        expected.push_back(n);
    }
    CHECK(rig.notes_on() == expected);
    CHECK(rig.count(CommandType::note_off) == 12);
    for (const auto& c : rig.commands) {
        if (c.type == CommandType::note_on) {
            CHECK(c.payload.note_on.velocity == 100.0f / 127.0f);
        }
    }
    // Lower-case key codes are the same keys.
    rig.commands.clear();
    CHECK(rig.press('h'));
    CHECK(rig.notes_on() == std::vector<int>{69});
}

TEST_CASE("a held key with OS repeat gives one press and one release", "[input][keyboard]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Rig rig;
    for (int i = 0; i < 30; ++i) {
        CHECK(rig.press('A')); // still consumed, so the repeat doesn't reach other components
    }
    CHECK(rig.count(CommandType::note_on) == 1);
    // A key-state change for another key leaves A held.
    (void)rig.keys->keyStateChanged(false, nullptr);
    CHECK(rig.count(CommandType::note_off) == 0);
    rig.release('A');
    CHECK(rig.count(CommandType::note_off) == 1);
    CHECK(rig.keys->held_count() == 0);
}

TEST_CASE("octave keys shift the played notes and stop at the range", "[input][keyboard]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Rig rig;
    const auto tap = [&](int code) {
        (void)rig.press(code);
        rig.release(code);
    };
    tap(juce::KeyPress::upKey);
    tap('A');
    tap(juce::KeyPress::downKey);
    tap(juce::KeyPress::downKey);
    tap('A');
    for (int i = 0; i < 10; ++i) {
        tap(juce::KeyPress::upKey);
    }
    tap('J');
    for (int i = 0; i < 10; ++i) {
        tap(juce::KeyPress::downKey);
    }
    tap('A');
    CHECK(rig.notes_on() == std::vector<int>{72, 48, 71 + 48, 60 - 48});
    CHECK(rig.manager.mapper().octave() == -4);

    SECTION("a note held across an octave change releases the note it started")
    {
        rig.commands.clear();
        (void)rig.press('S');                  // D0 at octave -4 = 14
        tap(juce::KeyPress::upKey);            // octave -3
        rig.release('S');
        REQUIRE(rig.commands.size() == 2);
        CHECK(rig.commands[1].type == CommandType::note_off);
        CHECK(rig.commands[1].payload.note_off.note == 14);
    }
}

TEST_CASE("number keys play nothing; Shift+1-8 launch scenes, Shift+9 / 0 nothing (ADR 0406)", "[input][keyboard]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Rig rig;
    for (int code = '0'; code <= '9'; ++code) {
        CHECK(rig.press(code));
        rig.release(code);
    }
    CHECK(rig.commands.empty());
    CHECK(rig.manager.stats().events == 20); // the events exist; the frame takes 1-8 before the source

    CHECK(ComputerKeyboardSource::control_for('1', true) == "key:Shift+1");
    CHECK(ComputerKeyboardSource::control_for('!', true) == "key:Shift+1"); // as a US layout reports it
    CHECK(ComputerKeyboardSource::control_for('*', true) == "key:Shift+8");
    CHECK(ComputerKeyboardSource::control_for('0', true) == "key:Shift+0");
    CHECK(ComputerKeyboardSource::control_for('A', true) == "key:A"); // Shift on a letter: the letter
    CHECK(ComputerKeyboardSource::control_for('!').isEmpty());

    // Shift+3 launches scene 3; its release is Shift+3's even when Shift went
    // up first. Shift+9 is bound to nothing.
    std::vector<pun::engine::AppAction> actions;
    rig.manager.on_app_action = [&](const pun::engine::AppAction& a) { actions.push_back(a); };
    CHECK(rig.press('3', juce::ModifierKeys::shiftModifier));
    rig.release('3');
    CHECK(rig.press('9', juce::ModifierKeys::shiftModifier));
    rig.release('9');
    REQUIRE(actions.size() == 2);
    CHECK(actions[0].name == "scene_launch_3");
    CHECK(actions[0].pressed);
    CHECK(actions[1].name == "scene_launch_3");
    CHECK_FALSE(actions[1].pressed);
    CHECK(rig.commands.empty());
    CHECK(rig.manager.mapper().held_count() == 0);
}

TEST_CASE("while a text field has focus, keys type and play nothing", "[input][keyboard]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Rig rig;
    rig.text_focused = true;
    CHECK_FALSE(rig.press('A')); // not consumed: the key goes to the field
    rig.release('A');
    CHECK(rig.commands.empty());

    SECTION("a text field taking focus releases held keys (through the focus listener)")
    {
        rig.text_focused = false;
        CHECK(rig.press('A'));
        CHECK(rig.count(CommandType::note_on) == 1);
        juce::TextEditor editor;
        CHECK(ComputerKeyboardSource::is_text_input(&editor));
        juce::Label label;
        CHECK_FALSE(ComputerKeyboardSource::is_text_input(&label));
        CHECK_FALSE(ComputerKeyboardSource::is_text_input(nullptr));
        // Desktop focus listeners are told asynchronously; tell the source
        // directly.
        rig.keys->focus_changed(&editor);
        CHECK(rig.count(CommandType::note_off) == 1);
        CHECK(rig.keys->held_count() == 0);
    }
}

TEST_CASE("shortcuts with Ctrl, Alt or Cmd are left alone", "[input][keyboard]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Rig rig;
    CHECK_FALSE(rig.press('S', juce::ModifierKeys::ctrlModifier));
    CHECK_FALSE(rig.press('A', juce::ModifierKeys::altModifier));
    CHECK(rig.commands.empty());
    CHECK(rig.press('D', juce::ModifierKeys::shiftModifier)); // Shift is not a shortcut
    CHECK(rig.notes_on() == std::vector<int>{64});
}

TEST_CASE("no stuck notes: focus loss and missed key-ups release held keys", "[input][keyboard]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Rig rig;
    (void)rig.press('A');
    (void)rig.press('S');
    (void)rig.press('D');
    CHECK(rig.count(CommandType::note_on) == 3);

    SECTION("the app goes to the background")
    {
        rig.foreground = false;
        rig.keys->check_held_keys(); // the timer tick
        CHECK(rig.count(CommandType::note_off) == 3);
        CHECK(rig.manager.mapper().held_count() == 0);
    }
    SECTION("a key-up went to another window")
    {
        rig.down.erase('S'); // no key event for it
        rig.keys->check_held_keys();
        REQUIRE(rig.count(CommandType::note_off) == 1);
        CHECK(rig.commands.back().payload.note_off.note == 62);
        CHECK(rig.keys->held_count() == 2);
    }
    SECTION("the source stops")
    {
        rig.keys->stop();
        CHECK(rig.count(CommandType::note_off) == 3);
    }
}

TEST_CASE("keyboard path latency: key event -> command pushed", "[input][keyboard][latency]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    std::vector<double> push_times;
    std::set<int> down;
    InputManager manager([&](const Command&) {
        push_times.push_back(juce::Time::getMillisecondCounterHiRes());
        return true;
    });
    ComputerKeyboardSource::Hooks hooks;
    hooks.is_key_down = [&](int code) { return down.count(code) > 0; };
    hooks.text_input_focused = [] { return false; };
    hooks.app_in_foreground = [] { return true; };
    manager.register_factory("keyboard", [hooks] { return std::make_unique<ComputerKeyboardSource>(nullptr, hooks); });
    auto* keys = dynamic_cast<ComputerKeyboardSource*>(manager.add_source("keyboard"));
    REQUIRE(keys != nullptr);

    constexpr int presses = 5000;
    std::vector<double> latencies_us;
    latencies_us.reserve(presses);
    for (int i = 0; i < presses; ++i) {
        const int code = "AWSEDFTGYHUJ"[i % 12];
        down.insert(code);
        push_times.clear();
        const double t0 = juce::Time::getMillisecondCounterHiRes();
        (void)keys->keyPressed(juce::KeyPress(code), nullptr);
        REQUIRE(push_times.size() == 1);
        latencies_us.push_back((push_times[0] - t0) * 1000.0);
        down.erase(code);
        (void)keys->keyStateChanged(false, nullptr);
    }
    std::sort(latencies_us.begin(), latencies_us.end());
    const double median = latencies_us[latencies_us.size() / 2];
    const double p99 = latencies_us[latencies_us.size() * 99 / 100];
    const double worst = latencies_us.back();
    std::printf("keyboard event -> command pushed: median %.2f us, p99 %.2f us, max %.2f us (%d presses)\n", median,
                p99, worst, presses);
    const auto l = manager.latency(*keys);
    std::printf("input manager's own figure (event stamp -> push): mean %.4f ms, max %.4f ms\n", l.mean_ms(),
                l.max_ms);
    CHECK(median < 1000.0); // well under a millisecond, even in debug builds
    CHECK(l.count == 2 * presses);
}
