// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// COPY / PASTE an effect (issue #231; ADR 0268, 0270, 0271), the plain part:
// through the view model and a real engine (no window), COPY takes a slot's
// settings and the assignments pinned to it (not SEL ones, not another
// slot's); PASTE into an empty slot of another track and over an effect
// (whose assignments go), the clip's assignments re-aimed at the paste slot
// while the bank has room (the rest counted); UNDO puts the replaced effect
// back with its assignments and removes the pasted ones (or empties the
// slot); the clip survives a set load. Then the notes, TrackFxUi's note box
// and paste UNDO (one step with the moves), the picked slot's COPY / PASTE
// buttons, + ADD's PASTE, the edit strip's COPY / PASTE, learn names, demos.

#include <pun/engine/delay_effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/ui/fx_clipboard.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/track_fx.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <tuple>
#include <vector>

using pun::engine::DelayEffect;
using pun::engine::EffectType;
using pun::engine::FxChainStatus;
using pun::engine::ModAssignment;
using pun::engine::ModDomain;
using pun::ui::Rect;
using pun::ui::TrackFxClipOps;
using pun::ui::TrackFxEdit;
using pun::ui::TrackFxUi;
namespace tfx = pun::ui::track_fx;
namespace e = pun::engine;

namespace {

ModAssignment mod(std::size_t m, std::size_t track, std::size_t slot, std::size_t param, float to,
                  bool sel = false)
{
    ModAssignment a;
    a.modulator = static_cast<std::uint8_t>(m);
    a.target = e::track_fx_address(track, slot, param);
    a.from = 0.0f;
    a.to = to;
    a.follow_selected = sel;
    return a;
}

bool has(const pun::ui::ViewModel& model, const ModAssignment& a)
{
    const auto& list = model.modulators().list;
    return std::find(list.begin(), list.end(), a) != list.end();
}

std::size_t on_slot(const pun::ui::ViewModel& model, std::size_t track, std::size_t slot)
{
    return pun::ui::slot_assignments(model.modulators().list, ModDomain::track_fx, track, slot).size();
}

} // namespace

