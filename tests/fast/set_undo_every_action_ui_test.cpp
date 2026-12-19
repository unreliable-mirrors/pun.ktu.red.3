// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Set-wide UNDO: the guard everywhere (issue #462, ADR 0477 item 11). Every
// mapped app action (the list generated from the code's own tables, as the
// MIDI learn words test reads it) and the keyboard shortcuts, run against the
// blocks the frame routes them to (FrameComponent::perform_app_action and
// keyPressed, mirrored here) on a realistic set: nine tracks with every kind
// of sound SHAPE edits (A and B, a loop, OSC A and B, a keymap, SPEECH,
// SLICES, WARP, BARS, a shaped sample), TRACK FX, MIDI FX, modulators and
// their assignments, clips, scenes, a SONG CHAIN. Each action makes exactly
// one step with a label, or none (ADR 0477 item 6: transport, launches,
// PANIC, CLICK, CUE, source and monitor, selection, view, previews, export,
// settings, VISUALS, MUTE / SOLO, MACRO values, TAP, MIDI learn); no change
// is outside a step (the guard, its exemption list gone); and its undo puts
// the set back as it was, its redo as the action left it (the whole set as
// the engine saves it, the TRACKS row and the spectrum overlay).
//
// Each action has a decision: in the not-a-step list below, or a step. A new
// action is in the generated list at once, so a new set edit that isn't a
// step, or a new view action that isn't in the list, fails here. The same
// for the shortcuts (key_steps). PUN_UNDO_SURVEY=1 prints what each did.

#include "AssignMode.h"
#include "Chain.h"
#include "ClipBar.h"
#include "FreeKnob.h"
#include "KeymapEditor.h"
#include "MacroKnobs.h"
#include "MasterTab.h"
#include "MidiFxRow.h"
#include "Modulators.h"
#include "Scenes.h"
#include "Shape.h"
#include "SoundIn.h"
#include "TopBar.h"
#include "TrackFx.h"
#include "TracksRow.h"

#include "support/app_actions.hpp"
#include "support/headless_window.hpp"
#include "support/ui_clock.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/mod_matrix.hpp>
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
#include <pun/ui/set_history.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/set_session.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/song_chain.hpp>
#include <pun/ui/sound_in.hpp>
#include <pun/ui/switcher.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/track_fx.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>
#include <pun/ui/visuals.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <regex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace e = pun::engine;
namespace u = pun::ui;
namespace app = pun::app;
using u::SetHistory;

namespace {

e::EngineConfig config()
{
    e::EngineConfig c = pun::test::manual_pitch_cache({}, 0);
    c.sound_shaper.background = false;
    c.key_analyzer.background = false;
    c.take_copier_background = false;
    return c;
}

e::ClipContents a_clip(const char* name, std::uint8_t pitch)
{
    e::ClipContents c;
    c.name = name;
    c.beats = 4;
    for (int i = 0; i < 4; ++i) {
        e::ClipNote n;
        n.pitch = static_cast<std::uint8_t>(pitch + i);
        n.start = static_cast<std::uint32_t>(i * 240);
        n.length = 120;
        n.velocity = 100;
        c.notes.push_back(n);
    }
    return c;
}

// What an undo must put back: the set as the engine saves it, and the two
// parts the app holds (the TRACKS row, MASTER's spectrum overlay).
struct Snapshot {
    e::SetState set;
    u::SetParts app;
    friend bool operator==(const Snapshot&, const Snapshot&) = default;
};

// Which parts of two snapshots differ, for the failure message.
std::string differences(const Snapshot& x, const Snapshot& y)
{
    std::string d;
    const auto add = [&d](const std::string& part) { d += (d.empty() ? "" : ", ") + part; };
    if (!(x.set.transport == y.set.transport)) {
        add("transport");
    }
    for (std::size_t t = 0; t < std::max(x.set.tracks.size(), y.set.tracks.size()); ++t) {
        const e::SetTrack none{};
        const auto& a = t < x.set.tracks.size() ? x.set.tracks[t] : none;
        const auto& b = t < y.set.tracks.size() ? y.set.tracks[t] : none;
        if (!(a == b)) {
            add("track " + std::to_string(t + 1));
        }
    }
    for (std::size_t t = 0; t < std::max(x.set.channels.size(), y.set.channels.size()); ++t) {
        const e::SetChannel none{};
        const auto& a = t < x.set.channels.size() ? x.set.channels[t] : none;
        const auto& b = t < y.set.channels.size() ? y.set.channels[t] : none;
        if (!(a == b)) {
            add("channel " + std::to_string(t + 1));
        }
    }
    if (!(x.set.master == y.set.master)) {
        add("master");
    }
    if (!(x.set.clips == y.set.clips)) {
        add("clips (" + std::to_string(x.set.clips.size()) + " / " + std::to_string(y.set.clips.size()) + ")");
    }
    if (!(x.set.scenes == y.set.scenes)) {
        add("scenes (" + std::to_string(x.set.scenes.size()) + " / " + std::to_string(y.set.scenes.size()) + ")");
    }
    if (!(x.set.chain == y.set.chain)) {
        add("chain");
    }
    if (!(x.set.modulators == y.set.modulators)) {
        add("modulators");
    }
    if (!(x.app.row == y.app.row)) {
        add("row");
    }
    if (!(x.app.spectrum == y.app.spectrum)) {
        add("spectrum");
    }
    return d;
}

e::AppAction press(const std::string& name, bool pressed)
{
    e::AppAction a;
    a.name = name;
    a.pressed = pressed;
    a.value = pressed ? 1.0f : 0.0f;
    return a;
}

e::AppAction turn(const std::string& name, float value)
{
    e::AppAction a;
    a.name = name;
    a.pressed = true;
    a.value = value;
    a.continuous = true;
    return a;
}

struct Rig {
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    u::ViewModel model;
    pun::test::HeadlessWindow window;
    app::TopBarComponent top_bar;
    app::TracksRowComponent tracks_row;
    app::SoundInComponent sound_in;
    app::ClipBarComponent clip_bar;
    app::TrackFxComponent track_fx;
    app::MasterTabComponent master;
    app::ModulatorsComponent mods;
    app::ScenesComponent scenes;
    app::ChainComponent chain;
    app::MidiFxRowComponent midi_fx;
    app::KeymapEditorComponent keymap;
    app::AssignOverlay assign;
    app::FreeKnobController free_knob;
    app::MacroKnobController macros;
    e::Mapping mapping = e::default_mapping();
    double now = 1000.0;
    juce::int64 mouse_ms = 1000;
    e::SceneId s0 = e::no_scene;
    e::SceneId s1 = e::no_scene;
    e::SceneId s2 = e::no_scene;
    std::vector<SetHistory::Violation> violations;
    std::vector<float> left = std::vector<float>(512);
    std::vector<float> right = std::vector<float>(512);

