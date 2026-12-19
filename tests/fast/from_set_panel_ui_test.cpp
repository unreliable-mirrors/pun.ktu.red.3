// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The FROM SET panel through a real window (issue #450, ADR 0474): the logo
// menu's FROM SET... (after OPEN RECENT) and Ctrl+Shift+O ask for it; it
// opens on the recent sets (a missing one can't be opened, FILE... picks
// one); a tap picks an item, lights the key that copies it and hears a sound
// or a clip through the preview's seam (again: stops; FX tiles only pick);
// the keys copy into this set (the line says what happened), TRACK OVER asks
// first (✕ leaves it, ✓ replaces), each copy a step of the set's UNDO (no
// UNDO key: Ctrl+Z, issue #461; the steps outlive the panel); ▲ ▼ and the
// learned actions; CLOSE lets the set go. Keys at every size: shown, square
// or wide. Nothing takes the keyboard focus.

#include "FromSetPanel.h"
#include "TopBar.h"

#include "support/desktop_window.hpp"
#include "support/temp_path.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/platform/set_file.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/from_set_panel.hpp>
#include <pun/ui/shortcut.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace e = pun::engine;
namespace u = pun::ui;
using pun::app::FromSetPanel;
using pun::app::FromSetPlaying;
using pun::app::FromSetSource;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("from-set-ui");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

u::Rect sound_block(int width, int height, u::BottomHeight bottom)
{
    u::FrameOptions o;
    o.width = width;
    o.height = height;
    o.bottom = bottom;
    return u::layout_frame(o).sound;
}

// A set to hear (issue #449): track 1 a 440 Hz sine with a clip; track 2 a SAW.
e::SetState hearable_set()
{
    e::SetState s;
    s.tracks.resize(2);
    s.channels.resize(2);
    s.tracks[0].a.audio = pun::test::sine_sample(440.0, 48000.0, 1.0, 0.5);
    s.tracks[0].a.root_key = 60;
    s.tracks[0].amp = pun::test::instant_envelope();
    s.tracks[1].a.osc.wave = e::OscWave::saw;
    e::ClipContents one;
    one.name = "ONE";
    one.beats = 4;
    e::ClipNote n;
    n.pitch = 60;
    n.length = e::ticks_per_beat;
    one.notes.push_back(n);
    s.clips.push_back({1, one, false});
    e::SceneContents a;
    a.slots = {1, e::no_clip};
    s.scenes = {{1, a}};
    e::clamp_set_state(s);
    return s;
}

} // namespace

TEST_CASE("from set panel ui: the menu and the key ask for it", "[ui][from_set]")
{
    const u::ScopedKeyPlatform keys(u::KeyPlatform::other);
    juce::ScopedJuceInitialiser_GUI juce_init;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    pun::app::TopBarComponent bar(model);
    std::vector<u::SetCommand> got;
    bar.on_set_command = [&](u::SetCommand c) { got.push_back(c); };
    bar.recent_sets = [] { return u::RecentSetMenu{}; };
    bar.on_open_recent = [](const fs::path&) {};
    bar.on_clear_recent = [] {};
    const auto texts = bar.set_menu_texts();
    const int recent = texts.indexOf("OPEN RECENT");
    REQUIRE(recent > 0);
    CHECK(texts[recent - 1] == "OPEN...");
    CHECK(texts[recent + 1] == "FROM SET...");
    CHECK(texts[recent + 2] == "SAVE");
    CHECK(bar.choose_set_menu("FROM SET..."));
    const auto mods = juce::ModifierKeys::ctrlModifier | juce::ModifierKeys::shiftModifier;
    CHECK(bar.key_pressed(juce::KeyPress('O', mods, 0)));
    CHECK(got == std::vector<u::SetCommand>{u::SetCommand::from_set, u::SetCommand::from_set});
}

