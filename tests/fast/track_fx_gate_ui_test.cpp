// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// GATE in the TRACK FX tab (issue #336; ADR 0368, 0383) through a real
// window's peer: picked from + ADD, its tiles at 220 and 400 dragged; the
// KEY list with DRY first, then SELF and the TRACKS row's tracks; its light
// and reduction from the engine's own meter events; the panel knobs and a
// learned press on KEY; COPY / PASTE and DUPLICATE keep its settings.

#include "Theme.h"
#include "TrackFx.h"

#include "support/desktop_window.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/gate_effect.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <iterator>
#include <string>
#include <utility>
#include <vector>

using Catch::Approx;
using pun::app::KeyTile;
using pun::app::TfxPart;
using pun::app::TrackFxComponent;
using pun::engine::EffectType;
using pun::engine::GateEffect;
using K = TfxPart::Kind;
using Mode = pun::ui::TrackFxUi::Mode;
namespace e = pun::engine;

namespace {

// How much of the light's half of a GATE's read-out is filled.
int lit_pixels(juce::Component& c)
{
    const auto image = c.createComponentSnapshot(c.getLocalBounds());
    int n = 0;
    for (int y = 0; y < image.getHeight(); ++y) {
        for (int x = 0; x < image.getWidth() / 2; ++x) {
            n += image.getPixelAt(x, y) != pun::app::theme::background ? 1 : 0;
        }
    }
    return n;
}

} // namespace

