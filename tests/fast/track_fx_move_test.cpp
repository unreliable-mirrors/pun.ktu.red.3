// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// PICK + ARROWS on the TRACK FX tab (issue #230, ADR 0266), the plain part:
// picking (filled slots only, one at a time, not in SPECTRUM or with a strip
// open), what ends a pick (a tap on its name, its 5 s, the page turning away,
// a strip, VIEW, the slot emptied), the move slot (picked, else the last
// touched), a move's pick, page, flash, note and UNDO (a run of moves of one
// effect, taken back by its neighbour moves), the timers and learning's
// hold, the picked head's parts at 1280 / 1920, the notes, learn names and
// the demo states.

#include <pun/engine/fx_chain.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/track_fx.hpp>

#include <catch2/catch_test_macros.hpp>

#include <tuple>
#include <utility>

using pun::engine::EffectType;
using pun::engine::FxChainStatus;
using pun::ui::Rect;
using pun::ui::TrackFxAction;
using pun::ui::TrackFxUi;
namespace tfx = pun::ui::track_fx;

namespace {

// FILTER, DISTORTION, TREMOLO, LO-FI, AUTOPAN, BITCRUSHER; 7 and 8 empty (n6).
FxChainStatus n6()
{
    FxChainStatus c;
    const EffectType types[] = {EffectType::filter, EffectType::distortion, EffectType::tremolo,
                                EffectType::lofi,   EffectType::autopan,    EffectType::bitcrusher};
    for (std::size_t i = 0; i < 6; ++i) {
        c.slots[i].type = types[i];
        c.slots[i].on = true;
    }
    return c;
}

// The engine's MOVE: a filled slot trades places with its neighbour.
void move(FxChainStatus& c, std::size_t slot, int direction)
{
    REQUIRE(c.slots[slot].type != EffectType::none);
    std::swap(c.slots[slot], c.slots[static_cast<std::size_t>(static_cast<int>(slot) + direction)]);
}

} // namespace

TEST_CASE("track fx move: a tap on a name picks a filled slot, one at a time; what ends a pick", "[ui][track_fx]")
{
    auto chain = n6();
    TrackFxUi ui;
    CHECK_FALSE(ui.picked());
    CHECK_FALSE(ui.move_slot());

    // Filled slots only; a second pick moves the pick; its name again ends it.
    CHECK_FALSE(ui.pick(6, chain, 0.0)); // empty
    CHECK_FALSE(ui.picked());
    CHECK(ui.pick(2, chain, 0.0));
    CHECK(ui.picked() == 2u);
    CHECK(ui.move_slot() == 2u);
    CHECK(ui.pick(1, chain, 100.0));
    CHECK(ui.picked() == 1u);
    CHECK_FALSE(ui.pick(1, chain, 200.0));
    CHECK_FALSE(ui.picked());
    CHECK(ui.last_touched() == 1u); // a move still moves it (the last touched)
    CHECK(ui.move_slot() == 1u);
    ui.touched(4);
    CHECK(ui.move_slot() == 4u);
    CHECK(ui.pick(2, chain, 300.0));
    CHECK(ui.move_slot() == 2u); // the picked one before the last touched
    ui.touched(0);
    CHECK(ui.move_slot() == 2u);

    // 5 s with nothing touched.
    CHECK_FALSE(ui.expire(300.0 + tfx::pick_timeout_ms - 1.0, false));
    CHECK(ui.picked() == 2u);
    CHECK(ui.expire(300.0 + tfx::pick_timeout_ms, false));
    CHECK_FALSE(ui.picked());
    // Learning: it waits, and its time starts again after.
    REQUIRE(ui.pick(2, chain, 10000.0));
    CHECK_FALSE(ui.expire(30000.0, true));
    CHECK(ui.picked() == 2u);
    CHECK_FALSE(ui.expire(30000.0 + tfx::pick_timeout_ms - 1.0, false));
    CHECK(ui.expire(30000.0 + tfx::pick_timeout_ms, false));

    // A page turned away, a strip, VIEW, the slot emptied, end_pick.
    REQUIRE(ui.pick(2, chain, 0.0));
    ui.flip_page();
    ui.validate(chain);
    CHECK_FALSE(ui.picked());
    CHECK(ui.pick(2, chain, 0.0)); // picking turns to its page
    CHECK(ui.page() == 0);
    CHECK(ui.picked() == 2u);
    ui.long_press(2); // the edit strip
    ui.validate(chain);
    CHECK_FALSE(ui.picked());
    CHECK_FALSE(ui.pick(3, chain, 0.0)); // not with a strip open
    ui.back();
    REQUIRE(ui.pick(3, chain, 0.0));
    ui.set_view(TrackFxUi::View::spectrum);
    ui.validate(chain);
    CHECK_FALSE(ui.picked());
    CHECK_FALSE(ui.pick(3, chain, 0.0)); // not in SPECTRUM (the heads there go back to SLOTS)
    ui.set_view(TrackFxUi::View::slots);
    REQUIRE(ui.pick(3, chain, 0.0));
    chain.slots[3].type = EffectType::none; // removed elsewhere
    ui.validate(chain);
    CHECK_FALSE(ui.picked());
    chain = n6();
    REQUIRE(ui.pick(3, chain, 0.0));
    ui.end_pick(); // Esc
    CHECK_FALSE(ui.picked());
    REQUIRE(ui.pick(5, chain, 0.0)); // page 5-8
    CHECK(ui.page() == 1);
    ui.forget_moves(); // another track
    CHECK_FALSE(ui.picked());
    CHECK_FALSE(ui.last_touched());
}

