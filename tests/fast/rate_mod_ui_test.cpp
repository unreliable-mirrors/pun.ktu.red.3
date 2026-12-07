// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Rate MOD on the TREMOLO and AUTOPAN tiles (issue #305, ADR 0348), without
// a window: the modes stepped and back with the SYNC and FREE values kept;
// the source picked by the tile, a learned CC and a panel knob, and its
// readouts (type, OFF, EMPTY); what MOD doesn't use dimmed; the pictures
// following the source; no target and no brackets for the Rate and the
// Phase, their rows in the target list inactive; the layout at 1280 / 1920.
// Rate Mode at 220 (issue #307): tapped, learned, its place.

#include "AssignMode.h"
#include "Controls.h"
#include "ModBrackets.h"
#include "TrackFx.h"

#include <pun/engine/engine.hpp>
#include <pun/ui/assign_mode.hpp>
#include <pun/ui/mod_targets.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/rate_source.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/track_fx.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

using Catch::Approx;
using pun::engine::EffectType;
using pun::engine::ModType;
using T = pun::engine::TremoloEffect;

namespace {

namespace e = pun::engine;
namespace u = pun::ui;

std::size_t ctl(EffectType type, std::string_view key)
{
    return *u::track_fx_control_index(type, key);
}

// M1 a MACRO without smoothing, M2 an LFO that is OFF, M3 empty, M9 a STEP;
// a TREMOLO in slot 1 and an AUTOPAN in slot 2 of track 1.
struct Rig {
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    std::optional<u::ViewModel> model;
    juce::Component root;
    std::optional<pun::app::TrackFxComponent> tab;
    std::optional<pun::app::ModBracketsDriver> driver;
    std::optional<pun::app::AssignOverlay> overlay;
    double now = 0.0;