TEST_CASE("track fx copy: COPY takes settings and pinned assignments; PASTE re-aims them; UNDO; a set load",
          "[ui][track_fx]")
{
    e::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    for (std::size_t m = 0; m < 3; ++m) {
        REQUIRE(model.set_modulator(m, e::default_modulator_settings(e::ModType::lfo)));
    }

    // T01 slot 2: a DELAY, OFF, FB 60%, Mix 40%; M1 on its Feedback, M2 on
    // its Mix; M3 on slot 1 (another slot) and a SEL M1 on slot 2 (follows
    // the selected track: not the effect's).
    REQUIRE(model.set_track_fx(0, 0, EffectType::filter));
    REQUIRE(model.set_track_fx(0, 1, EffectType::delay));
    REQUIRE(model.set_track_fx_on(0, 1, false));
    REQUIRE(model.set_track_fx_param(0, 1, DelayEffect::feedback, 0.6f));
    REQUIRE(model.set_track_fx_mix(0, 1, 0.4f));
    const auto fb = mod(0, 0, 1, DelayEffect::feedback, 0.3f);
    const auto mix = mod(1, 0, 1, e::track_fx_mix_param, -0.2f);
    REQUIRE(model.assign_modulation(fb));
    REQUIRE(model.assign_modulation(mix));
    REQUIRE(model.assign_modulation(mod(2, 0, 0, 0, 0.5f)));
    REQUIRE(model.assign_modulation(mod(0, 0, 1, 2, 0.1f, true)));
    REQUIRE(model.modulators().assignments == 4);

    // An empty slot copies nothing.
    CHECK_FALSE(pun::ui::fx_copy<TrackFxClipOps>(model, 0, 5));
    CHECK_FALSE(pun::ui::fx_copy<TrackFxClipOps>(model, 0, 8));

    const auto clip = pun::ui::fx_copy<TrackFxClipOps>(model, 0, 1);
    REQUIRE(clip);
    CHECK(clip->settings.type == EffectType::delay);
    CHECK_FALSE(clip->settings.on);
    CHECK(clip->settings.mix == 0.4f);
    CHECK(clip->settings.params.values[DelayEffect::feedback] == 0.6f);
    REQUIRE(clip->mods.size() == 2);
    CHECK(clip->mods[0] == fb);
    CHECK(clip->mods[1] == mix);

    // PASTE into T03's empty slot 5: the settings, the two assignments aimed
    // at T03 slot 5 (the same modulators, parameters, FROM / TO).
    auto p = pun::ui::fx_paste<TrackFxClipOps>(model, 2, 4, *clip);
    REQUIRE(p);
    CHECK_FALSE(p->replaced);
    CHECK(p->not_made_full == 0);
    CHECK(p->not_made_refused == 0);
    const auto t3 = engine.track_fx(2).slots[4];
    CHECK(t3.type == EffectType::delay);
    CHECK_FALSE(t3.on);
    CHECK(t3.mix == 0.4f);
    CHECK(t3.params.values[DelayEffect::feedback] == 0.6f);
    REQUIRE(p->made.size() == 2);
    CHECK(has(model, mod(0, 2, 4, DelayEffect::feedback, 0.3f)));
    CHECK(has(model, mod(1, 2, 4, e::track_fx_mix_param, -0.2f)));
    CHECK(has(model, fb)); // the copy's own stay
    CHECK(model.modulators().assignments == 6);
    CHECK(pun::ui::fx_paste_undoable<TrackFxClipOps>(model, *p));

    // UNDO into an empty slot: it empties, the pasted assignments go.
    auto u = pun::ui::fx_undo_paste<TrackFxClipOps>(model, *p);
    REQUIRE(u);
    CHECK_FALSE(u->restored);
    CHECK(engine.track_fx(2).slots[4].type == EffectType::none);
    CHECK(on_slot(model, 2, 4) == 0);
    CHECK(model.modulators().assignments == 4);
    CHECK_FALSE(pun::ui::fx_undo_paste<TrackFxClipOps>(model, *p)); // once

    // PASTE over T01's FILTER in slot 1 (M3 on its param 0): the FILTER's
    // assignment goes with it, the DELAY's come aimed at slot 1.
    REQUIRE(model.set_track_fx_param(0, 0, 0, 1200.0f));
    const auto filter = engine.track_fx(0).slots[0];
    p = pun::ui::fx_paste<TrackFxClipOps>(model, 0, 0, *clip);
    REQUIRE(p);
    REQUIRE(p->replaced);
    CHECK(p->replaced->settings.type == EffectType::filter);
    CHECK(p->replaced->settings.params.values == filter.params.values);
    REQUIRE(p->replaced->mods.size() == 1);
    CHECK(p->replaced->mods[0] == mod(2, 0, 0, 0, 0.5f));
    CHECK(engine.track_fx(0).slots[0].type == EffectType::delay);
    CHECK_FALSE(has(model, mod(2, 0, 0, 0, 0.5f)));
    CHECK(has(model, mod(0, 0, 0, DelayEffect::feedback, 0.3f)));
    CHECK(has(model, mod(1, 0, 0, e::track_fx_mix_param, -0.2f)));
    CHECK(on_slot(model, 0, 0) == 2);

    // UNDO: the FILTER with its settings and its assignment; the pasted ones go.
    u = pun::ui::fx_undo_paste<TrackFxClipOps>(model, *p);
    REQUIRE(u);
    REQUIRE(u->restored);
    CHECK(u->restored->type == EffectType::filter);
    CHECK(u->not_made == 0);
    const auto back = engine.track_fx(0).slots[0];
    CHECK(back.type == EffectType::filter);
    CHECK(back.on == filter.on);
    CHECK(back.mix == filter.mix);
    CHECK(back.params.values == filter.params.values);
    CHECK(has(model, mod(2, 0, 0, 0, 0.5f)));
    CHECK(on_slot(model, 0, 0) == 1);
    CHECK(model.modulators().assignments == 4);

    // The pasted effect gone (replaced by hand): no UNDO.
    p = pun::ui::fx_paste<TrackFxClipOps>(model, 0, 6, *clip);
    REQUIRE(p);
    REQUIRE(model.set_track_fx(0, 6, EffectType::reverb));
    CHECK_FALSE(pun::ui::fx_paste_undoable<TrackFxClipOps>(model, *p));
    CHECK_FALSE(pun::ui::fx_undo_paste<TrackFxClipOps>(model, *p));
    REQUIRE(model.remove_track_fx(0, 6));
    pun::ui::remove_assignments(model, p->made);

    // No free assignment slots: fill the bank to 255 of 256; PASTE into an
    // empty slot makes one of the two and counts the other.
    std::size_t filler = 0;
    for (std::size_t t = 4; t < 16 && model.modulators().assignments < e::mod_assignment_capacity - 1; ++t) {
        for (std::size_t s = 0; s < 8 && model.modulators().assignments < e::mod_assignment_capacity - 1; ++s) {
            for (std::size_t q = 0; q < 9 && model.modulators().assignments < e::mod_assignment_capacity - 1; ++q) {
                REQUIRE(model.assign_modulation(mod(2, t, s, q, 0.1f)));
                ++filler;
            }
        }
    }
    REQUIRE(model.modulators().assignments == e::mod_assignment_capacity - 1);
    p = pun::ui::fx_paste<TrackFxClipOps>(model, 1, 3, *clip);
    REQUIRE(p);
    CHECK(p->made.size() == 1);
    CHECK(p->not_made_full == 1);
    CHECK(engine.track_fx(1).slots[3].type == EffectType::delay); // the effect pastes all the same
    // Over an effect with assignments, theirs free room first.
    u = pun::ui::fx_undo_paste<TrackFxClipOps>(model, *p);
    REQUIRE(u);
    REQUIRE(model.modulators().assignments == e::mod_assignment_capacity - 1);
    p = pun::ui::fx_paste<TrackFxClipOps>(model, 0, 0, *clip); // the FILTER's one goes: room for both
    REQUIRE(p);
    CHECK(p->made.size() == 2);
    CHECK(p->not_made_full == 0);
    u = pun::ui::fx_undo_paste<TrackFxClipOps>(model, *p);
    REQUIRE(u);
    CHECK(u->not_made == 0);
    CHECK(has(model, mod(2, 0, 0, 0, 0.5f)));
    CHECK(filler > 0);

    // A set load: the clip is the app's, it outlives the set.
    REQUIRE(engine.restore_set(e::SetState{}));
    model.set_opened();
    (void)model.update(0.0);
    REQUIRE(engine.track_fx(0).slots[1].type == EffectType::none);
    p = pun::ui::fx_paste<TrackFxClipOps>(model, 0, 1, *clip);
    REQUIRE(p);
    const auto after = engine.track_fx(0).slots[1];
    CHECK(after.type == EffectType::delay);
    CHECK(after.params.values[DelayEffect::feedback] == 0.6f);
    CHECK(after.mix == 0.4f);
    CHECK(p->made.size() + p->not_made_full + p->not_made_refused == 2);
}

