// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Panel knobs (issue #236, ADR 0275): the knobs' order by CC number per
// input (excluded CCs left out, a learned CC leaving it), what counts as
// learned (a macro knob with no MACRO doesn't), the routing's precedence
// (learned > panel > free, knobs past N free), the focus (follow, cleared
// when its panel goes, a new list of controls), relative motion, the K tags,
// and the TRACK FX and MIDI FX slots' controls in reading order. Issue #239
// (ADR 0279): the controls' kinds, a choice's step (8 CC units), its carry,
// its ends, a switch, the list recomputed by a choice.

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

    // Issue #243: a value in the label row (a horizontal slider's "8.0S" at
    // its right): the tag just left of it, never on it.
    const u::Rect slider{100, 40, 200, 44};
    const u::Rect value{256, 40, 44, 18};
    CHECK(u::intersects(u::knob_tag_rect(slider, 2), value));
    const auto beside = u::knob_tag_rect(slider, 2, value);
    CHECK_FALSE(u::intersects(beside, value));
    CHECK(beside.right() == value.x - u::knob_tag_value_gap);
    CHECK(beside.y == slider.y);
    CHECK(beside.w == u::knob_tag_w(2));
    CHECK(beside.h == u::knob_tag_h);
    CHECK(u::knob_tag_rect(slider, 12, value).right() == value.x - u::knob_tag_value_gap);
    // A value elsewhere (under the label row), or none: the top right.
    CHECK(u::knob_tag_rect(slider, 2, u::Rect{256, 62, 44, 18}) == u::knob_tag_rect(slider, 2));
    CHECK(u::knob_tag_rect(slider, 2, u::Rect{}) == u::knob_tag_rect(slider, 2));
    // No room left of the value: no tag.
    CHECK(u::knob_tag_rect(u::Rect{100, 40, 30, 44}, 2, u::Rect{110, 40, 20, 18}).empty());
    CHECK_FALSE(u::intersects(u::Rect{0, 0, 10, 10}, u::Rect{10, 0, 10, 10}));
    CHECK(u::intersects(u::Rect{0, 0, 10, 10}, u::Rect{9, 9, 10, 10}));
}

TEST_CASE("panel knobs: a TRACK FX slot's tiles in reading order, the 400 row's after; a MIDI FX slot's",
          "[ui][panel_knobs]")
{
    using T = e::EffectType;
    using H = u::BottomHeight;
    // Choices in their place too (issue #239: DISTORTION's Type, REVERB's Freeze).
    CHECK(keys(T::distortion, u::track_fx_knob_controls(1920, H::normal, 1, T::distortion)) ==
          std::vector<std::string>{"drive", "tone", "type", "mix", "out"});
    CHECK(keys(T::reverb, u::track_fx_knob_controls(1920, H::normal, 0, T::reverb)) ==
          std::vector<std::string>{"size", "decay", "freeze", "pre", "damp", "mix"});
    // At 400 the second-level row follows (REVERB's Width and Tail on Stop;
    // EQ's Low Cut, Mid Q, Mix).
    CHECK(keys(T::reverb, u::track_fx_knob_controls(1920, H::grown, 0, T::reverb)) ==
          std::vector<std::string>{"size", "decay", "freeze", "pre", "damp", "mix", "width", "tail"});
    CHECK(keys(T::tremolo, u::track_fx_knob_controls(1920, H::grown, 0, T::tremolo)) ==
          std::vector<std::string>{"rate", "depth", "shape", "phase", "mix", "ratemode", "launch"});
    // 220's Rate Mode (issue #307) takes no knob.
    for (const int w : {1096, 1736}) {
        for (const auto type : {T::tremolo, T::autopan}) {
            CHECK(keys(type, u::track_fx_knob_controls(w, H::normal, 0, type)) ==
                  std::vector<std::string>{"rate", "depth", "shape", "phase", "mix"});
        }
    }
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

    // MIDI FX: the tile knobs and the choices in the order shown (issue #239:
    // ARP's Mode, Rate, Feel, Octaves, Gate, Swing, Latch; issue #306:
    // Velocity, Rate Mode, and on MOD the source on the Rate's knob); not the taps.
    const auto midi_keys = [](e::MidiFxType type, bool rate_mod = false) {
        std::vector<std::string> out;
        for (const auto c : u::midi_fx_knob_controls(type, rate_mod)) {
            out.emplace_back(u::midi_fx_controls(type)[c].key);
        }
        return out;
    };
    CHECK(midi_keys(e::MidiFxType::arp) ==
          std::vector<std::string>{"mode", "rate", "feel", "octaves", "gate", "swing", "latch", "velocity", "ratemode"});
    CHECK(midi_keys(e::MidiFxType::arp, true) ==
          std::vector<std::string>{"mode", "source", "feel", "octaves", "gate", "swing", "latch", "velocity", "ratemode"});
    CHECK(midi_keys(e::MidiFxType::chord) ==
          std::vector<std::string>{"shape", "inversion", "voicing", "strum", "sync", "direction", "tilt"}); // no CAPTURE
    // OFFSET: no nudges; SLIDE beside Offset, so on knob 2 (ADR 0358).
    CHECK(midi_keys(e::MidiFxType::offset) == std::vector<std::string>{"offset", "slide", "units"});
    CHECK(u::midi_fx_knob_controls(e::MidiFxType::none).empty());
}

