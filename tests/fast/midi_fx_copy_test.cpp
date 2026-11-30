// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// COPY / PASTE a MIDI FX effect (issue #234; ADR 0270, 0271, 0273), the plain
// part: through the view model and a real engine (no window), MidiFxClipOps
// with fx_clipboard.hpp's templates: COPY takes a slot's type, parameters, ON
// and the assignments pinned to it (not SEL ones, not another slot's);
// PASTE into the empty slot at a chain's end (not past it: the chain stays
// packed) and over an effect (whose assignments go), the clip's assignments
// re-aimed at the paste slot while the bank has room; UNDO; the clip
// survives a set load; held notes move through the new chain on a paste
// and its UNDO (0095). Then MidiFxRowUi's touched slot, note box and paste
// UNDO, the note box's place, + ADD's PASTE, the edit strip's COPY / PASTE,
// learn names, demos.

#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/ui/fx_clipboard.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/midi_fx_row.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <tuple>
#include <vector>

using pun::engine::ArpMidiEffect;
using pun::engine::ChorderMidiEffect;
using pun::engine::MidiFxChainStatus;
using pun::engine::MidiFxType;
using pun::engine::ModAssignment;
using pun::engine::ModDomain;
using pun::engine::OffsetMidiEffect;
using pun::ui::MidiFxClipOps;
using pun::ui::MidiFxEdit;
using pun::ui::MidiFxRowUi;
using pun::ui::Rect;
namespace mfx = pun::ui::midi_fx_row;
namespace e = pun::engine;

namespace {

ModAssignment mod(std::size_t m, std::size_t track, std::size_t slot, std::size_t param, float to, bool sel = false)
{
    ModAssignment a;
    a.modulator = static_cast<std::uint8_t>(m);
    a.target = e::midi_fx_address(track, slot, param);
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
    return pun::ui::slot_assignments(model.modulators().list, ModDomain::midi_fx, track, slot).size();
}

// The pitches of the voices held (not released) on `track`.
std::vector<std::uint8_t> held_voices(const e::Engine& engine, std::size_t track)
{
    std::vector<std::uint8_t> notes;
    for (std::size_t s = 0; s < engine.voices().voice_count(); ++s) {
        const auto v = engine.voices().info(s, e::SoundSlot::a);
        if (v.zone == track && (v.stage == e::AmpEnvelope::Stage::attack || v.stage == e::AmpEnvelope::Stage::decay ||
                                v.stage == e::AmpEnvelope::Stage::sustain)) {
            notes.push_back(v.note);
        }
    }
    std::sort(notes.begin(), notes.end());
    return notes;
}

void render(e::Engine& engine, std::size_t blocks)
{
    std::vector<float> left(128);
    std::vector<float> right(128);
    for (std::size_t b = 0; b < blocks; ++b) {
        float* outputs[] = {left.data(), right.data()};
        engine.render(outputs, 2, 128);
        e::Event ev{};
        while (engine.pop_event(ev)) {
        }
    }
}

} // namespace

