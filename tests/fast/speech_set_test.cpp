// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPEECH in files (issue #350, ADR 0374): a set with SPEECH sounds, clip TEXTs
// and the rendered speech with its marks round-trips through a .punk3 file;
// what is not there stays out of set.json; a damaged one is read as far as it
// goes; saved sounds and kept clips carry it. Platform test.

#include "support/temp_path.hpp"
#include "support/test_speech.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/platform/clip_library.hpp>
#include <pun/platform/set_file.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace pun::engine;
using pun::platform::SetFile;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("speech-set");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

const std::string spanish = "canci\xC3\xB3n \"uno\"\nl\xC3\xADnea dos";

SetState speech_set()
{
    SetState s;
    s.tracks.resize(2);
    s.tracks[0].a.speech = pun::test::speech_settings("the default");
    s.tracks[0].a.speech.words_per_minute = 140;
    s.tracks[0].a.speech_controls.correct_ms = 120.0; // issue #351
    s.tracks[0].a.osc.oct = -1;
    s.tracks[0].a.osc.cents = 12.5;
    s.tracks[0].a.speech_renders = {{"the default", pun::test::tone_speech(3)}, {spanish, pun::test::tone_speech(2, 700.0)}};
    s.tracks[0].b.osc.wave = OscWave::saw;
    s.tracks[1].b.speech = pun::test::speech_settings(spanish, SpeechWords::phrase);
    s.tracks[1].b.speech.language = "es";
    s.tracks[1].b.speech.mode = SpeechMode::robot;
    s.tracks[1].b.speech_controls.bands = 11; // issue #352
    s.tracks[1].b.speech_controls.shift = -4.5;
    s.tracks[1].b.speech_controls.blend = 0.25;
    s.tracks[1].b.speech_renders = {{"sung", pun::test::sung_speech(120.0)}};
    ClipContents c;
    c.name = "SUNG";
    c.text = spanish;
    ClipNote n;
    n.length = 480;
    c.notes.push_back(n);
    s.clips.push_back({3, c, false});
    c.text.clear();
    s.clips.push_back({4, c, false});
    SceneContents scene;
    scene.slots = {3, 4};
    s.scenes.push_back({1, scene});
    clamp_set_state(s);
    return s;
}

} // namespace

TEST_CASE("speech set: sounds, texts, audio and marks round-trip through a file", "[speech][set]")
{
    const TempDir tmp;
    const SetState s = speech_set();
    REQUIRE(s.tracks[0].a.speech_renders.size() == 2);
    const fs::path path = tmp.dir / "speech.punk3";
    REQUIRE(SetFile::write(path, s).ok);
    const auto read = SetFile::read(path);
    REQUIRE(read.state);
    // A WAV keeps the audio exactly, and the marks come back with it.
    CHECK((*read.state == s));
    CHECK(read.state->tracks[0].a.speech_renders == s.tracks[0].a.speech_renders);
    CHECK(read.state->tracks[0].a.speech_renders[0].speech->syllables().size() > 0);
    CHECK(read.state->tracks[0].a.speech_controls.correct_ms == 120.0);
    CHECK(read.state->tracks[0].a.osc.oct == -1);
    CHECK(read.state->tracks[0].a.osc.cents == 12.5);
    CHECK(read.state->tracks[0].a.speech.mode == SpeechMode::tune);
    CHECK(read.state->tracks[1].b.speech.mode == SpeechMode::robot);
    CHECK(read.state->tracks[1].b.speech_controls.bands == 11);
    CHECK(read.state->tracks[1].b.speech_controls.shift == -4.5);
    CHECK(read.state->tracks[1].b.speech_controls.blend == 0.25);
    CHECK(read.state->tracks[0].a.speech_controls.bands == SpeechControls{}.bands);
    // The pitch isn't in the file: found again, the same.
    REQUIRE(read.state->tracks[1].b.speech_renders.size() == 1);
    const SpeechPitch& found = read.state->tracks[1].b.speech_renders[0].speech->pitch();
    const SpeechPitch& before = s.tracks[1].b.speech_renders[0].speech->pitch();
    REQUIRE(found.marks().size() > 10);
    REQUIRE(found.marks().size() == before.marks().size());
    for (std::size_t i = 0; i < found.marks().size(); ++i) {
        CHECK(found.marks()[i].at == before.marks()[i].at);
    }
    CHECK(read.state->clips[0].contents.text == spanish);
    CHECK(SetFile::to_json(*read.state) == SetFile::to_json(s));
    // It plays without the speech library: nothing it has is asked for again.
    const auto missing = missing_speech(*read.state);
    REQUIRE(missing.size() == 1); // track 2's default was never rendered
    CHECK(missing[0] == SpeechRequest{"classic", "es", 175, spanish});
}