    Rig()
        : engine(config()), model(engine, [this](const e::Command& c) { return engine.push_command(c); }),
          top_bar(model), tracks_row(model), sound_in(model), clip_bar(model), track_fx(model), master(model),
          mods(model), scenes(model), chain(model), midi_fx(model), keymap(model), assign(model, window),
          free_knob(window), macros(model, free_knob, assign)
    {
        engine.prepare(48000.0, 512);
        window.setSize(1440, 900);
        for (juce::Component* c : std::initializer_list<juce::Component*>{
                 &top_bar, &tracks_row, &sound_in, &clip_bar, &track_fx, &master, &mods, &scenes, &chain, &midi_fx}) {
            c->setBounds(0, 0, 1440, 400);
            window.addAndMakeVisible(*c);
        }
        top_bar.setBounds(0, 0, 1440, 48);
        sound_in.setBounds(0, 0, 1440, 652); // SHAPE with every section shown
        tracks_row.setBounds(0, 48, 1440, 96);
        keymap.setBounds(0, 0, 1440, 652);
        window.addChildComponent(keymap);
        // The frame's hooks the blocks call unchecked.
        const auto quiet = [](const juce::String&, u::MessageKind) {};
        tracks_row.post_message = quiet;
        clip_bar.post_message = quiet;
        clip_bar.track_label = [](std::size_t t) { return juce::String(static_cast<int>(t) + 1); };
        chain.post_message = quiet;
        scenes.post_message = quiet;
        midi_fx.post_message = quiet;
        keymap.post_message = quiet;
        keymap.engine_rate = [] { return 48000.0; };
        sound_in.on_message = [](const std::string&, u::MessageKind) {};
        sound_in.shape().post_message = quiet;
        sound_in.shape().on_edit_keymap = [this](e::SoundSlot slot) { (void)keymap.open(model.state().selected, slot); };
        track_fx.track_list = [this]() -> const u::TrackList& { return tracks_row.track_list(); };
        master.track_list = [this]() -> const u::TrackList& { return tracks_row.track_list(); };
        master.track_label = [](std::size_t t) { return juce::String(static_cast<int>(t) + 1); };
        master.track_colour = [](std::size_t) { return juce::Colours::orange; };
        master.row_offset = [] { return std::size_t{0}; };
        mods.track_colour = master.track_colour;
        mods.on_asn = [this](std::size_t m) { assign.latch(m); };
        mods.on_asn_pad = [this](std::size_t m, bool pressed) { assign.pad(m, pressed, now); };
        macros.mapping = [this] { return &mapping; };
        mods.pickup_hint = [this](std::size_t m) { return macros.hint(m); };
        top_bar.set_mapping(&mapping);
        tracks_row.set_mapping(&mapping);
        midi_fx.set_mapping(&mapping);
        track_fx.set_mapping(&mapping);
        master.set_mapping(&mapping);
        mods.set_mapping(&mapping);
        scenes.set_mapping(&mapping);
        chain.set_mapping(&mapping);
        clip_bar.set_mapping(&mapping);
        sound_in.set_mapping(&mapping);
        keymap.set_mapping(&mapping);
        scenes.set_row(&tracks_row.track_list(), &tracks_row.row_scroll());
        window.show();

        build_set();

        auto& h = history();
        h.attach(&tracks_row.row_for_history(), &master.overlay());
        h.set_clock([this] { return now; });
        h.set_pointer_probe([] { return false; });
        h.set_violation_handler([this](const SetHistory::Violation& v) { violations.push_back(v); });
        h.opened();
        settle();
    }

    ~Rig() { history().attach(nullptr, nullptr); } // the row and the overlay go before the view model
    Rig(const Rig&) = delete;
    Rig& operator=(const Rig&) = delete;

    // Eight tracks on the row, each a kind of sound SHAPE edits: A and B
    // samples, a loop, OSC A and B, a keymap, SPEECH, SLICES, WARP, BARS with
    // KEEP PITCH. TRACK FX (FILTER, DELAY, CHOP on track 1; a DELAY on track
    // 3) and MIDI FX (ARP, CHORD, ARP on tracks 1 and 5); five modulators,
    // M1 aimed at five targets; clips in four scenes, the last two with empty
    // cells; a SONG CHAIN of two steps.
    void build_set()
    {
        tracks_row.set_row(u::TrackList(u::max_tracks, 9));
        const char* demos[] = {"ab", "loop", "oscab", "keymap", "speech", "slices", "warp", "stretch"};
        for (std::size_t t = 0; t < std::size(demos); ++t) {
            REQUIRE(model.publish_zone(t, u::demo_shape_zone(*u::parse_shape_demo(demos[t]), 48000.0)));
        }
        // Track 9: a sample with its source, shaped (S and E): its root is
        // detected (ROOT - / + and Fine act), TEMPO FROM LOOP has a region.
        {
            e::SamplerZone z;
            z.source = pun::test::sine_sample(220.0, 48000.0, 4.0, 0.5);
            z.sample = z.source;
            z.shape.start = 24000;
            z.shape.end = 168000;
            REQUIRE(model.publish_zone(8, z));
        }
        while (engine.render_shape_next()) {
        }
        while (engine.analyze_key_next()) {
        } // the roots detected: ROOT - / + and Fine act
        REQUIRE(model.set_track_fx(0, 0, e::EffectType::filter));
        REQUIRE(model.set_track_fx(0, 1, e::EffectType::delay));
        REQUIRE(model.set_track_fx(0, 2, e::EffectType::chop));
        REQUIRE(model.set_track_fx(2, 1, e::EffectType::delay));
        for (const std::size_t t : {std::size_t{0}, std::size_t{4}}) {
            REQUIRE(model.add_midi_fx(t, e::MidiFxType::arp).has_value());
            REQUIRE(model.add_midi_fx(t, e::MidiFxType::chord).has_value());
            REQUIRE(model.add_midi_fx(t, e::MidiFxType::arp).has_value());
        }
        REQUIRE(model.set_modulator(0, e::default_modulator_settings(e::ModType::lfo)));
        REQUIRE(model.set_modulator(1, e::default_modulator_settings(e::ModType::macro)));
        REQUIRE(model.set_modulator(2, e::default_modulator_settings(e::ModType::lfo)));
        REQUIRE(model.set_modulator(3, e::default_modulator_settings(e::ModType::step)));
        REQUIRE(model.set_modulator(4, e::default_modulator_settings(e::ModType::scene)));
        e::ModAssignment a;
        a.modulator = 0;
        a.to = 0.3f;
        for (const auto target : {e::channel_address(0, e::ChannelParam::level), e::channel_address(1, e::ChannelParam::pan),
                                  e::channel_address(2, e::ChannelParam::level), e::channel_address(3, e::ChannelParam::pan),
                                  e::track_fx_address(0, 1, e::track_fx_mix_param)}) {
            a.target = target;
            REQUIRE(model.assign_modulation(a));
        }
        a.modulator = 2;
        a.target = e::channel_address(1, e::ChannelParam::level);
        REQUIRE(model.assign_modulation(a));
        const auto c0 = model.create_clip(a_clip("RIFF", 60));
        const auto c1 = model.create_clip(a_clip("BASS", 48));
        const auto c2 = model.create_clip(a_clip("KEYS", 64));
        s0 = model.create_scene();
        s1 = model.create_scene();
        s2 = model.create_scene();
        (void)model.create_scene(); // a fourth, empty (SCENE modulators' bars by position)
        (void)model.set_scene_slot(s0, 0, c0);
        (void)model.set_scene_slot(s0, 1, c1);
        (void)model.set_scene_slot(s1, 0, c2);
        (void)model.set_scene_slot(s1, 3, c1);
        (void)model.set_scene_slot(s2, 0, c1);
        (void)model.append_chain_step(s0);
        (void)model.append_chain_step(s1);
        (void)model.select_track(0);
        settle(10);
    }

