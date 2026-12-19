// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// FROM SET (issue #448, ADR 0471): another set read read-only, browsed
// without its audio and copied from: a whole track (into the selected empty
// track, the first free one, over a used one only when confirmed), its sound,
// its TRACK FX and MIDI FX chains, one clip or all of them. Samples come into
// this set (the copy plays and saves with the other file gone), SPEECH keeps
// its text, voice and renders, the other file is never changed, and UNDO
// takes each copy back as one step. Real set files, written in the test.

#include "FromSet.h"

#include "support/temp_path.hpp"
#include "support/test_samples.hpp"
#include "support/test_speech.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/platform/set_file.hpp>
#include <pun/ui/from_set.hpp>
#include <pun/ui/set_session.hpp>
#include <pun/ui/track_fx.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
namespace e = pun::engine;
namespace u = pun::ui;
using pun::app::FromSetSource;
using pun::platform::SetFile;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("from-set");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

juce::File to_juce(const fs::path& p) { return juce::File(juce::String(p.wstring().c_str())); }

std::string bytes_of(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void write_zip(const fs::path& p, const std::vector<std::pair<std::string, std::string>>& entries)
{
    juce::ZipFile::Builder zip;
    for (const auto& [name, text] : entries) {
        zip.addEntry(std::make_unique<juce::MemoryInputStream>(text.data(), text.size(), true), 0, name.c_str(),
                     juce::Time::getCurrentTime());
    }
    juce::FileOutputStream out(to_juce(p));
    REQUIRE(out.openedOk());
    REQUIRE(zip.writeToStream(out, nullptr));
}

bool same_samples(const e::Sample& x, const e::Sample& y)
{
    if (x.sample_rate() != y.sample_rate() || x.channel_count() != y.channel_count() || x.frames() != y.frames()) {
        return false;
    }
    for (std::uint32_t c = 0; c < x.channel_count(); ++c) {
        if (std::memcmp(x.channel(c), y.channel(c), static_cast<std::size_t>(x.frames()) * sizeof(float)) != 0) {
            return false;
        }
    }
    return true;
}

e::ClipContents clip(std::string name, std::uint32_t beats, std::uint8_t pitch, std::string text = {})
{
    e::ClipContents c;
    c.name = std::move(name);
    c.beats = beats;
    e::ClipNote n;
    n.pitch = pitch;
    n.length = 480;
    c.notes.push_back(n);
    n.start = 960;
    n.pitch = static_cast<std::uint8_t>(pitch + 7);
    c.notes.push_back(n);
    c.text = std::move(text);
    return c;
}

// The other set: BASS (a sample and a SAW, two effects, an ARP, three clips
// over three scenes, one of them in two) and VOX (SPEECH, a clip with words).
e::SetState other_set()
{
    e::SetState s;
    s.transport.tempo_bpm = 97.0;
    s.tracks.resize(2);
    s.channels.resize(2);
    auto& bass = s.tracks[0];
    bass.a.audio = pun::test::sine_sample(110.0, 48000.0, 0.5, 0.8);
    bass.a.root_key = 45;
    bass.b.osc.wave = e::OscWave::saw;
    bass.filter.type = e::FilterType::low_pass;
    bass.filter.cutoff_hz = 900.0;
    bass.amp.release_seconds = 0.4;
    bass.balance = 0.3f;
    auto& ch = s.channels[0];
    ch.level_db = -6.0f;
    ch.pan = 0.25f;
    ch.fx.slots[0].type = e::EffectType::distortion;
    ch.fx.slots[0].mix = 0.5f;
    ch.fx.slots[1].type = e::EffectType::delay;
    ch.midi_fx.slots[0].type = e::MidiFxType::arp;
    auto& vox = s.tracks[1];
    vox.a.speech = pun::test::speech_settings("hello world");
    vox.a.speech.voice = "classic/silver";
    vox.a.speech_renders = {{"hello world", pun::test::tone_speech(3)}};
    s.clips.push_back({1, clip("BASSLINE", 8, 40), false});
    s.clips.push_back({2, clip("FILL", 4, 43), false});
    s.clips.push_back({3, clip("SPEAK", 4, 60, "say this"), false});
    e::SceneContents a;
    a.slots = {1, 3};
    e::SceneContents b;
    b.slots = {2, e::no_clip};
    e::SceneContents c;
    c.slots = {1, e::no_clip};
    s.scenes = {{1, a}, {2, b}, {3, c}};
    s.row.present = true;
    s.row.tracks = {{0, "BASS", 3}, {1, "VOX", 5}};
    e::clamp_set_state(s);
    return s;
}

// This set: an engine and its view model, track 1 on the row, three scenes.
struct ThisSet {
    e::Engine engine;
    std::unique_ptr<u::ViewModel> model;
    u::TrackList row{u::max_tracks, 1};
    double now = 0.0;

    explicit ThisSet(std::size_t scenes = 3)
    {
        engine.prepare(48000.0, 512);
        model = std::make_unique<u::ViewModel>(engine, [this](const e::Command& c) { return engine.push_command(c); });
        tick();
        for (std::size_t i = 0; i < scenes; ++i) {
            REQUIRE(model->create_scene() != e::no_scene);
        }
        tick();
        model->history().attach(&row, nullptr); // the row's part of a copy (issue #458)
        model->history().opened(); // the guard on: every copy is a step (issue #461)
    }
    void tick() { (void)model->update(now += 16.0); }
    // A few blocks and frames: the commands sent are taken, and a clip an
    // undo took back goes once nothing uses it (SetHistory::tick).
    void settle()
    {
        std::vector<float> l(512), r(512);
        float* out[] = {l.data(), r.data()};
        for (int b = 0; b < 4; ++b) {
            engine.render(out, 2, 512);
            tick();
        }
    }
    // Ctrl+Z: the set's UNDO.
    bool undo()
    {
        const bool done = model->history().undo() == u::SetHistory::Outcome::done;
        settle();
        return done;
    }
    bool redo()
    {
        const bool done = model->history().redo() == u::SetHistory::Outcome::done;
        settle();
        return done;
    }
    [[nodiscard]] e::ClipId slot(std::size_t scene, std::size_t track) const
    {
        const auto& s = model->scenes().scenes.at(scene).contents.slots;
        return track < s.size() ? s[track] : e::no_clip;
    }
    [[nodiscard]] std::shared_ptr<const e::Clip> clip_at(std::size_t scene, std::size_t track) const
    {
        return model->clip(slot(scene, track));
    }
    // Peak of `blocks` blocks with a note held on `track`.
    float play(std::size_t track, int blocks = 40)
    {
        REQUIRE(model->play_note(track, 57, 1.0f, true));
        std::vector<float> l(512), r(512);
        float* out[] = {l.data(), r.data()};
        float peak = 0.0f;
        for (int b = 0; b < blocks; ++b) {
            engine.render(out, 2, 512);
            for (std::size_t i = 0; i < 512; ++i) {
                peak = std::max({peak, std::fabs(l[i]), std::fabs(r[i])});
            }
            tick();
        }
        (void)model->play_note(track, 57, 0.0f, false);
        return peak;
    }
};

struct Fixture {
    juce::ScopedJuceInitialiser_GUI juce_init;
    TempDir t;
    fs::path path = t.dir / "LIVE A.punk3";
    e::SetState source = other_set();
    Fixture() { REQUIRE(SetFile::write(path, source)); }
};

u::FromSetRequest request(u::FromSetPart part, std::size_t source_track, std::optional<std::size_t> into = {})
{
    u::FromSetRequest r;
    r.part = part;
    r.source_track = source_track;
    r.into = into;
    return r;
}

} // namespace

