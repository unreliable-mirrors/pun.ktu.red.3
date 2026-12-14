// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The HUM panel through a real window (issues #356, #360; ADR 0375, 0385):
// HUM on the CLIP BAR, at every height, and a learned clip_hum open it on the
// selected track's sound, or with the reason it can't be read; SCALE, OCT and STRENGTH change
// the notes and are written to the settings file; AGAIN writes no clip (and
// records again where it can); KEEP makes the CLIP BAR's clip; a learned
// control and learn mode. SING (issue #357) with a
// made-up voice on the engine's inputs. Nothing takes the keyboard focus.

#include "ClipBar.h"
#include "HumPanel.h"
#include "SoundIn.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"
#include "support/temp_path.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using pun::app::ClipBarComponent;
using pun::app::ClipPart;
using pun::app::HumPanel;

TEST_CASE("hum panel ui: HUM on the CLIP BAR, FROM, the choices, AGAIN, KEEP, learn", "[ui][hum][desktop]")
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
    ClipBarComponent bar(model);
    HumPanel panel(model);
    panel.set_settings_file(settings);
    pun::ui::LearnSession learn;
    panel.set_learn(&learn);
    // 1280's CLIP BAR under the panel.
    window.setSize(1096, 444 + 220);
    panel.setBounds(0, 0, 960, 444);
    bar.setBounds(0, 444, 1096, 220);
    window.addAndMakeVisible(bar);
    window.addChildComponent(panel);
    std::vector<juce::String> messages;
    panel.post_message = [&](const juce::String& text, pun::ui::MessageKind) { messages.push_back(text); };
    panel.on_open_changed = [&](bool open) {
        panel.setVisible(open);
        bar.set_hum_open(open);
    };
    // As the frame does both.
    panel.track_sound = [&] {
        const auto& s = model.shape();
        const std::string label = "T0" + std::to_string(s.track + 1);
        return pun::ui::HumTrackSound{s.track, label,
                                      pun::ui::hum_source_of(s.has_zone ? s.zone : pun::engine::SamplerZone{},
                                                             pun::engine::SoundSlot::a, label + " TAKE")};
    };
    bar.on_hum = [&] { panel.is_open() ? panel.close() : panel.open_track_sound(); };
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        bar.tick(model.update(now), now);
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

    // The key at every height opens the panel on track 1's sound; again
    // closes it.
    auto* hum_key = bar.part(ClipPart::Kind::hum);
    REQUIRE(hum_key != nullptr);
    using pun::ui::BottomHeight;
    for (const auto height : {BottomHeight::folded, BottomHeight::grown, BottomHeight::normal}) {
        INFO(static_cast<int>(height));
        const int h = static_cast<int>(height);
        window.setSize(1096, 444 + h);
        bar.setBounds(0, 444, 1096, h);
        bar.set_height(height);
        frame();
        CHECK(hum_key->getWidth() >= 44);
        CHECK(hum_key->getHeight() >= 44);
        click(*hum_key);
        CHECK(panel.isVisible());
        CHECK(panel.preview().source().name == "T01 TAKE");
        if (height != BottomHeight::normal) {
            click(*hum_key);
            CHECK_FALSE(panel.is_open());
        }
    }
    CHECK(engine.clip_store().size() == 0);
    CHECK(panel.track_sound_button().selected());
    CHECK(panel.track_sound_button().detail() == "T01");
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
    const auto analyses = panel.preview().analyses();

    // Another track selected: the notes stay, FROM says what a tap does; a
    // track without a recording can't take them away.
    REQUIRE(model.publish_zone(1, z));
    REQUIRE(model.publish_zone(2, pun::ui::with_osc(pun::engine::SamplerZone{}, pun::engine::SoundSlot::a)));
    model.select_track(1);
    frame();
    frame();
    CHECK(panel.preview().phase() == pun::ui::HumPhase::notes);
    CHECK(panel.preview().read_track() == std::size_t{0});
    CHECK(panel.from_note().startsWith("T02 IS SELECTED: TAP"));
    model.select_track(2);
    frame();
    frame();
    CHECK(panel.from_note().contains("OSCILLATOR"));
    click(panel.track_sound_button());
    CHECK(panel.preview().phase() == pun::ui::HumPhase::notes);
    REQUIRE(messages.size() == 1);
    CHECK(messages[0].contains("OSCILLATOR"));
    messages.clear();
    CHECK(panel.preview().analyses() == analyses);
    model.select_track(1);
    frame();
    frame();
    click(panel.track_sound_button());
    CHECK(panel.preview().read_track() == std::size_t{1});
    CHECK(panel.from_note().isEmpty());
    found();

    // Opened where there is nothing to read: the reason; it follows to a
    // track that has a recording.
    click(*hum_key);
    CHECK_FALSE(panel.is_open());
    model.select_track(2);
    frame();
    frame();
    bar.perform(*pun::ui::parse_clip_bar_action("clip_hum"), true); // learned
    frame();
    CHECK(panel.isVisible());
    CHECK(panel.preview().phase() == pun::ui::HumPhase::nothing);
    CHECK(panel.preview().reason() == "AN OSCILLATOR HAS NO RECORDING TO FIND NOTES IN");
    CHECK_FALSE(panel.track_sound_button().selected());
    model.select_track(3); // nothing loaded
    frame();
    frame();
    CHECK(panel.preview().phase() == pun::ui::HumPhase::nothing);
    CHECK(panel.preview().reason() == "THERE IS NO SOUND HERE YET");
    model.select_track(0);
    frame();
    frame();
    CHECK(panel.preview().read_track() == std::size_t{0});
    found();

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
    const auto take = *panel.track_sound().from.source;
    panel.open(take, [&] { ++again; });
    CHECK(panel.again_button().detail() == "SING IT AGAIN");
    panel.again();
    CHECK(again == 1);
    panel.open(take, [&] { ++again; });
    panel.close(); // Esc: just closes
    CHECK(again == 1);

    // KEEP: the CLIP BAR's clip.
    click(*hum_key);
    found();
    // Learn: a tap picks the part and doesn't act.
    bar.set_learn(&learn);
    learn.start();
    frame();
    click(*hum_key);
    CHECK(learn.marked() == "clip_hum");
    click(panel.track_sound_button());
    CHECK(learn.marked() == "hum_track_sound");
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

    CHECK_FALSE(window.hasKeyboardFocus(true));
    window.removeFromDesktop();
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
}