    // Where every action starts: track 1 selected, the keymap editor shut,
    // the first scene playing (the CLIP BAR shows track 1's clip; SCENES'
    // TEMPO acts on it).
    void base()
    {
        if (keymap.is_open()) {
            keymap.close();
        }
        if (midi_fx.row_ui().mode() != u::MidiFxRowUi::Mode::row) {
            // A learned ADD opened the picker: its ✕ (the row, as PASTE wants it)
            midi_fx.toFront(false);
            frame();
            click(midi_fx.part(app::FxPart::Kind::cancel));
            REQUIRE(midi_fx.row_ui().mode() == u::MidiFxRowUi::Mode::row);
        }
        midi_fx.close_detail();
        for (int i = 0; i < 3 && track_fx.escape(); ++i) {
            // no pick, no KEY list or big steps open
        }
        (void)model.select_track(0);
        if (std::abs(model.state().transport.tempo_bpm - 120.0) > 1e-6) {
            (void)model.set_tempo(120.0); // TAP and the nudges are no steps: back to the set's
        }
        if (!model.state().transport.playing || !model.state().tracks[0].clip_playing) {
            (void)model.launch_scene(s0);
            (void)model.play();
            for (int i = 0; i < 100 && !model.state().tracks[0].clip_playing; ++i) {
                frame();
            }
        }
        settle(2);
    }
    // A click through the window's peer (right: SCENES' scene strip opens on ▶).
    void click(juce::Component& c, bool right_button = false)
    {
        auto* peer = window.getPeer();
        REQUIRE(peer != nullptr);
        REQUIRE(c.isShowing());
        const auto p = window.getLocalPoint(&c, c.getLocalBounds().getCentre()).toFloat();
        const auto button = right_button ? juce::ModifierKeys::rightButtonModifier : juce::ModifierKeys::leftButtonModifier;
        for (const juce::ModifierKeys& buttons : {juce::ModifierKeys(button), juce::ModifierKeys()}) {
            mouse_ms += 500;
            peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, p, buttons,
                                   juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                                   mouse_ms);
        }
        frame();
    }
    // A key to whatever has the keyboard focus (a name being typed).
    bool type(const juce::KeyPress& key)
    {
        auto* peer = window.getPeer();
        return peer != nullptr && peer->handleKeyPress(key);
    }
    void tap(const std::string& name)
    {
        perform(press(name, true));
        frame();
        perform(press(name, false));
        settle(2);
    }

    SetHistory& history() { return model.history(); }

    void frame(double ms = 20.0)
    {
        float* out[] = {left.data(), right.data()};
        engine.render(out, 2, 512);
        now += ms;
        pun::test::advance_ui_clock(ms); // a pause (SPEECH's RATE, TEXT) ends
        const auto dirty = model.update(now);
        top_bar.tick(dirty, now);
        tracks_row.tick(dirty, now);
        midi_fx.tick(dirty, now);
        clip_bar.tick(dirty, now);
        track_fx.tick(dirty, now);
        master.tick(dirty, now);
        mods.tick(dirty, now);
        scenes.tick(dirty, now);
        chain.tick(dirty, now);
        sound_in.tick(dirty, now);
        keymap.tick(dirty, now);
    }
    void settle(int frames = 4)
    {
        for (int i = 0; i < frames; ++i) {
            frame();
        }
    }

    // An undo (or a redo), waiting for room in a queue if it must; what an
    // undone creation leaves letting go (a clip a track still plays) goes
    // once the track lets go of it (ADR 0477 item 7: undo stops nothing; the
    // test stops it, to compare the set).
    bool apply(bool undo)
    {
        auto& h = history();
        auto outcome = undo ? h.undo() : h.redo();
        for (int i = 0; i < 200 && outcome == SetHistory::Outcome::waiting && h.waiting(); ++i) {
            frame();
        }
        if (outcome == SetHistory::Outcome::nothing) {
            return false;
        }
        settle();
        if (h.letting_go() > 0) {
            (void)model.stop();
            for (int i = 0; i < 200 && h.letting_go() > 0; ++i) {
                frame();
            }
        }
        return !h.waiting();
    }

    // MUTE and SOLO are played live, never put back (ADR 0477 item 6): left
    // out (a DUPLICATE's copy starts MUTED and an undo leaves it so, off the
    // row, until the track is used again; ADR 0489 item 7).
    [[nodiscard]] Snapshot snapshot()
    {
        u::UndoScope app_parts;
        app_parts.row = true;
        app_parts.spectrum = true;
        Snapshot s{engine.capture_set(), history().capture_now(app_parts)};
        for (auto& c : s.set.channels) {
            c.mute = false;
            c.solo = false;
        }
        return s;
    }

