// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// COPY / PASTE a MIDI effect in the MIDI FX row (issue #234; ADR 0270, 0273)
// through a real window's peer and the engine: the edit strip's COPY (the
// strip closes, the note box says "ARP COPIED") and PASTE ("PASTE"
// unavailable with nothing copied, then "PASTE ARP" over the slot's effect:
// the note box and UNDO beside the flashing tile); UNDO taking a paste back
// with the replaced effect's settings and assignments (the pasted ones
// removed; an empty slot empty again); + ADD's PASTE first; modulation
// copied and re-aimed, across tracks (another track forgets the note and
// UNDO); the learned midifx_copy / midifx_paste (the last-touched slot) and
// midifx_undo; the clipboard surviving a set load; learning: UNDO at the
// row's end, the edit strip's COPY / PASTE as targets (a right-click opens
// the strip). Nothing takes the keyboard focus.

#include "MidiFxRow.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>

using pun::app::FxPart;
using pun::app::MidiFxRowComponent;
using pun::engine::ArpMidiEffect;
using pun::engine::ChorderMidiEffect;
using pun::engine::MidiFxType;
using pun::engine::ModAssignment;
using K = FxPart::Kind;
using Mode = pun::ui::MidiFxRowUi::Mode;
namespace e = pun::engine;
namespace mfx = pun::ui::midi_fx_row;

namespace {

ModAssignment mod(std::size_t m, std::size_t track, std::size_t slot, std::size_t param, float to)
{
    ModAssignment a;
    a.modulator = static_cast<std::uint8_t>(m);
    a.target = e::midi_fx_address(track, slot, param);
    a.to = to;
    return a;
}

} // namespace

