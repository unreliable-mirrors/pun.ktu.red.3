// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// IMPORT... (issue #199, ADR 0223), the plain part: the chooser's filter and
// the drop's test, the flow (parse, the 1 GB question, apply, the report a
// page at a time), the box's layout, plan_import applied through the view
// model and undone exactly, the words, and SHAPE's keymap view (the zone
// count and key span, the per-zone controls hidden, the shared ones kept),
// the TRACKS cell and SOUND IN's root line.

#include <pun/engine/engine.hpp>
#include <pun/engine/keymap.hpp>
#include <pun/ui/factory_sounds.hpp>
#include <pun/ui/import_sound.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/sound_in.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace e = pun::engine;
namespace u = pun::ui;
using u::ImportFlow;
using u::ShapeCtl;

namespace {

std::shared_ptr<const e::Sample> tone(std::int64_t frames, double hz = 220.0)
{
    std::vector<float> v(static_cast<std::size_t>(frames));
    for (std::int64_t i = 0; i < frames; ++i) {
        v[static_cast<std::size_t>(i)] =
            static_cast<float>(0.5 * std::sin(2.0 * 3.141592653589793 * hz * static_cast<double>(i) / 48000.0));
    }
    return e::Sample::make_mono(48000.0, v);
}

// `ranges` ranges of 3 keys from 21, `layers` velocity layers each.
std::vector<e::KeymapZone> zones(int ranges, int layers)
{
    std::vector<e::KeymapZone> out;
    for (int r = 0; r < ranges; ++r) {
        const auto s = tone(2400, 110.0 * (1 + r));
        for (int v = 0; v < layers; ++v) {
            e::KeymapZone z;
            z.sample = s;
            z.key_lo = static_cast<std::uint8_t>(21 + r * 3);
            z.key_hi = static_cast<std::uint8_t>(23 + r * 3);
            z.root_key = static_cast<std::uint8_t>(22 + r * 3);
            z.vel_lo = static_cast<std::uint8_t>(1 + v * (127 / layers));
            z.vel_hi = static_cast<std::uint8_t>(v + 1 == layers ? 127 : (v + 1) * (127 / layers));
            out.push_back(z);
        }
    }
    return out;
}

u::ImportedSound imported(std::vector<e::KeymapZone> z, std::vector<std::string> report = {},
                          std::uint64_t bytes = 1000)
{
    u::ImportedSound s;
    s.ok = true;
    s.name = "Grand Piano";
    s.zones = std::move(z);
    s.report = std::move(report);
    s.audio_bytes = bytes;
    return s;
}

} // namespace

TEST_CASE("import sound: the file filter and the drop's test", "[ui][import]")
{
    CHECK(u::import_file_patterns == "*.sfz;*.dspreset");
    CHECK(u::import_kind("C:/a/piano.sfz") == u::ImportKind::sfz);
    CHECK(u::import_kind("C:/a/PIANO.SFZ") == u::ImportKind::sfz);
    CHECK(u::import_kind("C:/a/keys.dspreset") == u::ImportKind::dspreset);
    CHECK(u::import_kind("C:/a/Keys.DSPreset") == u::ImportKind::dspreset);
    CHECK_FALSE(u::is_import_file("C:/a/tone.wav"));
    CHECK_FALSE(u::is_import_file("C:/a/sfz"));
    CHECK_FALSE(u::is_import_file("C:/a/set.punk3"));
    CHECK_FALSE(u::is_import_file("C:/a/piano.sfz.txt"));
    CHECK(u::is_import_file("C:/a/b c/piano 2.sfz"));
}

