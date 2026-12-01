// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The keymap editor's VARISPEED toggle, the model (issue #262, ADR 0307,
// 0308): the picked zones' state (off, on, mixed), a tap setting them all,
// the V mark on the tiles, the readout's "NO CACHED KEYS", the layout at
// 1920 and 1280, and the learn name with its words.

#include <pun/engine/keymap.hpp>
#include <pun/ui/keymap_edit.hpp>
#include <pun/ui/mapping_list.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace e = pun::engine;
namespace u = pun::ui;
using u::KeymapCtl;
using u::SwitchState;

namespace {

e::KeymapZone zone(int lo, int hi, int vlo, int vhi, std::uint32_t group = 0)
{
    e::KeymapZone z;
    z.sample = e::Sample::make_mono(48000.0, std::vector<float>(4800, 0.1f));
    z.key_lo = static_cast<std::uint8_t>(lo);
    z.key_hi = static_cast<std::uint8_t>(hi);
    z.vel_lo = static_cast<std::uint8_t>(vlo);
    z.vel_hi = static_cast<std::uint8_t>(vhi);
    z.root_key = static_cast<std::uint8_t>((lo + hi) / 2);
    z.group = group;
    return z;
}

bool inside(const u::Rect& r, int w, int h)
{
    return r.x >= 0 && r.y >= 0 && r.right() <= w && r.bottom() <= h;
}

bool overlap(const u::Rect& a, const u::Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

} // namespace

TEST_CASE("keymap varispeed: the picked zones' state and a tap setting them all", "[ui][keymap]")
{
    // Two layers of two ranges; zone 4 and 5 a round-robin stack.
    std::vector<e::KeymapZone> zones{zone(48, 59, 1, 63), zone(60, 71, 1, 63), zone(48, 59, 64, 127),
                                     zone(60, 71, 64, 127), zone(72, 83, 1, 127, 1), zone(72, 83, 1, 127, 1)};
    const auto tiles = u::map_tiles(zones);
    REQUIRE(tiles.size() == 5);

    const auto layer = u::picked_zones(zones, tiles, 0, u::KeymapPick::layer);
    REQUIRE(layer == std::vector<std::uint16_t>{0, 1});
    CHECK(u::varispeed_state(zones, layer) == SwitchState::off);
    CHECK(u::varispeed_after_tap(SwitchState::off));
    CHECK(u::varispeed_after_tap(SwitchState::mixed)); // mixed: a tap sets all on
    CHECK_FALSE(u::varispeed_after_tap(SwitchState::on));

    // One zone on: the layer is mixed; the zone alone is on.
    auto one = u::set_keymap_varispeed(zones, std::vector<std::uint16_t>{1}, true);
    CHECK(one[1].varispeed);
    for (const std::size_t k : {0u, 2u, 3u, 4u, 5u}) {
        CHECK(one[k] == zones[k]); // only the picked zone changes
    }
    CHECK(u::varispeed_state(one, layer) == SwitchState::mixed);
    CHECK(u::varispeed_state(one, std::vector<std::uint16_t>{1}) == SwitchState::on);
    CHECK(u::varispeed_state(one, std::vector<std::uint16_t>{0}) == SwitchState::off);

    // The tap on the mixed layer: both on; again: both off. The rest stay.
    auto all = u::set_keymap_varispeed(one, layer, u::varispeed_after_tap(u::varispeed_state(one, layer)));
    CHECK(all[0].varispeed);
    CHECK(all[1].varispeed);
    CHECK_FALSE(all[2].varispeed);
    CHECK(u::varispeed_state(all, layer) == SwitchState::on);
    auto off = u::set_keymap_varispeed(all, layer, u::varispeed_after_tap(u::varispeed_state(all, layer)));
    CHECK(off == zones);

    // PICK STACK: both members.
    const auto stack = u::picked_zones(zones, tiles, 5, u::KeymapPick::stack);
    REQUIRE(stack == std::vector<std::uint16_t>{4, 5});
    const auto stacked = u::set_keymap_varispeed(zones, stack, true);
    CHECK(stacked[4].varispeed);
    CHECK(stacked[5].varispeed);

    // The flag is part of the zone: Keymap::make keeps it, and the keymap
    // reads it.
    const auto km = e::Keymap::make(stacked);
    REQUIRE(km != nullptr);
    CHECK(km->varispeed(4));
    CHECK_FALSE(km->varispeed(0));

    // Out of range: ignored.
    CHECK(u::set_keymap_varispeed(zones, std::vector<std::uint16_t>{99}, true) == zones);
    CHECK(u::varispeed_state(zones, std::vector<std::uint16_t>{}) == SwitchState::off);

    // The message line.
    CHECK(u::varispeed_text(true, 2) == "VARISPEED ON \xc2\xb7 2 ZONES PLAY LIKE TAPE, NO CACHED KEYS");
    CHECK(u::varispeed_text(true, 1) == "VARISPEED ON \xc2\xb7 1 ZONE PLAYS LIKE TAPE, NO CACHED KEYS");
    CHECK(u::varispeed_text(false, 1) == "VARISPEED OFF \xc2\xb7 1 ZONE \xc2\xb7 KEYS BETWEEN ROOTS FROM THE CACHE");
}

TEST_CASE("keymap varispeed: the V mark, the readout, edits keeping the flag", "[ui][keymap]")
{
    std::vector<e::KeymapZone> zones{zone(48, 59, 1, 127), zone(60, 71, 1, 127, 1), zone(60, 71, 1, 127, 1)};
    zones[0].varispeed = true;
    zones[2].varispeed = true; // one member of the stack
    const auto tiles = u::map_tiles(zones);
    REQUIRE(tiles.size() == 2);
    CHECK(tiles[0].varispeed);
    CHECK(tiles[1].varispeed); // a member is: the stack's tile shows the V
    zones[2].varispeed = false;
    CHECK_FALSE(u::map_tiles(zones)[1].varispeed);
    CHECK(u::map_tiles(zones) != tiles); // the map is drawn again when it changes

    // The readout: no cached keys.
    const auto r0 = u::zone_readout(zones, u::map_tiles(zones), {}, 0);
    CHECK(r0.text.find(" \xc2\xb7 VARISPEED: NO CACHED KEYS") != std::string::npos);
    const auto r1 = u::zone_readout(zones, u::map_tiles(zones), {}, 1);
    CHECK(r1.text.find("VARISPEED") == std::string::npos);

    // Edits that copy a zone keep the flag (ADR 0308): SPLIT KEY, ADD AS RR.
    const auto t = u::map_tiles(zones);
    const auto split = u::split_keymap_key(zones, t, std::vector<std::uint16_t>{0}, 0, 54);
    REQUIRE(split.ok);
    REQUIRE(split.zones.size() == 4);
    CHECK(split.zones[0].varispeed);
    CHECK(split.zones[1].varispeed);
    const auto rr = u::add_round_robin(zones, 0, e::Sample::make_mono(48000.0, std::vector<float>(480, 0.2f)));
    REQUIRE(rr.ok);
    CHECK(rr.zones[rr.selected].varispeed);
    // A field edit leaves it.
    CHECK(u::set_keymap_value(zones, 0, KeymapCtl::gain, 3.0f)[0].varispeed);
}

TEST_CASE("keymap varispeed: the toggle in the layout at 1920 and 1280, its learn name", "[ui][keymap]")
{
    CHECK(u::keymap_ctl_spec(KeymapCtl::varispeed).kind == u::CtlKind::on);
    CHECK(u::keymap_ctl_spec(KeymapCtl::varispeed).label == "Varispeed");

    // 1920: in the fields' grid with the pitch fields (Root, Fine), beside
    // the wave, which keeps its column; nothing overlaps.
    const auto w = u::layout_keymap_edit(1440, 652);
    const auto& v = w.rect(KeymapCtl::varispeed);
    REQUIRE_FALSE(v.empty());
    CHECK(inside(v, 1440, 652));
    CHECK(v.w >= 44);
    CHECK(v.h >= u::keymap_edit::label_h + 44);
    CHECK(v.y == w.rect(KeymapCtl::fine).y);
    CHECK(v.x > w.rect(KeymapCtl::set_root).x);
    CHECK(w.wave.w == u::keymap_edit::wave_w_wide);
    CHECK(w.rect(KeymapCtl::key_lo).w >= u::keymap_edit::min_field_w);
    for (std::size_t i = 0; i < u::keymap_ctl_count; ++i) {
        for (std::size_t j = i + 1; j < u::keymap_ctl_count; ++j) {
            if (!w.rects[i].empty() && !w.rects[j].empty()) {
                INFO(u::keymap_action_name(static_cast<KeymapCtl>(i)) + " / " +
                     u::keymap_action_name(static_cast<KeymapCtl>(j)));
                CHECK_FALSE(overlap(w.rects[i], w.rects[j]));
            }
        }
    }

    // 1280: on the second ZONE page, with Loop.
    const auto c0 = u::layout_keymap_edit(960, 528, 0);
    CHECK(c0.rect(KeymapCtl::varispeed).empty());
    const auto c1 = u::layout_keymap_edit(960, 528, 1);
    REQUIRE_FALSE(c1.rect(KeymapCtl::varispeed).empty());
    CHECK(inside(c1.rect(KeymapCtl::varispeed), 960, 528));
    CHECK(c1.rect(KeymapCtl::varispeed).y == c1.rect(KeymapCtl::loop).y);
    CHECK(inside(c1.rect(KeymapCtl::sample), 960, 528));
    CHECK(c1.rect(KeymapCtl::sample).right() <= c1.rect(KeymapCtl::page).x);

    // MIDI learn: "keymap_varispeed", a press (not a value action), its words.
    CHECK(u::keymap_action_name(KeymapCtl::varispeed) == "keymap_varispeed");
    const auto a = u::parse_keymap_action("keymap_varispeed");
    REQUIRE(a);
    CHECK(a->ctl == KeymapCtl::varispeed);
    CHECK_FALSE(u::is_keymap_value_action("keymap_varispeed"));
    const auto names = u::keymap_action_names();
    CHECK(std::find(names.begin(), names.end(), "keymap_varispeed") != names.end());
    const auto words = u::app_action_words("keymap_varispeed");
    CHECK(words.known);
    CHECK(words.text == "KEYMAP VARISPEED");
}