TEST_CASE("track fx copy: a Rate MOD's source is copied with the settings", "[ui][track_fx][rate_mod]")
{
    e::Engine engine; // issue #302
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    REQUIRE(model.set_track_fx(0, 1, EffectType::autopan));
    REQUIRE(model.set_track_fx_param(0, 1, e::AutopanEffect::rate_mode, 2.0f));
    REQUIRE(model.set_track_fx_rate_source(0, 1, 11));
    CHECK_FALSE(model.set_track_fx_rate_source(0, 1, 16));
    const auto clip = pun::ui::fx_copy<TrackFxClipOps>(model, 0, 1);
    REQUIRE(clip);
    REQUIRE(pun::ui::fx_paste<TrackFxClipOps>(model, 2, 4, *clip));
    const auto pasted = engine.track_fx(2).slots[4];
    CHECK(pasted.type == EffectType::autopan);
    CHECK(pasted.params.values[e::AutopanEffect::rate_mode] == 2.0f);
    CHECK(pasted.rate_source == 11);
}

TEST_CASE("track fx copy: notes, the note box and a paste's UNDO, buttons, strips, learn, demos", "[ui][track_fx]")
{
    // The notes.
    CHECK(pun::ui::fx_copied_note("DELAY") == "DELAY COPIED");
    CHECK(pun::ui::fx_paste_label("DELAY") == "PASTE DELAY");
    CHECK(pun::ui::fx_paste_label("") == "PASTE");
    CHECK(pun::ui::fx_pasted_note("DELAY", "REVERB", 2, 0, 0) == "DELAY PASTED OVER REVERB");
    CHECK(pun::ui::fx_pasted_note("DELAY", "", 2, 0, 0) == "DELAY PASTED TO SLOT 3");
    CHECK(pun::ui::fx_pasted_note("DELAY", "REVERB", 2, 2, 0) ==
          "DELAY PASTED OVER REVERB \xc2\xb7 2 MODULATIONS NOT COPIED: NO FREE SLOTS");
    CHECK(pun::ui::fx_pasted_note("DELAY", "", 0, 1, 1) ==
          "DELAY PASTED TO SLOT 1 \xc2\xb7 1 MODULATION NOT COPIED: NO FREE SLOTS \xc2\xb7 1 MODULATION NOT COPIED");
    CHECK(pun::ui::fx_unpasted_note("REVERB", 2, 0) == "UNDONE \xc2\xb7 REVERB BACK IN SLOT 3");
    CHECK(pun::ui::fx_unpasted_note("", 6, 0) == "UNDONE \xc2\xb7 SLOT 7 EMPTY AGAIN");
    CHECK(pun::ui::fx_unpasted_note("REVERB", 2, 1) == "UNDONE \xc2\xb7 REVERB BACK IN SLOT 3 \xc2\xb7 1 MODULATION NOT RESTORED");

    // The modulation half: pinned to the slot only, re-aimed pinned.
    const std::vector<ModAssignment> bank{mod(0, 1, 2, 3, 0.2f), mod(1, 1, 2, 8, 0.1f, true), mod(2, 1, 3, 3, 0.2f),
                                          mod(3, 2, 2, 3, 0.2f)};
    const auto mine = pun::ui::slot_assignments(bank, ModDomain::track_fx, 1, 2);
    REQUIRE(mine.size() == 1);
    CHECK(mine[0] == bank[0]);
    CHECK(pun::ui::slot_assignments(bank, ModDomain::midi_fx, 1, 2).empty());
    const auto aimed = pun::ui::aim_assignments(bank, 5, 7);
    REQUIRE(aimed.size() == bank.size());
    CHECK(aimed[1] == mod(1, 5, 7, 8, 0.1f));
    CHECK(aimed[0].target.param == 3);

    // TrackFxUi: COPY's note (2.5 s, no UNDO); PASTE's flash, note, UNDO for
    // 5 s (not another track's; not once the effect went); UNDO's note; one
    // step with the moves.
    FxChainStatus chain;
    chain.slots[2].type = EffectType::delay;
    chain.slots[3].type = EffectType::reverb;
    TrackFxUi ui;
    ui.copied("DELAY COPIED", 0.0);
    CHECK(ui.move_note() == "DELAY COPIED");
    CHECK_FALSE(ui.undo_offered());
    CHECK_FALSE(ui.expire(tfx::copy_note_ms - 1.0, false));
    CHECK(ui.expire(tfx::copy_note_ms, false));
    CHECK(ui.move_note().empty());

    ui.pasted(2, EffectType::delay, 1, "DELAY PASTED OVER TREMOLO", 1000.0);
    CHECK(ui.move_note() == "DELAY PASTED OVER TREMOLO");
    CHECK(ui.move_flash() == 2u);
    CHECK(ui.last_touched() == 2u);
    CHECK(ui.undo_offered());
    REQUIRE(ui.undo_paste(chain, 1, 1000.0 + tfx::move_undo_ms - 1.0));
    CHECK(ui.undo_paste(chain, 1, 1000.0)->slot == 2u);
    CHECK_FALSE(ui.undo_paste(chain, 0, 1000.0)); // another track
    CHECK_FALSE(ui.undo_paste(chain, 1, 1000.0 + tfx::move_undo_ms));
    CHECK_FALSE(ui.undo_move(chain, 1, 1000.0)); // not a move
    // The pasted effect went: validate() ends it.
    auto gone = chain;
    gone.slots[2].type = EffectType::reverb;
    ui.validate(gone);
    CHECK_FALSE(ui.undo_paste(chain, 1, 1000.0));
    ui.pasted(2, EffectType::delay, 1, "DELAY PASTED TO SLOT 3", 2000.0);
    ui.unpasted(2, "UNDONE \xc2\xb7 SLOT 3 EMPTY AGAIN", 2100.0);
    CHECK_FALSE(ui.undo_offered());
    CHECK(ui.move_note() == "UNDONE \xc2\xb7 SLOT 3 EMPTY AGAIN");
    CHECK(ui.expire(2100.0 + tfx::undone_note_ms, false));
    // One step: a move ends a paste's UNDO; a paste a move's; COPY both.
    ui.pasted(2, EffectType::delay, 0, "DELAY PASTED TO SLOT 3", 3000.0);
    auto moved = chain;
    std::swap(moved.slots[2], moved.slots[3]);
    ui.moved_fx(2, +1, moved, 0, 3100.0, false);
    CHECK_FALSE(ui.undo_paste(moved, 0, 3100.0));
    CHECK(ui.undo_move(moved, 0, 3100.0));
    ui.pasted(3, EffectType::delay, 0, "DELAY PASTED OVER DELAY", 3200.0);
    CHECK_FALSE(ui.undo_move(moved, 0, 3200.0));
    CHECK(ui.undo_paste(moved, 0, 3200.0));
    ui.copied("DELAY COPIED", 3300.0);
    CHECK_FALSE(ui.undo_offered());
    ui.pasted(3, EffectType::delay, 0, "DELAY PASTED OVER DELAY", 3400.0);
    ui.forget_moves(); // another track
    CHECK_FALSE(ui.undo_offered());
    // Learning holds it.
    ui.pasted(3, EffectType::delay, 0, "DELAY PASTED OVER DELAY", 4000.0);
    (void)ui.expire(4000.0 + tfx::move_undo_ms + 10.0, true); // the flash goes, the note and UNDO wait
    CHECK(ui.undo_paste(moved, 0, 4000.0 + tfx::move_undo_ms + 10.0));

    // The picked slot's COPY / PASTE: at 1280 (141 px) stacked under the
    // head, at 1920 (256 px) side by side, COPY a third.
    const auto narrow = pun::ui::layout_track_fx_pick_buttons(Rect{100, 4, 141, 212});
    CHECK(narrow.copy == Rect{104, 54, 133, 44});
    CHECK(narrow.paste == Rect{104, 104, 133, 44});
    const auto wide = pun::ui::layout_track_fx_pick_buttons(Rect{100, 4, 256, 212});
    CHECK(wide.copy == Rect{104, 54, 80, 44});
    CHECK(wide.paste == Rect{190, 54, 162, 44});
    CHECK(pun::ui::layout_track_fx_pick_buttons(Rect{0, 0, 141, 100}).copy.empty()); // no room
    // At 220 they leave the note box's place (the slot's bottom 54 px) free.
    CHECK(narrow.paste.bottom() <= 4 + 212 - 10 - 44);

    // + ADD's PASTE: first, one and a half types wide; the types after it.
    const auto plain = pun::ui::layout_track_fx_add(Rect{60, 4, 1000, 72});
    CHECK(plain.paste.empty());
    const auto add = pun::ui::layout_track_fx_add(Rect{60, 4, 1000, 72}, true);
    CHECK(add.paste.x == add.title.right() + tfx::slot_gap);
    CHECK(add.paste.w == add.types[0].w + add.types[0].w / 2);
    CHECK(add.types[0].x == add.paste.right() + tfx::slot_gap);
    CHECK(add.types.back().right() <= add.cancel.x - tfx::slot_gap);
    CHECK(add.types.back().w >= 44);
    for (const int w : {1036, 1690}) { // the strips at 1280 and 1920
        const auto a = pun::ui::layout_track_fx_add(Rect{60, 4, w, 72}, true);
        CHECK(a.types[0].w >= 52); // 12 types (issue #338)
        CHECK(a.paste.w >= 78);
    }

    // The edit strip: COPY always; PASTE with something copied, over this
    // slot's effect.
    auto names = [](EffectType clip) {
        std::vector<std::string> r;
        for (std::size_t a = 0; a < pun::ui::track_fx_edit_count; ++a) {
            r.push_back(pun::ui::track_fx_edit_name(static_cast<TrackFxEdit>(a), clip));
        }
        return r;
    };
    CHECK(names(EffectType::none) == std::vector<std::string>{"\xe2\x97\x80 MOVE", "MOVE \xe2\x96\xb6", "DUPLICATE",
                                                              "REPLACE", "COPY", "PASTE"});
    CHECK(names(EffectType::delay).back() == "PASTE DELAY");
    const auto c = static_cast<std::size_t>(TrackFxEdit::copy);
    const auto v = static_cast<std::size_t>(TrackFxEdit::paste);
    auto a = pun::ui::track_fx_edit_available(chain, 3);
    CHECK(a[c].empty());
    CHECK(a[v] == "NOTHING COPIED");
    a = pun::ui::track_fx_edit_available(chain, 3, EffectType::delay);
    CHECK(a[v].empty());
    auto d = pun::ui::track_fx_edit_details(chain, 3, EffectType::delay);
    CHECK(d[c] == "TO THE CLIPBOARD");
    CHECK(d[v] == "OVER REVERB");
    d = pun::ui::track_fx_edit_details(chain, 3);
    CHECK(d[v] == "NOTHING COPIED");

    // Learn: the tab's, never pinned; presses; known words.
    using K = pun::ui::TrackFxAction::Kind;
    for (const auto& [kind, name, words] : {std::tuple{K::copy, "trackfx_copy", "TRACK FX COPY"},
                                            std::tuple{K::paste, "trackfx_paste", "TRACK FX PASTE"}}) {
        pun::ui::TrackFxAction act{kind};
        CHECK(pun::ui::track_fx_action_name(act) == name);
        act.track = 3;
        CHECK(pun::ui::track_fx_action_name(act) == name);
        const auto parsed = pun::ui::parse_track_fx_action(name);
        REQUIRE(parsed);
        CHECK(parsed->kind == kind);
        CHECK_FALSE(parsed->track);
        CHECK_FALSE(pun::ui::is_track_fx_value_action(name));
        CHECK(pun::ui::app_action_words(name).known);
        CHECK(pun::ui::app_action_words(name).text == words);
    }
    CHECK_FALSE(pun::ui::parse_track_fx_action("trackfx_t03_copy"));

    // A new effect's defaults, as the engine makes it.
    const auto def = pun::ui::track_fx_defaults(EffectType::delay);
    CHECK(def.type == EffectType::delay);
    CHECK(def.params.values[DelayEffect::feedback] == DelayEffect::default_feedback);
    CHECK(pun::ui::track_fx_defaults(EffectType::none).type == EffectType::none);

    // The demos.
    const auto pa = pun::ui::parse_track_fx_demo("pasteadd");
    REQUIRE(pa);
    CHECK(pa->clipboard == EffectType::delay);
    CHECK(pa->mode == TrackFxUi::Mode::add);
    CHECK(pa->strip == 6u);
    CHECK(pun::ui::parse_track_fx_demo("pasteedit")->mode == TrackFxUi::Mode::edit);
    CHECK(pun::ui::parse_track_fx_demo("pickpaste")->pick == 2u);
    const auto pd = pun::ui::parse_track_fx_demo("pasted");
    REQUIRE(pd);
    CHECK(pd->paste_at == 2u);
    CHECK(pd->clipboard == EffectType::delay);
    CHECK_FALSE(pun::ui::parse_track_fx_demo("n6")->clipboard);
}
