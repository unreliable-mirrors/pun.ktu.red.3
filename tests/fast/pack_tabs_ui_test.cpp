// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// A tab per pack and the buyer's name through a real window (issue #253,
// ADR 0297), with packs made here (small keymaps): BASIC INSTRUMENTS stays
// in INSTRUMENTS; DUSTY (unstamped, a group of its own) and LO-FI (stamped,
// installed through the picker: LICENSED TO in its note) get tabs after
// INSTRUMENTS, in name order, their rows by group; a tap loads off the
// message thread, ◀ ▶ step through the tab, UNDO puts the track back, a
// track named after a pack sound reopens on its tab, the tab takes a MIDI
// learn and the mapping's action. With four pack tabs at 1280 the row shows
// one at a time and MORE.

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
#include <filesystem>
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
    fs::path dir = pun::test::unique_temp_path("pack-tabs-ui");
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

using Sounds = std::vector<std::pair<std::string, std::string>>; // name, group

// A pack `name` of `sounds`, stamped with `licensed_to` ("": not), written
// as `dir`/`file`.
fs::path make_pack(const fs::path& dir, const std::string& file, const std::string& name, const Sounds& sounds,
                   const std::string& licensed_to = {})
{
    PackInfo info;
    info.name = name;
    info.version = "1.0.0";
    info.licensed_to = licensed_to;
    std::vector<fs::path> sources;
    const auto state = keymap_sound();
    for (const auto& [sound, group] : sounds) {
        std::string stem = sound;
        for (auto& c : stem) {
            c = c == ' ' ? '-' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        const fs::path source = dir / (file + "-" + stem + ".punk3sound");
        REQUIRE(pun::platform::SetFile::write_sound(source, state));
        sources.push_back(source);
        info.sounds.push_back({sound, group, stem + ".punk3sound"});
    }
    const fs::path pack = dir / file;
    REQUIRE(PackFile::write(pack, info, sources));
    return pack;
}

const Sounds basic_sounds{{"GRAND PIANO", "piano"}, {"TIMPANI", "percussion"}};
const Sounds dusty_sounds{{"DUST KEYS", "keys"}, {"OLD TAPE", "tapes"}};
const Sounds lofi_sounds{{"FELT PIANO", "keys"},     {"KIT ONE", "drums"}, {"SUB BASS", "bass_guitar"},
                         {"VINYL", "textures"},      {"DUSTY EP", "keys"}, {"MUTED GTR", "bass_guitar"},
                         {"RAIN", "textures"}};

juce::String utf8(const std::string& s)
{
    return juce::String(juce::CharPointer_UTF8(s.c_str()));
}

std::vector<std::string> titles(const std::vector<u::InstrumentRow>& rows)
{
    std::vector<std::string> out;
    for (const auto& r : rows) {
        out.push_back(r.title);
    }
    return out;
}

} // namespace

