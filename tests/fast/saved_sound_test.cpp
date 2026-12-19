// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Your own sounds (issue #194, ADR 0223): the .punk3sound file. A zip with
// sound.json (the set's per-track format, "kind": "sound") and samples/,
// written atomically and read with reasons; the track's sound round-trips
// with its audio bit-exact, its chains and the modulators acting on it (only
// those, with only their assignments on it); names are sanitised for the
// file system; the read path loads one through the factory sounds' apply
// (free slots, the channel untouched) and UNDO puts the track back exactly.

#include "FactorySounds.h"
#include "SaveSound.h"
#include "SoundPicker.h"

#include "support/temp_path.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/platform/set_file.hpp>
#include <pun/ui/factory_sounds.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_core/juce_core.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace e = pun::engine;
namespace u = pun::ui;
using pun::platform::SetFile;
namespace reason = pun::platform::set_reason;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("saved-sound");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

juce::File to_juce(const fs::path& p) { return juce::File(juce::String(p.wstring().c_str())); }

std::shared_ptr<const e::Sample> stereo(std::size_t frames)
{
    std::vector<float> l(frames), r(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        l[i] = static_cast<float>(std::sin(0.031 * static_cast<double>(i))) * 0.6f;
        r[i] = static_cast<float>(std::cos(0.007 * static_cast<double>(i))) * 1.25f;
    }
    r[5] = 1.0e-30f; // a tiny value and one over full scale stay as they are
    l[9] = -7.5f;
    return e::Sample::make_stereo(48000.0, l, r);
}

std::shared_ptr<const e::Sample> mono(std::size_t frames)
{
    std::vector<float> v(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        v[i] = static_cast<float>(std::sin(0.0123 * static_cast<double>(i) * static_cast<double>(i % 5)));
    }
    return e::Sample::make_mono(48000.0, v);
}

void same_audio(const e::Sample& x, const e::Sample& y)
{
    REQUIRE(x.sample_rate() == y.sample_rate());
    REQUIRE(x.channel_count() == y.channel_count());
    REQUIRE(x.frames() == y.frames());
    for (std::uint32_t c = 0; c < x.channel_count(); ++c) {
        CHECK(std::memcmp(x.channel(c), y.channel(c), static_cast<std::size_t>(x.frames()) * sizeof(float)) == 0);
    }
}

e::ModAssignment assign(std::size_t m, e::ModAddress target, float to, bool sel = false)
{
    e::ModAssignment a;
    a.modulator = static_cast<std::uint8_t>(m);
    a.target = target;
    a.from = 0.0f;
    a.to = to;
    a.follow_selected = sel;
    return a;
}

e::ModulatorSettings lfo(float hz)
{
    auto s = e::default_modulator_settings(e::ModType::lfo);
    s.values[static_cast<std::size_t>(e::LfoSetting::rate_mode)] = 1.0f; // free
    s.values[static_cast<std::size_t>(e::LfoSetting::free_hz)] = hz;
    return s;
}

// Track 3's sound: two samples, a filter, the tape, DISTORTION and GLIDE.
u::TrackSound rich_sound()
{
    u::TrackSound s;
    auto& t = s.track;
    t.a.audio = stereo(9000);
    t.a.shaped = true;
    t.a.shape.start = 100;
    t.a.shape.end = 8000;
    t.a.loop.on = true;
    t.a.loop.start = 1000;
    t.a.loop.end = 6000;
    t.a.loop.crossfade_ms = 7.5;
    t.a.root_key = 57;
    t.b.audio = mono(3000);
    t.b.root_key = 45;
    t.filter.type = e::FilterType::low_pass;
    t.filter.cutoff_hz = 2345.5;
    t.filter.resonance = 0.4f;
    t.amp.attack_seconds = 0.012;
    t.amp.release_seconds = 1.5;
    t.tape.on = true;
    t.tape.length_seconds = 2.5;
    t.balance = 0.3f;
    e::clamp_set_track(t);
    s.channel.level_db = -7.0f; // the player's: saved, not applied
    s.channel.fx.slots[1].type = e::EffectType::distortion;
    s.channel.fx.slots[1].mix = 0.6f;
    s.channel.fx.slots[1].params[0] = 0.5f;
    s.channel.midi_fx.slots[0].type = e::MidiFxType::glide;
    e::clamp_set_channel(s.channel); // in range as it is
    return s;
}

} // namespace

