// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The keymap editor's model (issue #201, ADR 0233): the layout at 1920 and
// 1280, the velocity axis (LINEAR and BANDS), the tiles (round-robin stacks,
// hit-testing, the tap that cycles), the selection, the field edits writing
// one zone, missing samples and overlaps, sounding zones from the playheads,
// the learn names and their words.

#include <pun/engine/keymap.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/keymap_edit.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/shape.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <vector>

namespace e = pun::engine;
namespace u = pun::ui;
using u::KeymapCtl;

namespace {

std::shared_ptr<const e::Sample> tone(std::size_t frames = 4800)
{
    return e::Sample::make_mono(48000.0, std::vector<float>(frames, 0.1f));
}

e::KeymapZone zone(int lo, int hi, int vlo, int vhi, int root, std::uint32_t group = 0)
{
    e::KeymapZone z;
    z.sample = tone();
    z.key_lo = static_cast<std::uint8_t>(lo);
    z.key_hi = static_cast<std::uint8_t>(hi);
    z.vel_lo = static_cast<std::uint8_t>(vlo);
    z.vel_hi = static_cast<std::uint8_t>(vhi);
    z.root_key = static_cast<std::uint8_t>(root);
    z.group = group;
    return z;
}

bool inside(const u::Rect& r, int w, int h)
{
    return r.x >= 0 && r.y >= 0 && r.right() <= w && r.bottom() <= h;
}

} // namespace