TEST_CASE("import sound: the words", "[ui][import]")
{
    CHECK(u::import_track_name("Grand Piano (v2)") == "GRAND PIANO V2");
    CHECK(u::import_track_name("a very long instrument name") == "A VERY LONG INST");
    CHECK(u::import_track_name("???") == "IMPORT");
    CHECK(u::imported_text("grand", 120) == "IMPORTED GRAND \xc2\xb7 120 ZONES");
    CHECK(u::imported_text("grand", 1) == "IMPORTED GRAND \xc2\xb7 1 ZONE");
    CHECK(u::cant_import_text("no playable samples: x") == "CAN'T IMPORT: NO PLAYABLE SAMPLES: X");
    CHECK(u::cant_import_text("") == "CAN'T IMPORT: UNKNOWN");
    CHECK(u::importing_text("C:/x/Grand.sfz") == "IMPORTING GRAND.SFZ...");
    CHECK(u::audio_size_text(std::uint64_t{3} << 29) == "1.5 GB");
    CHECK(u::audio_size_text(std::uint64_t{820} << 20) == "820 MB");
    CHECK(u::audio_size_text(100) == "1 KB");
    CHECK(u::ask_title_text("grand", std::uint64_t{3} << 29) == "GRAND HAS 1.5 GB OF AUDIO");
}

TEST_CASE("import sound: the flow, the budget question and the report pages", "[ui][import]")
{
    ImportFlow f;
    CHECK(f.stage() == ImportFlow::Stage::idle);
    REQUIRE(f.begin("a.sfz"));
    CHECK(f.stage() == ImportFlow::Stage::parsing);
    CHECK(f.busy());
    CHECK_FALSE(f.begin("b.sfz")); // one at a time
    CHECK(f.path() == "a.sfz");

    // A failed parse: IDLE with its reason.
    u::ImportedSound bad;
    bad.error = "BAD XML: line 3";
    CHECK(f.parsed(bad) == ImportFlow::Next::fail);
    CHECK(f.stage() == ImportFlow::Stage::idle);
    CHECK(f.reason() == "BAD XML: line 3");
    REQUIRE(f.begin("a.sfz"));
    CHECK(f.parsed(u::ImportedSound{}) == ImportFlow::Next::fail);
    CHECK(f.reason() == "NO PLAYABLE SAMPLES");

    // At the budget it applies; over it, it asks: CANCEL ends it, OK applies.
    REQUIRE(f.begin("a.sfz"));
    CHECK(f.parsed(imported(zones(1, 1), {}, u::import_budget_bytes)) == ImportFlow::Next::apply);
    f.applied(1);
    CHECK(f.stage() == ImportFlow::Stage::idle); // nothing to report
    REQUIRE(f.begin("a.sfz"));
    CHECK(f.parsed(imported(zones(1, 1), {}, u::import_budget_bytes + 1)) == ImportFlow::Next::ask);
    CHECK(f.stage() == ImportFlow::Stage::asking);
    CHECK(f.busy());
    CHECK_FALSE(f.answer(false));
    CHECK(f.stage() == ImportFlow::Stage::idle);
    CHECK_FALSE(f.answer(true)); // not asking any more
    REQUIRE(f.begin("a.sfz"));
    CHECK(f.parsed(imported(zones(1, 1), {"SKIPPED OPCODE: lorand (2)"}, u::import_budget_bytes + 1)) ==
          ImportFlow::Next::ask);
    CHECK(f.answer(true));
    f.applied(3);
    CHECK(f.zones() == 3);
    CHECK(f.stage() == ImportFlow::Stage::report);
    CHECK_FALSE(f.busy());
    f.dismiss();
    CHECK(f.stage() == ImportFlow::Stage::idle);

    // A long report, 4 lines a page: MORE steps round.
    std::vector<std::string> lines;
    for (int i = 0; i < 10; ++i) {
        lines.push_back("SAMPLE MISSING: " + std::to_string(i) + ".wav");
    }
    REQUIRE(f.begin("a.sfz"));
    REQUIRE(f.parsed(imported(zones(2, 1), lines)) == ImportFlow::Next::apply);
    f.applied(2);
    REQUIRE(f.stage() == ImportFlow::Stage::report);
    CHECK(f.report_pages(4) == 3);
    CHECK(f.first_line(4) == 0);
    f.next_report_page(4);
    CHECK(f.first_line(4) == 4);
    f.next_report_page(4);
    CHECK(f.first_line(4) == 8);
    f.next_report_page(4);
    CHECK(f.first_line(4) == 0);
    // Closing the picker: back to IDLE.
    f.cancel();
    CHECK(f.stage() == ImportFlow::Stage::idle);
    REQUIRE(f.begin("a.sfz"));
    f.cancel();
    CHECK_FALSE(f.busy());
}