TEST_CASE("track fx move: a move's pick, page, flash, note and UNDO", "[ui][track_fx]")
{
    auto chain = n6();
    TrackFxUi ui;
    double now = 1000.0;
    REQUIRE(ui.pick(3, chain, now)); // LO-FI

    // ▸ across 4 | 5: LO-FI to 5, AUTOPAN to 4; the pick and the page follow.
    move(chain, 3, +1);
    ui.moved_fx(3, +1, chain, 2, now, false);
    CHECK(ui.picked() == 4u);
    CHECK(ui.page() == 1);
    CHECK(ui.move_flash() == 4u);
    CHECK(ui.move_note() == "LO-FI TO SLOT 5 \xc2\xb7 AUTOPAN TO 4 \xc2\xb7 PAGE 5-8");
    CHECK(ui.undo_offered());
    auto undo = ui.undo_move(chain, 2, now);
    REQUIRE(undo);
    CHECK(undo->at == 4);
    CHECK(undo->to == 3);
    CHECK_FALSE(ui.undo_move(chain, 3, now)); // another track's
    ui.validate(chain);
    CHECK(ui.picked() == 4u); // still on the page shown

    // Twice more ▸ within the 5 s: one run (into the holes: they stay).
    now += 1000.0;
    move(chain, 4, +1);
    ui.moved_fx(4, +1, chain, 2, now, false);
    CHECK(ui.move_note() == "LO-FI TO SLOT 6 \xc2\xb7 BITCRUSHER TO 5");
    now += 1000.0;
    move(chain, 5, +1);
    ui.moved_fx(5, +1, chain, 2, now, false);
    CHECK(ui.move_note() == "LO-FI TO SLOT 7");
    CHECK(chain.slots[5].type == EffectType::none); // the hole left behind
    CHECK(ui.picked() == 6u);
    undo = ui.undo_move(chain, 2, now);
    REQUIRE(undo);
    CHECK(undo->at == 6);
    CHECK(undo->to == 3); // where the run began

    // UNDO: back the way it came (the effect's neighbour moves, reversed)
    // gives the chain as it was.
    for (std::size_t at = undo->at; at != undo->to; --at) {
        move(chain, at, -1);
    }
    for (std::size_t i = 0; i < 8; ++i) {
        CHECK(chain.slots[i].type == n6().slots[i].type);
    }
    ui.undone(*undo, chain, now, false);
    CHECK(ui.picked() == 3u);
    CHECK(ui.page() == 0);
    CHECK(ui.move_flash() == 3u);
    CHECK(ui.move_note() == "UNDONE \xc2\xb7 LO-FI BACK TO SLOT 4 \xc2\xb7 PAGE 1-4");
    CHECK_FALSE(ui.undo_offered()); // one step
    CHECK_FALSE(ui.undo_move(chain, 2, now));

    // The timers: the flash 1.2 s, the pick 5 s after the last move, the
    // note 2.5 s after UNDO (5 s after a move).
    CHECK(ui.expire(now + tfx::move_flash_ms, false));
    CHECK_FALSE(ui.move_flash());
    CHECK(ui.expire(now + tfx::undone_note_ms, false));
    CHECK(ui.move_note().empty());
    CHECK(ui.picked() == 3u);
    CHECK(ui.expire(now + tfx::pick_timeout_ms, false));
    CHECK_FALSE(ui.picked());

    // A learned move of the last touched (nothing picked), at 64: no page in
    // the note; the page still follows for when it unfolds.
    chain = n6();
    TrackFxUi folded;
    folded.touched(3);
    move(chain, 3, +1);
    folded.moved_fx(3, +1, chain, 0, 0.0, true);
    CHECK_FALSE(folded.picked());
    CHECK(folded.last_touched() == 4u);
    CHECK(folded.move_note() == "LO-FI TO SLOT 5 \xc2\xb7 AUTOPAN TO 4");
    CHECK(folded.page() == 1);
    // UNDO is gone 5 s after the move, and with it the note.
    CHECK(folded.undo_move(chain, 0, tfx::move_undo_ms - 1.0));
    CHECK_FALSE(folded.undo_move(chain, 0, tfx::move_undo_ms));
    CHECK(folded.expire(tfx::move_undo_ms, false));
    CHECK_FALSE(folded.undo_offered());
    CHECK(folded.move_note().empty());

    // A move and back again: nothing to undo; a new run after another effect.
    chain = n6();
    TrackFxUi back;
    back.touched(1);
    move(chain, 1, +1);
    back.moved_fx(1, +1, chain, 0, 0.0, false);
    move(chain, 2, -1);
    back.moved_fx(2, -1, chain, 0, 10.0, false);
    CHECK_FALSE(back.undo_offered());
    CHECK(back.move_note() == "DISTORTION TO SLOT 2 \xc2\xb7 TREMOLO TO 3");
    move(chain, 4, -1);
    back.moved_fx(4, -1, chain, 0, 20.0, false);
    auto u = back.undo_move(chain, 0, 20.0);
    REQUIRE(u);
    CHECK(u->at == 3);
    CHECK(u->to == 4);
    // The chain changed under it (the effect replaced): no UNDO.
    chain.slots[3].type = EffectType::reverb;
    CHECK_FALSE(back.undo_move(chain, 0, 20.0));
    back.validate(chain);
    CHECK_FALSE(back.undo_offered());

    // In SPECTRUM the page stays (all 8 heads show).
    chain = n6();
    TrackFxUi spec;
    spec.set_view(TrackFxUi::View::spectrum);
    spec.touched(3);
    move(chain, 3, +1);
    spec.moved_fx(3, +1, chain, 0, 0.0, false);
    CHECK(spec.page() == 0);
    CHECK(spec.view() == TrackFxUi::View::spectrum);
    CHECK(spec.move_note() == "LO-FI TO SLOT 5 \xc2\xb7 AUTOPAN TO 4");
}