TEST_CASE("pack tabs ui: a tab per pack after INSTRUMENTS, LICENSED TO, loading, arrows, UNDO, learn, MORE",
          "[ui][packs][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    TempDir t;
    const fs::path packs = t.dir / "packs";
    fs::create_directories(packs);
    // BASIC INSTRUMENTS and DUSTY already installed (copied in); LO-FI to install.
    (void)make_pack(packs, "pun-basic-instruments-1.0.0.punk3pack", "BASIC INSTRUMENTS", basic_sounds);
    (void)make_pack(packs, "dusty-1.0.0.punk3pack", "DUSTY", dusty_sounds);
    const fs::path lofi = make_pack(t.dir, "lo-fi-1.0.0.punk3pack", "LO-FI", lofi_sounds, "Ana P\xc3\xa9rez");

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
    std::string name;
    picker.on_rename = [&](std::size_t, const std::string& n) { name = n; };
    juce::String message;
    u::MessageKind kind = u::MessageKind::info;
    picker.post_message = [&](const juce::String& text, u::MessageKind k) {
        message = text;
        kind = k;
    };
    u::LearnSession learn;
    picker.set_learn(&learn);
    window.setOpaque(true);
    window.setSize(960, 448); // SOUND at 1280 x 720, the bottom row folded
    picker.setBounds(0, 0, 960, 448);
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
        const auto& order = picker.tab_order();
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
    const auto tab_names = [&] {
        std::vector<std::string> out;
        for (const auto p : picker.pack_tabs()) {
            out.push_back(picker.packs()[p].info.name);
        }
        return out;
    };
    const auto shown_name = [&]() -> std::string {
        const auto p = picker.shown_pack();
        return p ? picker.packs()[*p].info.name : std::string();
    };

    picker.open(0, "TRACK 01");
    picker.finish_pack_listing();
    frame();
    REQUIRE(picker.is_open());

    // DUSTY has a tab; BASIC INSTRUMENTS stays in INSTRUMENTS.
    CHECK(tab_names() == std::vector<std::string>{"DUSTY"});
    tap_at(picker.tab_bounds(u::SoundFamily::instruments).getCentre());
    REQUIRE(picker.instruments_shown());
    CHECK(titles(picker.instrument_rows()) == std::vector<std::string>{"PIANO", "ORGANS", "CHOIR", "PERCUSSION"});
    CHECK(picker.button_bounds(SoundPickerPanel::Button::tab_line).isEmpty());

    // LO-FI installs through the picker: the note names the buyer, and the
    // picker shows its tab.
    REQUIRE(picker.install_pack(lofi));
    picker.finish_install();
    frame();
    CHECK(kind == u::MessageKind::info);
    CHECK(message == utf8("LO-FI 1.0 INSTALLED \xc2\xb7 7 SOUNDS \xc2\xb7 LICENSED TO Ana P\xc3\xa9rez"));
    CHECK(picker.line() == message);
    CHECK(tab_names() == std::vector<std::string>{"DUSTY", "LO-FI"});
    REQUIRE(picker.pack_tab_shown());
    CHECK_FALSE(picker.instruments_shown());
    CHECK(shown_name() == "LO-FI");
    // INSTRUMENTS still holds BASIC INSTRUMENTS' only.
    CHECK(picker.instrument_order().size() == 6); // 2 of the pack's, 4 built-in

    // The tab row: the families, DUSTY, LO-FI, MINE; all of them hit targets.
    const auto instruments_tab = picker.tab_bounds(u::SoundFamily::instruments);
    const auto dusty_tab = picker.pack_tab_bounds(0);
    const auto lofi_tab = picker.pack_tab_bounds(1);
    REQUIRE_FALSE(dusty_tab.isEmpty());
    REQUIRE_FALSE(lofi_tab.isEmpty());
    CHECK(dusty_tab.getX() > instruments_tab.getRight());
    CHECK(lofi_tab.getX() > dusty_tab.getRight());
    CHECK(picker.mine_bounds().getX() > lofi_tab.getRight());
    CHECK(picker.mine_bounds().getRight() <= 960);
    CHECK(lofi_tab.getWidth() >= u::sound_picker::tab_min_w);
    CHECK(lofi_tab.getHeight() >= 44);
    CHECK(picker.button_bounds(SoundPickerPanel::Button::more_packs).isEmpty());

    // LO-FI's tab: its header line (stamped), its rows by group.
    CHECK(picker.tab_line_text() == utf8("LO-FI 1.0 \xc2\xb7 7 SOUNDS"));
    CHECK(picker.tab_licence_text() == utf8("LICENSED TO Ana P\xc3\xa9rez"));
    const auto line = picker.button_bounds(SoundPickerPanel::Button::tab_line);
    REQUIRE_FALSE(line.isEmpty());
    CHECK(line.getY() >= lofi_tab.getBottom());
    CHECK(titles(picker.tab_rows()) == std::vector<std::string>{"KEYS", "DRUMS", "BASS & GUITAR", "TEXTURES"});
    CHECK(picker.tab_order().size() == 7);
    for (std::size_t i = 0; i < picker.tab_order().size(); ++i) {
        const auto r = picker.tile_bounds(i);
        REQUIRE_FALSE(r.isEmpty());
        CHECK(r.getY() >= line.getBottom());
    }
    CHECK(picker.header_licence_bounds().isEmpty()); // in the line
    (void)picker.createComponentSnapshot(picker.getLocalBounds()); // it paints
    // Lower (the bottom row at 220): no room for the line without losing a
    // line of rows: the licence moves to the picker's header, at its right.
    picker.setBounds(0, 0, 960, 292);
    CHECK(picker.button_bounds(SoundPickerPanel::Button::tab_line).isEmpty());
    const auto in_header = picker.header_licence_bounds();
    REQUIRE_FALSE(in_header.isEmpty());
    CHECK(in_header.getRight() < picker.button_bounds(SoundPickerPanel::Button::install_pack).getX());
    CHECK(in_header.getBottom() <= lofi_tab.getY());
    CHECK(in_header.getWidth() >= 150);
    (void)picker.createComponentSnapshot(picker.getLocalBounds());
    picker.setBounds(0, 0, 960, 448);

    // DUSTY's tab: unstamped (no licence line), KEYS and its own TAPES.
    tap_at(dusty_tab.getCentre());
    CHECK(shown_name() == "DUSTY");
    CHECK(picker.tab_licence_text().isEmpty());
    CHECK(titles(picker.tab_rows()) == std::vector<std::string>{"KEYS", "TAPES"});
    // A tap loads off the message thread; the track takes the name.
    press_at(picker.tile_bounds(place_of("DUST KEYS")).getCentre());
    CHECK(picker.loading_pack_sound());
    CHECK(picker.line() == "LOADING DUST KEYS...");
    picker.finish_pack_load();
    frame();
    CHECK(name == "DUST KEYS");
    CHECK(picker.line() == "DUST KEYS LOADED");
    CHECK(picker.picker().loaded());
    CHECK(model.state().tracks[0].keymap);
    // ▶ through the tab, round at the end.
    tap_at(picker.button_bounds(SoundPickerPanel::Button::next).getCentre());
    picker.finish_pack_load();
    frame();
    CHECK(name == "OLD TAPE");
    tap_at(picker.button_bounds(SoundPickerPanel::Button::next).getCentre());
    picker.finish_pack_load();
    frame();
    CHECK(name == "DUST KEYS");
    CHECK(shown_name() == "DUSTY");

    // On LO-FI, ◀ with none of it lit: its last, RAIN.
    tap_at(lofi_tab.getCentre());
    CHECK(shown_name() == "LO-FI");
    tap_at(picker.button_bounds(SoundPickerPanel::Button::prev).getCentre());
    picker.finish_pack_load();
    frame();
    CHECK(name == "RAIN");
    tap_at(picker.button_bounds(SoundPickerPanel::Button::prev).getCentre());
    picker.finish_pack_load();
    frame();
    CHECK(name == "VINYL");
    // A tile: FELT PIANO.
    tap_at(picker.tile_bounds(place_of("FELT PIANO")).getCentre());
    picker.finish_pack_load();
    frame();
    CHECK(name == "FELT PIANO");
    // A built-in family's tab, then back: PADS shows, LO-FI isn't.
    tap_at(picker.tab_bounds(u::SoundFamily::pads).getCentre());
    CHECK_FALSE(picker.pack_tab_shown());
    CHECK(picker.picker().family() == u::SoundFamily::pads);

    // Issue #456: the set's UNDO, a step a sound loaded: the track as the
    // picker opened; DONE closes.
    while (model.history().can_undo()) {
        REQUIRE(model.history().undo() == u::SetHistory::Outcome::done);
    }
    tap_at(picker.button_bounds(SoundPickerPanel::Button::done).getCentre());
    CHECK_FALSE(picker.is_open());
    CHECK(model.track_sound(0) == before);

    // Reopened on a track named after a LO-FI sound: its tab, lit.
    picker.open(0, "SUB BASS");
    picker.finish_pack_listing();
    frame();
    CHECK(shown_name() == "LO-FI");
    const auto current = picker.instrument_current();
    REQUIRE(current.has_value());
    CHECK(picker.pack_sounds()[current->index].name == "SUB BASS");

    // The tab takes a MIDI learn (by the pack's key); learning, it isn't shown.
    picker.show_instruments();
    learn.start();
    tap_at(picker.pack_tab_bounds(1).getCentre());
    CHECK(learn.target() == "sound_sounds_pack_lo-fi");
    CHECK(picker.instruments_shown());
    (void)picker.createComponentSnapshot(picker.getLocalBounds()); // the learn tags paint
    learn.stop();
    // The mapping's action: by key; one not installed says so.
    CHECK(picker.show_pack_key("dusty"));
    CHECK(shown_name() == "DUSTY");
    CHECK_FALSE(picker.show_pack_key("nope"));
    CHECK(picker.line() == "NO PACK NOPE INSTALLED");
    CHECK(picker.line_warns());
    CHECK(shown_name() == "DUSTY");
    tap_at(picker.button_bounds(SoundPickerPanel::Button::done).getCentre());
    CHECK_FALSE(picker.is_open());

    // Two more packs: four pack tabs at 1280: one at a time, MORE after it.
    (void)make_pack(packs, "acme-1.0.0.punk3pack", "ACME", {{"ANVIL", "drums"}});
    (void)make_pack(packs, "zed-1.0.0.punk3pack", "ZED", {{"Z PAD", "textures"}});
    // Asked for by the mapping before the listing is in: shown when it comes.
    picker.open(0, "TRACK 01");
    CHECK_FALSE(picker.show_pack_key("zed"));
    picker.finish_pack_listing();
    frame();
    CHECK(tab_names() == std::vector<std::string>{"ACME", "DUSTY", "LO-FI", "ZED"});
    CHECK(shown_name() == "ZED");
    const auto more = picker.button_bounds(SoundPickerPanel::Button::more_packs);
    REQUIRE_FALSE(more.isEmpty());
    CHECK(more.getHeight() >= 44);
    CHECK(picker.mine_bounds().getX() > more.getRight());
    CHECK(picker.mine_bounds().getRight() <= 960);
    // ZED's window: ZED alone on the row.
    CHECK_FALSE(picker.pack_tab_bounds(3).isEmpty());
    for (std::size_t k = 0; k < 3; ++k) {
        CHECK(picker.pack_tab_bounds(k).isEmpty());
    }
    // MORE: round to ACME, then DUSTY; the slot stays where it is.
    const auto slot = picker.pack_tab_bounds(3);
    tap_at(more.getCentre());
    CHECK(picker.pack_tab_bounds(0) == slot);
    CHECK(picker.pack_tab_bounds(3).isEmpty());
    CHECK(shown_name() == "ZED"); // MORE only shows the others' tabs
    tap_at(more.getCentre());
    CHECK(picker.pack_tab_bounds(1) == slot);
    tap_at(slot.getCentre());
    CHECK(shown_name() == "DUSTY");
    (void)picker.createComponentSnapshot(picker.getLocalBounds());
    tap_at(picker.button_bounds(SoundPickerPanel::Button::done).getCentre());
}