TEST_CASE("import sound: the box's layout", "[ui][import]")
{
    const u::Rect body{8, 104, 944, 192};
    const auto ask = u::layout_import_box(body, true, 0);
    CHECK(ask.box == body);
    CHECK_FALSE(ask.ok.empty());
    CHECK_FALSE(ask.cancel.empty());
    CHECK(ask.cancel.right() <= ask.ok.x);
    CHECK(ask.ok.h >= 44);
    CHECK(ask.ok.bottom() <= body.bottom());
    CHECK(ask.lines.size() == 1);

    const auto few = u::layout_import_box(body, false, 2);
    CHECK(few.cancel.empty());
    CHECK(few.more.empty());
    CHECK(few.lines.size() == 2);
    CHECK(few.per_page >= 2);

    const auto many = u::layout_import_box(body, false, 40);
    CHECK_FALSE(many.more.empty());
    CHECK(many.more.right() <= many.ok.x);
    CHECK(many.lines.size() == many.per_page);
    CHECK(many.per_page < 40);
    for (const auto& r : many.lines) {
        CHECK(r.right() <= many.more.x);
        CHECK(r.bottom() <= body.bottom());
        CHECK(r.y >= many.title.bottom());
    }

    // A low box (1280 x 720: 108 px): the buttons inside it, two lines a page.
    const u::Rect low{8, 108, 944, 108};
    const auto l = u::layout_import_box(low, false, 8);
    CHECK(l.ok.bottom() <= low.bottom());
    CHECK(l.ok.y >= low.y);
    CHECK(l.ok.h >= 44);
    CHECK(l.per_page == 2);
    CHECK_FALSE(l.more.empty());
    const auto a = u::layout_import_box(low, true, 0);
    CHECK(a.cancel.bottom() <= low.bottom());
    CHECK(a.lines.front().bottom() <= low.bottom());
}

TEST_CASE("import sound: plan_import applied through the view model and undone exactly", "[ui][import]")
{
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);

    // A track with a sample A, a sample B and its own envelope and filter.
    e::SamplerZone z;
    z.sample = tone(9600);
    z.b.sample = tone(4800, 330.0);
    z.amp.attack_seconds = 0.05;
    z.filter.type = e::FilterType::low_pass;
    z.filter.cutoff_hz = 900.0;
    REQUIRE(model.publish_zone(0, z));
    (void)model.update(10.0);
    const auto before = model.track_sound(0);

    auto sound = imported(zones(30, 4));
    e::AmpEnvelopeSettings env;
    env.attack_seconds = 0.0;
    env.release_seconds = 0.4;
    sound.envelope = env;
    const auto plan = u::plan_import(before, sound);
    CHECK(plan.track.a.keymap.size() == 120);
    CHECK(plan.track.a.audio == nullptr);
    CHECK(plan.track.amp == env);
    CHECK(plan.track.b == before.track.b);
    CHECK(plan.track.filter == before.track.filter);
    CHECK(plan.channel == before.channel);
    CHECK(plan.modulators == before.modulators);

    REQUIRE(model.apply_track_sound(0, plan));
    const auto now = model.track_zone(0);
    REQUIRE(now.has_value());
    const auto* km = e::keymap_of(*now, e::SoundSlot::a);
    REQUIRE(km != nullptr);
    CHECK(km->size() == 120);
    CHECK(now->amp.release_seconds == env.release_seconds);
    CHECK(now->b.sample != nullptr);
    CHECK(model.state().tracks[0].has_sound);
    CHECK(model.state().tracks[0].keymap);
    (void)model.update(1000.0); // the polls keep it
    CHECK(model.state().tracks[0].keymap);
    CHECK(model.state().tracks[0].has_sound);

    // Without an envelope in the file, the track's stays.
    auto no_env = imported(zones(2, 1));
    CHECK(u::plan_import(before, no_env).track.amp == before.track.amp);
    // Nothing to import: the track as it is.
    CHECK(u::plan_import(before, u::ImportedSound{}) == before);

    // UNDO (the picker's: the track as it opened) restores it exactly.
    REQUIRE(model.apply_track_sound(0, before));
    (void)model.update(2000.0);
    CHECK(model.track_sound(0) == before);
    CHECK_FALSE(model.state().tracks[0].keymap);
}

