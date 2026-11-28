// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Issue #172: a track deleted from the TRACKS row and the next + ADD taking
// its engine track again give a clean track, as in a fresh set: zone
// settings, channel, sends and taps, COMP, TRACK FX, MIDI FX, CUE, source
// and monitor, take length, its scene slots, the modulation assigned to it
// (and modulators listening to it go to SEL), name and colour. Through the
// app's view model, as the row does it; and through a saved set.

#include "support/temp_path.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/platform/set_file.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <vector>

using pun::engine::ChannelParam;
using pun::engine::ClipId;
using pun::engine::Engine;
using pun::engine::LfoSetting;
using pun::engine::ModAssignment;
using pun::engine::ModType;
using pun::engine::NoteSetting;
using pun::engine::SceneContents;
using pun::engine::SceneId;
using pun::engine::SetState;
using pun::engine::SoundParam;
using pun::engine::TrackSource;
using pun::ui::TrackList;
using pun::ui::ViewModel;

namespace {

void render(Engine& engine, int blocks)
{
    std::array<float, 512> left{};
    std::array<float, 512> right{};
    float* outputs[] = {left.data(), right.data()};
    for (int b = 0; b < blocks; ++b) {
        engine.render(outputs, 2, 512);
    }
}

std::size_t setting(LfoSetting s)
{
    return static_cast<std::size_t>(s);
}

std::size_t setting(NoteSetting s)
{
    return static_cast<std::size_t>(s);
}

// Everything a track can hold, away from its defaults, through the view
// model (the engine where the model has no call). Returns the clip.
ClipId fill_track(Engine& engine, ViewModel& model, std::size_t t)
{
    pun::engine::SamplerZone zone;
    zone.sample = pun::test::dc_sample(0.5f, 4800);
    zone.root_key = 48;
    zone.filter.type = pun::engine::FilterType::low_pass;
    zone.filter.cutoff_hz = 800.0;
    zone.amp.attack_seconds = 0.2;
    zone.balance = 0.25f;
    REQUIRE(model.publish_zone(t, zone));
    REQUIRE(model.set_track_level(t, -6.0f));
    REQUIRE(model.set_track_pan(t, 0.5f));
    REQUIRE(model.set_track_mute(t, true));
    REQUIRE(model.set_track_send(t, 0, -3.0f));
    REQUIRE(model.set_track_send_tap(t, 1, pun::engine::SendTap::pre));
    REQUIRE(model.set_track_comp_on(t, true));
    REQUIRE(model.set_track_comp_param(t, pun::engine::CompParam::threshold, -20.0f));
    REQUIRE(model.set_track_fx(t, 0, pun::engine::EffectType::distortion));
    REQUIRE(model.set_track_fx(t, 2, pun::engine::EffectType::tremolo));
    REQUIRE(model.set_track_fx_bypass(t, true));
    REQUIRE(model.add_midi_fx(t, pun::engine::MidiFxType::arp));
    REQUIRE(model.set_track_cue(t, true));
    REQUIRE(model.set_track_source(t, TrackSource::stereo(0)));
    REQUIRE(model.set_track_monitor(t, true));
    REQUIRE(engine.set_take_length(t, 2).fits);

    const ClipId clip = engine.clip_store().create({});
    REQUIRE(model.launch_clip_on(t, clip));

    // Modulation: M1 an LFO restarting on the track's notes, assigned to its
    // Level, to its cutoff with SEL, to track 1's Pan and to return A; M2 a
    // NOTE listening to track 1.
    auto lfo = pun::engine::default_modulator_settings(ModType::lfo);
    lfo.values[setting(LfoSetting::note_track)] = static_cast<float>(t);
    REQUIRE(model.set_modulator(0, lfo));
    auto note = pun::engine::default_modulator_settings(ModType::note);
    note.values[setting(NoteSetting::note_track)] = 0.0f;
    REQUIRE(model.set_modulator(1, note));
    REQUIRE(model.assign_modulation({0, pun::engine::channel_address(t, ChannelParam::level), 0.0f, 0.5f, false}));
    REQUIRE(model.assign_modulation({0, pun::engine::sound_address(t, SoundParam::cutoff), 0.0f, 0.5f, true}));
    REQUIRE(model.assign_modulation({0, pun::engine::channel_address(0, ChannelParam::pan), 0.0f, 0.5f, false}));
    REQUIRE(model.assign_modulation({1, pun::engine::return_address(0, pun::engine::return_level_param),0.0f, 0.5f, false}));
    REQUIRE(model.assign_modulation({1, pun::engine::track_comp_address(t, 0), 0.0f, 0.5f, false}));
    return clip;
}

bool targets(const std::vector<ModAssignment>& list, std::size_t t)
{
    return std::any_of(list.begin(), list.end(), [t](const ModAssignment& a) {
        return !a.follow_selected && a.target.track == t &&
               pun::engine::mod_domain_layout(a.target.domain).per_track;
    });
}

// The track holds nothing a fresh set's track doesn't (listening on IN 1-2
// as + ADD sets it).
void check_clean(Engine& engine, const ViewModel& model, std::size_t t)
{
    const SetState s = engine.capture_set();
    CHECK((t >= s.tracks.size() || s.tracks[t].empty()));
    CHECK((t >= s.channels.size() || s.channels[t].empty()));
    CHECK(engine.playing_sound(t, pun::engine::SoundSlot::a) == nullptr);
    CHECK_FALSE(engine.track_cue(t));
    CHECK(engine.track_status(t).source == TrackSource::stereo(0));
    CHECK_FALSE(engine.track_status(t).monitor);
    CHECK(engine.take_length(t) == pun::engine::default_take_bars);
    CHECK(engine.track_clip(t).current() == pun::engine::no_clip);
    for (const auto& scene : s.scenes) {
        CHECK((t >= scene.contents.slots.size() || scene.contents.slots[t] == pun::engine::no_clip));
    }
    CHECK_FALSE(targets(s.modulators.assignments, t));
    CHECK(model.state().tracks[t].source == TrackSource::stereo(0));
    CHECK_FALSE(model.state().tracks[t].has_sound);
    CHECK_FALSE(model.state().tracks[t].mute);
    CHECK_FALSE(model.state().tracks[t].monitor);
}

} // namespace

