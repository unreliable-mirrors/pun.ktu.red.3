// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The macro knobs K1-K8 and the modulators' MIDI learn (issue #128; ADR 0064,
// 0165): the default mapping's K bindings, a mapping saved before getting
// them, the Nth MACRO in bank order, PICKUP and JUMP against an engine, and
// every modulator learn name (absolute, by modulator).

#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/ui/macro_knobs.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <vector>

using Catch::Approx;
using pun::engine::ModType;

namespace {

namespace e = pun::engine;
namespace u = pun::ui;

std::vector<e::AppAction> send(e::InputMapper& mapper, const std::string& control, float value)
{
    std::vector<e::Command> out;
    std::vector<e::AppAction> app;
    mapper.handle(e::ControlEvent::axis(control, value), out, &app);
    return app;
}

float macro(const u::ViewModel& model, std::size_t m)
{
    return model.modulators().settings[m].values[static_cast<std::size_t>(e::MacroSetting::value)];
}

} // namespace

TEST_CASE("macro knobs: the default mapping binds K1-K8 to CC 70-77 on any channel", "[ui][macro][mapping]")
{
    CHECK(e::macro_knob_action(1) == "mod_macro_k1");
    CHECK(e::macro_knob_action(8) == "mod_macro_k8");
    e::InputMapper mapper(e::default_mapping());
    for (int k = 1; k <= 8; ++k) {
        const auto app = send(mapper, "midi:ch5:cc:" + std::to_string(69 + k), 0.5f);
        REQUIRE(app.size() == 1); // not a free knob too (0156)
        CHECK(app[0].name == "mod_macro_k" + std::to_string(k));
        CHECK(app[0].continuous);
        CHECK(app[0].value == 0.5f);
        CHECK(app[0].channel == 5); // the CC rides along, for the free-knob fallback
        CHECK(app[0].cc == 69 + k);
        CHECK(u::parse_macro_knob_action(app[0].name) == static_cast<std::size_t>(k - 1));
    }
    // CC 69 is a pedal, 78 a free knob; the catch-all placeholder still goes.
    CHECK(send(mapper, "midi:ch1:cc:69", 0.5f).empty());
    const auto free = send(mapper, "midi:ch1:cc:78", 0.5f);
    REQUIRE(free.size() == 1);
    CHECK(free[0].name == e::free_knob_action);

    // A learned (exact) binding on one of them wins, on its channel only.
    auto m = e::default_mapping();
    m.bindings.insert(m.bindings.begin(), {"midi:ch1:cc:72", e::app_value_action("shape_cutoff")});
    mapper.set_mapping(m);
    const auto learned = send(mapper, "midi:ch1:cc:72", 0.25f);
    REQUIRE(learned.size() == 1);
    CHECK(learned[0].name == "shape_cutoff");
    CHECK(send(mapper, "midi:ch2:cc:72", 0.25f)[0].name == "mod_macro_k3");

    CHECK_FALSE(u::parse_macro_knob_action("mod_macro_k0"));
    CHECK_FALSE(u::parse_macro_knob_action("mod_macro_k9"));
    CHECK_FALSE(u::parse_macro_knob_action("mod_macro_k10"));
    CHECK_FALSE(u::parse_mod_action("mod_macro_k1")); // not a modulator's own action
    CHECK(u::macro_knob_label(0) == "K1");
}

TEST_CASE("macro knobs: a mapping saved before gets them once; a rebound one is left", "[ui][macro][mapping]")
{
    // The default without the K bindings (a mapping file from before #128).
    auto old = e::default_mapping();
    std::erase_if(old.bindings, [](const e::Binding& b) { return b.action.app.starts_with("mod_macro_k"); });
    old.bindings.insert(old.bindings.begin(), {"midi:ch1:cc:20", e::app_value_action("shape_cutoff")});
    REQUIRE(u::add_macro_knobs(old) == 8);
    CHECK(u::add_macro_knobs(old) == 0);
    // Before the catch-all, so they win; the mapper agrees.
    const auto at = [&](const std::string& control) {
        return std::find_if(old.bindings.begin(), old.bindings.end(),
                            [&](const e::Binding& b) { return b.control == control; }) -
               old.bindings.begin();
    };
    CHECK(at("midi:*:cc:77") < at("midi:*:cc:*"));
    e::InputMapper mapper(old);
    CHECK(send(mapper, "midi:ch3:cc:70", 0.5f)[0].name == "mod_macro_k1");
    CHECK(send(mapper, "midi:ch1:cc:20", 0.5f)[0].name == "shape_cutoff");

    // A K pattern bound to something else, or a K action on another control:
    // those knobs are left as they are.
    auto mine = e::default_mapping();
    std::erase_if(mine.bindings, [](const e::Binding& b) { return b.action.app.starts_with("mod_macro_k"); });
    mine.bindings.insert(mine.bindings.begin(), {"midi:*:cc:70", e::parameter_action(7)});
    mine.bindings.insert(mine.bindings.begin(), {"midi:ch2:cc:30", e::app_value_action("mod_macro_k2")});
    CHECK(u::add_macro_knobs(mine) == 6);
    CHECK(u::add_macro_knobs(mine) == 0);
    // An empty mapping: appended.
    e::Mapping empty;
    CHECK(u::add_macro_knobs(empty) == 8);
    CHECK(empty.bindings.size() == 8);
}