TEST_CASE("import sound: SHAPE's keymap view, the TRACKS cell and the root line", "[ui][import][shape]")
{
    const auto km = e::Keymap::make(zones(30, 4));
    REQUIRE(km != nullptr);
    // A-1 (21) to C7 (110), C3 = 60.
    CHECK(u::keymap_text(*km) == "KEYMAP \xc2\xb7 120 ZONES \xc2\xb7 A-1 TO D7");
    const auto one = e::Keymap::make(zones(1, 1));
    REQUIRE(one != nullptr);
    CHECK(u::keymap_text(*one) == "KEYMAP \xc2\xb7 1 ZONE \xc2\xb7 A-1 TO B-1");

    // The bar: whole octaves around the span, the four layers in four lanes.
    const auto bars = u::keymap_bars(*km);
    CHECK(bars.first_key == 12);
    CHECK(bars.last_key == 119);
    CHECK(bars.lanes == 4);
    REQUIRE(bars.zones.size() == 120);
    CHECK(bars.zones[0].key_lo == 21);
    CHECK(bars.zones[0].key_hi == 23);
    CHECK(bars.zones[0].lane != bars.zones[1].lane); // two layers of one range
    CHECK(bars.zones[0].lane == bars.zones[4].lane); // the next range shares the lane
    CHECK(u::keymap_bars(*km, 2).lanes == 2);

    e::SamplerZone z;
    z.keymap = km;
    z.filter.type = e::FilterType::low_pass;
    const auto a = u::shape_sound(z, e::SoundSlot::a);
    CHECK(a.present);
    CHECK(a.is_keymap());
    CHECK_FALSE(a.shapeable);
    CHECK_FALSE(a.has_wave());
    CHECK_FALSE(u::shape_sound(z, e::SoundSlot::b).present);
    const std::array<u::ShapeSound, 2> sounds{a, u::shape_sound(z, e::SoundSlot::b)};
    CHECK(u::shape_readout(z, sounds, {}, false).starts_with("KEYMAP \xc2\xb7 120 ZONES"));
    CHECK(u::shape_root_text(z, {}, e::SoundSlot::a) == u::keymap_text(*km));

    // The per-zone controls hidden; the shared ones there.
    const auto view = u::shape_sound_view(z, e::SoundSlot::a);
    CHECK(view.keymap);
    CHECK_FALSE(view.osc);
    CHECK_FALSE(view.slices);
    CHECK_FALSE(view.bars);
    CHECK_FALSE(view.warp);
    for (const auto c : {ShapeCtl::play, ShapeCtl::time_mode, ShapeCtl::time_value, ShapeCtl::time_readout,
                         ShapeCtl::root_down, ShapeCtl::root_up, ShapeCtl::root_fine, ShapeCtl::set_root,
                         ShapeCtl::loop_on, ShapeCtl::crossfade, ShapeCtl::tempo, ShapeCtl::keep_pitch, ShapeCtl::warp,
                         ShapeCtl::slice_mode, ShapeCtl::osc_wave, ShapeCtl::a_oct}) {
        CHECK_FALSE(u::shape_ctl_in_view(c, u::EnvView::amp, view));
    }
    for (const auto c : {ShapeCtl::sound, ShapeCtl::attack, ShapeCtl::release, ShapeCtl::direction,
                         ShapeCtl::filter_type, ShapeCtl::cutoff, ShapeCtl::fm_amount, ShapeCtl::balance,
                         ShapeCtl::b_offset, ShapeCtl::load_into_a, ShapeCtl::osc_into_a, ShapeCtl::sounds,
                         ShapeCtl::save_sound}) {
        CHECK(u::shape_ctl_in_view(c, u::EnvView::amp, view));
    }
    CHECK(u::shape_ctl_in_view(ShapeCtl::filter_attack, u::EnvView::filter, view));
    CHECK(u::shape_ctl_in_view(ShapeCtl::fm_attack, u::EnvView::fm, view));
    // Laid out: the shared ones placed and shown, the hidden ones not.
    const auto l = u::layout_shape_controls({0, 0, 1880, 400}, 0, u::EnvView::amp, view);
    CHECK(l.shown[static_cast<std::size_t>(ShapeCtl::attack)]);
    CHECK(l.shown[static_cast<std::size_t>(ShapeCtl::cutoff)]);
    CHECK_FALSE(l.shown[static_cast<std::size_t>(ShapeCtl::time_mode)]);
    CHECK_FALSE(l.shown[static_cast<std::size_t>(ShapeCtl::loop_on)]);
    // A sample in B: B's own view is a sample's.
    z.b.sample = tone(4800);
    const auto bview = u::shape_sound_view(z, e::SoundSlot::b);
    CHECK_FALSE(bview.keymap);
    CHECK(u::shape_ctl_in_view(ShapeCtl::time_mode, u::EnvView::amp, bview));
    // The oscillator wins over a keymap.
    z.osc.wave = e::OscWave::saw;
    CHECK_FALSE(u::shape_sound_view(z, e::SoundSlot::a).keymap);
    CHECK(u::shape_sound(z, e::SoundSlot::a).is_osc());

    // The TRACKS cell and SOUND IN's root line.
    u::TrackView t;
    t.has_sound = true;
    t.keymap = true;
    CHECK(u::cell_look(t, {}).state == "IDLE KEYMAP");
    CHECK(u::root_text(t) == "KEYMAP: A ROOT PER ZONE");
    t.keymap = false;
    CHECK(u::cell_look(t, {}).state == "IDLE C3");

    // Learnable: IMPORT... has its action and words.
    CHECK(u::sound_action_name({u::SoundActionKind::sounds_import}) == "sound_sounds_import");
    const auto parsed = u::parse_sound_action("sound_sounds_import");
    REQUIRE(parsed.has_value());
    CHECK(parsed->kind == u::SoundActionKind::sounds_import);
}