TEST_CASE("saved sounds: SAVE SOUND keeps only the modulators acting on the track, with their assignments on it",
          "[ui][sounds][saved]")
{
    constexpr std::size_t track = 3;
    u::TrackSound now = rich_sound();
    auto& bank = now.modulators;
    bank.slots[0] = lfo(1.0f);  // M1: track 1's cutoff only
    bank.slots[2] = lfo(2.0f);  // M3: track 3's cutoff, track 1's level, the master, M5's rate
    bank.slots[4] = lfo(3.0f);  // M5: track 3's level
    bank.slots[6] = lfo(4.0f);  // M7: only SEL on track 3, and the master COMP
    bank.slots[9] = e::default_modulator_settings(e::ModType::env); // M10: TRACK FX on track 3
    bank.slots[9].values[static_cast<std::size_t>(e::EnvSetting::note_track)] = 7.0f;
    bank.assignments = {
        assign(0, e::sound_address(0, e::SoundParam::cutoff), 0.5f),
        assign(2, e::sound_address(track, e::SoundParam::cutoff), 0.25f),
        assign(2, e::channel_address(0, e::ChannelParam::level), 0.1f),
        assign(2, e::master_address(e::master_level_slot, 0), -0.1f),
        assign(2, e::modulator_setting_address(4, static_cast<std::size_t>(e::LfoSetting::free_hz)), 0.3f),
        assign(4, e::channel_address(track, e::ChannelParam::level), -0.2f),
        assign(6, e::channel_address(track, e::ChannelParam::pan), 0.4f, true), // SEL: not the track's
        assign(6, e::master_address(e::master_comp_slot, static_cast<std::size_t>(e::CompParam::ratio)), 0.2f),
        assign(9, e::track_fx_address(track, 1, 0), 0.6f),
        assign(2, e::modulator_setting_address(0, static_cast<std::size_t>(e::LfoSetting::free_hz)), 0.2f), // M1: not kept
    };

    const e::SetState s = u::sound_to_save(now, track);
    REQUIRE(s.tracks.size() == 1);
    REQUIRE(s.channels.size() == 1);
    CHECK(s.tracks[0] == now.track);
    CHECK(s.channels[0] == now.channel);
    // M3, M5 and M10, as M1, M2 and M3 of the sound.
    CHECK(s.modulators.slots[0] == bank.slots[2]);
    CHECK(s.modulators.slots[1] == bank.slots[4]);
    CHECK(s.modulators.slots[2].type == e::ModType::env);
    CHECK(s.modulators.slots[2].values[static_cast<std::size_t>(e::EnvSetting::note_track)] == 0.0f); // track 1
    for (std::size_t m = 3; m < e::modulator_count; ++m) {
        CHECK(s.modulators.slots[m].type == e::ModType::none);
    }
    const std::vector<e::ModAssignment> want{
        assign(0, e::sound_address(0, e::SoundParam::cutoff), 0.25f),
        assign(0, e::modulator_setting_address(1, static_cast<std::size_t>(e::LfoSetting::free_hz)), 0.3f),
        assign(1, e::channel_address(0, e::ChannelParam::level), -0.2f),
        assign(2, e::track_fx_address(0, 1, 0), 0.6f),
    };
    CHECK(s.modulators.assignments == want);

    // Nothing acting on the track: no modulators.
    u::TrackSound plain = rich_sound();
    plain.modulators = bank;
    const e::SetState none = u::sound_to_save(plain, 12);
    for (const auto& m : none.modulators.slots) {
        CHECK(m.type == e::ModType::none);
    }
    CHECK(none.modulators.assignments.empty());
}