TEST_CASE("from set: another set is browsed without its audio", "[ui][from_set]")
{
    Fixture f;
    FromSetSource src;
    REQUIRE(src.open(f.path).empty());
    REQUIRE(src.is_open());
    const auto& o = src.outline();
    CHECK(o.name == "LIVE A");
    CHECK(o.tempo_bpm == 97.0);
    REQUIRE(o.tracks.size() == 2);

    const auto& bass = o.tracks[0];
    CHECK(bass.track == 0);
    CHECK(bass.number == 1);
    CHECK(bass.name == "BASS");
    CHECK(bass.colour == 3);
    CHECK(bass.sounds[0].kind == u::FromSetSoundKind::sample);
    CHECK(bass.sounds[0].label == "SAMPLE 0.5 S");
    CHECK(bass.sounds[1].kind == u::FromSetSoundKind::osc);
    CHECK(bass.sounds[1].label == "SAW");
    CHECK(bass.track_fx == std::vector<std::string>{u::track_fx_name(e::EffectType::distortion),
                                                    u::track_fx_name(e::EffectType::delay)});
    CHECK(bass.midi_fx.size() == 1);
    REQUIRE(bass.clips.size() == 2); // BASSLINE (scenes 1 and 3) once, FILL
    CHECK(bass.clips[0].name == "BASSLINE");
    CHECK(bass.clips[0].bars == 2);
    CHECK(bass.clips[0].notes.size() == 2);
    CHECK(bass.clips[1].name == "FILL");

    const auto& vox = o.tracks[1];
    CHECK(vox.name == "VOX");
    CHECK(vox.sounds[0].kind == u::FromSetSoundKind::speech);
    CHECK(vox.sounds[0].label == "SPEECH SILVER");
    CHECK(vox.sounds[1].kind == u::FromSetSoundKind::none);
    REQUIRE(vox.clips.size() == 1);
    CHECK(vox.clips[0].text == "say this");

    // No audio decoded: not the sample, not the speech.
    REQUIRE(src.state() != nullptr);
    CHECK(src.state()->tracks[0].a.audio == nullptr);
    CHECK(src.state()->tracks[1].a.speech_renders.empty());
    CHECK_FALSE(src.loaded(0));

    // A set whose sample is damaged still browses (nothing decodes it); a
    // full read refuses it.
    const fs::path damaged = f.t.dir / "DAMAGED.punk3";
    write_zip(damaged, {{"set.json", SetFile::to_json(f.source)},
                        {"samples/0001.wav", "RIFF not really a wave"},
                        {"samples/0002.wav", "nor this"}});
    CHECK_FALSE(SetFile::read(damaged));
    const auto outline = SetFile::read_outline(damaged);
    REQUIRE(outline);
    REQUIRE(outline.audio.size() >= 2);
    CHECK(outline.audio[0][0].sample);
    CHECK(outline.audio[0][0].frames == 24000);
    CHECK(outline.audio[1][0].speech_renders == 1);
    // ... and loading that track's audio says why.
    FromSetSource broken;
    REQUIRE(broken.open(damaged).empty());
    CHECK(broken.load(0) == pun::platform::set_reason::bad_sample);
    CHECK_FALSE(broken.loaded(0));

    // A file that isn't there.
    CHECK(src.open(f.t.dir / "GONE.punk3") == pun::platform::set_reason::not_found);
    CHECK_FALSE(src.is_open());
}

