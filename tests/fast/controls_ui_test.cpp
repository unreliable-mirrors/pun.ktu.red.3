// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The control primitives as JUCE components (issue #77): every state draws
// differently, and no control ever takes keyboard focus, so the instrument
// keys keep playing whatever the mouse (or a finger) touched. The focus
// test clicks, drags and touches every control of the gallery through a
// window's peer (a headless one, issue #173: the focus is JUCE's, and the OS
// can't withhold it), then presses a key through the same peer and checks
// the keyboard source played it. Links JUCE (ui_controls, platform).

#include "ControlGallery.h"
#include "Controls.h"
#include "Theme.h"

#include "support/desktop_window.hpp"
#include "support/headless_window.hpp"
#include "support/pump_messages.hpp"
#include "support/ui_clock.hpp"

#include <pun/engine/input_mapping.hpp>
#include <pun/platform/computer_keyboard_source.hpp>
#include <pun/platform/input_manager.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <chrono>
#include <functional>
#include <set>
#include <typeinfo>
#include <vector>

using pun::app::ChoiceTile;
using pun::app::ControlGallery;
using pun::app::DeleteButton;
using pun::app::OnSquare;
using pun::app::SliderKnob;
using pun::app::TargetTile;
using pun::app::TileKnob;
using pun::engine::Command;
using pun::engine::CommandType;
using pun::platform::ComputerKeyboardSource;
using pun::platform::InputManager;

namespace {

pun::ui::ValueSpec percent()
{
    pun::ui::ValueSpec s;
    s.min = 0.0f;
    s.max = 100.0f;
    s.def = 50.0f;
    s.decimals = 1;
    s.unit = "%";
    return s;
}

juce::Image render(juce::Component& c, int w, int h)
{
    c.setSize(w, h);
    juce::Image image(juce::Image::RGB, w, h, true);
    juce::Graphics g(image);
    c.paintEntireComponent(g, true);
    return image;
}

int differing_pixels(const juce::Image& a, const juce::Image& b)
{
    int n = 0;
    for (int y = 0; y < a.getHeight(); ++y) {
        for (int x = 0; x < a.getWidth(); ++x) {
            n += a.getPixelAt(x, y) != b.getPixelAt(x, y) ? 1 : 0;
        }
    }
    return n;
}

// Renders a fresh control in its base state and in each varied state; every
// variant must differ from the base and from the others.
template <typename T, typename Make>
void check_states_differ(Make make, const std::vector<std::function<void(T&)>>& states, int w, int h)
{
    std::vector<juce::Image> images;
    {
        auto c = make();
        images.push_back(render(*c, w, h));
    }
    for (const auto& apply : states) {
        auto c = make();
        apply(*c);
        images.push_back(render(*c, w, h));
    }
    for (std::size_t i = 0; i < images.size(); ++i) {
        for (std::size_t j = i + 1; j < images.size(); ++j) {
            INFO("state " << i << " vs state " << j);
            CHECK(differing_pixels(images[i], images[j]) > 10);
        }
    }
}

// Every component in the tree.
void for_each_component(juce::Component& c, const std::function<void(juce::Component&)>& f)
{
    f(c);
    for (auto* child : c.getChildren()) {
        for_each_component(*child, f);
    }
}

} // namespace

