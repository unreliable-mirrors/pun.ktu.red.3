// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// CHOP in the TRACK FX tab (issue #338; ADR 0369, 0387) through a real
// window's peer, at 1920 and 1280: picked from + ADD, its steps tapped and
// painted with a drag, from a preset and in USER; the big steps with the
// patterns and the tiles; the step sounding from the engine; a modulator on
// PATTERN beside the player's own; MIDI learn and a learned press on a step;
// the panel knobs; COPY / PASTE and DUPLICATE; 400 and 64.

#include "Theme.h"
#include "TrackFx.h"

#include "support/desktop_window.hpp"

#include <pun/engine/chop_effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using Catch::Approx;
using pun::app::ChopGrid;
using pun::app::TfxPart;
using pun::app::TrackFxComponent;
using pun::engine::ChopEffect;
using pun::engine::EffectType;
using K = TfxPart::Kind;
using Mode = pun::ui::TrackFxUi::Mode;
namespace e = pun::engine;

namespace {

int pixels(juce::Component& c, juce::Colour colour)
{
    const auto image = c.createComponentSnapshot(c.getLocalBounds(), false, 1.0f);
    int n = 0;
    for (int y = 0; y < image.getHeight(); ++y) {
        for (int x = 0; x < image.getWidth(); ++x) {
            n += image.getPixelAt(x, y) == colour ? 1 : 0;
        }
    }
    return n;
}

struct Rig {
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    pun::ui::ViewModel model;
    juce::Component window;
    TrackFxComponent tab;
    juce::ComponentPeer* peer = nullptr;
    double now = 0.0;
    juce::int64 time = juce::Time::currentTimeMillis();

    explicit Rig(int width) : model(engine, [this](const e::Command& c) { return engine.push_command(c); }), tab(model)
    {
        engine.prepare(48000.0, 512);
        window.setSize(width, 400);
        tab.setBounds(0, 0, width, 220);
        window.addAndMakeVisible(tab);
        pun::test::show_on_desktop(window);
        peer = window.getPeer();
        REQUIRE(peer != nullptr);
        frame();
    }
    void frame()
    {
        now += 20.0;
        tab.tick(model.update(now), now);
    }
    void render(int blocks)
    {
        std::vector<float> l(512), r(512);
        float* out[] = {l.data(), r.data()};
        for (int k = 0; k < blocks; ++k) {
            engine.render(out, 2, 512);
        }
        frame();
    }
    void mouse(juce::Point<int> at, bool down)
    {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(),
                              down ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier) : juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    }
    void tap(juce::Component& c)
    {
        REQUIRE(c.isShowing());
        const auto p = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        mouse(p, true);
        mouse(p, false);
        frame();
    }
    // A press on a step, dragged to another one, and let go.
    void paint(ChopGrid& g, std::size_t from, std::size_t to)
    {
        REQUIRE(g.isShowing());
        const auto at = [&](std::size_t k) {
            const auto& c = g.grid().cell[k];
            return window.getLocalPoint(&g, juce::Point<int>(c.x + c.w / 2, c.y + c.h / 2));
        };
        mouse(at(from), true);
        if (to != from) {
            mouse(at(to), true);
            frame();
        }
        mouse(at(to), false);
        frame();
    }
    [[nodiscard]] float value(std::size_t slot, std::size_t param) const
    {
        return engine.track_fx(0).slots[slot].params.values[param];
    }
    [[nodiscard]] unsigned steps(std::size_t slot) const
    {
        return ChopEffect::steps_of(engine.track_fx(0).slots[slot].params);
    }
    juce::Component* tile(std::size_t slot, const char* key)
    {
        return tab.slot_control(slot, *pun::ui::track_fx_control_index(EffectType::chop, key));
    }
    void press(const char* name)
    {
        e::AppAction a;
        a.name = name;
        a.pressed = true;
        tab.perform(*pun::ui::parse_track_fx_action(name), a);
        frame();
    }
};

} // namespace

