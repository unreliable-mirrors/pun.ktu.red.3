// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// COMP in the TRACK FX tab (issue #257; ADR 0300, 0301) through a real
// window's peer: picked from + ADD (drawn in the dynamics grey), its 3 x 2
// tiles at 220 and 400 (Thresh dragged, KEY HPF down to OFF); the KEY tile's
// list (SELF and the TRACKS row's tracks with their names and colours, this
// track and those not in use dotted) sets the KEY by the engine track; CANCEL
// and Esc close it, folding too; the GR live on the head; the panel knobs
// with KEY a choice of SELF and the other tracks, a learned press stepping
// it; COPY / PASTE keeps the KEY; the KEY follows the row's order; the key
// track deleted (#256) puts the tile back to SELF.

#include "Theme.h"
#include "TrackFx.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/comp_effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>

using Catch::Approx;
using pun::app::KeyTile;
using pun::app::TfxPart;
using pun::app::TrackFxComponent;
using pun::engine::CompEffect;
using pun::engine::EffectType;
using K = TfxPart::Kind;
using Mode = pun::ui::TrackFxUi::Mode;
namespace e = pun::engine;

namespace {

bool same_image(const juce::Image& a, const juce::Image& b)
{
    if (a.getWidth() != b.getWidth() || a.getHeight() != b.getHeight()) {
        return false;
    }
    for (int y = 0; y < a.getHeight(); ++y) {
        for (int x = 0; x < a.getWidth(); ++x) {
            if (a.getPixelAt(x, y) != b.getPixelAt(x, y)) {
                return false;
            }
        }
    }
    return true;
}

} // namespace