TEST_CASE("speech set: a NEURAL voice's speech is saved, and plays where the voice isn't installed", "[speech][set]")
{
    // Issue #348: the voice is only a name to the set; its audio is in the file.
    const TempDir tmp;
    SetState s;
    s.tracks.resize(1);
    s.tracks[0].a.speech = pun::test::speech_settings("sung words");
    s.tracks[0].a.speech.voice = "neural/en_US-lessac-medium";
    s.tracks[0].a.speech_renders = {{"sung words", pun::test::sung_speech(120.0)}};
    clamp_set_state(s);
    const fs::path path = tmp.dir / "neural.punk3";
    REQUIRE(SetFile::write(path, s).ok);
    const auto read = SetFile::read(path);
    REQUIRE(read.state);
    CHECK(read.state->tracks[0].a.speech.voice == "neural/en_US-lessac-medium");
    CHECK(read.state->tracks[0].a.speech_renders == s.tracks[0].a.speech_renders);
    CHECK(missing_speech(*read.state).empty()); // nothing to make: it plays as saved
}

TEST_CASE("speech set: a set without SPEECH or TEXTs says nothing of them; a damaged one is read as far as it goes",
          "[speech][set]")
{
    SetState plain = speech_set();
    plain.tracks[0] = {};
    plain.tracks[1] = {};
    plain.clips.erase(plain.clips.begin());
    const std::string json = SetFile::to_json(plain);
    CHECK(json.find("speech") == std::string::npos);
    CHECK(json.find("\"text\"") == std::string::npos);

    // Set.json alone has no audio: the settings, and everything asked for again.
    std::string spoken = SetFile::to_json(speech_set());
    const auto bare = SetFile::from_json(spoken);
    REQUIRE(bare.state);
    CHECK(bare.state->tracks[0].a.speech == speech_set().tracks[0].a.speech);
    CHECK(missing_speech(*bare.state).size() == 3);
    const auto at = spoken.find("\"words_per_minute\": 140");
    REQUIRE(at != std::string::npos);
    spoken.replace(at, 23, "\"words_per_minute\": \"x\"");
    const auto mode = spoken.find("\"mode\": \"tune\"");
    REQUIRE(mode != std::string::npos);
    spoken.replace(mode, 14, "\"mode\": \"sing\"");
    const auto correct = spoken.find("\"correct_ms\": 120");
    REQUIRE(correct != std::string::npos);
    spoken.replace(correct, 17, "\"correct_ms\": 1e9");
    const auto bands = spoken.find("\"bands\": 11");
    REQUIRE(bands != std::string::npos);
    spoken.replace(bands, 11, "\"bands\": -9");
    const auto blend = spoken.find("\"blend\": 0.25");
    REQUIRE(blend != std::string::npos);
    spoken.replace(blend, 13, "\"blend\": null");
    const auto damaged = SetFile::from_json(spoken);
    REQUIRE(damaged.state);
    CHECK(damaged.state->tracks[0].a.speech.words_per_minute == SpeechSettings::default_words_per_minute);
    CHECK(damaged.state->tracks[0].a.speech.mode == SpeechMode::tune);
    CHECK(damaged.state->tracks[0].a.speech_controls.correct_ms == SpeechControls::max_correct_ms);
    CHECK(damaged.state->tracks[1].b.speech_controls.bands == SpeechControls::min_bands);
    CHECK(damaged.state->tracks[1].b.speech_controls.shift == -4.5);
    CHECK(damaged.state->tracks[1].b.speech_controls.blend == 0.0);
}

