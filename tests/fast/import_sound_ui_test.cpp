// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// IMPORT... through a real window (issue #199, ADR 0223): a small SFZ
// written here (two samples, one missing, an opcode and a header that aren't
// mapped) imported through the SOUNDS... picker's IMPORT... with a chooser
// stand-in; it parses off the message thread, the report shows with OK, the
// track takes the import's name, SHAPE shows the KEYMAP (its per-zone
// controls hidden), and the set's UNDO puts the track back exactly (issue
// #456: the picker has no UNDO of its own). A file that can't
// be imported says why in red and leaves the track as it is.

#include "FactorySounds.h"
#include "Shape.h"
#include "ShapeControls.h"
#include "SoundIn.h"
#include "SoundPicker.h"

#include "support/desktop_window.hpp"
#include "support/temp_path.hpp"
#include "support/wav_file.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/import_sound.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using pun::app::SoundInComponent;
using pun::app::SoundPickerPanel;
namespace e = pun::engine;
namespace u = pun::ui;

namespace {

void write_tone(const fs::path& path, double hz)
{
    pun::test::AudioBuffer b(48000.0, 1, 4800);
    for (std::size_t i = 0; i < b.frames(); ++i) {
        b.channels[0][i] = static_cast<float>(0.4 * std::sin(2.0 * 3.141592653589793 * hz * static_cast<double>(i) / 48000.0));
    }
    fs::create_directories(path.parent_path());
    pun::test::write_wav(path, b);
}

} // namespace

