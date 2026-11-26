// The TOP BAR as JUCE components (issue #79): its parts never take keyboard
// focus; PLAY, TAP and CLICK reach the engine on the press; a typed tempo
// takes the keys only while typing and hands them back, so the instrument
// keys play right after; SPACE plays and stops; MIDI learn picks a part on
// a tap. Driven through a real window's peer, like the controls' test.

#include "TopBar.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/platform/computer_keyboard_source.hpp>
#include <pun/platform/input_manager.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <chrono>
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
          "[ui][topbar][focus][desktop]")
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
    juce::Component window;
    Host host(model);
    window.setSize(host.getWidth(), host.getHeight());
    window.addAndMakeVisible(host);
    pun::test::show_on_desktop(window);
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

    // Issue #166: until the focus has settled, not a fixed 100 ms.
    const bool os_focus = pun::test::take_keyboard_focus(host);
    juce::Component* const before = juce::Component::getCurrentlyFocusedComponent();
    if (!os_focus) {
        WARN("the OS did not give the test window focus; the typing part is skipped");
    }
    // A key as the frame gets it. Without the OS focus the peer would hand
    // it to the window, not the host (JUCE targets the focused component),
    // so it goes to the host directly: what is tested is the bar's
    // handling, not the OS focus (that is the typing part, which needs it).
    const auto key = [&](const juce::KeyPress& k) { return os_focus ? peer->handleKeyPress(k) : host.keyPressed(k); };

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto click = [&](BarPart part) {
        auto& t = host.bar.tile(part);
        REQUIRE(t.isShowing());
        const auto at = window.getLocalPoint(&t, t.getLocalBounds().getCentre()).toFloat();
        time += 1000;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at,
                              juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                              time);
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at, juce::ModifierKeys(),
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
    CHECK(juce::Component::getCurrentlyFocusedComponent() == before);

    // SPACE plays (through the host's key handling); repeats are ignored.
    CHECK(key(juce::KeyPress(juce::KeyPress::spaceKey)));
    CHECK(count(sent, CommandType::transport) == 3);

    // The typing part needs the OS focus now: another window (a shell
    // flyout, another process) may have taken it since (issue #166).
    const bool typing_focus = os_focus && pun::test::take_keyboard_focus(host);
    if (os_focus && !typing_focus) {
        WARN("another window took the OS focus and kept it; the typing part is skipped");
    }
    if (typing_focus) {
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
