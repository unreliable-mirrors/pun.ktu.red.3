// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The keymap editor's editing actions (issue #202, ADR 0233): dragging zone
// edges (snapping to keys and velocity steps) and the wave's tabs, PICK
// LAYER / STACK with group edits as offsets and ZONE ONLY, ADD ZONE, the
// drop's REPLACE and ADD AS RR, SPLIT KEY / VEL, MERGE, DELETE, the set's
// UNDO labels (issue #457), the 256-zone cap, the learn names and their words.

#include <pun/engine/keymap.hpp>
#include <pun/ui/keymap_edit.hpp>
#include <pun/ui/mapping_list.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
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

using Picked = std::vector<std::uint16_t>;

} // namespace

TEST_CASE("keymap actions: dragging a zone's edges snaps to keys and velocity steps", "[ui][keymap]")
{
    // 88 keys from 0 on 880 px: 10 px a key; velocity 0-127 on 220 px.
    const u::Rect map{0, 0, 880, 220};
    const u::KeyView view{0, 88};
    std::vector<e::KeymapZone> zones{zone(40, 44, 1, 127, 42), zone(50, 60, 1, 64, 55)};
    const auto scale = u::vel_scale(zones, u::VelAxis::linear);
    const auto tiles = u::map_tiles(zones);
    const auto& t = tiles[0];

    // 44 px grab areas: 22 px either side of an edge; the nearest edge wins.
    CHECK(u::hit_edge(map, view, scale, t, 450, 110) == u::ZoneEdge::key_hi);
    CHECK(u::hit_edge(map, view, scale, t, 472, 110) == u::ZoneEdge::key_hi); // outside the tile, in the grab
    CHECK(u::hit_edge(map, view, scale, t, 400, 110) == u::ZoneEdge::key_lo);
    CHECK(u::hit_edge(map, view, scale, t, 420, 110) == u::ZoneEdge::key_lo);
    CHECK(u::hit_edge(map, view, scale, t, 425, 110) == u::ZoneEdge::none); // the middle: a tap
    CHECK(u::hit_edge(map, view, scale, t, 425, 5) == u::ZoneEdge::vel_hi);
    CHECK(u::hit_edge(map, view, scale, t, 425, 215) == u::ZoneEdge::vel_lo);
    CHECK(u::hit_edge(map, view, scale, t, 300, 110) == u::ZoneEdge::none);
    // An edge outside the view isn't grabbed.
    CHECK(u::hit_edge(map, u::KeyView{42, 40}, scale, t, 0, 110) == u::ZoneEdge::none);

    // Keys: the nearest boundary.
    CHECK(u::edge_value_at(map, view, scale, u::ZoneEdge::key_hi, 473, 0) == 46);
    CHECK(u::edge_value_at(map, view, scale, u::ZoneEdge::key_hi, 466, 0) == 46);
    CHECK(u::edge_value_at(map, view, scale, u::ZoneEdge::key_lo, 376, 0) == 38);
    CHECK(u::edge_value_at(map, view, scale, u::ZoneEdge::key_lo, -50, 0) == 0);
    // Velocity: the bands' edges within 8 px (64 here), else whole velocities.
    const auto y = [&](int v) { return static_cast<int>(std::lround(u::vel_y(map, scale, v))); };
    CHECK(u::vel_at(map, scale, y(100)) == 100);
    CHECK(u::edge_value_at(map, view, scale, u::ZoneEdge::vel_hi, 0, y(66)) == 64);
    CHECK(u::edge_value_at(map, view, scale, u::ZoneEdge::vel_hi, 0, y(80)) == 80);
    CHECK(u::edge_value_at(map, view, scale, u::ZoneEdge::vel_lo, 0, y(31)) == 32);
    CHECK(u::edge_value_at(map, view, scale, u::ZoneEdge::vel_lo, 0, y(62)) == 65); // 64's edge
    // BANDS: the same on its own axis.
    const auto bands = u::vel_scale(zones, u::VelAxis::bands);
    CHECK(u::edge_value_at(map, view, bands, u::ZoneEdge::vel_hi, 0,
                           static_cast<int>(std::lround(u::vel_y(map, bands, 64)))) == 64);

    // The drag: only those zones, kept lo <= hi; overlaps allowed.
    const Picked first{0};
    auto d = u::drag_zone_edge(zones, first, u::ZoneEdge::key_hi, 52);
    CHECK(d[0].key_hi == 52);
    CHECK(d[1] == zones[1]);
    CHECK(u::map_overlaps(u::map_tiles(d)).size() == 1);
    CHECK(u::drag_zone_edge(zones, first, u::ZoneEdge::key_hi, 30)[0].key_hi == 40);
    CHECK(u::drag_zone_edge(zones, first, u::ZoneEdge::key_lo, 90)[0].key_lo == 44);
    CHECK(u::drag_zone_edge(zones, first, u::ZoneEdge::vel_lo, 33)[0].vel_lo == 33);
    CHECK(u::drag_zone_edge(zones, first, u::ZoneEdge::vel_hi, 0)[0].vel_hi == 1);
    CHECK(u::edge_text(u::ZoneEdge::key_hi, 50) == "KEY HI D2");
    CHECK(u::edge_text(u::ZoneEdge::vel_lo, 33) == "VEL LO 033");

    // A stack moves as one: its members keep one tile.
    std::vector<e::KeymapZone> rr{zone(40, 44, 1, 127, 42, 7), zone(40, 44, 1, 127, 42, 7)};
    const auto st = u::map_tiles(rr);
    REQUIRE(st.size() == 1);
    const auto moved = u::drag_zone_edge(rr, st[0].zones, u::ZoneEdge::key_lo, 36);
    CHECK(moved[0].key_lo == 36);
    CHECK(moved[1].key_lo == 36);
    CHECK(u::map_tiles(moved).size() == 1);
}