TEST_CASE("from set: read_tracks decodes only the tracks asked for", "[ui][from_set]")
{
    Fixture f;
    const auto r = SetFile::read_tracks(f.path, {1});
    REQUIRE(r);
    CHECK(r.state->tracks[0].a.audio == nullptr); // not asked for: read empty
    CHECK(r.state->tracks[0].b.osc.wave == e::OscWave::saw);
    REQUIRE(r.state->tracks[1].a.speech_renders.size() == 1);
    CHECK(r.state->tracks[1].a.speech_renders[0].speech != nullptr);
    CHECK(r.state->clips.size() == 3);
}

TEST_CASE("from set: a whole track goes into the empty selected track, then the first free one", "[ui][from_set]")
{
    Fixture f;
    ThisSet here;
    FromSetSource src;
    REQUIRE(src.open(f.path).empty());

    // Track 1 is selected and empty: BASS goes there.
    REQUIRE(u::from_set_track_empty(*here.model, 0));
    const auto bass = src.copy(*here.model, here.row, request(u::FromSetPart::track, 0));
    REQUIRE(bass.reason.empty());
    REQUIRE(bass.result.ok);
    CHECK(bass.result.track == 0);
    CHECK_FALSE(bass.result.added);
    CHECK(src.loaded(0));
    here.tick();
    const auto now = here.model->track_sound(0);
    REQUIRE(now.track.a.audio != nullptr);
    CHECK(same_samples(*now.track.a.audio, *f.source.tracks[0].a.audio));
    CHECK(now.track.b.osc.wave == e::OscWave::saw);
    CHECK(now.track.filter == f.source.tracks[0].filter);
    CHECK(now.track.amp == f.source.tracks[0].amp);
    CHECK(now.channel.fx == f.source.channels[0].fx);
    CHECK(now.channel.midi_fx == f.source.channels[0].midi_fx);
    CHECK(now.channel.level_db == -6.0f);
    CHECK(now.channel.pan == 0.25f);
    CHECK(here.row.count() == 1);
    CHECK(here.row.name(0) == "BASS");
    CHECK(here.row.colour(0) == 3);
    // Its clips take the column, scene by scene; the two uses share one copy.
    CHECK(bass.result.clips_copied == 2);
    CHECK(bass.result.clips_placed == 2);
    REQUIRE(here.clip_at(0, 0) != nullptr);
    CHECK(here.clip_at(0, 0)->name() == "BASSLINE");
    CHECK(here.clip_at(0, 0)->contents().notes == f.source.clips[0].contents.notes);
    CHECK(here.clip_at(1, 0)->name() == "FILL");
    CHECK(here.slot(2, 0) == here.slot(0, 0));
    CHECK_FALSE(here.engine.clip_linked(here.slot(0, 0)));
    CHECK(u::from_set_note(request(u::FromSetPart::track, 0), bass.result, "BASS", "TRACK 01") ==
          "BASS COPIED TO TRACK 01");

    // Track 1 is used now: VOX goes to the first free track, on the row.
    const auto vox = src.copy(*here.model, here.row, request(u::FromSetPart::track, 1));
    REQUIRE(vox.result.ok);
    CHECK(vox.result.track == 1);
    CHECK(vox.result.added);
    REQUIRE(here.row.count() == 2);
    CHECK(here.row.engine_track(1) == 1);
    CHECK(here.row.name(1) == "VOX");
    CHECK(here.row.colour(1) == 5);
}

