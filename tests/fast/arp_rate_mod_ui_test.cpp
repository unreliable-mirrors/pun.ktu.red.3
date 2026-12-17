// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Rate MOD and Velocity on the ARP's tile (issue #306, ADR 0348), without a
// window: the mode and back with Division, Feel, Gate and Swing kept; the
// source picked by the tile, a learned CC and press, and the panel knobs;
// what MOD doesn't use dimmed, no target, without brackets, its rows in the
// target list inactive; the texts with the source OFF or empty; Velocity's
// range, reset, mapping and target; the layout at 1280 / 1920.

#include "AssignMode.h"
#include "Controls.h"
#include "MidiFxRow.h"
#include "ModBrackets.h"

#include <pun/engine/engine.hpp>
#include <pun/ui/assign_mode.hpp>
#include <pun/ui/midi_fx_row.hpp>
#include <pun/ui/mod_targets.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using Catch::Approx;
using pun::engine::MidiFxType;
using pun::engine::ModType;
using A = pun::engine::ArpMidiEffect;

namespace {

namespace e = pun::engine;
namespace u = pun::ui;

std::size_t ctl(std::string_view key)
{
    return *u::midi_fx_control_index(MidiFxType::arp, key);
}

// M1 a MACRO, M2 an LFO that is OFF, M9 a STEP, the rest empty; an ARP in
// slot 1 of track 1, its detail open.
struct Rig {
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    std::optional<u::ViewModel> model;
    juce::Component root;
    std::optional<pun::app::MidiFxRowComponent> row;
    std::optional<pun::app::ModBracketsDriver> driver;
    std::optional<pun::app::AssignOverlay> overlay;
    double now = 0.0;

    explicit Rig(int width = 960)
    {
        engine.prepare(48000.0, 512);
        model.emplace(engine, [this](const e::Command& c) { return engine.push_command(c); });
        REQUIRE(model->set_modulator(0, e::default_modulator_settings(ModType::macro)));
        auto lfo = e::default_modulator_settings(ModType::lfo);
        lfo.on = false;
        REQUIRE(model->set_modulator(1, lfo));
        REQUIRE(model->set_modulator(8, e::default_modulator_settings(ModType::step)));
        REQUIRE(model->add_midi_fx(0, MidiFxType::arp).has_value());
        root.setBounds(0, 0, width, 72 + 160);
        row.emplace(*model);
        row->setBounds(0, 0, width, 72);
        row->detail().setBounds(0, 72, width, 160);
        root.addAndMakeVisible(*row);
        root.addAndMakeVisible(row->detail());
        driver.emplace(*model, root);
        overlay.emplace(*model, root);
        frame();
        e::AppAction press;
        row->perform({u::MidiFxAction::Kind::open, 0, {}, {}}, press);
        frame();
        REQUIRE(row->detail().type() == MidiFxType::arp);
    }
    void frame()
    {
        now += 40.0;
        row->tick(model->update(now), now);
        driver->tick(now, true);
        overlay->tick();
    }
    void play()
    {
        std::vector<float> l(512);
        std::vector<float> r(512);
        float* out[] = {l.data(), r.data()};
        for (int i = 0; i < 8; ++i) {
            engine.render(nullptr, 0, out, 2, 512);
        }
        frame();
    }
    float value(std::size_t param) { return engine.track_midi_fx(0).slots[0].params.values[param]; }
    pun::app::Control& control(std::string_view key) { return *row->detail().control(ctl(key)); }
    pun::app::TileKnob& knob(std::string_view key) { return static_cast<pun::app::TileKnob&>(control(key)); }
    pun::app::ChoiceTile& choice(std::string_view key) { return static_cast<pun::app::ChoiceTile&>(control(key)); }
    void mode(int m)
    {
        choice("ratemode").on_change(m);
        frame();
    }
    u::MidiFxAction action(std::string_view key)
    {
        return {u::MidiFxAction::Kind::control, 0, std::string(key), {}};
    }
    void press(std::string_view key)
    {
        e::AppAction app;
        row->perform(action(key), app);
        frame();
    }
    void cc(std::string_view key, float v)
    {
        e::AppAction app;
        app.continuous = true;
        app.value = v;
        row->perform(action(key), app);
        frame();
    }
};

} // namespace

