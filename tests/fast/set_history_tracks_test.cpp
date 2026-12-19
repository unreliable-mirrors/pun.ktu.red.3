// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Set-wide UNDO / REDO: TRACKS (issue #458, ADR 0477). The TRACKS row's
// scope (which tracks, their order, names and colours; MASTER's spectrum
// overlay with it) and the row's edits as steps: + ADD, DUPLICATE (its clips
// and scene slots), DELETE (the track's instrument, its slots, the
// modulation aimed at it, modulators listening to it, other tracks' COMP
// keyed from it, the overlay), MOVE, a name and a colour; a run of MOVEs or
// of colour taps one step; a sound naming its track one step with it; a
// selection putting a track on the row not a step; nothing that plays stops
// or relaunches; the row off the exemption list (now empty).

#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/ui/master_tab.hpp>
#include <pun/ui/set_history.hpp>
#include <pun/ui/track_row_edits.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace e = pun::engine;
namespace u = pun::ui;
using u::SetHistory;
using u::UndoScope;

namespace {

e::EngineConfig config()
{
    e::EngineConfig c = pun::test::manual_pitch_cache({}, 0);
    c.sound_shaper.background = false;
    c.key_analyzer.background = false;
    c.take_copier_background = false;
    return c;
}

e::ClipContents a_clip(const char* name)
{
    e::ClipContents c;
    c.name = name;
    c.beats = 4;
    e::ClipNote n;
    n.pitch = 60;
    n.start = 0;
    n.length = 120;
    c.notes.push_back(n);
    return c;
}

struct Rig {
    e::Engine engine;
    u::ViewModel model;
    u::TrackList row;
    u::SpectrumOverlay overlay;
    double clock = 1000.0;
    std::vector<SetHistory::Violation> violations;
    std::vector<float> left = std::vector<float>(512);
    std::vector<float> right = std::vector<float>(512);

    explicit Rig(std::size_t on_row = 2)
        : engine(config()), model(engine, [this](const e::Command& c) { return engine.push_command(c); }),
          row(u::max_tracks, on_row)
    {
        engine.prepare(48000.0, 512);
        auto& h = history();
        h.attach(&row, &overlay);
        h.set_clock([this] { return clock; });
        h.set_pointer_probe([] { return false; });
        h.set_violation_handler([this](const SetHistory::Violation& v) { violations.push_back(v); });
        h.opened();
    }
    SetHistory& history() { return model.history(); }
    // A block on the audio thread, then a frame (the open step closes).
    void frame(double ms = 600.0)
    {
        float* out[] = {left.data(), right.data()};
        engine.render(out, 2, 512);
        clock += ms;
        (void)model.update(clock);
    }
    void settle(int frames = 4)
    {
        for (int i = 0; i < frames; ++i) {
            frame(20.0);
        }
    }
    void settle_until(const std::function<bool()>& done)
    {
        for (int i = 0; i < 200 && !done(); ++i) {
            frame(20.0);
        }
        REQUIRE(done());
    }
    void undo()
    {
        REQUIRE(history().undo() == SetHistory::Outcome::done);
        settle();
    }
    void redo()
    {
        REQUIRE(history().redo() == SetHistory::Outcome::done);
        settle();
    }
    [[nodiscard]] std::string label() { return std::string(history().undo_label()); }
    [[nodiscard]] e::ClipId slot(e::SceneId scene, std::size_t track) const
    {
        const auto s = engine.scene_store().get(scene);
        return s != nullptr && track < s->contents().slots.size() ? s->contents().slots[track] : e::no_clip;
    }
    [[nodiscard]] e::ClipId playing(std::size_t track) const { return engine.track_clip(track).playing; }
};

e::ModAssignment level_of(std::size_t track, float to)
{
    e::ModAssignment a;
    a.modulator = 0;
    a.target = e::channel_address(track, e::ChannelParam::level);
    a.from = 0.0f;
    a.to = to;
    return a;
}

bool aimed_at(const e::SetModulators& m, std::size_t track)
{
    for (const auto& a : m.assignments) {
        if (a.target.track == track && !a.follow_selected) {
            return true;
        }
    }
    return false;
}

constexpr std::size_t note_track = static_cast<std::size_t>(e::NoteSetting::note_track);

} // namespace

TEST_CASE("set history tracks: + ADD is a step; undone the track is off the row, redone on it again (issue 458)",
          "[ui][undo][tracks]")
{
    Rig r;
    auto& h = r.history();
    const auto steps = h.size();
    const auto pos = u::add_row_track(r.model, r.row);
    REQUIRE(pos == std::size_t{2});
    CHECK(r.row.engine_track(2) == 2);
    CHECK(h.size() == steps + 1);
    CHECK(r.label() == "ADD TRACK 03");
    r.frame();
    r.undo();
    CHECK(r.row.count() == 2);
    CHECK_FALSE(r.row.position_of(2).has_value());
    r.redo();
    REQUIRE(r.row.count() == 3);
    CHECK(r.row.engine_track(2) == 2);
    CHECK(r.violations.empty());
}