TEST_CASE("from set panel ui: pick, hear, copy, TRACK OVER, the set's UNDO, CLOSE", "[ui][from_set][desktop]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    TempDir temp;
    const auto path = temp.dir / "drums.punk3";
    REQUIRE(pun::platform::SetFile::write(path, u::demo_from_set_state()));
    const auto other = temp.dir / "bass.punk3";
    REQUIRE(pun::platform::SetFile::write(other, u::demo_from_set_state()));

    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    double now = 0.0;
    (void)model.update(now += 16.0);
    for (int i = 0; i < 3; ++i) {
        REQUIRE(model.create_scene() != e::no_scene);
    }
    (void)model.update(now += 16.0);
    u::TrackList row{u::max_tracks, 1};
    model.history().attach(&row, nullptr); // the row's part of a copy (issue #458)
    model.history().opened(); // the guard on (issue #461): every copy is a step
    const auto steps = [&] { return model.history().size(); };
    const auto steps0 = steps();

    FromSetPanel panel(model);
    panel.this_row = [&]() -> const u::TrackList& { return row; };
    panel.edit_row = [&](const std::function<void(u::TrackList&)>& edit) { edit(row); };
    panel.recent_sets = [&] {
        u::RecentSetMenu m;
        m.items.push_back({temp.dir / "live.punk3", "live", false}); // this set: left out
        m.items.push_back({path, "drums", false});
        m.items.push_back({temp.dir / "gone.punk3", "gone", true});
        return m;
    };
    panel.current_set = [&] { return temp.dir / "live.punk3"; };
    fs::path chosen;
    int choosers = 0;
    panel.choose_file = [&](std::function<void(fs::path)> done) {
        ++choosers;
        done(chosen);
    };
    std::vector<bool> opened;
    panel.on_open_changed = [&](bool o) {
        opened.push_back(o);
        panel.setVisible(o);
    };
    // The preview's seam: what it was asked to play.
    struct Heard {
        std::size_t track = 0;
        bool clip = false;
        e::SoundSlot slot = e::SoundSlot::a;
        e::ClipId id = e::no_clip;
        bool loaded = false;
    };
    std::vector<Heard> heard;
    int stops = 0;
    std::optional<FromSetPlaying> playing;
    FromSetPanel::Preview preview;
    preview.sound = [&](const FromSetSource& s, std::size_t track, e::SoundSlot slot) {
        heard.push_back({track, false, slot, e::no_clip, s.loaded(track)});
        playing = FromSetPlaying{track, false, slot, e::no_clip, 0.0};
        return true;
    };
    preview.clip = [&](const FromSetSource& s, std::size_t track, e::ClipId id) {
        heard.push_back({track, true, e::SoundSlot::a, id, s.loaded(track)});
        playing = FromSetPlaying{track, true, e::SoundSlot::a, id, 0.0};
        return true;
    };
    preview.stop = [&] {
        ++stops;
        playing.reset();
    };
    preview.playing = [&] { return playing; };
    panel.set_preview(preview);
    pun::ui::LearnSession learn;
    panel.set_learn(&learn);

    const auto block = sound_block(1920, 1080, u::BottomHeight::normal);
    juce::Component window;
    window.setSize(block.w, block.h);
    panel.setBounds(0, 0, block.w, block.h);
    window.addChildComponent(panel);
    pun::test::show_on_desktop(window);
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    const auto frame = [&] {
        (void)model.update(now += 16.0);
        panel.tick();
    };
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto tap_at = [&](juce::Rectangle<int> r) {
        REQUIRE_FALSE(r.isEmpty());
        const auto at = window.getLocalPoint(&panel, r.getCentre()).toFloat();
        time += 1000;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at,
                              juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        time += 20;
        pun::test::send_mouse(*peer, juce::MouseInputSource::InputSourceType::mouse, at, juce::ModifierKeys(),
                              juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        frame();
    };
    const auto click = [&](juce::Component& c) {
        REQUIRE(c.isShowing());
        CHECK_FALSE(c.getWantsKeyboardFocus());
        tap_at(panel.getLocalArea(&c, c.getLocalBounds()));
    };
    using I = u::FromSetItem;
    using K = u::FromSetKey;

    // Opened: the recent sets, this one left out, the missing one dim and
    // not opened by a tap.
    panel.open();
    frame();
    CHECK(opened == std::vector<bool>{true});
    CHECK(panel.isVisible());
    CHECK_FALSE(panel.browsing());
    REQUIRE(panel.listed().size() == 2);
    CHECK(panel.listed()[0].name == "drums");
    CHECK(panel.listed()[0].info == juce::String(juce::CharPointer_UTF8("7 TRACKS \xc2\xb7 18 CLIPS \xc2\xb7 124 BPM 4/4")));
    CHECK(panel.listed()[1].missing);
    CHECK(panel.file_button().isShowing());
    CHECK_FALSE(panel.key_button(K::track).isShowing());
    tap_at(panel.listed_bounds(1));
    CHECK_FALSE(panel.browsing());
    // FILE...: cancelled, then a set.
    click(panel.file_button());
    CHECK(choosers == 1);
    CHECK_FALSE(panel.browsing());
    chosen = other;
    click(panel.file_button());
    REQUIRE(panel.browsing());
    CHECK(panel.source().path() == other);
    click(panel.other_button()); // OTHER SET: back to the list
    CHECK_FALSE(panel.browsing());
    CHECK_FALSE(panel.source().is_open());
    tap_at(panel.listed_bounds(0));
    REQUIRE(panel.browsing());
    CHECK(panel.source().outline().name == "drums");
    REQUIRE(panel.source().outline().tracks.size() == 7);
    CHECK(panel.panel_layout().rows_shown >= 7);

    // The keys at every size: shown, square or wide.
    for (const auto& s : {std::pair{1920, u::BottomHeight::grown}, std::pair{1280, u::BottomHeight::normal},
                          std::pair{1920, u::BottomHeight::normal}}) {
        const auto b = sound_block(s.first, s.first == 1280 ? 800 : 1080, s.second);
        INFO(b.w << "x" << b.h);
        window.setSize(b.w, b.h);
        panel.setBounds(0, 0, b.w, b.h);
        frame();
        for (std::size_t k = 0; k < u::from_set_key_count; ++k) {
            auto& key = panel.key_button(static_cast<K>(k));
            CHECK(key.isShowing());
            CHECK(key.getWidth() >= key.getHeight());
            CHECK(panel.getLocalBounds().contains(key.getBounds()));
        }
        CHECK(panel.arrow_button(true).isShowing());
        CHECK(panel.close_button().getWidth() >= panel.close_button().getHeight());
    }

    // Nothing picked: no key lit; a key says to pick first.
    for (std::size_t k = 0; k < u::from_set_key_count; ++k) {
        CHECK_FALSE(panel.key_button(static_cast<K>(k)).selected());
    }
    click(panel.key_button(K::sound));
    CHECK(panel.note().startsWith("PICK"));
    CHECK(engine.clip_store().size() == 0);

    // A clip: picked, CLIP lit, heard (its track loaded first); again: stops.
    const auto& bass = panel.source().outline().tracks[3];
    const u::FromSetPick chorus{I::clip, 3, 1};
    tap_at(panel.item_bounds(chorus));
    CHECK(panel.pick() == chorus);
    CHECK(panel.key_button(K::clip).selected());
    CHECK_FALSE(panel.key_button(K::sound).selected());
    REQUIRE(heard.size() == 1);
    CHECK(heard[0].clip);
    CHECK(heard[0].track == bass.track);
    CHECK(heard[0].id == bass.clips[1].id);
    CHECK(heard[0].loaded);
    CHECK(panel.playing().has_value());
    CHECK(panel.note().contains("PICKED T04 BASS"));
    CHECK(panel.note().contains("CHORUS 8 BARS"));
    tap_at(panel.item_bounds(chorus));
    CHECK(stops == 1);
    CHECK_FALSE(panel.playing().has_value());
    CHECK(panel.pick() == chorus);
    // A sound: heard; STOP stops it. A TRACK FX tile only picks.
    tap_at(panel.item_bounds({I::sound_b, 3, 0}));
    REQUIRE(heard.size() == 2);
    CHECK(heard[1].slot == e::SoundSlot::b);
    CHECK(panel.key_button(K::sound).selected());
    click(panel.stop_button());
    CHECK(stops == 2);
    tap_at(panel.item_bounds({I::track_fx, 0, 0}));
    CHECK(heard.size() == 2);
    CHECK(panel.key_button(K::track_fx).selected());
    CHECK(panel.pick() == u::FromSetPick{I::track_fx, 0, 0});

    // CLIP copies CHORUS into the selected track's column.
    tap_at(panel.item_bounds(chorus));
    click(panel.key_button(K::clip));
    CHECK(panel.note() == "CHORUS COPIED");
    CHECK(steps() == steps0 + 1);
    CHECK(model.history().undo_label() == "FROM SET CLIP 01");
    CHECK(engine.clip_store().size() == 1);
    // TRACK: the selected track holds a clip now, so the first free one (T02).
    tap_at(panel.item_bounds({I::track, 0, 0}));
    CHECK(panel.key_button(K::track).selected());
    CHECK(panel.key_button(K::track).detail() == "> NEW 02");
    click(panel.key_button(K::track));
    CHECK(row.count() == 2);
    CHECK(row.name(1) == "KICK");
    CHECK(panel.note() == "KICK COPIED TO T02 KICK");
    CHECK(steps() == steps0 + 2);
    CHECK(model.history().undo_label() == "FROM SET TRACK 02");
    // TRACK OVER 01: asks; ✕ leaves it; ✓ replaces it.
    CHECK(panel.key_button(K::track_over).detail() == "OVER 01");
    click(panel.key_button(K::track_over));
    CHECK(panel.asking());
    CHECK(panel.note().startsWith("REPLACE T01 TRACK 01 WITH T01 KICK?"));
    CHECK_FALSE(panel.key_button(K::track_over).isShowing());
    click(panel.answer_button(false));
    CHECK_FALSE(panel.asking());
    CHECK(panel.note() == "NOT REPLACED");
    CHECK(row.name(0) == "TRACK 01");
    click(panel.key_button(K::track_over));
    click(panel.answer_button(true));
    CHECK_FALSE(panel.asking());
    CHECK(row.name(0) == "KICK");
    CHECK(steps() == steps0 + 3);
    CHECK(model.history().undo_label() == "FROM SET TRACK OVER 01");
    // ALL CLIPS of BASS into the selected track; a learned SOUND copy.
    tap_at(panel.item_bounds({I::midi_fx, 3, 0}));
    CHECK(panel.key_button(K::midi_fx).selected());
    click(panel.key_button(K::all_clips));
    CHECK(panel.note().startsWith("3 CLIPS COPIED"));
    e::AppAction press;
    press.pressed = true;
    panel.perform(u::FromSetCtl::copy_sound, press);
    CHECK(panel.note() == "SOUND OF BASS COPIED");
    CHECK(steps() == steps0 + 5);
    CHECK(model.history().undo_label() == "FROM SET SOUND 01");
    frame();

    // The set's UNDO (Ctrl+Z), step by step, back to the first copy (the
    // CLIP), the TRACKS row's part with them (issue #458): T02 off the row
    // again, T01's name as it was.
    for (int i = 0; i < 4; ++i) {
        CHECK(model.history().undo() == u::SetHistory::Outcome::done);
        frame();
    }
    CHECK(steps() == steps0 + 1);
    CHECK(model.history().violations() == 0);
    CHECK(row.count() == 1);
    CHECK(row.name(0) == "TRACK 01");
    CHECK(model.track_sound(0).track.empty());
    CHECK(model.track_sound(1).track.empty());
    CHECK(model.track_sound(0).channel.fx == e::SetChannel{}.fx);
    CHECK(model.track_sound(1).channel.fx == e::SetChannel{}.fx);
    CHECK(engine.clip_store().get(model.scenes().scenes.at(1).contents.slots.at(0)) != nullptr); // CHORUS
    CHECK(model.scenes().scenes.at(0).contents.slots.at(1) == e::no_clip); // KICK's clips out of T02

    // The learned actions: ▼ moves the picked row, the picks act in it.
    panel.perform(u::FromSetCtl::pick_track, press);
    const auto picked_row = panel.pick().row;
    panel.perform(u::FromSetCtl::row_down, press);
    CHECK(panel.pick() == u::FromSetPick{I::track, picked_row + 1, 0});
    click(panel.arrow_button(false));
    CHECK(panel.pick().row == picked_row);
    panel.perform(u::FromSetCtl::pick_clip, press);
    CHECK(panel.pick().item == I::clip);
    const auto first_clip = panel.pick().clip;
    panel.perform(u::FromSetCtl::pick_clip, press);
    CHECK(panel.pick().clip != first_clip);
    // Learn mode: a tap picks the key's action, nothing copies.
    learn.start();
    frame();
    tap_at(panel.key_button(K::clip).getBounds());
    CHECK(learn.marked() == "fromset_copy_clip");
    CHECK(steps() == steps0 + 1);
    learn.stop();
    frame();

    // CLOSE: the preview stops, the set goes, SHAPE comes back.
    tap_at(panel.item_bounds({I::sound_a, 0, 0}));
    CHECK(playing.has_value());
    click(panel.close_button());
    CHECK(opened == std::vector<bool>{true, false});
    CHECK_FALSE(panel.is_open());
    CHECK_FALSE(panel.source().is_open());
    CHECK_FALSE(playing.has_value());
    // The copies outlive the panel: Ctrl+Z takes the CLIP back now, Ctrl+Y
    // brings it back.
    CHECK(steps() == steps0 + 1);
    const auto chorus_copy = model.scenes().scenes.at(1).contents.slots.at(0);
    CHECK(model.history().undo() == u::SetHistory::Outcome::done);
    frame();
    CHECK(model.scenes().scenes.at(1).contents.slots.at(0) == e::no_clip);
    CHECK(model.history().redo() == u::SetHistory::Outcome::done);
    frame();
    CHECK(model.scenes().scenes.at(1).contents.slots.at(0) == chorus_copy);
    CHECK(model.history().violations() == 0);
    // fromset_open opens it again, on the list.
    panel.perform(u::FromSetCtl::open, press);
    CHECK(panel.is_open());
    CHECK_FALSE(panel.browsing());
    CHECK(panel.escape());
    CHECK_FALSE(panel.is_open());
}

TEST_CASE("from set panel ui: the real preview plays a tap; again and CLOSE stop it; a refusal says why",
          "[ui][from_set][preview]")
{
    using Phase = pun::app::FromSetPreviewPhase;
    using I = u::FromSetItem;
    juce::ScopedJuceInitialiser_GUI juce_init;
    TempDir temp;
    const auto path = temp.dir / "lead.punk3";
    REQUIRE(pun::platform::SetFile::write(path, hearable_set()));

    e::Engine engine; // no device: rendered here
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    u::TrackList row{u::max_tracks, 1};
    const auto block = sound_block(1920, 1080, u::BottomHeight::normal);
    const auto make_panel = [&](FromSetPanel& p) {
        p.this_row = [&]() -> const u::TrackList& { return row; };
        p.edit_row = [&](const std::function<void(u::TrackList&)>& edit) { edit(row); };
        p.setBounds(0, 0, block.w, block.h);
    };

    FromSetPanel panel(model);
    make_panel(panel);
    CHECK(panel.live_preview() == nullptr);
    panel.attach_preview(engine);
    REQUIRE(panel.live_preview() != nullptr);
    const auto& preview = *panel.live_preview();
    std::vector<float> left(512);
    std::vector<float> right(512);
    double now = 0.0;
    const auto frame = [&] {
        float* out[] = {left.data(), right.data()};
        engine.render(out, 2, 512);
        (void)model.update(now += 16.0);
        panel.tick();
    };
    const auto ready = [&] {
        REQUIRE(panel.live_preview()->wait(std::chrono::seconds(30)));
        for (int i = 0; i < 4; ++i) {
            frame();
        }
    };
    REQUIRE(panel.open_set(path));
    frame();

    // A sound: starting (the mark dim), then playing; a second tap stops it.
    const u::FromSetPick lead{I::sound_a, 0, 0};
    panel.tap(lead);
    CHECK(panel.pick() == lead);
    CHECK(preview.phase() != Phase::off);
    REQUIRE(panel.playing());
    CHECK(panel.playing()->starting);
    CHECK_FALSE(panel.playing()->clip);
    CHECK(panel.playing()->track == panel.source().outline().tracks[0].track);
    ready();
    CHECK(preview.phase() == Phase::playing);
    REQUIRE(panel.playing());
    CHECK_FALSE(panel.playing()->starting);
    panel.tap(lead);
    CHECK(preview.phase() == Phase::off);
    CHECK_FALSE(panel.playing());

    // A clip: looped, its playhead moving through it.
    REQUIRE_FALSE(panel.source().outline().tracks[0].clips.empty());
    const auto id = panel.source().outline().tracks[0].clips[0].id;
    const u::FromSetPick clip{I::clip, 0, 0};
    panel.tap(clip);
    CHECK(preview.phase() != Phase::off);
    ready();
    CHECK(preview.phase() == Phase::playing);
    REQUIRE(panel.playing());
    CHECK(panel.playing()->clip);
    CHECK(panel.playing()->id == id);
    CHECK_FALSE(panel.playing()->starting);
    const double before = panel.playing()->position;
    for (int i = 0; i < 20; ++i) {
        frame();
    }
    REQUIRE(panel.playing());
    CHECK(panel.playing()->position > before);
    CHECK(panel.playing()->position < 1.0);
    // STOP stops it; a tap starts it again, and CLOSE stops it.
    panel.stop_preview();
    CHECK(preview.phase() == Phase::off);
    panel.tap(lead);
    CHECK(preview.phase() != Phase::off);
    panel.tap(clip);
    CHECK(preview.phase() != Phase::off);
    ready();
    REQUIRE(panel.playing());
    CHECK(panel.playing()->clip);
    panel.close();
    CHECK(preview.phase() == Phase::off);
    CHECK_FALSE(panel.playing());
    frame();
    CHECK(engine.preview_status().state == e::PreviewState::off);

    // OTHER SET stops it too.
    REQUIRE(panel.open_set(path));
    panel.tap(lead);
    CHECK(preview.phase() != Phase::off);
    panel.other_set();
    CHECK(preview.phase() == Phase::off);
    CHECK_FALSE(panel.playing());

    // A refusal: no audio device (an engine never prepared). The line says why.
    e::Engine silent;
    FromSetPanel quiet(model);
    make_panel(quiet);
    quiet.attach_preview(silent);
    REQUIRE(quiet.open_set(path));
    quiet.tap(lead);
    CHECK(quiet.pick() == lead);
    CHECK_FALSE(quiet.playing());
    CHECK(quiet.live_preview()->phase() == Phase::off);
    CHECK(quiet.note() == "CAN'T HEAR IT: NO AUDIO DEVICE");
}
