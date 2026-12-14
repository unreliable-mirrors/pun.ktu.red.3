// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Modulation brackets on the target controls (issue #126, ADR 0064, 0147,
// 0163): the plain part. The tags, the cap and the marks; a control's
// brackets from a readout (its target only, bank order, inactive left out,
// dashed when not sounding, units into the control's spec); the geometry for
// tiles and horizontal sliders (stacking, ends, stubs, the value line, the
// tag, MAX / MIN); and, against an engine, every TRACK FX tile and channel
// knob mapping its readout's base onto the value it shows.

#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/ui/assign_mode.hpp>
#include <pun/ui/mod_brackets.hpp>
#include <pun/ui/track_fx.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

using Catch::Approx;

namespace {

namespace e = pun::engine;
namespace u = pun::ui;

u::ModBracket bracket(float lo, float hi, const char* tag, bool on = true, bool clip_lo = false, bool clip_hi = false)
{
    u::ModBracket b;
    b.span = {lo, hi, clip_lo, clip_hi};
    b.on = on;
    b.tag = tag;
    return b;
}

e::ModAssignmentReadout readout(std::size_t m, const e::ModAddress& t, float base, float lo, float hi, float value)
{
    e::ModAssignmentReadout r;
    r.target = t;
    r.resolved = t;
    r.modulator = static_cast<std::uint8_t>(m);
    r.active = true;
    r.base = base;
    r.lo = lo;
    r.hi = hi;
    r.value = value;
    return r;
}

u::ValueSpec unit_spec()
{
    return u::ValueSpec{0.0f, 1.0f, 0.0f, 2, u::Curve::linear, ""};
}

} // namespace

TEST_CASE("mod brackets: tags name the modulators, three drawn, marks from every bracket", "[ui][mod-brackets]")
{
    CHECK(u::mod_bracket_name(2) == "M3");
    CHECK(u::mod_bracket_name(15) == "M16");

    const auto none = u::make_mod_brackets({}, 0.5f);
    CHECK(none.empty());
    CHECK(none.tag.empty());

    auto one = u::make_mod_brackets({bracket(0.2f, 0.6f, "M3")}, 0.41f);
    CHECK(one.total == 1);
    CHECK(one.shown.size() == 1);
    CHECK(one.tag == "M3");
    CHECK(one.tag_short == "M3");
    REQUIRE(one.value);
    CHECK(*one.value == Approx(0.41f).margin(u::mod_brackets::quantum));
    CHECK_FALSE(one.max_mark);
    CHECK_FALSE(one.min_mark);

    const auto two = u::make_mod_brackets({bracket(0.2f, 0.6f, "M3"), bracket(0.3f, 1.0f, "M7", true, false, true)},
                                          std::nullopt);
    CHECK(two.tag == "M3 M7");
    CHECK(two.tag_short == "M3+1");
    CHECK(two.max_mark);
    CHECK_FALSE(two.value);

    // The same modulator twice (pinned and SEL on one target): named once.
    const auto twice = u::make_mod_brackets({bracket(0.2f, 0.6f, "M3"), bracket(0.1f, 0.5f, "M3")}, 0.5f);
    CHECK(twice.total == 2);
    CHECK(twice.tag == "M3");

    // Five: three drawn in bank order, the tag counts all; MIN from a hidden one.
    const auto five = u::make_mod_brackets({bracket(0.1f, 0.2f, "M1"), bracket(0.2f, 0.3f, "M2"),
                                            bracket(0.3f, 0.4f, "M9"), bracket(0.4f, 0.5f, "M11"),
                                            bracket(0.0f, 0.5f, "M12", false, true, false)},
                                           0.3f);
    CHECK(five.total == 5);
    REQUIRE(five.shown.size() == u::mod_brackets::max_shown);
    CHECK(five.shown[0].tag == "M1");
    CHECK(five.shown[2].tag == "M9");
    CHECK(five.tag == "M1+4");
    CHECK(five.tag_short == "M1+4");
    CHECK(five.min_mark);
    CHECK_FALSE(five.max_mark);

    // Rounded: a change below the quantum is no change (no repaint).
    const auto a = u::make_mod_brackets({bracket(0.2f, 0.6f, "M3")}, 0.5f);
    const auto b = u::make_mod_brackets({bracket(0.2f + 1.0e-5f, 0.6f, "M3")}, 0.5f + 1.0e-5f);
    const auto c = u::make_mod_brackets({bracket(0.2f, 0.6f, "M3")}, 0.52f);
    CHECK(a == b);
    CHECK_FALSE(a == c);
}