TEST_CASE("saved sounds: a .punk3sound round-trips the sound, its chains and modulators, the audio bit-exact",
          "[ui][sounds][saved]")
{
    TempDir t;
    const fs::path path = t.dir / "BASSES" / "DEEP ONE.punk3sound"; // the folder is made
    u::TrackSound now = rich_sound();
    now.track.b.audio = now.track.a.audio; // one sample used twice: written once
    now.modulators.slots[5] = lfo(0.5f);
    now.modulators.assignments = {assign(5, e::sound_address(2, e::SoundParam::cutoff), 0.25f),
                                  assign(5, e::track_fx_address(2, 1, 0), -0.5f)};
    const e::SetState s = u::sound_to_save(now, 2);

    const auto w = SetFile::write_sound(path, s);
    REQUIRE(w.ok);
    CHECK(w.reason.empty());
    CHECK(fs::is_regular_file(path));
    CHECK_FALSE(fs::exists(fs::path(path).concat(".tmp")));

    const auto r = SetFile::read_sound(path);
    REQUIRE(r.state.has_value());
    CHECK(r.reason.empty());
    REQUIRE(r.state->tracks.size() == 1);
    REQUIRE(r.state->channels.size() == 1);
    const auto& tr = r.state->tracks[0];
    CHECK(tr == s.tracks[0]);
    CHECK(r.state->channels[0] == s.channels[0]);
    CHECK(r.state->modulators == s.modulators);
    REQUIRE(tr.a.audio != nullptr);
    same_audio(*tr.a.audio, *now.track.a.audio);
    CHECK(tr.a.audio == tr.b.audio); // shared again
    CHECK(tr.tape.on);

    // The zip: sound.json with its kind and format, the samples, no set.json.
    {
        juce::ZipFile zip(to_juce(path));
        CHECK(zip.getEntry("set.json") == nullptr);
        CHECK(zip.getEntry("samples/") != nullptr);
        CHECK(zip.getEntry("samples/0001.wav") != nullptr);
        CHECK(zip.getEntry("samples/0002.wav") == nullptr);
        const auto* json = zip.getEntry("sound.json");
        REQUIRE(json != nullptr);
        std::unique_ptr<juce::InputStream> in(zip.createStreamForEntry(*json));
        const juce::var root = juce::JSON::parse(in->readEntireStreamAsString());
        CHECK(root["kind"].toString() == "sound");
        CHECK(static_cast<int>(root["format"]) == e::sound_format);
        CHECK(root["tracks"].size() == 1);
        CHECK(root["channels"].size() == 1);
        CHECK_FALSE(root.hasProperty("clips"));
        CHECK_FALSE(root.hasProperty("scenes"));
        CHECK_FALSE(root.hasProperty("master"));
        CHECK(root["modulators"]["assignments"][0]["target"].toString() == "sound/1/cutoff");
    }
    CHECK(SetFile::sound_to_json(s).find("\"kind\": \"sound\"") != std::string::npos);

    // Saved again over it (OVERWRITE): replaced.
    e::SetState again = s;
    again.tracks[0].filter.cutoff_hz = 800.0;
    REQUIRE(SetFile::write_sound(path, again).ok);
    const auto r2 = SetFile::read_sound(path);
    REQUIRE(r2.state.has_value());
    CHECK(r2.state->tracks[0].filter.cutoff_hz == 800.0);

    // A set file is not a sound, nor a sound a set.
    REQUIRE(SetFile::write(t.dir / "a set.punk3", s).ok);
    CHECK(SetFile::read_sound(t.dir / "a set.punk3").reason == reason::no_sound_json);
    CHECK(SetFile::read(path).reason == reason::no_set_json);
}