// ---------------------------------------------------------------------------
// Issue #239 (ADR 0279): choices and switches

namespace {
// `units` CC units of turn as the free knob hands it over.
float turn(int units)
{
    return static_cast<float>(units) / 127.0f;
}
} // namespace

TEST_CASE("panel knobs: a control's kind; a switch is OFF then ON; add() keeps the kinds in step", "[ui][panel_knobs]")
{
    CHECK(u::choice_kind({"OFF", "ON"}) == u::KnobControlKind::toggle());
    CHECK(u::KnobControlKind::toggle().options == 2);
    CHECK(u::choice_kind({"UP", "DOWN"}) == u::KnobControlKind::choice(2));
    CHECK(u::choice_kind({"LP", "HP", "BP", "NOTCH"}) == u::KnobControlKind::choice(4));
    CHECK_FALSE(u::KnobControlKind{}.stepped());
    CHECK(u::KnobControlKind::choice(3).stepped());
    CHECK(u::KnobControlKind::toggle().stepped());

    // Controls pushed without a kind stay continuous; add() fills the kinds in.
    auto p = panel("trackfx_fx1", {"trackfx_fx1_drive"});
    p.add("trackfx_fx1_type", u::KnobControlKind::choice(3));
    p.add("trackfx_fx1_mix");
    REQUIRE(p.controls.size() == 3);
    CHECK(p.kind_of(0) == u::KnobControlKind{});
    CHECK(p.kind_of(1) == u::KnobControlKind::choice(3));
    CHECK(p.kind_of(2) == u::KnobControlKind{});
    CHECK(p.kind_of(9) == u::KnobControlKind{});
    // Merged by id, the kinds go with the controls.
    const auto merged = u::merge_panels({panel("trackfx_fx1", {}), p});
    REQUIRE(merged.size() == 1);
    CHECK(merged[0].kind_of(1) == u::KnobControlKind::choice(3));
    // A choice is routed like any control: by its place.
    CHECK(u::route_knob(false, 2, &p) == u::RoutedKnob{KnobRoute::panel, 1});
}

TEST_CASE("panel knobs: a choice steps one option per 8 CC units; the turn left over carries", "[ui][panel_knobs]")
{
    PanelFocus focus;
    std::vector<KnobPanel> panels{panel("midifx_fx1", {})};
    panels[0].add("midifx_fx1_mode", u::KnobControlKind::choice(6));
    focus.focus("midifx_fx1", 0.0);
    REQUIRE(focus.follow(panels) != nullptr);
    REQUIRE(u::choice_step_units == 8);

    // 7 units: not a step yet; the 8th is.
    CHECK_FALSE(focus.stepped(0, 2, 6, turn(7)));
    CHECK(focus.stepped(0, 2, 6, turn(1)) == 3);
    // 8 at once: one step; 20 at once: two, and 4 carried.
    CHECK(focus.stepped(0, 3, 6, turn(8)) == 4);
    CHECK(focus.stepped(0, 4, 6, turn(-20)) == 2);
    CHECK_FALSE(focus.stepped(0, 2, 6, turn(-3))); // 4 + 3 = 7: not yet
    CHECK(focus.stepped(0, 2, 6, turn(-1)) == 1);  // the 8th
    // Left is the option before, right the next; a turn back eats the carry first.
    CHECK_FALSE(focus.stepped(0, 1, 6, turn(5)));
    CHECK_FALSE(focus.stepped(0, 1, 6, turn(-5))); // back to 0 carried
    CHECK_FALSE(focus.stepped(0, 1, 6, turn(7)));
    CHECK(focus.stepped(0, 1, 6, turn(1)) == 2);
    // Changed elsewhere (a tap): the carry starts afresh from there.
    CHECK_FALSE(focus.stepped(0, 2, 6, turn(6)));
    CHECK_FALSE(focus.stepped(0, 4, 6, turn(2))); // reads 4, not the 2 it left: 2 units, not 8
    CHECK(focus.stepped(0, 4, 6, turn(6)) == 5);
    // A status that lags (two messages before the next frame): set to 4, it
    // still reads 5; the next step goes on from 4, not from 5.
    CHECK(focus.stepped(0, 5, 6, turn(-8)) == 4);
    focus.chose(0, 4, 5);
    CHECK(focus.stepped(0, 5, 6, turn(-8)) == 3);
}