TEST_CASE("arp rate mod ui: the texts name the source, and say when the ARP rests", "[ui][rate_mod][midi_fx]")
{
    std::vector<e::ModulatorSettings> bank(e::modulator_count);
    bank[8] = e::default_modulator_settings(ModType::step);
    bank[2] = e::default_modulator_settings(ModType::lfo);
    bank[2].on = false;
    auto s = u::midi_fx_defaults(MidiFxType::arp);
    CHECK(s.params.values[A::velocity] == 1.0f);
    CHECK_FALSE(u::midi_fx_rate_mod(s.type, s.params));
    CHECK(u::midi_fx_settings(s.type, s.params, bank) == "UP \xc2\xb7 1/16 \xc2\xb7 1 OCT");
    s.params.values[A::rate_mode] = 1.0f;
    s.params.values[A::source] = 8.0f;
    CHECK(u::midi_fx_rate_mod(s.type, s.params));
    CHECK(u::midi_fx_settings(s.type, s.params, bank) == "UP \xc2\xb7 M9 STEP \xc2\xb7 1 OCT");
    u::MidiFxStepView steps;
    CHECK(u::midi_fx_strip_lines(s, steps, {60}, {}, {}, bank).front() == "WAITING FOR M9 STEP TO REACH 50%");
    steps.playing = true;
    steps.steps = 3;
    steps.pitch = 60;
    CHECK(u::midi_fx_tile_look(s, steps, {60}, {60}, false, false, {}, bank).now == "STEP 1/3 C3");
    // OFF or empty: resting, whatever step was the last.
    s.params.values[A::source] = 2.0f;
    CHECK(u::midi_fx_resting(s, bank));
    const auto look = u::midi_fx_tile_look(s, steps, {60}, {60}, false, false, {}, bank);
    CHECK(look.settings == "UP \xc2\xb7 M3 OFF \xc2\xb7 1 OCT");
    CHECK(look.now == "RESTING");
    CHECK(look.steps == 0);
    CHECK(u::midi_fx_strip_lines(s, steps, {60}, {}, {}, bank).front() == "M3 IS OFF: THE ARP RESTS");
    s.params.values[A::source] = 15.0f;
    CHECK(u::midi_fx_strip_lines(s, steps, {60}, {}, {}, bank).front() == "M16 IS EMPTY: THE ARP RESTS");
    CHECK_FALSE(u::midi_fx_resting(s, {})); // the bank not known
    s.params.values[A::rate_mode] = 0.0f;
    CHECK_FALSE(u::midi_fx_resting(s, bank));
}