    // Whether FrameComponent::perform_app_action sends the action to a
    // block this rig holds (false: the frame's own, or a panel's).
    [[nodiscard]] static bool takes(const std::string& n)
    {
        if (n == u::bar_action::undo || n == u::bar_action::redo) {
            return false;
        }
        if (u::parse_row_action(n)) {
            return true;
        }
        if (u::parse_tab_action(n)) {
            return false; // F1-F4: the switcher (view)
        }
        if (const auto sound = u::parse_sound_action(n)) {
            using K = u::SoundActionKind;
            switch (sound->kind) {
            case K::recent_prev:
            case K::recent_next:
            case K::recent_load:
            case K::open_file:
            case K::sounds:
            case K::sounds_prev:
            case K::sounds_next:
            case K::sounds_mine:
            case K::sounds_import:
            case K::sounds_instruments:
            case K::sounds_install_pack:
            case K::sounds_get_voices:
            case K::sounds_pack: return false; // RECENT SOUNDS, the picker, GET VOICES: panels
            default: return true;
            }
        }
        if (u::parse_clip_bar_action(n) || u::parse_track_fx_action(n) || u::parse_master_action(n) ||
            u::parse_mod_action(n) || u::parse_clip_list_action(n) || u::parse_scene_action(n) ||
            u::parse_chain_action(n) || u::parse_midi_fx_action(n) || u::parse_shape_action(n) ||
            u::parse_keymap_action(n)) {
            return true;
        }
        // VISUALS, HUM's preview, FROM SET, the help menu, ABOUT: panels.
        return !(u::visuals::parse_action(n) || u::parse_hum_action(n) || u::parse_from_set_action(n) ||
                 u::parse_feedback_action(n) || n == u::licence_action || n == u::about_action);
    }

    // FrameComponent::perform_app_action (and the frame's routing before it:
    // the free knob, the macro knobs), for the blocks this rig holds.
    void perform(const e::AppAction& a)
    {
        if (a.name == e::free_knob_action) {
            free_knob.turn(a, now);
            return;
        }
        if (macros.route(a, now) || !takes(a.name)) {
            return;
        }
        if (const auto row = u::parse_row_action(a.name)) {
            tracks_row.perform(*row, a.pressed);
        } else if (const auto sound = u::parse_sound_action(a.name)) {
            sound_in.perform(*sound, a.pressed);
        } else if (const auto clip = u::parse_clip_bar_action(a.name)) {
            clip_bar.perform(*clip, a.pressed);
        } else if (const auto tfx = u::parse_track_fx_action(a.name)) {
            track_fx.perform(*tfx, a);
        } else if (const auto mt = u::parse_master_action(a.name)) {
            master.perform(*mt, a);
        } else if (const auto mod = u::parse_mod_action(a.name)) {
            mods.perform(*mod, a);
        } else if (const auto cl = u::parse_clip_list_action(a.name)) {
            scenes.perform_list(*cl, a.pressed, a.value, a.continuous);
        } else if (const auto sc = u::parse_scene_action(a.name)) {
            scenes.perform(*sc, a.pressed);
        } else if (const auto ch = u::parse_chain_action(a.name)) {
            chain.perform(*ch, a.pressed);
        } else if (const auto fx = u::parse_midi_fx_action(a.name)) {
            midi_fx.perform(*fx, a);
        } else if (u::parse_shape_action(a.name)) {
            sound_in.shape().perform(a);
        } else if (const auto k = u::parse_keymap_action(a.name)) {
            if (!k->ctl) {
                if (a.pressed) {
                    (void)keymap.open(model.state().selected, e::SoundSlot::a);
                }
            } else {
                keymap.perform(a);
            }
        } else {
            top_bar.perform(a.name, a.pressed, now);
        }
    }
};

// ---- The decisions --------------------------------------------------------------

// Actions the frame or a panel this rig doesn't hold takes (perform returns
// false): each named here, with where its steps are tested.
struct Decision {
    const char* pattern; // a regular expression over the whole name
    const char* why;
};

const std::vector<Decision>& not_driven()
{
    static const std::vector<Decision> list{
        {"undo|redo", "the set's UNDO / REDO themselves (set_history_test)"},
        {"tab_.*", "F1-F4: the switcher, view"},
        {"recent_(prev|next|load|open_file)", "RECENT SOUNDS: a load lands as a step (sound_undo_test)"},
        {"sound_sounds.*", "SOUNDS..., IMPORT..., GET VOICES...: the picker's picks are steps (sound_undo_test)"},
        {"vis_.*", "VISUALS: not in the set"},
        {"hum_.*", "HUM TO CLIP's preview: KEEP lands a clip as a step (clip_undo_test)"},
        {"fromset_.*", "FROM SET: its copies are steps (from_set_panel_ui_test)"},
        {"manual|ask|idea|report_bug|open_log|licence|about", "help and ABOUT: not the set"},
    };
    return list;
}