TEST_CASE("keymap edit: the layout at 1920 and at 1280", "[ui][keymap]")
{
    // 1920 x 1080: the SOUND block is 1440 x 652 (the bottom row at 220).
    const auto w = u::layout_keymap_edit(1440, 652);
    CHECK_FALSE(w.compact);
    CHECK(w.overview.empty());
    CHECK(w.map.h >= u::keymap_edit::min_map_h);
    CHECK(w.strip.y == w.map.bottom());
    CHECK(w.strip.x == w.map.x);
    CHECK(w.strip.w == w.map.w);
    CHECK_FALSE(w.shared.empty());
    CHECK(inside(w.shared, 1440, 652));
    for (std::size_t i = 0; i < u::keymap_ctl_count; ++i) {
        const auto c = static_cast<KeymapCtl>(i);
        const auto& r = w.rects[i];
        if (c == KeymapCtl::view_down || c == KeymapCtl::view_up || c == KeymapCtl::page) {
            CHECK(r.empty()); // compact only
            continue;
        }
        INFO(u::keymap_action_name(c));
        CHECK_FALSE(r.empty());
        CHECK(r.h >= u::keymap_edit::label_h + 44);
        CHECK(r.w >= 44);
        CHECK(inside(r, 1440, 652));
    }
    // The fields beside the wave, which keeps the mockup's column.
    CHECK(w.wave.w == u::keymap_edit::wave_w_wide);
    CHECK(w.rect(KeymapCtl::key_lo).x > w.wave.right());
    CHECK(w.rect(KeymapCtl::sample).w > w.rect(KeymapCtl::gain).w); // two columns
    // Issue #457: UNDO's room went to ADD ZONE..., SPLIT KEY / VEL and MERGE;
    // DELETE ends the row where UNDO did.
    CHECK(w.rect(KeymapCtl::add).w == 144);
    CHECK(w.rect(KeymapCtl::split_key).w == 120);
    CHECK(w.rect(KeymapCtl::split_vel).w == 120);
    CHECK(w.rect(KeymapCtl::merge).w == 112);
    CHECK(w.rect(KeymapCtl::del).right() == 10 + 520 + 8 + 840 - 8);

    // 1280 x 800 with the bottom row folded: 960 x 528.
    const auto c0 = u::layout_keymap_edit(960, 528, 0);
    CHECK(c0.compact);
    CHECK(c0.pages == 4);
    CHECK_FALSE(c0.overview.empty());
    CHECK(c0.overview.bottom() < c0.map.y);
    CHECK(c0.map.h >= u::keymap_edit::min_map_h);
    CHECK_FALSE(c0.rect(KeymapCtl::view_down).empty());
    CHECK_FALSE(c0.rect(KeymapCtl::view_up).empty());
    CHECK_FALSE(c0.rect(KeymapCtl::key_lo).empty());
    CHECK(c0.rect(KeymapCtl::sample).empty());
    CHECK(c0.shared.empty());
    for (const auto& r : c0.rects) {
        if (!r.empty()) {
            CHECK(inside(r, 960, 528));
        }
    }
    const auto c1 = u::layout_keymap_edit(960, 528, 1);
    CHECK(c1.rect(KeymapCtl::key_lo).empty());
    CHECK_FALSE(c1.rect(KeymapCtl::sample).empty());
    CHECK_FALSE(c1.rect(KeymapCtl::set_root).empty());
    // Issue #202: the EDIT page (ADD ZONE..., SPLIT, MERGE, DELETE); PICK in
    // the actions row on every page, with UNDO's room (issue #457: no UNDO
    // button, ADR 0481).
    const auto ce = u::layout_keymap_edit(960, 528, 2);
    for (const auto c : {KeymapCtl::add, KeymapCtl::split_key, KeymapCtl::split_vel, KeymapCtl::merge, KeymapCtl::del}) {
        INFO(u::keymap_action_name(c));
        CHECK_FALSE(ce.rect(c).empty());
        CHECK(inside(ce.rect(c), 960, 528));
        CHECK(c0.rect(c).empty());
    }
    for (const auto& l : {c0, c1, ce}) {
        CHECK_FALSE(l.rect(KeymapCtl::pick).empty());
        CHECK(l.rect(KeymapCtl::pick).w == 264);
        CHECK(l.rect(KeymapCtl::pick).w >= l.rect(KeymapCtl::pick).h); // never narrower than tall
        CHECK(inside(l.rect(KeymapCtl::pick), 960, 528));
    }
    CHECK(u::keymap_page_name(u::KeymapPage::edit) == "EDIT");
    const auto c2 = u::layout_keymap_edit(960, 528, 3);
    CHECK_FALSE(c2.shared.empty());
    CHECK(inside(c2.shared, 960, 528));
    CHECK(c2.rect(KeymapCtl::gain).empty());
    CHECK(u::layout_keymap_edit(960, 528, 7).page == 3); // clamped

    // The frame: the bottom row folds to 64 on a short window while the
    // editor is open, at most 220 elsewhere; it comes back when it closes.
    CHECK(u::bottom_limit(800, u::View::instrument, false, true) == u::BottomHeight::folded);
    CHECK(u::bottom_limit(800, u::View::instrument, false, false) == u::BottomHeight::normal);
    CHECK(u::bottom_limit(1080, u::View::instrument, false, true) == u::BottomHeight::normal);
    u::FrameOptions o;
    o.width = 1280;
    o.height = 800;
    o.keymap_editor = true;
    o.midi_fx_detail = true;
    const auto f = u::layout_frame(o);
    CHECK(f.bottom_row.h == 64);
    CHECK(f.midi_fx_detail.empty());
    CHECK(f.sound.h == 528);
    CHECK(f.sound.w == 960);
}

TEST_CASE("keymap edit: the velocity axis, LINEAR and BANDS", "[ui][keymap]")
{
    const std::vector<e::KeymapZone> zones{zone(36, 47, 1, 100, 40), zone(36, 47, 101, 127, 40)};
    const u::Rect map{0, 0, 100, 127};
    const auto lin = u::vel_scale(zones, u::VelAxis::linear);
    CHECK(lin.edges == std::vector<int>{0, 100, 127});
    CHECK(u::vel_y(map, lin, 0) == Catch::Approx(127.0));
    CHECK(u::vel_y(map, lin, 127) == Catch::Approx(0.0));
    CHECK(u::vel_y(map, lin, 100) == Catch::Approx(27.0));
    const auto bands = u::vel_scale(zones, u::VelAxis::bands);
    CHECK(u::vel_y(map, bands, 100) == Catch::Approx(63.5)); // two equal bands
    CHECK(u::vel_y(map, bands, 50) == Catch::Approx(127.0 - 31.75));
    CHECK(u::vel_y(map, bands, 127) == Catch::Approx(0.0));
    const auto b = u::vel_bands(bands);
    REQUIRE(b.size() == 2);
    CHECK(b[0] == u::VelBand{1, 100});
    CHECK(u::vel_band_text(b[1]) == "101-127");
    CHECK(u::default_vel_axis(false) == u::VelAxis::linear);
    CHECK(u::default_vel_axis(true) == u::VelAxis::bands);
    // The tiles follow the axis.
    const auto tiles = u::map_tiles(zones);
    const u::KeyView view{36, 12};
    const auto top = u::tile_rect(map, view, bands, tiles[1]);
    REQUIRE(top);
    CHECK(top->y == 0);
    CHECK(top->h == 64);
}