TEST_CASE("mod brackets: a control's brackets from the readout", "[ui][mod-brackets]")
{
    u::ViewModel::ModulatorsView view;
    const auto drive = e::track_fx_address(0, 1, e::DistortionEffect::drive);
    const auto tone = e::track_fx_address(0, 1, e::DistortionEffect::tone);
    view.sounding[0] = true;
    view.sounding[4] = false; // off: dashed
    view.sounding[6] = true;
    view.readouts.push_back(readout(6, drive, 0.5f, 0.3f, 0.7f, 0.62f));
    view.readouts.push_back(readout(0, tone, 0.2f, 0.0f, 0.4f, 0.1f)); // another target
    view.readouts.push_back(readout(4, drive, 0.5f, 0.5f, 1.0f, 0.62f));
    view.readouts.back().hi_clipped = true;
    auto inactive = readout(0, drive, 0.0f, 0.0f, 0.0f, 0.0f);
    inactive.active = false; // an empty slot, a Mix OFF: left out
    view.readouts.push_back(inactive);

    const auto b = u::mod_brackets_of(view, drive, unit_spec());
    REQUIRE(b.total == 2);
    CHECK(b.shown[0].tag == "M7"); // bank order
    CHECK(b.shown[0].on);
    CHECK(b.shown[0].span.lo == Approx(0.3f).margin(0.001));
    CHECK(b.shown[0].span.hi == Approx(0.7f).margin(0.001));
    CHECK(b.shown[1].tag == "M5");
    CHECK_FALSE(b.shown[1].on);
    CHECK(b.shown[1].span.clipped_hi);
    CHECK(b.max_mark);
    CHECK(b.tag == "M7 M5");
    REQUIRE(b.value);
    CHECK(*b.value == Approx(0.62f).margin(0.001));

    CHECK(u::mod_brackets_of(view, tone, unit_spec()).total == 1);
    CHECK(u::mod_brackets_of(view, e::track_fx_address(1, 1, e::DistortionEffect::drive), unit_spec()).empty());

    // Units into the control's own spec: a channel Level (dB, -60..+6, -inf at
    // 0) on its dB fader, a Pan (-1..1) on a -100..100 knob.
    const auto level = e::channel_address(0, e::ChannelParam::level);
    const u::ValueSpec fader{-60.0f, 6.0f, 0.0f, 1, u::Curve::linear, ""};
    CHECK(u::mod_normal_map(level, 0, fader) == u::ModNormalMap::units);
    const float at = u::mod_control_normal(level, 0, fader, u::ModNormalMap::units, 0.5f);
    CHECK(at == Approx(u::to_normal(fader, e::mod_display_value(level, 0, 0.5f))));
    CHECK(u::mod_control_normal(level, 0, fader, u::ModNormalMap::units, 0.0f) == 0.0f); // -inf
    CHECK(u::mod_target_normal(level, 0, fader, u::ModNormalMap::units, at) == Approx(0.5f).margin(0.001));
    const auto pan = e::channel_address(0, e::ChannelParam::pan);
    const u::ValueSpec pan_knob{-100.0f, 100.0f, 0.0f, 0, u::Curve::linear, "", true};
    const auto pan_map = u::mod_normal_map(pan, 0, pan_knob);
    CHECK(pan_map != u::ModNormalMap::same);
    CHECK(u::mod_control_normal(pan, 0, pan_knob, pan_map, 0.75f) == Approx(0.75f).margin(0.001));
    // A spec that agrees with neither: as it is.
    const u::ValueSpec odd{0.0f, 7.0f, 0.0f, 0, u::Curve::linear, ""};
    CHECK(u::mod_normal_map(level, 0, odd) == u::ModNormalMap::same);
    CHECK(u::mod_control_normal(level, 0, odd, u::ModNormalMap::same, 0.3f) == Approx(0.3f));
}