TEST_CASE("tracks row: delete then + ADD gives a clean track, everything else stays (issue 172)", "[ui][tracks]")
{
    Engine engine;
    engine.prepare(48000.0, 512);
    ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    TrackList list(16, 2);
    const std::size_t t = list.engine_track(1);
    list.rename(t, "BASS");

    const ClipId clip = fill_track(engine, model, t);
    SceneContents sc;
    sc.slots.assign(engine.track_count(), pun::engine::no_clip);
    sc.slots[0] = clip;
    sc.slots[t] = clip;
    const SceneId scene = engine.create_scene(sc);
    REQUIRE(scene != pun::engine::no_scene);
    REQUIRE(model.play());
    render(engine, 200);
    (void)model.update(0.0);

    // It all took.
    {
        const SetState s = engine.capture_set();
        REQUIRE(s.channels.size() > t);
        REQUIRE_FALSE(s.channels[t].empty());
        REQUIRE(s.tracks.size() > t);
        REQUIRE_FALSE(s.tracks[t].empty());
        REQUIRE(targets(s.modulators.assignments, t));
        REQUIRE(engine.track_cue(t));
        REQUIRE(engine.track_clip(t).current() == clip);
    }
    const auto before = engine.capture_set();

    // Delete (as the edit strip's check does), then + ADD.
    REQUIRE(model.delete_track(t));
    REQUIRE(list.remove(1));
    const auto added = list.add();
    REQUIRE(added);
    REQUIRE(list.engine_track(*added) == t); // the same engine track again
    REQUIRE(model.new_track(t));
    render(engine, 20);
    (void)model.update(300.0);

    check_clean(engine, model, t);
    CHECK(list.name(*added) == "TRACK 02"); // no name kept
    CHECK(list.colour_at(*added) == 1);     // the free colour

    // The modulators: M1's assignments to the track went, the others stay;
    // M1 listened to the deleted track and now hears the selected one, M2
    // still listens to track 1.
    const auto& bank = engine.modulation();
    CHECK(bank.modulator(0).values[setting(LfoSetting::note_track)] ==
          static_cast<float>(pun::engine::mod_note_track_selected));
    CHECK(bank.modulator(1).values[setting(NoteSetting::note_track)] == 0.0f);
    const auto now = engine.capture_set();
    CHECK(now.modulators.assignments.size() == 3); // track 1's Pan, return A, the SEL cutoff
    for (const ModAssignment& a : now.modulators.assignments) {
        CHECK((a.follow_selected || a.target.track != t ||
               !pun::engine::mod_domain_layout(a.target.domain).per_track));
    }

    // Everything else as it was: track 1, the scene's other slot, the clip,
    // the returns and the master.
    CHECK(now.scenes.size() == 1);
    CHECK(now.scenes[0].contents.slots[0] == clip);
    CHECK(now.clips == before.clips);
    CHECK(now.returns == before.returns);
    CHECK(now.master == before.master);
    CHECK(now.channels.empty()); // track 1 was never changed: no channel kept
}