TEST_CASE("keymap edit: tiles, stacks, hit-testing and the round-robin tap", "[ui][keymap]")
{
    std::vector<e::KeymapZone> zones{zone(48, 59, 1, 127, 52), zone(60, 71, 1, 127, 64, 7), zone(60, 71, 1, 127, 64, 7),
                                     zone(60, 71, 1, 127, 64, 7), zone(70, 80, 1, 127, 75)};
    const auto tiles = u::map_tiles(zones);
    REQUIRE(tiles.size() == 3);
    CHECK(tiles[1].stack());
    CHECK(tiles[1].zones == std::vector<std::uint16_t>{1, 2, 3});
    CHECK(u::tile_of_zone(tiles, 3) == std::optional<std::size_t>(1));
    CHECK(u::stack_marks(tiles[1], 2) == "\xe2\x96\xa1\xe2\x96\xa0\xe2\x96\xa1");
    CHECK(u::stack_marks(tiles[0], 0).empty());
    // Tapping a stack: its first member, then the next ones, wrapping.
    CHECK(u::tap_tile(tiles[1], 0) == 1);
    CHECK(u::tap_tile(tiles[1], 1) == 2);
    CHECK(u::tap_tile(tiles[1], 3) == 1);
    CHECK(u::tap_tile(tiles[0], 0) == 0);
    CHECK(u::next_in_stack(tiles, 2) == 3);
    CHECK(u::round_robin_text(tiles, 2) == "RR 2 OF 3");
    CHECK(u::round_robin_text(tiles, 0) == "NONE");

    const u::Rect map{100, 50, 880, 200};
    const u::KeyView view{40, 44}; // 20 px a key
    const auto scale = u::vel_scale(zones, u::VelAxis::linear);
    CHECK(u::key_x(map, view, 40) == 100);
    CHECK(u::key_x(map, view, 41) == 120);
    CHECK(u::key_at(map, view, 125) == std::optional<int>(41));
    CHECK_FALSE(u::key_at(map, view, 99));
    const auto r0 = u::tile_rect(map, view, scale, tiles[0]);
    REQUIRE(r0);
    CHECK(r0->x == u::key_x(map, view, 48));
    CHECK(r0->w == 12 * 20);
    CHECK(u::hit_tile(map, view, scale, tiles, r0->x + 5, r0->y + 5) == std::optional<std::size_t>(0));
    // Where tiles 1 and 2 overlap (keys 70-71) the one drawn on top wins.
    const int x70 = u::key_x(map, view, 70) + 5;
    CHECK(u::hit_tile(map, view, scale, tiles, x70, 100) == std::optional<std::size_t>(2));
    CHECK(u::hit_tile(map, view, scale, tiles, x70, 100, 1) == std::optional<std::size_t>(1));
    CHECK_FALSE(u::hit_tile(map, view, scale, tiles, u::key_x(map, view, 82) + 5, 100));
    // A tile outside the view isn't drawn.
    CHECK_FALSE(u::tile_rect(map, u::KeyView{0, 40}, scale, tiles[2]));
}

