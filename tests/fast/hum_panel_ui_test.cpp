// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// HUM TO CLIP through a real window (issue #356, ADR 0375): TO CLIP in SHAPE
// asks for the preview on the sound shown; SCALE, OCT and STRENGTH change
// the notes and are written to the settings file; AGAIN writes no clip (and
// records again where it can); KEEP makes the CLIP BAR's clip; a learned
// control and learn mode. Nothing takes the keyboard focus.

#include "HumPanel.h"
#include "Shape.h"
#include "ShapeControls.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"
#include "support/temp_path.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

using pun::app::HumPanel;
using pun::app::ShapeComponent;
using pun::ui::ShapeCtl;

TEST_CASE("hum panel ui: TO CLIP, the choices, AGAIN, KEEP, learn", "[ui][hum][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    const auto melody = pun::ui::demo_hum_source(*pun::ui::parse_hum_demo("notes"));
    pun::engine::SamplerZone z;
    z.source = melody.sound;
    z.sample = z.source;
    REQUIRE(model.publish_zone(0, z));

    const auto folder = pun::test::unique_temp_path("hum-ui");
    const auto settings = folder / "hum-settings.txt";
    juce::Component window;
    ShapeComponent shape(model);
    HumPanel panel(model);
    panel.set_settings_file(settings);
    pun::ui::LearnSession learn;
    panel.set_learn(&learn);
    window.setSize(960, 372 + 444);
    shape.setBounds(0, 0, 960, 372);
    panel.setBounds(0, 372, 960, 444);
    window.addAndMakeVisible(shape);
    window.addChildComponent(panel);
    std::vector<juce::String> messages;
    panel.post_message = [&](const juce::String& text, pun::ui::MessageKind) { messages.push_back(text); };
    panel.on_open_changed = [&](bool open) { panel.setVisible(open); };
    std::optional<pun::ui::HumSourceOf> asked;
    shape.on_hum_to_clip = [&](const pun::engine::SamplerZone& zone, pun::engine::SoundSlot slot) {
        asked = pun::ui::hum_source_of(zone, slot, "T01 TAKE");
    };
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        shape.tick(model.update(now), now);
        panel.tick();
    };
    frame();
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, bool down) {
        time += 20;
        const auto mods = down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys();
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto click = [&](juce::Component& c) {
        REQUIRE(c.isShowing());
        CHECK_FALSE(c.getWantsKeyboardFocus());
        const auto at = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        time += 1000;
        mouse(at, true);
        mouse(at, false);
        frame();
    };
    const auto found = [&] {
        REQUIRE(pun::test::pump_messages_until(
            [&] {
                frame();
                return panel.preview().phase() == pun::ui::HumPhase::notes;
            },
            std::chrono::seconds(20)));
    };

    auto* to_clip = shape.controls().control(ShapeCtl::hum_to_clip);
    REQUIRE(to_clip != nullptr);
    CHECK_FALSE(to_clip->unavailable());
    click(*to_clip);
    REQUIRE(asked);
    REQUIRE(asked->source);
    panel.open(*asked->source);
    CHECK(panel.isVisible());
    CHECK(panel.again_button().detail() == "KEEPS NOTHING");
    found();
    REQUIRE(panel.preview().clip().notes.size() == 9);
    CHECK(panel.preview().clip().notes[0].pitch == 57);

    click(panel.oct_button(true));
    CHECK(panel.preview().clip().notes[0].pitch == 69);
    click(panel.scale_button(2)); // MINOR
    click(panel.root_button(9));  // A
    CHECK(panel.preview().choices().scale == pun::engine::HumScale::minor);
    CHECK(panel.preview().choices().root == 9);
    pun::engine::AppAction cc;
    cc.continuous = true;
    cc.value = 0.4f;
    panel.perform(pun::ui::HumCtl::strength, cc);
    CHECK(panel.preview().settings().strength == 0.4);
    CHECK(panel.preview().analyses() == 1);

    // AGAIN: no clip; the choices are in the file.
    click(panel.again_button());
    CHECK_FALSE(panel.is_open());
    CHECK_FALSE(panel.isVisible());
    CHECK(engine.clip_store().size() == 0);
    CHECK(messages.empty());
    {
        std::ifstream in(settings);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(pun::ui::parse_hum_choices(text) == panel.preview().choices());
        CHECK(text.find("scale=minor") != std::string::npos);
    }
    // With something to record again (issue #357), AGAIN does.
    int again = 0;
    panel.open(*asked->source, [&] { ++again; });
    CHECK(panel.again_button().detail() == "SING IT AGAIN");
    panel.again();
    CHECK(again == 1);
    panel.open(*asked->source, [&] { ++again; });
    panel.close(); // Esc: just closes
    CHECK(again == 1);

    // KEEP: the CLIP BAR's clip.
    panel.open(*asked->source);
    found();
    // Learn: a tap picks the part and doesn't act.
    learn.start();
    frame();
    click(panel.keep_button());
    CHECK(learn.marked() == "hum_keep");
    CHECK(panel.is_open());
    learn.stop();
    frame();
    click(panel.keep_button());
    CHECK_FALSE(panel.is_open());
    frame();
    REQUIRE(engine.clip_store().size() == 1);
    REQUIRE(model.clip(model.clip_bar().clip));
    CHECK(model.clip(model.clip_bar().clip)->name() == "T01 TAKE");
    CHECK(model.clip_bar().undo == 1);
    REQUIRE(messages.size() == 1);
    CHECK(messages[0].startsWith("HUM TO CLIP: "));

    // A press where it can't run still asks, so the reason can be said.
    asked.reset();
    REQUIRE(model.publish_zone(0, pun::ui::with_osc(z, pun::engine::SoundSlot::a)));
    frame();
    frame();
    pun::engine::AppAction press;
    press.name = "shape_hum_to_clip";
    press.pressed = true;
    shape.perform(press);
    REQUIRE(asked);
    CHECK_FALSE(asked->source);

    CHECK_FALSE(window.hasKeyboardFocus(true));
    window.removeFromDesktop();
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
}