TEST_CASE("keymap actions: the wave's S, E and L tabs drag", "[ui][keymap]")
{
    std::vector<e::KeymapZone> zones{zone(40, 44, 1, 127, 42)}; // 4800 frames
    const u::Rect wave{0, 0, 480, 100};
    const u::Rect tabs{0, 100, 480, 28};
    auto w = u::zone_wave(zones[0]);
    CHECK(u::hit_zone_tab(tabs, wave, w, 10, 110) == u::ZoneMarker::start);
    CHECK(u::hit_zone_tab(tabs, wave, w, 470, 110) == u::ZoneMarker::end);
    CHECK(u::hit_zone_tab(tabs, wave, w, 470, 90) == u::ZoneMarker::end); // 44 px tall: into the wave
    CHECK(u::hit_zone_tab(tabs, wave, w, 470, 70) == u::ZoneMarker::none);
    CHECK(u::hit_zone_tab(tabs, wave, w, 240, 110) == u::ZoneMarker::none);
    CHECK(u::wave_frame_at(wave, w, 240) == 2400);

    auto s = u::drag_zone_marker(zones, 0, u::ZoneMarker::start, 1000);
    CHECK(s[0].start == 1000);
    CHECK(u::drag_zone_marker(s, 0, u::ZoneMarker::end, 500)[0].end == 1001); // E after S
    CHECK(u::drag_zone_marker(s, 0, u::ZoneMarker::end, 3000)[0].end == 3000);
    CHECK(u::drag_zone_marker(zones, 0, u::ZoneMarker::end, 9000)[0].end == -1); // the end: all of it
    CHECK(u::drag_zone_marker(zones, 0, u::ZoneMarker::loop_start, 100) == zones); // no loop: nothing

    // The loop: inside S..E, at least 64 frames; on a tie its tab is grabbed.
    auto l = u::set_keymap_loop(s, 0, true);
    w = u::zone_wave(l[0]);
    CHECK(w.loop_start == 1000);
    const auto at_s = u::zone_tab_rect(tabs, wave, w.frames, 1000.0);
    CHECK(u::hit_zone_tab(tabs, wave, w, at_s.x + at_s.w / 2, 110) == u::ZoneMarker::loop_start);
    l = u::drag_zone_marker(l, 0, u::ZoneMarker::loop_start, 2000);
    CHECK(l[0].loop.start == 2000);
    l = u::drag_zone_marker(l, 0, u::ZoneMarker::loop_end, 2010);
    CHECK(l[0].loop.end == 2000 + u::min_loop_frames);
    CHECK(u::drag_zone_marker(l, 0, u::ZoneMarker::loop_start, 500)[0].loop.start == 1000);
    // S can't pass the loop's end less a loop's minimum.
    CHECK(u::drag_zone_marker(l, 0, u::ZoneMarker::start, 4000)[0].start == 2000);
    CHECK(u::zone_marker_name(u::ZoneMarker::loop_end) == "LOOP END");
}