TEST_CASE("from set: a whole track over a used track needs the confirm", "[ui][from_set]")
{
    Fixture f;
    ThisSet here;
    FromSetSource src;
    REQUIRE(src.open(f.path).empty());
    REQUIRE(here.model->make_osc(0));
    REQUIRE(here.model->set_track_level(0, -3.0f));
    here.tick();
    REQUIRE_FALSE(u::from_set_track_empty(*here.model, 0));
    const auto before = here.model->track_sound(0);

    auto r = request(u::FromSetPart::track, 0, 0);
    const auto refused = src.copy(*here.model, here.row, r);
    CHECK_FALSE(refused.result.ok);
    CHECK(refused.result.refusal == u::FromSetRefusal::used);
    here.tick();
    CHECK(here.model->track_sound(0) == before); // nothing changed
    CHECK(here.model->set_clips().empty());
    CHECK(u::from_set_refusal_note(refused.result.refusal, "TRACK 01") ==
          "TRACK 01 IS IN USE: COPY AGAIN TO REPLACE IT");

    r.confirm = true;
    const auto done = src.copy(*here.model, here.row, r);
    REQUIRE(done.result.ok);
    CHECK(done.result.track == 0);
    here.tick();
    REQUIRE(here.model->track_sound(0).track.a.audio != nullptr);
    CHECK(here.model->track_sound(0).channel.level_db == -6.0f);

    // The set's UNDO (issue #461): one step; the track exactly as it was, its
    // clips gone, the row's name as it was (issue #458).
    const auto steps = here.model->history().size();
    CHECK(here.model->history().undo_label() == "FROM SET TRACK OVER 01");
    const auto bassline = here.slot(0, 0);
    REQUIRE(here.undo());
    CHECK(here.model->history().size() == steps - 1);
    CHECK(here.model->track_sound(0) == before);
    CHECK(here.row.name(0) == "TRACK 01"); // its own name again
    CHECK(here.slot(0, 0) == e::no_clip);
    CHECK(here.model->set_clips().empty());
    // REDO: all of it again, the clips under their ids.
    REQUIRE(here.redo());
    CHECK(here.row.name(0) == "BASS");
    CHECK(here.model->track_sound(0).channel.level_db == -6.0f);
    CHECK(here.model->track_sound(0).track.a.audio != nullptr);
    CHECK(here.slot(0, 0) == bassline);
    CHECK(here.slot(2, 0) == bassline);
    CHECK(here.model->set_clips().size() == 2);
    CHECK(here.model->history().violations() == 0);
}

