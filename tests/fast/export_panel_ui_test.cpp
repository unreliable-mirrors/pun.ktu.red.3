// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The EXPORT panel (issue #160) through a real window's peer: EXPORT on the
// chain's line opens it, the choices are tapped and written to the settings
// file, FROM SEL / STEP are greyed without a selection, CHANGE picks the
// folder for the next export, RENDER fills with its progress and is greyed
// while it runs, and the done message names the file, which is there.
// MIDI learn picks RENDER. Nothing takes the keyboard focus.

#include "Chain.h"
#include "ExportPanel.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"
#include "support/temp_path.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <thread>

using pun::app::ChainComponent;
using pun::app::ChainPart;
using pun::app::ExportPanel;

TEST_CASE("export panel ui: EXPORT opens it, the choices, CHANGE, RENDER's progress and the done message",
          "[ui][export][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    std::vector<float> buffer(512);
    double now = 0.0;

    // Two scenes, a chain of 8 steps of 4 bars (32 bars at 120 BPM: 1:04).
    std::vector<pun::engine::SceneId> scenes;
    for (const auto* name : {"INTRO", "DROP"}) {
        pun::engine::SceneContents s;
        s.name = name;
        s.beats = 16;
        scenes.push_back(model.create_scene(s));
    }
    for (int i = 0; i < 8; ++i) {
        REQUIRE(model.append_chain_step(scenes[static_cast<std::size_t>(i % 2)]));
    }

    const auto root = pun::test::unique_temp_path("export-ui");
    const auto settings = root / "export-settings.txt";
    juce::Component window;
    ChainComponent chain(model);
    ExportPanel panel(model);
    chain.set_height(pun::ui::BottomHeight::folded);
    bool open = false;
    juce::String done_text;
    std::filesystem::path done_file;
    juce::String last_message;
    pun::ui::LearnSession learn;
    {
        ExportPanel::Hooks h;
        h.capture = [&] { return engine.capture_set(); };
        h.set_path = [] { return std::filesystem::path{}; };
        h.set_name = [] { return std::string("UI TEST"); };
        h.selected_step = [&] { return chain.selected(); };
        h.scene = [&] { return scenes[0]; };
        h.track_count = [] { return std::size_t{4}; };
        h.post_message = [&](const juce::String& t, pun::ui::MessageKind) { last_message = t; };
        h.post_done = [&](const juce::String& t, const std::filesystem::path& f) {
            done_text = t;
            done_file = f;
        };
        h.on_close = [&] {
            open = false;
            panel.setVisible(false);
        };
        h.choose_folder = [&](const std::filesystem::path& initial,
                              std::function<void(const std::filesystem::path&)> chosen) {
            CHECK(initial == root / "base");
            chosen(root / "chosen");
        };
        panel.set_hooks(std::move(h));
    }
    panel.set_base_folder(root / "base");
    panel.set_settings_file(settings);
    panel.set_learn(&learn);
    chain.on_export = [&] {
        open = !open;
        panel.setVisible(open);
    };

    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    constexpr int w = 1096;
    constexpr int ph = pun::ui::export_panel::height;
    // Opaque: a see-through window lets clicks through where it has not
    // painted yet (the panel opens after the window is shown, and nothing
    // here runs the message loop to paint it).
    window.setOpaque(true);
    window.setBounds(area.getX(), area.getY(), w, ph + 64);
    panel.setBounds(0, 0, w, ph);
    chain.setBounds(0, ph, w, 64);
    window.addChildComponent(panel);
    window.addAndMakeVisible(chain);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    const auto frame = [&] {
        float* out = buffer.data();
        engine.render(&out, 1, 512);
        now += 512 / 48.0;
        const auto dirty = model.update(now);
        chain.tick(dirty, now);
        panel.tick(now);
        chain.set_export_look(open, panel.running(), pun::ui::export_fill(panel.progress()));
    };
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, juce::ModifierKeys mods) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto left = juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier);
    const auto tap = [&](juce::Component& c) {
        REQUIRE(c.isShowing());
        CHECK_FALSE(c.getWantsKeyboardFocus());
        const auto p = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        time += 1000; // never a double-click
        mouse(p, left);
        mouse(p, juce::ModifierKeys());
        frame();
    };
    frame();

    // EXPORT on the line opens the panel above the chain; it is filled.
    auto& exp = chain.part(ChainPart::Kind::export_);
    REQUIRE(exp.isShowing());
    CHECK_FALSE(panel.isVisible());
    tap(exp);
    CHECK(open);
    REQUIRE(panel.isShowing());
    CHECK(exp.look().startsWith("10"));
    CHECK(panel.getBottom() == chain.getY());

    // The defaults: SONG, WAV 24, SET, no tail; 32 bars at 120 BPM.
    CHECK(panel.choices() == pun::ui::ExportChoices{});
    CHECK(panel.button("range0")->isShowing());
    CHECK(panel.info_text().startsWith("LENGTH 1:04"));
    CHECK(panel.info_text().contains("MB"));
    // SOLO ON while a track is soloed (issue #177): the render is the set as
    // captured, solo included.
    CHECK_FALSE(panel.info_text().contains("SOLO ON"));
    REQUIRE(model.set_track_solo(1, true));
    frame();
    CHECK(panel.info_text().endsWith("SOLO ON"));
    REQUIRE(model.set_track_solo(1, false));
    frame();
    CHECK_FALSE(panel.info_text().contains("SOLO ON"));
    // No selection: FROM SEL and STEP greyed; SCENE and its bars.
    CHECK(panel.button("range1")->unavailable());
    CHECK(panel.button("range2")->unavailable());
    CHECK_FALSE(panel.button("range3")->unavailable());
    CHECK_FALSE(panel.button("bars-")->isVisible());
    tap(*panel.button("range3"));
    CHECK(panel.choices().range == pun::ui::ExportRangeChoice::scene);
    CHECK(panel.button("bars+")->isShowing());
    CHECK(panel.scene_bars() == 4);
    tap(*panel.button("bars+"));
    CHECK(panel.scene_bars() == 5);
    CHECK(panel.info_text().startsWith("LENGTH 0:10"));
    tap(*panel.button("range0"));

    // FLAC 16, 2 S, STEMS: written to the settings file at once.
    tap(*panel.button("format3"));
    tap(*panel.button("tail1"));
    tap(*panel.button("stems"));
    CHECK(panel.button("format3")->getWantsKeyboardFocus() == false);
    CHECK(panel.info_text().startsWith("LENGTH 1:06 \xc2\xb7 ~"));
    {
        const auto saved = pun::ui::parse_export_choices(
            juce::File(settings.wstring().c_str()).loadFileAsString().toStdString());
        CHECK(saved == panel.choices());
        CHECK(saved.format == pun::ui::ExportFormatChoice::flac16);
        CHECK(saved.tail == pun::ui::ExportTailChoice::s2);
        CHECK(saved.stems);
    }
    // MP3 320 (issue #361): 96 is dim and 48 is used for it; the choice of 96
    // is kept for the others.
    tap(*panel.button("rate3"));
    CHECK(panel.button("rate3")->selected());
    tap(*panel.button("format5"));
    CHECK(panel.choices().format == pun::ui::ExportFormatChoice::mp3_320);
    CHECK(panel.button("format5")->selected());
    CHECK(panel.button("rate3")->unavailable());
    CHECK_FALSE(panel.button("rate3")->selected());
    CHECK(panel.button("rate2")->selected());
    CHECK_FALSE(panel.info_text().contains("~"));
    tap(*panel.button("rate0"));
    tap(*panel.button("rate3")); // dim: nothing happens
    CHECK(panel.choices().rate == pun::ui::ExportRateChoice::set);
    CHECK(pun::ui::parse_export_choices(juce::File(settings.wstring().c_str()).loadFileAsString().toStdString()) ==
          panel.choices());
    tap(*panel.button("format1"));
    CHECK_FALSE(panel.button("rate3")->unavailable());
    // OPUS 128 / 192 / 256 (issue #383): 48 lit, the others dim; the choice
    // (here 44.1) is kept for the others; the size is an estimate.
    tap(*panel.button("rate1"));
    for (const int i : {6, 7, 8}) {
        const auto key = "format" + std::to_string(i);
        tap(*panel.button(key));
        CHECK(panel.button(key)->selected());
        CHECK(static_cast<int>(panel.choices().format) == i);
        CHECK(panel.button("rate2")->selected());
        CHECK_FALSE(panel.button("rate2")->unavailable());
        for (const char* dim : {"rate0", "rate1", "rate3"}) {
            CHECK(panel.button(dim)->unavailable());
            CHECK_FALSE(panel.button(dim)->selected());
        }
        CHECK(panel.info_text().contains(juce::CharPointer_UTF8("\xc2\xb7 ~")));
        tap(*panel.button("rate3")); // dim: nothing happens
        CHECK(panel.choices().rate == pun::ui::ExportRateChoice::r44100);
    }
    CHECK(panel.choices().format == pun::ui::ExportFormatChoice::opus256);
    CHECK(pun::ui::parse_export_choices(juce::File(settings.wstring().c_str()).loadFileAsString().toStdString()) ==
          panel.choices());
    tap(*panel.button("format1"));
    CHECK(panel.button("rate1")->selected());
    CHECK_FALSE(panel.button("rate1")->unavailable());
    tap(*panel.button("rate0"));

    // Back to WAV 24 without stems, no tail (a short render).
    tap(*panel.button("format1"));
    tap(*panel.button("tail0"));
    tap(*panel.button("stems"));

    // CHANGE: the next export goes to the chosen folder.
    CHECK(panel.folder() == root / "base");
    tap(*panel.button("change"));
    CHECK(panel.folder() == root / "chosen");

    // RENDER: greyed while it runs (PREPARING, then a percentage), CANCEL shows.
    CHECK(panel.render_key().text() == "RENDER");
    CHECK_FALSE(panel.button("cancel")->isVisible());
    tap(panel.render_key());
    CHECK(panel.running());
    CHECK(panel.render_key().running());
    CHECK(panel.button("cancel")->isShowing());
    CHECK(panel.options().render_reason == "EXPORTING");
    bool saw_progress = false;
    for (int k = 0; k < 4000 && panel.running(); ++k) {
        frame();
        const auto t = panel.render_key().text();
        saw_progress = saw_progress || t.startsWith("PREPARING") || t.startsWith("RENDER ");
        if (panel.running()) {
            CHECK(exp.look().startsWith("11")); // EXPORT shows it runs
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE_FALSE(panel.running());
    frame();
    CHECK(saw_progress);
    CHECK(panel.render_key().text() == "RENDER");
    CHECK_FALSE(panel.render_key().running());
    CHECK_FALSE(panel.button("cancel")->isVisible());
    REQUIRE(panel.last_outcome() != nullptr);
    CHECK(panel.last_outcome()->status == pun::app::ExportOutcome::Status::done);
    CHECK(done_text.startsWith("EXPORTED UI TEST "));
    CHECK(done_text.endsWith(" (1:04)"));
    CHECK(done_file.parent_path() == root / "chosen");
    CHECK(std::filesystem::exists(done_file));
    // CHANGE was for that export.
    CHECK(panel.folder() == root / "base");

    // A second one, longer (256 steps: 34 min), cancelled: nothing left, the
    // message says so.
    for (int i = 8; i < 256; ++i) {
        REQUIRE(model.append_chain_step(scenes[static_cast<std::size_t>(i % 2)]));
    }
    frame();
    CHECK(panel.info_text().startsWith("LENGTH 34:08"));
    tap(panel.render_key());
    REQUIRE(panel.running());
    tap(*panel.button("cancel"));
    for (int k = 0; k < 4000 && panel.running(); ++k) {
        frame();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE_FALSE(panel.running());
    CHECK(last_message == pun::ui::export_cancelled_text);
    CHECK_FALSE(std::filesystem::exists(root / "base"));

    // MIDI learn: a tap on RENDER picks it, it does not render.
    learn.start();
    frame();
    tap(panel.render_key());
    CHECK(learn.target() == "chain_render");
    CHECK_FALSE(panel.running());
    learn.stop();
    frame();

    // CLOSE.
    tap(*panel.button("close"));
    CHECK_FALSE(open);
    CHECK_FALSE(panel.isVisible());

    window.removeFromDesktop();
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

TEST_CASE("export panel ui: with MP3, a line says when the set's rate is brought down", "[ui][export]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(96000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    model.update(0.0);
    ExportPanel panel(model);
    panel.setSize(1096, pun::ui::export_panel::height); // the panel's width at 1280x800
    panel.set_opened();
    CHECK(panel.note_text().isEmpty()); // WAV 24 at 96
    panel.button("format5")->on_tap();
    CHECK(panel.note_text() == "MP3 AT 48 KHZ (SET IS 96)");
    panel.button("rate1")->on_tap();
    CHECK(panel.note_text().isEmpty()); // 44.1 was asked for
    // Opus (issue #383): always 48.
    panel.button("rate0")->on_tap();
    panel.button("format7")->on_tap();
    CHECK(panel.note_text() == "OPUS AT 48 KHZ (SET IS 96)");
}
