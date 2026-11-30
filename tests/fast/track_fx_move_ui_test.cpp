// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// PICK + ARROWS on the TRACK FX tab (issue #230, ADR 0266) through a real
// window's peer and the engine: a tap on a slot's name picks it (◂ ▸ in its
// head, its tiles dim and take no touches, a lavender frame), the arrows
// move it with the engine's MOVE (the dotted ends do nothing), the page
// follows across 4 | 5, the flash and the note, UNDO MOVE takes a run of
// moves back; the pick ends on its name, Esc, 5 s, a long press (the edit
// strip), assign mode and another track; learned picks, moves (the last
// touched slot without a pick) and UNDO; at 64 a learned move flashes the
// folded head and the note shows; in SPECTRUM the heads don't pick, a learned
// pick goes back to SLOTS; learning, a tap on a name picks it so the arrows
// and UNDO MOVE are targets.

#include "TrackFx.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

using pun::app::TfxPart;
using pun::app::TrackFxComponent;
using pun::engine::EffectType;
using K = TfxPart::Kind;
using Mode = pun::ui::TrackFxUi::Mode;

TEST_CASE("track fx ui: pick and arrows move an effect through the engine; the page, flash, note, UNDO, learn",
          "[ui][track_fx][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });

    // n6 on track 1: FILTER, DISTORTION, TREMOLO, LO-FI, AUTOPAN, BITCRUSHER.
    const EffectType types[] = {EffectType::filter, EffectType::distortion, EffectType::tremolo,
                                EffectType::lofi,   EffectType::autopan,    EffectType::bitcrusher};
    for (std::size_t i = 0; i < 6; ++i) {
        REQUIRE(model.set_track_fx(0, i, types[i]));
    }
    const auto chain = [&] { return engine.track_fx(0); };
    const auto is_n6 = [&] {
        for (std::size_t i = 0; i < 6; ++i) {
            if (chain().slots[i].type != types[i]) {
                return false;
            }
        }
        return chain().slots[6].type == EffectType::none && chain().slots[7].type == EffectType::none;
    };

    // The 1280 bottom row at 220.
    juce::Component window;
    TrackFxComponent tab(model);
    window.setSize(1096, 220);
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
    const auto frames = [&](int n) {
        for (int k = 0; k < n; ++k) {
            frame();
        }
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
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto tap = [&](juce::Component& c) { click(c, c.getLocalBounds().getCentre()); };
    const auto head = [&](int slot) -> TfxPart& { return tab.part(K::slot, slot); };
    const auto name = [&](int slot) { click(head(slot), {head(slot).getWidth() / 2, 22}); };
    const auto left = [&](int slot) { click(head(slot), {22, 22}); };
    const auto right = [&](int slot) { click(head(slot), {head(slot).getWidth() - 22, 22}); };
    const auto picked = [&] { return tab.tab_ui().picked(); };
    const auto press = [&](const char* action) {
        pun::engine::AppAction a;
        a.name = action;
        a.pressed = true;
        tab.perform(*pun::ui::parse_track_fx_action(a.name), a);
        frame();
    };
    const auto intercepts = [](juce::Component& c) {
        bool self = false;
        bool children = false;
        c.getInterceptsMouseClicks(self, children);
        return self;
    };

    // A tap on TREMOLO's name picks slot 3: ◂ ▸ in its head (the ON square
    // goes: a tap there doesn't turn it off), its tiles dim and take no
    // touches, the lavender frame round the slot.
    REQUIRE(head(2).getWidth() == 141);
    name(2);
    REQUIRE(picked() == 2u);
    CHECK(tab.pick_frame() == head(2).getBounds().withHeight(tab.tab_layout().slots[2].h).expanded(3)); // in the gap round it
    auto* depth = tab.slot_control(2, 0);
    REQUIRE(depth != nullptr);
    CHECK_FALSE(intercepts(*depth));
    CHECK(intercepts(*tab.slot_control(1, 0)));
    CHECK(chain().slots[2].on);
    // A tap on another name moves the pick; its name again ends it; an
    // empty slot can't be picked (it is + ADD).
    name(1);
    CHECK(picked() == 1u);
    CHECK(intercepts(*depth));
    name(1);
    CHECK_FALSE(picked());
    CHECK(tab.pick_frame().isEmpty());

    // Slot 1's ◂ is dotted: nothing moves, no note.
    name(0);
    REQUIRE(picked() == 0u);
    left(0);
    CHECK(is_n6());
    CHECK(picked() == 0u);
    CHECK_FALSE(tab.part(K::move_note).isVisible());

    // LO-FI picked in slot 4, ▸: to 5 with AUTOPAN to 4; the page follows to
    // 5-8, the pick too; the flash, the note and UNDO MOVE.
    name(3);
    REQUIRE(picked() == 3u);
    right(3);
    CHECK(chain().slots[4].type == EffectType::lofi);
    CHECK(chain().slots[3].type == EffectType::autopan);
    CHECK(tab.tab_ui().page() == 1);
    CHECK(picked() == 4u);
    CHECK(head(4).isShowing());
    CHECK_FALSE(head(3).isShowing()); // in the peek now
    CHECK(tab.move_flash_frame() == juce::Rectangle<int>(tab.tab_layout().slots[4].x, tab.tab_layout().slots[4].y,
                                                         tab.tab_layout().slots[4].w, tab.tab_layout().slots[4].h)
                                       .expanded(3));
    CHECK(tab.tab_ui().move_note() == "LO-FI TO SLOT 5 \xc2\xb7 AUTOPAN TO 4 \xc2\xb7 PAGE 5-8");
    REQUIRE(tab.part(K::move_note).isShowing());
    REQUIRE(tab.part(K::move_undo).isShowing());
    CHECK(tab.part(K::move_note).getBottom() == 210);
    CHECK(tab.part(K::move_undo).getHeight() == 44);
    // ▸ twice more: into the holes (they stay); one run.
    right(4);
    right(5);
    CHECK(chain().slots[6].type == EffectType::lofi);
    CHECK(chain().slots[4].type == EffectType::bitcrusher);
    CHECK(chain().slots[5].type == EffectType::none);
    CHECK(tab.tab_ui().move_note() == "LO-FI TO SLOT 7");
    // Slot 8: ▸ dotted at the end.
    right(6);
    CHECK(chain().slots[7].type == EffectType::lofi);
    right(7);
    CHECK(chain().slots[7].type == EffectType::lofi);
    // The flash goes after 1.2 s.
    frames(61);
    CHECK(tab.move_flash_frame().isEmpty());
    // UNDO MOVE: the run back the way it came, as it was; page 1-4 again.
    tap(tab.part(K::move_undo));
    CHECK(is_n6());
    CHECK(tab.tab_ui().page() == 0);
    CHECK(picked() == 3u);
    CHECK(tab.tab_ui().move_note() == "UNDONE \xc2\xb7 LO-FI BACK TO SLOT 4 \xc2\xb7 PAGE 1-4");
    CHECK_FALSE(tab.part(K::move_undo).isVisible()); // one step
    // 5 s untouched: the pick ends (the note went after 2.5 s).
    frames(126);
    CHECK_FALSE(tab.part(K::move_note).isVisible());
    CHECK(picked() == 3u);
    frames(122);
    CHECK(picked() == 3u);
    frames(2);
    CHECK_FALSE(picked());
    CHECK_FALSE(tab.part(K::move_note).isVisible());

    // Esc ends a pick; a long press (right-click) opens the edit strip, and
    // the pick ends.
    name(2);
    REQUIRE(picked() == 2u);
    CHECK(tab.escape());
    frame();
    CHECK_FALSE(picked());
    CHECK_FALSE(tab.escape());
    name(2);
    REQUIRE(picked() == 2u);
    {
        const auto p = window.getLocalPoint(&head(2), juce::Point<int>(70, 22));
        mouse(p, juce::ModifierKeys(juce::ModifierKeys::rightButtonModifier | juce::ModifierKeys::popupMenuClickModifier));
        mouse(p, juce::ModifierKeys());
        frame();
    }
    CHECK(tab.tab_ui().mode() == Mode::edit);
    CHECK_FALSE(picked());
    tap(tab.edit_strip().done_button());
    REQUIRE(tab.tab_ui().mode() == Mode::slots);

    // Learned: trackfx_fx2_pick picks; trackfx_move_right moves it; UNDO.
    press("trackfx_fx2_pick");
    CHECK(picked() == 1u);
    press("trackfx_move_right");
    CHECK(chain().slots[2].type == EffectType::distortion);
    CHECK(picked() == 2u);
    press("trackfx_move_undo");
    CHECK(is_n6());
    press("trackfx_fx2_pick"); // again: the pick ends
    CHECK_FALSE(picked());
    // Without a pick: the last slot touched (TREMOLO's ON, twice).
    left(2);
    left(2);
    REQUIRE(chain().slots[2].on);
    CHECK(tab.tab_ui().last_touched() == 2u);
    press("trackfx_move_left");
    CHECK(chain().slots[1].type == EffectType::tremolo);
    CHECK(tab.move_flash_frame().getX() == tab.tab_layout().slots[1].x - 3);
    press("trackfx_move_undo");
    CHECK(is_n6());

    // Assign mode: the pick ends and none starts.
    name(2);
    REQUIRE(picked() == 2u);
    tab.set_assigning(true);
    frame();
    CHECK_FALSE(picked());
    name(2);
    CHECK_FALSE(picked());
    press("trackfx_fx3_pick");
    CHECK_FALSE(picked());
    tab.set_assigning(false);

    // Another track: the pick and the last touched are the other track's.
    name(2);
    REQUIRE(picked() == 2u);
    REQUIRE(model.select_track(1));
    frame();
    CHECK_FALSE(picked());
    CHECK_FALSE(tab.tab_ui().last_touched());
    press("trackfx_move_right"); // nothing to move on track 2
    REQUIRE(model.select_track(0));
    frame();
    CHECK(is_n6());

    // SPECTRUM: the heads above it don't pick (at 1280 each is its ON); a
    // learned pick goes back to SLOTS on the slot's page and picks.
    tap(tab.part(K::view));
    REQUIRE(tab.tab_ui().view() == pun::ui::TrackFxUi::View::spectrum);
    tap(tab.part(K::spec_head, 5));
    CHECK_FALSE(picked());
    tap(tab.part(K::spec_head, 5));
    REQUIRE(chain().slots[5].on);
    press("trackfx_fx6_pick");
    CHECK(tab.tab_ui().view() == pun::ui::TrackFxUi::View::slots);
    CHECK(tab.tab_ui().page() == 1);
    CHECK(picked() == 5u);
    // VIEW ends the pick; a learned move in SPECTRUM: the head above the
    // spectrum flashes, the page stays.
    tap(tab.part(K::view));
    CHECK_FALSE(picked());
    press("trackfx_move_left"); // BITCRUSHER, the last touched
    CHECK(chain().slots[4].type == EffectType::bitcrusher);
    CHECK(tab.tab_ui().view() == pun::ui::TrackFxUi::View::spectrum);
    CHECK(tab.move_flash_frame() == tab.part(K::spec_head, 4).getBounds());
    CHECK(tab.part(K::move_note).isShowing());
    press("trackfx_move_undo");
    CHECK(is_n6());
    tap(tab.part(K::view));
    REQUIRE(tab.tab_ui().view() == pun::ui::TrackFxUi::View::slots);
    CHECK(tab.tab_ui().page() == 1); // where the learned pick turned it
    tap(tab.part(K::page));
    frames(130);

    // Folded (64): no pick on screen (a tap on a name unfolds); a learned
    // pick makes it the slot a move moves and flashes its head; the move
    // flashes, the note shows.
    tab.set_height(pun::ui::BottomHeight::folded);
    tab.setSize(1096, 64);
    frame();
    press("trackfx_fx3_pick");
    CHECK_FALSE(picked());
    CHECK(tab.tab_ui().last_touched() == 2u);
    CHECK(tab.move_flash_frame() == head(2).getBounds());
    press("trackfx_move_right");
    CHECK(chain().slots[3].type == EffectType::tremolo);
    CHECK(tab.move_flash_frame() == head(3).getBounds());
    REQUIRE(tab.part(K::move_note).isShowing());
    CHECK(tab.part(K::move_note).getY() == 10);
    CHECK(tab.tab_ui().move_note() == "TREMOLO TO SLOT 4 \xc2\xb7 LO-FI TO 3");
    tap(tab.part(K::move_undo));
    CHECK(is_n6());
    tab.set_height(pun::ui::BottomHeight::normal);
    tab.setSize(1096, 220);
    frames(130);

    // MIDI learn: a name is trackfx_fx3_pick and picks it (silent), so the
    // arrows are targets; the pick waits; UNDO MOVE shows as a target.
    pun::ui::LearnSession learn;
    tab.set_learn(&learn);
    learn.start();
    frame();
    name(2);
    CHECK(learn.target() == "trackfx_fx3_pick");
    REQUIRE(picked() == 2u);
    left(2);
    CHECK(learn.target() == "trackfx_move_left");
    right(2);
    CHECK(learn.target() == "trackfx_move_right");
    CHECK(is_n6()); // learning: nothing moved
    REQUIRE(tab.part(K::move_undo).isShowing());
    tap(tab.part(K::move_undo));
    CHECK(learn.target() == "trackfx_move_undo");
    frames(400); // 8 s: the pick waits
    CHECK(picked() == 2u);
    learn.stop();
    frame();
    frames(251);
    CHECK_FALSE(picked());
    CHECK(is_n6());
}