TEST_CASE("speech set: a new sound's CORRECT is 40 ms; a set saved without one keeps 0 ms", "[speech][set]")
{
    // Issue #405 (ADR 0433): a new SPEECH sound starts at 40 ms ...
    SetState s = speech_set();
    CHECK(s.tracks[1].b.speech_controls.correct_ms == 40.0); // never set: the default
    const std::string json = SetFile::to_json(s);
    const auto read = SetFile::from_json(json);
    REQUIRE(read.state);
    CHECK(read.state->tracks[0].a.speech_controls.correct_ms == 120.0);
    CHECK(read.state->tracks[1].b.speech_controls.correct_ms == 40.0);

    // ... and a set from before CORRECT was stored (issue #351) had it at
    // 0 ms, at once: it reads 0, not the new default.
    std::string old = json;
    std::size_t removed = 0;
    for (auto at = old.find("\"correct_ms\""); at != std::string::npos; at = old.find("\"correct_ms\"")) {
        old.replace(at, 12, "\"unknown_ms\"");
        ++removed;
    }
    CHECK(removed == 2);
    const auto before = SetFile::from_json(old);
    REQUIRE(before.state);
    CHECK(before.state->tracks[0].a.speech_controls.correct_ms == 0.0);
    CHECK(before.state->tracks[1].b.speech_controls.correct_ms == 0.0);
    CHECK(before.state->tracks[0].a.speech == s.tracks[0].a.speech); // the rest as saved
    CHECK(before.state->tracks[1].b.speech_controls.bands == 11);
}

TEST_CASE("speech set: WORDS PHRASE LOOP round-trips; old sets keep theirs; an unknown one reads SYLLABLES",
          "[speech][set][phrase-loop]")
{
    // Issue #409 (ADR 0433): a third WORDS, saved by name.
    SetState s = speech_set();
    s.tracks[0].a.speech.words = SpeechWords::phrase_loop;
    const std::string json = SetFile::to_json(s);
    CHECK(json.find("\"words\": \"phrase_loop\"") != std::string::npos);
    const auto read = SetFile::from_json(json);
    REQUIRE(read.state);
    CHECK(read.state->tracks[0].a.speech.words == SpeechWords::phrase_loop);
    CHECK(read.state->tracks[1].b.speech.words == SpeechWords::phrase);

    // A set from before it: its SYLLABLES and PHRASE as they were.
    const std::string old = SetFile::to_json(speech_set());
    CHECK(old.find("phrase_loop") == std::string::npos);
    const auto before = SetFile::from_json(old);
    REQUIRE(before.state);
    CHECK(before.state->tracks[0].a.speech.words == SpeechWords::syllables);
    CHECK(before.state->tracks[1].b.speech.words == SpeechWords::phrase);

    // A WORDS this build doesn't know (a newer set's): SYLLABLES.
    std::string unknown = json;
    const auto at = unknown.find("\"words\": \"phrase_loop\"");
    REQUIRE(at != std::string::npos);
    unknown.replace(at, 22, "\"words\": \"chant\"");
    const auto later = SetFile::from_json(unknown);
    REQUIRE(later.state);
    CHECK(later.state->tracks[0].a.speech.words == SpeechWords::syllables);
}

TEST_CASE("speech set: MODE WORLD round-trips; old sets keep theirs; an unknown one reads TUNE", "[speech][set][world]")
{
    // Issue #420: a third MODE, saved by name. Its analysis isn't saved: the
    // renders are analysed again when the set plays.
    SetState s = speech_set();
    s.tracks[0].a.speech.mode = SpeechMode::world;
    const std::string json = SetFile::to_json(s);
    CHECK(json.find("\"mode\": \"world\"") != std::string::npos);
    const auto read = SetFile::from_json(json);
    REQUIRE(read.state);
    CHECK(read.state->tracks[0].a.speech.mode == SpeechMode::world);
    CHECK(read.state->tracks[1].b.speech.mode == SpeechMode::robot);

    // A set from before it: its TUNE and ROBOT as they were.
    const std::string old = SetFile::to_json(speech_set());
    CHECK(old.find("\"world\"") == std::string::npos);
    const auto before = SetFile::from_json(old);
    REQUIRE(before.state);
    CHECK(before.state->tracks[0].a.speech.mode == SpeechMode::tune);
    CHECK(before.state->tracks[1].b.speech.mode == SpeechMode::robot);

    // A MODE this build doesn't know (a newer set's): TUNE.
    std::string unknown = json;
    const auto at = unknown.find("\"mode\": \"world\"");
    REQUIRE(at != std::string::npos);
    unknown.replace(at, 15, "\"mode\": \"choir\"");
    const auto later = SetFile::from_json(unknown);
    REQUIRE(later.state);
    CHECK(later.state->tracks[0].a.speech.mode == SpeechMode::tune);
}