TEST_CASE("arp rate mod ui: the mode and back keeps the values; the Rate tile picks the source", "[ui][rate_mod][midi_fx]")
{
    Rig r;
    CHECK(u::midi_fx_ctl_choices(MidiFxType::arp, ctl("ratemode")) == std::vector<std::string>{"SYNC", "MOD"});
    r.knob("rate").on_change(3.0f);
    r.choice("feel").on_change(1);
    r.knob("gate").on_change(75.0f);
    r.knob("swing").on_change(60.0f);
    r.frame();
    CHECK(r.knob("rate").isVisible());
    CHECK_FALSE(r.knob("source").isVisible());
    r.press("ratemode"); // a learned press
    CHECK(r.value(A::rate_mode) == 1.0f);
    CHECK(r.choice("ratemode").index() == 1);
    CHECK_FALSE(r.knob("rate").isVisible());
    CHECK(r.knob("source").isVisible());
    CHECK(r.knob("source").source());
    CHECK(r.knob("source").shown_text() == "M1 MACRO");
    for (const auto* key : {"feel", "gate", "swing"}) {
        INFO(key);
        CHECK(r.control(key).dim());
    }
    for (const auto* key : {"mode", "source", "octaves", "latch", "velocity", "ratemode"}) {
        INFO(key);
        CHECK_FALSE(r.control(key).dim());
    }
    r.knob("source").on_change(8.2f);
    r.frame();
    CHECK(r.value(A::source) == 8.0f);
    CHECK(r.knob("source").shown_text() == "M9 STEP");
    CHECK(r.row->tile_look(0).settings == "UP \xc2\xb7 M9 STEP \xc2\xb7 1 OCT");
    // The type and ON of the source, as they change.
    REQUIRE(r.model->set_modulator_on(8, false));
    r.frame();
    CHECK(r.knob("source").shown_text() == "M9 OFF");
    CHECK(r.row->tile_look(0).now == "RESTING");
    REQUIRE(r.model->clear_modulator(8));
    r.frame();
    CHECK(r.knob("source").shown_text() == "M9 EMPTY");

    r.mode(0);
    CHECK(r.knob("rate").isVisible());
    CHECK_FALSE(r.knob("source").isVisible());
    CHECK_FALSE(r.control("gate").dim());
    CHECK(r.value(A::division) == 3.0f);
    CHECK(r.value(A::feel) == 1.0f);
    CHECK(r.value(A::gate) == Approx(0.75f));
    CHECK(r.value(A::swing) == Approx(0.6f));
    CHECK(r.value(A::source) == 8.0f);
}

TEST_CASE("arp rate mod ui: a learned CC, a learned press and the panel knobs", "[ui][rate_mod][midi_fx]")
{
    Rig r;
    CHECK(u::is_midi_fx_value_action("midifx_fx1_source"));
    CHECK(u::is_midi_fx_value_action("midifx_t03_fx1_velocity"));
    CHECK(u::is_midi_fx_value_action("midifx_fx1_rate")); // issue #437: a slider
    CHECK_FALSE(u::is_midi_fx_value_action("midifx_fx1_ratemode"));
    const auto has = [&](std::string_view name) {
        const auto panels = r.row->knob_panels();
        REQUIRE(panels.size() == 1);
        const auto& names = panels[0].controls;
        return std::find(names.begin(), names.end(), name) - names.begin();
    };
    CHECK(has("midifx_fx1_rate") == 2); // after the ON and Mode
    CHECK(has("midifx_fx1_source") == 10);
    r.press("rate"); // SYNC: the next division
    CHECK(r.value(A::division) == 3.0f);
    r.row->set_choice(r.action("ratemode"), 1);
    r.frame();
    CHECK(r.row->choice_index(r.action("ratemode")) == 1);
    CHECK(has("midifx_fx1_source") == 2); // the same knob
    CHECK(has("midifx_fx1_rate") == 10);
    r.cc("source", 1.0f);
    CHECK(r.value(A::source) == 15.0f);
    CHECK(r.row->knob_normal(r.action("source")) == Approx(1.0f));
    r.press("rate"); // MOD: the next modulator, round to M1
    CHECK(r.value(A::source) == 0.0f);
    r.press("rate");
    CHECK(r.value(A::source) == 1.0f);
    CHECK(r.value(A::division) == 3.0f);
    CHECK(r.knob("source").shown_text() == "M2 OFF");
}