TEST_CASE("track fx ui: GATE from + ADD, its tiles, the KEY list with DRY first, its light from the engine, panel "
          "knobs, copy / paste and duplicate",
          "[ui][track_fx][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    pun::ui::TrackList row(pun::ui::max_tracks, 3); // the tab is T01's
    row.rename(1, "SNARE");

    juce::Component window;
    TrackFxComponent tab(model);
    tab.track_list = [&]() -> const pun::ui::TrackList& { return row; };
    window.setSize(1096, 400);
    tab.setBounds(0, 0, 1096, 220);
    window.addAndMakeVisible(tab);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        tab.tick(model.update(now), now);
    };
    frame();
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto mouse = [&](juce::Point<int> at, juce::ModifierKeys mods) {
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at.toFloat(), mods,
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
    };
    const juce::ModifierKeys down(juce::ModifierKeys::leftButtonModifier);
    const auto tap = [&](juce::Component& c) {
        REQUIRE(c.isShowing());
        const auto p = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        mouse(p, down);
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto drag = [&](juce::Component& c, int dy) {
        REQUIRE(c.isShowing());
        const auto from = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        mouse(from, down);
        for (int k = 1; k <= 10; ++k) {
            mouse(from + juce::Point<int>(0, dy * k / 10), down);
            frame();
        }
        mouse(from + juce::Point<int>(0, dy), juce::ModifierKeys());
        frame();
    };
    const auto value = [&](std::size_t slot, std::size_t param) {
        return engine.track_fx(0).slots[slot].params.values[param];
    };
    const auto tile = [&](std::size_t slot, const char* key) {
        return tab.slot_control(slot, *pun::ui::track_fx_control_index(EffectType::gate, key));
    };

    // + ADD: GATE is the last type but CHOP (issue #338).
    tap(tab.part(K::slot, 0));
    REQUIRE(tab.tab_ui().mode() == Mode::add);
    tap(tab.part(K::pick, static_cast<int>(pun::ui::track_fx_addable.size()) - 2));
    REQUIRE(engine.track_fx(0).slots[0].type == EffectType::gate);
    CHECK(value(0, GateEffect::key) == static_cast<float>(e::fx_key_dry));

    // The tiles at 220, each dragged to another value.
    for (const auto& [key, param] : std::vector<std::pair<const char*, std::size_t>>{{"thresh", GateEffect::threshold},
                                                                                   {"attack", GateEffect::attack},
                                                                                   {"hold", GateEffect::hold},
                                                                                   {"release", GateEffect::release},
                                                                                   {"range", GateEffect::range}}) {
        INFO(key);
        auto* c = tile(0, key);
        REQUIRE(c != nullptr);
        CHECK(c->getWidth() >= 44);
        const float before = value(0, param);
        drag(*c, -40);
        CHECK(value(0, param) > before);
    }
    CHECK_FALSE(tile(0, "keyhpf")->isVisible());
    CHECK_FALSE(tile(0, "mix")->isVisible());
    REQUIRE(model.set_track_fx_param(0, 0, GateEffect::range, -80.0f));

    // The light, from the engine: on silence the gate is closed.
    auto& light = tab.part(K::gate, 0);
    REQUIRE(light.isShowing());
    CHECK_FALSE(tab.part(K::gate, 1).isVisible()); // an empty slot
    std::vector<float> l(512), r(512);
    float* out[] = {l.data(), r.data()};
    for (int k = 0; k < 40; ++k) {
        engine.render(out, 2, 512);
    }
    frame();
    const auto& tv = model.state().tracks[0];
    CHECK_FALSE(tv.fx_gate_open[0]);
    CHECK(tv.fx_gr_now_db[0] == Approx(80.0f).margin(0.5));
    const int frame_only = lit_pixels(light);
    // Open: the light's half fills.
    (void)pun::ui::fold_event(const_cast<pun::ui::ViewState&>(model.state()),
                              e::Event::make_meter(0, 0.0f, 0.0f, 0, e::MeterEvent::fx_gr(0), true));
    frame();
    CHECK(lit_pixels(light) > 2 * frame_only);

    // KEY: DRY on the tile in the slot's colour; the list has DRY, SELF, the
    // row's tracks (this one dotted), then those not in use.
    auto* key = dynamic_cast<KeyTile*>(tile(0, "key"));
    REQUIRE(key != nullptr);
    CHECK(key->text() == "DRY");
    CHECK(key->name().isEmpty());
    tap(*key);
    REQUIRE(tab.tab_ui().mode() == Mode::key);
    CHECK_FALSE(light.isVisible());
    for (int k = 0; k < 18; ++k) {
        CHECK(tab.part(K::key_option, k).isShowing());
        CHECK(tab.part(K::key_option, k).getWidth() >= 44);
        CHECK(tab.part(K::key_option, k).getHeight() >= 44);
    }
    tap(tab.part(K::key_option, 2)); // T01, this track: dotted, nothing
    CHECK(tab.tab_ui().mode() == Mode::key);
    tap(tab.part(K::key_option, 3)); // T02
    CHECK(tab.tab_ui().mode() == Mode::slots);
    CHECK(value(0, GateEffect::key) == 2.0f);
    CHECK(key->text() == "T02");
    CHECK(key->name() == "SNARE");
    tap(*key);
    tap(tab.part(K::key_option, 1));
    CHECK(value(0, GateEffect::key) == 0.0f);
    CHECK(key->text() == "SELF");
    tap(*key);
    tap(tab.part(K::key_option, 0));
    CHECK(value(0, GateEffect::key) == 17.0f);
    CHECK(key->text() == "DRY");

    // Panel knobs: ON, then the tiles in the order of use; KEY a choice of
    // DRY, SELF and the two other tracks.
    {
        const auto panels = tab.knob_panels();
        REQUIRE(panels.size() == 1);
        const char* names[] = {"on", "thresh", "attack", "hold", "release", "range", "key"};
        REQUIRE(panels[0].controls.size() == std::size(names));
        for (std::size_t k = 0; k < std::size(names); ++k) {
            CHECK(panels[0].controls[k] == std::string("trackfx_fx1_") + names[k]);
        }
        CHECK(panels[0].kinds[6] == pun::ui::KnobControlKind::choice(4));
        const auto a = *pun::ui::parse_track_fx_action("trackfx_fx1_key");
        CHECK(tab.choice_index(a) == 0);
        tab.set_choice(a, 1);
        frame();
        CHECK(value(0, GateEffect::key) == 0.0f);
        tab.set_choice(a, 9); // clamped at the last: T03
        frame();
        CHECK(value(0, GateEffect::key) == 3.0f);
        CHECK(tab.choice_index(a) == 3);
        // A KEY on its own track counts as SELF.
        REQUIRE(model.set_track_fx_param(0, 0, GateEffect::key, 1.0f));
        frame();
        CHECK(tab.choice_index(a) == 1);
        CHECK(key->text() == "SELF");
        REQUIRE(model.set_track_fx_param(0, 0, GateEffect::key, 3.0f));
        frame();
        // Learned: a press steps, wrapping to DRY; HOLD and KEY HPF are values.
        e::AppAction press;
        press.name = "trackfx_fx1_key";
        press.pressed = true;
        tab.perform(a, press);
        frame();
        CHECK(value(0, GateEffect::key) == 17.0f);
        e::AppAction cc;
        cc.continuous = true;
        cc.value = 1.0f;
        cc.name = "trackfx_fx1_hold";
        tab.perform(*pun::ui::parse_track_fx_action(cc.name), cc);
        cc.name = "trackfx_fx1_keyhpf";
        tab.perform(*pun::ui::parse_track_fx_action(cc.name), cc);
        frame();
        CHECK(value(0, GateEffect::hold) == Approx(500.0f));
        CHECK(value(0, GateEffect::key_hpf) == Approx(500.0f));
    }

    // COPY into slot 2, then DUPLICATE slot 2 into slot 3: the same settings.
    REQUIRE(model.set_track_fx_param(0, 0, GateEffect::key, 2.0f));
    frame();
    tab.part_long_pressed(tab.part(K::slot, 0));
    frame();
    REQUIRE(tab.tab_ui().mode() == Mode::edit);
    tap(*tab.edit_strip().action(static_cast<int>(pun::ui::TrackFxEdit::copy)));
    tap(tab.edit_strip().done_button());
    tap(tab.part(K::slot, 1));
    tap(tab.part(K::paste_add));
    REQUIRE(engine.track_fx(0).slots[1].type == EffectType::gate);
    CHECK(engine.track_fx(0).slots[1].params.values == engine.track_fx(0).slots[0].params.values);
    tab.part_long_pressed(tab.part(K::slot, 1));
    frame();
    REQUIRE(tab.tab_ui().mode() == Mode::edit);
    tap(*tab.edit_strip().action(static_cast<int>(pun::ui::TrackFxEdit::duplicate)));
    tap(tab.edit_strip().done_button());
    REQUIRE(engine.track_fx(0).slots[2].type == EffectType::gate);
    CHECK(engine.track_fx(0).slots[2].params.values == engine.track_fx(0).slots[0].params.values);
    CHECK(tab.part(K::gate, 2).isShowing());
    CHECK(dynamic_cast<KeyTile*>(tile(2, "key"))->text() == "T02");

    // 400: KEY HPF, Mix and the picture too; the light stays. KEY HPF
    // dragged to its bottom is OFF. Folded, the light goes.
    tab.setBounds(0, 0, 1096, 400);
    tab.set_height(pun::ui::BottomHeight::grown);
    frame();
    CHECK(tile(0, "keyhpf")->isShowing());
    CHECK(tile(0, "mix")->isShowing());
    CHECK(tab.part(K::picture, 0).isShowing());
    CHECK(light.isShowing());
    drag(*tile(0, "keyhpf"), 400);
    CHECK(value(0, GateEffect::key_hpf) == 20.0f);
    tab.setBounds(0, 0, 1096, 64);
    tab.set_height(pun::ui::BottomHeight::folded);
    frame();
    CHECK_FALSE(light.isVisible());
    CHECK_FALSE(window.hasKeyboardFocus(true));
}