TEST_CASE("import sound ui: an SFZ through IMPORT..., the report, SHAPE's KEYMAP, UNDO", "[ui][import][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    const fs::path folder = pun::test::unique_temp_path("import-sound-ui");
    struct Cleanup {
        fs::path dir;
        ~Cleanup()
        {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
    } cleanup{folder};
    write_tone(folder / "samples" / "low.wav", 130.81);
    write_tone(folder / "samples" / "high.wav", 523.25);
    const fs::path sfz = folder / "Keys.sfz";
    {
        std::ofstream f(sfz);
        f << "<control> default_path=samples/\n"
             "<global> ampeg_release=0.3 lorand=0.5\n"
             "<group> lovel=1 hivel=127\n"
             "<region> sample=low.wav lokey=36 hikey=59 pitch_keycenter=48\n"
             "<region> sample=high.wav lokey=60 hikey=84 pitch_keycenter=72\n"
             "<region> sample=gone.wav lokey=85 hikey=96\n"
             "<effect> type=reverb\n";
    }

    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    // Track 1 has a sample of its own: the set's UNDO must bring it back.
    {
        e::SamplerZone z;
        std::vector<float> v(9600, 0.0f);
        for (std::size_t i = 0; i < v.size(); ++i) {
            v[i] = static_cast<float>(0.3 * std::sin(0.02 * static_cast<double>(i)));
        }
        z.sample = e::Sample::make_mono(48000.0, v);
        z.amp.release_seconds = 0.05;
        REQUIRE(model.publish_zone(0, z));
    }
    (void)model.update(0.0);
    const auto before = model.track_sound(0);

    juce::Component window;
    SoundInComponent block(model);
    SoundPickerPanel picker(model);
    picker.set_library(&pun::app::factory_sounds());
    picker.engine_rate = [] { return 48000.0; };
    int chooser_opened = 0;
    fs::path to_choose = sfz;
    picker.choose_import = [&](std::function<void(fs::path)> chosen) {
        ++chooser_opened;
        chosen(to_choose); // the stand-in: the file "chosen" at once
    };
    std::string name = "?";
    picker.on_rename = [&](std::size_t track, const std::string& n) {
        CHECK(track == 0);
        name = n;
    };
    juce::String message;
    juce::StringArray messages; // every one, in order
    u::MessageKind kind = u::MessageKind::info;
    picker.post_message = [&](const juce::String& text, u::MessageKind k) {
        message = text;
        messages.add(text);
        kind = k;
    };
    window.setOpaque(true);
    window.setSize(960, 372);
    block.setBounds(0, 0, 960, 372);
    picker.setBounds(0, 0, 960, 372);
    window.addAndMakeVisible(block);
    window.addChildComponent(picker);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 100.0;
    const auto frame = [&] {
        now += 20.0;
        const auto dirty = model.update(now);
        block.tick(dirty, now);
        picker.tick(now, true);
    };
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto tap_at = [&](juce::Point<int> local) {
        REQUIRE(picker.isShowing());
        const auto p = window.getLocalPoint(&picker, local).toFloat();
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
    REQUIRE_FALSE(block.showing_sound_in());

    picker.open(0, "TRACK 01");
    frame();
    REQUIRE(picker.is_open());
    const auto import_button = picker.button_bounds(SoundPickerPanel::Button::import_file);
    REQUIRE_FALSE(import_button.isEmpty());
    CHECK(import_button.getRight() <= picker.button_bounds(SoundPickerPanel::Button::save).getX());
    CHECK(import_button.getHeight() >= 44);

    // IMPORT...: the chooser, then the parse off the message thread.
    // The tap's frame may already see the parse done (a fast machine), so
    // IMPORTING is checked as posted first, not as the message still showing.
    messages.clear();
    tap_at(import_button.getCentre());
    CHECK(chooser_opened == 1);
    REQUIRE_FALSE(messages.isEmpty());
    CHECK(messages[0] == "IMPORTING KEYS.SFZ...");
    picker.finish_import();
    frame();
    CHECK_FALSE(picker.importing());
    CHECK(kind == u::MessageKind::info);
    CHECK(message == juce::String(juce::CharPointer_UTF8("IMPORTED KEYS \xc2\xb7 2 ZONES")));
    CHECK(name == "KEYS");
    CHECK(picker.picker().loaded());

    // The report, with OK: the missing sample, the opcode and the header.
    REQUIRE(picker.import_flow().stage() == u::ImportFlow::Stage::report);
    const auto& report = picker.import_flow().report();
    const auto has = [&](const std::string& part) {
        for (const auto& line : report) {
            if (line.find(part) != std::string::npos) {
                return true;
            }
        }
        return false;
    };
    CHECK(has("gone.wav"));
    CHECK(has("lorand"));
    CHECK(has("<effect>"));
    const auto ok = picker.button_bounds(SoundPickerPanel::Button::box_ok);
    REQUIRE_FALSE(ok.isEmpty());
    // A tap on the tiles under the box does nothing while it shows.
    tap_at(picker.tile_bounds(0).getCentre());
    CHECK(picker.import_flow().stage() == u::ImportFlow::Stage::report);
    tap_at(ok.getCentre());
    CHECK(picker.import_flow().stage() == u::ImportFlow::Stage::idle);
    CHECK(picker.button_bounds(SoundPickerPanel::Button::box_ok).isEmpty());

    // The engine plays it: A a 2-zone keymap, the file's release; SHAPE
    // shows the KEYMAP read-only, the shared controls there.
    const auto zone = engine.track_zone(0);
    REQUIRE(zone.has_value());
    const auto* km = e::keymap_of(*zone, e::SoundSlot::a);
    REQUIRE(km != nullptr);
    CHECK(km->size() == 2);
    CHECK(zone->amp.release_seconds > 0.29);
    CHECK(model.state().tracks[0].keymap);
    frame();
    frame();
    REQUIRE_FALSE(block.showing_sound_in());
    auto& shape = block.shape();
    REQUIRE(shape.sounds()[0].is_keymap());
    CHECK(shape.controls().sound_view().keymap);
    CHECK(shape.wave_ready(0));
    shape.controls().show_page(u::ShapePage::source); // 1280: SOURCE's page (ADR 0466)
    const auto& shown = shape.controls().controls_layout().shown;
    CHECK_FALSE(shown[static_cast<std::size_t>(u::ShapeCtl::time_mode)]);
    CHECK_FALSE(shown[static_cast<std::size_t>(u::ShapeCtl::root_down)]);
    CHECK_FALSE(shown[static_cast<std::size_t>(u::ShapeCtl::loop_on)]);
    CHECK(shown[static_cast<std::size_t>(u::ShapeCtl::direction)]);

    // Issue #456: the set's UNDO (the picker has none of its own): the track
    // exactly as before the import; DONE closes.
    CHECK(model.history().undo_label() == "IMPORT 01");
    CHECK(model.history().undo() == u::SetHistory::Outcome::done);
    tap_at(picker.button_bounds(SoundPickerPanel::Button::done).getCentre());
    CHECK_FALSE(picker.is_open());
    (void)model.update(now + 1000.0);
    CHECK(model.track_sound(0) == before);
    CHECK_FALSE(model.state().tracks[0].keymap);

    // A file that can't be imported: red, the track untouched.
    {
        std::ofstream f(folder / "Empty.sfz");
        f << "// nothing here\n<region> sample=nowhere.wav\n";
    }
    picker.open(0, "TRACK 01");
    frame();
    to_choose = folder / "Empty.sfz";
    tap_at(picker.button_bounds(SoundPickerPanel::Button::import_file).getCentre());
    picker.finish_import();
    frame();
    CHECK(kind == u::MessageKind::failure);
    CHECK(message.startsWith("CAN'T IMPORT: "));
    CHECK(picker.import_flow().stage() == u::ImportFlow::Stage::idle);
    CHECK(picker.line_warns());
    CHECK_FALSE(picker.picker().loaded());
    CHECK(model.track_sound(0) == before);

    // Closing the picker while it parses drops the import.
    // (As a drop does: import_file on the open picker; no frame between.)
    REQUIRE(picker.import_file(sfz));
    REQUIRE(picker.importing());
    CHECK_FALSE(picker.import_file(sfz)); // one at a time
    picker.done();
    CHECK_FALSE(picker.is_open());
    CHECK_FALSE(picker.importing());
    CHECK(message == "IMPORT DROPPED: SOUNDS... CLOSED");
    for (int i = 0; i < 200; ++i) {
        frame();
        juce::Thread::sleep(5);
    }
    CHECK(model.track_sound(0) == before);
}
