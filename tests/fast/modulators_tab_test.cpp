// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The MODULATORS tab (issue #120), the plain part: the layout at 1280 / 1920
// / 2560 and 64 / 220 / 400 (8 tiles of 128 x 99 paged at 220, 16 at 400, 16
// mini tiles at 64; 44 px zones, inside the block, nothing overlapping), the
// tiles' texts per type, the trace buffer and its geometry, the tile zones
// and taps, MIDI learn's names, the demo states; and end to end with an
// engine: the bank, ON and the target counts through the view model, an
// empty slot's tap adding an LFO, and a rendered modulator's output in the
// readout and its trace.

#include <pun/engine/engine.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <vector>

using Catch::Approx;
using pun::engine::ModType;
using pun::engine::ModulatorSettings;
using pun::ui::BottomHeight;
using pun::ui::ModAction;
using pun::ui::ModTrace;
using pun::ui::ModZone;
using pun::ui::Rect;

namespace {

bool overlaps(const Rect& a, const Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

bool inside(const Rect& inner, const Rect& outer)
{
    return inner.x >= outer.x && inner.y >= outer.y && inner.right() <= outer.right() && inner.bottom() <= outer.bottom();
}

template <typename E>
std::size_t at(E e)
{
    return static_cast<std::size_t>(e);
}

void render(pun::engine::Engine& engine, std::uint32_t frames)
{
    std::vector<float> l(frames), r(frames);
    float* outputs[] = {l.data(), r.data()};
    engine.render(nullptr, 0, outputs, 2, frames);
    pun::engine::Event e{};
    while (engine.pop_event(e)) {
    }
}

} // namespace

TEST_CASE("modulators tab: layout at 64 / 220 / 400 across widths", "[ui][modulators]")
{
    for (const int width : {1096, 1736, 2376}) {
        const Rect block{0, 0, width, 220};
        // 220: 8 tiles of 128 x 99 (0064), paged.
        for (std::size_t page = 0; page < 2; ++page) {
            const auto L = pun::ui::layout_modulators(width, BottomHeight::normal, page);
            CHECK_FALSE(L.mini);
            CHECK(L.first == page * 8);
            CHECK(L.shown == 8);
            std::vector<Rect> parts{L.info, L.page, L.height_tile, L.editor};
            for (std::size_t m = 0; m < 16; ++m) {
                const auto& t = L.tile[m];
                if (m / 8 != page) {
                    CHECK(t.empty());
                    continue;
                }
                CHECK(t.w == 128);
                CHECK(t.h == 99);
                CHECK(inside(t, block));
                parts.push_back(t);
            }
            for (std::size_t i = 0; i < parts.size(); ++i) {
                CHECK_FALSE(parts[i].empty());
                CHECK(inside(parts[i], block));
                for (std::size_t j = i + 1; j < parts.size(); ++j) {
                    CHECK_FALSE(overlaps(parts[i], parts[j]));
                }
            }
            CHECK(L.page.w >= 44);
            CHECK(L.page.h >= 44);
            CHECK(L.height_tile.h >= 44);
            // The tiles in reading order: M1-M4 on top, M5-M8 below.
            CHECK(L.tile[page * 8 + 1].x > L.tile[page * 8].x);
            CHECK(L.tile[page * 8 + 4].y > L.tile[page * 8].y);
            CHECK(L.tile[page * 8 + 4].x == L.tile[page * 8].x);
            // The editor's place: right of the tiles, the rest of the row.
            CHECK(L.editor.x > L.tile[page * 8 + 3].right());
            CHECK(L.editor.right() == width - pun::ui::mods::pad);
        }
        CHECK(pun::ui::layout_modulators(width, BottomHeight::normal, 0).editor.w == width - 600 - 4);

        // 400: all 16, 4 x 4, no PAGE.
        {
            const Rect b400{0, 0, width, 400};
            const auto L = pun::ui::layout_modulators(width, BottomHeight::grown, 1);
            CHECK(L.first == 0);
            CHECK(L.shown == 16);
            CHECK(L.page.empty());
            std::vector<Rect> parts{L.info, L.height_tile, L.editor};
            for (std::size_t m = 0; m < 16; ++m) {
                CHECK(L.tile[m].w == 128);
                CHECK(L.tile[m].h == 95);
                parts.push_back(L.tile[m]);
            }
            for (std::size_t i = 0; i < parts.size(); ++i) {
                CHECK(inside(parts[i], b400));
                for (std::size_t j = i + 1; j < parts.size(); ++j) {
                    CHECK_FALSE(overlaps(parts[i], parts[j]));
                }
            }
            CHECK(L.tile[12].y > L.tile[8].y);
            CHECK(L.tile[15].bottom() <= 396);
        }

        // 64: a row of 16 mini tiles and HEIGHT.
        {
            const Rect b64{0, 0, width, 64};
            const auto L = pun::ui::layout_modulators(width, BottomHeight::folded, 1);
            CHECK(L.mini);
            CHECK(L.shown == 16);
            CHECK(L.editor.empty());
            CHECK(L.page.empty());
            CHECK(L.info.empty());
            std::vector<Rect> parts{L.height_tile};
            for (std::size_t m = 0; m < 16; ++m) {
                CHECK(L.tile[m].w >= 44);
                CHECK(L.tile[m].h == 56);
                CHECK(L.tile[m].w == L.tile[0].w);
                parts.push_back(L.tile[m]);
            }
            for (std::size_t i = 0; i < parts.size(); ++i) {
                CHECK(inside(parts[i], b64));
                for (std::size_t j = i + 1; j < parts.size(); ++j) {
                    CHECK_FALSE(overlaps(parts[i], parts[j]));
                }
            }
            CHECK(L.height_tile.right() == width - 4);
        }
    }
    // The mini tiles' width: 60 px at 1280 (1096 px of row), 100 at 1920.
    CHECK(pun::ui::layout_modulators(1096, BottomHeight::folded, 0).tile[0].w == 60);
    CHECK(pun::ui::layout_modulators(1736, BottomHeight::folded, 0).tile[0].w == 100);
}

TEST_CASE("modulators tab: tile zones", "[ui][modulators]")
{
    const auto z = pun::ui::mod_tile_zones(128, 99, false);
    CHECK(z.on == Rect{0, 0, 44, 44});
    CHECK(z.asn == Rect{84, 0, 44, 44});
    CHECK(z.body == Rect{0, 44, 128, 55});
    CHECK(pun::ui::mod_tile_zone(128, 99, false, 10, 10) == ModZone::on);
    CHECK(pun::ui::mod_tile_zone(128, 99, false, 120, 30) == ModZone::asn);
    CHECK(pun::ui::mod_tile_zone(128, 99, false, 64, 20) == ModZone::body);
    CHECK(pun::ui::mod_tile_zone(128, 99, false, 10, 60) == ModZone::body);
    const auto mz = pun::ui::mod_tile_zones(60, 56, true);
    CHECK(mz.on.empty());
    CHECK(mz.asn == Rect{0, 36, 60, 20});
    CHECK(pun::ui::mod_tile_zone(60, 56, true, 5, 5) == ModZone::body);
    CHECK(pun::ui::mod_tile_zone(60, 56, true, 5, 50) == ModZone::asn);
}

TEST_CASE("modulators tab: what a tile says, per type", "[ui][modulators]")
{
    using namespace pun::engine;
    CHECK(pun::ui::mod_type_name(ModType::lfo) == "LFO");
    CHECK(pun::ui::mod_type_name(ModType::random) == "RANDOM");
    CHECK(pun::ui::mod_type_name(ModType::none).empty());
    CHECK(pun::ui::mod_slot_name(0) == "M1");
    CHECK(pun::ui::mod_slot_name(15) == "M16");
    CHECK(pun::ui::mod_track_text(2.0f) == "T03");
    CHECK(pun::ui::mod_track_text(255.0f) == "SEL");
    CHECK(pun::ui::mod_targets_text(0) == "-");
    CHECK(pun::ui::mod_targets_text(12) == "12");
    CHECK(pun::ui::modulator_summary(ModulatorSettings{}).empty());

    const auto d = pun::ui::parse_modulators_demo("full");
    REQUIRE(d);
    const std::vector<std::string> want{
        "SINE \xc2\xb7 1 BAR",
        "S&H \xc2\xb7 1/8T \xc2\xb7 NOTE T02",
        "ADSR \xc2\xb7 NOTE T01",
        "AD \xc2\xb7 GRID 1/4",
        "VEL \xc2\xb7 T01 \xc2\xb7 HOLD",
        "PITCH \xc2\xb7 SEL \xc2\xb7 FALL",
        "1/16 \xc2\xb7 SEED 42",
        "NOTE T02 \xc2\xb7 SEED 7",
        "16 STEPS \xc2\xb7 1/16",
        "8 STEPS \xc2\xb7 1/8 \xc2\xb7 SCENE",
        "62% \xc2\xb7 20 MS",
        "25% \xc2\xb7 1.5 S",
        "TRI \xc2\xb7 0.50 HZ \xc2\xb7 SCENE",
        "SAW \xc2\xb7 2 BARS D",
        "1/4 \xc2\xb7 SEED 1234",
        "80% \xc2\xb7 0 MS",
    };
    for (std::size_t m = 0; m < 16; ++m) {
        CHECK(pun::ui::modulator_summary(d->bank[m]) == want[m]);
    }
    // NOTE on aftertouch: no HOLD / FALL (it follows the pressure).
    auto at_src = default_modulator_settings(ModType::note);
    at_src.values[at(NoteSetting::source)] = static_cast<float>(NoteSource::aftertouch);
    CHECK(pun::ui::modulator_summary(at_src) == "AT \xc2\xb7 T01");
    // An LFO's rates.
    auto l = default_modulator_settings(ModType::lfo);
    CHECK(pun::ui::lfo_rate_text(l) == "1 BAR");
    l.values[at(LfoSetting::division)] = 3.0f;
    l.values[at(LfoSetting::feel)] = static_cast<float>(LfoFeel::dotted);
    CHECK(pun::ui::lfo_rate_text(l) == "1/4D");
    l.values[at(LfoSetting::rate_mode)] = static_cast<float>(LfoRateMode::free);
    l.values[at(LfoSetting::free_hz)] = 12.5f;
    CHECK(pun::ui::lfo_rate_text(l) == "12.5 HZ");
    // A new slot is an LFO.
    CHECK(pun::ui::new_modulator_settings().type == ModType::lfo);
    CHECK(pun::ui::new_modulator_settings().on);
}

TEST_CASE("modulators tab: the trace buffer, its points and the output bar", "[ui][modulators]")
{
    ModTrace t;
    CHECK(t.size() == 0);
    CHECK(t.last() == 0.0f);
    CHECK(pun::ui::trace_points(t, 100, 30).empty());
    // A point every 1/30 s: frames in between keep nothing.
    CHECK(t.push(0.5f, 1000.0));
    CHECK_FALSE(t.push(0.9f, 1010.0));
    CHECK_FALSE(t.push(0.9f, 1030.0));
    CHECK(t.push(1.5f, 1034.0)); // clamped
    CHECK(t.size() == 2);
    CHECK(t.at(0) == 0.5f);
    CHECK(t.at(1) == 1.0f);
    CHECK(t.revision() == 2);
    // At 144 Hz, 30 points a second on average (the spacing keeps its cadence).
    ModTrace f;
    int kept = 0;
    for (int i = 0; i < 144; ++i) {
        kept += f.push(0.0f, 5000.0 + i * (1000.0 / 144.0)) ? 1 : 0;
    }
    CHECK(kept >= 29);
    CHECK(kept <= 31);
    // Full: the oldest go; at(0) is the oldest kept.
    ModTrace r;
    double now = 0.0;
    for (int i = 0; i < 100; ++i) {
        CHECK(r.push(static_cast<float>(i) / 100.0f, now));
        now += 40.0;
    }
    CHECK(r.size() == ModTrace::capacity);
    CHECK(r.at(0) == Approx(0.36f));
    CHECK(r.last() == Approx(0.99f));
    // A clock that goes back starts again.
    CHECK(r.push(0.0f, 10.0));
    r.clear();
    CHECK(r.size() == 0);

    // Points: the newest at the right edge, the trace growing in from the right.
    const auto pts = pun::ui::trace_points(t, 101, 31);
    REQUIRE(pts.size() == 2);
    CHECK(pts[1].x == 100);
    CHECK(pts[0].x == 62 * 100 / 63);
    CHECK(pts[1].y == 0);  // 1: the top row
    CHECK(pts[0].y == 15); // 0.5: the middle
    ModTrace full;
    for (int i = 0; i < 64; ++i) {
        (void)full.push(0.0f, i * 40.0);
    }
    const auto fp = pun::ui::trace_points(full, 64, 20);
    REQUIRE(fp.size() == 64);
    CHECK(fp.front().x == 0);
    CHECK(fp.back().x == 63);
    CHECK(fp.front().y == 19);

    CHECK(pun::ui::output_bar_fill(0.0f, 40) == 0);
    CHECK(pun::ui::output_bar_fill(0.5f, 40) == 20);
    CHECK(pun::ui::output_bar_fill(2.0f, 40) == 40);
    CHECK(pun::ui::output_bar_fill(0.5f, 0) == 0);
}

TEST_CASE("modulators tab: MIDI learn names, the selection and pages", "[ui][modulators]")
{
    CHECK(pun::ui::mod_action_name({ModAction::Kind::on, 0}) == "mod_m01_on");
    CHECK(pun::ui::mod_action_name({ModAction::Kind::select, 15}) == "mod_m16_select");
    CHECK(pun::ui::mod_action_name({ModAction::Kind::asn, 2}) == "mod_m03_asn");
    CHECK(pun::ui::mod_action_name({ModAction::Kind::page, 0}) == "mod_page");
    for (std::size_t m = 0; m < 16; ++m) {
        for (const auto k : {ModAction::Kind::on, ModAction::Kind::select, ModAction::Kind::asn}) {
            const ModAction a{k, m};
            CHECK(pun::ui::parse_mod_action(pun::ui::mod_action_name(a)) == a);
        }
    }
    CHECK(pun::ui::parse_mod_action("mod_page")->kind == ModAction::Kind::page);
    CHECK_FALSE(pun::ui::parse_mod_action("mod_m17_on"));
    CHECK_FALSE(pun::ui::parse_mod_action("mod_m00_on"));
    CHECK_FALSE(pun::ui::parse_mod_action("mod_m01_off"));
    CHECK_FALSE(pun::ui::parse_mod_action("master_level"));
    CHECK_FALSE(pun::ui::parse_mod_action("mod_x"));

    pun::ui::ModulatorsUi ui;
    CHECK(ui.selected() == 0);
    CHECK(ui.page() == 0);
    ui.select(10);
    CHECK(ui.page() == 1);
    ui.next_page();
    CHECK(ui.page() == 0);
    CHECK(ui.selected() == 10);
    ui.select(99);
    CHECK(ui.selected() == 15);

    CHECK_FALSE(pun::ui::parse_modulators_demo("nope"));
    for (const auto* name : {"bank", "empty", "page2", "full", "off"}) {
        CHECK(pun::ui::parse_modulators_demo(name));
    }
    const auto page2 = pun::ui::parse_modulators_demo("page2");
    CHECK(page2->selected == 10);
    CHECK(page2->page == 1);
    CHECK(pun::ui::parse_modulators_demo("empty")->assignments.empty());
    CHECK_FALSE(pun::ui::parse_modulators_demo("empty")->outputs);
}

TEST_CASE("modulators tab: the bank, ON, taps, target counts and the readout through the view model and an engine",
          "[ui][modulators]")
{
    using namespace pun::engine;
    Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const Command& c) { return engine.push_command(c); });
    double now = 0.0;
    const auto update = [&] {
        now += 20.0;
        return model.update(now);
    };
    (void)update();
    const auto& v = model.modulators();
    CHECK(pun::ui::mod_typed_count(v) == 0);
    CHECK(pun::ui::mod_bank_text(v) == "0 OF 16");

    // The demo's bank: 12 typed, M4 and M12 off, 16 assignments.
    const auto bank = pun::ui::parse_modulators_demo("bank");
    REQUIRE(bank);
    pun::ui::demo_modulators_setup(model, *bank);
    CHECK((update() & pun::ui::dirty_modulators) != 0); // the edits, from the next update
    CHECK(pun::ui::mod_typed_count(v) == 12);
    CHECK(v.assignments == 16);
    CHECK(v.targets[0] == 3);
    CHECK(v.targets[8] == 4);
    CHECK(v.targets[5] == 0);
    CHECK_FALSE(v.settings[3].on);
    CHECK(v.settings[10].type == ModType::macro);
    CHECK(pun::ui::mod_bank_text(v) == "12 OF 16");

    // A tap: ON toggles through the engine; the body only selects.
    pun::ui::ModulatorsUi ui;
    CHECK(pun::ui::tap_modulator(model, ui, 2, ModZone::on));
    CHECK_FALSE(engine.modulation().modulator(2).on);
    CHECK_FALSE(v.settings[2].on);
    CHECK(ui.selected() == 2);
    CHECK(pun::ui::tap_modulator(model, ui, 2, ModZone::on));
    CHECK(engine.modulation().modulator(2).on);
    CHECK_FALSE(pun::ui::tap_modulator(model, ui, 4, ModZone::body));
    CHECK(ui.selected() == 4);
    CHECK_FALSE(pun::ui::tap_modulator(model, ui, 6, ModZone::asn)); // assign mode is #125
    CHECK(ui.selected() == 6);
    CHECK(engine.modulation().modulator(6).type == ModType::random);
    // An empty slot: any tap adds an LFO there and selects it (page 2).
    CHECK(pun::ui::tap_modulator(model, ui, 13, ModZone::on));
    CHECK(engine.modulation().modulator(13).type == ModType::lfo);
    CHECK(engine.modulation().modulator(13).on);
    CHECK(ui.selected() == 13);
    CHECK(ui.page() == 1);
    // A changed setting elsewhere is seen by the poll.
    CHECK(engine.set_modulator_setting(13, at(LfoSetting::shape), 2.0f) == ModResult::ok);
    CHECK((update() & pun::ui::dirty_modulators) != 0);
    CHECK(pun::ui::modulator_summary(v.settings[13]) == "SAW \xc2\xb7 1 BAR");
    // A learned press: ON, select, page; an empty slot is not filled from MIDI.
    CHECK(pun::ui::perform_mod_action(model, ui, {ModAction::Kind::on, 0}));
    CHECK_FALSE(engine.modulation().modulator(0).on);
    CHECK_FALSE(pun::ui::perform_mod_action(model, ui, {ModAction::Kind::on, 15}));
    CHECK(engine.modulation().modulator(15).type == ModType::none);
    CHECK_FALSE(pun::ui::perform_mod_action(model, ui, {ModAction::Kind::select, 9}));
    CHECK(ui.selected() == 9);
    (void)pun::ui::perform_mod_action(model, ui, {ModAction::Kind::page, 0});
    CHECK(ui.page() == 0);
    // Refusals: no type, out of range.
    CHECK_FALSE(model.set_modulator_on(15, true));
    CHECK_FALSE(model.set_modulator_on(16, true));
    // Clear: no type, its targets gone.
    CHECK(model.clear_modulator(8));
    CHECK(v.settings[8].type == ModType::none);
    CHECK(v.targets[8] == 0);
    CHECK(v.assignments == 12);

    // The readout: before any block, nothing; a MACRO rendered puts out its
    // value, into the trace.
    CHECK(v.readout_serial == 0);
    CHECK(v.output[10] == 0.0f);
    for (int b = 0; b < 8; ++b) {
        render(engine, 256);
    }
    (void)update();
    CHECK(v.readout_serial > 0);
    CHECK(v.output[10] == Approx(0.62f).margin(1e-4));
    CHECK(v.sounding[10]);
    CHECK_FALSE(v.sounding[11]); // off
    CHECK(v.traces[10].last() == Approx(0.62f).margin(1e-4));
    CHECK(v.output[15] == 0.0f);         // empty
    CHECK(v.traces[15].size() == 0);
    // A trace keeps a point per 1/30 s.
    const auto before = v.traces[10].size();
    for (int i = 0; i < 10; ++i) {
        (void)update(); // 20 ms apart
    }
    CHECK(v.traces[10].size() > before + 4);
    CHECK(v.traces[10].size() < before + 8);
    // A cleared slot drops its trace.
    CHECK(model.clear_modulator(10));
    (void)update();
    CHECK(v.traces[10].size() == 0);

    // The demo's outputs: from the settings, without a device.
    const auto lfo = pun::ui::new_modulator_settings();
    const float a = pun::ui::demo_modulator_output(lfo, 0, 0.0, 120.0);
    const float b = pun::ui::demo_modulator_output(lfo, 0, 500.0, 120.0); // a quarter of a 2 s bar
    CHECK(a == Approx(0.5f).margin(1e-3));
    CHECK(b == Approx(1.0f).margin(1e-3));
    for (std::size_t m = 0; m < 16; ++m) {
        for (const double t : {0.0, 123.0, 4567.0}) {
            const float o = pun::ui::demo_modulator_output(bank->bank[m], m, t, 120.0);
            CHECK(o >= 0.0f);
            CHECK(o <= 1.0f);
        }
    }
}
