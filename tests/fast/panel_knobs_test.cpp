// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Panel knobs (issue #236, ADR 0275): the knobs' order by CC number per
// input (excluded CCs left out, a learned CC leaving it), what counts as
// learned (a macro knob with no MACRO doesn't), the routing's precedence
// (learned > panel > free, knobs past N free), the focus (follow, cleared
// when its panel goes, a new list of controls), relative motion, the K tags,
// and the TRACK FX and MIDI FX slots' controls in reading order.

#include <pun/ui/midi_fx_row.hpp>
#include <pun/ui/panel_knobs.hpp>
#include <pun/ui/track_fx.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <vector>

using Catch::Approx;
using pun::ui::KnobOrder;
using pun::ui::KnobPanel;
using pun::ui::KnobRoute;
using pun::ui::PanelFocus;
namespace e = pun::engine;
namespace u = pun::ui;

namespace {
KnobPanel panel(std::string id, std::vector<std::string> controls)
{
    KnobPanel p;
    p.id = std::move(id);
    p.controls = std::move(controls);
    p.follows_track = true;
    return p;
}

std::vector<std::string> keys(e::EffectType type, const std::vector<std::size_t>& ctls)
{
    std::vector<std::string> out;
    for (const auto c : ctls) {
        out.emplace_back(u::track_fx_controls(type)[c].key);
    }
    return out;
}
} // namespace

TEST_CASE("panel knobs: the knobs are each input's CCs by number, the lowest knob 1", "[ui][panel_knobs]")
{
    KnobOrder order;
    const KnobOrder::Learned none;
    CHECK_FALSE(order.knob("MPK", 20, none));
    CHECK(order.count("MPK", none) == 0);

    // Turned in any order: the order is by CC number.
    CHECK(order.hear("MPK", 74));
    CHECK(order.hear("MPK", 71));
    CHECK_FALSE(order.hear("MPK", 74)); // heard before
    CHECK(order.hear("MPK", 20));
    CHECK(order.knob("MPK", 20, none) == 1);
    CHECK(order.knob("MPK", 71, none) == 2);
    CHECK(order.knob("MPK", 74, none) == 3);
    CHECK(order.count("MPK", none) == 3);
    CHECK_FALSE(order.knob("MPK", 72, none)); // not heard yet

    // The mod wheel, the pedals and the channel mode messages are never knobs.
    for (const int cc : {1, 64, 66, 69, 120, 123, 127, -1, 128}) {
        CHECK_FALSE(order.hear("MPK", cc));
        CHECK_FALSE(order.knob("MPK", cc, none));
    }
    CHECK(order.count("MPK", none) == 3);

    // A knob turned later joins in its place.
    CHECK(order.hear("MPK", 21));
    CHECK(order.knob("MPK", 21, none) == 2);
    CHECK(order.knob("MPK", 74, none) == 4);

    // Each input its own order.
    CHECK(order.hear("Launch Control", 77));
    CHECK(order.knob("Launch Control", 77, none) == 1);
    CHECK_FALSE(order.knob("Launch Control", 20, none));
    REQUIRE(order.inputs().size() == 2);
    CHECK(order.inputs()[0].input == "MPK");
    CHECK(order.inputs()[0].ccs == std::vector<int>{20, 21, 71, 74});

    // Loaded from the mapping file: kept sorted, the excluded ones dropped.
    KnobOrder loaded;
    loaded.load({{"MPK", {74, 20, 64, 20, 71}}});
    CHECK(loaded.inputs()[0].ccs == std::vector<int>{20, 71, 74});
    CHECK(loaded.knob("MPK", 71, none) == 2);
}

TEST_CASE("panel knobs: a CC learned later leaves the order; the knobs after it move up", "[ui][panel_knobs]")
{
    KnobOrder order;
    order.load({{"MPK", {20, 21, 22, 23}}});
    std::vector<int> learned_ccs;
    const KnobOrder::Learned learned = [&](int cc) {
        return std::find(learned_ccs.begin(), learned_ccs.end(), cc) != learned_ccs.end();
    };
    CHECK(order.knob("MPK", 23, learned) == 4);
    learned_ccs = {21};
    CHECK_FALSE(order.knob("MPK", 21, learned)); // does its own job
    CHECK(order.knob("MPK", 20, learned) == 1);
    CHECK(order.knob("MPK", 22, learned) == 2);
    CHECK(order.knob("MPK", 23, learned) == 3);
    CHECK(order.count("MPK", learned) == 3);
    learned_ccs.clear(); // unlearned: back in its place
    CHECK(order.knob("MPK", 22, learned) == 3);
}