TEST_CASE("keymap edit: the selection, PREV / NEXT, FOLLOW PLAY and the views", "[ui][keymap]")
{
    const std::vector<e::KeymapZone> zones{zone(60, 71, 65, 127, 64), zone(48, 59, 1, 64, 52), zone(60, 71, 1, 64, 64),
                                           zone(48, 59, 65, 127, 52)};
    CHECK(u::zone_order(zones) == std::vector<std::uint16_t>{1, 2, 3, 0});
    CHECK(u::step_zone(zones, 1, 1) == 2);
    CHECK(u::step_zone(zones, 0, 1) == 1); // wraps
    CHECK(u::step_zone(zones, 1, -1) == 0);
    CHECK(u::zone_position(zones, 3) == 3);
    CHECK(u::zones_at(zones, 62, 80) == std::vector<std::uint16_t>{0});
    CHECK(u::follow_zone(zones, 50, 10, {}) == std::optional<std::uint16_t>(1));
    CHECK_FALSE(u::follow_zone(zones, 20, 10, {}));
    std::vector<e::KeymapZone> layered{zone(60, 60, 1, 127, 60), zone(60, 60, 1, 127, 60)};
    CHECK(u::follow_zone(layered, 60, 64, {false, true}) == std::optional<std::uint16_t>(1));

    // The key views: 1920 at least A-1..C7, 1280 40 keys moved to show a zone.
    CHECK(u::wide_key_view(zones) == u::KeyView{21, 88});
    const std::vector<e::KeymapZone> wide{zone(0, 10, 1, 127, 5)};
    CHECK(u::wide_key_view(wide).first == 0);
    const auto c = u::compact_key_view(200);
    CHECK(c.last() == 127);
    CHECK(c.count == 40);
    const auto shown = u::key_view_showing(u::compact_key_view(20), 70, 75);
    CHECK(shown.holds(70));
    CHECK(shown.holds(75));
    CHECK(u::key_view_showing(shown, 72, 74) == shown); // already in view: kept

    CHECK(u::next_aud_vel(40) == 80);
    CHECK(u::next_aud_vel(80) == 115);
    CHECK(u::next_aud_vel(115) == 40);
    CHECK(u::aud_vel_text(80) == "MF 080");
}

TEST_CASE("keymap edit: field edits write the zone, only that zone", "[ui][keymap]")
{
    const std::vector<e::KeymapZone> zones{zone(48, 59, 1, 127, 52), zone(60, 71, 1, 127, 64)};
    auto out = u::set_keymap_value(zones, 1, KeymapCtl::gain, -4.26f);
    CHECK(out[1].gain_db == Catch::Approx(-4.3));
    CHECK(out[0] == zones[0]);
    out = u::set_keymap_value(zones, 1, KeymapCtl::key_lo, 80.0f);
    CHECK(out[1].key_lo == 71); // kept at Key Hi
    out = u::set_keymap_value(zones, 1, KeymapCtl::key_hi, 30.4f);
    CHECK(out[1].key_hi == 60);
    out = u::set_keymap_value(zones, 0, KeymapCtl::vel_hi, 0.0f);
    CHECK(out[0].vel_hi == 1);
    out = u::set_keymap_value(zones, 0, KeymapCtl::fine, 250.0f);
    CHECK(out[0].fine_tune_cents == Catch::Approx(100.0));
    out = u::set_keymap_value(zones, 0, KeymapCtl::pan, -0.304f);
    CHECK(out[0].pan == Catch::Approx(-0.3));
    out = u::set_keymap_value(zones, 0, KeymapCtl::root, 61.0f);
    CHECK(out[0].root_key == 61);
    out = u::set_keymap_value(zones, 0, KeymapCtl::xfade, 120.0f);
    CHECK(out[0].loop.crossfade_ms == Catch::Approx(120.0));
    CHECK(u::set_keymap_value(zones, 0, KeymapCtl::done, 3.0f) == zones); // not a field
    out = u::set_keymap_loop(zones, 0, true);
    CHECK(out[0].loop.on);
    out = u::set_keymap_root(zones, 1, 66);
    CHECK(out[1].root_key == 66);
    auto trimmed = zones;
    trimmed[0].start = 100;
    trimmed[0].end = 2000;
    trimmed[0].loop.on = true;
    const auto replaced = u::replace_keymap_sample(trimmed, 0, tone(9600));
    CHECK(replaced[0].sample->frames() == 9600);
    CHECK(replaced[0].start == 0);
    CHECK(replaced[0].end == -1);
    CHECK_FALSE(replaced[0].loop.on);
    CHECK(replaced[0].root_key == 52);

    // The readouts.
    CHECK(u::keymap_value_text(KeymapCtl::key_lo, 61.0f) == "C#3");
    CHECK(u::keymap_value_text(KeymapCtl::fine, 5.0f) == "+05 CT");
    CHECK(u::keymap_value_text(KeymapCtl::fine, -12.0f) == "-12 CT");
    CHECK(u::keymap_value_text(KeymapCtl::vel_lo, 64.0f) == "064");
    CHECK(u::keymap_value_text(KeymapCtl::gain, 2.0f) == "+2.0 DB");
    CHECK(u::keymap_value_text(KeymapCtl::pan, 0.0f) == "C");
    CHECK(u::keymap_value_text(KeymapCtl::pan, -0.3f) == "L30");
    CHECK(u::keymap_value_text(KeymapCtl::xfade, 120.0f) == "120 MS");
    CHECK(u::sample_text(zones[0]) == "48 KHZ MONO 00:00.100");

    // Republished through Keymap::make, in A or B.
    e::SamplerZone sz;
    sz.keymap = e::Keymap::make(zones);
    const auto edited = u::with_keymap(sz, e::SoundSlot::a, u::set_keymap_value(zones, 1, KeymapCtl::gain, 3.0f));
    REQUIRE(edited.keymap != nullptr);
    CHECK(edited.keymap != sz.keymap);
    CHECK(edited.keymap->zones()[1].gain_db == Catch::Approx(3.0));
    CHECK(edited.keymap->zones()[0].sample == zones[0].sample); // the others' samples kept
    CHECK(u::edited_keymap(edited, e::SoundSlot::a) == edited.keymap.get());
    CHECK(u::edited_keymap(edited, e::SoundSlot::b) == nullptr);
    const auto in_b = u::with_keymap(sz, e::SoundSlot::b, zones);
    CHECK(in_b.b.keymap != nullptr);
    CHECK(u::with_keymap(sz, e::SoundSlot::a, {}).keymap == sz.keymap); // none left: as it was
}