TEST_CASE("saved sounds: a sound's 8 TRACK FX slots round-trip; one saved with 4 loads with slots 5-8 empty",
          "[ui][sounds][saved][fx]")
{
    // ADR 0245 (issue #216). An oscillator sound: no samples to carry.
    TempDir t;
    u::TrackSound now;
    now.track.a.osc.wave = e::OscWave::saw;
    now.channel.fx.slots[1].type = e::EffectType::distortion;
    now.channel.fx.slots[1].params = e::default_effect_params(e::EffectType::distortion).values;
    now.channel.fx.slots[1].mix = 0.6f;
    now.channel.fx.slots[3].type = e::EffectType::tremolo;
    now.channel.fx.slots[3].params = e::default_effect_params(e::EffectType::tremolo).values;
    now.channel.fx.slots[7].type = e::EffectType::lofi; // slot 8
    now.channel.fx.slots[7].params = e::default_effect_params(e::EffectType::lofi).values;
    now.channel.fx.slots[7].on = false;
    const e::SetState s = u::sound_to_save(now, 0);
    REQUIRE(s.channels.size() == 1);
    REQUIRE(s.channels[0].fx.slots[7].type == e::EffectType::lofi);

    const fs::path path = t.dir / "EIGHT.punk3sound";
    REQUIRE(SetFile::write_sound(path, s).ok);
    const auto r = SetFile::read_sound(path);
    REQUIRE(r.state.has_value());
    CHECK(r.state->channels[0].fx == s.channels[0].fx);

    // The same sound as written before 8 slots: 4 per chain.
    const juce::var root = juce::JSON::parse(juce::String(SetFile::sound_to_json(s)));
    juce::Array<juce::var>* slots = root["channels"][0]["fx"]["slots"].getArray();
    REQUIRE(slots != nullptr);
    REQUIRE(slots->size() == 8);
    slots->resize(4);
    const std::string old_json = juce::JSON::toString(root).toStdString();
    const fs::path old_path = t.dir / "FOUR.punk3sound";
    {
        juce::ZipFile::Builder zip;
        zip.addEntry(std::make_unique<juce::MemoryInputStream>(old_json.data(), old_json.size(), true), 0,
                     "sound.json", juce::Time::getCurrentTime());
        juce::FileOutputStream out(to_juce(old_path));
        REQUIRE(out.openedOk());
        REQUIRE(zip.writeToStream(out, nullptr));
    }
    const auto old = pun::app::read_saved_sound(old_path);
    REQUIRE(old);
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK(old.sound->fx.slots[i] == s.channels[0].fx.slots[i]);
    }
    for (std::size_t i = 4; i < e::fx_slot_count; ++i) {
        CHECK(old.sound->fx.slots[i] == e::SetFxSlot{});
    }
    // Planned onto a track whose chain had something in slot 8: the
    // sound's chain replaces it, 5-8 empty.
    u::TrackSound base;
    base.channel.fx.slots[7].type = e::EffectType::filter;
    const auto plan = u::plan_factory_sound(*old.sound, 0, base);
    CHECK(plan.sound.channel.fx.slots[7] == e::SetFxSlot{});
    CHECK(plan.sound.channel.fx.slots[1].type == e::EffectType::distortion);

    // A factory library sound with a 4-slot chain: the same.
    std::string reason;
    const auto lib = pun::app::read_factory_sounds(
        R"({"format": 1, "sounds": [{"name": "F", "family": "pads", "tracks": [{"a": {"osc": {"wave": "saw"}}}],
             "channels": [{"fx": {"slots": [null, {"type": "distortion"}, null, null]}}]}]})",
        &reason);
    REQUIRE(lib.size() == 1);
    CHECK(lib[0].fx.slots[1].type == e::EffectType::distortion);
    for (std::size_t i = 4; i < e::fx_slot_count; ++i) {
        CHECK(lib[0].fx.slots[i].type == e::EffectType::none);
    }
}

