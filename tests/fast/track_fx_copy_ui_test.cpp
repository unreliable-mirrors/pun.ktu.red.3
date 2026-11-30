// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// COPY / PASTE an effect on the TRACK FX tab (issue #231; ADR 0268, 0270,
// 0271) through a real window's peer and the engine: the edit strip's COPY
// (its note line) and PASTE ("PASTE" unavailable with nothing copied, then
// "PASTE DISTORTION" over the slot's effect: the strip closes, the note box
// and UNDO); + ADD's PASTE first; the picked slot's COPY and PASTE over its
// dimmed tiles; Ctrl+C (only while a slot is picked); UNDO taking a paste
// back with the replaced effect's settings and assignments (the pasted
// ones removed; an empty slot empty again); modulation copied and re-aimed,
// across tracks; the learned trackfx_copy / trackfx_paste (the last touched
// slot) and trackfx_move_undo; the overflow note; the clipboard surviving a
// set load; learning the picked slot's COPY / PASTE.

#include "TrackFx.h"

#include "support/desktop_window.hpp"
#include "support/pump_messages.hpp"

#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>

using pun::app::TfxPart;
using pun::app::TrackFxComponent;
using pun::engine::EffectType;
using pun::engine::ModAssignment;
using K = TfxPart::Kind;
using Mode = pun::ui::TrackFxUi::Mode;
namespace e = pun::engine;

namespace {

ModAssignment mod(std::size_t m, std::size_t track, std::size_t slot, std::size_t param, float to)
{
    ModAssignment a;
    a.modulator = static_cast<std::uint8_t>(m);
    a.target = e::track_fx_address(track, slot, param);
    a.to = to;
    return a;
}

} // namespace