TEST_CASE("keymap actions: PICK LAYER and STACK, group edits as offsets, ZONE ONLY", "[ui][keymap]")
{
    std::vector<e::KeymapZone> zones{zone(40, 44, 1, 64, 42), zone(45, 49, 1, 64, 47), zone(40, 44, 65, 127, 42),
                                     zone(50, 54, 1, 64, 52, 3), zone(50, 54, 1, 64, 52, 3)};
    zones[0].gain_db = -3.0;
    zones[1].gain_db = 0.0;
    zones[2].gain_db = 2.0;
    zones[3].gain_db = 22.0;
    zones[4].gain_db = 1.0;
    zones[1].pan = -0.5;
    const auto tiles = u::map_tiles(zones);
    CHECK(u::picked_zones(zones, tiles, 0, u::KeymapPick::zone) == Picked{0});
    CHECK(u::picked_zones(zones, tiles, 0, u::KeymapPick::layer) == Picked{0, 1, 3, 4});
    CHECK(u::picked_zones(zones, tiles, 2, u::KeymapPick::layer) == Picked{2});
    CHECK(u::picked_zones(zones, tiles, 4, u::KeymapPick::stack) == Picked{3, 4});
    CHECK(u::picked_zones(zones, tiles, 0, u::KeymapPick::stack) == Picked{0}); // not in a round robin

    CHECK(u::keymap_group_ctl(KeymapCtl::gain));
    CHECK(u::keymap_group_ctl(KeymapCtl::pan));
    CHECK(u::keymap_group_ctl(KeymapCtl::fine));
    CHECK(u::keymap_group_ctl(KeymapCtl::xfade));
    CHECK_FALSE(u::keymap_group_ctl(KeymapCtl::key_lo));
    for (const auto c : {KeymapCtl::key_lo, KeymapCtl::key_hi, KeymapCtl::root, KeymapCtl::set_root, KeymapCtl::vel_lo,
                         KeymapCtl::vel_hi}) {
        CHECK(u::keymap_zone_only(c));
    }
    CHECK_FALSE(u::keymap_zone_only(KeymapCtl::gain));
    CHECK(u::zone_only_text == "ZONE ONLY");

    // Gain of zone 0 from -3 to +3 (+6): every picked zone +6, each clamped.
    const auto layer = u::picked_zones(zones, tiles, 0, u::KeymapPick::layer);
    const auto g = u::group_keymap_value(zones, layer, 0, KeymapCtl::gain, 3.0f);
    CHECK(g[0].gain_db == Catch::Approx(3.0));
    CHECK(g[1].gain_db == Catch::Approx(6.0));
    CHECK(g[2] == zones[2]); // another layer
    CHECK(g[3].gain_db == Catch::Approx(24.0)); // clamped
    CHECK(g[4].gain_db == Catch::Approx(7.0));
    // From the same base (one turn), back down: the clamped one comes back.
    const auto back = u::group_keymap_value(zones, layer, 0, KeymapCtl::gain, -4.0f);
    CHECK(back[3].gain_db == Catch::Approx(21.0));
    // Pan, Fine, X-Fade: offsets too.
    const auto pan = u::group_keymap_value(zones, layer, 0, KeymapCtl::pan, 0.25f);
    CHECK(pan[1].pan == Catch::Approx(-0.25));
    const auto fine = u::group_keymap_value(zones, layer, 0, KeymapCtl::fine, -10.0f);
    CHECK(fine[4].fine_tune_cents == Catch::Approx(-10.0));
    const auto xf = u::group_keymap_value(zones, layer, 0, KeymapCtl::xfade, 30.0f);
    CHECK(xf[1].loop.crossfade_ms == Catch::Approx(30.0)); // 10 + 20
    // A key field: the selected zone only (the app refuses it as ZONE ONLY).
    const auto key = u::group_keymap_value(zones, layer, 0, KeymapCtl::key_lo, 38.0f);
    CHECK(key[0].key_lo == 38);
    CHECK(key[1] == zones[1]);
}

