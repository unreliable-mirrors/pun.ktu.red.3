// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The INSTRUMENTS tab through a real window (issue #245, ADR 0285, 0288),
// with packs made here (small keymaps, as the pack's tests make them):
// without a pack the tab shows the built-in organs and choir and the wide
// tile; a tap on it opens INSTALL PACK... (a chooser stand-in), the pack
// installs off the message thread with its note; the rows show the pack's
// sounds and the built-in ones; a tap loads a pack sound off the message
// thread (the track takes its name, the engine plays its keymap); â—€ â–¶ step
// through the tab in row order, PAGE following; the set's UNDO puts the
// track back (issue #456).
// Installing again repairs, a newer version replaces, an older one and a
// broken file are refused with the reason. Reopened on a track named after
// a pack sound, the tab lights it.

#include "FactorySounds.h"
#include "SoundPicker.h"

#include "support/desktop_window.hpp"
#include "support/temp_path.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/platform/pack_file.hpp>
#include <pun/platform/set_file.hpp>
#include <pun/ui/instruments.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using pun::app::SoundPickerPanel;
namespace e = pun::engine;
namespace u = pun::ui;
using pun::platform::PackFile;
using pun::platform::PackInfo;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("instruments-ui");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

// A small keymap: three zones an octave apart, a sine each.
e::SetState keymap_sound()
{
    constexpr double rate = 48000.0;
    e::SetState s;
    s.tracks.resize(1);
    s.channels.resize(1);
    for (int i = 0; i < 3; ++i) {
        const double hz = 130.81 * std::pow(2.0, i);
        std::vector<float> v(4800);
        for (std::size_t k = 0; k < v.size(); ++k) {
            v[k] = static_cast<float>(0.4 * std::sin(2.0 * 3.141592653589793 * hz * static_cast<double>(k) / rate));
        }
        e::KeymapZone z;
        z.sample = e::Sample::make_mono(rate, v);
        z.key_lo = static_cast<std::uint8_t>(42 + 12 * i);
        z.key_hi = static_cast<std::uint8_t>(53 + 12 * i);
        z.root_key = static_cast<std::uint8_t>(48 + 12 * i);
        s.tracks[0].a.keymap.push_back(z);
    }
    s.tracks[0].amp.release_seconds = 0.3;
    e::clamp_set_state(s);
    return s;
}

// A pack of four sounds in four groups, at `version`.
fs::path make_pack(const fs::path& dir, const std::string& version)
{
    const std::vector<std::pair<std::string, std::string>> sounds{
        {"GRAND PIANO", "piano"}, {"PIPE ORGAN", "organs"}, {"STRINGS", "strings"}, {"TIMPANI", "percussion"}};
    PackInfo info;
    info.name = "INSTRUMENTS";
    info.version = version;
    info.credits = "Recordings: Versilian Studios (CC0)";
    std::vector<fs::path> sources;
    const auto state = keymap_sound();
    for (const auto& [name, group] : sounds) {
        std::string stem = name;
        for (auto& c : stem) {
            c = c == ' ' ? '-' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        const fs::path source = dir / ("v" + version + "-" + stem + ".punk3sound");
        REQUIRE(pun::platform::SetFile::write_sound(source, state));
        sources.push_back(source);
        info.sounds.push_back({name, group, stem + ".punk3sound"});
    }
    const fs::path pack = dir / ("pun-instruments-" + version + ".punk3pack");
    REQUIRE(PackFile::write(pack, info, sources));
    return pack;
}

juce::String utf8(const std::string& s)
{
    return juce::String(juce::CharPointer_UTF8(s.c_str()));
}

} // namespace