TEST_CASE("from set: the sound only, as LOAD: the channel stays", "[ui][from_set]")
{
    Fixture f;
    ThisSet here;
    FromSetSource src;
    REQUIRE(src.open(f.path).empty());
    REQUIRE(here.model->set_track_level(0, -9.0f));
    REQUIRE(here.model->set_track_fx(0, 0, e::EffectType::tremolo));
    here.tick();
    const auto before = here.model->track_sound(0);

    const auto c = src.copy(*here.model, here.row, request(u::FromSetPart::sound, 0));
    REQUIRE(c.result.ok);
    here.tick();
    const auto now = here.model->track_sound(0);
    REQUIRE(now.track.a.audio != nullptr);
    CHECK(same_samples(*now.track.a.audio, *f.source.tracks[0].a.audio));
    CHECK(now.track.filter == f.source.tracks[0].filter);
    CHECK(now.track.balance == 0.3f);
    CHECK(now.channel == before.channel); // TREMOLO and -9 dB stay
    CHECK(here.row.name(0) == "TRACK 01"); // the name too
    CHECK(here.model->set_clips().empty());

    CHECK(here.model->history().undo_label() == "FROM SET SOUND 01");
    REQUIRE(here.undo());
    CHECK(here.model->track_sound(0) == before);
    REQUIRE(here.redo());
    CHECK(here.model->track_sound(0).track == now.track);
    CHECK(here.model->history().violations() == 0);

    // A track without a sound has nothing to give: no step.
    ThisSet other;
    const auto steps = other.model->history().size();
    e::SetState empty = f.source;
    empty.tracks[0] = {};
    const auto none = u::copy_from_set(*other.model, other.row, empty, request(u::FromSetPart::sound, 0));
    CHECK(none.refusal == u::FromSetRefusal::nothing);
    CHECK(other.model->history().size() == steps);
}

TEST_CASE("from set: TRACK FX and MIDI FX chains, as PASTE; UNDO puts each back", "[ui][from_set]")
{
    Fixture f;
    ThisSet here;
    FromSetSource src;
    REQUIRE(src.open(f.path).empty());
    REQUIRE(here.model->make_osc(0));
    REQUIRE(here.model->set_track_level(0, -2.0f));
    REQUIRE(here.model->set_track_fx(0, 0, e::EffectType::reverb));
    here.tick();
    const auto before = here.model->track_sound(0);

    const auto fx = src.copy(*here.model, here.row, request(u::FromSetPart::track_fx, 0));
    REQUIRE(fx.result.ok);
    CHECK_FALSE(src.loaded(0)); // a chain needs no audio
    here.tick();
    auto now = here.model->track_sound(0);
    CHECK(now.channel.fx == f.source.channels[0].fx);
    CHECK(now.channel.level_db == -2.0f);
    CHECK(now.track == before.track);
    CHECK(now.channel.midi_fx == before.channel.midi_fx);

    const auto midi = src.copy(*here.model, here.row, request(u::FromSetPart::midi_fx, 0));
    REQUIRE(midi.result.ok);
    here.tick();
    now = here.model->track_sound(0);
    CHECK(now.channel.midi_fx == f.source.channels[0].midi_fx);
    CHECK(now.channel.fx == f.source.channels[0].fx);

    REQUIRE(here.undo());
    here.tick();
    CHECK(here.model->track_sound(0).channel.midi_fx == before.channel.midi_fx);
    CHECK(here.model->track_sound(0).channel.fx == f.source.channels[0].fx);
    REQUIRE(here.undo());
    here.tick();
    CHECK(here.model->track_sound(0) == before);

    // VOX has no TRACK FX.
    const auto none = src.copy(*here.model, here.row, request(u::FromSetPart::track_fx, 1));
    CHECK(none.result.refusal == u::FromSetRefusal::nothing);
}