TEST_CASE("keymap actions: ADD ZONE, the drop's REPLACE and ADD AS RR, the cap", "[ui][keymap]")
{
    std::vector<e::KeymapZone> zones{zone(40, 44, 1, 64, 42), zone(45, 49, 1, 127, 47)};
    const auto s = tone(1200);
    const auto a = u::add_keymap_zone(zones, 60, s);
    REQUIRE(a.ok);
    REQUIRE(a.zones.size() == 3);
    CHECK(a.selected == 2);
    const auto& z = a.zones[2];
    CHECK(z.key_lo == 60);
    CHECK(z.key_hi == 60);
    CHECK(z.root_key == 60);
    CHECK(z.vel_lo == 1);
    CHECK(z.vel_hi == 127);
    CHECK(z.sample == s);
    CHECK(z.group == 0);
    CHECK(a.message.find("ON C3") != std::string::npos);
    CHECK(u::add_keymap_zone(zones, 42, s).message.find("OVERLAP") != std::string::npos);
    CHECK_FALSE(u::add_keymap_zone(zones, 60, nullptr).ok);

    // REPLACE keeps the zone's ranges and root.
    const auto r = u::replace_keymap_sample(zones, 0, s);
    CHECK(r[0].sample == s);
    CHECK(r[0].key_lo == 40);
    CHECK(r[0].root_key == 42);

    // ADD AS RR: a new group for zone 0 and the new zone, right after it.
    auto rr = u::add_round_robin(zones, 0, s);
    REQUIRE(rr.ok);
    REQUIRE(rr.zones.size() == 3);
    CHECK(rr.selected == 1);
    CHECK(rr.zones[0].group != 0);
    CHECK(rr.zones[1].group == rr.zones[0].group);
    CHECK(rr.zones[1].sample == s);
    CHECK(rr.zones[1].key_lo == 40);
    CHECK(rr.zones[1].vel_hi == 64);
    CHECK(rr.zones[1].root_key == 42);
    const auto tiles = u::map_tiles(rr.zones);
    CHECK(tiles.size() == 2);
    CHECK(tiles[0].zones.size() == 2); // one stack
    // Again on the stack: it grows, after its last member.
    const auto rr3 = u::add_round_robin(rr.zones, 0, tone(600));
    REQUIRE(rr3.ok);
    CHECK(rr3.selected == 2);
    CHECK(u::map_tiles(rr3.zones)[0].zones.size() == 3);
    CHECK(rr3.message.find("3 OF 3") != std::string::npos);
    CHECK(u::round_robin_text(u::map_tiles(rr3.zones), 2) == "RR 3 OF 3");

    // 256 zones: refused, with the message.
    std::vector<e::KeymapZone> full(e::Keymap::max_zones, zone(40, 44, 1, 127, 42));
    const auto f = u::add_keymap_zone(full, 60, s);
    CHECK_FALSE(f.ok);
    CHECK(f.zones.size() == e::Keymap::max_zones);
    CHECK(f.message.find("256 ZONES") != std::string::npos);
    CHECK_FALSE(u::add_round_robin(full, 0, s).ok);
    const auto full_tiles = u::map_tiles(full);
    const Picked first{0};
    const auto split = u::split_keymap_key(full, full_tiles, first, 0, std::nullopt);
    CHECK_FALSE(split.ok);
    CHECK(split.message.find("256") != std::string::npos);
    CHECK(u::keymap_full_text() == "THE KEYMAP IS FULL: 256 ZONES");
}