TEST_CASE("midi fx copy: COPY takes settings and pinned assignments; PASTE re-aims them; UNDO; a set load",
          "[ui][midi_fx]")
{
    e::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    for (std::size_t m = 0; m < 3; ++m) {
        REQUIRE(model.set_modulator(m, e::default_modulator_settings(e::ModType::lfo)));
    }

    // T01: an ARP (UP-DN, Gate 30%, LATCH, OFF; M1 on its Gate, M2 on its
    // Swing), a CHORD (Strum 40 ms, M3 on it); a SEL M1 on slot 1's Gate
    // follows the selected track: not the effect's.
    REQUIRE(model.add_midi_fx(0, MidiFxType::arp) == std::optional<std::size_t>{0});
    REQUIRE(model.add_midi_fx(0, MidiFxType::chord) == std::optional<std::size_t>{1});
    REQUIRE(model.set_midi_fx_param(0, 0, ArpMidiEffect::mode, static_cast<float>(ArpMidiEffect::up_down)));
    REQUIRE(model.set_midi_fx_param(0, 0, ArpMidiEffect::gate, 0.3f));
    REQUIRE(model.set_midi_fx_param(0, 0, ArpMidiEffect::latch, 1.0f));
    REQUIRE(model.set_midi_fx_on(0, 0, false));
    REQUIRE(model.set_midi_fx_param(0, 1, ChorderMidiEffect::strum, 40.0f));
    const auto gate = mod(0, 0, 0, ArpMidiEffect::gate, 0.3f);
    const auto swing = mod(1, 0, 0, ArpMidiEffect::swing, -0.2f);
    const auto strum = mod(2, 0, 1, ChorderMidiEffect::strum, 0.5f);
    REQUIRE(model.assign_modulation(gate));
    REQUIRE(model.assign_modulation(swing));
    REQUIRE(model.assign_modulation(strum));
    REQUIRE(model.assign_modulation(mod(0, 0, 0, ArpMidiEffect::gate, 0.1f, true)));
    REQUIRE(model.modulators().assignments == 4);

    // An empty slot copies nothing.
    CHECK_FALSE(pun::ui::fx_copy<MidiFxClipOps>(model, 0, 2));
    CHECK_FALSE(pun::ui::fx_copy<MidiFxClipOps>(model, 0, 4));

    const auto clip = pun::ui::fx_copy<MidiFxClipOps>(model, 0, 0);
    REQUIRE(clip);
    CHECK(clip->settings.type == MidiFxType::arp);
    CHECK_FALSE(clip->settings.on);
    CHECK(clip->settings.params.values[ArpMidiEffect::gate] == 0.3f);
    CHECK(clip->settings.params.values[ArpMidiEffect::latch] == 1.0f);
    REQUIRE(clip->mods.size() == 2);
    CHECK(clip->mods[0] == gate);
    CHECK(clip->mods[1] == swing);
    CHECK(MidiFxClipOps::name(clip->settings) == "ARP");

    // PASTE into T03's empty chain: only at its end (slot 1 of an empty
    // chain is past it; nothing changes).
    CHECK_FALSE(pun::ui::fx_paste<MidiFxClipOps>(model, 2, 1, *clip));
    CHECK(engine.track_midi_fx(2).slots[1].type == MidiFxType::none);
    CHECK(model.modulators().assignments == 4);
    auto p = pun::ui::fx_paste<MidiFxClipOps>(model, 2, 0, *clip);
    REQUIRE(p);
    CHECK_FALSE(p->replaced);
    CHECK(p->not_made_full == 0);
    CHECK(p->not_made_refused == 0);
    const auto t3 = engine.track_midi_fx(2).slots[0];
    CHECK(t3.type == MidiFxType::arp);
    CHECK_FALSE(t3.on);
    CHECK(t3.params.values == clip->settings.params.values);
    REQUIRE(p->made.size() == 2);
    CHECK(has(model, mod(0, 2, 0, ArpMidiEffect::gate, 0.3f)));
    CHECK(has(model, mod(1, 2, 0, ArpMidiEffect::swing, -0.2f)));
    CHECK(has(model, gate)); // the copy's own stay
    CHECK(model.modulators().assignments == 6);
    CHECK(pun::ui::fx_paste_undoable<MidiFxClipOps>(model, *p));

    // UNDO into an empty slot: it empties, the pasted assignments go.
    auto u = pun::ui::fx_undo_paste<MidiFxClipOps>(model, *p);
    REQUIRE(u);
    CHECK_FALSE(u->restored);
    CHECK(engine.track_midi_fx(2).slots[0].type == MidiFxType::none);
    CHECK(on_slot(model, 2, 0) == 0);
    CHECK(model.modulators().assignments == 4);
    CHECK_FALSE(pun::ui::fx_undo_paste<MidiFxClipOps>(model, *p)); // once

    // PASTE over T01's CHORD in slot 2: its assignment goes with it, the
    // ARP's come aimed at slot 2.
    const auto chord = engine.track_midi_fx(0).slots[1];
    p = pun::ui::fx_paste<MidiFxClipOps>(model, 0, 1, *clip);
    REQUIRE(p);
    REQUIRE(p->replaced);
    CHECK(p->replaced->settings.type == MidiFxType::chord);
    CHECK(p->replaced->settings.params.values == chord.params.values);
    REQUIRE(p->replaced->mods.size() == 1);
    CHECK(p->replaced->mods[0] == strum);
    CHECK(engine.track_midi_fx(0).slots[1].type == MidiFxType::arp);
    CHECK(engine.track_midi_fx(0).slots[1].params.values[ArpMidiEffect::latch] == 1.0f);
    CHECK_FALSE(has(model, strum));
    CHECK(has(model, mod(0, 0, 1, ArpMidiEffect::gate, 0.3f)));
    CHECK(has(model, mod(1, 0, 1, ArpMidiEffect::swing, -0.2f)));
    CHECK(on_slot(model, 0, 1) == 2);
    CHECK(model.midi_fx().chain.slots[1].type == MidiFxType::arp); // shown at once

    // UNDO: the CHORD with its settings and assignment; the pasted ones go.
    u = pun::ui::fx_undo_paste<MidiFxClipOps>(model, *p);
    REQUIRE(u);
    REQUIRE(u->restored);
    CHECK(u->restored->type == MidiFxType::chord);
    CHECK(u->not_made == 0);
    const auto back = engine.track_midi_fx(0).slots[1];
    CHECK(back.type == MidiFxType::chord);
    CHECK(back.on == chord.on);
    CHECK(back.params.values == chord.params.values);
    CHECK(has(model, strum));
    CHECK(on_slot(model, 0, 1) == 1);
    CHECK(model.modulators().assignments == 4);
    CHECK(has(model, mod(0, 0, 0, ArpMidiEffect::gate, 0.1f, true))); // SEL untouched throughout

    // The pasted effect gone (replaced by hand): no UNDO.
    p = pun::ui::fx_paste<MidiFxClipOps>(model, 0, 2, *clip);
    REQUIRE(p);
    REQUIRE(model.replace_midi_fx(0, 2, MidiFxType::offset));
    CHECK_FALSE(pun::ui::fx_paste_undoable<MidiFxClipOps>(model, *p));
    CHECK_FALSE(pun::ui::fx_undo_paste<MidiFxClipOps>(model, *p));
    REQUIRE(model.remove_midi_fx(0, 2));
    pun::ui::remove_assignments(model, p->made);

    // No free assignment slots: the bank at 255 of 256; PASTE makes one of
    // the two and counts the other; the effect pastes all the same.
    for (std::size_t t = 4; t < 16 && model.modulators().assignments < e::mod_assignment_capacity - 1; ++t) {
        for (std::size_t s = 0; s < 4 && model.modulators().assignments < e::mod_assignment_capacity - 1; ++s) {
            for (std::size_t q = 0; q < 9 && model.modulators().assignments < e::mod_assignment_capacity - 1; ++q) {
                REQUIRE(model.assign_modulation(mod(2, t, s, q, 0.1f)));
            }
        }
    }
    REQUIRE(model.modulators().assignments == e::mod_assignment_capacity - 1);
    p = pun::ui::fx_paste<MidiFxClipOps>(model, 1, 0, *clip);
    REQUIRE(p);
    CHECK(p->made.size() == 1);
    CHECK(p->not_made_full == 1);
    CHECK(engine.track_midi_fx(1).slots[0].type == MidiFxType::arp);
    REQUIRE(pun::ui::fx_undo_paste<MidiFxClipOps>(model, *p));
    // Over an effect with an assignment, its own frees room first.
    p = pun::ui::fx_paste<MidiFxClipOps>(model, 0, 1, *clip);
    REQUIRE(p);
    CHECK(p->made.size() == 2);
    CHECK(p->not_made_full == 0);
    u = pun::ui::fx_undo_paste<MidiFxClipOps>(model, *p);
    REQUIRE(u);
    CHECK(u->not_made == 0);
    CHECK(has(model, strum));

    // A set load: the clip is the app's, it outlives the set.
    REQUIRE(engine.restore_set(e::SetState{}));
    model.set_opened();
    (void)model.update(0.0);
    REQUIRE(engine.track_midi_fx(0).slots[0].type == MidiFxType::none);
    p = pun::ui::fx_paste<MidiFxClipOps>(model, 0, 0, *clip);
    REQUIRE(p);
    CHECK(engine.track_midi_fx(0).slots[0].type == MidiFxType::arp);
    CHECK(engine.track_midi_fx(0).slots[0].params.values[ArpMidiEffect::gate] == 0.3f);
    CHECK(p->made.size() + p->not_made_full + p->not_made_refused == 2);
}