TEST_CASE("mod brackets: an old set's master level, on the fader's scale to +6 dB", "[ui][mod-brackets]")
{
    // Issue #359 (ADR 0381): its range is -60..0 dB, or up to the player's
    // level above 0; the fader shows -60..+6.
    const auto address = e::master_address(e::master_level_slot, 0);
    const u::ValueSpec fader{-60.0f, 6.0f, 0.0f, 1, u::Curve::linear, "dB"};
    e::ModulatorSettings macro = e::default_modulator_settings(e::ModType::macro);
    macro.values[static_cast<std::size_t>(e::MacroSetting::value)] = 1.0f;
    for (const float level : {0.0f, -12.0f, 4.5f}) {
        e::Engine engine;
        engine.prepare(48000.0, 64);
        REQUIRE(engine.set_master_level_db(level));
        e::SetModulators bank;
        bank.slots[0] = macro;
        bank.assignments = {e::ModAssignment{}};
        bank.assignments[0].target = address;
        bank.assignments[0].from = -0.5f;
        bank.assignments[0].to = 0.5f;
        bank.old_master_range = true;
        REQUIRE(engine.restore_modulator_bank(bank));
        std::vector<float> l(64), r(64);
        float* outputs[] = {l.data(), r.data()};
        for (int i = 0; i < 100; ++i) {
            engine.render(outputs, 2, 64);
        }
        const e::ModReadout& readout = engine.mod_readout();
        REQUIRE(readout.count == 1);
        u::ViewModel::ModulatorsView view;
        view.sounding[0] = true;
        view.readouts.assign(readout.list().begin(), readout.list().end());
        CHECK(view.readouts[0].kind == engine.mod_target_kind(address));
        const auto b = u::mod_brackets_of(view, address, fader);
        REQUIRE(b.shown.size() == 1);
        const float top = std::max(level, 0.0f);
        CHECK(b.shown[0].span.lo == Approx((level - 30.0f + 60.0f) / 66.0f).margin(0.002));
        CHECK(b.shown[0].span.hi == Approx((top + 60.0f) / 66.0f).margin(0.002));
        CHECK(b.max_mark);
        REQUIRE(b.value);
        CHECK(*b.value == Approx((top + 60.0f) / 66.0f).margin(0.002));
    }
}