TEST_CASE("controls: every primitive draws each of its states differently", "[ui][controls]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;

    check_states_differ([] { return std::make_unique<TileKnob>("Cutoff", percent(), 62.0f); },
                        std::vector<std::function<void(TileKnob&)>>{
                            [](TileKnob& k) { k.set_value(20.0f); },
                            [](TileKnob& k) { k.set_dim(true); },
                            [](TileKnob& k) { k.set_force_dragging(true); },
                            [](TileKnob& k) {
                                pun::ui::ModBracket b;
                                b.span = pun::ui::mod_span(0.62f, 0.2f, pun::ui::Polarity::bipolar);
                                b.tag = "M1";
                                k.set_modulation({b}, 0.7f);
                            },
                            [](TileKnob& k) {
                                pun::ui::ModBracket b;
                                b.span = pun::ui::mod_span(0.62f, 0.6f, pun::ui::Polarity::unipolar); // MAX
                                b.on = false;                                                      // dashed
                                b.tag = "M1";
                                k.set_modulation({b}, 1.0f);
                            },
                            [](TileKnob& k) { k.set_learn({pun::ui::LearnMode::follows, "K1"}); },
                            [](TileKnob& k) { k.set_learn({pun::ui::LearnMode::pinned, "K1"}); },
                            [](TileKnob& k) { k.set_unavailable("NEEDS 4 OUTS"); },
                        },
                        64, 112);

    check_states_differ(
        [] { return std::make_unique<SliderKnob>("Level", percent(), 40.0f, SliderKnob::Orientation::horizontal); },
        std::vector<std::function<void(SliderKnob&)>>{
            [](SliderKnob& k) { k.set_force_dragging(true); },
            [](SliderKnob& k) { k.set_notch(0.8f); },
            [](SliderKnob& k) {
                pun::ui::ModBracket b;
                b.span = pun::ui::mod_span(0.4f, 0.2f, pun::ui::Polarity::bipolar);
                b.tag = "M2";
                k.set_modulation({b}, 0.5f);
            },
            [](SliderKnob& k) { k.set_unavailable("NEEDS 4 OUTS"); },
        },
        220, 48);

    check_states_differ([] { return std::make_unique<ChoiceTile>("Mode", juce::StringArray{"UP", "DOWN"}, 0); },
                        std::vector<std::function<void(ChoiceTile&)>>{
                            [](ChoiceTile& c) { c.set_index(1); },
                            [](ChoiceTile& c) { c.set_active(true); },
                            [](ChoiceTile& c) { c.set_dim(true); },
                            [](ChoiceTile& c) { c.set_unavailable("NEEDS LOOP"); },
                        },
                        104, 64);

    check_states_differ([] { return std::make_unique<OnSquare>(true); },
                        std::vector<std::function<void(OnSquare&)>>{
                            [](OnSquare& s) { s.set_on(false); },
                            [](OnSquare& s) { s.set_unavailable("NEEDS 4 OUTS"); },
                        },
                        44, 44);

    check_states_differ([] { return std::make_unique<DeleteButton>(); },
                        std::vector<std::function<void(DeleteButton&)>>{[](DeleteButton& d) { d.arm(); }}, 88, 44);

    check_states_differ([] { return std::make_unique<TargetTile>("ARP", "UP-DN 1/16"); },
                        std::vector<std::function<void(TargetTile&)>>{[](TargetTile& t) { t.set_selected(true); },
                                                                      [](TargetTile& t) { t.set_dim(true); }},
                        220, 72);
}

TEST_CASE("controls: no primitive wants keyboard focus or grabs it on a click", "[ui][controls][focus]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    ControlGallery gallery;
    int checked = 0;
    for (int i = 0; i < gallery.control_count(); ++i) {
        for_each_component(gallery.control(i), [&](juce::Component& c) {
            INFO("control " << i << " " << typeid(c).name());
            CHECK_FALSE(c.getWantsKeyboardFocus());
            CHECK_FALSE(c.getMouseClickGrabsKeyboardFocus());
            ++checked;
        });
    }
    CHECK(gallery.control_count() >= 30);
    CHECK(checked > gallery.control_count()); // the edit strip's buttons too
}