TEST_CASE("track fx move: the picked head's arrows at 1280 / 1920, the ends, learn names, demos", "[ui][track_fx]")
{
    // 1280: a 141 px slot fits ◂ DLY ▸ (44 + 4 + 45 + 4 + 44).
    auto h = pun::ui::layout_track_fx_pick_head(Rect{100, 8, 141, 44});
    CHECK(h.left == Rect{100, 8, 44, 44});
    CHECK(h.right == Rect{197, 8, 44, 44});
    CHECK(h.name == Rect{148, 8, 45, 44});
    // 1920: 256 px, the name 156 px between them, 6 px apart.
    h = pun::ui::layout_track_fx_pick_head(Rect{0, 0, 256, 44});
    CHECK(h.left.w == 44);
    CHECK(h.right.x == 212);
    CHECK(h.name == Rect{50, 0, 156, 44});
    CHECK_FALSE(pun::ui::track_fx_can_move(0, -1)); // dotted: no wrap
    CHECK(pun::ui::track_fx_can_move(0, +1));
    CHECK(pun::ui::track_fx_can_move(7, -1));
    CHECK_FALSE(pun::ui::track_fx_can_move(7, +1));

    // The notes.
    auto chain = n6();
    CHECK(pun::ui::track_fx_move_note(chain, 5, 6, false).empty()); // nothing landed there
    std::swap(chain.slots[5], chain.slots[6]);
    CHECK(pun::ui::track_fx_move_note(chain, 5, 6, false) == "BITCRUSHER TO SLOT 7");
    CHECK(pun::ui::track_fx_undo_note(chain, 6, false) == "UNDONE \xc2\xb7 BITCRUSHER BACK TO SLOT 7");

    // Learn: the tab's, never pinned; presses; known words.
    using K = TrackFxAction::Kind;
    TrackFxAction pick{K::fx_pick};
    pick.slot = 2;
    CHECK(pun::ui::track_fx_action_name(pick) == "trackfx_fx3_pick");
    CHECK(pun::ui::parse_track_fx_action("trackfx_fx3_pick") == pick);
    CHECK(pun::ui::parse_track_fx_action("trackfx_fx8_pick")->slot == 7);
    CHECK_FALSE(pun::ui::parse_track_fx_action("trackfx_fx9_pick"));
    CHECK_FALSE(pun::ui::parse_track_fx_action("trackfx_t03_fx1_pick"));
    for (const auto& [kind, name, words] :
         {std::tuple{K::move_left, "trackfx_move_left", "TRACK FX MOVE LEFT"},
          std::tuple{K::move_right, "trackfx_move_right", "TRACK FX MOVE RIGHT"},
          std::tuple{K::move_undo, "trackfx_move_undo", "TRACK FX MOVE UNDO"},
          std::tuple{K::fx_pick, "trackfx_fx3_pick", "TRACK FX SLOT 3 PICK"}}) {
        TrackFxAction a{kind};
        a.slot = 2;
        CHECK(pun::ui::track_fx_action_name(a) == name);
        a.track = 4; // never pinned
        CHECK(pun::ui::track_fx_action_name(a) == name);
        const auto parsed = pun::ui::parse_track_fx_action(name);
        REQUIRE(parsed);
        CHECK(parsed->kind == kind);
        CHECK_FALSE(parsed->track);
        CHECK_FALSE(pun::ui::is_track_fx_value_action(name));
        CHECK(pun::ui::app_action_words(name).known);
        CHECK(pun::ui::app_action_words(name).text == words);
    }

    // The demos.
    const auto d = pun::ui::parse_track_fx_demo("pick");
    REQUIRE(d);
    CHECK(d->pick == 2u);
    CHECK(d->pick_moves == 0);
    CHECK(d->fx.size() == 6);
    const auto m = pun::ui::parse_track_fx_demo("pickmove");
    REQUIRE(m);
    CHECK(m->pick == 3u);
    CHECK(m->pick_moves == 1);
    CHECK_FALSE(pun::ui::parse_track_fx_demo("n6")->pick);
}