TEST_CASE("mod brackets: geometry on a tile and a horizontal slider", "[ui][mod-brackets]")
{
    namespace mb = u::mod_brackets;
    const u::ModRectF tile{10.0f, 20.0f, 80.0f, 100.0f}; // right 90, bottom 120
    auto b = u::make_mod_brackets({bracket(0.2f, 0.6f, "M3"), bracket(0.5f, 1.0f, "M7", false, false, true),
                                   bracket(0.0f, 0.4f, "M9", true, true, false), bracket(0.1f, 0.2f, "M10")},
                                  0.45f);
    const auto g = u::layout_mod_brackets(tile, u::ModBracketAxis::vertical, b, 40.0f, 30.0f);
    REQUIRE(g.count == 3);
    // Stacked outward (leftward) from the right edge in bank order.
    CHECK(g.brackets[0].line.a.x == Approx(90.0f - mb::edge_vertical));
    CHECK(g.brackets[1].line.a.x == Approx(90.0f - mb::edge_vertical - mb::lane));
    CHECK(g.brackets[2].line.a.x == Approx(90.0f - mb::edge_vertical - 2.0f * mb::lane));
    // lo / hi along the value axis, bottom to top.
    CHECK(g.brackets[0].line.a.y == Approx(120.0f - 0.6f * 100.0f).margin(0.1)); // hi
    CHECK(g.brackets[0].line.b.y == Approx(120.0f - 0.2f * 100.0f).margin(0.1)); // lo
    CHECK_FALSE(g.brackets[0].dashed);
    CHECK_FALSE(g.brackets[0].hi_stub);
    CHECK(g.brackets[0].hi_end.a.x == Approx(g.brackets[0].line.a.x - mb::tick)); // a tick inward
    // M7: dashed, clipped at the top: a dotted stub at the edge.
    CHECK(g.brackets[1].dashed);
    CHECK(g.brackets[1].hi_stub);
    CHECK(g.brackets[1].hi_end.a.y == Approx(21.0f));
    CHECK(g.brackets[1].hi_end.a.x == Approx(g.brackets[1].line.a.x - mb::stub));
    // M9: clipped at the bottom.
    CHECK(g.brackets[2].lo_stub);
    CHECK(g.brackets[2].lo_end.a.y == Approx(119.0f));
    // The value line across the tile.
    REQUIRE(g.value);
    CHECK(g.value->a.y == Approx(120.0f - 0.45f * 100.0f).margin(0.1));
    CHECK(g.value->a.x == Approx(11.0f));
    CHECK(g.value->b.x == Approx(89.0f));
    // The tag bottom-left; MAX under the value row, MIN over the tag.
    CHECK(g.tag.x == Approx(11.0f));
    CHECK(g.tag.y == Approx(105.0f));
    CHECK(g.tag.w == Approx(46.0f));
    CHECK_FALSE(g.tag_short);
    REQUIRE(g.max_at);
    CHECK(g.max_at->y == Approx(42.0f));
    REQUIRE(g.min_at);
    CHECK(g.min_at->y < g.tag.y);

    // A narrow tile: the short tag.
    b = u::make_mod_brackets({bracket(0.2f, 0.6f, "M3"), bracket(0.2f, 0.6f, "M13")}, 0.4f);
    const auto narrow = u::layout_mod_brackets({0.0f, 0.0f, 44.0f, 60.0f}, u::ModBracketAxis::vertical, b, 38.0f, 22.0f);
    CHECK(narrow.tag_short);
    CHECK(narrow.tag.w == Approx(28.0f));
    CHECK_FALSE(narrow.max_at);
    CHECK_FALSE(narrow.min_at);
    CHECK(g.mark_words);
    // A 28 px fader: the triangles without the words.
    b = u::make_mod_brackets({bracket(0.5f, 1.0f, "M1", true, false, true)}, 0.5f);
    const auto fader = u::layout_mod_brackets({0.0f, 0.0f, 28.0f, 100.0f}, u::ModBracketAxis::vertical, b, 14.0f, 14.0f);
    CHECK(fader.max_at);
    CHECK_FALSE(fader.mark_words);

    // A horizontal bar: along the bottom edge, stacked upward, left to right.
    const u::ModRectF bar{0.0f, 18.0f, 200.0f, 24.0f}; // bottom 42
    b = u::make_mod_brackets({bracket(0.25f, 0.75f, "M1"), bracket(0.0f, 0.5f, "M2", true, true, false)}, 0.6f);
    const auto h = u::layout_mod_brackets(bar, u::ModBracketAxis::horizontal, b, 30.0f, 30.0f);
    REQUIRE(h.count == 2);
    CHECK(h.brackets[0].line.a.y == Approx(42.0f - mb::edge_horizontal));
    CHECK(h.brackets[1].line.a.y == Approx(42.0f - mb::edge_horizontal - mb::lane));
    CHECK(h.brackets[0].line.a.x == Approx(50.0f).margin(0.1));
    CHECK(h.brackets[0].line.b.x == Approx(150.0f).margin(0.1));
    CHECK(h.brackets[1].lo_stub);
    CHECK(h.brackets[1].lo_end.a.x == Approx(1.0f));
    REQUIRE(h.value);
    CHECK(h.value->a.x == Approx(120.0f).margin(0.1));
    CHECK(h.value->a.y == Approx(19.0f));
    CHECK(h.tag.y == Approx(19.0f));
    CHECK(h.tag.h == Approx(12.0f));
    REQUIRE(h.min_at);
    CHECK(h.min_at->x >= h.tag.x + h.tag.w);

    // Nothing to draw.
    CHECK(u::layout_mod_brackets(tile, u::ModBracketAxis::vertical, {}, 0.0f, 0.0f).count == 0);
    CHECK(u::layout_mod_brackets(tile, u::ModBracketAxis::vertical, {}, 0.0f, 0.0f).tag.empty());
}