TEST_CASE("panel knobs: learned is what the mapper doesn't hand the free knob, a macro knob with no MACRO aside",
          "[ui][panel_knobs]")
{
    auto mapping = e::default_mapping();
    mapping.bindings.insert(mapping.bindings.begin(), {"midi:ch1:cc:74", e::app_value_action("trackfx_level")});
    mapping.bindings.insert(mapping.bindings.begin(), {"midi:ch1:cc:21", e::parameter_action(4096)});
    const e::InputMapper mapper(mapping);
    u::ModBank bank{};

    CHECK_FALSE(u::knob_learned(mapper, bank, 1, 20)); // the catch-all placeholder: free
    CHECK(u::knob_learned(mapper, bank, 1, 74));       // learned onto Level
    CHECK_FALSE(u::knob_learned(mapper, bank, 2, 74)); // on channel 1 only
    CHECK(u::knob_learned(mapper, bank, 1, 21));       // an exact binding to a parameter
    // K1 (CC 70) with no MACRO is a free knob; with one it does its job.
    CHECK_FALSE(u::knob_learned(mapper, bank, 1, 70));
    bank[3] = e::default_modulator_settings(e::ModType::macro);
    CHECK(u::knob_learned(mapper, bank, 1, 70));
    CHECK_FALSE(u::knob_learned(mapper, bank, 1, 71)); // K2: still none
}

TEST_CASE("panel knobs: learned first, then the focused panel's control k, then the free knob", "[ui][panel_knobs]")
{
    const auto p = panel("trackfx_fx2", {"trackfx_fx2_drive", "trackfx_fx2_tone", "trackfx_fx2_mix"});
    CHECK(u::route_knob(true, 1, &p).route == KnobRoute::learned);
    CHECK(u::route_knob(false, 1, &p) == u::RoutedKnob{KnobRoute::panel, 0});
    CHECK(u::route_knob(false, 3, &p) == u::RoutedKnob{KnobRoute::panel, 2});
    CHECK(u::route_knob(false, 4, &p).route == KnobRoute::free); // past N: free
    CHECK(u::route_knob(false, std::nullopt, &p).route == KnobRoute::free);
    CHECK(u::route_knob(false, 1, nullptr).route == KnobRoute::free); // no focus
    const auto empty = panel("midifx_fx1", {});
    CHECK(u::route_knob(false, 1, &empty).route == KnobRoute::free);
}

TEST_CASE("panel knobs: focus stays, follows the id, is cleared when its panel goes; the tags' time",
          "[ui][panel_knobs]")
{
    PanelFocus focus;
    CHECK_FALSE(focus.has_focus());
    std::vector<KnobPanel> panels{panel("trackfx_fx1", {"trackfx_fx1_drive"}),
                                  panel("trackfx_fx2", {"trackfx_fx2_cutoff", "trackfx_fx2_reso"})};
    CHECK(focus.follow(panels) == nullptr);
    focus.focus("trackfx_fx2", 1000.0);
    const auto* p = focus.follow(panels);
    REQUIRE(p != nullptr);
    CHECK(p->id == "trackfx_fx2");
    CHECK(focus.tags_shown(1000.0));
    CHECK(focus.tags_shown(1000.0 + u::panel_tag_ms - 1.0));
    CHECK_FALSE(focus.tags_shown(1000.0 + u::panel_tag_ms));
    focus.used(5000.0); // a knob turned
    CHECK(focus.tags_shown(5100.0));

    // Another track with the same slot filled: the same panel (by id).
    panels[1].controls = {"trackfx_fx2_cutoff", "trackfx_fx2_reso"};
    CHECK(focus.follow(panels) != nullptr);

    // The relative moves remember the value set while it reads back the same...
    CHECK(focus.moved(0, 0.5f, 0.1f) == Approx(0.6f));
    focus.wrote(0, 0.6f, 0.59f, 5200.0);
    CHECK(focus.moved(0, 0.59f, 0.1f) == Approx(0.7f));
    CHECK(focus.moved(0, 0.3f, 0.1f) == Approx(0.4f)); // changed elsewhere: from there
    CHECK(focus.moved(1, 0.95f, 0.1f) == Approx(1.0f)); // clamped
    CHECK(focus.moved(1, 0.05f, -0.1f) == Approx(0.0f));
    // ...until the list changes (another type in the slot): recomputed, forgotten.
    panels[1].controls = {"trackfx_fx2_bits", "trackfx_fx2_down", "trackfx_fx2_mix"};
    p = focus.follow(panels);
    REQUIRE(p != nullptr);
    CHECK(p->controls.size() == 3);
    CHECK(focus.moved(0, 0.59f, 0.1f) == Approx(0.69f));

    // Its panel gone (removed, or an empty slot on the new track): cleared.
    panels.pop_back();
    CHECK(focus.follow(panels) == nullptr);
    CHECK_FALSE(focus.has_focus());
    CHECK_FALSE(focus.tags_shown(5300.0));

    // Another panel tapped takes the focus.
    focus.focus("trackfx_fx1", 6000.0);
    focus.focus("midifx_fx1", 6100.0);
    CHECK(focus.id() == "midifx_fx1");
}

