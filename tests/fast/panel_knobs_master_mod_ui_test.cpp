// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Panel knobs (issue #238, ADR 0275) through a real window's peer: MASTER's
// COMP head, LIMIT head and the meter focus COMP, LIMIT and the fader group;
// unlearned CCs then turn their controls by knob number; knobs past N stay
// free; VIEW: SPECTRUM keeps CUE MIX on its knob without a tag; the output
// picker hides the panel's areas and keeps the focus. No frame (ADR 0279).
// The modulator editor: a tap on it focuses the open modulator (an LFO:
// Rate, Phase, Track); a type square turns it into an ENV (the list
// recomputes, the focus stays); another modulator opened, or the modulator
// cleared, clears the focus.

#include "FreeKnob.h"
#include "MasterTab.h"
#include "Modulators.h"
#include "PanelKnobs.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/ui/master_tab.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/panel_knobs.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using Catch::Approx;
using pun::app::FreeKnobController;
using pun::app::MasterPart;
using pun::app::MasterTabComponent;
using pun::app::ModPart;
using pun::app::ModulatorsComponent;
using pun::app::PanelKnobController;
using pun::engine::ControlEvent;
using pun::engine::EnvSetting;
using pun::engine::LfoSetting;
using pun::engine::ModType;
using pun::ui::MasterCtl;
using pun::ui::ModCtl;

namespace {

// The knobs as the frame wires them (one input, "TEST"; see panel_knobs_ui_test).
struct Knobs {
    pun::engine::InputMapper mapper;
    pun::ui::KnobOrder order;
    pun::ui::ModBank bank{};
    FreeKnobController& free;

    void cc(int number, int value, double now, const std::function<void(const pun::engine::AppAction&)>& perform)
    {
        (void)order.hear("TEST", number);
        std::vector<pun::engine::Command> out;
        std::vector<pun::engine::AppAction> app;
        mapper.handle(ControlEvent::axis("midi:ch1:cc:" + std::to_string(number), static_cast<float>(value) / 127.0f),
                      out, &app);
        for (const auto& a : app) {
            if (a.name == pun::engine::free_knob_action) {
                free.turn(a, now);
            } else {
                perform(a);
            }
        }
    }
    [[nodiscard]] std::optional<int> number(const pun::engine::AppAction& k) const
    {
        return order.knob("TEST", k.cc, [&](int c) { return pun::ui::knob_learned(mapper, bank, k.channel, c); });
    }
    [[nodiscard]] int count() const
    {
        return order.count("TEST", [&](int c) { return pun::ui::knob_learned(mapper, bank, 1, c); });
    }
};

juce::Rectangle<int> to_juce(const pun::ui::Rect& r)
{
    return {r.x, r.y, r.w, r.h};
}

} // namespace