TEST_CASE("saved sounds: a file that can't be read says why", "[ui][sounds][saved]")
{
    TempDir t;
    const auto write_bytes = [](const fs::path& p, const std::string& bytes) {
        std::ofstream out(p, std::ios::binary);
        out << bytes;
    };
    const auto write_zip = [](const fs::path& p, const char* entry, const std::string& text) {
        juce::ZipFile::Builder zip;
        zip.addEntry(std::make_unique<juce::MemoryInputStream>(text.data(), text.size(), true), 0, entry,
                     juce::Time::getCurrentTime());
        juce::FileOutputStream out(to_juce(p));
        REQUIRE(out.openedOk());
        REQUIRE(zip.writeToStream(out, nullptr));
    };
    CHECK(SetFile::read_sound(t.dir / "gone.punk3sound").reason == reason::sound_not_found);
    write_bytes(t.dir / "text.punk3sound", "not a zip at all");
    CHECK(SetFile::read_sound(t.dir / "text.punk3sound").reason == reason::not_a_zip);
    write_bytes(t.dir / "cut.punk3sound", "PK\x03\x04 and then nothing");
    CHECK(SetFile::read_sound(t.dir / "cut.punk3sound").reason == reason::not_a_zip);
    write_zip(t.dir / "other.punk3sound", "readme.txt", "hello");
    CHECK(SetFile::read_sound(t.dir / "other.punk3sound").reason == reason::no_sound_json);
    write_zip(t.dir / "broken.punk3sound", "sound.json", "{ \"format\": 1, \"kind\": \"sound\", ");
    CHECK(SetFile::read_sound(t.dir / "broken.punk3sound").reason == reason::broken_json);
    write_zip(t.dir / "kindless.punk3sound", "sound.json", "{ \"format\": 1, \"tracks\": [] }");
    CHECK(SetFile::read_sound(t.dir / "kindless.punk3sound").reason == reason::not_a_sound);
    write_zip(t.dir / "set kind.punk3sound", "sound.json", "{ \"format\": 1, \"kind\": \"set\" }");
    CHECK(SetFile::read_sound(t.dir / "set kind.punk3sound").reason == reason::not_a_sound);
    write_zip(t.dir / "newer.punk3sound", "sound.json", "{ \"format\": 999, \"kind\": \"sound\" }");
    CHECK(SetFile::read_sound(t.dir / "newer.punk3sound").reason == reason::newer_version);
    write_zip(t.dir / "missing.punk3sound", "sound.json",
              "{ \"format\": 1, \"kind\": \"sound\", \"samples\": [ { \"name\": \"0001.wav\", \"sample_rate\": "
              "48000, \"channels\": 1, \"frames\": 10 } ], \"tracks\": [ { \"a\": { \"audio\": \"0001.wav\" } } ] }");
    CHECK(SetFile::read_sound(t.dir / "missing.punk3sound").reason == reason::missing_sample);

    // Read through the app's path: a sound.json without a sound in it.
    write_zip(t.dir / "empty.punk3sound", "sound.json", "{ \"format\": 1, \"kind\": \"sound\", \"tracks\": [ {} ] }");
    const auto empty = pun::app::read_saved_sound(t.dir / "empty.punk3sound");
    CHECK_FALSE(empty);
    CHECK(empty.reason == pun::app::empty_sound_reason);
    CHECK(pun::app::read_saved_sound(t.dir / "newer.punk3sound").reason == reason::newer_version);

    // A failed write leaves the old file as it was: a folder in the file's place.
    fs::create_directories(t.dir / "taken.punk3sound");
    const auto w = SetFile::write_sound(t.dir / "taken.punk3sound", u::sound_to_save(rich_sound(), 0));
    CHECK_FALSE(w.ok);
    CHECK_FALSE(w.reason.empty());
    CHECK(fs::is_directory(t.dir / "taken.punk3sound"));
    CHECK_FALSE(fs::exists(t.dir / "taken.punk3sound.tmp"));
}

TEST_CASE("saved sounds: a pack's sound reads as a sound to load, with the pack's name for it",
          "[ui][sounds][saved][pack]")
{
    // Issue #244: the read #245's INSTRUMENTS tab loads from.
    TempDir t;
    const fs::path sound = t.dir / "source.punk3sound";
    REQUIRE(SetFile::write_sound(sound, u::sound_to_save(rich_sound(), 0)));
    pun::platform::PackInfo info;
    info.name = "INSTRUMENTS";
    info.version = "1";
    info.sounds = {{"GRAND PIANO", "piano", "grand-piano.punk3sound"}};
    const fs::path pack = t.dir / "i.punk3pack";
    REQUIRE(pun::platform::PackFile::write(pack, info, {sound}));

    const auto r = pun::app::read_pack_sound(pack, info.sounds[0]);
    INFO(r.reason);
    REQUIRE(r);
    const auto saved = pun::app::read_saved_sound(sound);
    REQUIRE(saved);
    CHECK(r.sound->name == "GRAND PIANO");
    same_audio(*r.sound->track.a.audio, *saved.sound->track.a.audio);
    CHECK(r.sound->track.amp.release_seconds == saved.sound->track.amp.release_seconds);
    CHECK(r.sound->fx == saved.sound->fx);

    pun::platform::PackSound gone{"GONE", "piano", "gone.punk3sound"};
    CHECK(pun::app::read_pack_sound(pack, gone).reason == pun::platform::pack_reason::missing_sound);
}