TEST_CASE("panel knobs: panels by point and id, merged by id; the K tags", "[ui][panel_knobs]")
{
    auto a = panel("midifx_fx2", {"midifx_fx2_gate", "midifx_fx2_swing"});
    a.areas = {u::Rect{100, 0, 80, 56}};
    auto b = panel("midifx_fx2", {"midifx_fx2_gate", "midifx_fx2_swing"});
    b.areas = {u::Rect{0, 100, 600, 160}};
    b.control_rects = {u::Rect{200, 108, 72, 62}, u::Rect{280, 108, 72, 62}};
    auto c = panel("trackfx_fx1", {"trackfx_fx1_drive"});
    c.areas = {u::Rect{0, 300, 300, 200}};
    const auto merged = u::merge_panels({a, c, b});
    REQUIRE(merged.size() == 2);
    CHECK(merged[0].areas.size() == 2);
    CHECK(merged[0].control_rects.size() == 2);
    CHECK(merged[0].control_rects[1] == u::Rect{280, 108, 72, 62});
    CHECK(u::panel_at(merged, 120, 10)->id == "midifx_fx2");
    CHECK(u::panel_at(merged, 10, 150)->id == "midifx_fx2");
    CHECK(u::panel_at(merged, 10, 350)->id == "trackfx_fx1");
    CHECK(u::panel_at(merged, 700, 10) == nullptr);
    CHECK(u::panel_by_id(merged, "trackfx_fx1") == &merged[1]);
    CHECK(u::panel_by_id(merged, "") == nullptr);

    CHECK(u::knob_tag_text(3) == "K3");
    CHECK(u::knob_tag_text(12) == "K12");
    // The tag in the label row's top right corner, clear of the value under it.
    const u::Rect tile{200, 108, 72, 62};
    const auto tag = u::knob_tag_rect(tile, 1);
    CHECK(tag.right() == tile.right());
    CHECK(tag.y == tile.y);
    CHECK(tag.h == u::knob_tag_h);
    CHECK(tag.w == u::knob_tag_w(1));
    CHECK(u::knob_tag_w(10) > u::knob_tag_w(9));
    CHECK(u::knob_tag_rect(u::Rect{}, 1).empty());
}

TEST_CASE("panel knobs: a TRACK FX slot's tiles in reading order, the 400 row's after; a MIDI FX slot's",
          "[ui][panel_knobs]")
{
    using T = e::EffectType;
    using H = u::BottomHeight;
    // Choices left out (DISTORTION's Type, REVERB's Freeze).
    CHECK(keys(T::distortion, u::track_fx_knob_controls(1920, H::normal, 1, T::distortion)) ==
          std::vector<std::string>{"drive", "tone", "mix", "out"});
    CHECK(keys(T::reverb, u::track_fx_knob_controls(1920, H::normal, 0, T::reverb)) ==
          std::vector<std::string>{"size", "decay", "pre", "damp", "mix"});
    // At 400 the second-level row follows (REVERB's Width; EQ's Low Cut, Mid Q, Mix).
    CHECK(keys(T::reverb, u::track_fx_knob_controls(1920, H::grown, 0, T::reverb)) ==
          std::vector<std::string>{"size", "decay", "pre", "damp", "mix", "width"});
    const auto eq = keys(T::eq, u::track_fx_knob_controls(1920, H::grown, 5, T::eq));
    REQUIRE(eq.size() == 9);
    CHECK(eq[6] == "lowcut");
    CHECK(eq[8] == "mix");
    // Folded: as at 220.
    CHECK(u::track_fx_knob_controls(1920, H::folded, 0, T::reverb) ==
          u::track_fx_knob_controls(1920, H::normal, 0, T::reverb));
    // LO-FI in a 1280 window (a 1096 px tab): what doesn't fit at 220 comes at 400, after the
    // first-level tiles; the big AGE first.
    const auto lofi220 = keys(T::lofi, u::track_fx_knob_controls(1096, H::normal, 2, T::lofi));
    const auto lofi400 = keys(T::lofi, u::track_fx_knob_controls(1096, H::grown, 2, T::lofi));
    REQUIRE_FALSE(lofi220.empty());
    CHECK(lofi220.front() == "age");
    CHECK(lofi220.size() < lofi400.size());
    CHECK(lofi400.size() == 9);
    CHECK(std::equal(lofi220.begin(), lofi220.end(), lofi400.begin()));
    CHECK(u::track_fx_knob_controls(1920, H::normal, 0, T::none).empty());

    // MIDI FX: the tile knobs in the order shown (ARP's Gate and Swing).
    const auto arp = u::midi_fx_knob_controls(e::MidiFxType::arp);
    REQUIRE_FALSE(arp.empty());
    for (const auto c : arp) {
        CHECK(u::midi_fx_controls(e::MidiFxType::arp)[c].kind == u::FxCtlKind::tile);
    }
    CHECK(u::midi_fx_controls(e::MidiFxType::arp)[arp[0]].key == "gate");
    CHECK(u::midi_fx_knob_controls(e::MidiFxType::none).empty());
}