TEST_CASE("panel knobs ui: MASTER's COMP, LIMIT and the fader group on knobs 1..N; SPECTRUM, the picker",
          "[ui][panel_knobs][master][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // The 1280 bottom row at 220 (a window at most 220 px tall: see the
    // MASTER tab's test).
    juce::Component window;
    MasterTabComponent tab(model);
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    window.setBounds(area.getX(), area.getY(), 1096, 220);
    tab.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(tab);
    FreeKnobController free(window);
    PanelKnobController panels(window);
    double now = 0.0;
    const auto read = [&](const std::string& action) -> std::optional<float> {
        const auto a = pun::ui::parse_master_action(action);
        return a ? tab.knob_normal(*a) : std::nullopt;
    };
    const auto perform = [&](const pun::engine::AppAction& a) {
        if (const auto m = pun::ui::parse_master_action(a.name)) {
            tab.perform(*m, a);
        }
    };
    free.read = read;
    free.perform = perform;
    panels.read = read;
    panels.perform = perform;
    panels.clock = [&] { return now; };
    panels.add_source(tab, [&] { return tab.knob_panels(); });
    Knobs knobs{pun::engine::InputMapper(pun::engine::default_mapping()), {}, {}, free};
    panels.knob_number = [&](const pun::engine::AppAction& k) { return knobs.number(k); };
    panels.knob_count = [&] { return knobs.count(); };
    free.panel_turn = [&](const pun::engine::AppAction& k, float delta, double t) { return panels.turn(k, delta, t); };
    free.tag_inset = [&](const std::string& action) { return panels.tag_inset(action); };

    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    const auto frame = [&] {
        now += 20.0;
        tab.tick(model.update(now), now);
        free.tick(now);
        panels.tick(now);
    };
    frame();
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, juce::ModifierKeys mods) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto click = [&](juce::Component& c, juce::Point<int> at) {
        REQUIRE(c.isShowing());
        const auto p = window.getLocalPoint(&c, at);
        time += 1000; // apart: never a double-click
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto cc = [&](int number, int value) { knobs.cc(number, value, now, perform); };
    const auto value = [&](MasterCtl c) {
        pun::ui::MasterAction a{pun::ui::MasterAction::Kind::ctl};
        a.ctl = c;
        return *tab.knob_normal(a);
    };
    const auto& L = tab.tab_layout();
    const auto section = [&](pun::ui::MasterSection s) { return to_juce(L.section[static_cast<std::size_t>(s)]); };

    // The knobs: CC 20-25 turned once each (their first messages only set where they are).
    for (int k = 20; k <= 25; ++k) {
        cc(k, 64);
    }
    // A tap on COMP's head (right of its ON square: nothing else happens):
    // COMP focused, its area round its section, K1-K5 on its knobs.
    auto& comp_head = tab.part(MasterPart::Kind::comp_head);
    click(comp_head, {comp_head.getWidth() - 20, comp_head.getHeight() / 2});
    CHECK(panels.focus_model().id() == "master_comp");
    CHECK(panels.focus_area() == section(pun::ui::MasterSection::comp).expanded(2));
    {
        const auto tags = panels.shown_tags();
        REQUIRE(tags.size() == 5);
        auto& thresh = tab.knob(MasterCtl::comp_thresh);
        const auto tile = window.getLocalArea(&thresh, thresh.getLocalBounds());
        CHECK(tags[0]->text() == "K1");
        CHECK(tags[0]->getRight() == tile.getRight());
        CHECK(tags[0]->getY() == tile.getY());
        CHECK(panels.tag_of("master_comp_attack") == 4);
    }
    const float thresh0 = value(MasterCtl::comp_thresh);
    const float ratio0 = value(MasterCtl::comp_ratio);
    const float attack0 = value(MasterCtl::comp_attack);
    cc(20, 84);
    cc(21, 84);
    cc(23, 44);
    frame();
    CHECK(value(MasterCtl::comp_thresh) == Approx(thresh0 + 20.0f / 127.0f).margin(0.02));
    CHECK(value(MasterCtl::comp_ratio) > ratio0);
    CHECK(value(MasterCtl::comp_attack) < attack0);
    // Knob 6 (past COMP's five) is free: no target, nothing moves.
    const float makeup0 = value(MasterCtl::comp_makeup);
    const float release0 = value(MasterCtl::comp_release);
    cc(25, 100);
    frame();
    CHECK(value(MasterCtl::comp_makeup) == Approx(makeup0));
    CHECK(value(MasterCtl::comp_release) == Approx(release0));

    // LIMIT's head: Ceiling and Release on K1, K2.
    auto& limit_head = tab.part(MasterPart::Kind::limit_head);
    click(limit_head, {limit_head.getWidth() - 20, limit_head.getHeight() / 2});
    CHECK(panels.focus_model().id() == "master_limit");
    CHECK(panels.shown_tags().size() == 2);
    CHECK(panels.focus_area() == section(pun::ui::MasterSection::limit).expanded(2));
    const float lrel0 = value(MasterCtl::limit_release);
    const float thresh1 = value(MasterCtl::comp_thresh);
    cc(21, 50);
    frame();
    CHECK(value(MasterCtl::limit_release) < lrel0);
    CHECK(value(MasterCtl::comp_thresh) == Approx(thresh1)); // COMP no longer

    // The meter (beside the fader): the fader group. The master fader, CUE
    // MIX and the CUE level on K1-K3; its areas round the fader's section and
    // round CUE MIX with the CUE level.
    click(tab.part(MasterPart::Kind::meter), tab.part(MasterPart::Kind::meter).getLocalBounds().getCentre());
    CHECK(panels.focus_model().id() == "master_out");
    CHECK(panels.shown_tags().size() == 3);
    {
        const auto mix = to_juce(L.ctl[static_cast<std::size_t>(MasterCtl::cue_mix)]);
        const auto lvl = to_juce(L.ctl[static_cast<std::size_t>(MasterCtl::cue_level)]);
        CHECK(panels.focus_area() == section(pun::ui::MasterSection::out).expanded(2).getUnion(mix.getUnion(lvl).expanded(2)));
        CHECK(panels.tag_of("master_level") == 1);
        CHECK(panels.tag_of("master_cue_level") == 3);
    }
    const float level0 = value(MasterCtl::level);
    const float mix0 = value(MasterCtl::cue_mix);
    const float cue0 = value(MasterCtl::cue_level);
    cc(20, 30); // down: the fader cuts only
    cc(21, 90);
    cc(22, 40);
    frame();
    CHECK(value(MasterCtl::level) < level0);
    CHECK(value(MasterCtl::cue_mix) != Approx(mix0));
    CHECK(value(MasterCtl::cue_level) < cue0);

    // VIEW: SPECTRUM hides the cue block: the focus and CUE MIX's knob stay,
    // its tag and area don't.
    tab.set_spectrum_view(true);
    frame();
    click(tab.part(MasterPart::Kind::meter), tab.part(MasterPart::Kind::meter).getLocalBounds().getCentre());
    CHECK(panels.focus_model().id() == "master_out");
    CHECK(panels.shown_tags().size() == 1);
    CHECK(panels.focus_area() == section(pun::ui::MasterSection::out).expanded(2));
    const float mix1 = value(MasterCtl::cue_mix);
    cc(21, 40);
    frame();
    CHECK(value(MasterCtl::cue_mix) < mix1);
    tab.set_spectrum_view(false);
    frame();

    // The output picker over the tab: no areas, the focus and knobs kept.
    click(tab.part(MasterPart::Kind::main_out), tab.part(MasterPart::Kind::main_out).getLocalBounds().getCentre());
    REQUIRE(tab.tab_ui().mode() != pun::ui::MasterUi::Mode::controls);
    CHECK(panels.focus_model().id() == "master_out");
    CHECK(panels.focus_area().isEmpty());
    const float level1 = value(MasterCtl::level);
    cc(20, 10);
    frame();
    CHECK(value(MasterCtl::level) < level1);

    window.removeFromDesktop();
}

