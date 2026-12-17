// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The MIDI FX row (issue #84), the plain part: the row's and the detail's
// layout (44 px targets at 1280 and 1920), the tiles' lines and states, what
// goes through the chain (IN -> OUT), each effect's controls (what they show,
// what they write), the row's modes (add, edit, replace, the detail), MIDI
// learn's names and value actions, the arp's step events folded into the
// view state; and end to end with an engine: add, remove (packed), move,
// duplicate, replace, ON / OFF, BYPASS and parameters through the view
// model, and a change made elsewhere seen by the poll.

#include <pun/engine/engine.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/midi_fx_row.hpp>
#include <pun/ui/mod_targets.hpp>
#include <pun/ui/view_model.hpp>
#include <pun/ui/view_state.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using Catch::Approx;
using pun::engine::ArpMidiEffect;
using pun::engine::ChorderMidiEffect;
using pun::engine::MidiFxChainStatus;
using pun::engine::MidiFxType;
using pun::engine::OffsetMidiEffect;
using pun::ui::MidiFxAction;
using pun::ui::MidiFxRowUi;
using pun::ui::Rect;

namespace {

bool overlaps(const Rect& a, const Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

pun::engine::MidiFxSlotStatus slot(MidiFxType type, bool on = true)
{
    pun::engine::MidiFxSlotStatus s;
    s.type = type;
    s.on = on;
    s.params = pun::engine::default_midi_fx_params(type);
    return s;
}

std::size_t ctl(MidiFxType type, std::string_view key)
{
    const auto i = pun::ui::midi_fx_control_index(type, key);
    REQUIRE(i.has_value());
    return *i;
}

} // namespace

TEST_CASE("midi fx row: the row and the detail fit 44 px targets at 1280 and 1920", "[ui][midi_fx]")
{
    for (const int width : {960, 1440}) {
        for (std::size_t n = 0; n <= 4; ++n) {
            const auto l = pun::ui::layout_midi_fx_row(width, n);
            CHECK(l.chain.h >= 44);
            CHECK(l.chain.bottom() <= pun::ui::frame::midi_fx_row_height);
            Rect last = l.chain;
            for (std::size_t i = 0; i < n; ++i) {
                CHECK(l.tiles[i].x > last.right());
                CHECK(l.on[i].w == 44);
                CHECK(l.on[i].h == 44);
                CHECK(l.body[i].w >= 88);
                CHECK(l.tiles[i].right() <= width);
                last = l.tiles[i];
            }
            if (n < 4) {
                CHECK(l.add.x > last.right()); // + ADD after the last effect
                CHECK(l.add.right() <= width);
                CHECK(l.add.w >= 44);
            } else {
                CHECK(l.add.empty());
            }
        }
        const auto add = pun::ui::layout_midi_fx_add(width);
        CHECK(add.cancel.right() <= width);
        for (const auto& t : add.types) {
            CHECK(t.w >= 44);
            CHECK_FALSE(overlaps(t, add.cancel));
        }
        for (const auto type : pun::ui::midi_fx_addable) {
            const auto d = pun::ui::layout_midi_fx_detail(width, type);
            REQUIRE(d.controls.size() == pun::ui::midi_fx_controls(type).size());
            for (std::size_t i = 0; i < d.controls.size(); ++i) {
                const auto& r = d.controls[i];
                if (type == MidiFxType::arp && i == ctl(type, "source")) {
                    CHECK(r.empty()); // in the Rate's place on MOD only (issue #306)
                    continue;
                }
                CHECK(r.w >= 44);
                CHECK(r.h == pun::ui::midi_fx_detail::row_h);
                CHECK(r.right() <= width);
                CHECK_FALSE(overlaps(r, d.head));
                CHECK_FALSE(overlaps(r, d.strip));
                for (std::size_t k = i + 1; k < d.controls.size(); ++k) {
                    CHECK_FALSE(overlaps(r, d.controls[k]));
                }
            }
            CHECK(d.strip.bottom() <= pun::ui::frame::midi_fx_detail_height);
            CHECK(d.strip.h >= 60);
        }
    }
    // The frame: the detail's 160 px come from SOUND (a short window also
    // folds the bottom row, issue #95: frame_layout_test).
    pun::ui::FrameOptions o;
    o.width = 1920;
    o.height = 1080;
    const auto closed = pun::ui::layout_frame(o);
    o.midi_fx_detail = true;
    const auto open = pun::ui::layout_frame(o);
    CHECK(closed.midi_fx_detail.empty());
    CHECK(open.midi_fx_detail.y == open.midi_fx_row.bottom());
    CHECK(open.midi_fx_detail.h == 160);
    CHECK(open.sound.y == open.midi_fx_detail.bottom());
    CHECK(open.sound.h == closed.sound.h - 160);
}

TEST_CASE("midi fx row: the tiles' lines, their states and what goes through", "[ui][midi_fx]")
{
    auto arp = slot(MidiFxType::arp);
    arp.params.values[ArpMidiEffect::mode] = 2.0f;
    arp.params.values[ArpMidiEffect::octaves] = 2.0f;
    CHECK(pun::ui::midi_fx_settings(MidiFxType::arp, arp.params) == "UP-DN \xc2\xb7 1/16 \xc2\xb7 2 OCT");
    auto chord = slot(MidiFxType::chord);
    chord.params.values[ChorderMidiEffect::shape] = 2.0f;
    chord.params.values[ChorderMidiEffect::inversion] = 1.0f;
    chord.params.values[ChorderMidiEffect::strum] = 20.0f;
    CHECK(pun::ui::midi_fx_settings(MidiFxType::chord, chord.params) ==
          "7TH \xc2\xb7 INV 1 \xc2\xb7 CLOSE \xc2\xb7 20 MS");
    auto offset = slot(MidiFxType::offset);
    offset.params.values[OffsetMidiEffect::offset] = 7.0f;
    CHECK(pun::ui::midi_fx_settings(MidiFxType::offset, offset.params) == "+7 ST \xc2\xb7 80 MS"); // SLIDE (ADR 0358)
    offset.params.values[OffsetMidiEffect::mode] = 1.0f; // OCTAVES: 7 snaps to +12
    CHECK(pun::ui::midi_fx_settings(MidiFxType::offset, offset.params) == "+1 OCT \xc2\xb7 80 MS");
    offset.params.values[OffsetMidiEffect::mode] = 0.0f;

    // OFFSET +7 then CHORD 7TH INV 1: C3 goes in as G3, out as 7TH on G3 inverted.
    MidiFxChainStatus c;
    c.slots[0] = offset;
    c.slots[1] = chord;
    c.slots[2] = arp;
    std::array<pun::ui::MidiFxStepView, 4> steps{};
    auto f = pun::ui::midi_fx_flow(c, steps, {60, 60});
    CHECK(f.in[0] == std::vector<std::uint8_t>{60});
    CHECK(f.out[0] == std::vector<std::uint8_t>{67});
    CHECK(f.in[1] == std::vector<std::uint8_t>{67});
    CHECK(f.out[1] == std::vector<std::uint8_t>{71, 74, 77, 79}); // 67 + (4 7 10 12)
    CHECK(f.out[2].empty());                                    // the arp is not stepping
    steps[2].playing = true;
    steps[2].pitch = 74;
    f = pun::ui::midi_fx_flow(c, steps, {60});
    CHECK(f.out[2] == std::vector<std::uint8_t>{74});
    // OFF and BYPASS pass the notes as they are; an armed CHORD too.
    c.slots[0].on = false;
    f = pun::ui::midi_fx_flow(c, steps, {60});
    CHECK(f.out[0] == std::vector<std::uint8_t>{60});
    c.slots[0].on = true;
    c.slots[1].params.values[ChorderMidiEffect::capture] = 1.0f;
    f = pun::ui::midi_fx_flow(c, steps, {60});
    CHECK(f.out[1] == std::vector<std::uint8_t>{67});
    c.slots[1].params.values[ChorderMidiEffect::capture] = 0.0f;
    c.bypass = true;
    f = pun::ui::midi_fx_flow(c, steps, {60});
    CHECK(f.out[1] == std::vector<std::uint8_t>{60});
    c.bypass = false;
    // Off the keyboard: dropped.
    f = pun::ui::midi_fx_flow(c, steps, {125});
    CHECK(f.out[0].empty());
    CHECK(pun::ui::notes_text({60, 64, 67, 71, 74}, 3) == "C3 E3 G3 +2");
    CHECK(pun::ui::notes_text({}) == "-");

    // The tiles.
    f = pun::ui::midi_fx_flow(c, steps, {60});
    auto look = pun::ui::midi_fx_tile_look(c.slots[0], steps[0], f.in[0], f.out[0], false, false);
    CHECK(look.name == "OFFSET");
    CHECK(look.now == "C3 > G3");
    steps[2].step = 2;
    steps[2].steps = 8;
    look = pun::ui::midi_fx_tile_look(c.slots[2], steps[2], f.in[2], f.out[2], true, false);
    CHECK(look.now == "STEP 3/8 D4");
    CHECK(look.steps == 8);
    CHECK(look.step == 2);
    CHECK(look.open);
    c.slots[2].params.values[ArpMidiEffect::latch] = 1.0f;
    CHECK(pun::ui::midi_fx_tile_look(c.slots[2], steps[2], {}, {}, false, false).latch);
    c.slots[1].params.values[ChorderMidiEffect::capture] = 1.0f;
    look = pun::ui::midi_fx_tile_look(c.slots[1], steps[1], {67}, {67}, false, false);
    CHECK(look.armed);
    CHECK(look.now == "PLAY A CHORD");
    c.slots[0].on = false;
    look = pun::ui::midi_fx_tile_look(c.slots[0], steps[0], {60}, {60}, false, false);
    CHECK_FALSE(look.on);
    CHECK(look.now == "OFF");
    look = pun::ui::midi_fx_tile_look(c.slots[2], steps[2], {60}, {74}, false, true);
    CHECK(look.bypassed);
    CHECK(look.now == "BYPASSED");
    CHECK(look.steps == 0); // no steps lit under BYPASS
}

TEST_CASE("midi fx row: each effect's controls show and write its parameters", "[ui][midi_fx]")
{
    // ARP.
    auto p = pun::engine::default_midi_fx_params(MidiFxType::arp);
    CHECK(pun::ui::midi_fx_controls(MidiFxType::arp).size() == 10); // the Rate and its source share a place
    CHECK(pun::ui::midi_fx_ctl_state(MidiFxType::arp, ctl(MidiFxType::arp, "rate"), p).value == 2.0f); // 1/16
    CHECK(pun::ui::midi_fx_ctl_state(MidiFxType::arp, ctl(MidiFxType::arp, "rate"), p).text == "1/16");
    CHECK(pun::ui::midi_fx_ctl_choices(MidiFxType::arp, ctl(MidiFxType::arp, "mode")).size() == 5);
    CHECK(pun::ui::midi_fx_ctl_state(MidiFxType::arp, ctl(MidiFxType::arp, "gate"), p).value == Approx(50.0f));
    auto w = pun::ui::midi_fx_set_value(MidiFxType::arp, ctl(MidiFxType::arp, "gate"), 75.0f);
    REQUIRE(w.size() == 1);
    CHECK(w[0].first == ArpMidiEffect::gate);
    CHECK(w[0].second == Approx(0.75f));
    w = pun::ui::midi_fx_set_value(MidiFxType::arp, ctl(MidiFxType::arp, "swing"), 90.0f); // clamped
    CHECK(w[0].second == Approx(0.75f));
    w = pun::ui::midi_fx_set_choice(MidiFxType::arp, ctl(MidiFxType::arp, "octaves"), 1);
    CHECK(w[0].first == ArpMidiEffect::octaves);
    CHECK(w[0].second == 2.0f);
    p.values[ArpMidiEffect::latch] = 1.0f;
    CHECK(pun::ui::midi_fx_ctl_state(MidiFxType::arp, ctl(MidiFxType::arp, "latch"), p).active);

    // CHORD.
    p = pun::engine::default_midi_fx_params(MidiFxType::chord);
    const auto capture = ctl(MidiFxType::chord, "capture");
    auto s = pun::ui::midi_fx_ctl_state(MidiFxType::chord, capture, p);
    CHECK(s.text == "CAPTURE");
    CHECK_FALSE(s.active);
    w = pun::ui::midi_fx_tap(MidiFxType::chord, capture, p);
    CHECK(w == pun::ui::MidiFxWrites{{ChorderMidiEffect::capture, 1.0f}});
    p.values[ChorderMidiEffect::capture] = 1.0f;
    s = pun::ui::midi_fx_ctl_state(MidiFxType::chord, capture, p);
    CHECK(s.active);
    CHECK(s.text == "PLAY A CHORD");
    CHECK(pun::ui::midi_fx_tap(MidiFxType::chord, capture, p) == pun::ui::MidiFxWrites{{ChorderMidiEffect::capture, 0.0f}});
    p.values[ChorderMidiEffect::strum_sync] = 2.0f;
    CHECK(pun::ui::midi_fx_ctl_state(MidiFxType::chord, ctl(MidiFxType::chord, "strum"), p).dim); // synced: ms unused
    w = pun::ui::midi_fx_set_value(MidiFxType::chord, ctl(MidiFxType::chord, "tilt"), -50.0f);
    CHECK(w[0].first == ChorderMidiEffect::vel_tilt);
    CHECK(w[0].second == Approx(-0.5f));
    CHECK(pun::ui::midi_fx_ctl_value_spec(MidiFxType::chord, ctl(MidiFxType::chord, "tilt")).centred);
    CHECK(pun::ui::midi_fx_ctl_choices(MidiFxType::chord, ctl(MidiFxType::chord, "shape")).back() == "CUSTOM");
    // Direction (issue #289): UP, DOWN, PLAYED; the hidden order is no control.
    const auto direction = ctl(MidiFxType::chord, "direction");
    CHECK(pun::ui::midi_fx_ctl_choices(MidiFxType::chord, direction) == std::vector<std::string>{"UP", "DOWN", "PLAYED"});
    CHECK(pun::ui::midi_fx_set_choice(MidiFxType::chord, direction, 2) ==
          pun::ui::MidiFxWrites{{ChorderMidiEffect::strum_dir, 2.0f}});
    p.values[ChorderMidiEffect::strum_dir] = 2.0f;
    CHECK(pun::ui::midi_fx_ctl_state(MidiFxType::chord, direction, p).index == 2);
    CHECK(pun::ui::midi_fx_controls(MidiFxType::chord).size() == 8);

    // OFFSET: the nudge, by an octave in OCTAVES.
    p = pun::engine::default_midi_fx_params(MidiFxType::offset);
    const auto up = ctl(MidiFxType::offset, "nudge_up");
    const auto down = ctl(MidiFxType::offset, "nudge_down");
    CHECK(pun::ui::midi_fx_tap(MidiFxType::offset, up, p) == pun::ui::MidiFxWrites{{OffsetMidiEffect::offset, 1.0f}});
    p.values[OffsetMidiEffect::offset] = -24.0f;
    CHECK(pun::ui::midi_fx_tap(MidiFxType::offset, down, p) == pun::ui::MidiFxWrites{{OffsetMidiEffect::offset, -24.0f}});
    p.values[OffsetMidiEffect::offset] = 7.0f;
    p.values[OffsetMidiEffect::mode] = 1.0f;
    CHECK(pun::ui::midi_fx_ctl_state(MidiFxType::offset, ctl(MidiFxType::offset, "offset"), p).value == 12.0f);
    CHECK(pun::ui::midi_fx_ctl_state(MidiFxType::offset, up, p).text == "+12");
    CHECK(pun::ui::midi_fx_tap(MidiFxType::offset, up, p) == pun::ui::MidiFxWrites{{OffsetMidiEffect::offset, 24.0f}});
    CHECK(pun::ui::midi_fx_tap(MidiFxType::offset, ctl(MidiFxType::offset, "nudge_zero"), p) ==
          pun::ui::MidiFxWrites{{OffsetMidiEffect::offset, 0.0f}});
    CHECK(pun::ui::midi_fx_controls(MidiFxType::pass_through).empty());
}

TEST_CASE("midi fx row: add, edit, replace and the detail, one open at a time", "[ui][midi_fx]")
{
    MidiFxRowUi ui;
    ui.tap_add(4); // full: no add strip
    CHECK(ui.mode() == MidiFxRowUi::Mode::row);
    ui.tap_add(2);
    CHECK(ui.mode() == MidiFxRowUi::Mode::add);
    ui.added(2); // at the end, open
    CHECK(ui.mode() == MidiFxRowUi::Mode::row);
    CHECK(ui.open() == std::optional<std::size_t>{2});
    ui.tap_body(0); // another detail: one at a time
    CHECK(ui.open() == std::optional<std::size_t>{0});
    ui.tap_body(0); // the open one closes
    CHECK_FALSE(ui.open());
    ui.tap_body(2);
    ui.long_press(1);
    CHECK(ui.mode() == MidiFxRowUi::Mode::edit);
    CHECK(ui.strip_slot() == 1);
    ui.moved(1, +1); // the strip follows the effect; the detail that was there moves left
    CHECK(ui.strip_slot() == 2);
    CHECK(ui.open() == std::optional<std::size_t>{1});
    ui.duplicated(0);
    CHECK(ui.open() == std::optional<std::size_t>{2});
    ui.replace();
    CHECK(ui.mode() == MidiFxRowUi::Mode::replace);
    ui.back(); // CANCEL: the edit strip again
    CHECK(ui.mode() == MidiFxRowUi::Mode::edit);
    ui.replace();
    ui.replaced(2);
    CHECK(ui.mode() == MidiFxRowUi::Mode::row);
    CHECK(ui.open() == std::optional<std::size_t>{2});
    ui.long_press(2);
    ui.removed(2);
    CHECK(ui.mode() == MidiFxRowUi::Mode::row);
    CHECK_FALSE(ui.open());
    ui.tap_body(3);
    ui.removed(1); // later ones move left
    CHECK(ui.open() == std::optional<std::size_t>{2});
    ui.validate(2); // another track, two effects: the detail on slot 3 closes
    CHECK_FALSE(ui.open());

    const auto a = pun::ui::midi_fx_edit_available(0, 2);
    CHECK_FALSE(a.reason[0].empty()); // MOVE left at the start
    CHECK(a.reason[1].empty());
    CHECK(a.reason[2].empty());
    const auto b = pun::ui::midi_fx_edit_available(3, 4);
    CHECK(b.reason[0].empty());
    CHECK_FALSE(b.reason[1].empty()); // MOVE right at the end
    CHECK_FALSE(b.reason[2].empty()); // DUPLICATE: full
    CHECK(b.reason[3].empty());       // REPLACE always
}

TEST_CASE("midi fx row: MIDI learn names follow the selected track or pin one", "[ui][midi_fx]")
{
    MidiFxAction a;
    a.kind = MidiFxAction::Kind::control;
    a.slot = 1;
    a.key = "gate";
    CHECK(pun::ui::midi_fx_action_name(a) == "midifx_fx2_gate");
    CHECK(pun::ui::parse_midi_fx_action("midifx_fx2_gate") == a);
    a.track = 2;
    CHECK(pun::ui::midi_fx_action_name(a) == "midifx_t03_fx2_gate");
    CHECK(pun::ui::parse_midi_fx_action("midifx_t03_fx2_gate") == a);
    a = {};
    a.kind = MidiFxAction::Kind::bypass;
    CHECK(pun::ui::midi_fx_action_name(a) == "midifx_bypass");
    a.kind = MidiFxAction::Kind::on;
    a.slot = 3;
    CHECK(pun::ui::parse_midi_fx_action("midifx_fx4_on") == a);
    CHECK(pun::ui::parse_midi_fx_action("midifx_fx1_open")->kind == MidiFxAction::Kind::open);
    CHECK(pun::ui::parse_midi_fx_action("midifx_add")->kind == MidiFxAction::Kind::add);
    CHECK(pun::ui::parse_midi_fx_action("midifx_fx3_nudge_up")->key == "nudge_up");
    for (const auto* bad : {"midifx_fx5_on", "midifx_fx0_on", "midifx_fx1_bogus", "midifx_t17_bypass", "midifx_",
                            "shape_cutoff", "midifx_fx1"}) {
        CHECK_FALSE(pun::ui::parse_midi_fx_action(bad));
    }
    for (const auto* knob : {"midifx_fx1_gate", "midifx_fx2_swing", "midifx_fx1_strum", "midifx_fx4_tilt",
                             "midifx_t01_fx1_offset"}) {
        CHECK(pun::ui::is_midi_fx_value_action(knob));
    }
    for (const auto* press : {"midifx_fx1_latch", "midifx_fx1_on", "midifx_bypass", "midifx_fx1_capture"}) {
        CHECK_FALSE(pun::ui::is_midi_fx_value_action(press));
    }
}

TEST_CASE("midi fx row: GLIDE's add strip entry, tiles, readouts, hint and learn names", "[ui][midi_fx][glide]")
{
    using pun::engine::GlideMidiEffect;
    constexpr auto G = MidiFxType::glide;
    // The add strip offers it, after OFFSET.
    CHECK(pun::ui::midi_fx_addable.back() == G);
    CHECK(pun::ui::midi_fx_name(G) == "GLIDE");
    const auto add = pun::ui::layout_midi_fx_add(960);
    CHECK(add.types.back().right() <= add.cancel.x);

    // The tiles: Time (a knob), Sync (8 values), Hold.
    const auto controls = pun::ui::midi_fx_controls(G);
    REQUIRE(controls.size() == 3);
    CHECK(controls[0].label == "Time");
    CHECK(controls[0].kind == pun::ui::FxCtlKind::tile);
    CHECK(controls[1].kind == pun::ui::FxCtlKind::choice);
    CHECK(controls[2].kind == pun::ui::FxCtlKind::choice);
    const auto time = ctl(G, "glide_time");
    const auto sync = ctl(G, "glide_sync");
    const auto hold = ctl(G, "glide_hold");
    const auto choices = pun::ui::midi_fx_ctl_choices(G, sync);
    REQUIRE(choices.size() == 8);
    CHECK(choices.front() == "OFF");
    CHECK(choices[3] == "1/16");
    CHECK(choices.back() == "1 BAR");
    CHECK(pun::ui::midi_fx_ctl_choices(G, hold) == std::vector<std::string>{"OFF", "ON"});
    const auto spec = pun::ui::midi_fx_ctl_value_spec(G, time);
    CHECK(spec.min == 0.0f);
    CHECK(spec.max == 2000.0f);
    CHECK(spec.def == 80.0f);
    CHECK(spec.curve == pun::ui::Curve::linear); // as its modulation range (ADR 0210)

    // The readouts: ms, or the note value while synced.
    auto p = pun::engine::default_midi_fx_params(G);
    auto s = pun::ui::midi_fx_ctl_state(G, time, p);
    CHECK(s.value == Approx(80.0f));
    CHECK(s.text.empty()); // the knob's own "80 MS"
    CHECK(pun::ui::midi_fx_settings(G, p) == "80 MS");
    p.values[GlideMidiEffect::sync] = 3.0f;
    CHECK(pun::ui::midi_fx_ctl_state(G, time, p).text == "1/16");
    CHECK(pun::ui::midi_fx_ctl_state(G, sync, p).index == 3);
    CHECK(pun::ui::midi_fx_settings(G, p) == "1/16");
    p.values[GlideMidiEffect::hold] = 1.0f;
    CHECK(pun::ui::midi_fx_ctl_state(G, hold, p).active);
    CHECK(pun::ui::midi_fx_settings(G, p) == "1/16 \xc2\xb7 HOLD");

    // The writes.
    CHECK(pun::ui::midi_fx_set_value(G, time, 250.4f) == pun::ui::MidiFxWrites{{GlideMidiEffect::time, 250.0f}});
    CHECK(pun::ui::midi_fx_set_value(G, time, 5000.0f) == pun::ui::MidiFxWrites{{GlideMidiEffect::time, 2000.0f}});
    CHECK(pun::ui::midi_fx_set_choice(G, sync, 7) == pun::ui::MidiFxWrites{{GlideMidiEffect::sync, 7.0f}});
    CHECK(pun::ui::midi_fx_set_choice(G, hold, 1) == pun::ui::MidiFxWrites{{GlideMidiEffect::hold, 1.0f}});

    // The tile: the HOLD tag; mono, so one note comes out.
    MidiFxChainStatus c;
    c.slots[0] = slot(G);
    c.slots[0].params = p;
    std::array<pun::ui::MidiFxStepView, 4> steps{};
    auto f = pun::ui::midi_fx_flow(c, steps, {60, 64});
    CHECK(f.out[0] == std::vector<std::uint8_t>{64});
    auto look = pun::ui::midi_fx_tile_look(c.slots[0], steps[0], f.in[0], f.out[0], false, false,
                                           pun::ui::midi_fx_glide_hint(c, 0));
    CHECK(look.name == "GLIDE");
    CHECK(look.latch);
    CHECK(look.tag == "HOLD");
    CHECK(look.now == "C3 E3 > E3");

    // The hint: an ARP or CHORD after it (on) makes notes that don't glide.
    CHECK(pun::ui::midi_fx_glide_hint(c, 0).empty());
    c.slots[1] = slot(MidiFxType::offset); // OFFSET passes the glide on
    CHECK(pun::ui::midi_fx_glide_hint(c, 0).empty());
    c.slots[2] = slot(MidiFxType::chord, false); // off: no matter
    CHECK(pun::ui::midi_fx_glide_hint(c, 0).empty());
    c.slots[2].on = true;
    CHECK(pun::ui::midi_fx_glide_hint(c, 0) == "CHORD AFTER: NO GLIDE");
    c.slots[3] = slot(MidiFxType::arp);
    CHECK(pun::ui::midi_fx_glide_hint(c, 0) == "CHORD AFTER: NO GLIDE"); // the first one
    CHECK(pun::ui::midi_fx_glide_hint(c, 3).empty());                      // not a GLIDE
    c.slots[2].on = false;
    CHECK(pun::ui::midi_fx_glide_hint(c, 0) == "ARP AFTER: NO GLIDE");
    // Before GLIDE: no hint.
    MidiFxChainStatus before;
    before.slots[0] = slot(MidiFxType::arp);
    before.slots[1] = slot(G);
    CHECK(pun::ui::midi_fx_glide_hint(before, 1).empty());
    // On the tile's now line and in the detail's strip, in place of IN -> OUT.
    const auto hint = pun::ui::midi_fx_glide_hint(c, 0);
    look = pun::ui::midi_fx_tile_look(c.slots[0], steps[0], {60}, {60}, false, false, hint);
    CHECK(look.now == "ARP AFTER: NO GLIDE");
    auto lines = pun::ui::midi_fx_strip_lines(c.slots[0], steps[0], {60}, {60}, hint);
    REQUIRE(lines.size() == 2);
    CHECK(lines[0] == "MONO \xc2\xb7 SLIDE 1/16 \xc2\xb7 HOLD: A RELEASED NOTE SOUNDS ON");
    CHECK(lines[1].starts_with("ARP AFTER: NO GLIDE"));
    lines = pun::ui::midi_fx_strip_lines(slot(G), steps[0], {60}, {60});
    CHECK(lines[0] == "MONO \xc2\xb7 SLIDE 80 MS");
    CHECK(lines[1] == "IN C3  >  OUT C3");
    // Off or under BYPASS the tile says so, not the hint.
    c.slots[0].on = false;
    CHECK(pun::ui::midi_fx_tile_look(c.slots[0], steps[0], {}, {}, false, false, hint).now == "OFF");

    // Learn: names, Time a value action, and the words.
    MidiFxAction a;
    a.kind = MidiFxAction::Kind::control;
    a.slot = 0;
    a.key = "glide_time";
    CHECK(pun::ui::midi_fx_action_name(a) == "midifx_fx1_glide_time");
    CHECK(pun::ui::parse_midi_fx_action("midifx_fx1_glide_time") == a);
    CHECK(pun::ui::parse_midi_fx_action("midifx_t02_fx3_glide_hold")->key == "glide_hold");
    CHECK(pun::ui::is_midi_fx_value_action("midifx_fx1_glide_time"));
    CHECK_FALSE(pun::ui::is_midi_fx_value_action("midifx_fx1_glide_sync"));
    CHECK_FALSE(pun::ui::is_midi_fx_value_action("midifx_fx1_glide_hold"));
    const auto words = pun::ui::app_action_words("midifx_fx1_glide_time");
    CHECK(words.known);
    CHECK(words.text == "MIDI FX SLOT 1 GLIDE TIME");
    CHECK(pun::ui::app_action_words("midifx_t02_fx3_glide_hold").known);
    CHECK(pun::ui::app_action_words("midifx_fx2_glide_sync").known);
    // As a modulation target: "T01 MFX2 TIME", in ms.
    const auto address = pun::engine::midi_fx_address(0, 1, GlideMidiEffect::time);
    CHECK(pun::ui::mod_target_name(address, static_cast<std::uint8_t>(G)) == "T01 MFX2 TIME");
    CHECK(pun::ui::mod_target_value_text(address, static_cast<std::uint8_t>(G), 0.125f) == "250 MS");
}

TEST_CASE("midi fx row: OFFSET's SLIDE beside Offset, on the tile, learned and a modulation target",
          "[ui][midi_fx][offset-slide]")
{
    // ADR 0358 (issue #324).
    constexpr auto O = MidiFxType::offset;
    const auto controls = pun::ui::midi_fx_controls(O);
    REQUIRE(controls.size() == 6);
    const auto slide = ctl(O, "slide");
    CHECK(slide == ctl(O, "offset") + 1); // beside Offset
    CHECK(controls[slide].label == "Slide");
    CHECK(controls[slide].kind == pun::ui::FxCtlKind::tile);
    const auto spec = pun::ui::midi_fx_ctl_value_spec(O, slide);
    CHECK(spec.min == 0.0f);
    CHECK(spec.max == 2000.0f);
    CHECK(spec.def == 80.0f); // a double tap's
    CHECK(spec.unit == "MS");
    CHECK(spec.curve == pun::ui::Curve::linear); // as its modulation range

    // The readout and the writes.
    auto p = pun::engine::default_midi_fx_params(O);
    CHECK(pun::ui::midi_fx_ctl_state(O, slide, p).value == Approx(80.0f));
    CHECK(pun::ui::midi_fx_set_value(O, slide, 250.4f) == pun::ui::MidiFxWrites{{OffsetMidiEffect::slide, 250.0f}});
    CHECK(pun::ui::midi_fx_set_value(O, slide, 5000.0f) == pun::ui::MidiFxWrites{{OffsetMidiEffect::slide, 2000.0f}});
    CHECK(pun::ui::midi_fx_set_value(O, slide, -3.0f) == pun::ui::MidiFxWrites{{OffsetMidiEffect::slide, 0.0f}});

    // The tile's settings and the strip: the shift, then SLIDE.
    p.values[OffsetMidiEffect::offset] = 7.0f;
    CHECK(pun::ui::midi_fx_settings(O, p) == "+7 ST \xc2\xb7 80 MS");
    p.values[OffsetMidiEffect::slide] = 0.0f;
    CHECK(pun::ui::midi_fx_settings(O, p) == "+7 ST \xc2\xb7 0 MS");
    p.values[OffsetMidiEffect::slide] = 1250.0f;
    p.values[OffsetMidiEffect::mode] = 1.0f;
    CHECK(pun::ui::midi_fx_settings(O, p) == "+1 OCT \xc2\xb7 1250 MS");
    auto s = slot(O);
    s.params = p;
    std::array<pun::ui::MidiFxStepView, 4> steps{};
    CHECK(pun::ui::midi_fx_tile_look(s, steps[0], {60}, {72}, false, false).settings == "+1 OCT \xc2\xb7 1250 MS");
    const auto lines = pun::ui::midi_fx_strip_lines(s, steps[0], {60}, {72});
    REQUIRE(lines.size() == 2);
    CHECK(lines[0] == "SHIFT +1 OCT \xc2\xb7 SLIDE 1250 MS");
    CHECK(lines[1] == "IN C3  >  OUT C4");

    // Learn: the name round trip, a value action, the words.
    MidiFxAction a;
    a.kind = MidiFxAction::Kind::control;
    a.slot = 2;
    a.key = "slide";
    CHECK(pun::ui::midi_fx_action_name(a) == "midifx_fx3_slide");
    CHECK(pun::ui::parse_midi_fx_action("midifx_fx3_slide") == a);
    a.track = 4;
    CHECK(pun::ui::midi_fx_action_name(a) == "midifx_t05_fx3_slide");
    CHECK(pun::ui::parse_midi_fx_action("midifx_t05_fx3_slide") == a);
    CHECK(pun::ui::is_midi_fx_value_action("midifx_fx3_slide"));
    const auto words = pun::ui::app_action_words("midifx_fx3_slide");
    CHECK(words.known);
    CHECK(words.text == "MIDI FX SLOT 3 SLIDE");

    // As a modulation target: "T01 MFX3 SLIDE", in ms; Offset still in ST.
    const auto address = pun::engine::midi_fx_address(0, 2, OffsetMidiEffect::slide);
    CHECK(pun::ui::mod_target_name(address, static_cast<std::uint8_t>(O)) == "T01 MFX3 SLIDE");
    CHECK(pun::ui::mod_target_value_text(address, static_cast<std::uint8_t>(O), 0.125f) == "250 MS");
    const auto shift = pun::engine::midi_fx_address(0, 2, OffsetMidiEffect::offset);
    CHECK(pun::ui::mod_target_name(shift, static_cast<std::uint8_t>(O)) == "T01 MFX3 OFFSET");
    CHECK(pun::ui::mod_target_value_text(shift, static_cast<std::uint8_t>(O), 0.75f) == "+12 ST");
}

TEST_CASE("midi fx row: the arp's step events fold into the step strip", "[ui][midi_fx]")
{
    pun::ui::ViewState s;
    const auto step = [&](std::uint16_t i, std::uint16_t n, std::uint8_t pitch, bool playing) {
        pun::engine::MidiFxStepEvent e{};
        e.step = i;
        e.steps = n;
        e.track = 3;
        e.slot = 1;
        e.pitch = pitch;
        e.velocity = 100;
        e.playing = playing;
        return pun::ui::fold_event(s, pun::engine::Event::make_midi_fx_step(e, 0));
    };
    CHECK(step(0, 4, 60, true) == pun::ui::dirty_midi_fx);
    step(1, 4, 64, true);
    const auto& v = s.tracks[3].fx_steps[1];
    CHECK(v.playing);
    CHECK(v.step == 1);
    CHECK(v.pattern[0] == 61);
    CHECK(v.pattern[1] == 65);
    auto segs = pun::ui::step_segments(v);
    REQUIRE(segs.size() == 4);
    CHECK(segs[0].note == "C3");
    CHECK(segs[1].lit);
    CHECK(segs[2].note.empty());
    step(0, 6, 67, true); // a new pattern: the old steps go
    CHECK(v.pattern[1] == 0);
    CHECK(v.pattern[0] == 68);
    step(0, 0, 0, false); // stopped
    CHECK_FALSE(v.playing);
    CHECK(v.steps == 6);
    // A window of 16 around the step playing.
    pun::ui::MidiFxStepView long_pattern;
    long_pattern.steps = 40;
    long_pattern.step = 30;
    long_pattern.playing = true;
    segs = pun::ui::step_segments(long_pattern, 16);
    REQUIRE(segs.size() == 16);
    CHECK(segs.front().index == 22);
    CHECK(segs[8].lit);
}

TEST_CASE("midi fx row: chain edits through the view model reach the engine, packed", "[ui][midi_fx]")
{
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        return model.update(now);
    };
    frame();
    REQUIRE(model.midi_fx().track == 0);
    CHECK(pun::ui::midi_fx_count(model.midi_fx().chain) == 0);