TEST_CASE("from set: one clip, or all of a track's, into the selected track's empty slots", "[ui][from_set]")
{
    Fixture f;
    ThisSet here;
    FromSetSource src;
    REQUIRE(src.open(f.path).empty());
    // Scene 2's slot of track 1 is taken already.
    const auto mine = here.model->create_clip(clip("MINE", 4, 72));
    REQUIRE(here.model->set_scene_slot(here.model->scenes().scenes[1].id, 0, mine));
    here.tick();

    // FILL (scene 2 there) can't take scene 2 here: the first empty slot.
    auto one = request(u::FromSetPart::clip, 0);
    one.clip = 2;
    const auto fill = src.copy(*here.model, here.row, one);
    REQUIRE(fill.result.ok);
    CHECK(fill.result.clips_copied == 1);
    CHECK(fill.result.clips_placed == 1);
    REQUIRE(here.clip_at(0, 0) != nullptr);
    CHECK(here.clip_at(0, 0)->name() == "FILL");
    CHECK(here.slot(1, 0) == mine);
    CHECK(u::from_set_note(one, fill.result, "FILL", "TRACK 01") == "FILL COPIED");
    REQUIRE(here.undo());
    here.tick();
    CHECK(here.slot(0, 0) == e::no_clip);
    CHECK(here.model->set_clips().size() == 1); // MINE alone

    // All its clips: BASSLINE in scenes 1 and 3 (its places there), FILL
    // finds no empty slot left: kept, not in a scene.
    const auto all = src.copy(*here.model, here.row, request(u::FromSetPart::clips, 0));
    REQUIRE(all.result.ok);
    CHECK(all.result.clips_copied == 2);
    CHECK(all.result.clips_placed == 1);
    CHECK(here.clip_at(0, 0)->name() == "BASSLINE");
    CHECK(here.slot(2, 0) == here.slot(0, 0));
    CHECK(here.slot(1, 0) == mine);
    CHECK(here.model->set_clips().size() == 3);
    CHECK(u::from_set_note(request(u::FromSetPart::clips, 0), all.result, "BASS", "TRACK 01") ==
          "2 CLIPS COPIED \xC2\xB7 1 NOT IN A SCENE");
    // The sound and the channel aren't touched.
    CHECK(here.model->track_sound(0).track.empty());

    // UNDO: one step, every clip it made gone.
    REQUIRE(here.undo());
    here.tick();
    CHECK(here.slot(0, 0) == e::no_clip);
    CHECK(here.slot(2, 0) == e::no_clip);
    CHECK(here.slot(1, 0) == mine);
    CHECK(here.model->set_clips().size() == 1);

    // A clip the other set doesn't have.
    one.clip = 99;
    CHECK(src.copy(*here.model, here.row, one).result.refusal == u::FromSetRefusal::no_source);
}

TEST_CASE("from set: the samples come into this set: the copy plays and saves with the other file gone",
          "[ui][from_set]")
{
    Fixture f;
    ThisSet here;
    {
        FromSetSource src;
        REQUIRE(src.open(f.path).empty());
        REQUIRE(src.copy(*here.model, here.row, request(u::FromSetPart::track, 0)).result.ok);
        src.close(); // the panel closed: its samples let go
        CHECK_FALSE(src.is_open());
    }
    fs::remove(f.path);
    REQUIRE_FALSE(fs::exists(f.path));
    here.tick();

    // The ARP waits for the transport, and the test's effects hold all-zero
    // parameters (none set): heard without the chains.
    REQUIRE(here.model->set_midi_fx_bypass(0, true));
    REQUIRE(here.model->set_track_fx_bypass(0, true));
    CHECK(here.play(0) > 0.05f);

    // Saved with this set, read back whole.
    e::SetState mine = here.engine.capture_set();
    mine.row = u::row_of(here.row);
    const fs::path saved = f.t.dir / "MINE.punk3";
    REQUIRE(SetFile::write(saved, mine));
    const auto read = SetFile::read(saved);
    REQUIRE(read);
    REQUIRE(read.state->tracks[0].a.audio != nullptr);
    CHECK(same_samples(*read.state->tracks[0].a.audio, *f.source.tracks[0].a.audio));
    CHECK(read.state->row.tracks.at(0).name == "BASS");
}