TEST_CASE("mod brackets: TRACK FX tiles and channel knobs map the readout's base onto their own value",
          "[ui][mod-brackets]")
{
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    double now = 0.0;
    const auto render = [&] {
        std::vector<float> l(64);
        std::vector<float> r(64);
        float* out[] = {l.data(), r.data()};
        for (int i = 0; i < 8; ++i) {
            engine.render(nullptr, 0, out, 2, 64);
        }
        e::Event ev{};
        while (engine.pop_event(ev)) {
        }
        now += 20.0;
        (void)model.update(now);
    };
    REQUIRE(model.set_modulator(0, e::default_modulator_settings(e::ModType::macro)));
    const std::array<e::EffectType, 4> types{e::EffectType::tremolo, e::EffectType::distortion,
                                             e::EffectType::bitcrusher, e::EffectType::filter};
    for (std::size_t s = 0; s < types.size(); ++s) {
        REQUIRE(model.set_track_fx(0, s, types[s]));
    }
    REQUIRE(model.set_track_fx_mix(0, 1, 0.8f));
    render();

    struct Case {
        std::string action;
        e::ModAddress target;
        u::ValueSpec spec;
        float value;
    };
    std::vector<Case> cases;
    for (std::size_t s = 0; s < types.size(); ++s) {
        const auto slot = engine.track_fx(0).slots[s]; // track_fx returns a copy
        const auto ctls = u::track_fx_controls(types[s]);
        for (std::size_t c = 0; c < ctls.size(); ++c) {
            if (ctls[c].kind != u::TfxCtlKind::tile) {
                continue;
            }
            const auto action = "trackfx_fx" + std::to_string(s + 1) + "_" + std::string(ctls[c].key);
            const auto t = u::mod_target_of(model, action);
            if (!t) {
                continue;
            }
            cases.push_back({action, *t, u::track_fx_ctl_value_spec(slot, c), u::track_fx_ctl_state(slot, c).value});
        }
    }
    REQUIRE(cases.size() >= 10);
    // The channel's Level (0 dB) and Pan (centre), as the end knobs show them.
    cases.push_back({"trackfx_level", e::channel_address(0, e::ChannelParam::level),
                     u::end_ctl_value_spec(u::EndCtl::level), u::db_knob(engine.track_channel(0).level_db)});
    cases.push_back({"trackfx_pan", e::channel_address(0, e::ChannelParam::pan), u::end_ctl_value_spec(u::EndCtl::pan),
                     0.0f});
    for (const auto& c : cases) {
        e::ModAssignment a;
        a.modulator = 0;
        a.target = c.target;
        a.from = 0.0f;
        a.to = 0.1f;
        REQUIRE(model.assign_modulation(a));
    }
    render();
    render();

    const auto& view = model.modulators();
    REQUIRE_FALSE(view.readouts.empty());
    for (const auto& c : cases) {
        INFO(c.action);
        const e::ModAssignmentReadout* r = nullptr;
        for (const auto& x : view.readouts) {
            if (x.resolved == c.target && x.active) {
                r = &x;
            }
        }
        REQUIRE(r != nullptr);
        // Through the units, or as it is where both are the same 0..1 (Tone's
        // log Hz is the parameter's own 0..1).
        const auto map = u::mod_normal_map(c.target, r->kind, c.spec);
        CHECK(u::mod_control_normal(c.target, r->kind, c.spec, map, r->base) ==
              Approx(u::to_normal(c.spec, c.value)).margin(0.01));
        const auto b = u::mod_brackets_of(view, c.target, c.spec);
        REQUIRE(b.total == 1);
        CHECK(b.tag == "M1");
        CHECK(b.shown[0].span.lo <= b.shown[0].span.hi);
    }
}