TEST_CASE("instruments ui: no pack offered, INSTALL PACK..., the rows, a pack sound loads, arrows, UNDO",
          "[ui][instruments][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    TempDir t;
    const fs::path packs = t.dir / "packs"; // made by the first install
    const fs::path pack = make_pack(t.dir, "1.0.0");

    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    const auto before = model.track_sound(0);
    const auto& lib = pun::app::factory_sounds();

    juce::Component window;
    SoundPickerPanel picker(model);
    picker.set_library(&lib);
    picker.set_packs_folder(packs);
    int chooser_opened = 0;
    fs::path to_choose = pack;
    picker.choose_pack = [&](std::function<void(fs::path)> chosen) {
        ++chooser_opened;
        chosen(to_choose); // the stand-in: the file "chosen" at once
    };
    std::string name;
    picker.on_rename = [&](std::size_t track, const std::string& n) {
        CHECK(track == 0);
        name = n;
    };
    juce::String message;
    u::MessageKind kind = u::MessageKind::info;
    picker.post_message = [&](const juce::String& text, u::MessageKind k) {
        message = text;
        kind = k;
    };
    window.setOpaque(true);
    window.setSize(960, 372);
    picker.setBounds(0, 0, 960, 372);
    window.addChildComponent(picker);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 100.0;
    const auto frame = [&] {
        now += 20.0;
        (void)model.update(now);
        picker.tick(now, true);
    };
    juce::int64 time = juce::Time::currentTimeMillis();
    // A tap, no frame after it (a read or an install it starts isn't taken yet).
    const auto press_at = [&](juce::Point<int> local) {
        REQUIRE(picker.isShowing());
        const auto p = window.getLocalPoint(&picker, local).toFloat();
        time += 1000; // never a double-click
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p,
                              juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p, juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                              time + 30);
    };
    const auto tap_at = [&](juce::Point<int> local) {
        press_at(local);
        frame();
    };
    const auto place_of = [&](const std::string& sound) -> std::size_t {
        const auto& order = picker.instrument_order();
        for (std::size_t i = 0; i < order.size(); ++i) {
            const auto& it = order[i];
            const std::string& n = it.pack ? picker.pack_sounds()[it.index].name : lib[it.index].name;
            if (n == sound) {
                return i;
            }
        }
        FAIL_CHECK("no " << sound << " in the tab");
        return order.size();
    };
    const auto keymap_zones = [&]() -> std::size_t {
        const auto zone = engine.track_zone(0);
        const auto* km = zone ? e::keymap_of(*zone, e::SoundSlot::a) : nullptr;
        return km != nullptr ? km->size() : 0;
    };

    picker.open(0, "TRACK 01");
    picker.finish_pack_listing();
    frame();
    REQUIRE(picker.is_open());

    // INSTALL PACK... in the header, left of IMPORT..., a hit target.
    const auto install = picker.button_bounds(SoundPickerPanel::Button::install_pack);
    REQUIRE_FALSE(install.isEmpty());
    CHECK(install.getRight() <= picker.button_bounds(SoundPickerPanel::Button::import_file).getX());
    CHECK(install.getHeight() >= 44);

    // INSTRUMENTS without a pack: ORGANS and CHOIR (the built-in ones); the
    // wide tile only once the pack is published (ADR 0357).
    tap_at(picker.tab_bounds(u::SoundFamily::instruments).getCentre());
    REQUIRE(picker.instruments_shown());
    REQUIRE(picker.packs().empty());
    REQUIRE(picker.instrument_rows().size() == 2);
    CHECK(picker.instrument_rows()[0].title == "ORGANS");
    CHECK(picker.instrument_rows()[1].title == "CHOIR");
    CHECK(picker.button_bounds(SoundPickerPanel::Button::pack_tile).isEmpty() == !u::basic_pack_published);
    (void)picker.createComponentSnapshot(picker.getLocalBounds()); // the tab paints

    // A built-in one loads at once.
    tap_at(picker.tile_bounds(place_of("COMBO ORGAN")).getCentre());
    CHECK(name == "COMBO ORGAN");
    CHECK(picker.instrument_current() ==
          u::InstrumentItem{false, picker.instrument_order()[place_of("COMBO ORGAN")].index});

    // INSTALL PACK... opens the chooser; the pack installs off the message
    // thread, the line and the message slot say how it went.
    press_at(install.getCentre());
    CHECK(chooser_opened == 1);
    CHECK(picker.installing());
    CHECK(message == "INSTALLING PUN-INSTRUMENTS-1.0.0.PUNK3PACK...");
    // Another install meanwhile waits for it.
    CHECK_FALSE(picker.install_pack(pack));
    CHECK(message == "STILL INSTALLING: WAIT FOR IT");
    CHECK(kind == u::MessageKind::failure);
    picker.finish_install();
    frame();
    CHECK_FALSE(picker.installing());
    CHECK(kind == u::MessageKind::info);
    CHECK(message == utf8("INSTRUMENTS 1.0 INSTALLED \xc2\xb7 4 SOUNDS"));
    CHECK(picker.line() == message);
    CHECK(fs::exists(packs / "instruments-1.0.0.punk3pack"));
    REQUIRE(picker.packs().size() == 1);
    CHECK(picker.pack_sounds().size() == 4);

    // The rows: PIANO, ORGANS (PIPE ORGAN, then the built-in), STRINGS,
    // CHOIR, PERCUSSION; no wide tile.
    REQUIRE(picker.instrument_rows().size() == 5);
    CHECK(picker.instrument_rows()[0].title == "PIANO");
    CHECK(picker.instrument_rows()[1].items.size() == 3);
    CHECK(picker.instrument_rows()[4].title == "PERCUSSION");
    CHECK(picker.button_bounds(SoundPickerPanel::Button::pack_tile).isEmpty());
    // COMBO ORGAN is still the one lit, on its page.
    CHECK(picker.instrument_current() == u::InstrumentItem{false, picker.instrument_order()[place_of("COMBO ORGAN")].index});
    // At 372 high the five rows take two pages: PAGE in the bar.
    const auto page = picker.button_bounds(SoundPickerPanel::Button::page);
    REQUIRE_FALSE(page.isEmpty());
    CHECK(page.getRight() <= picker.button_bounds(SoundPickerPanel::Button::done).getX());

    // GRAND PIANO: its tile lights at once, it loads when read.
    picker.show_instruments();
    if (picker.tile_bounds(place_of("GRAND PIANO")).isEmpty()) {
        tap_at(page.getCentre());
    }
    REQUIRE_FALSE(picker.tile_bounds(place_of("GRAND PIANO")).isEmpty());
    press_at(picker.tile_bounds(place_of("GRAND PIANO")).getCentre());
    CHECK(picker.loading_pack_sound());
    CHECK(picker.line() == "LOADING GRAND PIANO...");
    CHECK(picker.instrument_current() == u::InstrumentItem{true, 0});
    picker.finish_pack_load();
    frame();
    CHECK_FALSE(picker.loading_pack_sound());
    CHECK(name == "GRAND PIANO");
    CHECK(picker.line() == "GRAND PIANO LOADED");
    CHECK(keymap_zones() == 3);
    CHECK(model.state().tracks[0].keymap);
    CHECK(picker.picker().loaded());
    CHECK(picker.instrument_current() == u::InstrumentItem{true, 0});
    CHECK(picker.instruments_page() == 0);
    (void)picker.createComponentSnapshot(picker.getLocalBounds());

    // â–¶: PIPE ORGAN (the pack's), then DRAWBAR ORGAN (built in: at once).
    press_at(picker.button_bounds(SoundPickerPanel::Button::next).getCentre());
    CHECK(picker.loading_pack_sound());
    picker.finish_pack_load();
    frame();
    CHECK(name == "PIPE ORGAN");
    tap_at(picker.button_bounds(SoundPickerPanel::Button::next).getCentre());
    CHECK_FALSE(picker.loading_pack_sound());
    CHECK(name == "DRAWBAR ORGAN");
    REQUIRE(picker.picker().chosen().has_value());
    CHECK(lib[*picker.picker().chosen()].name == "DRAWBAR ORGAN");
    CHECK(keymap_zones() == 0); // the organ is oscillators

    // â—€ from GRAND PIANO, the first, round to TIMPANI, the last: PAGE
    // follows to its page.
    tap_at(picker.button_bounds(SoundPickerPanel::Button::prev).getCentre());
    picker.finish_pack_load();
    frame();
    CHECK(name == "PIPE ORGAN");
    tap_at(picker.button_bounds(SoundPickerPanel::Button::prev).getCentre());
    picker.finish_pack_load();
    frame();
    CHECK(name == "GRAND PIANO");
    tap_at(picker.button_bounds(SoundPickerPanel::Button::prev).getCentre());
    CHECK(picker.instruments_page() == 1); // TIMPANI's page, while it loads
    picker.finish_pack_load();
    frame();
    CHECK(name == "TIMPANI");
    CHECK_FALSE(picker.tile_bounds(place_of("TIMPANI")).isEmpty());
    CHECK(picker.tile_bounds(place_of("GRAND PIANO")).isEmpty());
    // PAGE: round to the first page.
    tap_at(picker.button_bounds(SoundPickerPanel::Button::page).getCentre());
    CHECK(picker.instruments_page() == 0);

    // A tap, then another before the first is read: the newest wins.
    press_at(picker.tile_bounds(place_of("GRAND PIANO")).getCentre());
    press_at(picker.tile_bounds(place_of("STRINGS")).getCentre());
    picker.finish_pack_load();
    frame();
    CHECK(name == "STRINGS");

    // Issue #456: the set's UNDO, a step a sound loaded, back to the track
    // as the picker opened; DONE closes.
    // (The test packs' sounds share their keymap: a pack sound after another
    // changes nothing, no step; DRAWBAR ORGAN's oscillators do.)
    CHECK(model.history().undo_label().starts_with("SOUND "));
    while (model.history().can_undo()) {
        REQUIRE(model.history().undo() == u::SetHistory::Outcome::done);
    }
    tap_at(picker.button_bounds(SoundPickerPanel::Button::done).getCentre());
    CHECK_FALSE(picker.is_open());
    CHECK(model.track_sound(0) == before);

    // Installed again (a drop): a repair. Closed, the note still comes.
    CHECK(picker.install_pack(pack));
    picker.finish_install();
    CHECK(message == utf8("INSTRUMENTS 1.0 INSTALLED \xc2\xb7 4 SOUNDS"));
    // A newer version replaces it; the older one is refused, with the version.
    const fs::path newer = make_pack(t.dir, "1.2.0");
    CHECK(picker.install_pack(newer));
    picker.finish_install();
    CHECK(message == utf8("INSTRUMENTS 1.2 INSTALLED \xc2\xb7 4 SOUNDS"));
    CHECK_FALSE(fs::exists(packs / "instruments-1.0.0.punk3pack"));
    CHECK(picker.install_pack(pack));
    picker.finish_install();
    CHECK(kind == u::MessageKind::failure);
    CHECK(message == utf8("PACK NOT INSTALLED: A NEWER PACK IS INSTALLED \xc2\xb7 1.2.0"));
    // Not a pack.
    const fs::path broken = t.dir / "broken.punk3pack";
    {
        std::ofstream f(broken, std::ios::binary);
        f << "not a zip";
    }
    CHECK(picker.install_pack(broken));
    picker.finish_install();
    CHECK(kind == u::MessageKind::failure);
    CHECK(message.startsWith("PACK NOT INSTALLED: NOT A PACK"));
    REQUIRE(picker.packs().size() == 1);
    CHECK(picker.packs()[0].info.version == "1.2.0");

    // Reopened on a track named after a pack sound: INSTRUMENTS, lit.
    picker.show_family(u::SoundFamily::pads);
    picker.open(0, "TIMPANI");
    picker.finish_pack_listing();
    frame();
    CHECK(picker.instruments_shown());
    CHECK(picker.instrument_current() == u::InstrumentItem{true, 3});
    CHECK(picker.instruments_page() == 1);
    // Closing while a pack sound reads: it doesn't load (▶ from TIMPANI,
    // the last: GRAND PIANO).
    press_at(picker.button_bounds(SoundPickerPanel::Button::next).getCentre());
    CHECK(picker.loading_pack_sound());
    tap_at(picker.button_bounds(SoundPickerPanel::Button::done).getCentre());
    CHECK_FALSE(picker.is_open());
    CHECK_FALSE(picker.loading_pack_sound());
    for (int i = 0; i < 5; ++i) {
        frame();
    }
    CHECK(model.track_sound(0) == before);
}