TEST_CASE("speech set: every sound keeps its voice; one without a voice in the file is the plain one", "[speech][set]")
{
    SetState s = speech_set();
    s.tracks[0].a.speech.voice = "classic/mist"; // issue #362
    std::string json = SetFile::to_json(s);
    const auto read = SetFile::from_json(json);
    REQUIRE(read.state);
    CHECK(read.state->tracks[0].a.speech.voice == "classic/mist");
    CHECK(read.state->tracks[1].b.speech.voice == "classic");
    CHECK(missing_speech(*read.state)[0].voice == "classic/mist"); // asked for in its own voice
    const std::string key = "\"voice\": \"classic/mist\"";
    const auto at = json.find(key);
    REQUIRE(at != std::string::npos);
    json.replace(at, key.size(), "\"voices\": 1");
    const auto old = SetFile::from_json(json);
    REQUIRE(old.state);
    CHECK(old.state->tracks[0].a.speech.voice == "classic");
}

TEST_CASE("speech set: a saved sound and a kept clip carry it", "[speech][set]")
{
    const TempDir tmp;
    SetState sound;
    sound.tracks.push_back(speech_set().tracks[0]);
    const fs::path path = tmp.dir / "voice.punk3sound";
    REQUIRE(SetFile::write_sound(path, sound).ok);
    const auto read = SetFile::read_sound(path);
    REQUIRE(read.state);
    REQUIRE(read.state->tracks.size() == 1);
    CHECK((read.state->tracks[0] == sound.tracks[0]));

    const ClipContents clip = speech_set().clips[0].contents;
    const auto kept = pun::platform::clip_from_json(pun::platform::clip_json(clip, "2026-12-14T00:00:00Z", 1));
    REQUIRE(kept);
    CHECK(kept->contents.text == clip.text);
    CHECK((kept->contents == normalize(clip)));
    ClipContents other = clip;
    other.text = "x";
    CHECK(pun::platform::clip_contents_hash(other) != pun::platform::clip_contents_hash(clip));
}

TEST_CASE("speech set: the pitch movement round-trips; a set saved without it has none", "[speech][set]")
{
    // Issue #413 (ADR 0433): VIBRATO, VIB RATE, VIB DELAY, DRIFT, SCOOP.
    SetState s = speech_set();
    SpeechControls& c = s.tracks[0].a.speech_controls;
    c.vibrato = 35.0;
    c.vib_rate = 6.25;
    c.vib_delay_ms = 400.0;
    c.drift = 4.0;
    c.scoop_ms = 50.0;
    const std::string json = SetFile::to_json(s);
    const auto read = SetFile::from_json(json);
    REQUIRE(read.state);
    CHECK(read.state->tracks[0].a.speech_controls == c);
    CHECK(read.state->tracks[1].b.speech_controls == s.tracks[1].b.speech_controls);

    // Without the fields: the amounts 0 (the sound as it was saved), RATE and
    // DELAY their defaults.
    std::string old = json;
    for (const char* name : {"\"vibrato\"", "\"vib_rate\"", "\"vib_delay_ms\"", "\"drift\"", "\"scoop_ms\""}) {
        const std::string key(name);
        int removed = 0;
        for (auto at = old.find(key); at != std::string::npos; at = old.find(key)) {
            old.replace(at, key.size(), "\"unknown\"");
            ++removed;
        }
        CHECK(removed == 2);
    }
    const auto before = SetFile::from_json(old);
    REQUIRE(before.state);
    const SpeechControls& b = before.state->tracks[0].a.speech_controls;
    CHECK(b.vibrato == 0.0);
    CHECK(b.vib_rate == SpeechControls::default_vib_rate);
    CHECK(b.vib_delay_ms == SpeechControls::default_vib_delay_ms);
    CHECK(b.drift == 0.0);
    CHECK(b.scoop_ms == 0.0);
    CHECK(b.correct_ms == 120.0);
}