TEST_CASE("macro knobs: the Nth MACRO in bank order; PICKUP / JUMP per modulator", "[ui][macro]")
{
    u::ModBank bank{};
    CHECK_FALSE(u::macro_of_knob(bank, 0));
    bank[2] = e::default_modulator_settings(ModType::macro);
    bank[5] = e::default_modulator_settings(ModType::lfo);
    bank[9] = e::default_modulator_settings(ModType::macro);
    bank[9].on = false; // off still counts: ON / OFF doesn't move the others
    bank[14] = e::default_modulator_settings(ModType::macro);
    CHECK(u::macro_of_knob(bank, 0) == 2u);
    CHECK(u::macro_of_knob(bank, 1) == 9u);
    CHECK(u::macro_of_knob(bank, 2) == 14u);
    CHECK_FALSE(u::macro_of_knob(bank, 3)); // fewer MACROs: K4 is a free knob
    CHECK(u::knob_of_macro(bank, 2) == 0u);
    CHECK(u::knob_of_macro(bank, 14) == 2u);
    CHECK_FALSE(u::knob_of_macro(bank, 5)); // an LFO
    CHECK_FALSE(u::knob_of_macro(bank, 3)); // empty
    // Nine MACROs: the 9th has no knob.
    for (auto& s : bank) {
        s = e::default_modulator_settings(ModType::macro);
    }
    CHECK(u::knob_of_macro(bank, 7) == 7u);
    CHECK_FALSE(u::knob_of_macro(bank, 8));
    CHECK(u::macro_of_knob(bank, 7) == 7u);

    e::Mapping m;
    CHECK_FALSE(u::macro_jumps(m, 3));
    m = u::with_macro_jump(m, 3, true);
    m = u::with_macro_jump(m, 15, true);
    CHECK(m.macro_jump == ((1u << 3) | (1u << 15)));
    CHECK(u::macro_jumps(m, 3));
    CHECK_FALSE(u::macro_jumps(m, 2));
    m = u::with_macro_jump(m, 3, false);
    CHECK(m.macro_jump == (1u << 15));
    CHECK_FALSE(u::macro_jumps(m, 16)); // out of the bank
}

TEST_CASE("macro knobs: PICKUP waits for the value, JUMP moves at once; base value only", "[ui][macro]")
{
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    REQUIRE(model.set_modulator(0, e::default_modulator_settings(ModType::lfo)));
    REQUIRE(model.set_modulator(1, e::default_modulator_settings(ModType::macro)));
    REQUIRE(u::set_mod_ctl(model, 1, u::ModCtl::macro_value, 50.0f));
    REQUIRE(macro(model, 1) == Approx(0.5f));
    u::MacroPickup pickup;
    using T = u::MacroPickup::Turn;

    // K1 is on M2. Its first message, below: nothing moves, the marker shows.
    CHECK_FALSE(pickup.hint(model, 1));
    CHECK(pickup.turn(model, 0, 0.2f, false) == T::waiting);
    CHECK(macro(model, 1) == Approx(0.5f));
    REQUIRE(pickup.hint(model, 1));
    CHECK(*pickup.hint(model, 1) == Approx(0.2f));
    CHECK_FALSE(pickup.hint(model, 1, true)); // a JUMP macro shows none
    CHECK(pickup.turn(model, 0, 0.45f, false) == T::waiting);
    CHECK(*pickup.hint(model, 1) == Approx(0.45f));
    // Passing the value picks it up: it takes the knob's value from there.
    CHECK(pickup.turn(model, 0, 0.6f, false) == T::moved);
    CHECK(macro(model, 1) == Approx(0.6f));
    CHECK(pickup.picked(model, 0));
    CHECK_FALSE(pickup.hint(model, 1));
    CHECK(pickup.turn(model, 0, 0.3f, false) == T::moved); // a big jump of the knob: followed
    CHECK(macro(model, 1) == Approx(0.3f));

    // Modulation on the MACRO's Value doesn't count: the base is still the
    // knob's, so it goes on following.
    e::ModAssignment a;
    a.modulator = 0;
    a.target = e::modulator_setting_address(1, static_cast<std::size_t>(e::MacroSetting::value));
    a.to = 1.0f;
    REQUIRE(model.assign_modulation(a));
    CHECK(macro(model, 1) == Approx(0.3f));
    CHECK(pickup.picked(model, 0));
    CHECK(pickup.turn(model, 0, 0.35f, false) == T::moved);
    CHECK(macro(model, 1) == Approx(0.35f));

    // Changed on screen: dropped; the knob waits again until it passes.
    REQUIRE(u::set_mod_ctl(model, 1, u::ModCtl::macro_value, 80.0f));
    CHECK_FALSE(pickup.picked(model, 0));
    CHECK(*pickup.hint(model, 1) == Approx(0.35f));
    CHECK(pickup.turn(model, 0, 0.5f, false) == T::waiting);
    CHECK(macro(model, 1) == Approx(0.8f));
    // Reaching the value exactly (within half a CC step) picks it up too.
    CHECK(pickup.turn(model, 0, 0.8f + 0.3f / 127.0f, false) == T::moved);
    CHECK(pickup.turn(model, 0, 0.9f, false) == T::moved);
    CHECK(macro(model, 1) == Approx(0.9f));

    // JUMP: at once, from the first message.
    REQUIRE(u::set_mod_ctl(model, 1, u::ModCtl::macro_value, 10.0f));
    CHECK(pickup.turn(model, 0, 0.7f, true) == T::moved);
    CHECK(macro(model, 1) == Approx(0.7f));

    // A MACRO added before M2 takes K1: the knob waits on it (M1 is an LFO,
    // so M3 is used); M2 is K2 now.
    REQUIRE(model.clear_modulator(0));
    REQUIRE(model.set_modulator(0, e::default_modulator_settings(ModType::macro)));
    REQUIRE(u::set_mod_ctl(model, 0, u::ModCtl::macro_value, 20.0f));
    CHECK(pickup.turn(model, 0, 0.71f, false) == T::waiting); // M1 at 20%, not passed
    CHECK(macro(model, 0) == Approx(0.2f));
    CHECK(macro(model, 1) == Approx(0.7f));
    CHECK(*pickup.hint(model, 0) == Approx(0.71f));
    CHECK_FALSE(pickup.hint(model, 1)); // K2 hasn't been heard
    CHECK(pickup.turn(model, 0, 0.1f, false) == T::moved); // passed 20%
    CHECK(macro(model, 0) == Approx(0.1f));

    // No MACRO for K3: none (the frame's free knob takes it).
    CHECK(pickup.turn(model, 2, 0.5f, false) == T::none);
    CHECK(pickup.turn(model, 8, 0.5f, false) == T::none);
}