TEST_CASE("panel knobs ui: the modulator editor's LFO, then ENV, on knobs 1..N; cleared by another modulator or CLEAR",
          "[ui][panel_knobs][modulators][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    {
        const auto bank = pun::ui::parse_modulators_demo("bank");
        REQUIRE(bank);
        pun::ui::demo_modulators_setup(model, *bank);
    }

    juce::Component window;
    ModulatorsComponent tab(model);
    const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
    window.setBounds(area.getX(), area.getY(), 1096, 220);
    tab.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(tab);
    FreeKnobController free(window);
    PanelKnobController panels(window);
    double now = 0.0;
    const auto read = [&](const std::string& action) -> std::optional<float> {
        const auto a = pun::ui::parse_mod_action(action);
        return a ? tab.knob_normal(*a) : std::nullopt;
    };
    const auto perform = [&](const pun::engine::AppAction& a) {
        if (const auto m = pun::ui::parse_mod_action(a.name)) {
            tab.perform(*m, a);
        }
    };
    free.read = read;
    free.perform = perform;
    panels.read = read;
    panels.perform = perform;
    panels.clock = [&] { return now; };
    panels.add_source(tab, [&] { return tab.knob_panels(); });
    Knobs knobs{pun::engine::InputMapper(pun::engine::default_mapping()), {}, {}, free};
    panels.knob_number = [&](const pun::engine::AppAction& k) { return knobs.number(k); };
    panels.knob_count = [&] { return knobs.count(); };
    free.panel_turn = [&](const pun::engine::AppAction& k, float delta, double t) { return panels.turn(k, delta, t); };

    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    const auto frame = [&] {
        now += 20.0;
        tab.tick(model.update(now), now);
        free.tick(now);
        panels.tick(now);
    };
    frame();
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, juce::ModifierKeys mods) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const auto tap = [&](juce::Component& c) {
        REQUIRE(c.isShowing());
        const auto p = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        time += 1000;
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto cc = [&](int number, int value) { knobs.cc(number, value, now, perform); };
    const auto setting = [&](std::size_t m, auto e) {
        return engine.modulation().modulator(m).values[static_cast<std::size_t>(e)];
    };

    for (int k = 20; k <= 25; ++k) {
        cc(k, 64);
    }
    // M1 (an LFO) is open: a tap on its scope focuses it; its area round the
    // editor; K1-K3 on Rate, Phase, Track.
    REQUIRE(tab.tab_ui().selected() == 0);
    REQUIRE(model.modulators().settings[0].type == ModType::lfo);
    tap(tab.part(ModPart::Kind::scope));
    CHECK(panels.focus_model().id() == "mod_m01");
    CHECK(panels.focus_area() == to_juce(tab.tab_layout().editor).expanded(2));
    {
        const auto tags = panels.shown_tags();
        REQUIRE(tags.size() == 3);
        auto* rate = tab.knob(ModCtl::lfo_rate);
        const auto tile = window.getLocalArea(rate, rate->getLocalBounds());
        CHECK(tags[0]->getRight() == tile.getRight());
        CHECK(tags[0]->getY() == tile.getY());
        CHECK(panels.tag_of("mod_m01_lfo_phase") == 2);
        CHECK(panels.tag_of("mod_m01_lfo_track") == 3);
    }
    const float division0 = setting(0, LfoSetting::division);
    const float phase0 = setting(0, LfoSetting::phase_deg);
    cc(20, 100);
    cc(21, 90);
    frame();
    CHECK(setting(0, LfoSetting::division) > division0);
    CHECK(setting(0, LfoSetting::phase_deg) > phase0);

    // The ENV type square: the same modulator, the list recomputed: Track,
    // Attack, Decay, Sustain, Release, Velocity on K1-K6.
    tap(tab.type_button(1));
    frame();
    REQUIRE(model.modulators().settings[0].type == ModType::env);
    CHECK(panels.focus_model().id() == "mod_m01");
    {
        const auto all = panels.panels();
        const auto* p = pun::ui::panel_by_id(all, "mod_m01");
        REQUIRE(p != nullptr);
        REQUIRE(p->controls.size() == 6);
        CHECK(p->controls[1] == "mod_m01_env_attack");
        CHECK(panels.shown_tags().size() == 6);
        CHECK(panels.tag_of("mod_m01_env_release") == 5);
    }
    const float attack0 = setting(0, EnvSetting::attack_ms);
    const float decay0 = setting(0, EnvSetting::decay_ms);
    cc(21, 120);
    cc(22, 20);
    frame();
    CHECK(setting(0, EnvSetting::attack_ms) > attack0);
    CHECK(setting(0, EnvSetting::decay_ms) < decay0);

    // Another modulator opened (its tile): the editor is its now, M1's panel
    // is gone, the focus with it.
    (void)pun::ui::set_mod_type(model, 1, ModType::lfo);
    frame();
    REQUIRE(model.modulators().settings[1].type == ModType::lfo);
    tap(tab.tile(1));
    REQUIRE(tab.tab_ui().selected() == 1);
    CHECK_FALSE(panels.focus_model().has_focus());
    CHECK(panels.focus_area().isEmpty());

    // Focused on M2, then cleared: the focus goes.
    tap(tab.part(ModPart::Kind::scope));
    REQUIRE(panels.focus_model().id() == "mod_m02");
    REQUIRE(model.clear_modulator(1));
    frame();
    frame();
    CHECK_FALSE(panels.focus_model().has_focus());

    window.removeFromDesktop();
}