TEST_CASE("saved sounds: names and categories are sanitised for the file system", "[ui][sounds][saved]")
{
    CHECK(u::sanitize_sound_name("Deep Bass 2") == "DEEP BASS 2");
    CHECK(u::sanitize_sound_name("a/b\\c:d*e?f\"g<h>i|j") == "ABCDEFGHIJ");
    CHECK(u::sanitize_sound_name("  .hidden.  ") == "HIDDEN");
    CHECK(u::sanitize_sound_name("END...") == "END");
    CHECK(u::sanitize_sound_name("V1.2 #PAD_X-Y") == "V1.2 #PAD_X-Y");
    CHECK(u::sanitize_sound_name("").empty());
    CHECK(u::sanitize_sound_name("///").empty());
    CHECK(u::sanitize_sound_name("..").empty());
    CHECK(u::sanitize_sound_name("ABCDEFGHIJKLMNOPQRSTUVWXYZ") == "ABCDEFGHIJKLMNOP"); // 16
    CHECK(u::sanitize_sound_name("ABCDEFGHIJKLMNO PQR") == "ABCDEFGHIJKLMNO"); // no trailing space once cut
    CHECK(u::sanitize_sound_name("con") == "CON_");
    CHECK(u::sanitize_sound_name("NUL") == "NUL_");
    CHECK(u::sanitize_sound_name("COM3") == "COM3_");
    CHECK(u::sanitize_sound_name("LPT9.X") == "LPT9_.X");
    CHECK(u::sanitize_sound_name("COM0") == "COM0");
    CHECK(u::sanitize_sound_name("CONSOLE") == "CONSOLE");
    CHECK(u::sanitize_sound_name("AUXAUXAUXAUXAUXA") == "AUXAUXAUXAUXAUXA");

    const fs::path folder = fs::path("C:/x/sounds");
    CHECK(u::saved_sound_path(folder, "pads", "glass/air") == folder / "PADS" / "GLASSAIR.punk3sound");
    CHECK(u::saved_sound_path(folder, "", "A").empty());
    CHECK(u::saved_sound_path(folder, "PADS", "...").empty());

    // The categories: the folder's subfolders, by name; files are not.
    TempDir t;
    CHECK(u::sound_categories(t.dir / "nothing here").empty());
    fs::create_directories(t.dir / "PADS");
    fs::create_directories(t.dir / "BASSES");
    std::ofstream(t.dir / "LOOSE.punk3sound") << "x";
    CHECK(u::sound_categories(t.dir) == std::vector<std::string>{"BASSES", "PADS"});
}

TEST_CASE("saved sounds: SAVE SOUND is learnable as shape_save_sound, SHAPE SAVE SOUND in the mapping table",
          "[ui][sounds][saved]")
{
    CHECK(u::shape_action_name(u::ShapeCtl::save_sound) == "shape_save_sound");
    const auto action = u::parse_shape_action("shape_save_sound");
    REQUIRE(action.has_value());
    CHECK(action->ctl == u::ShapeCtl::save_sound);
    CHECK_FALSE(u::is_shape_value_action("shape_save_sound")); // a press
    CHECK(u::app_action_words("shape_save_sound").text == "SHAPE SAVE SOUND");
    // Without a sound there is nothing to save.
    const auto none = u::shape_ctl_states(e::SamplerZone{}, {}, {});
    CHECK(none[static_cast<std::size_t>(u::ShapeCtl::save_sound)].reason == "NO SOUND");
    CHECK(none[static_cast<std::size_t>(u::ShapeCtl::save_sound)].text == "SOUND");
}