TEST_CASE("from set: a SPEECH sound keeps its text, voice and speech; a clip its words", "[ui][from_set]")
{
    Fixture f;
    ThisSet here;
    FromSetSource src;
    REQUIRE(src.open(f.path).empty());
    const auto c = src.copy(*here.model, here.row, request(u::FromSetPart::track, 1));
    REQUIRE(c.result.ok);
    here.tick();
    const auto now = here.model->track_sound(c.result.track);
    CHECK(now.track.a.speech.on);
    CHECK(now.track.a.speech.text == "hello world");
    CHECK(now.track.a.speech.voice == "classic/silver");
    REQUIRE(now.track.a.speech_renders.size() == 1);
    CHECK(now.track.a.speech_renders == f.source.tracks[1].a.speech_renders);
    REQUIRE(here.clip_at(0, c.result.track) != nullptr);
    CHECK(here.clip_at(0, c.result.track)->contents().text == "say this");
}

TEST_CASE("from set: the other set's file is never changed", "[ui][from_set]")
{
    Fixture f;
    const auto bytes = bytes_of(f.path);
    const auto time = fs::last_write_time(f.path);
    ThisSet here;
    FromSetSource src;
    REQUIRE(src.open(f.path).empty());
    REQUIRE(src.load(0).empty());
    REQUIRE(src.load(1).empty());
    for (const auto part : {u::FromSetPart::track, u::FromSetPart::sound, u::FromSetPart::track_fx,
                            u::FromSetPart::midi_fx, u::FromSetPart::clips}) {
        (void)src.copy(*here.model, here.row, request(part, 0, 0));
    }
    // This set saved meanwhile, beside it.
    REQUIRE(SetFile::write(f.t.dir / "MINE.punk3", here.engine.capture_set()));
    src.close();
    CHECK(bytes_of(f.path) == bytes);
    CHECK((fs::last_write_time(f.path) == time)); // not decomposed: Catch can't print a file time on Apple Clang
}

TEST_CASE("from set: the set's UNDO takes a track copied into a free track back, as one step", "[ui][from_set]")
{
    Fixture f;
    ThisSet here;
    REQUIRE(here.model->make_osc(0)); // track 1 used: the copy goes to a free track
    here.tick();
    const auto before_1 = here.model->track_sound(0);
    const auto before_2 = here.model->track_sound(1);
    FromSetSource src;
    REQUIRE(src.open(f.path).empty());
    const auto c = src.copy(*here.model, here.row, request(u::FromSetPart::track, 0));
    REQUIRE(c.result.ok);
    REQUIRE(c.result.added);
    CHECK(c.result.track == 1);
    here.tick();
    CHECK(here.row.count() == 2);
    CHECK(here.model->set_clips().size() == 2);
    CHECK(here.model->history().undo_label() == "FROM SET TRACK 02");

    // One step: the track's sound, channel and clips back, and the track off
    // the row again (issue #458).
    CHECK(here.row.name(1) == "BASS");
    REQUIRE(here.undo());
    CHECK(here.row.count() == 1);
    CHECK_FALSE(here.row.position_of(1).has_value());
    CHECK(here.model->track_sound(0) == before_1);
    CHECK(here.model->track_sound(1).track == before_2.track);
    CHECK(here.model->track_sound(1).channel.fx == before_2.channel.fx);
    for (std::size_t s = 0; s < 3; ++s) {
        CHECK(here.slot(s, 1) == e::no_clip);
    }
    CHECK(here.model->set_clips().empty());
    // REDO: back on the row with its name and colour.
    REQUIRE(here.redo());
    REQUIRE(here.row.count() == 2);
    CHECK(here.row.engine_track(1) == 1);
    CHECK(here.row.name(1) == "BASS");
    CHECK(here.row.colour(1) == 3);
    CHECK(here.model->history().violations() == 0);
}

