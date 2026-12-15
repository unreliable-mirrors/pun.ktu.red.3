// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// MAPPINGS... and WHAT'S MAPPED? (issue #181, ADR 0206) through a real
// window's peer: the panel opens on the mapping (as the set menu's entry
// does) with the learned rows sorted and the defaults greyed apart; a tap on
// a row's FORGET removes that binding and the change is saved to the
// mapping file (a temp file, never the user's); CLEAR LEARNED arms on the
// first tap and clears on the second, keeping the defaults; RESET ALL's arm
// runs out after 3 s; Esc closes it. The learn strip's WHAT'S MAPPED? line
// with its FORGET tapped on the bar. Nothing but the panel takes the keys.

#include "MappingsPanel.h"
#include "TopBar.h"

#include "support/desktop_window.hpp"
#include "support/temp_path.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/platform/mapping_file.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <string>

using pun::app::MappingsPanel;
using pun::app::TopBarComponent;

namespace e = pun::engine;
namespace u = pun::ui;

TEST_CASE("mappings panel ui: open MAPPINGS, FORGET one row, CLEAR LEARNED; the learn strip's FORGET",
          "[ui][mappings][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });

    // The mapping the input manager would hold, saved to a temp file.
    const auto root = pun::test::unique_temp_path("mappings-ui");
    std::filesystem::create_directories(root);
    const juce::File file(juce::String((root / "input-mapping.json").wstring().c_str()));
    auto mapping = e::default_mapping();
    mapping.macro_jump = 0x3;
    mapping = u::learn_binding(mapping, "midi:ch1:note:48", "trackfx_fx1_on");
    mapping = u::learn_binding(mapping, "midi:ch1:cc:21", "trackfx_level", true);
    mapping = u::learn_binding(mapping, "midi:ch1:note:50", "play");
    REQUIRE(pun::platform::save_mapping_file(mapping, file));
    juce::String last_done;

    juce::Component window;
    TopBarComponent bar(model);
    MappingsPanel panel;
    bar.set_mapping(&mapping);
    panel.on_change = [&](e::Mapping m, const juce::String& done) {
        // As the frame's apply_mapping: the manager's mapping, saved.
        mapping = std::move(m);
        bar.set_mapping(&mapping);
        panel.set_mapping(&mapping);
        CHECK(pun::platform::save_mapping_file(mapping, file));
        last_done = done;
    };
    bool closed = false;
    panel.on_close = [&] { closed = true; };
    bar.on_open_mappings = [&] { panel.open(&mapping); };

    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    const int w = std::min(1400, area.getWidth());
    const int h = std::min(860, area.getHeight());
    window.setOpaque(true);
    window.setBounds(area.getX(), area.getY(), w, h);
    bar.setBounds(0, 0, w, 48);
    panel.setBounds(0, 48, w, h - 48);
    window.addAndMakeVisible(bar);
    window.addChildComponent(panel);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 1000.0;
    const auto frame = [&] {
        now += 16.0;
        bar.tick(model.update(now), now);
        panel.tick(now);
    };
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto tap_at = [&](juce::Component& c, juce::Point<int> local) {
        REQUIRE(c.isShowing());
        const auto p = window.getLocalPoint(&c, local).toFloat();
        time += 1000; // never a double-click
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p,
                              juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p, juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                              time + 30);
        frame();
    };
    frame();

    // MAPPINGS... opens the panel: three learned rows, MIDI notes first by
    // number, then the CC; the defaults apart, greyed.
    REQUIRE(bar.on_open_mappings);
    bar.on_open_mappings();
    frame();
    REQUIRE(panel.isShowing());
    REQUIRE(panel.list().learned.size() == 3);
    CHECK(panel.list().learned[0].control_text == "C2 CH1");
    CHECK(panel.list().learned[0].action_text == "TRACK FX SLOT 1 ON");
    CHECK(panel.list().learned[1].control_text == "D2 CH1");
    CHECK(panel.list().learned[2].control_text == "CC 21 CH1");
    CHECK(panel.list().defaults.size() == e::default_mapping().bindings.size());
    CHECK(panel.max_scroll() > 0); // the defaults make it scroll

    // FORGET on C2's row: gone, saved; the others stay.
    const auto forget = panel.forget_bounds(0);
    REQUIRE_FALSE(forget.isEmpty());
    CHECK(forget.getHeight() >= 44);
    tap_at(panel, forget.getCentre());
    REQUIRE(panel.list().learned.size() == 2);
    CHECK(panel.list().learned[0].control_text == "D2 CH1");
    CHECK(u::find_control(mapping, "midi:ch1:note:48").kind == u::ControlInfo::Kind::plays_notes);
    CHECK(last_done.startsWith("FORGOT C2 CH1"));
    {
        const auto loaded = pun::platform::load_mapping_file(file);
        REQUIRE(loaded.mapping);
        CHECK(u::learned_count(*loaded.mapping) == 2);
    }

    // RESET ALL arms on the first tap; the arm runs out after 3 s.
    tap_at(panel, panel.button_bounds(MappingsPanel::Button::reset).getCentre());
    CHECK(panel.armed(MappingsPanel::Button::reset));
    CHECK(u::learned_count(mapping) == 2);
    now += MappingsPanel::arm_ms;
    frame();
    CHECK_FALSE(panel.armed(MappingsPanel::Button::reset));

    // CLEAR LEARNED: armed, then cleared; the defaults and PICKUP / JUMP kept.
    const auto clear = panel.button_bounds(MappingsPanel::Button::clear);
    CHECK(clear.getHeight() >= 44);
    tap_at(panel, clear.getCentre());
    CHECK(panel.armed(MappingsPanel::Button::clear));
    CHECK(u::learned_count(mapping) == 2);
    tap_at(panel, clear.getCentre());
    CHECK_FALSE(panel.armed(MappingsPanel::Button::clear));
    CHECK(u::learned_count(mapping) == 0);
    CHECK(panel.list().learned.empty());
    CHECK(mapping.bindings == e::default_mapping().bindings);
    CHECK(mapping.macro_jump == 0x3);
    CHECK(last_done == "CLEARED 2 LEARNED BINDINGS");
    {
        const auto loaded = pun::platform::load_mapping_file(file);
        REQUIRE(loaded.mapping);
        CHECK(u::learned_count(*loaded.mapping) == 0);
        CHECK(loaded.mapping->macro_jump == 0x3);
    }

    // Esc closes it (the panel has the keys while open).
    CHECK(panel.getWantsKeyboardFocus());
    // Alt+Enter and Alt+F4 are the window's (issue #374): not the panel's.
    CHECK_FALSE(panel.keyPressed(juce::KeyPress(juce::KeyPress::returnKey, juce::ModifierKeys::altModifier, 0)));
    CHECK_FALSE(panel.keyPressed(juce::KeyPress(juce::KeyPress::F4Key, juce::ModifierKeys::altModifier, 0)));
    CHECK(panel.isVisible());
    CHECK(panel.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    CHECK(closed);
    CHECK_FALSE(panel.isVisible());

    // The learn strip: WHAT'S MAPPED?'s line with FORGET, tapped on the bar.
    mapping = u::learn_binding(mapping, "midi:ch1:note:48", "trackfx_fx1_on");
    bar.set_mapping(&mapping);
    bar.set_learn(true);
    frame();
    const auto info = u::find_control(mapping, "midi:ch1:note:48");
    bool forgot = false;
    bar.show_learn_note("WHAT'S MAPPED?", juce::String(juce::CharPointer_UTF8(info.line.c_str())), "FORGET",
                        [&] {
                            mapping = u::forget_control(mapping, info.control);
                            forgot = true;
                        },
                        4000.0);
    frame();
    CHECK(bar.learn_note_shown());
    CHECK(bar.learn_note().startsWith("C2 (CH1)"));
    CHECK(bar.learn_note_button() == "FORGET");
    auto& message = bar.tile(u::BarPart::message);
    const auto range = bar.learn_note_button_range();
    REQUIRE_FALSE(range.isEmpty());
    tap_at(message, {range.getStart() + range.getLength() / 2, message.getHeight() / 2});
    CHECK(forgot);
    CHECK(u::learned_count(mapping) == 0);
    CHECK_FALSE(bar.learn_note_shown());
    // A note runs out; picking a part hides one.
    bar.show_learn_note({}, "KEY M NOT MAPPED", {}, nullptr, 100.0);
    frame();
    CHECK(bar.learn_note_shown());
    bar.learn().select("play");
    CHECK_FALSE(bar.learn_note_shown());
    bar.learn().select("");
    now += 200.0;
    frame();
    CHECK_FALSE(bar.learn_note_shown());

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}