TEST_CASE("keymap actions: SPLIT KEY, SPLIT VEL and MERGE", "[ui][keymap]")
{
    std::vector<e::KeymapZone> zones{zone(40, 47, 1, 127, 43), zone(50, 50, 1, 127, 50)};
    const auto tiles = u::map_tiles(zones);
    const Picked first{0};
    // At the key played (inside the zone): both halves keep sample and root.
    auto k = u::split_keymap_key(zones, tiles, first, 0, 44);
    REQUIRE(k.ok);
    REQUIRE(k.zones.size() == 3);
    CHECK(k.selected == 0);
    CHECK(k.zones[0].key_lo == 40);
    CHECK(k.zones[0].key_hi == 43);
    CHECK(k.zones[1].key_lo == 44);
    CHECK(k.zones[1].key_hi == 47);
    CHECK(k.zones[1].sample == zones[0].sample);
    CHECK(k.zones[0].root_key == 43);
    CHECK(k.zones[1].root_key == 43);
    CHECK(k.zones[2] == zones[1]);
    // No key, one outside, or at Key Lo: the middle.
    CHECK(u::split_keymap_key(zones, tiles, first, 0, std::nullopt).zones[1].key_lo == 44);
    CHECK(u::split_keymap_key(zones, tiles, first, 0, 70).zones[1].key_lo == 44);
    CHECK(u::split_keymap_key(zones, tiles, first, 0, 40).zones[1].key_lo == 44);
    CHECK(u::split_keymap_key(zones, tiles, first, 0, 46).zones[1].key_lo == 46);
    // One key wide: refused.
    const Picked second{1};
    const auto one = u::split_keymap_key(zones, tiles, second, 1, 50);
    CHECK_FALSE(one.ok);
    CHECK(one.message == "CAN'T SPLIT: ONE KEY WIDE");
    CHECK(one.zones == zones);

    // SPLIT VEL: at AUD VEL inside the range, else the middle.
    auto v = u::split_keymap_vel(zones, tiles, first, 0, 80);
    REQUIRE(v.ok);
    CHECK(v.zones[0].vel_hi == 79);
    CHECK(v.zones[1].vel_lo == 80);
    CHECK(v.zones[1].vel_hi == 127);
    CHECK(v.zones[1].key_lo == 40);
    CHECK(u::split_keymap_vel(zones, tiles, first, 0, 1).zones[1].vel_lo == 64);

    // A stack splits as a whole: two stacks.
    std::vector<e::KeymapZone> rr{zone(40, 47, 1, 127, 43, 2), zone(40, 47, 1, 127, 43, 2)};
    rr[1].sample = tone(900);
    const auto rr_tiles = u::map_tiles(rr);
    const auto rs = u::split_keymap_key(rr, rr_tiles, first, 0, 44);
    REQUIRE(rs.ok);
    CHECK(rs.zones.size() == 4);
    const auto rs_tiles = u::map_tiles(rs.zones);
    REQUIRE(rs_tiles.size() == 2);
    CHECK(rs_tiles[0].zones.size() == 2);
    CHECK(rs_tiles[1].zones.size() == 2);
    // MERGE joins them back, member by member.
    const auto rm = u::merge_keymap_next(rs.zones, rs_tiles, 0);
    REQUIRE(rm.ok);
    CHECK(rm.zones.size() == 2);
    CHECK(rm.zones[0].key_hi == 47);
    CHECK(rm.zones[1].key_hi == 47);
    CHECK(rm.zones[1].sample == rr[1].sample);

    // MERGE: the split zone merges back; the selected zone's settings stay.
    auto split = k.zones;
    split[1].gain_db = -6.0;
    const auto m = u::merge_keymap_next(split, u::map_tiles(split), 0);
    REQUIRE(m.ok);
    REQUIRE(m.zones.size() == 2);
    CHECK(m.zones[0].key_lo == 40);
    CHECK(m.zones[0].key_hi == 47);
    CHECK(m.zones[0].gain_db == Catch::Approx(0.0));
    CHECK(m.selected == 0);
    // Across velocity when there is no key neighbour.
    const auto mv = u::merge_keymap_next(v.zones, u::map_tiles(v.zones), 0);
    REQUIRE(mv.ok);
    CHECK(mv.zones[0].vel_lo == 1);
    CHECK(mv.zones[0].vel_hi == 127);
    // Another sample, or a gap: nothing to merge.
    auto other = k.zones;
    other[1].sample = tone(300);
    CHECK_FALSE(u::merge_keymap_next(other, u::map_tiles(other), 0).ok);
    auto gap = k.zones;
    gap[1].key_lo = 45;
    const auto g = u::merge_keymap_next(gap, u::map_tiles(gap), 0);
    CHECK_FALSE(g.ok);
    CHECK(g.message.starts_with("NOTHING TO MERGE"));
    // The next one only: not the zone to the left.
    CHECK_FALSE(u::merge_keymap_next(k.zones, u::map_tiles(k.zones), 1).ok);
}