TEST_CASE("IMPORT... on Android: a folder's instrument and the files copied with it", "[import][android]")
{
    // Issue #274: the instrument's folder is copied in (presets, includes,
    // audio), then its least deep preset is imported.
    CHECK(u::is_import_folder_file("Grand.sfz"));
    CHECK(u::is_import_folder_file("defs.SFZH"));
    CHECK(u::is_import_folder_file("Kit.dspreset"));
    CHECK(u::is_import_folder_file("C4 soft.wav"));
    CHECK(u::is_import_folder_file("loop.FLAC"));
    CHECK(u::is_import_folder_file("pad.ogg"));
    CHECK_FALSE(u::is_import_folder_file("cover.png"));
    CHECK_FALSE(u::is_import_folder_file("manual.pdf"));
    CHECK_FALSE(u::is_import_folder_file("noext"));

    namespace fs = std::filesystem;
    const fs::path root("/files/imports/Grand Piano");
    CHECK(u::import_file_in(root, {root / "samples" / "C4.wav", root / "extra" / "Bright.sfz", root / "Grand.sfz",
                                   root / "Alt.sfz"}) == root / "Alt.sfz");
    CHECK(u::import_file_in(root, {root / "samples" / "C4.wav", root / "presets" / "Kit.dspreset"}) ==
          root / "presets" / "Kit.dspreset");
    CHECK_FALSE(u::import_file_in(root, {root / "C4.wav", root / "cover.png"}).has_value());
    CHECK_FALSE(u::import_file_in(root, {}).has_value());
}