TEST_CASE("track fx ui: CHOP from + ADD at 1920, steps tapped and painted where they are, the step sounding, a "
          "modulated pattern, copy / paste and duplicate, 400 and 64",
          "[ui][track_fx][desktop][chop]")
{
    Rig r(1736);
    auto& tab = r.tab;
    r.tap(tab.part(K::slot, 0));
    REQUIRE(tab.tab_ui().mode() == Mode::add);
    r.tap(tab.part(K::pick, static_cast<int>(pun::ui::track_fx_addable.size()) - 1));
    REQUIRE(r.engine.track_fx(0).slots[0].type == EffectType::chop);

    auto& grid = tab.chop_grid(0);
    REQUIRE(grid.isShowing());
    CHECK(grid.grid().paint);
    CHECK_FALSE(tab.chop_grid(1).isVisible()); // an empty slot
    CHECK(r.tile(0, "swing")->isShowing());
    CHECK_FALSE(r.tile(0, "smooth")->isVisible());

    // A tap on PULSE's second step: PULSE with it, in USER.
    const unsigned pulse = ChopEffect::preset_steps(1);
    r.paint(grid, 1, 1);
    CHECK(r.steps(0) == (pulse ^ 2u));
    CHECK(r.value(0, ChopEffect::pattern) == 0.0f);
    CHECK(tab.tab_ui().mode() == Mode::slots);
    // A fast swipe from an off step over the rest of the row: all on.
    REQUIRE(r.model.set_track_fx_param(0, 0, ChopEffect::steps, 0.0f));
    r.frame();
    r.paint(grid, 2, 7);
    CHECK(r.steps(0) == 0xfcu);
    // From an on step along the second row: off.
    REQUIRE(r.model.set_track_fx_param(0, 0, ChopEffect::steps, 65535.0f));
    r.frame();
    r.paint(grid, 15, 12);
    CHECK(r.steps(0) == 0x0fffu);

    // The step sounding, from the engine; none while BYPASS is on.
    r.render(4);
    CHECK(grid.shown().step == r.engine.track_fx_step(0, 0).step);
    CHECK(grid.shown().step >= 0);
    CHECK(pixels(grid, pun::app::theme::green) > 100);
    REQUIRE(r.model.set_track_fx_bypass(0, true));
    r.render(2);
    CHECK(grid.shown().step == -1);
    CHECK(pixels(grid, pun::app::theme::green) == 0);
    REQUIRE(r.model.set_track_fx_bypass(0, false));

    // A modulator takes PATTERN up from PULSE: the one playing in lavender,
    // the player's own kept and still edited.
    REQUIRE(r.model.set_track_fx_param(0, 0, ChopEffect::pattern, 1.0f));
    CHECK(pixels(grid, pun::app::theme::lavender) == 0);
    auto macro = e::default_modulator_settings(e::ModType::macro);
    REQUIRE(r.model.set_modulator(0, macro));
    e::ModAssignment a;
    a.modulator = 0;
    a.target = e::track_fx_address(0, 0, ChopEffect::pattern);
    a.from = 0.5f; // the same wherever the MACRO stands
    a.to = 0.5f;
    REQUIRE(r.model.assign_modulation(a));
    r.render(8);
    r.render(8);
    CHECK(grid.shown().modulated);
    CHECK(grid.shown().pattern > 1);
    CHECK(grid.shown().own == pulse);
    CHECK(grid.shown().playing == ChopEffect::preset_steps(grid.shown().pattern));
    CHECK(pixels(grid, pun::app::theme::lavender) > 100);
    r.paint(grid, 1, 1);
    CHECK(r.steps(0) == (pulse ^ 2u)); // the player's, not the one playing
    CHECK(grid.shown().own == (pulse ^ 2u));

    // COPY into slot 2, DUPLICATE that into slot 3: the same steps.
    tab.part_long_pressed(tab.part(K::slot, 0));
    r.frame();
    REQUIRE(tab.tab_ui().mode() == Mode::edit);
    r.tap(*tab.edit_strip().action(static_cast<int>(pun::ui::TrackFxEdit::copy)));
    r.tap(tab.edit_strip().done_button());
    r.tap(tab.part(K::slot, 1));
    r.tap(tab.part(K::paste_add));
    REQUIRE(r.engine.track_fx(0).slots[1].type == EffectType::chop);
    CHECK(r.steps(1) == r.steps(0));
    tab.part_long_pressed(tab.part(K::slot, 1));
    r.frame();
    r.tap(*tab.edit_strip().action(static_cast<int>(pun::ui::TrackFxEdit::duplicate)));
    r.tap(tab.edit_strip().done_button());
    REQUIRE(r.engine.track_fx(0).slots[2].type == EffectType::chop);
    CHECK(r.steps(2) == r.steps(0));
    CHECK(tab.chop_grid(2).isShowing());

    // 400: SMOOTH, Mix and the picture too. 64: no steps.
    tab.setBounds(0, 0, 1736, 400);
    tab.set_height(pun::ui::BottomHeight::grown);
    r.frame();
    CHECK(grid.isShowing());
    CHECK(r.tile(0, "smooth")->isShowing());
    CHECK(r.tile(0, "mix")->isShowing());
    CHECK(tab.part(K::picture, 0).isShowing());
    tab.setBounds(0, 0, 1736, 64);
    tab.set_height(pun::ui::BottomHeight::folded);
    r.frame();
    CHECK_FALSE(grid.isVisible());
    CHECK_FALSE(r.window.hasKeyboardFocus(true));
}