TEST_CASE("keymap edit: missing samples, overlaps, the header and the readout", "[ui][keymap]")
{
    std::vector<e::KeymapZone> zones{zone(48, 59, 1, 127, 52), zone(55, 64, 1, 127, 60), zone(70, 80, 1, 127, 75)};
    zones[2].sample = nullptr;
    CHECK(u::zone_missing(zones[2]));
    CHECK(u::missing_count(zones) == 1);
    const auto tiles = u::map_tiles(zones);
    CHECK(tiles[2].missing);
    const auto overlaps = u::map_overlaps(tiles);
    REQUIRE(overlaps.size() == 1);
    CHECK(overlaps[0] == u::Overlap{0, 1, 55, 59, 1, 127});
    // A stack isn't an overlap of itself.
    CHECK(u::map_overlaps(u::map_tiles(std::vector<e::KeymapZone>{zone(1, 5, 1, 127, 3, 2), zone(1, 5, 1, 127, 3, 2)}))
              .empty());

    CHECK(u::keymap_title(e::SoundSlot::a, "GRAND 88", 120, false) ==
          "A \xc2\xb7 KEYMAP \xc2\xb7 GRAND 88 \xc2\xb7 120 ZONES OF 256");
    CHECK(u::keymap_title(e::SoundSlot::b, "GRAND 88", 120, true) == "B \xc2\xb7 KEYMAP \xc2\xb7 GRAND 88 \xc2\xb7 120 Z");
    CHECK(u::keymap_info(1, 1, false) ==
          "SPEED 1: NO STRETCH, SLICES OR WARP \xc2\xb7 1 OVERLAP (HATCHED) \xc2\xb7 1 SAMPLE MISSING");
    CHECK(u::keymap_info(0, 0, true) == "SPEED 1 \xc2\xb7 NO OVERLAPS");
    CHECK(u::keymap_info(3, 2, true) == "SPEED 1 \xc2\xb7 3 OVERLAPS \xc2\xb7 2 MISSING");
    const auto r = u::zone_readout(zones, tiles, overlaps, 1);
    CHECK(r.text.starts_with("ZONE 002/003 \xc2\xb7 G2-E3 \xc2\xb7 VEL 001-127 \xc2\xb7 ROOT C3 +00 CT"));
    CHECK(r.text.ends_with("OVERLAPS G2-B2"));
    CHECK(r.warning.empty());
    CHECK(u::zone_readout(zones, tiles, overlaps, 2).warning.find("SAMPLE MISSING") != std::string::npos);
    CHECK(u::sample_text(zones[2]) == "MISSING: REPLACE...");

    const auto w = u::zone_wave(zones[0]);
    CHECK(w.frames == 4800);
    CHECK(w.end == 4800);
}