TEST_CASE("keymap actions: DELETE and UNDO", "[ui][keymap]")
{
    std::vector<e::KeymapZone> zones{zone(40, 44, 1, 127, 42), zone(45, 49, 1, 127, 47), zone(50, 54, 1, 127, 52)};
    const Picked second{1};
    const auto d = u::delete_keymap_zones(zones, second, 1);
    REQUIRE(d.ok);
    REQUIRE(d.zones.size() == 2);
    CHECK(d.zones[1] == zones[2]);
    CHECK(d.selected == 1); // the next in the order: zone 2, now 1
    CHECK(d.message.find("CTRL+Z") != std::string::npos); // the set's UNDO (issue #457)
    const Picked all{0, 1, 2};
    const auto none = u::delete_keymap_zones(zones, all, 0);
    CHECK_FALSE(none.ok);
    CHECK(none.message.find("ONE ZONE") != std::string::npos);
    CHECK(u::delete_armed_text(3) == "DELETE 3 ZONES? TAP AGAIN");
}

TEST_CASE("keymap actions: the set's UNDO labels and merge keys (issue 457)", "[ui][keymap][undo]")
{
    using e::SoundSlot;
    CHECK(u::keymap_undo_tag(KeymapCtl::gain, 2, SoundSlot::a, 5).label == "KEYMAP GAIN 03 A");
    CHECK(u::keymap_undo_tag(KeymapCtl::key_lo, 0, SoundSlot::b, 5).label == "KEYMAP KEY LO 01 B");
    CHECK(u::keymap_undo_tag(KeymapCtl::xfade, 0, SoundSlot::a, 5).label == "KEYMAP X-FADE 01 A");
    CHECK(u::keymap_undo_tag(KeymapCtl::set_root, 0, SoundSlot::a).label == "KEYMAP SET ROOT 01 A");
    CHECK(u::keymap_undo_tag(KeymapCtl::varispeed, 0, SoundSlot::a).label == "KEYMAP VARISPEED 01 A");
    CHECK(u::keymap_undo_tag(KeymapCtl::loop, 0, SoundSlot::a).label == "KEYMAP LOOP 01 A");
    CHECK(u::keymap_undo_tag(KeymapCtl::sample, 0, SoundSlot::a).label == "KEYMAP REPLACE 01 A");
    CHECK(u::keymap_undo_tag(KeymapCtl::split_key, 0, SoundSlot::a).label == "KEYMAP SPLIT KEY 01 A");
    CHECK(u::keymap_undo_tag(KeymapCtl::split_vel, 0, SoundSlot::a).label == "KEYMAP SPLIT VEL 01 A");
    CHECK(u::keymap_undo_tag(KeymapCtl::merge, 0, SoundSlot::a).label == "KEYMAP MERGE 01 A");
    CHECK(u::keymap_undo_tag(KeymapCtl::del, 0, SoundSlot::a).label == "KEYMAP DELETE 01 A");
    CHECK(u::keymap_add_undo_tag(false, 0, SoundSlot::a).label == "KEYMAP ADD ZONE 01 A");
    CHECK(u::keymap_add_undo_tag(true, 0, SoundSlot::a).label == "KEYMAP ADD AS RR 01 A");
    CHECK(u::keymap_edge_undo_tag(u::ZoneEdge::key_hi, 0, SoundSlot::a, 3).label == "KEYMAP KEY HI 01 A");
    CHECK(u::keymap_edge_undo_tag(u::ZoneEdge::vel_lo, 0, SoundSlot::a, 3).label == "KEYMAP VEL LO 01 A");
    CHECK(u::keymap_marker_undo_tag(u::ZoneMarker::loop_start, 0, SoundSlot::a, 3).label ==
          "KEYMAP LOOP START 01 A");
    // A knob merges per track, sound, control and turn; taps never merge.
    const auto gain = u::keymap_undo_tag(KeymapCtl::gain, 0, SoundSlot::a, 5);
    CHECK(gain.merge != 0);
    CHECK(gain.merge == u::keymap_undo_tag(KeymapCtl::gain, 0, SoundSlot::a, 5).merge);
    CHECK(gain.merge != u::keymap_undo_tag(KeymapCtl::gain, 0, SoundSlot::a, 6).merge);
    CHECK(gain.merge != u::keymap_undo_tag(KeymapCtl::pan, 0, SoundSlot::a, 5).merge);
    CHECK(gain.merge != u::keymap_undo_tag(KeymapCtl::gain, 1, SoundSlot::a, 5).merge);
    CHECK(gain.merge != u::keymap_undo_tag(KeymapCtl::gain, 0, SoundSlot::b, 5).merge);
    CHECK(u::keymap_undo_tag(KeymapCtl::loop, 0, SoundSlot::a, 5).merge == 0);
    CHECK(u::keymap_undo_tag(KeymapCtl::del, 0, SoundSlot::a, 5).merge == 0);
    CHECK(u::keymap_add_undo_tag(true, 0, SoundSlot::a).merge == 0);
    // A drag: one key a press.
    CHECK(u::keymap_edge_undo_tag(u::ZoneEdge::key_hi, 0, SoundSlot::a, 3).merge ==
          u::keymap_edge_undo_tag(u::ZoneEdge::key_hi, 0, SoundSlot::a, 3).merge);
    CHECK(u::keymap_edge_undo_tag(u::ZoneEdge::key_hi, 0, SoundSlot::a, 3).merge !=
          u::keymap_edge_undo_tag(u::ZoneEdge::key_hi, 0, SoundSlot::a, 4).merge);
    CHECK(u::keymap_marker_undo_tag(u::ZoneMarker::start, 0, SoundSlot::a, 3).merge != 0);
}

