// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The VISUALS (issue #89) through a real window's peer: the VIS strip's
// parts change the settings (look, rate, intensity by segment, colour, CALM,
// ON), the GIF tile opens the picker, a pick of an unmade slot does nothing,
// MIDI learn picks a part instead of acting, DONE closes the strip; nothing
// takes the keyboard focus. Also the default GIF 01 decoded off the message
// thread and the CPU picture of the areas (what --snapshot shows).

#include "Visuals.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"
#include "support/temp_path.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

using pun::app::VisualsController;
namespace vis = pun::ui::visuals;
using P = vis::VisPart;

TEST_CASE("visuals ui: the VIS strip and the picker through a real window; GIF 01 decodes; no focus",
          "[ui][visuals][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    VisualsController::Options options;
    options.opengl = false; // the CPU path; no settings file: nothing kept
    VisualsController visuals(model, options);
    juce::String message;
    visuals.post_message = [&](const juce::String& t, pun::ui::MessageKind) { message = t; };

    // 1280 wide, 220 tall (a point another window covers is not the peer's).
    juce::Component window;
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    window.setBounds(area.getX(), area.getY() + area.getHeight() / 2 - 110, 1280, 220);
    window.addAndMakeVisible(visuals.left());
    window.addAndMakeVisible(visuals.right());
    window.addChildComponent(visuals.strip());
    window.addChildComponent(visuals.picker());
    visuals.set_layout({0, 48, 160, 172}, {1120, 48, 160, 172}, false, window.getLocalBounds(), 1190);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    const std::vector<VisualsController::Lane> lanes{{0, 0, 1, "KICK"}};
    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        (void)model.update(now);
        visuals.tick(now, {}, lanes);
        // Keep the window answering (Windows ghosts a window that does not
        // take its messages, and the clicks would land on the ghost).
        (void)pun::test::pump_messages_until([] { return false; }, std::chrono::milliseconds(5));
    };
    // GIF 01 decodes on the loader's thread and comes in on a tick.
    frame();
    REQUIRE(visuals.loader().wait_idle(5000));
    frame();
    REQUIRE(visuals.gif() != nullptr);
    CHECK(visuals.gif()->count() >= 2);
    CHECK(visuals.gif()->width <= 512);
    frame();

    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, juce::ModifierKeys mods) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto click = [&](juce::Component& c, juce::Point<int> at) {
        REQUIRE(c.isShowing());
        CHECK_FALSE(c.getWantsKeyboardFocus());
        const auto p = window.getLocalPoint(&c, at);
        // A new window takes a moment to be the one at its points.
        CHECK(pun::test::pump_messages_until([&] { return peer->contains(p, true); }, std::chrono::seconds(3)));
        time += 1000;
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };
    auto& strip = visuals.strip();
    const auto part = [&](P p) {
        const auto& r = strip.layout()[p];
        click(strip, {r.x + r.w / 2, r.y + r.h / 2});
    };

    visuals.open_strip(true);
    frame();
    REQUIRE(strip.isShowing());
    CHECK(strip.layout().compact);
    const auto& s = visuals.control().settings();
    part(P::look_crt);
    CHECK(s.look == vis::Look::crt); // stopped: at once
    part(P::rate_two);
    CHECK(s.rate == vis::Rate::two);
    {
        const auto seg = vis::intensity_segment(strip.layout(), 3);
        click(strip, {seg.x + seg.w / 2, seg.y + seg.h / 2});
        CHECK(s.intensity == 3);
    }
    part(P::colour_palette);
    CHECK(s.colour == vis::ColourSource::palette);
    part(P::calm);
    CHECK(s.calm);
    part(P::calm);
    CHECK_FALSE(s.calm);

    // The picker: GIF 02 is not made yet (a tap does nothing); GIF 01 stays.
    part(P::gif);
    REQUIRE(visuals.picker_open());
    REQUIRE(visuals.picker().rows().size() == 11); // 10 slots + LOAD GIF...
    CHECK(visuals.picker().rows()[0].current);
    CHECK_FALSE(visuals.picker().rows()[1].available);
    click(visuals.picker(), {40, vis::picker_row + 10});
    CHECK(visuals.picker_open());
    CHECK(s.slot == 0);
    click(visuals.picker(), {40, 10});
    CHECK_FALSE(visuals.picker_open());
    CHECK(s.slot == 0);

    // MIDI learn: a tap picks the part to learn and changes nothing.
    pun::ui::LearnSession learn;
    learn.start();
    visuals.set_learn(&learn);
    part(P::look_block);
    CHECK(learn.target() == "vis_look_block");
    CHECK(s.look == vis::Look::crt);
    learn.stop();

    // OFF and back; DONE closes the strip.
    part(P::on);
    CHECK_FALSE(s.on);
    part(P::on);
    CHECK(s.on);
    part(P::done);
    CHECK_FALSE(visuals.strip_open());
    CHECK_FALSE(strip.isVisible());

    // The CPU picture (no OpenGL): the areas draw the GIF through the mask.
    for (int i = 0; i < 5; ++i) {
        frame();
    }
    const auto image = visuals.left().createComponentSnapshot(visuals.left().getLocalBounds(), true, 1.0f,
                                                             juce::SoftwareImageType());
    CHECK(image.getWidth() == 160);
    INFO(message.toStdString());
    CHECK((message.isEmpty() || message == "GIF SLOWED")); // no refusal
    CHECK_FALSE(window.hasKeyboardFocus(true));
}

TEST_CASE("visuals ui: the choice is kept in the settings file and read back; a missing file falls back to GIF 01",
          "[ui][visuals]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    const juce::File dir(pun::test::unique_temp_path("visuals-settings").string());
    (void)dir.createDirectory();
    const auto file = dir.getChildFile("visuals.xml");
    const auto gif = dir.getChildFile("mine.gif");
    {
        juce::FileOutputStream out(gif);
        const auto bytes = pun::ui::gif::encode_for_tests(2, 2, {0x000000u, 0xffffffu}, {{{0, 1, 1, 0}}});
        out.write(bytes.data(), bytes.size());
    }
    VisualsController::Options options;
    options.opengl = false;
    options.settings_file = file;
    {
        VisualsController visuals(model, options);
        visuals.perform({vis::VisAction::Kind::look_set, static_cast<int>(vis::Look::block)}, true, 0.0f, 0.0);
        visuals.perform({vis::VisAction::Kind::intensity, 9}, true, 0.0f, 0.0);
        visuals.load_file(gif);
    } // saved on the way out
    REQUIRE(file.existsAsFile());
    {
        VisualsController visuals(model, options);
        const auto& s = visuals.control().settings();
        CHECK(s.look == vis::Look::block);
        CHECK(s.intensity == 9);
        CHECK(s.slot == -1);
        CHECK(juce::File(s.path) == gif);
        REQUIRE(visuals.control().loaded().size() == 1);
    }
    (void)gif.deleteFile();
    {
        VisualsController visuals(model, options);
        CHECK(visuals.control().settings().slot == 0); // the file went: GIF 01
        CHECK(visuals.control().loaded().empty());
    }
    (void)dir.deleteRecursively();
}