TEST_CASE("track fx ui: COMP from + ADD, its tiles, the KEY list by the TRACKS row, GR on the head, panel knobs, "
          "copy / paste keeps the KEY",
          "[ui][track_fx][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });

    // The TRACKS row: engine tracks 0..3, 0 is KICK_4, then engine 2 moved
    // before 1 (the row: 0, 2, 1, 3). The tab is engine track 0's.
    pun::ui::TrackList row(pun::ui::max_tracks, 4);
    row.rename(0, "KICK_4");
    row.rename(2, "PAD_IN");
    REQUIRE(row.move(2, -1));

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
    const auto tap = [&](juce::Component& c) {
        REQUIRE(c.isShowing());
        CHECK_FALSE(c.getWantsKeyboardFocus());
        const auto p = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto drag = [&](juce::Component& c, int dy) {
        REQUIRE(c.isShowing());
        const auto from = window.getLocalPoint(&c, c.getLocalBounds().getCentre());
        mouse(from, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        for (int k = 1; k <= 10; ++k) {
            mouse(from + juce::Point<int>(0, dy * k / 10), juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
            frame();
        }
        mouse(from + juce::Point<int>(0, dy), juce::ModifierKeys());
        frame();
    };
    const auto chain = [&] { return engine.track_fx(0); };
    const auto ctl = [](const char* key) { return *pun::ui::track_fx_control_index(EffectType::comp, key); };

    // + ADD on slot 1: COMP, last, picked; on, its Mix 100%, KEY SELF.
    tap(tab.part(K::slot, 0));
    REQUIRE(tab.tab_ui().mode() == Mode::add);
    auto& pick = tab.part(K::pick, 9);
    CHECK(pick.getRight() <= tab.part(K::cancel).getX());
    CHECK(pick.getWidth() >= 44);
    tap(pick);
    REQUIRE(chain().slots[0].type == EffectType::comp);
    CHECK(chain().slots[0].on);
    CHECK(chain().slots[0].mix == 1.0f);
    CHECK(chain().slots[0].params.values[CompEffect::key] == 0.0f);
    CHECK(tab.tab_ui().mode() == Mode::slots);

    // The tiles at 220: THRESH RATIO KEY over ATTACK RELEASE MIX; Makeup,
    // Knee and KEY HPF wait for 400.
    for (const auto* k : {"thresh", "ratio", "key", "attack", "release", "mix"}) {
        INFO(k);
        auto* c = tab.slot_control(0, ctl(k));
        REQUIRE(c != nullptr);
        CHECK(c->isShowing());
        CHECK(c->getWidth() >= 44);
    }
    for (const auto* k : {"makeup", "knee", "keyhpf"}) {
        CHECK_FALSE(tab.slot_control(0, ctl(k))->isVisible());
    }
    // Thresh dragged down: lower.
    drag(*tab.slot_control(0, ctl("thresh")), 60);
    CHECK(chain().slots[0].params.values[CompEffect::thresh] < -20.0f);

    // KEY: SELF on the tile.
    auto* key = dynamic_cast<KeyTile*>(tab.slot_control(0, ctl("key")));
    REQUIRE(key != nullptr);
    CHECK(key->text() == "SELF");
    CHECK(key->name().isEmpty());

    // A tap opens the list: SELF, the row's tracks in its order with their
    // names (this track dotted), the rest not in use; the slots and the end hide.
    tap(*key);
    REQUIRE(tab.tab_ui().mode() == Mode::key);
    CHECK(tab.tab_ui().strip_slot() == 0);
    CHECK(tab.part(K::key_title).isShowing());
    CHECK(tab.part(K::cancel).isShowing());
    for (int k = 0; k <= 16; ++k) {
        auto& o = tab.part(K::key_option, k);
        CHECK(o.isShowing());
        CHECK(o.getWidth() >= 44);
        CHECK(o.getHeight() >= 44);
    }
    CHECK_FALSE(key->isShowing());
    CHECK_FALSE(tab.part(K::strip_head, 0).isVisible());
    CHECK(tab.part(K::strip_text, 0).isShowing()); // the hint
    const auto options = pun::ui::fx_key_options(EffectType::comp, row, 0);
    CHECK(options[1].state == pun::ui::FxKeyOption::State::own); // T01: this track
    CHECK(options[2].key == 3);                                     // T02: engine track 2
    // This track (dotted) does nothing; T02 sets KEY to engine track 2 (+1).
    tap(tab.part(K::key_option, 1));
    CHECK(tab.tab_ui().mode() == Mode::key);
    CHECK(chain().slots[0].params.values[CompEffect::key] == 0.0f);
    tap(tab.part(K::key_option, 16)); // not in use
    CHECK(tab.tab_ui().mode() == Mode::key);
    tap(tab.part(K::key_option, 2));
    CHECK(tab.tab_ui().mode() == Mode::slots);
    CHECK(chain().slots[0].params.values[CompEffect::key] == 3.0f);
    CHECK(key->text() == "T02");
    CHECK(key->name() == "PAD_IN");
    CHECK(key->key_colour() == pun::app::theme::track_colour(row.colour(2)));
    // CANCEL and Esc close it, the KEY kept.
    tap(*key);
    REQUIRE(tab.tab_ui().mode() == Mode::key);
    tap(tab.part(K::cancel));
    CHECK(tab.tab_ui().mode() == Mode::slots);
    tap(*key);
    REQUIRE(tab.tab_ui().mode() == Mode::key);
    CHECK(tab.escape());
    CHECK(tab.tab_ui().mode() == Mode::slots);
    CHECK(chain().slots[0].params.values[CompEffect::key] == 3.0f);
    // SELF again from the list.
    tap(*key);
    tap(tab.part(K::key_option, 0));
    CHECK(chain().slots[0].params.values[CompEffect::key] == 0.0f);
    CHECK(key->text() == "SELF");

    // The GR on the head, live: the head redraws as it moves.
    auto& head = tab.part(K::slot, 0);
    const auto still = head.createComponentSnapshot(head.getLocalBounds());
    auto& tv = const_cast<pun::ui::ViewState&>(model.state()).tracks[0];
    tv.fx_gr_db[0] = 6.5f;
    frame();
    const auto reducing = head.createComponentSnapshot(head.getLocalBounds());
    CHECK_FALSE(same_image(still, reducing));
    tv.fx_gr_db[0] = 0.0f;
    frame();
    CHECK(same_image(still, head.createComponentSnapshot(head.getLocalBounds())));

    // Panel knobs: ON, then the tiles in reading order with KEY a choice of
    // SELF and the row's other tracks (3); stepping it sets the KEY.
    {
        const auto panels = tab.knob_panels();
        REQUIRE(panels.size() == 1);
        const auto& p = panels[0];
        REQUIRE(p.controls.size() == 7);
        CHECK(p.controls[0] == "trackfx_fx1_on");
        CHECK(p.controls[1] == "trackfx_fx1_thresh");
        CHECK(p.controls[2] == "trackfx_fx1_ratio");
        CHECK(p.controls[3] == "trackfx_fx1_key");
        CHECK(p.kinds[3] == pun::ui::KnobControlKind::choice(4));
        CHECK(p.controls[4] == "trackfx_fx1_attack");
        CHECK(p.controls[6] == "trackfx_fx1_mix");
        CHECK(p.kinds[1] == pun::ui::KnobControlKind{});
        const auto a = *pun::ui::parse_track_fx_action("trackfx_fx1_key");
        CHECK(tab.choice_index(a) == 0);
        tab.set_choice(a, 1); // the row's first other track: T02 (engine 2)
        frame();
        CHECK(chain().slots[0].params.values[CompEffect::key] == 3.0f);
        CHECK(tab.choice_index(a) == 1);
        tab.set_choice(a, 3); // T04 (engine 3)
        frame();
        CHECK(chain().slots[0].params.values[CompEffect::key] == 4.0f);
        tab.set_choice(a, 9); // clamped at the last
        frame();
        CHECK(chain().slots[0].params.values[CompEffect::key] == 4.0f);
        CHECK(tab.key_choices() == std::vector<int>{0, 3, 2, 4});
    }
    // A learned press steps it, wrapping to SELF.
    {
        e::AppAction press;
        press.name = "trackfx_fx1_key";
        press.pressed = true;
        tab.perform(*pun::ui::parse_track_fx_action(press.name), press);
        frame();
        CHECK(chain().slots[0].params.values[CompEffect::key] == 0.0f);
        tab.perform(*pun::ui::parse_track_fx_action(press.name), press);
        frame();
        CHECK(chain().slots[0].params.values[CompEffect::key] == 3.0f);
        // KEY HPF learned as a value.
        e::AppAction cc;
        cc.name = "trackfx_fx1_keyhpf";
        cc.continuous = true;
        cc.value = 1.0f;
        tab.perform(*pun::ui::parse_track_fx_action(cc.name), cc);
        frame();
        CHECK(chain().slots[0].params.values[CompEffect::key_hpf] == Approx(500.0f));
    }
    // The row reordered: the tile names the track by its new number.
    REQUIRE(row.move(1, -1)); // the row: 2, 0, 1, 3
    frame();
    CHECK(key->text() == "T01");
    CHECK(key->name() == "PAD_IN");

    // COPY / PASTE keeps the KEY: + ADD on slot 2 offers PASTE COMP.
    REQUIRE(tab.part(K::slot, 0).isShowing());
    tab.part_long_pressed(tab.part(K::slot, 0));
    frame();
    REQUIRE(tab.tab_ui().mode() == Mode::edit);
    tap(*tab.edit_strip().action(static_cast<int>(pun::ui::TrackFxEdit::copy)));
    REQUIRE(tab.clipboard());
    CHECK(tab.clipboard()->settings.params.values[CompEffect::key] == 3.0f);
    tap(tab.edit_strip().done_button());
    tap(tab.part(K::slot, 1));
    REQUIRE(tab.tab_ui().mode() == Mode::add);
    tap(tab.part(K::paste_add));
    REQUIRE(chain().slots[1].type == EffectType::comp);
    CHECK(chain().slots[1].params.values[CompEffect::key] == 3.0f);
    CHECK(chain().slots[1].params.values[CompEffect::key_hpf] == Approx(500.0f));

    // 400: Makeup, Knee and KEY HPF; KEY HPF dragged to its bottom is OFF.
    tab.setBounds(0, 0, 1096, 400);
    tab.set_height(pun::ui::BottomHeight::grown);
    frame();
    for (const auto* k : {"makeup", "knee", "keyhpf"}) {
        INFO(k);
        CHECK(tab.slot_control(0, ctl(k))->isShowing());
    }
    CHECK(tab.part(K::picture, 0).isShowing());
    drag(*tab.slot_control(0, ctl("keyhpf")), 400);
    CHECK(chain().slots[0].params.values[CompEffect::key_hpf] == CompEffect::hpf_off_hz);
    // The list at 400 too; folding closes it.
    tap(*dynamic_cast<KeyTile*>(tab.slot_control(0, ctl("key"))));
    REQUIRE(tab.tab_ui().mode() == Mode::key);
    CHECK(tab.part(K::key_option, 16).isShowing());
    tab.setBounds(0, 0, 1096, 64);
    tab.set_height(pun::ui::BottomHeight::folded);
    frame();
    CHECK(tab.tab_ui().mode() == Mode::slots);
    CHECK_FALSE(tab.part(K::key_option, 0).isVisible());

    // A COMP replaced while its list is open: the list closes.
    tab.setBounds(0, 0, 1096, 220);
    tab.set_height(pun::ui::BottomHeight::normal);
    frame();
    // The key track deleted (Engine::reset_track sets KEYs on it back to
    // SELF, #256): the tile and the head follow at the next frame.
    REQUIRE(chain().slots[0].params.values[CompEffect::key] == 3.0f);
    REQUIRE(engine.reset_track(2));
    frame();
    CHECK(chain().slots[0].params.values[CompEffect::key] == 0.0f);
    CHECK(chain().slots[1].params.values[CompEffect::key] == 0.0f);
    CHECK(dynamic_cast<KeyTile*>(tab.slot_control(0, ctl("key")))->text() == "SELF");
    CHECK(model.track_fx().chain.slots[0].params.values[CompEffect::key] == 0.0f);
    REQUIRE(model.set_track_fx_param(0, 1, CompEffect::key, 4.0f)); // T04 (engine 3) again for the rest
    frame();
    tap(*dynamic_cast<KeyTile*>(tab.slot_control(1, ctl("key"))));
    REQUIRE(tab.tab_ui().mode() == Mode::key);
    REQUIRE(model.set_track_fx(0, 1, EffectType::eq));
    frame();
    CHECK(tab.tab_ui().mode() == Mode::slots);
    CHECK_FALSE(window.hasKeyboardFocus(true));
}