TEST_CASE("keymap actions: learn names and words", "[ui][keymap]")
{
    CHECK(u::app_action_words("keymap_pick").text == "KEYMAP PICK");
    CHECK(u::app_action_words("keymap_add").text == "KEYMAP ADD");
    CHECK(u::app_action_words("keymap_split_key").text == "KEYMAP SPLIT KEY");
    CHECK(u::app_action_words("keymap_split_vel").text == "KEYMAP SPLIT VELOCITY");
    CHECK(u::app_action_words("keymap_merge").text == "KEYMAP MERGE");
    CHECK(u::app_action_words("keymap_delete").text == "KEYMAP DELETE");
    // Issue #457: the keymap's UNDO is gone (the set's: Ctrl+Z, the mappable
    // "undo"); a mapping that names it no longer resolves.
    CHECK_FALSE(u::parse_keymap_action("keymap_undo"));
    for (const auto c : {KeymapCtl::pick, KeymapCtl::add, KeymapCtl::split_key, KeymapCtl::split_vel, KeymapCtl::merge,
                         KeymapCtl::del}) {
        const auto name = u::keymap_action_name(c);
        INFO(name);
        const auto a = u::parse_keymap_action(name);
        REQUIRE(a);
        CHECK(a->ctl == c);
        CHECK_FALSE(u::is_keymap_value_action(name));
        CHECK(u::app_action_words(name).known);
    }
    CHECK(u::keymap_ctl_choices(KeymapCtl::pick) == std::vector<std::string>{"ZONE", "LAYER", "STACK"});
}