TEST_CASE("set history tracks: DELETE is one step with all it changes; undone all of it is back (issue 458)",
          "[ui][undo][tracks]")
{
    Rig r(3);
    auto& h = r.history();
    // Track 2 (engine track 1): a sound, a name and colour, a clip in a
    // scene, modulation aimed at it, a NOTE modulator listening to it, track
    // 1's COMP keyed from it, on the spectrum overlay.
    REQUIRE(r.model.make_osc(1));
    u::rename_row_track(r.model, r.row, 1, "BASS");
    u::colour_row_track(r.model, r.row, 1, 6);
    const auto clip = r.model.create_clip(a_clip("RIFF"));
    REQUIRE(clip != e::no_clip);
    const auto scene = r.model.create_scene();
    REQUIRE(scene != e::no_scene);
    (void)r.model.set_scene_slot(scene, 1, clip);
    REQUIRE(r.slot(scene, 1) == clip);
    REQUIRE(r.model.assign_modulation(level_of(1, 0.5f)));
    REQUIRE(r.model.set_modulator(3, e::default_modulator_settings(e::ModType::note)));
    REQUIRE(r.model.set_modulator_setting(3, note_track, 1.0f));
    REQUIRE(r.model.set_track_fx(0, 0, e::EffectType::comp));
    REQUIRE(r.model.set_track_fx_param(0, 0, e::fx_key_param, 2.0f)); // KEY T2
    {
        SetHistory::Transaction t(h, "SPECTRUM T02 ON", UndoScope::of_spectrum());
        REQUIRE(r.overlay.toggle(1) == u::SpectrumOverlay::Toggle::added);
    }
    r.settle();
    const auto sound = r.model.track_sound(1);
    const auto mods = r.engine.capture_modulators();
    const auto comp_channel = r.engine.capture_channel(0);
    REQUIRE(aimed_at(mods, 1));
    REQUIRE(comp_channel.fx.slots[0].params[e::fx_key_param] == 2.0f);
    const auto steps = h.size();

    REQUIRE(u::delete_row_track(r.model, r.row, 1));
    r.settle();
    CHECK(h.size() == steps + 1);
    CHECK(r.label() == "DELETE TRACK 02");
    CHECK(r.row.count() == 2);
    CHECK_FALSE(r.row.position_of(1).has_value());
    CHECK(r.model.track_sound(1).track.empty());
    CHECK(r.slot(scene, 1) == e::no_clip);
    CHECK_FALSE(aimed_at(r.engine.capture_modulators(), 1));
    CHECK(r.engine.capture_modulators().slots[3].values[note_track] == static_cast<float>(e::mod_note_track_selected));
    CHECK(r.engine.capture_channel(0).fx.slots[0].params[e::fx_key_param] == static_cast<float>(e::fx_key_self));
    CHECK(r.overlay.empty());
    CHECK(r.model.clip(clip) != nullptr); // a delete doesn't remove clips

    r.undo();
    REQUIRE(r.row.count() == 3);
    CHECK(r.row.position_of(1) == std::size_t{1});
    CHECK(r.row.name(1) == "BASS");
    CHECK(r.row.colour(1) == 6);
    CHECK(r.model.track_sound(1).track == sound.track);
    CHECK(r.model.track_sound(1).channel == sound.channel);
    CHECK(r.slot(scene, 1) == clip);
    CHECK(r.engine.capture_modulators() == mods);
    CHECK(r.engine.capture_channel(0) == comp_channel);
    CHECK(r.overlay.tracks() == std::vector<std::size_t>{1});

    r.redo();
    CHECK(r.row.count() == 2);
    CHECK(r.model.track_sound(1).track.empty());
    CHECK(r.slot(scene, 1) == e::no_clip);
    CHECK_FALSE(aimed_at(r.engine.capture_modulators(), 1));
    CHECK(r.overlay.empty());
    CHECK(r.violations.empty());
}