TEST_CASE("speech set: a SPEECH track's DIRECTION REV round-trips", "[speech][set][direction]")
{
    // Issue #408: the track's direction, as for a sample.
    SetState s = speech_set();
    s.tracks[0].direction = PlayDirection::reverse;
    s.tracks[1].direction = PlayDirection::forward;
    const auto read = SetFile::from_json(SetFile::to_json(s));
    REQUIRE(read.state);
    CHECK(read.state->tracks[0].direction == PlayDirection::reverse);
    CHECK(read.state->tracks[1].direction == PlayDirection::forward);
    CHECK(read.state->tracks[0].a.speech == s.tracks[0].a.speech);
}

TEST_CASE("speech set: BRIGHT and BREATH round-trip; a set saved without them has none", "[speech][set]")
{
    // Issue #417 (ADR 0433 decision 7).
    SetState s = speech_set();
    SpeechControls& c = s.tracks[0].a.speech_controls;
    c.bright = 0.6;
    c.breath = 0.35;
    const std::string json = SetFile::to_json(s);
    const auto read = SetFile::from_json(json);
    REQUIRE(read.state);
    CHECK(read.state->tracks[0].a.speech_controls == c);
    CHECK(read.state->tracks[1].b.speech_controls == s.tracks[1].b.speech_controls);

    std::string old = json;
    for (const char* name : {"\"bright\"", "\"breath\""}) {
        const std::string key(name);
        int removed = 0;
        for (auto at = old.find(key); at != std::string::npos; at = old.find(key)) {
            old.replace(at, key.size(), "\"unknown\"");
            ++removed;
        }
        CHECK(removed == 2);
    }
    const auto before = SetFile::from_json(old);
    REQUIRE(before.state);
    CHECK(before.state->tracks[0].a.speech_controls.bright == 0.0);
    CHECK(before.state->tracks[0].a.speech_controls.breath == 0.0);
}

TEST_CASE("speech set: modulation on WORDS and DIRECTION round-trips by name", "[speech][set][modulation]")
{
    // Issue #423 (ADR 0434): "sound/<track>/speech_words" and "speech_direction".
    SetState m;
    m.modulators.slots[0] = default_modulator_settings(ModType::lfo);
    m.modulators.slots[1] = default_modulator_settings(ModType::macro);
    for (const auto& [mod, p] : {std::pair{0, SoundParam::speech_words}, std::pair{1, SoundParam::speech_direction}}) {
        ModAssignment a;
        a.modulator = static_cast<std::uint8_t>(mod);
        a.target = sound_address(2, p);
        a.from = -0.5f;
        a.to = 0.5f;
        m.modulators.assignments.push_back(a);
    }
    const std::string text = SetFile::to_json(m);
    CHECK(text.find("\"sound/3/speech_words\"") != std::string::npos);
    CHECK(text.find("\"sound/3/speech_direction\"") != std::string::npos);
    const auto back = SetFile::from_json(text);
    REQUIRE(back.state.has_value());
    CHECK(back.state->modulators.assignments == m.modulators.assignments);
}

TEST_CASE("speech set: EARLY round-trips; a set saved without it has none", "[speech][set]")
{
    // Issue #416 (ADR 0433 decision 6).
    SetState s = speech_set();
    SpeechControls& c = s.tracks[0].a.speech_controls;
    c.early = 0.45;
    const std::string json = SetFile::to_json(s);
    const auto read = SetFile::from_json(json);
    REQUIRE(read.state);
    CHECK(read.state->tracks[0].a.speech_controls == c);
    CHECK(read.state->tracks[1].b.speech_controls == s.tracks[1].b.speech_controls);

    std::string old = json;
    const std::string key("\"early\"");
    int removed = 0;
    for (auto at = old.find(key); at != std::string::npos; at = old.find(key)) {
        old.replace(at, key.size(), "\"unknown\"");
        ++removed;
    }
    CHECK(removed == 2);
    const auto before = SetFile::from_json(old);
    REQUIRE(before.state);
    CHECK(before.state->tracks[0].a.speech_controls.early == 0.0);
}