// ADR 0477 item 6, and presses that only arm, open or pick (the edit they
// lead to is a step when it lands). Every other action must make one step.
const std::vector<Decision>& not_a_step()
{
    static const std::vector<Decision> list{
        // Transport, view, CLICK, TAP, PANIC, VISUALS, help.
        {"play|stop|play_stop", "transport"},
        {"view|help|vis", "view"},
        {"tap", "TAP tempo (0478 item 5)"},
        {"click", "CLICK"},
        {"panic", "PANIC"},
        // The TRACKS row: selection, view, MUTE / SOLO.
        {"track_(select|slot)_\\d+|track_(prev|next|scroll_left|scroll_right)", "selection, view"},
        {"track_(mute|solo|mute_solo)_\\d+|track_mute_selected", "MUTE / SOLO"},
        {"track_edit", "opens the edit strip: view"},
        // SOUND IN and SHAPE's new A / B: source and monitor; takes and loads
        // land later, as a step of their own (sound_undo_test).
        {"sound_(source|monitor)", "source and monitor"},
        {"sound_rec|sound_keep_\\d+|shape_(rec|keep)_into_[ab](_\\d+)?", "a take: it lands as a step"},
        {"sound_load|shape_load_into_[ab]", "opens a file chooser: the load lands as a step"},
        // The CLIP BAR.
        {"clip_launch", "launch"},
        {"clip_rec", "arms REC: a pass lands as a step (clip_undo_test)"},
        {"clip_keep", "KEEP: the RECENT CLIPS library, not the set"},
        {"clip_recent(_prev|_next|_load)?", "RECENT CLIPS: view (a load needs the library: clip_undo_test)"},
        {"clip_(rows|rows_up|rows_down|page_prev|page_next|follow|height|lane)", "view"},
        {"clip_(mode|input_q)", "REC's options: not in the set"},
        {"clip_hum", "opens HUM TO CLIP"},
        {"clip_text", "opens TEXT: the typed words land as a step (clip_text_ui_test)"},
        // TRACK FX.
        {"trackfx_(t\\d+_)?(mute|solo|mute_solo)", "MUTE / SOLO"},
        {"trackfx_(t\\d+_)?cue", "CUE"},
        {"trackfx_(t\\d+_)?clip", "the CLIP indicator"},
        {"trackfx_(page|view|spectrum_pre)|trackfx_fx\\d+_pick", "view, pick"},
        {"trackfx_copy", "COPY: the clipboard, not the set"},
        // MASTER.
        {"master_(cue_mix|cue_level|cue_clear|clip)", "CUE, the CLIP indicator"},
        {"master_(click_level|click_on|click_route|count_in)", "CLICK and count-in: settings"},
        // MODULATORS.
        {"mod_m\\d+_select|mod_page|mod_targets|mod_scene_(prev|next)|mod_gate_page", "selection, view"},
        {"mod_m\\d+_asn", "ASN latches: the assignment it makes is a step"},
        {"mod_m\\d+_macro_pickup", "PICKUP / JUMP: the mapping file"},
        {"mod_m\\d+_type", "a press does nothing (panel knobs choose the type: a step)"},
        {"mod_m\\d+_macro_value|mod_macro_k\\d+", "a MACRO's value"},
        // SCENES and a cell's clip list.
        {"scene_(launch|slot)_\\d+|scene_cell_\\d+_\\d+|scene_stop_\\d+|scene_stop_all", "launch, stop (an empty cell opens its clip list)"},
        {"scene_put|scene_(up|down)", "PUT latches; scroll"},
        {"scene_list_(turn|prev|next|shift|close|new|track|tracks|hear|recent)", "the clip list: its cursor, view, preview"},
        // The SONG CHAIN.
        {"chain_(play|stop|resume|next|previous|play_from_sel)", "transport"},
        {"chain_export|chain_render", "EXPORT: files"},
        // MIDI FX.
        {"midifx_(t\\d+_)?add", "+ ADD opens the picker: a pick is a step"},
        {"midifx_(t\\d+_)?fx\\d+_open", "view"},
        {"midifx_copy", "COPY: the clipboard"},
        // SHAPE.
        {"shape_(sound|envelope|page|zoom|scroll|time_readout|osc_readout|tape_left)", "view"},
        {"shape_(sounds|save_sound)", "opens SOUNDS... or SAVE SOUND"},
        {"shape_set_root", "arms SET ROOT: the played note lands as a step"},
        {"shape_(warp|warp_sens|warp_count)", "WARP's view, SENS, its count"},
        {"shape_slice_(mode|sens|parts|grid)", "SLICE's options: the view's (the SLICE they lead to is a step)"},
        {"shape_speech_carrier", "a readout"},
        {"shape_tempo", "opens the TEMPO strip"},
        // The keymap editor.
        {"keymap_edit", "opens the editor"},
        {"keymap_(zone_prev|zone_next|rr_next|follow|audition|audition_vel|play_range|view_up|view_down|done|page|pick|vel_axis|sound)",
         "view, preview"},
        {"keymap_set_root", "arms SET ROOT"},
        {"keymap_replace", "opens a file chooser: the load lands as a step"},
        {"keymap_add", "arms ADD ZONE: a tap on the map makes it"},
    };
    return list;
}

const Decision* find(const std::vector<Decision>& list, const std::string& name)
{
    for (const auto& d : list) {
        if (std::regex_match(name, std::regex(d.pattern))) {
            return &d;
        }
    }
    return nullptr;
}

// ---- The contexts ----------------------------------------------------------------