TEST_CASE("from set: a copy undone while its clip plays plays on; nothing stops", "[ui][from_set]")
{
    Fixture f;
    ThisSet here;
    FromSetSource src;
    REQUIRE(src.open(f.path).empty());
    auto one = request(u::FromSetPart::clip, 0);
    one.clip = 1; // BASSLINE
    REQUIRE(src.copy(*here.model, here.row, one).result.ok);
    here.settle();
    const auto copied = here.slot(0, 0);
    REQUIRE(copied != e::no_clip);
    REQUIRE(here.model->play());
    REQUIRE(here.model->launch_scene(here.model->scenes().scenes[0].id));
    for (int i = 0; i < 60 && here.engine.track_clip(0).playing != copied; ++i) {
        here.settle();
    }
    REQUIRE(here.engine.track_clip(0).playing == copied);

    // Undone: the slot empties, the clip plays on and is kept while it does.
    REQUIRE(here.undo());
    CHECK(here.slot(0, 0) == e::no_clip);
    for (int i = 0; i < 10; ++i) {
        here.settle();
        REQUIRE(here.engine.track_clip(0).playing == copied); // nothing stops
    }
    CHECK(here.model->clip(copied) != nullptr);
    CHECK(here.model->history().letting_go() == 1);
    // Redone before it goes: the slot holds it again, kept.
    REQUIRE(here.redo());
    CHECK(here.slot(0, 0) == copied);
    CHECK(here.model->history().letting_go() == 0);
    CHECK(here.engine.track_clip(0).playing == copied);
    CHECK(here.model->history().violations() == 0);
}

TEST_CASE("from set: an older set (format 1, 3.0.1's sends) is read and copied from as opening it would",
          "[ui][from_set]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    TempDir t;
    const fs::path path = t.dir / "OLD.punset";
    write_zip(path, {{"set.json", R"({ "format": 1, "app": "pun.ktu.red.3",
        "transport": { "tempo_bpm": 128.0 },
        "tracks": [ { "a": { "osc": { "wave": "square" } } } ],
        "channels": [ { "level_db": -4.0,
                        "sends": [ { "amount_db": -6.0, "tap": "post" }, { "amount_db": "-inf" } ] } ],
        "returns": { },
        "clips": [ { "id": 7, "name": "OLDIE", "bars": 2, "step": "1/16",
                     "notes": [ [ 60, 0, 240, 100, false ] ] } ],
        "scenes": [ { "id": 1, "name": "SCENE_001", "slots": [ 7 ], "bars": 0 } ] })"}});
    const auto bytes = bytes_of(path);

    FromSetSource src;
    REQUIRE(src.open(path).empty());
    CHECK(src.migrated().moved == 1); // the send became a DELAY, as on open
    const auto& o = src.outline();
    REQUIRE(o.tracks.size() == 1); // no row: the tracks that hold something
    CHECK(o.tracks[0].name == "TRACK 01");
    CHECK(o.tracks[0].sounds[0].label == "SQR");
    CHECK(o.tracks[0].track_fx == std::vector<std::string>{u::track_fx_name(e::EffectType::delay)});
    REQUIRE(o.tracks[0].clips.size() == 1);
    CHECK(o.tracks[0].clips[0].beats == 8); // 2 bars of format 1's 4/4
    CHECK(o.tracks[0].clips[0].bars == 2);

    ThisSet here;
    const auto c = src.copy(*here.model, here.row, request(u::FromSetPart::track, 0));
    REQUIRE(c.result.ok);
    here.tick();
    const auto now = here.model->track_sound(0);
    CHECK(now.track.a.osc.wave == e::OscWave::square);
    CHECK(now.channel.level_db == -4.0f);
    CHECK(now.channel.fx.slots[0].type == e::EffectType::delay);
    REQUIRE(here.clip_at(0, 0) != nullptr);
    CHECK(here.clip_at(0, 0)->name() == "OLDIE");
    CHECK(here.clip_at(0, 0)->contents().beats == 8);
    CHECK(bytes_of(path) == bytes);

    // A set from a newer version is refused, as opening it.
    write_zip(t.dir / "NEW.punk3", {{"set.json", R"({ "format": 99 })"}});
    CHECK(src.open(t.dir / "NEW.punk3") == pun::platform::set_reason::newer_version);
}