    CHECK(model.add_midi_fx(0, MidiFxType::arp) == std::optional<std::size_t>{0});
    CHECK(model.add_midi_fx(0, MidiFxType::chord) == std::optional<std::size_t>{1});
    CHECK(model.add_midi_fx(0, MidiFxType::offset) == std::optional<std::size_t>{2});
    CHECK_FALSE(model.add_midi_fx(0, MidiFxType::none));
    // Shown at once (no update needed).
    CHECK(model.midi_fx().chain.slots[2].type == MidiFxType::offset);
    CHECK(model.midi_fx().chain.slots[2].on);

    // Remove packs: OFFSET moves into slot 1.
    CHECK(model.remove_midi_fx(0, 1));
    auto c = engine.track_midi_fx(0);
    CHECK(c.slots[0].type == MidiFxType::arp);
    CHECK(c.slots[1].type == MidiFxType::offset);
    CHECK(c.slots[2].type == MidiFxType::none);
    // Move only among the effects.
    CHECK_FALSE(model.move_midi_fx(0, 1, +1));
    CHECK(model.move_midi_fx(0, 1, -1));
    CHECK(engine.track_midi_fx(0).slots[0].type == MidiFxType::offset);
    // Duplicate (with its parameters), replace, ON / OFF, a parameter, BYPASS.
    CHECK(model.set_midi_fx_param(0, 0, OffsetMidiEffect::offset, 5.0f));
    CHECK(model.duplicate_midi_fx(0, 0));
    c = engine.track_midi_fx(0);
    CHECK(c.slots[1].type == MidiFxType::offset);
    CHECK(c.slots[1].params.values[OffsetMidiEffect::offset] == 5.0f);
    CHECK(c.slots[2].type == MidiFxType::arp);
    CHECK(model.replace_midi_fx(0, 1, MidiFxType::chord));
    CHECK_FALSE(model.replace_midi_fx(0, 3, MidiFxType::chord)); // an empty slot
    CHECK(engine.track_midi_fx(0).slots[1].type == MidiFxType::chord);
    CHECK(model.set_midi_fx_on(0, 2, false));
    CHECK_FALSE(engine.track_midi_fx(0).slots[2].on);
    CHECK(model.set_midi_fx_bypass(0, true));
    CHECK(engine.track_midi_fx(0).bypass);
    CHECK(model.midi_fx().chain.bypass);
    CHECK(model.add_midi_fx(0, MidiFxType::arp) == std::optional<std::size_t>{3});
    CHECK_FALSE(model.add_midi_fx(0, MidiFxType::arp)); // 4 of 4
    CHECK_FALSE(model.duplicate_midi_fx(0, 0));
    CHECK_FALSE(model.set_midi_fx_param(0, 0, 0, std::nanf("")));