TEST_CASE("saved sounds: one loads through the picker as a factory sound, UNDO puts the track back exactly",
          "[ui][sounds][saved]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    TempDir t;
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);

    // Track 1 with the rich sound and an LFO on its cutoff, saved.
    u::TrackSound source = rich_sound();
    source.modulators = model.track_sound(0).modulators;
    source.modulators.slots[0] = lfo(0.25f);
    source.modulators.assignments = {assign(0, e::sound_address(0, e::SoundParam::cutoff), 0.3f)};
    REQUIRE(model.apply_track_sound(0, source));
    (void)model.update(16.0);
    const auto saved = model.track_sound(0);
    REQUIRE(saved.track.a.audio != nullptr);
    const fs::path path = t.dir / "MY SOUNDS" / "DEEP ONE.punk3sound";
    REQUIRE(pun::app::write_saved_sound(model, 0, path).ok);

    const auto read = pun::app::read_saved_sound(path);
    REQUIRE(read);
    CHECK(read.sound->name == "DEEP ONE");
    CHECK(read.sound->own);
    CHECK(read.sound->track == saved.track);
    REQUIRE(read.sound->modulators.size() == 1);
    REQUIRE(read.sound->assignments.size() == 1);

    // Track 2 has its own channel and M1 is taken: the sound goes on with its
    // LFO in the next free slot, the channel's level stays.
    REQUIRE(model.set_track_level(1, -9.0f));
    (void)model.update(32.0);
    const auto before = model.track_sound(1);
    CHECK(before.channel.level_db == -9.0f);

    pun::app::SoundPickerPanel picker(model);
    std::string name;
    picker.on_rename = [&](std::size_t track, const std::string& n) {
        CHECK(track == 1);
        name = n;
    };
    CHECK_FALSE(picker.load_saved(*read.sound)); // not open
    picker.open(1, "TRACK 02");
    REQUIRE(picker.load_saved(*read.sound));
    (void)model.update(48.0);
    const auto loaded = model.track_sound(1);
    REQUIRE(loaded.track.a.audio != nullptr);
    same_audio(*loaded.track.a.audio, *saved.track.a.audio);
    CHECK(loaded.track.filter == saved.track.filter);
    CHECK(loaded.track.tape.on); // a sound of your own keeps its tape
    CHECK(loaded.channel.fx == saved.channel.fx);
    CHECK(loaded.channel.midi_fx == saved.channel.midi_fx);
    CHECK(loaded.channel.level_db == -9.0f);
    CHECK(loaded.modulators.slots[0] == source.modulators.slots[0]); // M1 as it was (track 1's)
    auto lfo_on_2 = source.modulators.slots[0];
    lfo_on_2.values[static_cast<std::size_t>(e::LfoSetting::note_track)] = 1.0f; // listens to track 2
    CHECK(loaded.modulators.slots[1] == lfo_on_2); // the sound's LFO in M2
    CHECK(std::find(loaded.modulators.assignments.begin(), loaded.modulators.assignments.end(),
                    assign(1, e::sound_address(1, e::SoundParam::cutoff), 0.3f)) !=
          loaded.modulators.assignments.end());
    CHECK(name == "DEEP ONE");
    CHECK(picker.line() == "DEEP ONE LOADED");
    CHECK(picker.picker().loaded());
    CHECK_FALSE(picker.picker().chosen().has_value());

    // Loaded twice: its LFO reuses the slot it took.
    REQUIRE(picker.load_saved(*read.sound));
    (void)model.update(64.0);
    CHECK(model.track_sound(1).modulators == loaded.modulators);

    // Issue #456: the set's UNDO (the picker has none of its own); the same
    // sound loaded again changed nothing, so one step: exactly as before
    // (the instrument, both chains, the bank; the level stays).
    CHECK(model.history().undo_label() == "SOUND DEEP ONE 02");
    REQUIRE(model.history().undo() == pun::ui::SetHistory::Outcome::done);
    (void)model.update(80.0);
    CHECK(model.track_sound(1) == before);
    picker.done();
    CHECK_FALSE(picker.is_open());
}