TEST_CASE("macro knobs: every modulator control is learnable by modulator, not by selection", "[ui][macro][modulators]")
{
    using K = u::ModAction::Kind;
    for (std::size_t m = 0; m < 16; ++m) {
        // The tile: ON, select, ASN (presses); MACRO's Knob choice (a press).
        for (const auto kind : {K::on, K::select, K::asn, K::pickup}) {
            const u::ModAction a{kind, m};
            const auto name = u::mod_action_name(a);
            CHECK(name.starts_with("mod_m"));
            CHECK(u::parse_mod_action(name) == a);
            CHECK_FALSE(u::is_mod_value_action(name));
        }
        // Every editor control: knobs are value actions, choices presses.
        for (std::size_t c = 0; c < u::mod_ctl_count; ++c) {
            const u::ModAction a{K::ctl, m, static_cast<u::ModCtl>(c)};
            const auto name = u::mod_action_name(a);
            CHECK(u::parse_mod_action(name) == a);
            CHECK(u::is_mod_value_action(name) == !u::mod_ctl_is_choice(a.ctl));
        }
        // STEP's steps.
        for (std::size_t i = 0; i < 16; ++i) {
            const u::ModAction a{K::step, m, u::ModCtl::count, i};
            CHECK(u::parse_mod_action(u::mod_action_name(a)) == a);
            CHECK(u::is_mod_value_action(u::mod_action_name(a)));
        }
    }
    CHECK(u::mod_action_name({K::pickup, 2}) == "mod_m03_macro_pickup");
    CHECK(u::mod_action_name({K::asn, 15}) == "mod_m16_asn");
    CHECK(u::mod_action_name({K::ctl, 10, u::ModCtl::macro_value}) == "mod_m11_macro_value");
    // The bank-wide ones: PAGE, the TARGETS toggle (presses), and the target
    // list's FROM / TO, by row of the selected modulator (0161, 0188).
    CHECK(u::mod_action_name({K::page, 0}) == "mod_page");
    CHECK_FALSE(u::is_mod_value_action("mod_page"));
    CHECK_FALSE(u::is_mod_value_action("mod_targets"));
    CHECK(u::is_mod_value_action("mod_sel_target_01_from"));
    CHECK(u::is_mod_value_action("mod_sel_target_01_to"));
    CHECK_FALSE(u::parse_mod_action("mod_m17_on"));
    CHECK_FALSE(u::parse_mod_action("mod_m03_macro_pick"));

    // A learned press on Knob toggles nothing in the engine (the mapping's).
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    u::ModulatorsUi ui;
    REQUIRE(model.set_modulator(2, e::default_modulator_settings(ModType::macro)));
    CHECK_FALSE(u::perform_mod_action(model, ui, {K::pickup, 2}));
}