TEST_CASE("panel knobs: a choice stops at its first and last option, no wrap", "[ui][panel_knobs]")
{
    PanelFocus focus;
    std::vector<KnobPanel> panels{panel("trackfx_fx1", {})};
    panels[0].add("trackfx_fx1_mode", u::KnobControlKind::choice(4));
    focus.focus("trackfx_fx1", 0.0);
    REQUIRE(focus.follow(panels) != nullptr);

    // A big turn right lands on the last option, not past it.
    CHECK(focus.stepped(0, 1, 4, turn(100)) == 3);
    // Further right: nothing (no wrap to the first), and the turn isn't kept...
    CHECK_FALSE(focus.stepped(0, 3, 4, turn(30)));
    CHECK_FALSE(focus.stepped(0, 3, 4, turn(7)));
    // ...so 8 units back step at once.
    CHECK(focus.stepped(0, 3, 4, turn(-8)) == 2);
    // The same at the first option.
    CHECK(focus.stepped(0, 2, 4, turn(-127)) == 0);
    CHECK_FALSE(focus.stepped(0, 0, 4, turn(-40)));
    CHECK(focus.stepped(0, 0, 4, turn(8)) == 1);
    // A choice of one option never moves.
    CHECK_FALSE(focus.stepped(0, 0, 1, turn(64)));
    CHECK_FALSE(focus.stepped(0, 0, 0, turn(64)));
}

TEST_CASE("panel knobs: a switch turns on 8 units right, off 8 units left", "[ui][panel_knobs]")
{
    PanelFocus focus;
    std::vector<KnobPanel> panels{panel("trackfx_fx2", {})};
    panels[0].add("trackfx_fx2_on", u::KnobControlKind::toggle());
    focus.focus("trackfx_fx2", 0.0);
    REQUIRE(focus.follow(panels) != nullptr);
    const int n = u::KnobControlKind::toggle().options;

    CHECK_FALSE(focus.stepped(0, 0, n, turn(5)));
    CHECK(focus.stepped(0, 0, n, turn(3)) == 1); // ON
    CHECK_FALSE(focus.stepped(0, 1, n, turn(50))); // stays ON
    CHECK(focus.stepped(0, 1, n, turn(-8)) == 0);  // OFF
    CHECK_FALSE(focus.stepped(0, 0, n, turn(-8)));  // stays OFF
}

TEST_CASE("panel knobs: a choice that changes the panel's controls: the list recomputed, kept places keep their moves",
          "[ui][panel_knobs]")
{
    // A modulator-like panel: Type (a choice) first; its controls follow
    // the type (LFO: Rate, Depth; STEP: Steps, Rate, Depth).
    const auto lfo = [] {
        KnobPanel p = panel("mod_m01", {});
        p.add("mod_m01_type", u::KnobControlKind::choice(4));
        p.add("mod_m01_rate");
        p.add("mod_m01_depth");
        return p;
    };
    const auto step = [] {
        KnobPanel p = panel("mod_m01", {});
        p.add("mod_m01_type", u::KnobControlKind::choice(4));
        p.add("mod_m01_steps", u::KnobControlKind::choice(16));
        p.add("mod_m01_rate");
        p.add("mod_m01_depth");
        return p;
    };
    PanelFocus focus;
    std::vector<KnobPanel> panels{lfo()};
    focus.focus("mod_m01", 0.0);
    REQUIRE(focus.follow(panels) != nullptr);

    // Rate set to 0.6 (reads back 0.59); Type turned 12 units: one step, 4 carried.
    focus.wrote(1, 0.6f, 0.59f, 10.0);
    CHECK(focus.stepped(0, 0, 4, turn(12)) == 1);

    // The type changed the panel's controls: the new list is used at once.
    panels = {step()};
    const auto* p = focus.follow(panels);
    REQUIRE(p != nullptr);
    REQUIRE(p->controls.size() == 4);
    CHECK(p->controls[1] == "mod_m01_steps");
    CHECK(p->kind_of(1) == u::KnobControlKind::choice(16));
    CHECK(u::route_knob(false, 4, p) == u::RoutedKnob{KnobRoute::panel, 3}); // knob 4: Depth now
    // Type kept its knob (K1) and its carry: 4 more units make the next step.
    CHECK(focus.stepped(0, 1, 4, turn(4)) == 2);
    // Knob 2 is Steps now: the Rate's move memory isn't carried over to it.
    CHECK(focus.moved(1, 0.59f, 0.1f) == Approx(0.69f));
    // Steps is a choice: it steps from where it reads.
    CHECK(focus.stepped(1, 7, 16, turn(8)) == 8);

    // Back to LFO: Type keeps its place and its memory; Rate is new at K2.
    CHECK_FALSE(focus.stepped(0, 2, 4, turn(-3)));
    panels = {lfo()};
    p = focus.follow(panels);
    REQUIRE(p != nullptr);
    CHECK(p->controls.size() == 3);
    CHECK(focus.stepped(0, 2, 4, turn(-5)) == 1); // -3 carried + -5
}