TEST_CASE("controls: clicking, dragging or touching a control leaves keyboard focus alone; the keys keep playing",
          "[ui][controls][focus]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;

    // The gallery in a window, holding keyboard focus like the frame.
    pun::test::HeadlessWindow window;
    ControlGallery gallery;
    window.setSize(gallery.getWidth(), gallery.getHeight());
    window.addAndMakeVisible(gallery);
    window.show();
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    // The window's keyboard source, as in the app.
    std::vector<Command> commands;
    std::set<int> down;
    InputManager manager{[&commands](const Command& c) {
        commands.push_back(c);
        return true;
    }};
    ComputerKeyboardSource::Hooks hooks;
    hooks.is_key_down = [&down](int code) { return down.count(code) > 0; };
    hooks.app_in_foreground = [] { return true; };
    manager.register_factory("keyboard",
                             [&gallery, hooks] { return std::make_unique<ComputerKeyboardSource>(&gallery, hooks); });
    REQUIRE(manager.add_source("keyboard") != nullptr);

    // The headless peer is the focused window: no OS focus to wait for.
    gallery.grabKeyboardFocus();
    REQUIRE(gallery.hasKeyboardFocus(false));
    juce::Component* const before = juce::Component::getCurrentlyFocusedComponent();

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto gesture = [&](juce::Component& c, juce::MouseInputSource::InputSourceType type, juce::Point<float> move) {
        const auto at = window.getLocalPoint(&c, c.getLocalBounds().getCentre()).toFloat();
        const auto pressed = juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier);
        time += 1000; // far apart: no double-clicks
        peer->handleMouseEvent(type, at, pressed, juce::MouseInputSource::defaultPressure,
                               juce::MouseInputSource::defaultOrientation, time);
        peer->handleMouseEvent(type, at + move * 0.5f, pressed, juce::MouseInputSource::defaultPressure,
                               juce::MouseInputSource::defaultOrientation, time + 10);
        peer->handleMouseEvent(type, at + move, pressed, juce::MouseInputSource::defaultPressure,
                               juce::MouseInputSource::defaultOrientation, time + 20);
        peer->handleMouseEvent(type, at + move, juce::ModifierKeys(), juce::MouseInputSource::defaultPressure,
                               juce::MouseInputSource::defaultOrientation, time + 30);
    };

    // A drag on the first tile knob reaches it (the events are real).
    auto* knob = dynamic_cast<TileKnob*>(&gallery.control(0));
    REQUIRE(knob != nullptr);
    const float value_before = knob->value();
    gesture(*knob, juce::MouseInputSource::InputSourceType::mouse, {0.0f, -40.0f});
    CHECK(knob->value() > value_before);

    // Every control: a click, a drag and a touch; focus stays put.
    for (int i = 0; i < gallery.control_count(); ++i) {
        auto& c = gallery.control(i);
        if (!c.isShowing()) {
            continue;
        }
        INFO("control " << i << " " << typeid(c).name());
        gesture(c, juce::MouseInputSource::InputSourceType::mouse, {});
        CHECK(juce::Component::getCurrentlyFocusedComponent() == before);
        gesture(c, juce::MouseInputSource::InputSourceType::mouse, {0.0f, -30.0f});
        CHECK(juce::Component::getCurrentlyFocusedComponent() == before);
        gesture(c, juce::MouseInputSource::InputSourceType::touch, {0.0f, 0.0f});
        CHECK(juce::Component::getCurrentlyFocusedComponent() == before);
        CHECK_FALSE(c.hasKeyboardFocus(true));
    }

    // The instrument keys still play: A is C4 in the default layout.
    down.insert('A');
    CHECK(peer->handleKeyPress(juce::KeyPress('A')));
    std::vector<int> notes;
    for (const auto& c : commands) {
        if (c.type == CommandType::note_on) {
            notes.push_back(c.payload.note_on.note);
        }
    }
    CHECK(notes == std::vector<int>{60});

    // The test can see a theft: a stock JUCE button does take focus on a click.
    {
        juce::TextButton thief("THIEF");
        gallery.addAndMakeVisible(thief);
        thief.setBounds(0, 0, 60, 30);
        gesture(thief, juce::MouseInputSource::InputSourceType::mouse, {});
        CHECK(juce::Component::getCurrentlyFocusedComponent() == &thief);
        gallery.removeChildComponent(&thief);
    }

    down.clear();
    window.removeFromDesktop();
}

TEST_CASE("theme: the UI type is the bundled OCR A, loaded from the exe's data (issue #91)", "[ui][theme]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;

    CHECK(pun::app::theme::type_family() == "OCR A (bundled)");
    const juce::Font font = pun::app::theme::font(20.0f);
    REQUIRE(font.getTypefacePtr() != nullptr);
    CHECK(font.getTypefacePtr()->getName() == "OCR A");
    CHECK(font.getHeight() == 20.0f);
    // Monospaced: every glyph the same advance.
    juce::GlyphArrangement a;
    a.addLineOfText(font, "il", 0.0f, 0.0f);
    juce::GlyphArrangement b;
    b.addLineOfText(font, "WM", 0.0f, 0.0f);
    CHECK(a.getBoundingBox(0, -1, false).getWidth() == b.getBoundingBox(0, -1, false).getWidth());
}

// Issue #166: a long press is timed by the UI clock, which the tests drive
// (support/ui_clock.hpp). A release after a long stall of the machine is
// still a tap when the clock didn't move; a press held while the clock passes
// 500 ms is a long press, from the control's own timer.
TEST_CASE("controls: a long press is timed by the UI clock, not the machine's", "[ui][controls][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    juce::Component window;
    TargetTile tile("TILE", "DETAIL");
    int taps = 0;
    int edits = 0;
    tile.on_tap = [&] { ++taps; };
    tile.on_edit = [&] { ++edits; };
    window.setOpaque(true);
    window.setSize(200, 120);
    tile.setBounds(0, 0, 200, 120);
    window.addAndMakeVisible(tile);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](bool down) {
        time += 1000; // never a double-click
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, {100.0f, 60.0f},
                              down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };

    // 700 ms of real time between the press and the release, the timer
    // running meanwhile: a tap.
    mouse(true);
    (void)pun::test::pump_messages_until([] { return false; }, std::chrono::milliseconds(700));
    mouse(false);
    CHECK(taps == 1);
    CHECK(edits == 0);

    // Held while the clock passes 500 ms: the timer opens the edit, once,
    // before the release; the release is not a tap.
    mouse(true);
    pun::test::advance_ui_clock(499.0);
    CHECK_FALSE(pun::test::pump_messages_until([&] { return edits > 0; }, std::chrono::milliseconds(100)));
    pun::test::advance_ui_clock(2.0);
    CHECK(pun::test::pump_messages_until([&] { return edits > 0; }, std::chrono::seconds(10)));
    mouse(false);
    CHECK(edits == 1);
    CHECK(taps == 1);
    window.removeFromDesktop();
}