// Not run with the suites ([.]): pack tabs as PNGs into PUN_SNAPSHOT_DIR, at
// the SOUND block's sizes in a 1280 and a 1920 wide window: two packs
// (LO-FI stamped, its tab shown) and five (MORE at 1280).
TEST_CASE("pack tabs ui: snapshots", "[.][ui][packs][snapshot]")
{
    const juce::String out_env = juce::SystemStats::getEnvironmentVariable("PUN_SNAPSHOT_DIR", {});
    if (out_env.isEmpty()) {
        SKIP("PUN_SNAPSHOT_DIR not set");
    }
    const fs::path out(out_env.toWideCharPointer());
    fs::create_directories(out);
    juce::ScopedJuceInitialiser_GUI juce_init;
    TempDir t;
    const fs::path packs = t.dir / "packs";
    fs::create_directories(packs);
    (void)make_pack(packs, "basic.punk3pack", "BASIC INSTRUMENTS", basic_sounds);
    (void)make_pack(packs, "lofi.punk3pack", "LO-FI", lofi_sounds, "Ana P\xc3\xa9rez");
    (void)make_pack(packs, "dusty.punk3pack", "DUSTY", dusty_sounds);
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    SoundPickerPanel picker(model);
    picker.set_library(&pun::app::factory_sounds());
    picker.set_packs_folder(packs);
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
    const auto shoot_sizes = [&](const std::string& tag) {
        shoot(1440, 652, "pack-tabs-" + tag + "-1920x1080.png");
        shoot(960, 448, "pack-tabs-" + tag + "-1280x720-folded.png");
        shoot(960, 292, "pack-tabs-" + tag + "-1280x720.png");
    };
    picker.open(0, "TRACK 01");
    picker.finish_pack_listing();
    REQUIRE(picker.show_pack_key("lo-fi"));
    picker.step(1); // FELT PIANO lit
    picker.finish_pack_load();
    shoot_sizes("lofi");
    REQUIRE(picker.show_pack_key("dusty"));
    shoot_sizes("dusty");
    picker.done();
    // Five pack tabs: even at 1920, MORE at 1280.
    (void)make_pack(packs, "acme.punk3pack", "ACME", {{"ANVIL", "drums"}});
    (void)make_pack(packs, "zed.punk3pack", "ZED", {{"Z PAD", "textures"}});
    (void)make_pack(packs, "tape.punk3pack", "TAPE WORKS", {{"HISS", "textures"}});
    picker.open(0, "TRACK 01");
    picker.finish_pack_listing();
    REQUIRE(picker.show_pack_key("lo-fi"));
    shoot_sizes("five");
    picker.done();
}