TEST_CASE("arp rate mod ui: Velocity's range, reset, mapping and target", "[ui][rate_mod][midi_fx]")
{
    Rig r;
    auto& velocity = r.knob("velocity");
    CHECK(velocity.value() == 100.0f);
    CHECK(velocity.spec().min == 0.0f);
    CHECK(velocity.spec().max == 100.0f);
    CHECK(velocity.spec().def == 100.0f); // a double tap
    CHECK(velocity.shown_text() == "100%");
    velocity.on_change(40.0f);
    CHECK(r.value(A::velocity) == Approx(0.4f));
    r.cc("velocity", 0.0f);
    CHECK(r.value(A::velocity) == 0.0f);
    CHECK(velocity.value() == 0.0f);
    r.cc("velocity", 1.0f);
    CHECK(r.value(A::velocity) == 1.0f);
    const auto target = e::midi_fx_address(0, 0, A::velocity);
    for (const int m : {0, 1}) { // SYNC and MOD
        r.mode(m);
        CHECK(u::mod_target_of(*r.model, "midifx_fx1_velocity") == target);
        CHECK_FALSE(u::mod_target_of(*r.model, "midifx_fx1_source"));
    }
    CHECK(u::mod_target_name(target, static_cast<std::uint8_t>(MidiFxType::arp), false).find("VELOCITY") !=
          std::string::npos);
}

TEST_CASE("arp rate mod ui: on MOD Gate and Swing are no targets, show no brackets, and their rows say so",
          "[ui][rate_mod][midi_fx]")
{
    Rig r;
    const auto offered = [&](std::string_view name) {
        const auto& items = r.overlay->items();
        return std::any_of(items.begin(), items.end(), [&](const auto& i) { return i.action == name; });
    };
    for (const std::size_t p : {A::gate, A::swing, A::velocity}) {
        e::ModAssignment a;
        a.target = e::midi_fx_address(0, 0, p);
        a.from = 0.0f;
        a.to = -0.2f;
        REQUIRE(r.model->assign_modulation(a));
    }
    r.play();
    r.overlay->latch(0);
    r.frame();
    for (const auto* key : {"gate", "swing", "velocity"}) {
        INFO(key);
        CHECK_FALSE(r.knob(key).mod_brackets().empty());
        CHECK(offered("midifx_fx1_" + std::string(key)));
    }
    for (const auto& line : u::mod_target_rows(*r.model, 0)) {
        CHECK(line.reason.empty());
    }
    r.mode(1);
    r.play();
    CHECK(r.knob("gate").mod_brackets().empty());
    CHECK(r.knob("swing").mod_brackets().empty());
    CHECK_FALSE(r.knob("velocity").mod_brackets().empty());
    CHECK_FALSE(offered("midifx_fx1_gate"));
    CHECK_FALSE(offered("midifx_fx1_swing"));
    CHECK_FALSE(offered("midifx_fx1_source"));
    CHECK(offered("midifx_fx1_velocity"));
    const auto rows = u::mod_target_rows(*r.model, 0);
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].reason == "RATE IS MOD");
    CHECK(rows[1].reason == "RATE IS MOD");
    CHECK(rows[2].reason.empty());
    r.overlay->end();
}

TEST_CASE("arp rate mod ui: at 1280 and 1920 MOD moves nothing and no target is under 44 px", "[ui][rate_mod][midi_fx]")
{
    for (const int width : {960, 1440}) {
        INFO(width);
        Rig r(width);
        const auto n = u::midi_fx_controls(MidiFxType::arp).size();
        std::vector<juce::Rectangle<int>> before;
        for (std::size_t k = 0; k < n; ++k) {
            before.push_back(r.row->detail().control(k)->getBounds());
        }
        r.mode(1);
        CHECK(r.control("source").getBounds() == before[ctl("rate")]);
        for (std::size_t k = 0; k < n; ++k) {
            const auto* c = r.row->detail().control(k);
            if (!c->isVisible()) {
                CHECK(k == ctl("rate"));
                continue;
            }
            if (k != ctl("source")) {
                CHECK(c->getBounds() == before[k]);
            }
            CHECK(c->getWidth() >= u::midi_fx_controls(MidiFxType::arp)[k].width); // not squeezed
            CHECK(c->getWidth() >= 44);
            CHECK(c->getHeight() - u::midi_fx_detail::label_h >= 44);
            CHECK(c->getRight() <= width);
        }
    }
}

