// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// MIDI learn: find, list and clear bindings (issue #181, ADR 0206). The
// words for controls and actions (every app action the app knows has a
// readable name), the MAPPINGS list (learned sorted MIDI then keys, the
// defaults apart), finding a control's binding (WHAT'S MAPPED?), FORGET,
// CLEAR LEARNED keeping the defaults, RESET ALL, the notes-taken warning,
// and the learn session's flash.

#include <pun/engine/effect.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/ui/clip_bar.hpp>
#include <pun/ui/feedback.hpp>
#include <pun/ui/from_set_panel.hpp>
#include <pun/ui/about_view.hpp>
#include <pun/ui/licence_view.hpp>
#include <pun/ui/mapping_list.hpp>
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

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

namespace e = pun::engine;
namespace u = pun::ui;

namespace {

// Every app action name the app performs (FrameComponent::perform_app_action
// and the blocks' parsers), one of each kind and control.
std::vector<std::string> every_app_action()
{
    std::vector<std::string> names;
    const auto add = [&](std::string n) { names.push_back(std::move(n)); };
    // The bar (0070).
    for (const auto n : {u::bar_action::play, u::bar_action::stop, u::bar_action::play_stop, u::bar_action::view,
                         u::bar_action::tempo_down, u::bar_action::tempo_up, u::bar_action::tap, u::bar_action::meter, u::bar_action::launch_q, u::bar_action::click,
                         u::bar_action::vis, u::bar_action::panic, u::licence_action, u::about_action, u::bar_action::help}) {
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
    return names;
}

e::Mapping with(e::Mapping m, std::string control, e::Action action)
{
    m.bindings.insert(m.bindings.begin(), e::Binding{std::move(control), std::move(action)});
    return m;
}

} // namespace

TEST_CASE("mapping list: every app action has a readable name", "[ui][mapping_list]")
{
    const auto names = every_app_action();
    REQUIRE(names.size() > 300);
    std::string unknown;
    for (const auto& n : names) {
        const auto w = u::app_action_words(n);
        CHECK_FALSE(w.text.empty());
        if (!w.known) {
            unknown += n + " (" + w.text + ")\n";
        }
        CHECK(w.text.find('_') == std::string::npos);
    }
    INFO("actions without a readable name:\n" << unknown);
    CHECK(unknown.empty());
    // An unknown name is not known (so a new family fails the test above).
    CHECK_FALSE(u::app_action_words("zzz_thing").known);
    CHECK_FALSE(u::app_action_words("trackfx_wobble").known);
}

TEST_CASE("mapping list: controls and actions as words", "[ui][mapping_list]")
{
    CHECK(u::control_words("midi:ch1:note:48") == "C2 CH1");
    CHECK(u::control_words("midi:ch1:note:48", true) == "C2 (CH1)");
    CHECK(u::control_words("midi:ch1:cc:21") == "CC 21 CH1");
    CHECK(u::control_words("midi:ch2:pitch") == "PITCH BEND CH2");
    CHECK(u::control_words("key:M") == "KEY M");
    CHECK(u::control_words("key:Escape") == "KEY ESC");
    CHECK(u::control_words("midi:*:note:*") == "ANY NOTE ANY CH");
    CHECK(u::control_words("midi:*:cc:70", true) == "CC 70 (ANY CH)");

    CHECK(u::app_action_words("trackfx_fx1_on").text == "TRACK FX SLOT 1 ON");
    CHECK(u::app_action_words("trackfx_t03_fx2_on").text == "TRACK FX TRACK 3 SLOT 2 ON");
    CHECK(u::app_action_words("mod_macro_k1").text == "MACRO KNOB K1");
    CHECK(u::app_action_words("mod_m03_lfo_rate").text == "MOD M3 LFO RATE");
    CHECK(u::app_action_words("mod_m13_scene_v04").text == "MOD M13 SCENE VALUE 4"); // issue #259
    CHECK(u::app_action_words("mod_m13_scene_default").text == "MOD M13 SCENE DEFAULT");
    CHECK(u::app_action_words("mod_scene_next").text == "MOD SCENE NEXT");
    CHECK(u::app_action_words("mod_m03_gate_low_to").text == "MOD M3 GATE LOW TO"); // issue #299
    CHECK(u::app_action_words("mod_gate_page").text == "MOD GATE PAGE");
    CHECK(u::app_action_words("play_stop").text == "PLAY / STOP");
    CHECK(u::app_action_words("master_delay_fdbk").text == "MASTER DELAY FEEDBACK");
    CHECK(u::app_action_words("scene_launch_3").text == "SCENE LAUNCH 3");

    CHECK(u::action_words(e::play_note_action(-1)) == "PLAYS NOTES");
    CHECK(u::action_words(e::play_note_action(60, 100, true)) == "NOTE C3");
    CHECK(u::action_words(e::octave_action(1)) == "OCTAVE +1");
    CHECK(u::action_words(e::octave_action(-1)) == "OCTAVE -1");
    CHECK(u::action_words(e::panic_action(false, 2)) == "PANIC");
    CHECK(u::action_words(e::app_action("trackfx_fx1_on")) == "TRACK FX SLOT 1 ON");
}

TEST_CASE("mapping list: learned sorted MIDI then keys, the defaults apart", "[ui][mapping_list]")
{
    auto m = e::default_mapping();
    CHECK(u::list_mappings(m).learned.empty());
    CHECK(u::list_mappings(m).defaults.size() == m.bindings.size());
    CHECK(u::learned_count(m) == 0);

    m = u::learn_binding(m, "midi:ch1:cc:21", "trackfx_level", true);
    m = u::learn_binding(m, "midi:ch1:note:48", "trackfx_fx1_on");
    m = u::learn_binding(m, "midi:ch2:note:36", "play");
    m = with(m, "key:M", e::app_action("track_mute_selected")); // a hand-edited key
    m = u::learn_binding(m, "midi:ch1:note:50", "stop");

    const auto list = u::list_mappings(m);
    REQUIRE(list.learned.size() == 5);
    CHECK(list.learned[0].control == "midi:ch1:note:48");
    CHECK(list.learned[0].control_text == "C2 CH1");
    CHECK(list.learned[0].action_text == "TRACK FX SLOT 1 ON");
    CHECK(list.learned[0].app == "trackfx_fx1_on");
    CHECK(list.learned[0].learned);
    CHECK(list.learned[1].control == "midi:ch1:note:50");
    CHECK(list.learned[2].control == "midi:ch1:cc:21");
    CHECK(list.learned[2].control_text == "CC 21 CH1");
    CHECK(list.learned[2].action_text == "TRACK FX LEVEL");
    CHECK(list.learned[3].control == "midi:ch2:note:36");
    CHECK(list.learned[4].control_text == "KEY M");
    CHECK(u::learned_count(m) == 5);

    // The defaults, greyed: keyboard notes, octave keys, scene keys, Esc Esc,
    // MIDI notes playing, the macro knobs.
    REQUIRE(list.defaults.size() == e::default_mapping().bindings.size());
    CHECK(list.defaults[0].control_text == "KEY A");
    CHECK(list.defaults[0].action_text == "NOTE C3");
    CHECK_FALSE(list.defaults[0].learned);
    bool esc = false;
    bool notes = false;
    bool k1 = false;
    std::vector<std::string> scene_rows;
    for (const auto& r : list.defaults) {
        esc = esc || (r.control_text == "KEY ESC ESC" && r.action_text == "PANIC");
        notes = notes || (r.control_text == "ANY NOTE ANY CH" && r.action_text == "PLAYS NOTES");
        k1 = k1 || (r.control_text == "CC 70 ANY CH" && r.action_text == "MACRO KNOB K1");
        if (r.action_text.starts_with("SCENE LAUNCH")) {
            scene_rows.push_back(r.control_text + " > " + r.action_text);
        }
    }
    CHECK(esc);
    CHECK(notes);
    CHECK(k1);
    // ADR 0406: the scene keys as they work, Shift+1-8; no 9 or 0.
    CHECK(scene_rows == std::vector<std::string>{"KEY SHIFT+1 > SCENE LAUNCH 1", "KEY SHIFT+2 > SCENE LAUNCH 2",
                                                 "KEY SHIFT+3 > SCENE LAUNCH 3", "KEY SHIFT+4 > SCENE LAUNCH 4",
                                                 "KEY SHIFT+5 > SCENE LAUNCH 5", "KEY SHIFT+6 > SCENE LAUNCH 6",
                                                 "KEY SHIFT+7 > SCENE LAUNCH 7", "KEY SHIFT+8 > SCENE LAUNCH 8"});
}

TEST_CASE("mapping list: find a control's binding (WHAT'S MAPPED?)", "[ui][mapping_list]")
{
    auto m = u::learn_binding(e::default_mapping(), "midi:ch1:note:48", "trackfx_fx1_on");

    auto info = u::find_control(m, "midi:ch1:note:48");
    CHECK(info.kind == u::ControlInfo::Kind::learned);
    CHECK(info.app == "trackfx_fx1_on");
    CHECK(info.line == "C2 (CH1) " + std::string(u::mapping_arrow) + " TRACK FX SLOT 1 ON");

    info = u::find_control(m, "midi:ch1:note:49");
    CHECK(info.kind == u::ControlInfo::Kind::plays_notes);
    CHECK(info.line == "C#2 (CH1) PLAYS NOTES");
    CHECK(info.app.empty());

    info = u::find_control(m, "midi:ch1:cc:21");
    CHECK(info.kind == u::ControlInfo::Kind::not_mapped);
    CHECK(info.line == "CC 21 (CH1) NOT MAPPED");

    info = u::find_control(m, "midi:ch3:cc:70");
    CHECK(info.kind == u::ControlInfo::Kind::builtin);
    CHECK(info.app == "mod_macro_k1");
    CHECK(info.line == "CC 70 (CH3) " + std::string(u::mapping_arrow) + " MACRO KNOB K1 (DEFAULT)");

    info = u::find_control(m, "key:M");
    CHECK(info.kind == u::ControlInfo::Kind::not_mapped);
    CHECK(info.line == "KEY M NOT MAPPED");

    info = u::find_control(m, "key:A");
    CHECK(info.kind == u::ControlInfo::Kind::builtin);
    CHECK(info.action_text == "NOTE C3");

    // As the mapper resolves it.
    const e::InputMapper mapper(m);
    CHECK(u::resolve_binding(m, "midi:ch1:note:48") == &m.bindings[0]);
    CHECK(mapper.find("midi:ch1:note:48")->action == u::resolve_binding(m, "midi:ch1:note:48")->action);
    CHECK(mapper.find("midi:ch5:cc:3")->action == u::resolve_binding(m, "midi:ch5:cc:3")->action);
}

TEST_CASE("mapping list: forget, clear learned keeping the defaults, reset all", "[ui][mapping_list]")
{
    auto m = e::default_mapping();
    m.macro_jump = 0x5;
    m.octave_min = -2;
    m = u::learn_binding(m, "midi:ch1:note:48", "trackfx_fx1_on");
    m = u::learn_binding(m, "midi:ch1:cc:21", "trackfx_level", true);
    m = u::learn_binding(m, "midi:ch1:note:36", "scene_launch_1");
    // A part's FORGET (0104) takes K1's default away too.
    m = u::forget_binding(m, "mod_macro_k1");
    REQUIRE(m.bindings.size() == e::default_mapping().bindings.size() + 3 - 1);
    REQUIRE(u::learned_count(m) == 3);

    // FORGET one control: the rest stays, a default can't be forgotten.
    auto f = u::forget_control(m, "midi:ch1:note:48");
    CHECK(u::learned_count(f) == 2);
    CHECK(u::find_control(f, "midi:ch1:note:48").kind == u::ControlInfo::Kind::plays_notes);
    CHECK(u::forget_control(f, "midi:*:note:*") == f);
    CHECK(u::forget_control(f, "key:A") == f);

    // CLEAR LEARNED: the defaults (all of them), the settings kept.
    const auto c = u::clear_learned(m);
    CHECK(u::learned_count(c) == 0);
    CHECK(c.bindings == e::default_mapping().bindings);
    CHECK(c.macro_jump == 0x5);
    CHECK(c.octave_min == -2);

    // RESET ALL: the default mapping, PICKUP / JUMP too.
    CHECK(u::reset_mapping() == e::default_mapping());
    CHECK(u::reset_mapping().macro_jump == 0);
}

TEST_CASE("mapping list: the warning when a learned note stops playing notes", "[ui][mapping_list]")
{
    const auto d = e::default_mapping();
    CHECK(u::notes_taken_warning(d, "midi:ch1:note:48") == "C2 WON'T PLAY NOTES ANY MORE");
    CHECK_FALSE(u::notes_taken_warning(d, "midi:ch1:cc:21").has_value());
    CHECK_FALSE(u::notes_taken_warning(d, "key:A").has_value());
    // Already taken: no warning.
    const auto m = u::learn_binding(d, "midi:ch1:note:48", "trackfx_fx1_on");
    CHECK_FALSE(u::notes_taken_warning(m, "midi:ch1:note:48").has_value());
    // No notes pattern: no warning.
    auto no_notes = d;
    std::erase_if(no_notes.bindings, [](const e::Binding& b) { return b.control == "midi:*:note:*"; });
    CHECK_FALSE(u::notes_taken_warning(no_notes, "midi:ch1:note:48").has_value());
}

TEST_CASE("mapping list: the learn session flashes the bound part, only with nothing picked", "[ui][mapping_list]")
{
    u::LearnSession s;
    s.flash("trackfx_fx1_on", 0.0);
    CHECK(s.marked().empty()); // learn is off
    s.start();
    s.flash("trackfx_fx1_on", 1000.0);
    s.tick(1000.0);
    CHECK(s.marked("trackfx_fx1_on"));
    CHECK(s.target().empty()); // nothing is picked: nothing is rebound
    s.tick(1000.0 + u::LearnSession::flash_on_ms + 1.0);
    CHECK(s.marked().empty());
    CHECK(s.flashing() == "trackfx_fx1_on");
    s.tick(1000.0 + 2.0 * u::LearnSession::flash_on_ms + 1.0);
    CHECK(s.marked("trackfx_fx1_on"));
    s.tick(1000.0 + 2.0 * u::LearnSession::flash_on_ms * u::LearnSession::flash_count + 1.0);
    CHECK(s.marked().empty());
    CHECK(s.flashing().empty());
    // A picked part is marked; it stops a flash and takes no flash.
    s.flash("play", 5000.0);
    s.select("stop");
    CHECK(s.marked() == "stop");
    s.flash("play", 5000.0);
    s.tick(5000.0);
    CHECK(s.marked() == "stop");
    CHECK_FALSE(s.marked(""));
}