TEST_CASE("instruments ui: INSTRUMENTS and INSTALL PACK... take a MIDI learn", "[ui][instruments][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    TempDir t;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    juce::Component window;
    SoundPickerPanel picker(model);
    picker.set_library(&pun::app::factory_sounds());
    picker.set_packs_folder(t.dir);
    int chooser_opened = 0;
    picker.choose_pack = [&](std::function<void(fs::path)>) { ++chooser_opened; };
    u::LearnSession learn;
    picker.set_learn(&learn);
    window.setOpaque(true);
    window.setSize(960, 372);
    picker.setBounds(0, 0, 960, 372);
    window.addChildComponent(picker);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto tap_at = [&](juce::Point<int> local) {
        const auto p = window.getLocalPoint(&picker, local).toFloat();
        time += 1000;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p,
                              juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, p, juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                              time + 30);
    };
    picker.open(0, "TRACK 01");
    picker.finish_pack_listing();
    learn.start();
    tap_at(picker.tab_bounds(u::SoundFamily::instruments).getCentre());
    CHECK(learn.target() == "sound_sounds_instruments");
    CHECK_FALSE(picker.instruments_shown()); // learning: the tab isn't shown
    tap_at(picker.button_bounds(SoundPickerPanel::Button::install_pack).getCentre());
    CHECK(learn.target() == "sound_sounds_install_pack");
    CHECK(chooser_opened == 0);
    (void)picker.createComponentSnapshot(picker.getLocalBounds()); // the learn tags paint
    learn.stop();
    tap_at(picker.button_bounds(SoundPickerPanel::Button::install_pack).getCentre());
    CHECK(chooser_opened == 1);
}