TEST_CASE("midi fx row ui: COPY / PASTE a MIDI effect with its modulation, + ADD's PASTE, UNDO, learn",
          "[ui][midi_fx][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    for (std::size_t m = 0; m < 2; ++m) {
        REQUIRE(model.set_modulator(m, e::default_modulator_settings(e::ModType::lfo)));
    }

    // T01: an ARP (Gate 30%, LATCH; M1 on its Gate), a CHORD (Strum 40 ms;
    // M2 on it).
    REQUIRE(model.add_midi_fx(0, MidiFxType::arp));
    REQUIRE(model.add_midi_fx(0, MidiFxType::chord));
    REQUIRE(model.set_midi_fx_param(0, 0, ArpMidiEffect::gate, 0.3f));
    REQUIRE(model.set_midi_fx_param(0, 0, ArpMidiEffect::latch, 1.0f));
    REQUIRE(model.set_midi_fx_param(0, 1, ChorderMidiEffect::strum, 40.0f));
    const auto arp_gate = mod(0, 0, 0, ArpMidiEffect::gate, 0.25f);
    const auto chord_strum = mod(1, 0, 1, ChorderMidiEffect::strum, 0.5f);
    REQUIRE(model.assign_modulation(arp_gate));
    REQUIRE(model.assign_modulation(chord_strum));
    const auto chain = [&](std::size_t t = 0) { return engine.track_midi_fx(t); };
    const auto has = [&](const ModAssignment& a) {
        const auto& list = model.modulators().list;
        return std::find(list.begin(), list.end(), a) != list.end();
    };

    // The 1280 column: the row, and the detail under it.
    juce::Component window;
    MidiFxRowComponent row(model);
    window.setSize(960, 72 + 160);
    row.setBounds(0, 0, 960, 72);
    row.detail().setBounds(0, 72, 960, 160);
    window.addAndMakeVisible(row);
    window.addAndMakeVisible(row.detail());
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);

    double now = 0.0;
    const auto frame = [&] {
        now += 20.0;
        row.tick(model.update(now), now);
    };
    const auto wait = [&](double ms) {
        const double until = now + ms;
        while (now < until) {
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
    const auto click = [&](juce::Component& c, juce::Point<int> at, juce::ModifierKeys down) {
        REQUIRE(c.isShowing());
        CHECK_FALSE(c.getWantsKeyboardFocus());
        const auto p = window.getLocalPoint(&c, at);
        mouse(p, down);
        mouse(p, juce::ModifierKeys());
        frame();
    };
    const auto tap = [&](juce::Component& c) {
        click(c, c.getLocalBounds().getCentre(), juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier));
    };
    const auto right_click = [&](juce::Component& c) {
        click(c, c.getLocalBounds().getCentre(),
              juce::ModifierKeys(juce::ModifierKeys::rightButtonModifier | juce::ModifierKeys::popupMenuClickModifier));
    };
    const auto press = [&](const char* action) {
        e::AppAction a;
        a.name = action;
        a.pressed = true;
        row.perform(*pun::ui::parse_midi_fx_action(a.name), a);
        frame();
    };
    auto& strip = row.edit_strip();
    auto* copy_b = strip.action(static_cast<int>(pun::ui::MidiFxEdit::copy));
    auto* paste_b = strip.action(static_cast<int>(pun::ui::MidiFxEdit::paste));
    REQUIRE(copy_b != nullptr);
    REQUIRE(paste_b != nullptr);
    auto& undo = row.part(K::undo);
    auto& note = row.part(K::note);

    // The edit strip with nothing copied: PASTE unavailable; every button fits.
    right_click(row.part(K::tile, 0));
    REQUIRE(row.row_ui().mode() == Mode::edit);
    CHECK(copy_b->text() == "COPY");
    CHECK(paste_b->text() == "PASTE");
    CHECK(paste_b->unavailable());
    CHECK(strip.delete_button().getRight() <= strip.done_button().getX());

    // COPY: the strip closes, the note says so (no UNDO); the clipboard
    // holds the ARP and its pinned assignment.
    tap(*copy_b);
    CHECK(row.row_ui().mode() == Mode::row);
    CHECK(row.note_text() == "ARP COPIED");
    CHECK(note.isVisible());
    CHECK_FALSE(undo.isVisible());
    REQUIRE(row.clipboard());
    CHECK(row.clipboard()->settings.type == MidiFxType::arp);
    CHECK(row.clipboard()->settings.params.values[ArpMidiEffect::gate] == 0.3f);
    REQUIRE(row.clipboard()->mods.size() == 1);
    CHECK(row.clipboard()->mods[0] == arp_gate);
    // Beside the ARP's tile, never over it.
    CHECK(note.getX() >= row.part(K::tile, 0).getRight());
    wait(mfx::copy_note_ms + 40.0);
    CHECK(row.note_text().isEmpty());
    CHECK_FALSE(note.isVisible());

    // PASTE ARP over the CHORD from its strip: the CHORD's assignment goes,
    // the ARP's comes aimed at slot 2; the row back; the note and UNDO, the
    // tile flashing.
    right_click(row.part(K::tile, 1));
    CHECK(paste_b->text() == "PASTE ARP");
    CHECK_FALSE(paste_b->unavailable());
    CHECK(strip.delete_button().getRight() <= strip.done_button().getX());
    tap(*paste_b);
    CHECK(row.row_ui().mode() == Mode::row);
    CHECK(chain().slots[1].type == MidiFxType::arp);
    CHECK(chain().slots[1].params.values[ArpMidiEffect::latch] == 1.0f);
    CHECK_FALSE(has(chord_strum));
    CHECK(has(mod(0, 0, 1, ArpMidiEffect::gate, 0.25f)));
    CHECK(row.note_text() == "ARP PASTED OVER CHORD");
    REQUIRE(undo.isVisible());
    CHECK(row.row_ui().flash() == 1u);
    {
        const auto tile = row.part(K::tile, 1).getBounds();
        CHECK((undo.getRight() <= tile.getX() || note.getX() >= tile.getRight()));
    }
    // UNDO: the CHORD back with its Strum and its assignment, the pasted one gone.
    tap(undo);
    CHECK(chain().slots[1].type == MidiFxType::chord);
    CHECK(chain().slots[1].params.values[ChorderMidiEffect::strum] == 40.0f);
    CHECK(has(chord_strum));
    CHECK_FALSE(has(mod(0, 0, 1, ArpMidiEffect::gate, 0.25f)));
    CHECK(row.note_text() == "UNDONE \xc2\xb7 CHORD BACK IN SLOT 2");
    CHECK_FALSE(undo.isVisible());
    CHECK_FALSE(row.last_paste());

    // + ADD: PASTE ARP first; it fills slot 3; UNDO empties it again.
    tap(row.part(K::add));
    REQUIRE(row.row_ui().mode() == Mode::add);
    auto& paste_add = row.part(K::paste);
    REQUIRE(paste_add.isVisible());
    CHECK(paste_add.getRight() < row.part(K::pick, 0).getX());
    tap(paste_add);
    CHECK(row.row_ui().mode() == Mode::row);
    CHECK(chain().slots[2].type == MidiFxType::arp);
    CHECK(has(mod(0, 0, 2, ArpMidiEffect::gate, 0.25f)));
    CHECK(row.note_text() == "ARP PASTED TO SLOT 3");
    tap(undo);
    CHECK(chain().slots[2].type == MidiFxType::none);
    CHECK_FALSE(has(mod(0, 0, 2, ArpMidiEffect::gate, 0.25f)));
    CHECK(row.note_text() == "UNDONE \xc2\xb7 SLOT 3 EMPTY AGAIN");
    // REPLACE's strip has no PASTE (the edit strip has).
    right_click(row.part(K::tile, 1));
    tap(*strip.action(static_cast<int>(pun::ui::MidiFxEdit::replace)));
    REQUIRE(row.row_ui().mode() == Mode::replace);
    CHECK_FALSE(row.part(K::paste).isVisible());
    tap(row.part(K::cancel)); // back to the edit strip
    REQUIRE(row.row_ui().mode() == Mode::edit);
    tap(strip.done_button());
    REQUIRE(row.row_ui().mode() == Mode::row);

    // Another track: + ADD's PASTE fills its empty chain, re-aimed there;
    // the note and UNDO are that track's. Back on T01 they are gone.
    REQUIRE(model.select_track(1));
    frame();
    tap(row.part(K::add));
    tap(row.part(K::paste));
    CHECK(chain(1).slots[0].type == MidiFxType::arp);
    CHECK(chain(1).slots[0].params.values[ArpMidiEffect::gate] == 0.3f);
    CHECK(has(mod(0, 1, 0, ArpMidiEffect::gate, 0.25f)));
    CHECK(undo.isVisible());
    REQUIRE(model.select_track(0));
    frame();
    CHECK_FALSE(undo.isVisible());
    CHECK(row.note_text().isEmpty());
    press("midifx_undo"); // not this track's paste
    CHECK(chain(1).slots[0].type == MidiFxType::arp);

    // Learned: COPY the last-touched slot (the CHORD, its body tapped),
    // PASTE onto another touched one (the ARP), UNDO.
    tap(row.part(K::tile, 1)); // opens its detail: touched
    press("midifx_copy");
    REQUIRE(row.clipboard());
    CHECK(row.clipboard()->settings.type == MidiFxType::chord);
    CHECK(row.note_text() == "CHORD COPIED");
    tap(row.part(K::tile, 0));
    press("midifx_paste");
    CHECK(chain().slots[0].type == MidiFxType::chord);
    CHECK(chain().slots[0].params.values[ChorderMidiEffect::strum] == 40.0f);
    CHECK(has(mod(1, 0, 0, ChorderMidiEffect::strum, 0.5f)));
    CHECK_FALSE(has(arp_gate));
    CHECK(row.note_text() == "CHORD PASTED OVER ARP");
    press("midifx_undo");
    CHECK(chain().slots[0].type == MidiFxType::arp);
    CHECK(chain().slots[0].params.values[ArpMidiEffect::gate] == 0.3f);
    CHECK(has(arp_gate));
    CHECK_FALSE(has(mod(1, 0, 0, ChorderMidiEffect::strum, 0.5f)));
    // + ADD touches the empty slot at the end: a learned PASTE fills it
    // (once the strip is closed).
    tap(row.part(K::add));
    press("midifx_paste"); // a strip open: nothing
    CHECK(chain().slots[2].type == MidiFxType::none);
    tap(row.part(K::cancel));
    press("midifx_paste");
    CHECK(chain().slots[2].type == MidiFxType::chord);
    press("midifx_undo");
    CHECK(chain().slots[2].type == MidiFxType::none);

    // A set load: the clipboard is the row's, it outlives the set.
    REQUIRE(engine.restore_set(e::SetState{}));
    model.set_opened();
    frame();
    REQUIRE(chain().slots[0].type == MidiFxType::none);
    REQUIRE(row.clipboard());
    tap(row.part(K::add));
    tap(row.part(K::paste));
    CHECK(chain().slots[0].type == MidiFxType::chord);
    CHECK(chain().slots[0].params.values[ChorderMidiEffect::strum] == 40.0f);
    wait(mfx::undo_ms + 40.0);
    CHECK_FALSE(undo.isVisible());

    // Learning: UNDO at the row's end, a learn target; a right-click opens
    // the edit strip, whose COPY and PASTE are targets; DONE closes it.
    pun::ui::LearnSession learn;
    row.set_learn(&learn);
    learn.start();
    frame();
    REQUIRE(undo.isVisible());
    CHECK(undo.getRight() == 960 - 4);
    tap(undo);
    CHECK(learn.target() == "midifx_undo");
    CHECK(chain().slots[0].type == MidiFxType::chord); // nothing taken back
    right_click(row.part(K::tile, 0));
    REQUIRE(row.row_ui().mode() == Mode::edit);
    tap(*copy_b);
    CHECK(learn.target() == "midifx_copy");
    tap(*paste_b);
    CHECK(learn.target() == "midifx_paste");
    CHECK(chain().slots[0].type == MidiFxType::chord);
    tap(strip.done_button());
    CHECK(row.row_ui().mode() == Mode::row);
    learn.stop();
    frame();
    CHECK_FALSE(undo.isVisible());

    CHECK_FALSE(row.hasKeyboardFocus(true));
    window.removeFromDesktop();
}
