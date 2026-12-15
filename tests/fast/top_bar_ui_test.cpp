// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The TOP BAR as JUCE components (issue #79): its parts never take keyboard
// focus; PLAY, TAP and CLICK reach the engine on the press; a typed tempo
// takes the keys only while typing and hands them back, so the instrument
// keys play right after; SPACE plays and stops; MIDI learn picks a part on
// a tap. Driven through a window's peer, like the controls' test: a headless
// one (issue #173), so the focus is JUCE's and the OS can't withhold it.

#include "TopBar.h"
#include "UiClock.h"

#include "support/headless_window.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/platform/computer_keyboard_source.hpp>
#include <pun/platform/input_manager.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <chrono>
#include <cmath>
#include <set>
#include <vector>

using pun::app::TopBarComponent;
using pun::engine::Command;
using pun::engine::CommandType;
using pun::platform::ComputerKeyboardSource;
using pun::platform::InputManager;
using pun::ui::BarPart;

namespace {

// Stands in for the frame: holds the focus and passes it the bar's keys.
struct Host final : juce::Component {
    explicit Host(pun::ui::ViewModel& model) : bar(model)
    {
        setWantsKeyboardFocus(true);
        addAndMakeVisible(bar);
        bar.return_focus = [this] { grabKeyboardFocus(); };
        setSize(1920, 48);
    }
    void resized() override { bar.setBounds(getLocalBounds()); }
    bool keyPressed(const juce::KeyPress& key) override { return bar.key_pressed(key); }
    TopBarComponent bar;
};

int count(const std::vector<Command>& commands, CommandType type)
{
    int n = 0;
    for (const auto& c : commands) {
        n += c.type == type ? 1 : 0;
    }
    return n;
}

} // namespace