TEST_CASE("set history tracks: a delete undone brings the track back without relaunching; nothing else stops "
          "(issue 458)",
          "[ui][undo][tracks]")
{
    Rig r;
    REQUIRE(r.model.make_osc(0));
    REQUIRE(r.model.make_osc(1));
    const auto c0 = r.model.create_clip(a_clip("ONE"));
    const auto c1 = r.model.create_clip(a_clip("TWO"));
    REQUIRE(r.model.play());
    REQUIRE(r.model.launch_clip_on(0, c0));
    REQUIRE(r.model.launch_clip_on(1, c1));
    r.settle_until([&r, c0, c1] { return r.playing(0) == c0 && r.playing(1) == c1; });

    REQUIRE(u::delete_row_track(r.model, r.row, 1));
    r.settle_until([&r] { return r.playing(1) == e::no_clip; }); // the delete stops its clip
    CHECK(r.playing(0) == c0);
    r.undo();
    for (int i = 0; i < 10; ++i) {
        r.frame(20.0);
        REQUIRE(r.playing(1) == e::no_clip); // not relaunched
        REQUIRE(r.playing(0) == c0);         // nothing else stops
    }
    CHECK(r.row.count() == 2);
    CHECK(r.model.clip(c1) != nullptr);
    r.redo();
    CHECK(r.playing(0) == c0);
    CHECK(r.violations.empty());
}

TEST_CASE("set history tracks: DUPLICATE is one step with its clips and slots; redone under the same ids "
          "(issue 458)",
          "[ui][undo][tracks]")
{
    Rig r;
    auto& h = r.history();
    REQUIRE(r.model.make_osc(0));
    u::rename_row_track(r.model, r.row, 0, "BASS");
    const auto clip = r.model.create_clip(a_clip("RIFF"));
    const auto scene = r.model.create_scene();
    (void)r.model.set_scene_slot(scene, 0, clip);
    r.settle();
    const auto steps = h.size();
    const auto spare = r.row.free_track();
    REQUIRE(spare == std::size_t{2});

    const auto d = u::duplicate_row_track(r.model, r.row, 0, *spare);
    REQUIRE(d.result.ok);
    REQUIRE(d.position == std::size_t{1});
    r.settle();
    CHECK(h.size() == steps + 1);
    CHECK(r.label() == "DUPLICATE TRACK 01");
    CHECK(r.row.engine_track(1) == 2);
    CHECK(r.row.name(1) == "BASS 2");
    const auto copy = r.slot(scene, 2);
    REQUIRE(copy != e::no_clip);
    CHECK(copy != clip);
    CHECK(r.model.track_sound(2).track == r.model.track_sound(0).track);

    r.undo();
    CHECK(r.row.count() == 2);
    CHECK_FALSE(r.row.position_of(2).has_value());
    CHECK(r.slot(scene, 2) == e::no_clip);
    CHECK(r.model.clip(copy) == nullptr); // nothing uses it: it goes
    CHECK(r.model.track_sound(2).track.empty());
    CHECK(r.slot(scene, 0) == clip);

    r.redo();
    REQUIRE(r.row.count() == 3);
    CHECK(r.row.engine_track(1) == 2);
    CHECK(r.row.name(1) == "BASS 2");
    CHECK(r.slot(scene, 2) == copy);
    CHECK(r.model.clip(copy) != nullptr);
    CHECK(r.violations.empty());
}

TEST_CASE("set history tracks: a duplicate undone while its copy plays: the copy plays on, silent, until the track "
          "lets go (issue 458)",
          "[ui][undo][tracks]")
{
    Rig r;
    auto& h = r.history();
    REQUIRE(r.model.make_osc(0));
    const auto clip = r.model.create_clip(a_clip("RIFF"));
    REQUIRE(r.model.play());
    REQUIRE(r.model.launch_clip_on(0, clip));
    r.settle_until([&r, clip] { return r.playing(0) == clip; });
    const auto d = u::duplicate_row_track(r.model, r.row, 0, 2);
    REQUIRE(d.result.ok);
    r.settle_until([&r] { return r.playing(2) != e::no_clip; });
    const auto copy = r.playing(2);
    REQUIRE(copy != clip);

    r.undo();
    for (int i = 0; i < 10; ++i) {
        r.frame(20.0);
        REQUIRE(r.playing(2) == copy); // nothing stops
        REQUIRE(r.playing(0) == clip);
    }
    CHECK_FALSE(r.row.position_of(2).has_value());
    CHECK(r.model.track_sound(2).track.empty()); // its sound went: silent
    CHECK(h.letting_go() == 1);
    CHECK(r.model.clip(copy) != nullptr);

    // The next + ADD takes that engine track, clean: its clip stops there and
    // the copy goes.
    const auto pos = u::add_row_track(r.model, r.row);
    REQUIRE(pos.has_value());
    CHECK(r.row.engine_track(*pos) == 2);
    r.settle_until([&h] { return h.letting_go() == 0; });
    CHECK(r.playing(2) == e::no_clip);
    CHECK(r.model.clip(copy) == nullptr);
    CHECK(r.playing(0) == clip);
    CHECK(r.violations.empty());
}