TEST_CASE("midi fx copy: a paste and its UNDO move the held notes through the new chain (0095)", "[ui][midi_fx]")
{
    e::Engine engine(pun::test::manual_pitch_cache({}, 12));
    engine.set_master_limit_on(false);
    engine.prepare(48000.0, 128);
    engine.publish(0, pun::test::sampler_snapshot(pun::test::dc_sample(0.25f, 480000), 60,
                                                  pun::test::instant_envelope()));
    pun::ui::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });

    // T01: an OFFSET +7; C3 held plays G3.
    REQUIRE(model.add_midi_fx(0, MidiFxType::offset));
    REQUIRE(model.set_midi_fx_param(0, 0, OffsetMidiEffect::offset, 7.0f));
    render(engine, 1);
    REQUIRE(engine.push_command(e::Command::make_note_on(60, 1.0f, 0, 0)));
    render(engine, 1);
    REQUIRE(held_voices(engine, 0) == std::vector<std::uint8_t>{67});

    // An OFFSET +1 OCT on the clipboard pasted over it: G3 ends, C4 plays.
    auto s = pun::ui::midi_fx_defaults(MidiFxType::offset);
    s.params.values[OffsetMidiEffect::offset] = 12.0f;
    s.params.values[OffsetMidiEffect::mode] = static_cast<float>(OffsetMidiEffect::octaves);
    const pun::ui::MidiFxClip clip{s, {}};
    auto p = pun::ui::fx_paste<MidiFxClipOps>(model, 0, 0, clip);
    REQUIRE(p);
    render(engine, 1);
    CHECK(held_voices(engine, 0) == std::vector<std::uint8_t>{72});

    // UNDO: the +7 back, G3 again.
    REQUIRE(pun::ui::fx_undo_paste<MidiFxClipOps>(model, *p));
    render(engine, 1);
    CHECK(held_voices(engine, 0) == std::vector<std::uint8_t>{67});

    // A pasted effect that is OFF passes the key as played.
    s.on = false;
    p = pun::ui::fx_paste<MidiFxClipOps>(model, 0, 0, pun::ui::MidiFxClip{s, {}});
    REQUIRE(p);
    render(engine, 1);
    CHECK(held_voices(engine, 0) == std::vector<std::uint8_t>{60});

    // Let go: nothing held anywhere.
    REQUIRE(engine.push_command(e::Command::make_note_off(60, 0, 0)));
    render(engine, 1);
    CHECK(held_voices(engine, 0).empty());
    CHECK(engine.track_midi_fx_chain(0)->held_total(0) == 0);
}