TEST_CASE("tracks row: a set saved after delete and + ADD reopens with the clean track (issue 172)",
          "[ui][tracks][sets]")
{
    Engine engine;
    engine.prepare(48000.0, 512);
    ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    TrackList list(16, 2);
    const std::size_t t = list.engine_track(1);
    (void)fill_track(engine, model, t);
    render(engine, 20);
    REQUIRE(model.delete_track(t));
    REQUIRE(list.remove(1));
    REQUIRE(list.add());
    REQUIRE(model.new_track(t));
    render(engine, 20);

    SetState saved = engine.capture_set();
    saved.row.present = true;
    saved.row.tracks = {{0, "", 0}, {static_cast<std::uint32_t>(t), "", 1}};
    const auto path = pun::test::unique_temp_path("track-reset", ".punk3");
    REQUIRE(pun::platform::SetFile::write(path, saved));
    const auto read = pun::platform::SetFile::read(path);
    std::error_code ec;
    std::filesystem::remove(path, ec);
    REQUIRE(read);

    Engine opened;
    opened.prepare(48000.0, 512);
    ViewModel opened_model(opened, [&](const pun::engine::Command& c) { return opened.push_command(c); });
    REQUIRE(opened.restore_set(*read.state));
    REQUIRE(opened_model.set_track_source(t, TrackSource::stereo(0))); // the source is not in a set
    render(opened, 20);
    (void)opened_model.update(0.0);
    check_clean(opened, opened_model, t);
    CHECK(opened.capture_set().modulators == saved.modulators);
}

TEST_CASE("tracks row: + ADD cleans an engine track a set left holding a deleted track's settings (issue 172)",
          "[ui][tracks][sets]")
{
    // A set saved before the fix: the row leaves engine track 2 out, but
    // its channel, zone and assignments were saved.
    Engine engine;
    engine.prepare(48000.0, 512);
    ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    TrackList list(16, 1);
    const std::size_t t = 1;
    (void)fill_track(engine, model, t);
    render(engine, 20);
    const SetState old_set = engine.capture_set();
    REQUIRE_FALSE(old_set.channels[t].empty());

    Engine opened;
    opened.prepare(48000.0, 512);
    ViewModel opened_model(opened, [&](const pun::engine::Command& c) { return opened.push_command(c); });
    REQUIRE(opened.restore_set(old_set));
    render(opened, 20);
    REQUIRE(targets(opened.capture_set().modulators.assignments, t));

    const auto added = list.add();
    REQUIRE(added);
    REQUIRE(list.engine_track(*added) == t);
    REQUIRE(opened_model.new_track(t));
    render(opened, 20);
    (void)opened_model.update(0.0);
    check_clean(opened, opened_model, t);
    CHECK_FALSE(opened_model.new_track(16)); // out of range
}