    explicit Rig(int width = 1096, u::BottomHeight height = u::BottomHeight::grown)
    {
        engine.prepare(48000.0, 512);
        model.emplace(engine, [this](const e::Command& c) { return engine.push_command(c); });
        auto macro = e::default_modulator_settings(ModType::macro);
        macro.values[static_cast<std::size_t>(e::MacroSetting::smoothing_ms)] = 0.0f;
        macro.values[static_cast<std::size_t>(e::MacroSetting::value)] = 1.0f;
        REQUIRE(model->set_modulator(0, macro));
        auto lfo = e::default_modulator_settings(ModType::lfo);
        lfo.on = false;
        REQUIRE(model->set_modulator(1, lfo));
        REQUIRE(model->set_modulator(8, e::default_modulator_settings(ModType::step)));
        REQUIRE(model->set_track_fx(0, 0, EffectType::tremolo));
        REQUIRE(model->set_track_fx(0, 1, EffectType::autopan));
        const int h = static_cast<int>(height);
        root.setBounds(0, 0, width, h);
        tab.emplace(*model);
        tab->setBounds(0, 0, width, h);
        tab->set_height(height);
        root.addAndMakeVisible(*tab);
        driver.emplace(*model, root);
        overlay.emplace(*model, root);
        frame();
    }
    void frame()
    {
        now += 40.0;
        tab->tick(model->update(now), now);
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
    e::FxSlotStatus slot(std::size_t i) { return engine.track_fx(0).slots[i]; }
    EffectType type(std::size_t i) { return i == 0 ? EffectType::tremolo : EffectType::autopan; }
    pun::app::TileKnob& knob(std::size_t i, std::string_view key)
    {
        return static_cast<pun::app::TileKnob&>(*tab->slot_control(i, ctl(type(i), key)));
    }
    pun::app::ChoiceTile& choice(std::size_t i, std::string_view key)
    {
        return static_cast<pun::app::ChoiceTile&>(*tab->slot_control(i, ctl(type(i), key)));
    }
    void mode(std::size_t i, int m)
    {
        choice(i, "ratemode").on_change(m);
        frame();
    }
    u::TrackFxAction action(std::size_t i, std::string_view key)
    {
        u::TrackFxAction a{u::TrackFxAction::Kind::fx_control};
        a.slot = i;
        a.key = std::string(key);
        return a;
    }
    void press(std::size_t i, std::string_view key)
    {
        e::AppAction app;
        tab->perform(action(i, key), app);
        frame();
    }
    void cc(std::size_t i, std::string_view key, float value)
    {
        e::AppAction app;
        app.continuous = true;
        app.value = value;
        tab->perform(action(i, key), app);
        frame();
    }
};

} // namespace

TEST_CASE("rate mod ui: the source's range and readouts", "[ui][rate_mod]")
{
    std::vector<e::ModulatorSettings> bank(e::modulator_count);
    bank[8] = e::default_modulator_settings(ModType::step);
    bank[11] = e::default_modulator_settings(ModType::random);
    bank[11].on = false;
    CHECK(u::rate_source_text(8, bank) == "M9 STEP");
    CHECK(u::rate_source_text(11, bank) == "M12 OFF");
    CHECK(u::rate_source_text(15, bank) == "M16 EMPTY");
    CHECK(u::rate_source_text(8, {}) == "M9");
    CHECK(u::rate_source_spec().max == 15.0f);
    CHECK(u::rate_source_at(-1.0f) == 0);
    CHECK(u::rate_source_at(7.6f) == 8);
    CHECK(u::rate_source_at(99.0f) == 15);

    auto s = u::track_fx_defaults(EffectType::tremolo);
    s.params.values[T::rate_mode] = 2.0f;
    s.params.values[T::depth] = 0.6f;
    s.rate_source = 8;
    CHECK(u::track_fx_summary(s, 48000.0, nullptr, u::max_tracks, bank) == "M9 STEP \xc2\xb7 60%");
    auto pic = u::track_fx_picture(s, 8, 120.0, 48000.0, bank);
    CHECK(pic.mod_trace);
    CHECK(pic.reach == Approx(0.6f));
    CHECK(pic.caption == "GAIN \xc2\xb7 M9 STEP");
    s.rate_source = 11; // OFF: full level
    pic = u::track_fx_picture(s, 8, 120.0, 48000.0, bank);
    CHECK_FALSE(pic.mod_trace);
    CHECK(pic.a == std::vector<float>(8, 1.0f));

    auto p = u::track_fx_defaults(EffectType::autopan);
    p.params.values[T::rate_mode] = 2.0f;
    p.params.values[T::depth] = 0.5f;
    CHECK(u::autopan_position(p, 1.3, 0.2, 7, 0.0f) == Approx(-0.5f));
    CHECK(u::autopan_position(p, 1.3, 0.2, 7, 0.5f) == Approx(0.0f).margin(1e-6));
    CHECK(u::autopan_position(p, 1.3, 0.2, 7, 1.0f) == Approx(0.5f));
    CHECK(u::autopan_position(p, 1.3, 0.2, 7) == 0.0f);
    CHECK(u::autopan_free_hz(p) == 0.0);
    // DELAY's Rate Mode has no MOD.
    CHECK(u::track_fx_ctl_choices(EffectType::delay, ctl(EffectType::delay, "ratemode")).size() == 2);
}

TEST_CASE("rate mod ui: the modes step and come back with their values; the tile picks the source", "[ui][rate_mod]")
{
    Rig r;
    for (const std::size_t i : {std::size_t{0}, std::size_t{1}}) {
        INFO("slot " << i);
        CHECK(u::track_fx_ctl_choices(r.type(i), ctl(r.type(i), "ratemode")) ==
              std::vector<std::string>{"SYNC", "FREE", "MOD"});
        r.knob(i, "rate").on_change(3.0f); // a synced step: M4's number too
        r.frame();
        const auto sync = r.knob(i, "rate").shown_text();
        const auto synced = r.slot(i);
        r.press(i, "ratemode"); // a learned press steps: FREE
        CHECK(r.slot(i).params.values[T::rate_mode] == 1.0f);
        r.knob(i, "rate").on_change(2.5f);
        r.frame();
        CHECK(r.knob(i, "rate").shown_text() == "2.50HZ");
        CHECK_FALSE(r.knob(i, "rate").source());
        r.press(i, "ratemode"); // MOD
        CHECK(r.choice(i, "ratemode").index() == 2);
        CHECK(r.knob(i, "rate").source());
        CHECK(r.knob(i, "rate").spec().max == 15.0f);
        CHECK(r.knob(i, "rate").shown_text() == "M1 MACRO");
        r.knob(i, "rate").on_change(3.0f);
        r.frame();
        CHECK(r.slot(i).rate_source == 3);
        CHECK(r.knob(i, "rate").shown_text() == "M4 EMPTY");
        r.press(i, "ratemode"); // round to SYNC: the same number, another range
        CHECK(r.slot(i).params.values[T::rate_mode] == 0.0f);
        CHECK_FALSE(r.knob(i, "rate").source());
        CHECK(r.knob(i, "rate").shown_text() == sync);
        CHECK(r.slot(i).params.values[T::division] == synced.params.values[T::division]);
        CHECK(r.slot(i).params.values[T::feel] == synced.params.values[T::feel]);
        r.mode(i, 1);
        CHECK(r.knob(i, "rate").shown_text() == "2.50HZ");
        r.mode(i, 2);
        CHECK(r.knob(i, "rate").shown_text() == "M4 EMPTY");
    }
}

TEST_CASE("rate mod ui: the readout follows the modulator's type and ON; a learned CC and the panel knobs pick",
          "[ui][rate_mod]")
{
    Rig r;
    r.mode(0, 2);
    r.cc(0, "rate", 1.0f / 15.0f);
    CHECK(r.slot(0).rate_source == 1);
    CHECK(r.knob(0, "rate").shown_text() == "M2 OFF");
    REQUIRE(r.model->set_modulator_on(1, true));
    r.frame();
    CHECK(r.knob(0, "rate").shown_text() == "M2 LFO");
    CHECK(r.knob(0, "rate").value() == 1.0f);
    REQUIRE(r.model->clear_modulator(1));
    r.frame();
    CHECK(r.knob(0, "rate").shown_text() == "M2 EMPTY");
    r.cc(0, "rate", 1.0f);
    CHECK(r.slot(0).rate_source == 15);
    r.cc(0, "rate", 8.0f / 15.0f);
    CHECK(r.knob(0, "rate").shown_text() == "M9 STEP");
    CHECK(r.tab->knob_normal(r.action(0, "rate")) == Approx(8.0f / 15.0f));

    // The panel knobs: the Rate turns, the Rate Mode is a choice of three.
    const auto panels = r.tab->knob_panels();
    REQUIRE(panels.size() == 2);
    const auto& names = panels[0].controls;
    const auto at = std::find(names.begin(), names.end(), "trackfx_fx1_ratemode");
    REQUIRE(at != names.end());
    CHECK(panels[0].kinds[static_cast<std::size_t>(at - names.begin())].options == 3);
    CHECK(std::find(names.begin(), names.end(), "trackfx_fx1_rate") != names.end());
    CHECK(r.tab->choice_index(r.action(0, "ratemode")) == 2);
    r.tab->set_choice(r.action(0, "ratemode"), 0);
    CHECK(r.slot(0).params.values[T::rate_mode] == 0.0f);
}

TEST_CASE("rate mod ui: what MOD doesn't use is dimmed and keeps its value; the dot follows the source", "[ui][rate_mod]")
{
    Rig r;
    for (const std::size_t i : {std::size_t{0}, std::size_t{1}}) {
        INFO("slot " << i);
        r.knob(i, "phase").on_change(90.0f);
        r.choice(i, "shape").on_change(2);
        r.mode(i, 2);
        for (const auto* key : {"shape", "phase", "launch"}) {
            INFO(key);
            CHECK(r.tab->slot_control(i, ctl(r.type(i), key))->dim());
        }
        for (const auto* key : {"rate", "depth", "mix", "ratemode"}) {
            INFO(key);
            CHECK_FALSE(r.tab->slot_control(i, ctl(r.type(i), key))->dim());
        }
        CHECK(r.knob(i, "phase").value() == 90.0f);
        CHECK(r.choice(i, "shape").index() == 2);
        r.mode(i, 1);
        CHECK_FALSE(r.knob(i, "phase").dim());
        r.mode(i, 2);
    }
    REQUIRE(r.model->set_track_fx_param(0, 1, T::depth, 0.8f));
    r.play(); // M1 at 100%: right
    CHECK(r.tab->pan_position(1) == Approx(0.8f));
    REQUIRE(r.model->set_modulator_setting(0, static_cast<std::size_t>(e::MacroSetting::value), 0.0f));
    r.play();
    CHECK(r.tab->pan_position(1) == Approx(-0.8f));
    r.knob(1, "rate").on_change(2.0f); // M3, empty: the centre
    r.play();
    CHECK(r.tab->pan_position(1) == 0.0f);
}

TEST_CASE("rate mod ui: on MOD the Rate and the Phase are no targets, show no brackets, and their rows say so",
          "[ui][rate_mod]")
{
    Rig r;
    const auto offered = [&](const char* name) {
        const auto& items = r.overlay->items();
        return std::any_of(items.begin(), items.end(), [&](const auto& i) { return i.action == name; });
    };
    for (const std::size_t i : {std::size_t{0}, std::size_t{1}}) {
        INFO("slot " << i);
        r.mode(i, 1);
        for (const std::size_t p : {T::free_hz, T::stereo_phase, T::depth}) {
            e::ModAssignment a;
            a.target = e::track_fx_address(0, i, p);
            a.from = 0.0f;
            a.to = 0.2f;
            REQUIRE(r.model->assign_modulation(a));
        }
    }
    r.play();
    r.overlay->latch(0);
    r.frame();
    for (const std::size_t i : {std::size_t{0}, std::size_t{1}}) {
        CHECK_FALSE(r.knob(i, "rate").mod_brackets().empty());
        CHECK_FALSE(r.knob(i, "phase").mod_brackets().empty());
    }
    CHECK(offered("trackfx_fx1_rate"));
    CHECK(offered("trackfx_fx2_phase"));
    for (const auto& row : u::mod_target_rows(*r.model, 0)) {
        CHECK(row.active);
    }
    r.mode(0, 2);
    r.mode(1, 2);
    r.play();
    for (const std::size_t i : {std::size_t{0}, std::size_t{1}}) {
        CHECK(r.knob(i, "rate").mod_brackets().empty());
        CHECK(r.knob(i, "phase").mod_brackets().empty());
        CHECK_FALSE(r.knob(i, "depth").mod_brackets().empty());
    }
    for (const auto* name : {"trackfx_fx1_rate", "trackfx_fx1_phase", "trackfx_fx2_rate", "trackfx_fx2_phase"}) {
        INFO(name);
        CHECK_FALSE(offered(name));
    }
    CHECK(offered("trackfx_fx1_depth"));
    const auto rows = u::mod_target_rows(*r.model, 0);
    REQUIRE(rows.size() == 6);
    for (std::size_t k = 0; k < rows.size(); ++k) {
        INFO(rows[k].name);
        CHECK(rows[k].active == (k % 3 == 2)); // Depth
        CHECK(rows[k].reason == (k % 3 == 2 ? "" : "RATE IS MOD"));
    }
    r.overlay->end();
}

TEST_CASE("rate mod ui: at 1280 and 1920 MOD moves nothing and no target is under 44 px", "[ui][rate_mod]")
{
    for (const int width : {1096, 1736}) {
        for (const auto height : {u::BottomHeight::normal, u::BottomHeight::grown}) {
            INFO(width << " at " << static_cast<int>(height));
            Rig r(width, height);
            for (const std::size_t i : {std::size_t{0}, std::size_t{1}}) {
                const auto n = u::track_fx_controls(r.type(i)).size();
                std::vector<juce::Rectangle<int>> before;
                for (std::size_t k = 0; k < n; ++k) {
                    before.push_back(r.tab->slot_control(i, k)->getBounds());
                }
                r.mode(i, 2);
                for (std::size_t k = 0; k < n; ++k) {
                    const auto* c = r.tab->slot_control(i, k);
                    CHECK(c->getBounds() == before[k]);
                    if (c->isVisible()) {
                        CHECK(c->getWidth() >= 44);
                        CHECK(c->getHeight() - u::track_fx::label_h >= 44);
                    }
                }
                // The two lines fit the tile, dragged too.
                CHECK(r.knob(i, "rate").isVisible());
                (void)r.knob(i, "rate").createComponentSnapshot(r.knob(i, "rate").getLocalBounds());
            }
        }
    }
}

TEST_CASE("rate mod ui: at 220 Rate Mode is on the tile, steps the three modes and can be learned", "[ui][rate_mod]")
{
    const auto event = [](juce::Component& c, juce::Point<float> p) {
        const auto now = juce::Time::getCurrentTime();
        return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), p, juce::ModifierKeys::leftButtonModifier,
                                0.0f, 0.0f, 0.0f, 0.0f, 0.0f, &c, &c, now, p, now, 1, false);
    };
    for (const int width : {1096, 1736}) {
        INFO(width);
        Rig r(width, u::BottomHeight::normal);
        for (const std::size_t i : {std::size_t{0}, std::size_t{1}}) {
            INFO("slot " << i);
            auto& mode = r.choice(i, "ratemode");
            REQUIRE(mode.isVisible());
            CHECK_FALSE(r.tab->slot_control(i, ctl(r.type(i), "launch"))->isVisible());
            // 1280: beside Mix. 1920: under the Rate, as wide as at 400.
            const auto mix = r.knob(i, "mix").getBounds();
            const auto rate = r.knob(i, "rate").getBounds();
            if (width == 1096) {
                CHECK(mode.getY() == mix.getY());
                CHECK(mode.getX() >= mix.getRight());
                CHECK(mode.getWidth() == mix.getWidth());
            } else {
                CHECK(mode.getX() == rate.getX());
                CHECK(mode.getY() >= rate.getBottom());
                CHECK(mode.getWidth() == 118);
            }
            for (const int want : {1, 2, 0}) {
                const auto tap = event(mode, mode.getLocalBounds().getCentre().toFloat());
                mode.mouseDown(tap);
                mode.mouseUp(tap);
                r.frame();
                CHECK(r.slot(i).params.values[T::rate_mode] == static_cast<float>(want));
                CHECK(mode.index() == want);
            }
        }
        // The panel knobs stay as they were.
        for (const auto& p : r.tab->knob_panels()) {
            CHECK(p.controls.size() == 6); // ON and the five tiles
        }
        u::LearnSession learn;
        r.tab->set_learn(&learn);
        learn.start();
        r.frame();
        for (const std::size_t i : {std::size_t{0}, std::size_t{1}}) {
            r.tab->mouseDown(event(*r.tab, r.choice(i, "ratemode").getBounds().getCentre().toFloat()));
            CHECK(learn.target() == (i == 0 ? "trackfx_fx1_ratemode" : "trackfx_fx2_ratemode"));
        }
        r.tab->set_learn(nullptr);
    }
    // DELAY's stays at 400.
    const auto tab = u::layout_track_fx(1736, u::BottomHeight::normal);
    const auto delay = u::layout_track_fx_slot(tab.slots[0], EffectType::delay, u::BottomHeight::normal);
    CHECK(delay.controls[ctl(EffectType::delay, "ratemode")].empty());
}