TEST_CASE("track fx ui: COPY / PASTE an effect with its modulation, + ADD's PASTE, the picked slot, UNDO, learn",
          "[ui][track_fx][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    for (std::size_t m = 0; m < 2; ++m) {
        REQUIRE(model.set_modulator(m, e::default_modulator_settings(e::ModType::lfo)));
    }

    // T01: FILTER, DISTORTION (Drive 18 dB, Mix 60%, M2 on its Mix), TREMOLO
    // (Depth 62%, M1 on it); slot 4 empty.
    REQUIRE(model.set_track_fx(0, 0, EffectType::filter));
    REQUIRE(model.set_track_fx(0, 1, EffectType::distortion));
    REQUIRE(model.set_track_fx(0, 2, EffectType::tremolo));
    REQUIRE(model.set_track_fx_param(0, 1, e::DistortionEffect::drive, 18.0f));
    REQUIRE(model.set_track_fx_mix(0, 1, 0.6f));
    REQUIRE(model.set_track_fx_param(0, 2, e::TremoloEffect::depth, 0.62f));
    const auto dist_mix = mod(1, 0, 1, e::track_fx_mix_param, 0.25f);
    const auto trem_depth = mod(0, 0, 2, e::TremoloEffect::depth, -0.3f);
    REQUIRE(model.assign_modulation(dist_mix));
    REQUIRE(model.assign_modulation(trem_depth));
    const auto chain = [&](std::size_t t = 0) { return engine.track_fx(t); };
    const auto has = [&](const ModAssignment& a) {
        const auto& list = model.modulators().list;
        return std::find(list.begin(), list.end(), a) != list.end();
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
    const auto edit = [&](int slot) {
        tab.part_long_pressed(head(slot));
        frame();
        REQUIRE(tab.tab_ui().mode() == Mode::edit);
    };
    const auto press = [&](const char* action) {
        e::AppAction a;
        a.name = action;
        a.pressed = true;
        tab.perform(*pun::ui::parse_track_fx_action(a.name), a);
        frame();
    };
    auto& strip = tab.edit_strip();
    auto* copy_b = strip.action(static_cast<int>(pun::ui::TrackFxEdit::copy));
    auto* paste_b = strip.action(static_cast<int>(pun::ui::TrackFxEdit::paste));
    REQUIRE(copy_b != nullptr);
    REQUIRE(paste_b != nullptr);

    // The edit strip with nothing copied: PASTE unavailable; every button fits.
    edit(1);
    CHECK(copy_b->text() == "COPY");
    CHECK(paste_b->text() == "PASTE");
    CHECK(paste_b->unavailable());
    CHECK(paste_b->getRight() <= strip.delete_button().getX());
    CHECK(strip.delete_button().getRight() <= strip.done_button().getX());
    tap(*paste_b);
    CHECK(chain().slots[1].type == EffectType::distortion);

    // COPY: DISTORTION with its settings and M2 on its Mix; the strip's note
    // line says so and it stays; PASTE is "PASTE DISTORTION", over this one.
    tap(*copy_b);
    REQUIRE(tab.clipboard());
    CHECK(tab.clipboard()->settings.type == EffectType::distortion);
    CHECK(tab.clipboard()->settings.mix == 0.6f);
    REQUIRE(tab.clipboard()->mods.size() == 1);
    CHECK(tab.clipboard()->mods[0] == dist_mix);
    CHECK(tab.strip_note() == "DISTORTION COPIED");
    CHECK(tab.tab_ui().mode() == Mode::edit);
    CHECK(paste_b->text() == "PASTE DISTORTION");
    CHECK_FALSE(paste_b->unavailable());
    CHECK(paste_b->detail() == "OVER DISTORTION");
    CHECK(paste_b->getRight() <= strip.delete_button().getX());
    tap(strip.done_button());
    REQUIRE(tab.tab_ui().mode() == Mode::slots);

    // + ADD on the empty slot 4: PASTE DISTORTION first. It fills the slot
    // with the settings and M2 aimed at slot 4; the strip closes; the note
    // box and UNDO at the slot.
    tap(head(3));
    REQUIRE(tab.tab_ui().mode() == Mode::add);
    auto& paste_add = tab.part(K::paste_add);
    REQUIRE(paste_add.isShowing());
    CHECK(paste_add.getRight() < tab.part(K::pick, 0).getX());
    tap(paste_add);
    CHECK(tab.tab_ui().mode() == Mode::slots);
    auto s4 = chain().slots[3];
    CHECK(s4.type == EffectType::distortion);
    CHECK(s4.mix == 0.6f);
    CHECK(s4.params.values[e::DistortionEffect::drive] == 18.0f);
    CHECK(has(mod(1, 0, 3, e::track_fx_mix_param, 0.25f)));
    CHECK(has(dist_mix));
    CHECK(tab.toast() == "DISTORTION PASTED TO SLOT 4");
    REQUIRE(tab.part(K::move_undo).isShowing());
    CHECK(tab.move_flash_frame().intersects(head(3).getBounds()));
    // UNDO: slot 4 empty again, its assignment gone.
    tap(tab.part(K::move_undo));
    CHECK(chain().slots[3].type == EffectType::none);
    CHECK_FALSE(has(mod(1, 0, 3, e::track_fx_mix_param, 0.25f)));
    CHECK(tab.toast() == juce::String(juce::CharPointer_UTF8("UNDONE \xc2\xb7 SLOT 4 EMPTY AGAIN")));
    CHECK_FALSE(tab.part(K::move_undo).isVisible()); // one step
    frames(static_cast<int>(pun::ui::track_fx::undone_note_ms / 20.0) + 2);
    CHECK(tab.toast().isEmpty());

    // The picked slot: COPY and PASTE DISTORTION over its dimmed tiles,
    // under its head. PASTE over TREMOLO: M1 on TREMOLO goes, M2 comes aimed
    // at slot 3; the pick stays.
    name(2);
    REQUIRE(tab.tab_ui().picked() == 2u);
    auto& pick_copy = tab.part(K::pick_copy);
    auto& pick_paste = tab.part(K::pick_paste);
    REQUIRE(pick_copy.isShowing());
    REQUIRE(pick_paste.isShowing());
    const auto slot3 = juce::Rectangle<int>(head(2).getX(), head(2).getY(), head(2).getWidth(),
                                            tab.tab_layout().slots[2].h);
    CHECK(slot3.contains(pick_copy.getBounds()));
    CHECK(slot3.contains(pick_paste.getBounds()));
    CHECK(pick_copy.getY() >= head(2).getBottom());
    CHECK(pick_paste.getY() > pick_copy.getBottom());
    tap(pick_paste);
    CHECK(chain().slots[2].type == EffectType::distortion);
    CHECK_FALSE(has(trem_depth));
    CHECK(has(mod(1, 0, 2, e::track_fx_mix_param, 0.25f)));
    CHECK(tab.toast() == "DISTORTION PASTED OVER TREMOLO");
    CHECK(tab.tab_ui().picked() == 2u);
    // UNDO: TREMOLO back with its Depth and M1; the pasted M2 gone.
    REQUIRE(tab.part(K::move_undo).isShowing());
    tap(tab.part(K::move_undo));
    CHECK(chain().slots[2].type == EffectType::tremolo);
    CHECK(chain().slots[2].params.values[e::TremoloEffect::depth] == 0.62f);
    CHECK(has(trem_depth));
    CHECK_FALSE(has(mod(1, 0, 2, e::track_fx_mix_param, 0.25f)));
    CHECK(tab.toast() == juce::String(juce::CharPointer_UTF8("UNDONE \xc2\xb7 TREMOLO BACK IN SLOT 3")));

    // Ctrl+C while picked: TREMOLO with M1; the note box says so (no UNDO).
    REQUIRE(tab.tab_ui().picked() == 2u);
    CHECK(tab.key_copy_paste(false));
    frame();
    REQUIRE(tab.clipboard());
    CHECK(tab.clipboard()->settings.type == EffectType::tremolo);
    REQUIRE(tab.clipboard()->mods.size() == 1);
    CHECK(tab.clipboard()->mods[0] == trem_depth);
    CHECK(tab.toast() == "TREMOLO COPIED");
    CHECK_FALSE(tab.part(K::move_undo).isVisible());
    CHECK(pick_paste.isShowing()); // PASTE TREMOLO now
    // Without a pick, Ctrl+C / Ctrl+V aren't the tab's.
    name(2);
    REQUIRE_FALSE(tab.tab_ui().picked());
    CHECK_FALSE(tab.key_copy_paste(true));
    CHECK_FALSE(pick_copy.isVisible());

    // Across tracks: T02's empty slot 1 from + ADD: TREMOLO with its Depth,
    // M1 aimed at T02 slot 1.
    REQUIRE(model.select_track(1));
    frames(2);
    press("trackfx_paste"); // nothing touched on T02 yet: nothing
    CHECK(chain(1).slots[0].type == EffectType::none);
    tap(head(0));
    REQUIRE(tab.part(K::paste_add).isShowing());
    tap(tab.part(K::paste_add));
    CHECK(chain(1).slots[0].type == EffectType::tremolo);
    CHECK(chain(1).slots[0].params.values[e::TremoloEffect::depth] == 0.62f);
    CHECK(has(mod(0, 1, 0, e::TremoloEffect::depth, -0.3f)));
    CHECK(has(trem_depth));
    // Learned: COPY / PASTE the last touched slot (the pasted one), UNDO.
    REQUIRE(model.set_track_fx_param(1, 0, e::TremoloEffect::depth, 0.2f));
    press("trackfx_copy");
    CHECK(tab.toast() == "TREMOLO COPIED");
    CHECK(tab.clipboard()->settings.params.values[e::TremoloEffect::depth] == 0.2f);
    REQUIRE(model.set_track_fx_param(1, 0, e::TremoloEffect::depth, 0.9f));
    press("trackfx_paste");
    CHECK(tab.toast() == "TREMOLO PASTED OVER TREMOLO");
    CHECK(chain(1).slots[0].params.values[e::TremoloEffect::depth] == 0.2f);
    CHECK(has(mod(0, 1, 0, e::TremoloEffect::depth, -0.3f)));
    press("trackfx_move_undo");
    CHECK(chain(1).slots[0].params.values[e::TremoloEffect::depth] == 0.9f);
    CHECK(has(mod(0, 1, 0, e::TremoloEffect::depth, -0.3f))); // the replaced one's, back

    // The edit strip's PASTE over FILTER on T01: the strip closes on the
    // slot, the note box says what went.
    REQUIRE(model.select_track(0));
    frames(2);
    edit(0);
    CHECK(paste_b->text() == "PASTE TREMOLO");
    CHECK(paste_b->detail() == "OVER FILTER");
    tap(*paste_b);
    CHECK(tab.tab_ui().mode() == Mode::slots);
    CHECK(chain().slots[0].type == EffectType::tremolo);
    CHECK(tab.toast() == "TREMOLO PASTED OVER FILTER");
    tap(tab.part(K::move_undo));
    CHECK(chain().slots[0].type == EffectType::filter);

    // No free assignment slots: the effect pastes, the note says what didn't.
    while (model.modulators().assignments < e::mod_assignment_capacity) {
        const auto n = model.modulators().assignments;
        REQUIRE(model.assign_modulation(mod(1, 4 + n / 72, (n / 9) % 8, n % 9, 0.1f)));
    }
    tap(head(3));
    REQUIRE(tab.tab_ui().mode() == Mode::add);
    tap(tab.part(K::paste_add));
    CHECK(chain().slots[3].type == EffectType::tremolo);
    CHECK_FALSE(has(mod(0, 0, 3, e::TremoloEffect::depth, -0.3f)));
    CHECK(tab.toast() == juce::String(juce::CharPointer_UTF8(
                             "TREMOLO PASTED TO SLOT 4 \xc2\xb7 1 MODULATION NOT COPIED: NO FREE SLOTS")));

    // A set load: the clipboard is the app's; + ADD offers it on the new set.
    REQUIRE(engine.restore_set(e::SetState{}));
    model.set_opened();
    frames(2);
    REQUIRE(chain().slots[0].type == EffectType::none);
    REQUIRE(tab.clipboard());
    tap(head(0));
    REQUIRE(tab.part(K::paste_add).isShowing());
    tap(tab.part(K::paste_add));
    CHECK(chain().slots[0].type == EffectType::tremolo);
    CHECK(chain().slots[0].params.values[e::TremoloEffect::depth] == 0.2f);

    // MIDI learn: a tap on a name picks it, so the picked slot's COPY and
    // PASTE are targets.
    frames(static_cast<int>(pun::ui::track_fx::move_undo_ms / 20.0) + 2);
    pun::ui::LearnSession learn;
    tab.set_learn(&learn);
    learn.start();
    frame();
    name(0);
    REQUIRE(tab.tab_ui().picked() == 0u);
    REQUIRE(tab.part(K::pick_copy).isShowing());
    tap(tab.part(K::pick_copy));
    CHECK(learn.target() == "trackfx_copy");
    tap(tab.part(K::pick_paste));
    CHECK(learn.target() == "trackfx_paste");
    CHECK(chain().slots[0].type == EffectType::tremolo); // learning: nothing pasted
    learn.stop();
    frame();
}