TEST_CASE("midi fx copy: the touched slot, the note box and a paste's UNDO, layouts, strips, learn, demos",
          "[ui][midi_fx]")
{
    // The defaults a new effect starts with.
    const auto def = pun::ui::midi_fx_defaults(MidiFxType::arp);
    CHECK(def.type == MidiFxType::arp);
    CHECK(def.on);
    CHECK(pun::ui::midi_fx_defaults(MidiFxType::none).type == MidiFxType::none);

    // The notes are TRACK FX's, with MIDI FX names.
    CHECK(pun::ui::fx_copied_note(pun::ui::midi_fx_name(MidiFxType::arp)) == "ARP COPIED");
    CHECK(pun::ui::fx_pasted_note("ARP", "CHORD", 1, 0, 0) == "ARP PASTED OVER CHORD");
    CHECK(pun::ui::fx_unpasted_note("", 2, 0) == "UNDONE \xc2\xb7 SLOT 3 EMPTY AGAIN");

    // The touched slot: a tile, its strip, + ADD's empty slot; it follows
    // moves and deletes; validate keeps it to the effects and the slot after.
    MidiFxRowUi ui;
    CHECK_FALSE(ui.last_touched());
    ui.tap_body(1);
    CHECK(ui.last_touched() == 1u);
    ui.long_press(2);
    CHECK(ui.last_touched() == 2u);
    ui.back();
    ui.tap_add(3);
    CHECK(ui.last_touched() == 3u); // the empty slot at the end
    ui.back();
    ui.moved(3, -1);
    CHECK(ui.last_touched() == 2u);
    ui.removed(1);
    CHECK(ui.last_touched() == 1u);
    ui.validate(0);
    CHECK_FALSE(ui.last_touched());
    ui.touched(4); // past the chain: ignored
    CHECK_FALSE(ui.last_touched());

    // COPY's note (2.5 s, no UNDO); PASTE's flash, note and UNDO for 5 s
    // (not another track's; not once the effect went); UNDO's note.
    MidiFxChainStatus chain;
    chain.slots[0].type = MidiFxType::arp;
    chain.slots[1].type = MidiFxType::arp;
    ui.copied(0, "ARP COPIED", 0.0);
    CHECK(ui.note() == "ARP COPIED");
    CHECK(ui.note_slot() == 0u);
    CHECK(ui.last_touched() == 0u);
    CHECK_FALSE(ui.undo_offered());
    CHECK_FALSE(ui.expire(mfx::copy_note_ms - 1.0, false));
    CHECK(ui.expire(mfx::copy_note_ms, false));
    CHECK(ui.note().empty());

    ui.long_press(1);
    ui.pasted(1, MidiFxType::arp, 2, "ARP PASTED OVER CHORD", 1000.0);
    CHECK(ui.mode() == MidiFxRowUi::Mode::row); // the strip closes
    CHECK(ui.flash() == 1u);
    CHECK(ui.last_touched() == 1u);
    CHECK(ui.undo_offered());
    REQUIRE(ui.undo_paste(chain, 2, 1000.0 + mfx::undo_ms - 1.0));
    CHECK(ui.undo_paste(chain, 2, 1000.0)->slot == 1u);
    CHECK_FALSE(ui.undo_paste(chain, 0, 1000.0)); // another track
    CHECK_FALSE(ui.undo_paste(chain, 2, 1000.0 + mfx::undo_ms));
    (void)ui.expire(1000.0 + mfx::flash_ms, false);
    CHECK_FALSE(ui.flash());
    CHECK(ui.undo_offered());
    auto gone = chain;
    gone.slots[1].type = MidiFxType::offset;
    ui.validate_paste(gone); // the pasted effect went
    CHECK_FALSE(ui.undo_offered());
    CHECK(ui.note() == "ARP PASTED OVER CHORD"); // the note stays its time
    ui.pasted(2, MidiFxType::arp, 2, "ARP PASTED TO SLOT 3", 2000.0);
    ui.unpasted(2, "UNDONE \xc2\xb7 SLOT 3 EMPTY AGAIN", 2100.0);
    CHECK_FALSE(ui.undo_offered());
    CHECK(ui.flash() == 2u);
    CHECK(ui.note() == "UNDONE \xc2\xb7 SLOT 3 EMPTY AGAIN");
    CHECK(ui.expire(2100.0 + mfx::undone_note_ms, false));
    CHECK(ui.note().empty());
    // One step: another chain edit ends the note and UNDO; COPY ends UNDO.
    for (int edit = 0; edit < 5; ++edit) {
        ui.pasted(1, MidiFxType::arp, 0, "ARP PASTED OVER CHORD", 3000.0);
        switch (edit) {
        case 0: ui.added(2); break;
        case 1: ui.replaced(1); break;
        case 2: ui.removed(0); break;
        case 3: ui.moved(1, -1); break;
        default: ui.duplicated(0); break;
        }
        CHECK_FALSE(ui.undo_offered());
        CHECK(ui.note().empty());
    }
    ui.pasted(1, MidiFxType::arp, 0, "ARP PASTED OVER CHORD", 3000.0);
    ui.copied(1, "ARP COPIED", 3100.0);
    CHECK_FALSE(ui.undo_offered());
    ui.pasted(1, MidiFxType::arp, 0, "ARP PASTED OVER CHORD", 3200.0);
    ui.forget(); // another track
    CHECK_FALSE(ui.undo_offered());
    CHECK_FALSE(ui.last_touched());
    CHECK(ui.note().empty());
    // Learning holds the note and UNDO.
    ui.pasted(1, MidiFxType::arp, 0, "ARP PASTED OVER CHORD", 4000.0);
    (void)ui.expire(4000.0 + mfx::undo_ms + 10.0, true);
    CHECK(ui.undo_paste(chain, 0, 4000.0 + mfx::undo_ms + 10.0));

    // The note box: beside the anchor's tile on the side with more room,
    // never over it or CHAIN; the note as wide as its text; UNDO after it.
    for (const int width : {960, 1440}) {
        CAPTURE(width);
        for (std::size_t n = 1; n <= 4; ++n) {
            const auto row = pun::ui::layout_midi_fx_row(width, n);
            for (std::size_t slot = 0; slot <= std::min<std::size_t>(n, 3); ++slot) {
                CAPTURE(n, slot);
                const auto l = pun::ui::layout_midi_fx_note(row, width, slot, 260, true);
                const auto at = slot < n ? row.tiles[slot] : row.add;
                REQUIRE_FALSE(l.undo.empty());
                CHECK(l.undo.w == mfx::undo_w);
                CHECK(l.undo.h == mfx::note_h);
                CHECK(l.undo.y == 14);
                CHECK(l.undo.right() <= width - 4);
                CHECK(l.undo.x >= row.chain.right() + 8);
                const auto box = l.note.empty() ? l.undo : Rect{l.note.x, l.note.y, l.undo.right() - l.note.x, 44};
                CHECK((box.right() <= at.x || box.x >= at.right())); // never over the tile
                if (!l.note.empty()) {
                    CHECK(l.note.w <= 260);
                    CHECK(l.note.w >= mfx::note_min_w);
                    CHECK(l.undo.x == l.note.right() + 4);
                }
            }
        }
    }
    {
        // 960, 4 effects, a paste over slot 4: the box before it.
        const auto row = pun::ui::layout_midi_fx_row(960, 4);
        const auto l = pun::ui::layout_midi_fx_note(row, 960, 3, 200, true);
        CHECK(l.undo.right() == row.tiles[3].x - 4);
        CHECK(l.note.w == 200);
        // Learning, no note: UNDO alone at the row's end, clear of the tiles.
        const auto learn = pun::ui::layout_midi_fx_note(row, 960, std::nullopt, 0, true);
        CHECK(learn.note.empty());
        CHECK(learn.undo == Rect{960 - 4 - mfx::undo_w, 14, mfx::undo_w, 44});
        CHECK(learn.undo.x > row.tiles[3].right());
        const auto wide = pun::ui::layout_midi_fx_row(1440, 4);
        CHECK(pun::ui::layout_midi_fx_note(wide, 1440, std::nullopt, 0, true).undo.x > wide.tiles[3].right());
        // A note only (a COPY's): no UNDO.
        const auto copy = pun::ui::layout_midi_fx_note(row, 960, 0, 150, false);
        CHECK(copy.undo.empty());
        CHECK(copy.note.x == row.tiles[0].right() + 4);
        CHECK(copy.note.w == 150);
    }

    // + ADD's PASTE: first, one and a half types wide; everything fits at 960.
    for (const int width : {960, 1440}) {
        const auto plain = pun::ui::layout_midi_fx_add(width);
        CHECK(plain.paste.empty());
        const auto a = pun::ui::layout_midi_fx_add(width, true);
        CHECK(a.paste.x == a.title.right() + mfx::gap);
        CHECK(a.paste.w == a.types[0].w + a.types[0].w / 2);
        CHECK(a.types[0].x == a.paste.right() + mfx::gap);
        CHECK(a.types.back().right() <= a.cancel.x);
        CHECK(a.cancel.right() <= width);
        CHECK(a.types[0].w >= 100);
    }
    CHECK(pun::ui::layout_midi_fx_add(1440, true).types[0].w == 120);

    // The edit strip: COPY always; PASTE with something copied.
    std::vector<std::string> names;
    for (std::size_t a = 0; a < pun::ui::midi_fx_edit_count; ++a) {
        names.push_back(pun::ui::midi_fx_edit_name(static_cast<MidiFxEdit>(a)));
    }
    CHECK(names == std::vector<std::string>{"\xe2\x97\x80 MOVE", "MOVE \xe2\x96\xb6", "DUPLICATE", "REPLACE", "COPY",
                                            "PASTE"});
    CHECK(pun::ui::midi_fx_edit_name(MidiFxEdit::paste, MidiFxType::offset) == "PASTE OFFSET");
    const auto c = static_cast<std::size_t>(MidiFxEdit::copy);
    const auto v = static_cast<std::size_t>(MidiFxEdit::paste);
    auto av = pun::ui::midi_fx_edit_available(1, 3);
    CHECK(av.reason[c].empty());
    CHECK(av.reason[v] == "NOTHING COPIED");
    av = pun::ui::midi_fx_edit_available(1, 3, MidiFxType::arp);
    CHECK(av.reason[v].empty());

    // Learn: the selected track's, never pinned; presses; known words.
    using K = pun::ui::MidiFxAction::Kind;
    for (const auto& [kind, name, words] : {std::tuple{K::copy, "midifx_copy", "MIDI FX COPY"},
                                            std::tuple{K::paste, "midifx_paste", "MIDI FX PASTE"},
                                            std::tuple{K::undo, "midifx_undo", "MIDI FX UNDO"}}) {
        pun::ui::MidiFxAction act;
        act.kind = kind;
        CHECK(pun::ui::midi_fx_action_name(act) == name);
        act.track = 3;
        act.slot = 2;
        CHECK(pun::ui::midi_fx_action_name(act) == name);
        const auto parsed = pun::ui::parse_midi_fx_action(name);
        REQUIRE(parsed);
        CHECK(parsed->kind == kind);
        CHECK_FALSE(parsed->track);
        CHECK_FALSE(pun::ui::is_midi_fx_value_action(name));
        CHECK(pun::ui::app_action_words(name).known);
        CHECK(pun::ui::app_action_words(name).text == words);
    }
    CHECK_FALSE(pun::ui::parse_midi_fx_action("midifx_t03_copy"));
    CHECK_FALSE(pun::ui::parse_midi_fx_action("midifx_fx1_copy"));

    // The demos.
    const auto pa = pun::ui::parse_midi_fx_demo("pasteadd");
    REQUIRE(pa);
    CHECK(pa->clipboard == MidiFxType::arp);
    CHECK(pa->mode == MidiFxRowUi::Mode::add);
    const auto pe = pun::ui::parse_midi_fx_demo("pasteedit");
    REQUIRE(pe);
    CHECK(pe->mode == MidiFxRowUi::Mode::edit);
    CHECK(pe->clipboard == MidiFxType::arp);
    CHECK(pun::ui::parse_midi_fx_demo("pasted")->paste_at == 1u);
    const auto p4 = pun::ui::parse_midi_fx_demo("pasted4");
    REQUIRE(p4);
    CHECK(p4->chain.size() == 4);
    CHECK(p4->paste_at == 3u);
    CHECK_FALSE(pun::ui::parse_midi_fx_demo("n2")->clipboard);
}