TEST_CASE("arp rate slider ui: Rate is a stepped slider, 1 BAR to 1/32, a target and a CC; on MOD the source",
          "[ui][rate_mod][midi_fx][arp-rate]")
{
    // Issue #437 (ADR 0459).
    Rig r;
    const auto rate = ctl("rate");
    REQUIRE(u::midi_fx_controls(MidiFxType::arp)[rate].kind == u::FxCtlKind::tile);
    CHECK(u::midi_fx_ctl_choices(MidiFxType::arp, rate).empty());
    const auto spec = u::midi_fx_ctl_value_spec(MidiFxType::arp, rate);
    CHECK(spec.min == -2.0f); // 1 BAR on the left
    CHECK(spec.max == 3.0f);  // 1/32 on the right
    CHECK(spec.def == 2.0f);  // 1/16
    CHECK(spec.decimals == 0);
    CHECK_FALSE(spec.reversed);
    // Square or wide, never narrower than tall.
    const auto& knob = r.knob("rate");
    CHECK(knob.getWidth() >= knob.getHeight() - u::midi_fx_detail::label_h);
    CHECK(knob.shown_text() == "1/16");
    CHECK_FALSE(knob.source());

    // The slider's steps, slow to fast, by name; FEEL on every one.
    const std::vector<std::string> names{"1 BAR", "1/2", "1/4", "1/8", "1/16", "1/32"};
    for (int d = -2; d <= 3; ++d) {
        CAPTURE(d);
        r.knob("rate").on_change(static_cast<float>(d) + 0.3f); // a drag between steps: the nearest
        r.frame();
        CHECK(r.value(A::division) == static_cast<float>(d));
        CHECK(r.knob("rate").shown_text().toStdString() == names[static_cast<std::size_t>(d + 2)]);
    }
    r.choice("feel").on_change(1);
    r.knob("rate").on_change(-2.0f);
    r.frame();
    CHECK(r.knob("rate").shown_text() == "1 BAR T");
    CHECK(r.row->tile_look(0).settings == "UP \xc2\xb7 1 BAR T \xc2\xb7 1 OCT");
    r.choice("feel").on_change(0);
    r.frame();

    // A learned CC: from 1 BAR at 0 to 1/32 at 1; the knob reads where it is.
    r.cc("rate", 0.0f);
    CHECK(r.value(A::division) == -2.0f);
    CHECK(r.row->knob_normal(r.action("rate")) == Approx(0.0f));
    r.cc("rate", 0.4f);
    CHECK(r.value(A::division) == 0.0f); // 1/4
    r.cc("rate", 1.0f);
    CHECK(r.value(A::division) == 3.0f);
    CHECK(r.row->knob_normal(r.action("rate")) == Approx(1.0f));
    // A learned press: the next step, round to 1 BAR.
    r.press("rate");
    CHECK(r.value(A::division) == -2.0f);
    r.press("rate");
    CHECK(r.value(A::division) == -1.0f);

    // A modulation target, named RATE, read by name.
    const auto target = u::mod_target_of(*r.model, "midifx_fx1_rate");
    REQUIRE(target.has_value());
    CHECK(*target == e::midi_fx_address(0, 0, A::division));
    CHECK(u::mod_target_value_text(*target, static_cast<std::uint8_t>(MidiFxType::arp), 0.0f) == "1 BAR");
    CHECK(u::mod_target_value_text(*target, static_cast<std::uint8_t>(MidiFxType::arp), 1.0f) == "1/32");

    // On MOD the same place picks the modulator: a CC on "rate" sets the source.
    r.mode(1);
    CHECK_FALSE(r.knob("rate").isVisible());
    r.cc("rate", 1.0f);
    CHECK(r.value(A::source) == 15.0f);
    CHECK(r.value(A::division) == -1.0f); // kept
    CHECK(r.row->knob_normal(r.action("rate")) == Approx(1.0f));
    r.cc("rate", 0.0f);
    CHECK(r.value(A::source) == 0.0f);
    r.mode(0);
    CHECK(r.knob("rate").shown_text() == "1/2");
}