    // A change made elsewhere (the utility window; a CHORD capture writing
    // back) shows at the next update.
    REQUIRE(engine.set_track_midi_fx_param(0, 1, ChorderMidiEffect::shape, 5.0f));
    CHECK((frame() & pun::ui::dirty_midi_fx) != 0);
    CHECK(model.midi_fx().chain.slots[1].params.values[ChorderMidiEffect::shape] == 5.0f);
    CHECK((frame() & pun::ui::dirty_midi_fx) == 0);
    // A hole made elsewhere is packed by the next add.
    REQUIRE(engine.remove_track_midi_fx(0, 0));
    CHECK(model.add_midi_fx(0, MidiFxType::offset) == std::optional<std::size_t>{3});
    c = engine.track_midi_fx(0);
    CHECK(c.slots[0].type == MidiFxType::chord);
    CHECK(c.slots[3].type == MidiFxType::offset);
    // Another track selected: its chain (empty).
    REQUIRE(model.select_track(1));
    frame();
    frame();
    CHECK(model.midi_fx().track == 1);
    CHECK(pun::ui::midi_fx_count(model.midi_fx().chain) == 0);
    CHECK(pun::ui::midi_fx_count(model.track_midi_fx(0)) == 4);
}

TEST_CASE("midi fx row: CHORD then ARP built through the view model arpeggiates the chord", "[ui][midi_fx]")
{
    // Issue #153: the chain as the row builds it (+ ADD, MOVE, ON / OFF,
    // BYPASS); one key in, the arp's step strip shows the chord's notes.
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    std::vector<float> left(512);
    std::vector<float> right(512);
    double now = 0.0;
    const auto render = [&](int blocks) {
        for (int b = 0; b < blocks; ++b) {
            float* outputs[] = {left.data(), right.data()};
            engine.render(outputs, 2, 512);
            now += 512.0 / 48.0;
            model.update(now);
        }
    };
    const auto strip = [&](std::size_t slot) {
        std::set<std::uint8_t> pitches;
        const auto& v = model.state().tracks[0].fx_steps[slot];
        for (std::size_t i = 0; i < v.steps && i < v.pattern.size(); ++i) {
            if (v.pattern[i] != 0) {
                pitches.insert(static_cast<std::uint8_t>(v.pattern[i] - 1));
            }
        }
        return std::make_pair(v.steps, pitches);
    };
    const std::set<std::uint8_t> chord{60, 64, 67};

    // ARP added first, CHORD after it, then the CHORD moved in front.
    REQUIRE(model.add_midi_fx(0, MidiFxType::arp) == std::optional<std::size_t>{0});
    REQUIRE(model.add_midi_fx(0, MidiFxType::chord) == std::optional<std::size_t>{1});
    REQUIRE(model.move_midi_fx(0, 1, -1));
    REQUIRE(engine.track_midi_fx(0).slots[0].type == MidiFxType::chord);
    render(2);
    REQUIRE(engine.push_command(pun::engine::Command::make_note_on(60, 0.8f, 0, 0)));
    render(100); // 1.07 s: 8 steps of 1/16 at 120 BPM
    CHECK(strip(1) == std::make_pair(std::uint16_t{3}, chord));

    // CHORD OFF: the key alone; ON again: the chord.
    REQUIRE(model.set_midi_fx_on(0, 0, false));
    render(100);
    CHECK(strip(1).first == 1);
    REQUIRE(model.set_midi_fx_on(0, 0, true));
    render(100);
    CHECK(strip(1) == std::make_pair(std::uint16_t{3}, chord));

    // BYPASS on and off with the key held.
    REQUIRE(model.set_midi_fx_bypass(0, true));
    render(4);
    REQUIRE(model.set_midi_fx_bypass(0, false));
    render(100);
    CHECK(strip(1) == std::make_pair(std::uint16_t{3}, chord));

    // A hole made elsewhere packed by + ADD: CHORD, ARP, OFFSET.
    REQUIRE(engine.push_command(pun::engine::Command::make_note_off(60, 0, 0)));
    render(4);
    REQUIRE(engine.remove_track_midi_fx(0, 0)); // ARP alone in slot 1
    REQUIRE(engine.set_track_midi_fx(0, 2, MidiFxType::chord)); // CHORD after it
    REQUIRE(model.add_midi_fx(0, MidiFxType::offset) == std::optional<std::size_t>{2});
    auto c = engine.track_midi_fx(0);
    REQUIRE(c.slots[0].type == MidiFxType::arp);
    REQUIRE(c.slots[1].type == MidiFxType::chord);
    REQUIRE(model.move_midi_fx(0, 1, -1)); // CHORD, ARP, OFFSET
    REQUIRE(engine.track_midi_fx(0).slots[1].type == MidiFxType::arp);
    render(2);
    REQUIRE(engine.push_command(pun::engine::Command::make_note_on(60, 0.8f, 0, 0)));
    render(100);
    CHECK(strip(1) == std::make_pair(std::uint16_t{3}, chord));
}