// The set as an action needs it to act (each runs after Rig::base): the
// effect, MIDI effect or modulator type whose control it is, the track whose
// sound has it, the keymap editor open, a cell's clip list open.
std::vector<std::function<void(Rig&)>> contexts_for(const std::string& name)
{
    std::vector<std::function<void(Rig&)>> out;
    std::smatch m;
    if (std::regex_match(name, m, std::regex("trackfx_fx1_(.+)"))) {
        const std::string key = m[1];
        for (int t = 1; t <= static_cast<int>(e::EffectType::chop); ++t) {
            const auto type = static_cast<e::EffectType>(t);
            if (u::track_fx_control_index(type, key)) {
                out.push_back([type](Rig& r) { REQUIRE(r.model.set_track_fx(0, 0, type)); });
            }
        }
    } else if (std::regex_match(name, m, std::regex("midifx_fx1_(.+)"))) {
        const std::string key = m[1];
        for (int t = 1; t <= static_cast<int>(e::MidiFxType::glide); ++t) {
            const auto type = static_cast<e::MidiFxType>(t);
            if (u::midi_fx_control_index(type, key)) {
                out.push_back([type, key](Rig& r) {
                    REQUIRE(r.model.replace_midi_fx(0, 0, type));
                    if (key == "nudge_zero") {
                        r.tap("midifx_fx1_nudge_up"); // an OFFSET to zero
                    }
                });
            }
        }
    } else if (std::regex_match(name, std::regex("mod_m01_.+"))) {
        const auto action = u::parse_mod_action(name);
        if (action && action->kind == u::ModAction::Kind::ctl && u::mod_ctl_type(action->ctl) != e::ModType::none) {
            const auto type = u::mod_ctl_type(action->ctl);
            out.push_back([type](Rig& r) { REQUIRE(r.model.set_modulator(0, e::default_modulator_settings(type))); });
        }
    } else if (std::regex_match(name, std::regex("mod_m03_.+"))) {
        for (const auto type : {e::ModType::lfo, e::ModType::step, e::ModType::macro, e::ModType::scene}) {
            out.push_back([type](Rig& r) { REQUIRE(r.model.set_modulator(2, e::default_modulator_settings(type))); });
        }
    } else if (std::regex_match(name, std::regex("mod_sel_target_.+"))) {
        out.push_back([](Rig& r) { r.tap("mod_m01_select"); });
    } else if (std::regex_match(name, std::regex("shape_b_loop_(start|end)"))) {
        // B's loop handles: track 1's B (a sample) with its loop on.
        out.push_back([](Rig& r) {
            u::ShapeCtlContext c;
            c.target = e::SoundSlot::b;
            REQUIRE(r.model.publish_zone(0, u::set_shape_on(r.model.track_zone(0).value(), u::ShapeCtl::loop_on, true, c)));
            r.settle(2);
        });
    } else if (name == "shape_slice" || name == "shape_auto_warp") {
        // Detected on a thread (waited for): SLICES' track, the BARS track.
        const std::size_t t = name == "shape_slice" ? 5 : 7;
        out.push_back([t](Rig& r) {
            (void)r.model.select_track(t);
            r.settle(2);
        });
    } else if (std::regex_match(name, std::regex("shape_.+"))) {
        for (std::size_t t = 0; t < 9; ++t) {
            out.push_back([t](Rig& r) {
                (void)r.model.select_track(t);
                r.settle(2);
            });
        }
    } else if (std::regex_match(name, std::regex("keymap_.+")) && name != u::keymap_edit_action) {
        out.push_back([](Rig& r) {
            (void)r.model.select_track(3);
            r.settle(2);
            REQUIRE(r.keymap.open(3, e::SoundSlot::a));
            r.settle(2);
        });
    } else if (std::regex_match(name, std::regex("trackfx_(t03_)?fx2_step_\\d+"))) {
        // CHOP's steps: a CHOP in slot 2 of track 1 (and of track 3, pinned).
        out.push_back([](Rig& r) {
            REQUIRE(r.model.set_track_fx(0, 1, e::EffectType::chop));
            REQUIRE(r.model.set_track_fx(2, 1, e::EffectType::chop));
        });
    } else if (std::regex_match(name, std::regex("scene_list_.+"))) {
        out.push_back([](Rig& r) { r.tap("scene_cell_3_2"); }); // an empty cell: its clip list opens
    } else if (name == "scene_tempo_off" || name == "scene_ramp_up") {
        out.push_back([](Rig& r) { r.tap("scene_tempo_now"); });
    } else if (name == "scene_ramp_down") {
        out.push_back([](Rig& r) {
            r.tap("scene_tempo_now");
            r.tap("scene_ramp_up");
        });
    } else if (name == "trackfx_paste") {
        out.push_back([](Rig& r) { r.tap("trackfx_copy"); });
    } else if (name == "midifx_paste") {
        // Slot 2's CHORD copied, pasted over slot 1's ARP (a slot is touched
        // by its ON: tapped twice, as it was).
        out.push_back([](Rig& r) {
            REQUIRE(r.model.replace_midi_fx(0, 0, e::MidiFxType::arp)); // earlier contexts set other types
            REQUIRE(r.model.replace_midi_fx(0, 1, e::MidiFxType::chord));
            r.settle(2);
            r.tap("midifx_fx2_on");
            r.tap("midifx_fx2_on");
            r.tap("midifx_copy");
            r.tap("midifx_fx1_on");
            r.tap("midifx_fx1_on");
        });
    } else if (name == "clip_add_last") {
        // + ADD LAST: notes played on the track while its clip (a bar) plays,
        // from a bar line on; pressed in the bar's last beat, the window is
        // that bar (ADR 0071).
        out.push_back([](Rig& r) {
            const auto in_bar = [&r] { return std::fmod(r.engine.grid_beat_position(), 4.0); };
            for (int i = 0; i < 400 && !(in_bar() < 0.3); ++i) {
                r.frame();
            }
            for (const std::uint8_t note : {std::uint8_t{62}, std::uint8_t{65}, std::uint8_t{69}}) {
                (void)r.model.play_note(0, note, 0.8f, true);
                r.settle(10);
                (void)r.model.play_note(0, note, 0.0f, false);
                r.settle(10);
            }
            for (int i = 0; i < 400 && in_bar() < 3.2; ++i) {
                r.frame();
            }
        });
    }
    if (out.empty()) {
        out.push_back([](Rig&) {});
    }
    return out;
}

// One try of an action: a press and its release; if nothing came of it, a
// turn (a value action: two CC moves), then a second press (a two-step
// action's confirm). SLICE and AUTO WARP detect on a thread: their step
// lands when the result does (waited for, in real time). Returns the steps
// it made.
std::size_t drive(Rig& r, const std::string& name, std::string& how)
{
    auto& h = r.history();
    const auto steps0 = h.size();
    how = "press";
    r.tap(name);
    if (name == "shape_slice" || name == "shape_auto_warp") {
        how = "press, then its result";
        for (int i = 0; i < 1000 && h.size() == steps0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            r.frame();
        }
    }
    if (h.size() == steps0) {
        how = "turn";
        r.perform(turn(name, 0.21f));
        r.frame();
        r.perform(turn(name, 0.77f));
        r.settle(2);
    }
    if (h.size() == steps0) {
        how = "press twice";
        r.tap(name);
    }
    r.frame(700.0); // an open step closes
    return h.size() - steps0;
}

} // namespace