TEST_CASE("set history tracks: MOVE, a name and a colour are steps; runs fold (issue 458)", "[ui][undo][tracks]")
{
    Rig r(3);
    auto& h = r.history();
    const auto steps = h.size();
    // A run of moves of one track: one step.
    REQUIRE(u::move_row_track(r.model, r.row, 0, +1) == std::size_t{1});
    REQUIRE(u::move_row_track(r.model, r.row, 1, +1) == std::size_t{2});
    CHECK(r.row.order() == std::vector<std::size_t>{1, 2, 0});
    CHECK(h.size() == steps + 1);
    CHECK(r.label() == "MOVE TRACK 01");
    CHECK_FALSE(u::move_row_track(r.model, r.row, 2, +1).has_value()); // at the end: nothing
    CHECK(h.size() == steps + 1);
    r.frame();
    r.undo();
    CHECK(r.row.order() == std::vector<std::size_t>{0, 1, 2});
    r.redo();
    CHECK(r.row.order() == std::vector<std::size_t>{1, 2, 0});
    r.frame();

    // Names: a step each (typed: never merged).
    u::rename_row_track(r.model, r.row, 1, "VOX");
    u::rename_row_track(r.model, r.row, 1, "LEAD");
    CHECK(h.size() == steps + 3);
    CHECK(r.label() == "RENAME TRACK 02");
    r.undo();
    CHECK(r.row.custom_name(1) == "VOX");
    r.undo();
    CHECK(r.row.custom_name(1).empty());
    r.redo();
    r.redo();
    CHECK(r.row.custom_name(1) == "LEAD");
    r.frame();

    // A colour: a run of taps one step.
    const auto colour = r.row.colour(2);
    u::colour_row_track(r.model, r.row, 2, static_cast<std::uint8_t>((colour + 1) % u::tracks::colours));
    u::colour_row_track(r.model, r.row, 2, static_cast<std::uint8_t>((colour + 2) % u::tracks::colours));
    CHECK(h.size() == steps + 4);
    CHECK(r.label() == "COLOUR TRACK 03");
    r.frame();
    r.undo();
    CHECK(r.row.colour(2) == colour);
    r.redo();
    CHECK(std::size_t{r.row.colour(2)} == (std::size_t{colour} + 2) % u::tracks::colours);
    CHECK(r.violations.empty());
}

TEST_CASE("set history tracks: a sound naming its track is one step with the name (issue 458)", "[ui][undo][tracks]")
{
    Rig r;
    auto& h = r.history();
    const auto steps = h.size();
    {
        // As the SOUNDS... picker and IMPORT... do: the name joins the step.
        SetHistory::Transaction step(h, "SOUND VELVET HAZE 02", UndoScope::of_track(1));
        REQUIRE(r.model.make_osc(1));
        u::rename_row_track(r.model, r.row, 1, "VELVET HAZE");
    }
    CHECK(h.size() == steps + 1);
    CHECK(r.label() == "SOUND VELVET HAZE 02");
    r.undo();
    CHECK(r.row.custom_name(1).empty());
    CHECK(r.model.track_sound(1).track.empty());
    r.redo();
    CHECK(r.row.custom_name(1) == "VELVET HAZE");
    CHECK(r.violations.empty());
}

TEST_CASE("set history tracks: a selection putting a track on the row is not a step; an undo leaves it (issue 458)",
          "[ui][undo][tracks]")
{
    Rig r;
    auto& h = r.history();
    REQUIRE(u::add_row_track(r.model, r.row) == std::size_t{2});
    r.frame();
    const auto steps = h.size();
    REQUIRE(u::enable_row_track(r.model, r.row, 5) == std::size_t{3});
    r.frame();
    CHECK(h.size() == steps);
    CHECK(r.violations.empty());
    // Undoing the + ADD takes track 3 off; track 6 stays where the
    // selection put it.
    r.undo();
    CHECK(r.row.order() == std::vector<std::size_t>{0, 1, 5});
    r.redo();
    CHECK(r.row.order() == std::vector<std::size_t>{0, 1, 2, 5}); // back at its place
    CHECK(r.violations.empty());
}

TEST_CASE("set history tracks: the row is off the exemption list, which is empty (issue 458)", "[ui][undo][tracks]")
{
    STATIC_CHECK(u::set_changes_not_yet_steps == 0u);
    CHECK((UndoScope::of_row().changes() & u::set_change_row) != 0u);
    CHECK((UndoScope::of_whole_track(3).changes() & u::set_change_row) != 0u);
    Rig r;
    // The row changed behind the history's back: caught.
    REQUIRE(r.row.move(0, +1).has_value());
    r.frame();
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].changes == u::set_change_row);
    CHECK_FALSE(r.violations[0].outside_scope);
    // A step with the row out of its scope: caught too.
    r.violations.clear();
    {
        SetHistory::Transaction t(r.history(), "TEMPO ONLY", UndoScope::of_transport());
        r.row.rename(0, "LEAD");
    }
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].outside_scope);
    CHECK(r.violations[0].changes == u::set_change_row);
}