TEST_CASE("hum panel ui: SING records, finds the notes, AGAIN, cancel, no input, the last FROM, the empty track's key",
          "[ui][hum][sing][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    REQUIRE(model.set_track_source(0, pun::engine::TrackSource::stereo(0)));
    const auto voice = pun::ui::demo_hum_source(*pun::ui::parse_hum_demo("notes")); // 2 bars at 120

    const auto folder = pun::test::unique_temp_path("hum-sing-ui");
    const auto settings = folder / "hum-settings.txt";
    juce::Component window;
    pun::app::RecentSoundsComponent recent; // the bottom row of a track with nothing loaded
    auto panel = std::make_unique<HumPanel>(model);
    pun::ui::LearnSession learn;
    std::vector<juce::String> messages;
    int settings_opened = 0;
    const auto set_up = [&] {
        panel->set_settings_file(settings);
        panel->set_learn(&learn);
        panel->set_destination("T01", juce::Colours::orange);
        panel->setBounds(0, 0, 960, 444);
        window.addChildComponent(*panel);
        panel->post_message = [&](const juce::String& text, pun::ui::MessageKind) { messages.push_back(text); };
        panel->on_open_settings = [&] { ++settings_opened; };
        panel->on_open_changed = [&](bool open) {
            panel->setVisible(open);
            recent.set_hum_open(open);
        };
        panel->track_sound = [&] {
            const auto& s = model.shape();
            return pun::ui::HumTrackSound{s.track, "T01",
                                          pun::ui::hum_source_of(s.has_zone ? s.zone : pun::engine::SamplerZone{},
                                                                 pun::engine::SoundSlot::a, "T01 TAKE")};
        };
    };
    window.setSize(960, 444 + 220);
    recent.setBounds(0, 444, 960, 220);
    recent.set_learn(&learn);
    recent.on_hum = [&] { panel->is_open() ? panel->close() : panel->open_last(); };
    window.addAndMakeVisible(recent);
    set_up();
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    // A frame: 960 frames of the engine with the voice on its inputs from
    // bar `sung_from` on, then the view model and the panel.
    std::int64_t now = 0;
    std::int64_t sung_from = -1;
    const auto frame = [&] {
        std::vector<float> in(480), l(480), r(480);
        for (int k = 0; k < 2; ++k) {
            for (std::size_t i = 0; i < in.size(); ++i) {
                const std::int64_t f = now + static_cast<std::int64_t>(i) - sung_from;
                in[i] = sung_from >= 0 && f >= 0 && f < voice.sound->frames() ? voice.sound->channel(0)[f] : 0.0f;
            }
            const float* inputs[] = {in.data(), in.data()};
            float* outputs[] = {l.data(), r.data()};
            engine.render(inputs, 2, outputs, 2, 480);
            now += 480;
        }
        (void)model.update(static_cast<double>(now) / 48.0);
        panel->tick();
        recent.tick(static_cast<double>(now) / 48.0, 0);
    };
    const auto run_to = [&](std::int64_t at) {
        while (now < at) {
            frame();
        }
    };
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto click = [&](juce::Component& c) {
        REQUIRE(c.isShowing());
        CHECK_FALSE(c.getWantsKeyboardFocus());
        const auto at = window.getLocalPoint(&c, c.getLocalBounds().getCentre()).toFloat();
        time += 1000;
        for (const bool down : {true, false}) {
            time += 20;
            pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at,
                                  down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys(),
                                  juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                                  time);
        }
        frame();
    };

    // HUM on RECENT SOUNDS' strip opens the panel on SING, which doesn't
    // record by itself; without a device it says so, with the way there.
    frame();
    auto& key = recent.part(pun::app::RecentSoundsComponent::hum);
    learn.start();
    frame();
    click(key);
    CHECK(learn.marked() == "clip_hum");
    CHECK_FALSE(panel->is_open());
    learn.stop();
    frame();
    click(key);
    REQUIRE(panel->isVisible());
    CHECK(panel->preview().phase() == pun::ui::HumPhase::sing);
    CHECK(panel->sing_button().selected());
    REQUIRE(panel->sing_view().problem);
    click(panel->settings_button());
    CHECK(settings_opened == 1);
    click(panel->sing_button());
    CHECK_FALSE(panel->singer().active());
    model.report_input_channels(2);
    frame();
    CHECK_FALSE(panel->sing_view().problem);
    CHECK_FALSE(panel->settings_button().isVisible());
    CHECK_FALSE(panel->singer().active());
    CHECK(panel->from_note().contains("HEADPHONES"));
    CHECK_FALSE(panel->keep_button().selected());

    // 2 bars: the count-in, the recording, the notes.
    const auto revision = engine.set_revision();
    click(panel->bars_button(1));
    CHECK(panel->bars_button(1).selected());
    click(panel->sing_button());
    CHECK(panel->singer().phase() == pun::ui::SingPhase::waiting);
    CHECK(panel->sing_button().text() == "CANCEL");
    CHECK(now < 96000);
    sung_from = 2 * 96000;
    run_to(2 * 96000 + 9600);
    CHECK(panel->singer().phase() == pun::ui::SingPhase::recording);
    CHECK(panel->sing_view().bars_left == 2);
    const auto found = [&] {
        REQUIRE(pun::test::pump_messages_until(
            [&] {
                panel->tick();
                return panel->preview().phase() == pun::ui::HumPhase::notes;
            },
            std::chrono::seconds(20)));
    };
    run_to(4 * 96000 + 4800);
    CHECK_FALSE(panel->singer().active());
    found();
    CHECK(panel->preview().source().from == pun::ui::HumFrom::sing);
    REQUIRE(panel->preview().clip().notes.size() == 9);
    CHECK(panel->preview().clip().notes[0].start == 0);
    CHECK(panel->preview().clip().notes[0].pitch == 57);
    CHECK(panel->preview().clip().beats == 8);
    CHECK(panel->again_button().detail() == "SING IT AGAIN");

    // AGAIN records once more; SING while it does cancels; TRACK SOUND with
    // nothing loaded can't take a recording away.
    click(panel->again_button());
    CHECK(panel->isVisible());
    CHECK(panel->singer().phase() == pun::ui::SingPhase::waiting);
    click(panel->track_sound_button());
    CHECK(panel->singer().active());
    REQUIRE(messages.size() == 1);
    messages.clear();
    click(panel->sing_button());
    CHECK_FALSE(panel->singer().active());
    CHECK(panel->preview().phase() == pun::ui::HumPhase::sing);

    // Learned: the bars, SING (it opens the panel too).
    pun::engine::AppAction press;
    press.pressed = true;
    panel->perform(pun::ui::HumCtl::bars_1, press);
    CHECK(panel->preview().choices().bars == 1);
    panel->close();
    panel->perform(pun::ui::HumCtl::sing, press);
    CHECK(panel->isVisible());
    CHECK(panel->singer().active());
    panel->perform(pun::ui::HumCtl::sing, press);
    CHECK_FALSE(panel->singer().active());
    panel->perform(pun::ui::HumCtl::sing, press);
    learn.start();
    frame();
    click(panel->sing_button());
    CHECK(learn.marked() == "hum_sing");
    CHECK(panel->singer().active());
    click(panel->bars_button(3));
    CHECK(learn.marked() == "hum_bars_8");
    learn.stop();
    // Closed while it records: nothing comes of it.
    const auto bar_now = now / 96000;
    run_to((bar_now + 2) * 96000 + 9600);
    CHECK(panel->singer().phase() == pun::ui::SingPhase::recording);
    panel->close();
    CHECK_FALSE(panel->singer().active());
    run_to((bar_now + 5) * 96000);
    CHECK_FALSE(panel->is_open());
    CHECK(engine.set_revision() == revision);
    CHECK(engine.clip_store().size() == 0);

    // Another start of the app: the FROM and the bars as they were left.
    window.removeChildComponent(panel.get());
    panel = std::make_unique<HumPanel>(model);
    set_up();
    frame();
    click(key);
    CHECK(panel->preview().phase() == pun::ui::HumPhase::sing);
    CHECK(panel->bars_button(0).selected());
    click(panel->track_sound_button());
    CHECK(panel->preview().phase() == pun::ui::HumPhase::nothing);
    click(key);
    click(key);
    CHECK(panel->preview().phase() == pun::ui::HumPhase::nothing); // TRACK SOUND now

    // KEEP on the track with nothing loaded says what it takes to hear it.
    click(panel->sing_button());
    sung_from = (now / 96000 + 2) * 96000;
    run_to(sung_from + 96000 + 4800);
    found();
    click(panel->keep_button());
    CHECK(engine.clip_store().size() == 1);
    REQUIRE(messages.size() == 1);
    CHECK(messages[0].endsWith("LOAD A SOUND TO HEAR IT"));

    CHECK_FALSE(window.hasKeyboardFocus(true));
    window.removeFromDesktop();
    panel.reset();
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
}