TEST_CASE("track fx ui: CHOP at 1280: a tap on the steps or PATTERN opens the big ones with the patterns and every "
          "tile; learn, a learned step and the panel knobs",
          "[ui][track_fx][desktop][chop]")
{
    Rig r(1096);
    auto& tab = r.tab;
    REQUIRE(r.model.set_track_fx(0, 1, EffectType::chop));
    REQUIRE(r.model.set_track_fx(0, 5, EffectType::chop)); // on page 5-8
    r.frame();
    auto& grid = tab.chop_grid(1);
    auto& big = tab.big_steps();
    REQUIRE(grid.isShowing());
    CHECK_FALSE(grid.grid().paint);
    CHECK_FALSE(big.isVisible());

    // A tap on the narrow steps changes nothing and opens the big ones.
    r.tap(grid);
    REQUIRE(tab.tab_ui().mode() == Mode::steps);
    CHECK(r.value(1, ChopEffect::pattern) == 1.0f);
    CHECK_FALSE(grid.isVisible());
    CHECK(big.isShowing());
    for (const auto* key : {"rate", "depth", "swing", "smooth", "mix"}) {
        INFO(key);
        CHECK(r.tile(1, key)->isShowing());
        CHECK_FALSE(r.tile(5, key)->isVisible());
    }
    CHECK_FALSE(r.tile(1, "pattern")->isVisible());
    // A pattern: picked, and the steps stay open; then painted on from it.
    r.tap(tab.part(K::steps_pattern, 5));
    CHECK(tab.tab_ui().mode() == Mode::steps);
    CHECK(r.value(1, ChopEffect::pattern) == 5.0f);
    CHECK(big.shown().own == ChopEffect::preset_steps(5));
    r.paint(big, 15, 15);
    CHECK(r.steps(1) == (ChopEffect::preset_steps(5) ^ 0x8000u));
    CHECK(r.value(1, ChopEffect::pattern) == 0.0f);
    // The panel knobs reach every tile here; SWING's is under the steps.
    {
        const auto panels = tab.knob_panels();
        REQUIRE(panels.size() == 2);
        CHECK(panels[0].controls == std::vector<std::string>{"trackfx_fx2_on", "trackfx_fx2_rate", "trackfx_fx2_pattern",
                                                             "trackfx_fx2_depth", "trackfx_fx2_swing", "trackfx_fx2_smooth",
                                                             "trackfx_fx2_mix"});
        REQUIRE(panels[0].control_rects.size() == 7);
        CHECK_FALSE(panels[0].control_rects[4].empty());
        CHECK(panels[1].control_rects.empty());
    }
    r.tap(tab.part(K::cancel)); // DONE
    CHECK(tab.tab_ui().mode() == Mode::slots);
    CHECK(tab.knob_panels()[0].controls.size() == 4); // ON, RATE, PATTERN, DEPTH

    // A tap on PATTERN opens them too, a drag turns it; folding closes them.
    r.tap(*r.tile(1, "pattern"));
    CHECK(tab.tab_ui().mode() == Mode::steps);
    tab.setBounds(0, 0, 1096, 64);
    tab.set_height(pun::ui::BottomHeight::folded);
    r.frame();
    CHECK(tab.tab_ui().mode() == Mode::slots);
    CHECK_FALSE(big.isVisible());
    tab.setBounds(0, 0, 1096, 220);
    tab.set_height(pun::ui::BottomHeight::normal);
    r.frame();

    // MIDI learn: the narrow steps open the big ones, a step is picked there,
    // and nothing changes.
    const unsigned before = r.steps(1);
    pun::ui::LearnSession learn;
    tab.set_learn(&learn);
    learn.start();
    r.frame();
    r.tap(grid);
    REQUIRE(tab.tab_ui().mode() == Mode::steps);
    r.paint(big, 4, 4);
    CHECK(learn.target() == "trackfx_fx2_step_05");
    r.tap(*r.tile(1, "swing"));
    CHECK(learn.target() == "trackfx_fx2_swing");
    CHECK(r.steps(1) == before);
    r.tap(tab.part(K::cancel));
    CHECK(tab.tab_ui().mode() == Mode::slots);
    learn.stop();
    tab.set_learn(nullptr);
    r.frame();

    // Learned: a press turns the step over, on the hidden page too; on a
    // slot that is no CHOP, nothing.
    r.press("trackfx_fx2_step_05");
    CHECK(r.steps(1) == (before ^ 16u));
    r.press("trackfx_fx2_step_05");
    CHECK(r.steps(1) == before);
    r.press("trackfx_fx6_step_16");
    CHECK(r.steps(5) == (ChopEffect::preset_steps(1) ^ 0x8000u));
    CHECK(r.value(5, ChopEffect::pattern) == 0.0f);
    REQUIRE(r.model.set_track_fx(0, 2, EffectType::gate));
    r.frame();
    const auto gate = r.engine.track_fx(0).slots[2].params.values;
    r.press("trackfx_fx3_step_03");
    CHECK(r.engine.track_fx(0).slots[2].params.values == gate);
    CHECK_FALSE(r.window.hasKeyboardFocus(true));
}