TEST_CASE("set undo: every mapped action makes one step or none and undoes", "[ui][set_history][undo]")
{
    Rig r;
    auto& h = r.history();
    const bool survey = juce::SystemStats::getEnvironmentVariable("PUN_UNDO_SURVEY", {}).isNotEmpty();
    const auto names = pun::test::every_app_action();
    REQUIRE(names.size() > 300);
    std::set<std::string> seen;
    std::size_t steps_total = 0;
    std::size_t none_total = 0;
    for (const auto& name : names) {
        if (!seen.insert(name).second) {
            continue;
        }
        INFO("action " << name);
        r.base();
        h.opened();
        if (!Rig::takes(name) || find(not_driven(), name) != nullptr) {
            // Not this rig's: the frame's or a panel's. Each is decided.
            CHECK(find(not_driven(), name) != nullptr);
            r.settle(2);
            continue;
        }
        const auto* decided_none = find(not_a_step(), name);
        bool made_step = false;
        std::vector<std::string> labels;
        for (const auto& context : contexts_for(name)) {
            r.base();
            context(r);
            r.settle(2);
            h.opened();
            r.violations.clear();
            const auto before = r.snapshot();
            std::string how;
            const auto steps = drive(r, name, how);
            const std::string label = steps > 0 && h.top() != nullptr ? std::string(h.top()->label) : std::string();
            if (survey) {
                std::cout << "ACTION " << name << " steps=" << steps << " how=" << how << " label=\"" << label
                          << "\" violations=" << r.violations.size() << (decided_none ? " [not a step]" : "") << "\n";
                for (const auto& v : r.violations) {
                    std::cout << "  VIOLATION changes=0x" << std::hex << v.changes << std::dec
                              << " outside_scope=" << v.outside_scope << " label=\"" << v.label << "\"\n";
                }
            }
            // The guard: no change outside a step, none outside its scope.
            CHECK(r.violations.empty());
            CHECK(steps <= 1);
            if (decided_none != nullptr) {
                INFO("decided not a step: " << decided_none->why);
                CHECK(steps == 0);
            }
            if (steps != 1) {
                continue;
            }
            made_step = true;
            labels.push_back(label);
            // A label in the app's style: upper case, no underscores.
            CHECK_FALSE(label.empty());
            CHECK(std::none_of(label.begin(), label.end(), [](char c) { return std::islower(static_cast<unsigned char>(c)) != 0; }));
            // Undo puts the set back, redo as the action left it.
            const auto after = r.snapshot();
            CHECK(r.apply(true));
            const auto undone = r.snapshot();
            CHECK(r.apply(false));
            const auto redone = r.snapshot();
            CHECK(r.apply(true));
            if (survey && (!(undone == before) || !(redone == after))) {
                std::cout << "  ROUNDTRIP " << name << " undo: " << differences(before, undone)
                          << " | redo: " << differences(after, redone) << "\n";
            }
            INFO("undo: " << differences(before, undone) << " | redo: " << differences(after, redone));
            CHECK(undone == before);
            CHECK(redone == after);
            CHECK(r.violations.empty());
        }
        if (decided_none == nullptr) {
            // Not on the list: a set edit, one step in some context.
            CHECK(made_step);
            ++steps_total;
        } else {
            ++none_total;
        }
    }
    if (survey) {
        std::cout << "TOTAL steps=" << steps_total << " none=" << none_total << " of " << seen.size() << "\n";
    }
    // Every decision is used (a renamed action doesn't leave a stale one).
    for (const auto* list : {&not_driven(), &not_a_step()}) {
        for (const auto& d : *list) {
            INFO("decision " << d.pattern);
            CHECK(std::any_of(seen.begin(), seen.end(), [&d](const std::string& n) { return std::regex_match(n, std::regex(d.pattern)); }));
        }
    }
}

namespace {

// The keys the frame gives the set's areas (FrameComponent::keyPressed),
// with each modifier. Ctrl+Z / Y, the SETS keys, Alt+Enter, Alt+F4 and
// Shift+F11 the frame takes first; the top bar's (SPACE, \, F11, - / +,
// Ctrl+L, Esc) are transport, view and learn: none is a step.
std::vector<juce::KeyPress> every_key()
{
    std::vector<int> codes;
    for (int c = 'A'; c <= 'Z'; ++c) {
        codes.push_back(c);
    }
    for (int c = '0'; c <= '9'; ++c) {
        codes.push_back(c);
    }
    for (const int c : {'[', ']', '.', ',', '-', '=', '/', ';'}) {
        codes.push_back(c);
    }
    using K = juce::KeyPress;
    for (const int c : {K::deleteKey, K::backspaceKey, K::returnKey, K::escapeKey, K::leftKey, K::rightKey, K::upKey,
                        K::downKey, K::pageUpKey, K::pageDownKey, K::homeKey, K::endKey, K::insertKey, K::spaceKey,
                        K::tabKey, K::F1Key, K::F2Key, K::F3Key, K::F4Key, K::F5Key, K::F6Key, K::F7Key, K::F8Key,
                        K::F9Key, K::F10Key, K::F12Key}) {
        codes.push_back(c);
    }
    using M = juce::ModifierKeys;
    std::vector<juce::KeyPress> out;
    for (const int mods : {0, int{M::shiftModifier}, int{M::commandModifier}, M::commandModifier | M::shiftModifier,
                           int{M::altModifier}}) {
        for (const int c : codes) {
            const bool ctrl = (mods & M::commandModifier) != 0;
            const bool shift = (mods & M::shiftModifier) != 0;
            const bool alt = (mods & M::altModifier) != 0;
            if (ctrl && !alt && (c == 'Z' || c == 'Y')) {
                continue; // the set's UNDO / REDO
            }
            if (u::set_shortcut(c, ctrl, shift, alt)) {
                continue; // SETS: a set opened or saved is no step
            }
            const juce::juce_wchar text = !ctrl && !alt && c >= 'A' && c <= 'Z'
                                              ? static_cast<juce::juce_wchar>(shift ? c : c - 'A' + 'a')
                                              : 0;
            out.emplace_back(c, M(mods), text);
        }
    }
    return out;
}

// The shortcuts that edit the set (each one step, undone and redone).
// Found by the sweep and kept here: a key that becomes an edit, or stops
// being one, is a decision.
const std::vector<std::string>& key_steps()
{
    static const std::vector<std::string> keys = [] {
        // Named as the platform writes them (Ctrl elsewhere, Cmd on a Mac,
        // and the modifiers in the platform's order).
        const auto key = [](int code, bool shift) {
            const int mods = juce::ModifierKeys::commandModifier | (shift ? juce::ModifierKeys::shiftModifier : 0);
            return juce::KeyPress(code, juce::ModifierKeys(mods), 0).getTextDescription().toStdString();
        };
        // The TRACKS row's, wherever the keys reach it (Shift changes none
        // of them; Ctrl+Shift+R and Ctrl+Shift+Delete only open and arm):
        // ADD, DUPLICATE, RENAME, DELETE (Enter confirms), MOVE (track 1
        // can only go right; in the keymap editor track 4 goes both ways).
        const std::vector<std::string> row = {key('T', false),
                                              key('T', true),
                                              key('D', false),
                                              key('D', true),
                                              key('R', false),
                                              key(juce::KeyPress::deleteKey, false),
                                              key(juce::KeyPress::backspaceKey, false),
                                              key(juce::KeyPress::rightKey, false),
                                              key(juce::KeyPress::rightKey, true)};
        std::vector<std::string> out;
        for (const std::string where : {"", "SCENES ", "SCENE STRIP ", "KEYMAP "}) {
            for (const auto& k : row) {
                out.push_back(where + k);
            }
        }
        // SCENES: NEW SCENE; on a scene's strip DUP, RENAME and DELETE are
        // the scene's (same names, its labels).
        for (const std::string where : {"SCENES ", "SCENE STRIP "}) {
            out.push_back(where + key('I', false));
            out.push_back(where + key('I', true));
        }
        out.push_back("KEYMAP " + key(juce::KeyPress::leftKey, false));
        out.push_back("KEYMAP " + key(juce::KeyPress::leftKey, true));
        // TRACK FX: Ctrl+V pastes the picked slot (Ctrl+C copies: no step).
        out.push_back("TRACK FX " + key('V', false));
        return out;
    }();
    return keys;
}

} // namespace