TEST_CASE("top bar: parts act on the press, never take focus; a typed tempo hands the keys back",
          "[ui][topbar][focus]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    std::vector<Command> sent;
    pun::ui::ViewModel model(engine, [&](const Command& c) {
        sent.push_back(c);
        return engine.push_command(c);
    });

    // As in the app: the keyboard source listens on the window, the host
    // (the frame) inside it holds the focus and sees keys first.
    pun::test::HeadlessWindow window;
    Host host(model);
    window.setSize(host.getWidth(), host.getHeight());
    window.addAndMakeVisible(host);
    window.show();
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    std::vector<Command> played;
    std::set<int> down;
    InputManager manager{[&played](const Command& c) {
        played.push_back(c);
        return true;
    }};
    ComputerKeyboardSource::Hooks hooks;
    hooks.is_key_down = [&down](int code) { return down.count(code) > 0; };
    hooks.app_in_foreground = [] { return true; };
    manager.register_factory(
        "keyboard", [&window, hooks] { return std::make_unique<ComputerKeyboardSource>(&window, hooks); });
    REQUIRE(manager.add_source("keyboard") != nullptr);

    // The host holds the focus, as the frame does (the headless peer is the
    // focused window, so JUCE gives it at once: no OS focus to wait for).
    host.grabKeyboardFocus();
    REQUIRE(host.hasKeyboardFocus(false));
    juce::Component* const before = juce::Component::getCurrentlyFocusedComponent();
    // A key as the frame gets it: through the peer, to the focused component.
    const auto key = [&](const juce::KeyPress& k) { return peer->handleKeyPress(k); };

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto click = [&](BarPart part) {
        auto& t = host.bar.tile(part);
        REQUIRE(t.isShowing());
        const auto at = window.getLocalPoint(&t, t.getLocalBounds().getCentre()).toFloat();
        time += 1000;
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at,
                               juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                               time);
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at, juce::ModifierKeys(),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                               time + 30);
    };

    // No part wants the keys.
    for (std::size_t i = 0; i < pun::ui::bar_part_count; ++i) {
        CHECK_FALSE(host.bar.tile(static_cast<BarPart>(i)).getWantsKeyboardFocus());
    }

    // PLAY, STOP, CLICK, +, PANIC: commands and settings, focus unchanged.
    click(BarPart::play);
    CHECK(count(sent, CommandType::transport) == 1);
    click(BarPart::stop);
    CHECK(count(sent, CommandType::transport) == 2);
    click(BarPart::click);
    CHECK(engine.click_on());
    click(BarPart::tempo_up);
    CHECK(model.state().transport.tempo_bpm == 121.0);
    click(BarPart::panic);
    CHECK(count(sent, CommandType::panic) == 1);
    // The meter tile (ADR 0323): a tap asks for 3/4, another for 4/4 again.
    click(BarPart::meter);
    CHECK(count(sent, CommandType::set_beats_per_bar) == 1);
    CHECK(sent.back().payload.set_beats_per_bar.beats_per_bar == 3);
    CHECK(model.state().transport.set_beats_per_bar == 3);
    CHECK(model.state().transport.meter_pending()); // until the grid's bar line
    click(BarPart::meter);
    CHECK(sent.back().payload.set_beats_per_bar.beats_per_bar == 4);
    CHECK_FALSE(model.state().transport.meter_pending());
    // The Q tile (ADR 0404, issue #371): each tap sets the set's launch
    // quantize on the engine, BAR -> BEAT -> NOW -> BAR; the set changes.
    REQUIRE(engine.launch_quantize() == pun::engine::LaunchQuantize::bar);
    const auto revision = engine.set_revision();
    click(BarPart::launch_q);
    CHECK(engine.launch_quantize() == pun::engine::LaunchQuantize::beat);
    CHECK(model.state().transport.launch_quantize == pun::engine::LaunchQuantize::beat);
    CHECK(engine.set_revision() != revision);
    click(BarPart::launch_q);
    CHECK(engine.launch_quantize() == pun::engine::LaunchQuantize::immediate);
    click(BarPart::launch_q);
    CHECK(engine.launch_quantize() == pun::engine::LaunchQuantize::bar);
    // A learned control (the app action `launch_q`): a press cycles, a release does nothing.
    host.bar.perform(pun::ui::bar_action::launch_q, true, 0.0);
    CHECK(engine.launch_quantize() == pun::engine::LaunchQuantize::beat);
    host.bar.perform(pun::ui::bar_action::launch_q, false, 0.0);
    CHECK(engine.launch_quantize() == pun::engine::LaunchQuantize::beat);
    host.bar.perform(pun::ui::bar_action::launch_q, true, 0.0);
    host.bar.perform(pun::ui::bar_action::launch_q, true, 0.0);
    CHECK(engine.launch_quantize() == pun::engine::LaunchQuantize::bar);
    // The ? (issue #366): the frame opens the manual's page.
    int helps = 0;
    host.bar.on_help = [&] { ++helps; };
    click(BarPart::help);
    CHECK(helps == 1);
    CHECK(juce::Component::getCurrentlyFocusedComponent() == before);
    {
        // Held 500 ms (issue #382, ADR 0408): the help menu beside it (inside
        // the window here, no window of its own), not the manual.
        host.bar.menu_parent = &window;
        int feedbacks = 0;
        host.bar.on_feedback = [&](pun::ui::FeedbackItem) { ++feedbacks; };
        auto& t = host.bar.tile(BarPart::help);
        const auto at = window.getLocalPoint(&t, t.getLocalBounds().getCentre()).toFloat();
        time += 1000;
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at,
                               juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                               time);
        host.bar.tick(0, pun::app::ui_clock::now_ms() + 100.0);
        CHECK_FALSE(juce::PopupMenu::dismissAllActiveMenus()); // not yet
        host.bar.tick(0, pun::app::ui_clock::now_ms() + 600.0);
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at, juce::ModifierKeys(),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                               time + 700);
        CHECK(helps == 1); // the release after a hold opens no manual
        CHECK(juce::PopupMenu::dismissAllActiveMenus()); // the menu was open
        CHECK(feedbacks == 0);
        host.bar.menu_parent = nullptr;
        host.grabKeyboardFocus();
        // A tap still opens the manual.
        click(BarPart::help);
        CHECK(helps == 2);
    }

    // SPACE plays (through the host's key handling); repeats are ignored.
    CHECK(key(juce::KeyPress(juce::KeyPress::spaceKey)));
    CHECK(count(sent, CommandType::transport) == 3);

    // The tempo keys (issue #373): Shift+= types + (Windows reports the key
    // '='): the 1.00 step, as - is; Shift+- (_) is the 0.10 step.
    REQUIRE(model.state().transport.tempo_bpm == 121.0);
    CHECK(key(juce::KeyPress('=', juce::ModifierKeys::shiftModifier, '+')));
    CHECK(model.state().transport.tempo_bpm == 122.0);
    host.bar.key_state_changed();
    CHECK(key(juce::KeyPress('-', juce::ModifierKeys::shiftModifier, '_')));
    CHECK(std::abs(model.state().transport.tempo_bpm - 121.9) < 1e-9);
    host.bar.key_state_changed();
    CHECK(key(juce::KeyPress('-', {}, '-')));
    CHECK(std::abs(model.state().transport.tempo_bpm - 120.9) < 1e-9);
    host.bar.key_state_changed();

    {
        // A tap on the tempo types: the capture holds the keys meanwhile, so
        // the instrument keys don't play; Enter sets it and hands them back.
        click(BarPart::tempo);
        CHECK(host.bar.typing());
        CHECK(juce::Component::getCurrentlyFocusedComponent() != &host);
        const auto played_before = played.size();
        down.insert('9');
        CHECK(peer->handleKeyPress(juce::KeyPress('9', {}, '9')));
        CHECK(peer->handleKeyPress(juce::KeyPress('8', {}, '8')));
        CHECK(peer->handleKeyPress(juce::KeyPress('A', {}, 'a'))); // refused, and not played
        CHECK(played.size() == played_before);
        // Alt+Enter is not the capture's (issue #99): it goes on to the frame
        // (here the host, which leaves it), and the typing goes on.
        CHECK_FALSE(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::returnKey, juce::ModifierKeys::altModifier, 0)));
        CHECK(host.bar.typing());
        // Alt+F4 too (issue #374): the window's close, through the capture.
        CHECK_FALSE(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::F4Key, juce::ModifierKeys::altModifier, 0)));
        CHECK(host.bar.typing());
        CHECK(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::returnKey)));
        CHECK_FALSE(host.bar.typing());
        CHECK(model.state().transport.tempo_bpm == 98.0);
        CHECK(sent.back().type == CommandType::set_tempo);
        CHECK(juce::Component::getCurrentlyFocusedComponent() == &host);

        // Esc keeps the old tempo.
        click(BarPart::tempo);
        CHECK(peer->handleKeyPress(juce::KeyPress('5', {}, '5')));
        CHECK(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::escapeKey)));
        CHECK(model.state().transport.tempo_bpm == 98.0);
        CHECK(juce::Component::getCurrentlyFocusedComponent() == &host);

        // The instrument keys play again at once: A is C3 (60).
        down.clear();
        down.insert('A');
        CHECK(peer->handleKeyPress(juce::KeyPress('A')));
        bool c4 = false;
        for (const auto& c : played) {
            c4 = c4 || (c.type == CommandType::note_on && c.payload.note_on.note == 60);
        }
        CHECK(c4);
    }

    // MIDI learn: a tap picks the part instead of acting; the next MIDI
    // control is the binding.
    host.bar.set_learn(true);
    const auto transports = count(sent, CommandType::transport);
    click(BarPart::play);
    CHECK(count(sent, CommandType::transport) == transports);
    CHECK(host.bar.learn().target() == "play");
    const auto learned = host.bar.learn().take(pun::engine::ControlEvent::press("midi:ch1:note:36", 1.0f));
    REQUIRE(learned.has_value());
    CHECK(learned->app == "play");
    // The Q tile is learnable: a tap picks `launch_q` and changes nothing.
    click(BarPart::launch_q);
    CHECK(host.bar.learn().target() == "launch_q");
    CHECK(engine.launch_quantize() == pun::engine::LaunchQuantize::bar);
    // Esc leaves learn mode.
    CHECK(key(juce::KeyPress(juce::KeyPress::escapeKey)));
    CHECK_FALSE(host.bar.learn().on());

    // A message shows, and the next action clears it.
    host.bar.post_message("TEST", pun::ui::MessageKind::info);
    CHECK(host.bar.message().shown());
    click(BarPart::tap);
    CHECK_FALSE(host.bar.message().shown());

    down.clear();
    window.removeFromDesktop();
}