TEST_CASE("keymap edit: sounding zones from the playheads", "[ui][keymap]")
{
    u::PlayheadsView heads;
    const auto add = [&](std::uint8_t track, bool b, int zone, std::uint8_t note) {
        auto& h = heads.shown[heads.count++];
        h = {};
        h.track = track;
        h.b = b;
        h.keymap_zone = static_cast<std::int16_t>(zone);
        h.note = note;
    };
    add(2, false, 3, 60);
    add(2, false, 5, 64);
    add(2, true, 1, 60);  // B's
    add(4, false, 0, 50); // another track
    add(2, false, -1, 70); // not a keymap layer
    const auto a = u::sounding_zones(heads, 2, e::SoundSlot::a, 6);
    CHECK(a == std::vector<bool>{false, false, false, true, false, true});
    const auto b = u::sounding_zones(heads, 2, e::SoundSlot::b, 6);
    CHECK(b == std::vector<bool>{false, true, false, false, false, false});
    CHECK(u::sounding_zones(heads, 2, e::SoundSlot::a, 4).size() == 4); // zone 5 left out
    CHECK(u::sounding_keys(heads, 2) == std::vector<int>{60, 64, 70});

    // The event carries the zone in its tape field (a keymap has no tape).
    e::VoicePositionEvent v{0.0, 0, 0, 1, e::VoicePositionEvent::keymap_tape_of(37), 60, false};
    CHECK(v.keymap_zone() == 37);
    v.tape_left_ms = 1200;
    CHECK(v.keymap_zone() == -1);
    v.tape_left_ms = e::VoicePositionEvent::no_tape;
    CHECK(v.keymap_zone() == -1);

    // The demo's chord names its zones.
    const auto demo = u::demo_shape_zone(*u::parse_shape_demo("keymap"), 48000.0);
    u::ViewState state;
    u::demo_keymap_state(state, demo, 0, 1000.0);
    REQUIRE(state.playheads.count >= 3);
    for (std::size_t i = 0; i < state.playheads.count; ++i) {
        CHECK(state.playheads.shown[i].keymap_zone >= 0);
    }
}

TEST_CASE("keymap edit: learn names and their words", "[ui][keymap]")
{
    const auto names = u::keymap_action_names();
    CHECK(names.size() == u::keymap_ctl_count + 1);
    CHECK(names.front() == "keymap_edit");
    for (const auto& n : names) {
        INFO(n);
        const auto a = u::parse_keymap_action(n);
        REQUIRE(a);
        if (a->ctl) {
            CHECK(u::keymap_action_name(*a->ctl) == n);
        }
        const auto words = u::app_action_words(n);
        CHECK(words.known);
        CHECK(words.text.starts_with("KEYMAP "));
    }
    CHECK(u::app_action_words("keymap_rr_next").text == "KEYMAP ROUND ROBIN NEXT");
    CHECK(u::app_action_words("keymap_vel_axis").text == "KEYMAP VELOCITY AXIS");
    CHECK(u::is_keymap_value_action("keymap_gain"));
    CHECK(u::is_keymap_value_action("keymap_key_lo"));
    CHECK_FALSE(u::is_keymap_value_action("keymap_done"));
    CHECK_FALSE(u::is_keymap_value_action("keymap_edit"));
    CHECK_FALSE(u::parse_keymap_action("keymap_nothing"));
    CHECK_FALSE(u::parse_keymap_action("shape_gain"));
}