TEST_CASE("set undo: every keyboard shortcut makes one step or none and undoes", "[ui][set_history][undo]")
{
    Rig r;
    auto& h = r.history();
    const bool survey = juce::SystemStats::getEnvironmentVariable("PUN_UNDO_SURVEY", {}).isNotEmpty();
    // Where the keys go: SCENES' first in the SCENES view, then the TRACKS
    // row's and the CLIP BAR's (the frame's order); the keymap editor's while
    // it is open; TRACK FX's Ctrl+C / Ctrl+V while a slot is picked.
    enum class Where { tracks, scenes, scene_strip, keymap, track_fx };
    const auto send = [&r](Where where, const juce::KeyPress& key) {
        const auto mods = key.getModifiers();
        const int code = key.getKeyCode();
        if (where == Where::track_fx) {
            if (mods.isCommandDown() && !mods.isShiftDown() && !mods.isAltDown() &&
                (code == 'C' || code == 'V') && r.track_fx.key_copy_paste(code == 'V')) {
                return true;
            }
            return false;
        }
        if (where == Where::keymap && r.keymap.is_open() && r.keymap.key_pressed(key)) {
            return true;
        }
        if ((where == Where::scenes || where == Where::scene_strip) && r.scenes.key_pressed(key)) {
            return true;
        }
        return r.tracks_row.key_pressed(key) || r.clip_bar.key_pressed(key);
    };
    std::set<std::string> stepped;
    for (const auto where : {Where::tracks, Where::scenes, Where::scene_strip, Where::keymap, Where::track_fx}) {
        for (const auto& key : every_key()) {
            const auto name = std::string(where == Where::scenes        ? "SCENES "
                                          : where == Where::scene_strip ? "SCENE STRIP "
                                          : where == Where::keymap ? "KEYMAP "
                                          : where == Where::track_fx ? "TRACK FX "
                                                                     : "") +
                              key.getTextDescription().toStdString();
            if (where == Where::track_fx && !(key.getModifiers().isCommandDown() && !key.getModifiers().isShiftDown() &&
                                              !key.getModifiers().isAltDown() &&
                                              (key.getKeyCode() == 'C' || key.getKeyCode() == 'V'))) {
                continue;
            }
            INFO("key " << name);
            r.base();
            if (where == Where::keymap) {
                (void)r.model.select_track(3);
                r.settle(2);
                REQUIRE(r.keymap.open(3, e::SoundSlot::a));
            } else if (where == Where::scene_strip) {
                // The first scene shown: its strip (right-click its ▶): DUP,
                // RENAME, DELETE.
                r.scenes.toFront(false);
                int row = 0;
                while (row < 8 && !r.scenes.play(row).isShowing()) {
                    ++row;
                }
                REQUIRE(row < 8);
                r.click(r.scenes.play(row), true);
                REQUIRE(r.scenes.strip_kind() == app::ScenesComponent::StripKind::scene);
            } else if (where == Where::track_fx) {
                // DELAY in slot 2 picked and copied, FILTER in slot 1 picked:
                // Ctrl+V pastes the DELAY over it.
                REQUIRE(r.model.set_track_fx(0, 0, e::EffectType::filter));
                REQUIRE(r.model.set_track_fx(0, 1, e::EffectType::delay));
                r.settle(2);
                r.tap("trackfx_fx2_pick");
                if (key.getKeyCode() == 'V') {
                    REQUIRE(r.track_fx.key_copy_paste(false));
                    r.tap("trackfx_fx1_pick");
                }
            }
            r.settle(2);
            h.opened();
            r.violations.clear();
            const auto before = r.snapshot();
            const auto steps0 = h.size();
            const bool taken = send(where, key);
            r.frame();
            const bool ctrl_only = key.getModifiers().isCommandDown() && !key.getModifiers().isShiftDown();
            if (taken && h.size() == steps0 && ctrl_only && key.getKeyCode() == 'R') {
                // RENAME opens its strip: a name typed, then Enter.
                CHECK(r.type(juce::KeyPress('Q', {}, 'q')));
                CHECK(r.type(juce::KeyPress(juce::KeyPress::returnKey)));
                r.frame();
            } else if (taken && h.size() == steps0 && ctrl_only &&
                       (key.getKeyCode() == juce::KeyPress::deleteKey || key.getKeyCode() == juce::KeyPress::backspaceKey)) {
                // DELETE arms; Enter confirms.
                (void)send(where, juce::KeyPress(juce::KeyPress::returnKey));
                r.frame();
            }
            // The key is up (a key held is not pressed again).
            r.tracks_row.key_state_changed();
            r.scenes.key_state_changed();
            r.settle(2);
            r.frame(700); // the step closes
            const auto steps = h.size() - steps0;
            const std::string label = steps > 0 && h.top() != nullptr ? std::string(h.top()->label) : std::string();
            if (survey && (taken || steps > 0 || !r.violations.empty())) {
                std::cout << "KEY " << name << " taken=" << taken << " steps=" << steps << " label=\"" << label
                          << "\" violations=" << r.violations.size() << "\n";
            }
            CHECK(r.violations.empty());
            CHECK(steps <= 1);
            const bool listed = std::find(key_steps().begin(), key_steps().end(), name) != key_steps().end();
            CHECK(listed == (steps == 1)); // each shortcut decided: an edit or not
            // Esc closes what a key opened (an edit strip, the keymap editor).
            (void)send(where, juce::KeyPress(juce::KeyPress::escapeKey));
            r.settle(2);
            if (steps != 1) {
                continue;
            }
            stepped.insert(name);
            CHECK_FALSE(label.empty());
            CHECK(std::none_of(label.begin(), label.end(), [](char c) { return std::islower(static_cast<unsigned char>(c)) != 0; }));
            const auto after = r.snapshot();
            CHECK(r.apply(true));
            const auto undone = r.snapshot();
            CHECK(r.apply(false));
            const auto redone = r.snapshot();
            CHECK(r.apply(true));
            if (survey && (!(undone == before) || !(redone == after))) {
                std::cout << "  ROUNDTRIP " << name << " undo: " << differences(before, undone)
                          << " | redo: " << differences(after, redone) << "\n";
            }
            INFO("undo: " << differences(before, undone) << " | redo: " << differences(after, redone));
            CHECK(undone == before);
            CHECK(redone == after);
            CHECK(r.violations.empty());
        }
    }
    if (survey) {
        std::cout << "KEYS stepped=" << stepped.size() << "\n";
    }
    CHECK(stepped.size() == key_steps().size());
}