// Not run with the suites ([.]): the tab as PNGs, with and without a pack,
// at the SOUND block's sizes in a 1280 and a 1920 wide window, into
// PUN_SNAPSHOT_DIR (with the pack made, for the app's --packs-folder).
TEST_CASE("instruments ui: snapshots of the tab", "[.][ui][instruments][snapshot]")
{
    const juce::String out_env = juce::SystemStats::getEnvironmentVariable("PUN_SNAPSHOT_DIR", {});
    if (out_env.isEmpty()) {
        SKIP("PUN_SNAPSHOT_DIR not set");
    }
    const fs::path out(out_env.toWideCharPointer());
    fs::create_directories(out / "packs");
    juce::ScopedJuceInitialiser_GUI juce_init;
    TempDir t;
    const fs::path pack = make_pack(t.dir, "1.0.0");
    fs::copy_file(pack, out / "pun-instruments-1.0.0.punk3pack", fs::copy_options::overwrite_existing);
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    SoundPickerPanel picker(model);
    picker.set_library(&pun::app::factory_sounds());
    const fs::path empty = t.dir / "none";
    const auto shoot = [&](int w, int h, const std::string& file) {
        picker.setBounds(0, 0, w, h);
        const auto image = picker.createComponentSnapshot(picker.getLocalBounds(), true, 1.0f);
        juce::File f(juce::String((out / file).wstring().c_str()));
        f.deleteFile();
        juce::FileOutputStream stream(f);
        REQUIRE(stream.openedOk());
        juce::PNGImageFormat png;
        REQUIRE(png.writeImageToStream(image, stream));
    };
    for (const bool with_pack : {false, true}) {
        picker.set_packs_folder(with_pack ? out / "packs" : empty);
        picker.open(0, "TRACK 01");
        picker.finish_pack_listing();
        if (with_pack && picker.packs().empty()) {
            REQUIRE(picker.install_pack(pack));
            picker.finish_install();
        }
        picker.show_instruments();
        if (with_pack) {
            picker.step(1); // GRAND PIANO lit
            picker.finish_pack_load();
        }
        const std::string tag = with_pack ? "pack" : "no-pack";
        shoot(1440, 652, "instruments-" + tag + "-1920x1080.png");
        shoot(960, 448, "instruments-" + tag + "-1280x720-folded.png");
        shoot(960, 292, "instruments-" + tag + "-1280x720.png");
        picker.done();
    }
}
