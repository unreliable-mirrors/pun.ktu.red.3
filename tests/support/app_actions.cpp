// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "support/app_actions.hpp"

#include <pun/engine/effect.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/ui/about_view.hpp>
#include <pun/ui/clip_bar.hpp>
#include <pun/ui/feedback.hpp>
#include <pun/ui/from_set_panel.hpp>
#include <pun/ui/hum_preview.hpp>
#include <pun/ui/keymap_edit.hpp>
#include <pun/ui/licence_view.hpp>
#include <pun/ui/master_tab.hpp>
#include <pun/ui/midi_fx_row.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/scene_clip_list.hpp>
#include <pun/ui/scenes_view.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/song_chain.hpp>
#include <pun/ui/sound_in.hpp>
#include <pun/ui/switcher.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/track_fx.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/visuals.hpp>

namespace pun::test {

std::vector<std::string> every_app_action()
{
    namespace e = pun::engine;
    namespace u = pun::ui;
    std::vector<std::string> names;
    const auto add = [&](std::string n) { names.push_back(std::move(n)); };
    // The bar (0070); UNDO / REDO (issue #451).
    for (const auto n : {u::bar_action::play, u::bar_action::stop, u::bar_action::play_stop, u::bar_action::view,
                         u::bar_action::tempo_down, u::bar_action::tempo_up, u::bar_action::tap, u::bar_action::meter,
                         u::bar_action::launch_q, u::bar_action::click, u::bar_action::vis, u::bar_action::panic,
                         u::licence_action, u::about_action, u::bar_action::help, u::bar_action::undo,
                         u::bar_action::redo}) {
        add(std::string(n));
    }
    for (const auto& f : u::feedback_entries()) { // issue #382
        add(std::string(f.action));
    }
    // F1-F4.
    for (std::size_t i = 0; i < u::tab_count; ++i) {
        add(std::string(u::tab_action_name(static_cast<u::Tab>(i))));
    }
    // The TRACKS row.
    for (int k = 0; k <= static_cast<int>(u::RowActionKind::duplicate); ++k) {
        add(u::row_action_name({static_cast<u::RowActionKind>(k), 3}));
    }
    // SOUND IN and RECENT SOUNDS.
    for (int k = 0; k <= static_cast<int>(u::SoundActionKind::sounds_pack); ++k) {
        add(u::sound_action_name({static_cast<u::SoundActionKind>(k), 2, "lo-fi"})); // issue #253: a pack's tab
    }
    // The CLIP BAR.
    for (std::size_t i = 0; i < u::clip_bar_action_count; ++i) {
        add(std::string(u::clip_bar_action_name(static_cast<u::ClipBarAction>(i))));
    }
    // TRACK FX: every kind, every effect's controls, pinned too.
    {
        using K = u::TrackFxAction::Kind;
        for (int k = 0; k <= static_cast<int>(K::fx_step); ++k) { // PAGE, VIEW, PRE / POST (#219, #225), the picks and moves (#230), COPY / PASTE (#231), CHOP's steps (#338)
            u::TrackFxAction a;
            a.kind = static_cast<K>(k);
            a.slot = 1;
            a.key = "mix";
            add(u::track_fx_action_name(a));
            a.track = 2;
            add(u::track_fx_action_name(a));
        }
        for (int c = 0; c < static_cast<int>(u::EndCtl::count); ++c) {
            u::TrackFxAction a;
            a.kind = K::end_knob;
            a.knob = static_cast<u::EndCtl>(c);
            add(u::track_fx_action_name(a));
        }
        for (int t = 0; t <= static_cast<int>(e::EffectType::chop); ++t) { // LO-FI: #193; AUTOPAN: #215; DELAY, REVERB: #220; EQ: #228; COMP: #257; GATE: #336; CHOP: #338
            for (const auto& spec : u::track_fx_controls(static_cast<e::EffectType>(t))) {
                u::TrackFxAction a;
                a.kind = K::fx_control;
                a.key = spec.key;
                add(u::track_fx_action_name(a));
            }
        }
    }
    // MASTER.
    for (std::size_t i = 0; i < u::master_ctl_count; ++i) {
        u::MasterAction a;
        a.kind = u::MasterAction::Kind::ctl;
        a.ctl = static_cast<u::MasterCtl>(i);
        add(u::master_action_name(a));
    }
    for (std::size_t i = 0; i < u::master_switch_count; ++i) {
        u::MasterAction a;
        a.kind = u::MasterAction::Kind::sw;
        a.sw = static_cast<u::MasterSwitch>(i);
        add(u::master_action_name(a));
    }
    for (const auto k : {u::MasterAction::Kind::clip, u::MasterAction::Kind::cue_clear}) {
        u::MasterAction a;
        a.kind = k;
        add(u::master_action_name(a));
    }
    // MODULATORS.
    {
        using K = u::ModAction::Kind;
        for (int k = 0; k <= static_cast<int>(K::gate_page); ++k) { // issue #259: SCENE's bars and PAGE too; #299: GATE's page
            u::ModAction a;
            a.kind = static_cast<K>(k);
            a.modulator = 2;
            a.ctl = u::ModCtl::lfo_rate;
            a.step = 3;
            a.row = 4;
            add(u::mod_action_name(a));
            a.handle = u::ModHandle::from;
            add(u::mod_action_name(a));
        }
        for (std::size_t c = 0; c < u::mod_ctl_count; ++c) {
            u::ModAction a;
            a.kind = K::ctl;
            a.ctl = static_cast<u::ModCtl>(c);
            add(u::mod_action_name(a));
        }
        for (int k = 1; k <= e::macro_knob_count; ++k) {
            add(e::macro_knob_action(k));
        }
    }
    // SCENES.
    for (int k = 0; k < static_cast<int>(u::scene_action_kinds); ++k) {
        add(u::scene_action_name({static_cast<u::SceneActionKind>(k), 3, 2}));
    }
    // A cell's clip list (issue #328).
    for (std::size_t i = 0; i < u::clip_list_action_count; ++i) {
        add(std::string(u::clip_list_action_name(static_cast<u::ClipListAction>(i))));
    }
    // The SONG CHAIN and EXPORT.
    for (std::size_t i = 0; i < u::chain_action_count; ++i) {
        add(std::string(u::chain_action_name(static_cast<u::ChainAction>(i))));
    }
    // MIDI FX.
    {
        using K = u::MidiFxAction::Kind;
        for (int k = 0; k <= static_cast<int>(K::paste); ++k) { // COPY / PASTE (#234; UNDO went, #453)
            u::MidiFxAction a;
            a.kind = static_cast<K>(k);
            a.slot = 2;
            a.key = "gate";
            add(u::midi_fx_action_name(a));
            a.track = 4;
            add(u::midi_fx_action_name(a));
        }
        for (int t = 0; t <= static_cast<int>(e::MidiFxType::glide); ++t) {
            for (const auto& spec : u::midi_fx_controls(static_cast<e::MidiFxType>(t))) {
                u::MidiFxAction a;
                a.kind = K::control;
                a.key = spec.key;
                add(u::midi_fx_action_name(a));
            }
        }
    }
    // SHAPE.
    for (std::size_t i = 0; i < u::shape_ctl_count; ++i) {
        add(u::shape_action_name(static_cast<u::ShapeCtl>(i)));
    }
    for (int h = 1; h <= static_cast<int>(u::Handle::pitch); ++h) {
        for (const auto slot : {e::SoundSlot::a, e::SoundSlot::b}) {
            for (const auto env : {u::EnvView::amp, u::EnvView::filter, u::EnvView::fm, u::EnvView::pitch}) {
                add(u::shape_handle_action_name(static_cast<u::Handle>(h), slot, env));
            }
        }
    }
    for (const auto n : {u::shape_page_action, u::shape_zoom_action, u::shape_scroll_action, u::shape_tempo_set_action}) {
        add(std::string(n));
    }
    // VISUALS.
    {
        using K = u::visuals::VisAction::Kind;
        for (int k = 0; k <= static_cast<int>(K::strip); ++k) {
            for (int arg = 0; arg < 3; ++arg) {
                add(u::visuals::action_name({static_cast<K>(k), arg}));
            }
        }
    }
    // FROM SET (issue #450).
    for (std::size_t i = 0; i < u::from_set_ctl_count; ++i) {
        add(std::string(u::from_set_action_name(static_cast<u::FromSetCtl>(i))));
    }
    // The keymap editor (issue #201), EDIT KEYMAP first.
    for (auto& n : u::keymap_action_names()) {
        add(std::move(n));
    }
    // HUM TO CLIP's preview (issue #356).
    for (std::size_t i = 0; i < u::hum_ctl_count; ++i) {
        add(std::string(u::hum_action_name(static_cast<u::HumCtl>(i))));
    }
    return names;
}

} // namespace pun::test
