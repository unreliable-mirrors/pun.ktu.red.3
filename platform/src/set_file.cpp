// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/set_file.hpp>

#include "sound_zip.hpp"

#include <pun/platform/sound_file.hpp>

#include <pun/engine/chain.hpp>
#include <pun/engine/chop_effect.hpp>
#include <pun/engine/comp_effect.hpp>
#include <pun/engine/delay_effect.hpp>
#include <pun/engine/effect.hpp>
#include <pun/engine/reverb_network.hpp>
#include <pun/engine/track_channel.hpp>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace pun::platform {

namespace fs = std::filesystem;

namespace {

constexpr const char* set_json_name = "set.json";
constexpr const char* sound_json_name = "sound.json"; // a saved sound's (issue #194)
constexpr const char* samples_folder = "samples/";
constexpr int json_compression = 6; // set.json is deflated; the WAVs are stored (0)
// ADR 0195: a set without an amp Release is from before 200 ms became the
// default; it opens with the old 30 ms, so it sounds as it did.
constexpr double release_before_0195 = 0.030;

juce::File to_juce(const fs::path& path) { return juce::File(juce::String(path.wstring().c_str())); }

SetReadResult failed_read(std::string_view reason)
{
    SetReadResult r;
    r.reason = std::string(reason);
    return r;
}

SetWriteResult failed_write(std::string_view reason)
{
    SetWriteResult r;
    r.reason = std::string(reason);
    return r;
}

bool is_number(const juce::var& v) { return v.isInt() || v.isInt64() || v.isDouble(); }

// A field of `object`, or `fallback` when missing or not a number.
double number_or(const juce::var& object, const char* name, double fallback)
{
    const juce::var& v = object[name];
    if (!is_number(v)) {
        return fallback;
    }
    const double d = static_cast<double>(v);
    return std::isnan(d) ? fallback : d;
}

// A whole number field, pulled into [0, 1e6] before the domain clamps it.
std::uint32_t count_or(const juce::var& object, const char* name, std::uint32_t fallback)
{
    const double d = number_or(object, name, static_cast<double>(fallback));
    return static_cast<std::uint32_t>(std::clamp(std::round(d), 0.0, 1.0e6));
}

// A section: the object under `name`, or a void var (every field defaults).
juce::var section(const juce::var& root, const char* name)
{
    const juce::var& v = root[name];
    return v.isObject() ? v : juce::var();
}

// Launch quantize by name, as the clip library writes it (clip_library.cpp).
const char* quantize_name(engine::LaunchQuantize q)
{
    switch (q) {
    case engine::LaunchQuantize::project: return "project";
    case engine::LaunchQuantize::bar: return "bar";
    case engine::LaunchQuantize::beat: return "beat";
    case engine::LaunchQuantize::immediate: return "now";
    }
    return "project";
}

engine::LaunchQuantize quantize_or(const juce::var& object, const char* name, engine::LaunchQuantize fallback)
{
    const juce::var& v = object[name];
    if (v.isString()) {
        for (const auto q : {engine::LaunchQuantize::project, engine::LaunchQuantize::bar, engine::LaunchQuantize::beat,
                             engine::LaunchQuantize::immediate}) {
            if (v.toString() == quantize_name(q)) {
                return q;
            }
        }
    }
    return fallback;
}

// ---- transport -------------------------------------------------------------

juce::var transport_to_json(const engine::SetTransport& t)
{
    auto* o = new juce::DynamicObject();
    o->setProperty("tempo_bpm", t.tempo_bpm);
    o->setProperty("beats_per_bar", static_cast<int>(t.beats_per_bar));
    o->setProperty("beat_unit", static_cast<int>(t.beat_unit));
    o->setProperty("launch_quantize", quantize_name(t.launch_quantize));
    o->setProperty("add_last_bars", static_cast<int>(t.add_last_bars)); // issue #372
    return juce::var(o);
}

void transport_from_json(const juce::var& o, engine::SetTransport& t)
{
    if (!o.isObject()) {
        return;
    }
    t.tempo_bpm = number_or(o, "tempo_bpm", t.tempo_bpm);
    t.beats_per_bar = count_or(o, "beats_per_bar", t.beats_per_bar);
    t.beat_unit = count_or(o, "beat_unit", t.beat_unit);
    t.launch_quantize = quantize_or(o, "launch_quantize", t.launch_quantize);
    t.add_last_bars = count_or(o, "add_last_bars", t.add_last_bars); // issue #372; absent (older sets): 2
}

// ---- samples (issue #136) ------------------------------------------------------

// Each distinct sample of the state (by pointer), in the order the tracks
// use them (track 1's A, its B, track 2's A, ...), with its name.
struct NamedSample {
    std::shared_ptr<const engine::Sample> sample;
    juce::String name; // under samples/, e.g. "0001.wav"
};

std::vector<NamedSample> name_samples(const engine::SetState& state)
{
    std::vector<NamedSample> out;
    const auto add = [&out](const std::shared_ptr<const engine::Sample>& sample) {
        if (sample == nullptr ||
            std::any_of(out.begin(), out.end(), [&](const NamedSample& n) { return n.sample == sample; })) {
            return;
        }
        out.push_back({sample, juce::String(static_cast<int>(out.size()) + 1).paddedLeft('0', 4) + ".wav"});
    };
    for (const auto& track : state.tracks) {
        for (const engine::SetSound* sound : {&track.a, &track.b}) {
            add(sound->audio);
            for (const engine::KeymapZone& zone : sound->keymap) { // issue #196: a keymap's zones, in order
                add(zone.sample);
            }
            for (const engine::SpeechRender& r : sound->speech_renders) { // issue #350: SPEECH's renders, by text
                if (r.speech != nullptr) {
                    add(r.speech->audio());
                }
            }
        }
    }
    return out;
}

juce::String name_of(const std::vector<NamedSample>& names, const std::shared_ptr<const engine::Sample>& sample)
{
    for (const auto& n : names) {
        if (n.sample == sample) {
            return n.name;
        }
    }
    return {};
}

constexpr int wav_chunk_frames = 1 << 16;

juce::var samples_to_json(const std::vector<NamedSample>& names)
{
    juce::Array<juce::var> list;
    for (const auto& n : names) {
        auto* o = new juce::DynamicObject();
        o->setProperty("name", n.name);
        o->setProperty("sample_rate", n.sample->sample_rate());
        o->setProperty("channels", static_cast<int>(n.sample->channel_count()));
        o->setProperty("frames", static_cast<juce::int64>(n.sample->frames()));
        list.add(juce::var(o));
    }
    return list;
}

// A sound's sample, by name, waiting to be read from the zip.
struct SampleRef {
    std::size_t track = 0;
    bool b = false;
    juce::String name;
    int zone = -1; // issue #196: a keymap zone's sample (-1: the sound's audio)
    // Issue #350: a SPEECH render's, with the rest of it.
    bool speech = false;
    std::string text = {};
    std::vector<engine::SpeechSyllable> syllables = {};
};

// What set.json says of a sample (its "samples" entry), if anything.
struct SampleInfo {
    double sample_rate = 0.0;
    std::int64_t channels = 0;
    std::int64_t frames = -1;
};

// What set.json says of each sample, by name (the last entry of a name
// wins). Made once: a giant "samples" list isn't walked once per sound
// (issue #200).
std::map<juce::String, SampleInfo> sample_infos(const juce::var& samples)
{
    std::map<juce::String, SampleInfo> out;
    if (const auto* list = samples.getArray()) {
        for (const auto& s : *list) {
            if (!s.isObject() || !s["name"].isString()) {
                continue;
            }
            // Pulled into range first: a huge or negative number can't be
            // cast as it is (issue #200, the fuzz test).
            SampleInfo info;
            info.sample_rate = number_or(s, "sample_rate", 0.0);
            info.channels = static_cast<std::int64_t>(std::clamp(number_or(s, "channels", 0.0), -1.0, 1.0e6));
            info.frames = static_cast<std::int64_t>(std::clamp(number_or(s, "frames", -1.0), -1.0, 9.0e15));
            out[s["name"].toString()] = info;
        }
    }
    return out;
}

// Decodes one sample from the zip; nullptr if it isn't there (`missing`) or
// can't be decoded.
std::shared_ptr<const engine::Sample> decode_sample(juce::ZipFile& zip, const juce::String& name,
                                                    const SampleInfo& info, bool& missing)
{
    missing = false;
    const auto* entry = zip.getEntry(samples_folder + name);
    if (name.isEmpty() || entry == nullptr) {
        missing = true;
        return nullptr;
    }
    // Issue #200: decoded straight from the zip (no copy of the WAV's bytes
    // in memory first). The reader owns the stream (and deletes it if the
    // file can't be opened).
    // Issue #244 (ADR 0285): a sample named .ogg is Ogg Vorbis (an
    // instruments pack's), decoded here; any other name is a WAV.
    const bool ogg = name.endsWithIgnoreCase(".ogg");
    std::unique_ptr<juce::AudioFormat> format;
    if (ogg) {
        format = std::make_unique<juce::OggVorbisAudioFormat>();
    } else {
        format = std::make_unique<juce::WavAudioFormat>();
    }
    std::unique_ptr<juce::AudioFormatReader> reader(format->createReaderFor(zip.createStreamForEntry(*entry), true));
    if (reader == nullptr) {
        return nullptr;
    }
    const auto channels = reader->numChannels;
    const auto frames = static_cast<std::int64_t>(reader->lengthInSamples);
    if (channels < 1 || channels > engine::Sample::max_channels || frames < 1 || !(reader->sampleRate > 0.0) ||
        reader->bitsPerSample < 8) {
        return nullptr;
    }
    if (ogg) {
        // Compressed: no size to check its length against. At most an
        // import's longest (sound_file.hpp), so a damaged length can't ask
        // for gigabytes.
        if (static_cast<double>(frames) / reader->sampleRate > max_file_minutes * 60.0) {
            return nullptr;
        }
    } else {
        // A header claiming more audio than the entry holds (a damaged or
        // hand-made file) is refused before anything that size is allocated.
        const auto frame_bytes = static_cast<std::int64_t>(channels) * (reader->bitsPerSample / 8);
        if (frames > static_cast<std::int64_t>(entry->uncompressedSize) / frame_bytes) {
            return nullptr;
        }
    }
    if ((info.channels != 0 && info.channels != static_cast<std::int64_t>(channels)) ||
        (info.frames >= 0 && info.frames != frames)) {
        return nullptr; // not the sample set.json describes
    }
    std::vector<float> data[2];
    for (unsigned c = 0; c < channels; ++c) {
        data[c].resize(static_cast<std::size_t>(frames));
    }
    for (std::int64_t at = 0; at < frames; at += wav_chunk_frames) {
        const int n = static_cast<int>(std::min<std::int64_t>(wav_chunk_frames, frames - at));
        float* dest[2] = {data[0].data() + at, channels == 2 ? data[1].data() + at : nullptr};
        if (!reader->read(dest, static_cast<int>(channels), at, n)) {
            return nullptr;
        }
    }
    if (ogg) {
        for (unsigned c = 0; c < channels; ++c) {
            for (float& v : data[c]) {
                if (!std::isfinite(v)) {
                    v = 0.0f; // never into the voices
                }
            }
        }
    }
    // The rate set.json gives, exactly (a WAV holds a whole number).
    const double rate = std::isfinite(info.sample_rate) && info.sample_rate > 0.0 ? info.sample_rate
                                                                                  : reader->sampleRate;
    return channels == 2 ? engine::Sample::make_stereo(rate, data[0], data[1]) : engine::Sample::make_mono(rate, data[0]);
}

// Reads the samples set.json names into `state`; empty on success, else the
// reason. A sample named by several sounds is decoded once and shared.
std::string read_samples(juce::ZipFile& zip, const juce::var& samples, const std::vector<SampleRef>& refs,
                         engine::SetState& state)
{
    std::vector<NamedSample> decoded;
    const auto infos = refs.empty() ? std::map<juce::String, SampleInfo>{} : sample_infos(samples);
    for (const auto& ref : refs) {
        std::shared_ptr<const engine::Sample> sample;
        for (const auto& d : decoded) {
            if (d.name == ref.name) {
                sample = d.sample;
            }
        }
        if (sample == nullptr) {
            bool missing = false;
            try {
                const auto info = infos.find(ref.name);
                sample = decode_sample(zip, ref.name, info == infos.end() ? SampleInfo{} : info->second, missing);
            } catch (...) { // too big to hold (a damaged header), or the Sample refused it
                sample = nullptr;
            }
            if (sample == nullptr) {
                return std::string(missing ? set_reason::missing_sample : set_reason::bad_sample);
            }
            decoded.push_back({sample, ref.name});
        }
        if (ref.track < state.tracks.size()) {
            engine::SetSound& sound = ref.b ? state.tracks[ref.track].b : state.tracks[ref.track].a;
            if (ref.speech) {
                sound.speech_renders.push_back({ref.text, engine::SpeechAudio::make(sample, ref.syllables)});
            } else if (ref.zone < 0) {
                sound.audio = sample;
            } else if (static_cast<std::size_t>(ref.zone) < sound.keymap.size()) {
                sound.keymap[static_cast<std::size_t>(ref.zone)].sample = sample;
            }
        }
    }
    return {};
}

// ---- tracks (issue #136) ---------------------------------------------------------

template <typename E, std::size_t N>
const char* enum_name(E value, const std::array<const char*, N>& names)
{
    const auto i = static_cast<std::size_t>(value);
    return i < N ? names[i] : names[0];
}

template <typename E, std::size_t N>
E enum_or(const juce::var& object, const char* name, const std::array<const char*, N>& names, E fallback)
{
    const juce::var& v = object[name];
    if (!v.isString()) {
        return fallback;
    }
    const juce::String s = v.toString();
    for (std::size_t i = 0; i < N; ++i) {
        if (s == names[i]) {
            return static_cast<E>(i);
        }
    }
    return fallback;
}

bool bool_or(const juce::var& object, const char* name, bool fallback)
{
    const juce::var& v = object[name];
    return v.isBool() ? static_cast<bool>(v) : fallback;
}

std::int64_t int_or(const juce::var& object, const char* name, std::int64_t fallback)
{
    const juce::var& v = object[name];
    if (v.isInt() || v.isInt64()) {
        return static_cast<juce::int64>(v);
    }
    if (v.isDouble()) {
        const double d = static_cast<double>(v);
        return std::isfinite(d) ? static_cast<std::int64_t>(std::clamp(std::round(d), -9.0e15, 9.0e15)) : fallback;
    }
    return fallback;
}

// Indexed by the enums' values.
constexpr std::array<const char*, 3> time_modes{"speed", "bars", "seconds"};
constexpr std::array<const char*, 4> filter_types{"off", "low_pass", "high_pass", "band_pass"};
constexpr std::array<const char*, 2> resamplers{"linear", "sinc"};
constexpr std::array<const char*, 3> directions{"forward", "reverse", "ping_pong"};
constexpr std::array<const char*, 2> tape_modes{"restart", "resume"};
constexpr std::array<const char*, 2> play_modes{"keys", "slices"}; // issue #183
constexpr std::array<const char*, 4> sound_channels{"stereo", "left", "right", "mono"}; // issue #294
// Issue #168: "none" is never written (a sample sound has no "osc").
constexpr std::array<const char*, engine::osc_wave_count> osc_waves{"none", "sine", "triangle", "saw", "square", "noise"};
static_assert(static_cast<int>(engine::OscWave::noise) == 5);
static_assert(static_cast<int>(engine::TimeMode::seconds) == 2 && static_cast<int>(engine::FilterType::band_pass) == 3 &&
              static_cast<int>(engine::ResamplerKind::sinc) == 1 &&
              static_cast<int>(engine::PlayDirection::ping_pong) == 2 &&
              static_cast<int>(engine::TapeMode::resume) == 1);

juce::DynamicObject* object() { return new juce::DynamicObject(); }

// ---- SPEECH (issue #350, ADR 0374) -------------------------------------------

constexpr std::array<const char*, 3> speech_words{"syllables", "phrase", "phrase_loop"}; // issue #409
static_assert(static_cast<int>(engine::SpeechWords::phrase) == 1 && static_cast<int>(engine::SpeechWords::phrase_loop) == 2);
constexpr std::array<const char*, 3> speech_modes{"tune", "robot", "world"}; // issues #351, #420
static_assert(static_cast<int>(engine::SpeechMode::robot) == 1 && static_cast<int>(engine::SpeechMode::world) == 2);

juce::var speech_to_json(const engine::SetSound& s, const std::vector<NamedSample>& names)
{
    auto* o = object();
    const juce::var keep(o);
    o->setProperty("words", enum_name(s.speech.words, speech_words));
    o->setProperty("mode", enum_name(s.speech.mode, speech_modes)); // issue #351
    o->setProperty("correct_ms", s.speech_controls.correct_ms);
    o->setProperty("bands", s.speech_controls.bands); // issue #352
    o->setProperty("shift", s.speech_controls.shift);
    o->setProperty("blend", s.speech_controls.blend);
    o->setProperty("vibrato", s.speech_controls.vibrato); // issue #413
    o->setProperty("vib_rate", s.speech_controls.vib_rate);
    o->setProperty("vib_delay_ms", s.speech_controls.vib_delay_ms);
    o->setProperty("drift", s.speech_controls.drift);
    o->setProperty("scoop_ms", s.speech_controls.scoop_ms);
    o->setProperty("bright", s.speech_controls.bright); // issue #417
    o->setProperty("breath", s.speech_controls.breath);
    o->setProperty("early", s.speech_controls.early); // issue #416
    o->setProperty("oct", s.osc.oct);
    o->setProperty("cents", s.osc.cents);
    o->setProperty("voice", juce::String::fromUTF8(s.speech.voice.c_str()));
    o->setProperty("language", juce::String::fromUTF8(s.speech.language.c_str()));
    o->setProperty("words_per_minute", s.speech.words_per_minute);
    o->setProperty("text", juce::String::fromUTF8(s.speech.text.c_str()));
    juce::Array<juce::var> renders;
    for (const engine::SpeechRender& r : s.speech_renders) {
        if (r.speech == nullptr) {
            continue;
        }
        auto* render = object();
        render->setProperty("text", juce::String::fromUTF8(r.text.c_str()));
        render->setProperty("audio", name_of(names, r.speech->audio()));
        juce::Array<juce::var> marks;
        juce::Array<juce::var> spelling;
        for (const engine::SpeechSyllable& y : r.speech->syllables()) {
            juce::Array<juce::var> mark;
            mark.add(static_cast<juce::int64>(y.word));
            for (const std::int64_t at : {y.start, y.end, y.vowel_start, y.vowel_end}) {
                mark.add(static_cast<juce::int64>(at));
            }
            marks.add(mark);
            spelling.add(juce::String::fromUTF8(y.text.c_str()));
        }
        render->setProperty("syllables", marks);
        render->setProperty("spelling", spelling);
        renders.add(juce::var(render));
    }
    o->setProperty("renders", renders);
    return keep;
}

void speech_from_json(const juce::var& o, engine::SetSound& sound)
{
    engine::SpeechSettings& s = sound.speech;
    s.on = true;
    s.words = enum_or(o, "words", speech_words, s.words);
    // An unknown MODE (a newer version's) reads TUNE (issue #420).
    s.mode = enum_or(o, "mode", speech_modes, engine::SpeechMode::tune); // issue #351
    // Issue #405 (ADR 0433): a set saved before CORRECT was stored had it at
    // 0 ms, at once; it keeps that (a new sound starts at 40).
    sound.speech_controls.correct_ms = number_or(o, "correct_ms", 0.0);
    sound.speech_controls.bands =
        static_cast<int>(std::clamp<std::int64_t>(int_or(o, "bands", sound.speech_controls.bands), 0, 1000)); // issue #352
    sound.speech_controls.shift = number_or(o, "shift", sound.speech_controls.shift);
    sound.speech_controls.blend = number_or(o, "blend", sound.speech_controls.blend);
    // Issue #413: the pitch movement; a set saved before it had none (0),
    // whatever a new sound's defaults become.
    sound.speech_controls.vibrato = number_or(o, "vibrato", 0.0);
    sound.speech_controls.vib_rate = number_or(o, "vib_rate", engine::SpeechControls::default_vib_rate);
    sound.speech_controls.vib_delay_ms = number_or(o, "vib_delay_ms", engine::SpeechControls::default_vib_delay_ms);
    sound.speech_controls.drift = number_or(o, "drift", 0.0);
    sound.speech_controls.scoop_ms = number_or(o, "scoop_ms", 0.0);
    sound.speech_controls.bright = number_or(o, "bright", 0.0); // issue #417: a set saved before: none
    sound.speech_controls.breath = number_or(o, "breath", 0.0);
    sound.speech_controls.early = number_or(o, "early", 0.0); // issue #416: a set saved before: none
    sound.osc.oct = static_cast<int>(std::clamp<std::int64_t>(int_or(o, "oct", sound.osc.oct), -100, 100));
    sound.osc.cents = number_or(o, "cents", sound.osc.cents);
    const auto string = [&o](const char* name, std::string& out) {
        if (o[name].isString()) {
            out = o[name].toString().toStdString();
        }
    };
    s.voice = "classic"; // the plain voice, where a file has none
    string("voice", s.voice);
    string("language", s.language);
    s.words_per_minute =
        static_cast<int>(std::clamp<std::int64_t>(int_or(o, "words_per_minute", s.words_per_minute), 0, 100000));
    string("text", s.text);
}

// A sound's renders, to be read from the zip: each needs its audio.
void speech_refs(const juce::var& speech, std::size_t track, bool b, std::vector<SampleRef>& refs)
{
    const auto* renders = speech.isObject() ? speech["renders"].getArray() : nullptr;
    if (renders == nullptr) {
        return;
    }
    for (const juce::var& r : *renders) {
        if (!r.isObject() || !r["audio"].isString() || !r["text"].isString()) {
            continue;
        }
        SampleRef ref;
        ref.track = track;
        ref.b = b;
        ref.name = r["audio"].toString();
        ref.speech = true;
        ref.text = r["text"].toString().toStdString();
        const auto* spelling = r["spelling"].getArray();
        if (const auto* marks = r["syllables"].getArray()) {
            for (int i = 0; i < marks->size(); ++i) {
                const auto* m = (*marks)[i].getArray();
                if (m == nullptr || m->size() < 5 || !std::all_of(m->begin(), m->end(), is_number)) {
                    continue;
                }
                const auto whole = [m](int k) {
                    const double d = static_cast<double>((*m)[k]);
                    return std::isfinite(d) ? static_cast<std::int64_t>(std::clamp(d, 0.0, 9.0e15)) : std::int64_t{0};
                };
                engine::SpeechSyllable y;
                y.word = static_cast<std::uint32_t>(std::min<std::int64_t>(whole(0), 0x7fffffff));
                y.start = whole(1);
                y.end = whole(2);
                y.vowel_start = whole(3);
                y.vowel_end = whole(4);
                if (spelling != nullptr && i < spelling->size()) {
                    y.text = (*spelling)[i].toString().toStdString();
                }
                ref.syllables.push_back(std::move(y));
            }
        }
        refs.push_back(std::move(ref));
    }
}

juce::var sound_to_json(const engine::SetSound& s, const std::vector<NamedSample>& names)
{
    auto* o = object();
    const juce::var keep(o);
    if (s.osc.on()) { // issue #168: an oscillator holds only its settings
        auto* osc = object();
        osc->setProperty("wave", enum_name(s.osc.wave, osc_waves));
        osc->setProperty("oct", s.osc.oct);
        osc->setProperty("cents", s.osc.cents);
        osc->setProperty("free", s.osc.free);
        o->setProperty("osc", juce::var(osc));
        return keep;
    }
    if (s.speech.on) { // issue #350: SPEECH holds only its settings and renders
        o->setProperty("speech", speech_to_json(s, names));
        return keep;
    }
    if (!s.keymap.empty()) { // issue #196: a keymap holds only its zones
        juce::Array<juce::var> zones;
        for (const engine::KeymapZone& z : s.keymap) {
            auto* zone = object();
            if (z.sample != nullptr) {
                zone->setProperty("audio", name_of(names, z.sample));
            }
            juce::Array<juce::var> keys;
            keys.add(static_cast<int>(z.key_lo));
            keys.add(static_cast<int>(z.key_hi));
            zone->setProperty("keys", keys);
            juce::Array<juce::var> vels;
            vels.add(static_cast<int>(z.vel_lo));
            vels.add(static_cast<int>(z.vel_hi));
            zone->setProperty("vels", vels);
            zone->setProperty("root", static_cast<int>(z.root_key));
            zone->setProperty("fine_tune_cents", z.fine_tune_cents);
            zone->setProperty("start", static_cast<juce::int64>(z.start));
            zone->setProperty("end", static_cast<juce::int64>(z.end));
            auto* loop = object();
            loop->setProperty("on", z.loop.on);
            loop->setProperty("start", static_cast<juce::int64>(z.loop.start));
            loop->setProperty("end", static_cast<juce::int64>(z.loop.end));
            loop->setProperty("crossfade_ms", z.loop.crossfade_ms);
            zone->setProperty("loop", juce::var(loop));
            zone->setProperty("gain_db", z.gain_db);
            zone->setProperty("pan", z.pan);
            zone->setProperty("group", static_cast<juce::int64>(z.group));
            if (z.varispeed) { // issue #261 (ADR 0307): absent = off, so older files read the same
                zone->setProperty("varispeed", true);
            }
            zones.add(juce::var(zone));
        }
        o->setProperty("keymap", zones);
        return keep;
    }
    if (s.audio != nullptr) {
        o->setProperty("audio", name_of(names, s.audio));
    }
    o->setProperty("shaped", s.shaped);
    auto* shape = object();
    shape->setProperty("start", static_cast<juce::int64>(s.shape.start));
    shape->setProperty("end", static_cast<juce::int64>(s.shape.end));
    shape->setProperty("mode", enum_name(s.shape.mode, time_modes));
    shape->setProperty("speed", s.shape.speed);
    shape->setProperty("bars", s.shape.bars);
    shape->setProperty("seconds", s.shape.seconds);
    shape->setProperty("tempo_bpm", s.shape.tempo_bpm);
    shape->setProperty("beats_per_bar", static_cast<int>(s.shape.beats_per_bar));
    shape->setProperty("keep_pitch", s.shape.keep_pitch); // issue #188
    if (s.shape.channels != engine::SoundChannels::stereo) { // issue #294 (ADR 0337): absent = STEREO, as older files
        shape->setProperty("channels", enum_name(s.shape.channels, sound_channels));
    }
    if (!s.shape.warp.empty()) { // issue #190: [source frame, beat] pairs; none: not written
        juce::Array<juce::var> warp;
        for (const engine::WarpMarker& m : s.shape.warp.markers()) {
            juce::Array<juce::var> pair;
            pair.add(static_cast<juce::int64>(m.source));
            pair.add(m.beat);
            warp.add(pair);
        }
        shape->setProperty("warp", warp);
    }
    o->setProperty("shape", juce::var(shape));
    auto* loop = object();
    loop->setProperty("on", s.loop.on);
    loop->setProperty("start", static_cast<juce::int64>(s.loop.start));
    loop->setProperty("end", static_cast<juce::int64>(s.loop.end));
    loop->setProperty("crossfade_ms", s.loop.crossfade_ms);
    o->setProperty("loop", juce::var(loop));
    auto* root = object();
    root->setProperty("key", static_cast<int>(s.root_key));
    root->setProperty("fine_tune_cents", s.fine_tune_cents);
    root->setProperty("by_hand", s.root_by_hand);
    root->setProperty("hand_pitch", s.hand_pitch);
    root->setProperty("hand_semitones", s.hand_semitones);
    o->setProperty("root", juce::var(root));
    // Slicing (issue #183, ADR 0209).
    o->setProperty("play", enum_name(s.slices.play, play_modes));
    juce::Array<juce::var> slices;
    for (const std::int64_t f : s.slices.markers()) {
        slices.add(static_cast<juce::int64>(f));
    }
    o->setProperty("slices", slices);
    o->setProperty("one_shot", s.slices.one_shot);
    o->setProperty("choke", s.slices.choke);
    return keep;
}

void sound_from_json(const juce::var& o, engine::SetSound& s)
{
    // Issue #188: a set from before KEEP PITCH plays tape-style, as it did.
    s.shape.keep_pitch = false;
    if (!o.isObject()) {
        return;
    }
    if (const juce::var& osc = o["osc"]; osc.isObject()) { // issue #168
        s.osc.wave = enum_or(osc, "wave", osc_waves, engine::OscWave::none);
        s.osc.oct = static_cast<int>(std::clamp<std::int64_t>(int_or(osc, "oct", s.osc.oct), -1000, 1000));
        s.osc.cents = number_or(osc, "cents", s.osc.cents);
        s.osc.free = bool_or(osc, "free", s.osc.free);
    }
    if (const juce::var& speech = o["speech"]; speech.isObject()) { // issue #350: the renders come from the refs
        speech_from_json(speech, s);
    }
    if (const auto* zones = o["keymap"].getArray()) { // issue #196: the samples come from the refs
        s.keymap.clear();
        for (const juce::var& zv : *zones) {
            if (s.keymap.size() == engine::Keymap::max_zones) {
                break;
            }
            engine::KeymapZone z;
            if (zv.isObject()) {
                const auto range = [&zv](const char* name, std::uint8_t& lo, std::uint8_t& hi) {
                    const auto* r = zv[name].getArray();
                    if (r != nullptr && r->size() == 2 && is_number((*r)[0]) && is_number((*r)[1])) {
                        const auto to_byte = [](const juce::var& v) {
                            const double d = static_cast<double>(v);
                            return static_cast<std::uint8_t>(std::isfinite(d) ? std::clamp(std::round(d), 0.0, 127.0) : 0.0);
                        };
                        lo = to_byte((*r)[0]);
                        hi = to_byte((*r)[1]);
                    }
                };
                range("keys", z.key_lo, z.key_hi);
                range("vels", z.vel_lo, z.vel_hi);
                z.root_key = static_cast<std::uint8_t>(std::min<std::uint32_t>(count_or(zv, "root", z.root_key), 127));
                z.fine_tune_cents = number_or(zv, "fine_tune_cents", z.fine_tune_cents);
                z.start = int_or(zv, "start", z.start);
                z.end = int_or(zv, "end", z.end);
                if (const juce::var& loop = zv["loop"]; loop.isObject()) {
                    z.loop.on = bool_or(loop, "on", z.loop.on);
                    z.loop.start = int_or(loop, "start", z.loop.start);
                    z.loop.end = int_or(loop, "end", z.loop.end);
                    z.loop.crossfade_ms = number_or(loop, "crossfade_ms", z.loop.crossfade_ms);
                }
                z.gain_db = number_or(zv, "gain_db", z.gain_db);
                z.pan = number_or(zv, "pan", z.pan);
                z.group = static_cast<std::uint32_t>(
                    std::clamp<std::int64_t>(int_or(zv, "group", 0), 0, engine::KeymapZone::max_group));
                z.varispeed = bool_or(zv, "varispeed", false); // issue #261
            }
            s.keymap.push_back(z);
        }
    }
    s.shaped = bool_or(o, "shaped", s.shaped);
    if (const juce::var& shape = o["shape"]; shape.isObject()) {
        engine::SoundShape& sh = s.shape;
        sh.start = int_or(shape, "start", sh.start);
        sh.end = int_or(shape, "end", sh.end);
        sh.mode = enum_or(shape, "mode", time_modes, sh.mode);
        sh.speed = number_or(shape, "speed", sh.speed);
        sh.bars = number_or(shape, "bars", sh.bars);
        sh.seconds = number_or(shape, "seconds", sh.seconds);
        sh.tempo_bpm = number_or(shape, "tempo_bpm", sh.tempo_bpm);
        sh.beats_per_bar = count_or(shape, "beats_per_bar", sh.beats_per_bar);
        sh.keep_pitch = bool_or(shape, "keep_pitch", false);
        sh.channels = enum_or(shape, "channels", sound_channels, engine::SoundChannels::stereo); // issue #294
        // Issue #190: warp markers; a set without them has none.
        if (const auto* list = shape["warp"].getArray()) {
            std::vector<engine::WarpMarker> markers;
            for (const juce::var& pair : *list) {
                if (markers.size() == engine::WarpMarkers::capacity) {
                    break;
                }
                const auto* p = pair.getArray();
                if (p == nullptr || p->size() != 2 || !is_number((*p)[0]) || !is_number((*p)[1])) {
                    continue;
                }
                const double f = static_cast<double>((*p)[0]);
                const double beat = static_cast<double>((*p)[1]);
                if (std::isfinite(f) && std::isfinite(beat)) {
                    markers.push_back({static_cast<std::int64_t>(std::clamp(std::round(f), 0.0, 9.0e15)), beat});
                }
            }
            sh.warp.set_markers(markers);
        }
    }
    if (const juce::var& loop = o["loop"]; loop.isObject()) {
        s.loop.on = bool_or(loop, "on", s.loop.on);
        s.loop.start = int_or(loop, "start", s.loop.start);
        s.loop.end = int_or(loop, "end", s.loop.end);
        s.loop.crossfade_ms = number_or(loop, "crossfade_ms", s.loop.crossfade_ms);
    }
    if (const juce::var& root = o["root"]; root.isObject()) {
        s.root_key = static_cast<std::uint8_t>(std::min<std::uint32_t>(count_or(root, "key", s.root_key), 127));
        s.fine_tune_cents = number_or(root, "fine_tune_cents", s.fine_tune_cents);
        s.root_by_hand = bool_or(root, "by_hand", s.root_by_hand);
        s.hand_pitch = number_or(root, "hand_pitch", s.hand_pitch);
        s.hand_semitones = number_or(root, "hand_semitones", s.hand_semitones);
    }
    // Slicing (issue #183): a set from before it has none of these: KEYS.
    s.slices.play = enum_or(o, "play", play_modes, s.slices.play);
    if (const auto* list = o["slices"].getArray()) {
        std::vector<std::int64_t> markers;
        for (const juce::var& f : *list) {
            if (markers.size() == engine::SoundSlices::capacity) {
                break;
            }
            if (f.isInt() || f.isInt64() || f.isDouble()) {
                const double d = static_cast<double>(f);
                if (std::isfinite(d)) {
                    markers.push_back(static_cast<std::int64_t>(std::clamp(std::round(d), 0.0, 9.0e15)));
                }
            }
        }
        s.slices.set_markers(markers);
    }
    s.slices.one_shot = bool_or(o, "one_shot", s.slices.one_shot);
    s.slices.choke = bool_or(o, "choke", s.slices.choke);
}

juce::var track_to_json(const engine::SetTrack& t, const std::vector<NamedSample>& names)
{
    auto* o = object();
    const juce::var keep(o);
    o->setProperty("a", sound_to_json(t.a, names));
    o->setProperty("b", sound_to_json(t.b, names));
    auto* amp = object();
    amp->setProperty("attack_seconds", t.amp.attack_seconds);
    amp->setProperty("decay_seconds", t.amp.decay_seconds);
    amp->setProperty("sustain_level", static_cast<double>(t.amp.sustain_level));
    amp->setProperty("release_seconds", t.amp.release_seconds);
    o->setProperty("amp", juce::var(amp));
    auto* filter = object();
    filter->setProperty("type", enum_name(t.filter.type, filter_types));
    filter->setProperty("cutoff_hz", t.filter.cutoff_hz);
    // Issue #440 (ADR 0462): Cutoff KEY and its offset (semitones from the note),
    // once either is used, so a set that never had KEY writes as before.
    if (t.filter.key || t.filter.key_offset != 0.0) {
        filter->setProperty("key", t.filter.key);
        filter->setProperty("key_offset", t.filter.key_offset);
    }
    filter->setProperty("resonance", static_cast<double>(t.filter.resonance));
    filter->setProperty("env_octaves", t.filter.env_octaves);
    o->setProperty("filter", juce::var(filter));
    auto* filter_env = object(); // ADR 0174
    filter_env->setProperty("attack_seconds", t.filter.envelope.attack_seconds);
    filter_env->setProperty("decay_seconds", t.filter.envelope.decay_seconds);
    filter_env->setProperty("sustain_level", static_cast<double>(t.filter.envelope.sustain_level));
    filter_env->setProperty("release_seconds", t.filter.envelope.release_seconds);
    filter_env->setProperty("vel", static_cast<double>(t.filter.env_velocity));
    o->setProperty("filter_env", juce::var(filter_env));
    auto* fm = object(); // issue #170 (ADR 0192)
    fm->setProperty("ratio", t.fm.ratio);
    fm->setProperty("fine_cents", t.fm.fine_cents);
    fm->setProperty("amount", t.fm.amount);
    fm->setProperty("feedback", t.fm.feedback);
    auto* fm_env = object();
    fm_env->setProperty("attack_seconds", t.fm.envelope.attack_seconds);
    fm_env->setProperty("decay_seconds", t.fm.envelope.decay_seconds);
    fm_env->setProperty("sustain_level", static_cast<double>(t.fm.envelope.sustain_level));
    fm_env->setProperty("release_seconds", t.fm.envelope.release_seconds);
    fm->setProperty("envelope", juce::var(fm_env));
    fm->setProperty("vel", static_cast<double>(t.fm.env_velocity));
    o->setProperty("fm", juce::var(fm));
    auto* pitch_env = object(); // issue #333 (ADR 0367)
    pitch_env->setProperty("amount_semitones", t.pitch_env.semitones);
    pitch_env->setProperty("decay_seconds", t.pitch_env.decay_seconds);
    o->setProperty("pitch_env", juce::var(pitch_env));
    o->setProperty("resampler", enum_name(t.resampler, resamplers));
    o->setProperty("may_play_uncached", t.may_play_uncached);
    o->setProperty("direction", enum_name(t.direction, directions)); // A's: what a build before issue #442 plays both in
    o->setProperty("b_direction", enum_name(t.b_direction, directions)); // issue #442
    // Issue #443: "tape" is A's (a build from before reads it as the
    // track's), "tape_b" B's, written only when it differs from A's (a
    // reader gives B A's without it): a set whose sounds share a tape is
    // written as before.
    for (const bool b : {false, true}) {
        if (b && t.tape_b == t.tape) {
            continue;
        }
        const engine::TapeLength& from = b ? t.tape_b : t.tape;
        auto* tape = object();
        tape->setProperty("on", from.on);
        tape->setProperty("length_seconds", from.length_seconds);
        tape->setProperty("rewind_seconds", from.rewind_seconds);
        tape->setProperty("mode", enum_name(from.mode, tape_modes));
        o->setProperty(b ? "tape_b" : "tape", juce::var(tape));
    }
    o->setProperty("b_offset_semitones", t.b_offset_semitones);
    o->setProperty("balance", static_cast<double>(t.balance));
    return keep;
}

void track_from_json(const juce::var& o, std::size_t index, engine::SetTrack& t, std::vector<SampleRef>* refs)
{
    if (!o.isObject()) {
        return;
    }
    for (const bool b : {false, true}) {
        const juce::var& sound = o[b ? "b" : "a"];
        sound_from_json(sound, b ? t.b : t.a);
        if (refs != nullptr && sound.isObject() && sound["audio"].isString()) {
            refs->push_back({index, b, sound["audio"].toString()});
        }
        if (refs != nullptr && sound.isObject()) {
            speech_refs(sound["speech"], index, b, *refs); // issue #350
        }
        if (const auto* zones = refs != nullptr && sound.isObject() ? sound["keymap"].getArray() : nullptr) {
            for (int z = 0; z < zones->size() && static_cast<std::size_t>(z) < engine::Keymap::max_zones; ++z) {
                if (const juce::var audio = (*zones)[z]["audio"]; audio.isString()) { // issue #196
                    refs->push_back({index, b, audio.toString(), z});
                }
            }
        }
    }
    if (const juce::var& amp = o["amp"]; amp.isObject()) {
        t.amp.attack_seconds = number_or(amp, "attack_seconds", t.amp.attack_seconds);
        t.amp.decay_seconds = number_or(amp, "decay_seconds", t.amp.decay_seconds);
        t.amp.sustain_level = static_cast<float>(number_or(amp, "sustain_level", t.amp.sustain_level));
        t.amp.release_seconds = number_or(amp, "release_seconds", release_before_0195);
    } else {
        t.amp.release_seconds = release_before_0195;
    }
    if (const juce::var& filter = o["filter"]; filter.isObject()) {
        t.filter.type = enum_or(filter, "type", filter_types, t.filter.type);
        t.filter.cutoff_hz = number_or(filter, "cutoff_hz", t.filter.cutoff_hz);
        t.filter.key = bool_or(filter, "key", false); // issue #440: an old set is HZ
        t.filter.key_offset = number_or(filter, "key_offset", t.filter.key_offset);
        t.filter.resonance = static_cast<float>(number_or(filter, "resonance", t.filter.resonance));
        t.filter.env_octaves = number_or(filter, "env_octaves", t.filter.env_octaves);
    }
    // ADR 0174: a set without "filter_env" is from before the filter envelope,
    // when Env followed the amp envelope: it opens with the amp ADSR copied in
    // and VEL 0, so it sounds as it did.
    if (const juce::var& fe = o["filter_env"]; fe.isObject()) {
        engine::AmpEnvelopeSettings& e = t.filter.envelope;
        e.attack_seconds = number_or(fe, "attack_seconds", e.attack_seconds);
        e.decay_seconds = number_or(fe, "decay_seconds", e.decay_seconds);
        e.sustain_level = static_cast<float>(number_or(fe, "sustain_level", e.sustain_level));
        e.release_seconds = number_or(fe, "release_seconds", e.release_seconds);
        t.filter.env_velocity = static_cast<float>(number_or(fe, "vel", t.filter.env_velocity));
    } else {
        t.filter.envelope = t.amp;
        t.filter.env_velocity = 0.0f;
    }
    // Issue #170 (ADR 0192): a set without "fm" is from before FM: AMOUNT 0,
    // so it sounds as it did.
    if (const juce::var& fm = o["fm"]; fm.isObject()) {
        t.fm.ratio = number_or(fm, "ratio", t.fm.ratio);
        t.fm.fine_cents = number_or(fm, "fine_cents", t.fm.fine_cents);
        t.fm.amount = number_or(fm, "amount", t.fm.amount);
        t.fm.feedback = number_or(fm, "feedback", t.fm.feedback);
        if (const juce::var& fe = fm["envelope"]; fe.isObject()) {
            engine::AmpEnvelopeSettings& e = t.fm.envelope;
            e.attack_seconds = number_or(fe, "attack_seconds", e.attack_seconds);
            e.decay_seconds = number_or(fe, "decay_seconds", e.decay_seconds);
            e.sustain_level = static_cast<float>(number_or(fe, "sustain_level", e.sustain_level));
            e.release_seconds = number_or(fe, "release_seconds", e.release_seconds);
        }
        t.fm.env_velocity = static_cast<float>(number_or(fm, "vel", t.fm.env_velocity));
    } else {
        t.fm.amount = 0.0;
    }
    // Issue #333 (ADR 0367): a set without "pitch_env" is from before the
    // pitch envelope: AMOUNT 0, so it sounds as it did.
    if (const juce::var& pe = o["pitch_env"]; pe.isObject()) {
        t.pitch_env.semitones = number_or(pe, "amount_semitones", t.pitch_env.semitones);
        t.pitch_env.decay_seconds = number_or(pe, "decay_seconds", t.pitch_env.decay_seconds);
    } else {
        t.pitch_env.semitones = 0.0;
    }
    t.resampler = enum_or(o, "resampler", resamplers, t.resampler);
    t.may_play_uncached = bool_or(o, "may_play_uncached", t.may_play_uncached);
    t.direction = enum_or(o, "direction", directions, t.direction);
    // Issue #442 (ADR 0466): a set from before per-sound directions plays B
    // in the track's direction, as A.
    t.b_direction = enum_or(o, "b_direction", directions, t.direction);
    // Issue #443: "tape" is A's; a set without "tape_b" (from before the
    // tape per sound) gives B the same tape, so it sounds as it did.
    for (const bool b : {false, true}) {
        engine::TapeLength& into = b ? t.tape_b : t.tape;
        const juce::var& tape = o[b ? "tape_b" : "tape"];
        if (b && !tape.isObject()) {
            t.tape_b = t.tape;
            continue;
        }
        if (tape.isObject()) {
            into.on = bool_or(tape, "on", into.on);
            into.length_seconds = number_or(tape, "length_seconds", into.length_seconds);
            into.rewind_seconds = number_or(tape, "rewind_seconds", into.rewind_seconds);
            into.mode = enum_or(tape, "mode", tape_modes, into.mode);
        }
    }
    t.b_offset_semitones = static_cast<int>(
        std::clamp<std::int64_t>(int_or(o, "b_offset_semitones", t.b_offset_semitones), -1000, 1000));
    t.balance = static_cast<float>(number_or(o, "balance", t.balance));
}

juce::var tracks_to_json(const std::vector<engine::SetTrack>& tracks, const std::vector<NamedSample>& names)
{
    juce::Array<juce::var> list;
    for (const auto& t : tracks) {
        list.add(track_to_json(t, names));
    }
    return list;
}

void tracks_from_json(const juce::var& v, std::vector<engine::SetTrack>& tracks, std::vector<SampleRef>* refs)
{
    const auto* list = v.getArray();
    if (list == nullptr) {
        return;
    }
    const auto n = std::min<std::size_t>(static_cast<std::size_t>(list->size()), engine::set_tracks_max);
    tracks.assign(n, engine::SetTrack{});
    for (std::size_t i = 0; i < n; ++i) {
        track_from_json((*list)[static_cast<int>(i)], i, tracks[i], refs);
    }
}

// ---- the mixer and FX (issue #137) -------------------------------------------------

// A dB level: a number, or "-inf" (a fader or send all the way down; JSON
// has no infinity).
juce::var db_to_json(float db)
{
    if (std::isinf(db) && db < 0.0f) {
        return "-inf";
    }
    return static_cast<double>(db);
}

float db_or(const juce::var& object, const char* name, float fallback)
{
    const juce::var& v = object[name];
    if (v.isString() && v.toString() == "-inf") {
        return -std::numeric_limits<float>::infinity();
    }
    return static_cast<float>(number_or(object, name, fallback));
}

float float_or(const juce::var& object, const char* name, float fallback)
{
    return static_cast<float>(number_or(object, name, fallback));
}

// Parameters by name (the keys indexed by the parameter enums).
template <std::size_t N>
void params_to_json(juce::DynamicObject& o, const std::array<float, N>& params, const std::array<const char*, N>& keys)
{
    for (std::size_t i = 0; i < N; ++i) {
        o.setProperty(keys[i], static_cast<double>(params[i]));
    }
}

template <std::size_t N>
void params_from_json(const juce::var& o, std::array<float, N>& params, const std::array<const char*, N>& keys)
{
    for (std::size_t i = 0; i < N; ++i) {
        params[i] = float_or(o, keys[i], params[i]);
    }
}

// Parameters by index (an effect's: their meaning is the type's).
template <std::size_t N>
juce::var param_list_to_json(const std::array<float, N>& params)
{
    juce::Array<juce::var> list;
    for (const float v : params) {
        list.add(static_cast<double>(v));
    }
    return list;
}

template <std::size_t N>
void param_list_from_json(const juce::var& v, std::array<float, N>& params)
{
    if (const auto* list = v.getArray()) {
        for (std::size_t i = 0; i < N && i < static_cast<std::size_t>(list->size()); ++i) {
            const juce::var& x = (*list)[static_cast<int>(i)];
            if (is_number(x) && !std::isnan(static_cast<double>(x))) {
                params[i] = static_cast<float>(static_cast<double>(x));
            }
        }
    }
}

// By CompParam, LimitParam.
constexpr std::array<const char*, engine::comp_param_count> comp_keys{"threshold_db", "ratio",   "attack_ms",
                                                                      "release_ms",   "makeup_db", "knee_db"};
constexpr std::array<const char*, engine::limit_param_count> limit_keys{"ceiling_db", "release_ms", "lookahead_ms"};
static_assert(static_cast<int>(engine::CompParam::knee) == 5 && static_cast<int>(engine::LimitParam::lookahead) == 2);

// Effect types by a name of their own, never their enum's value, so the
// enums may be reordered. A name this build doesn't know reads as none.
const char* effect_key(engine::EffectType t)
{
    using T = engine::EffectType;
    switch (t) {
    case T::pass_through: return "test";
    case T::tremolo: return "tremolo";
    case T::distortion: return "distortion";
    case T::bitcrusher: return "bitcrusher";
    case T::filter: return "filter";
    case T::lofi: return "lofi"; // issue #192
    case T::autopan: return "autopan"; // issue #214
    case T::delay: return "delay"; // issue #217
    case T::eq: return "eq"; // issue #227
    case T::reverb: return "reverb";   // issue #218
    case T::comp: return "comp"; // issue #255
    case T::gate: return "gate"; // issue #335
    case T::chop: return "chop"; // issue #337
    case T::none: break;
    }
    return "none";
}

engine::EffectType effect_of_key(const juce::String& key)
{
    using T = engine::EffectType;
    for (const T t : {T::pass_through, T::tremolo, T::distortion, T::bitcrusher, T::filter, T::lofi, T::autopan,
                      T::delay, T::reverb, T::eq, T::comp, T::gate, T::chop}) {
        if (key == effect_key(t)) {
            return t;
        }
    }
    return T::none;
}

const char* midi_effect_key(engine::MidiFxType t)
{
    using T = engine::MidiFxType;
    switch (t) {
    case T::pass_through: return "test";
    case T::arp: return "arp";
    case T::chord: return "chord";
    case T::offset: return "offset";
    case T::glide: return "glide";
    case T::none: break;
    }
    return "none";
}

engine::MidiFxType midi_effect_of_key(const juce::String& key)
{
    using T = engine::MidiFxType;
    for (const T t : {T::pass_through, T::arp, T::chord, T::offset, T::glide}) {
        if (key == midi_effect_key(t)) {
            return t;
        }
    }
    return T::none;
}

juce::var comp_to_json(const engine::SetCompressor& c)
{
    auto* o = object();
    const juce::var keep(o);
    o->setProperty("on", c.on);
    o->setProperty("auto_makeup", c.auto_makeup);
    params_to_json(*o, c.params, comp_keys);
    return keep;
}

void comp_from_json(const juce::var& o, engine::SetCompressor& c)
{
    if (!o.isObject()) {
        return;
    }
    c.on = bool_or(o, "on", c.on);
    c.auto_makeup = bool_or(o, "auto_makeup", c.auto_makeup);
    params_from_json(o, c.params, comp_keys);
}

// A chain: { "bypass", "slots": [ <slot> | null, ... ] }, slot 1 first; an
// empty slot is null.
// CHOP's USER steps as text (issue #337), step 1 first: "x-x-x-x-x-x-x-x-".
juce::String chop_steps_text(const std::array<float, engine::effect_param_count>& params)
{
    engine::EffectParams p;
    p.values = params;
    const unsigned steps = engine::ChopEffect::user_steps_of(p);
    juce::String text;
    for (int k = 0; k < engine::ChopEffect::step_count; ++k) {
        text << ((steps >> k) & 1u ? "x" : "-");
    }
    return text;
}

// The same read back; anything but 16 x and - leaves `params` as they are.
void chop_steps_from_text(const juce::var& value, std::array<float, engine::effect_param_count>& params)
{
    const juce::String text = value.isString() ? value.toString().toLowerCase() : juce::String();
    if (text.length() != engine::ChopEffect::step_count || !text.containsOnly("x-")) {
        return;
    }
    unsigned steps = 0;
    for (int k = 0; k < engine::ChopEffect::step_count; ++k) {
        steps |= text[k] == 'x' ? 1u << k : 0u;
    }
    params[engine::ChopEffect::steps] = static_cast<float>(steps);
}

juce::var fx_to_json(const engine::SetFxChain& c)
{
    auto* o = object();
    const juce::var keep(o);
    o->setProperty("bypass", c.bypass);
    juce::Array<juce::var> slots;
    for (const auto& s : c.slots) {
        if (s.type == engine::EffectType::none) {
            slots.add(juce::var());
            continue;
        }
        auto* slot = object();
        slot->setProperty("type", effect_key(s.type));
        slot->setProperty("on", s.on);
        slot->setProperty("mix", static_cast<double>(s.mix));
        slot->setProperty("params", param_list_to_json(s.params));
        if (engine::effect_has_key(s.type)) { // issues #255, #335: the KEY, readable: "SELF", "DRY" or the track number
            const int key = engine::effect_key_source(s.type, s.params[engine::fx_key_param]);
            slot->setProperty("key", key == engine::fx_key_self  ? juce::var("SELF")
                                     : key == engine::fx_key_dry ? juce::var("DRY")
                                                                 : juce::var(key));
        }
        if (s.type == engine::EffectType::chop) { // issue #337: USER's steps, readable
            slot->setProperty("steps", chop_steps_text(s.params));
        }
        if (engine::effect_has_rate_source(s.type)) { // issue #302: Rate MOD's modulator, 1..16
            slot->setProperty("rate_source", static_cast<int>(s.rate_source) + 1);
        }
        slots.add(juce::var(slot));
    }
    o->setProperty("slots", slots);
    return keep;
}

void fx_from_json(const juce::var& o, engine::SetFxChain& c)
{
    if (!o.isObject()) {
        return;
    }
    c.bypass = bool_or(o, "bypass", c.bypass);
    const auto* slots = o["slots"].getArray();
    if (slots == nullptr) {
        return;
    }
    for (std::size_t i = 0; i < engine::fx_slot_count && i < static_cast<std::size_t>(slots->size()); ++i) {
        const juce::var& v = (*slots)[static_cast<int>(i)];
        engine::SetFxSlot s;
        if (v.isObject()) {
            // An unknown type leaves the slot empty; the others keep theirs.
            s.type = effect_of_key(v["type"].toString());
            if (s.type != engine::EffectType::none) {
                const engine::EffectParams d = engine::default_effect_params(s.type);
                s.params = d.values;
                s.on = bool_or(v, "on", s.on);
                s.mix = float_or(v, "mix", engine::default_effect_mix(s.type)); // issue #217
                param_list_from_json(v["params"], s.params);
                if (engine::effect_has_rate_source(s.type)) { // issue #302; missing (an older set) or out of range: M1
                    const auto m = int_or(v, "rate_source", 1);
                    if (m >= 1 && m <= static_cast<std::int64_t>(engine::rate_source_count)) {
                        s.rate_source = static_cast<std::uint8_t>(m - 1);
                    }
                }
                if (s.type == engine::EffectType::chop) { // issue #337: "steps" wins over params[2]
                    chop_steps_from_text(v["steps"], s.params);
                }
                if (engine::effect_has_key(s.type) && v.hasProperty("key")) { // issues #255, #335: it wins over params[6]
                    const juce::var& key = v["key"];
                    if (key.isString()) {
                        if (key.toString().equalsIgnoreCase("SELF")) {
                            s.params[engine::fx_key_param] = static_cast<float>(engine::fx_key_self);
                        } else if (s.type == engine::EffectType::gate && key.toString().equalsIgnoreCase("DRY")) {
                            s.params[engine::fx_key_param] = static_cast<float>(engine::fx_key_dry);
                        }
                    } else if (key.isInt() || key.isInt64() || key.isDouble()) {
                        const double n = static_cast<double>(key);
                        if (n >= 0.0 && n <= engine::fx_key_tracks) {
                            s.params[engine::fx_key_param] = static_cast<float>(std::lround(n));
                        }
                    }
                }
            }
        }
        c.slots[i] = s;
    }
}

juce::var midi_fx_to_json(const engine::SetMidiFxChain& c)
{
    auto* o = object();
    const juce::var keep(o);
    o->setProperty("bypass", c.bypass);
    juce::Array<juce::var> slots;
    for (const auto& s : c.slots) {
        if (s.type == engine::MidiFxType::none) {
            slots.add(juce::var());
            continue;
        }
        auto* slot = object();
        slot->setProperty("type", midi_effect_key(s.type));
        slot->setProperty("on", s.on);
        slot->setProperty("params", param_list_to_json(s.params));
        if (s.type == engine::MidiFxType::arp) { // issue #304
            slot->setProperty("velocity", static_cast<double>(s.params[engine::ArpMidiEffect::velocity]));
        }
        if (s.type == engine::MidiFxType::offset) { // issue #323
            slot->setProperty("slide_ms", static_cast<double>(s.params[engine::OffsetMidiEffect::slide]));
        }
        slots.add(juce::var(slot));
    }
    o->setProperty("slots", slots);
    return keep;
}

void midi_fx_from_json(const juce::var& o, engine::SetMidiFxChain& c)
{
    if (!o.isObject()) {
        return;
    }
    c.bypass = bool_or(o, "bypass", c.bypass);
    const auto* slots = o["slots"].getArray();
    if (slots == nullptr) {
        return;
    }
    for (std::size_t i = 0; i < engine::midi_fx_slot_count && i < static_cast<std::size_t>(slots->size()); ++i) {
        const juce::var& v = (*slots)[static_cast<int>(i)];
        engine::SetMidiFxSlot s;
        if (v.isObject()) {
            s.type = midi_effect_of_key(v["type"].toString());
            if (s.type != engine::MidiFxType::none) {
                s.params = engine::default_midi_fx_params(s.type).values;
                s.on = bool_or(v, "on", s.on);
                param_list_from_json(v["params"], s.params);
                if (s.type == engine::MidiFxType::arp) {
                    // Issue #304: only "velocity" counts. A set from before it
                    // has none, and an unused 0 in its place in params.
                    const juce::var& x = v["velocity"];
                    s.params[engine::ArpMidiEffect::velocity] =
                        is_number(x) ? static_cast<float>(static_cast<double>(x)) : 1.0f; // the ARP clamps it
                }
                if (s.type == engine::MidiFxType::offset) {
                    // Issue #323 (ADR 0358): only "slide_ms" counts. A set from
                    // before it has none, and an unused 0 in its place in params.
                    const juce::var& x = v["slide_ms"];
                    s.params[engine::OffsetMidiEffect::slide] =
                        is_number(x) ? static_cast<float>(static_cast<double>(x))
                                     : engine::OffsetMidiEffect::default_slide_ms; // OFFSET clamps it
                }
            }
        }
        c.slots[i] = s;
    }
}

juce::var channel_to_json(const engine::SetChannel& c)
{
    auto* o = object();
    const juce::var keep(o);
    o->setProperty("level_db", db_to_json(c.level_db));
    o->setProperty("pan", static_cast<double>(c.pan));
    o->setProperty("mute", c.mute);
    o->setProperty("solo", c.solo); // issue #176
    if (c.vari != 1.0f) {
        o->setProperty("vari", static_cast<double>(c.vari)); // issue #296
    }
    // No "sends" since ADR 0245 (issue #221).
    o->setProperty("comp", comp_to_json(c.comp));
    o->setProperty("fx", fx_to_json(c.fx));
    o->setProperty("midi_fx", midi_fx_to_json(c.midi_fx));
    return keep;
}

// `legacy`: the channel's sends, from a set before ADR 0245 (issue #221;
// moved into slots by #222). `present` is set when it had "sends".
void channel_from_json(const juce::var& o, engine::SetChannel& c, std::array<LegacySend, 2>& legacy, bool& present)
{
    if (!o.isObject()) {
        return;
    }
    c.level_db = db_or(o, "level_db", c.level_db);
    c.pan = float_or(o, "pan", c.pan);
    c.mute = bool_or(o, "mute", c.mute);
    c.solo = bool_or(o, "solo", c.solo); // issue #176: absent (an older set) is off
    c.vari = float_or(o, "vari", c.vari); // issue #296: absent is x1
    if (const auto* sends = o["sends"].getArray()) {
        present = true;
        for (std::size_t i = 0; i < legacy.size() && i < static_cast<std::size_t>(sends->size()); ++i) {
            const juce::var& s = (*sends)[static_cast<int>(i)];
            if (s.isObject()) {
                legacy[i].amount_db = db_or(s, "amount_db", legacy[i].amount_db);
                legacy[i].pre = s["tap"].isString() && s["tap"].toString() == "pre";
            }
        }
    }
    comp_from_json(o["comp"], c.comp);
    fx_from_json(o["fx"], c.fx);
    midi_fx_from_json(o["midi_fx"], c.midi_fx);
}

juce::var channels_to_json(const std::vector<engine::SetChannel>& channels)
{
    juce::Array<juce::var> list;
    for (const auto& c : channels) {
        list.add(channel_to_json(c));
    }
    return list;
}

void channels_from_json(const juce::var& v, std::vector<engine::SetChannel>& channels, LegacySendsAndReturns& legacy)
{
    const auto* list = v.getArray();
    if (list == nullptr) {
        return;
    }
    const auto n = std::min<std::size_t>(static_cast<std::size_t>(list->size()), engine::set_tracks_max);
    channels.assign(n, engine::SetChannel{});
    legacy.sends.assign(n, {});
    for (std::size_t i = 0; i < n; ++i) {
        channel_from_json((*list)[static_cast<int>(i)], channels[i], legacy.sends[i], legacy.present);
    }
}

// A set before ADR 0245: its "returns" (issue #221; #222 moves them into slots).
void returns_from_json(const juce::var& o, LegacySendsAndReturns& legacy)
{
    if (!o.isObject()) {
        return;
    }
    legacy.present = true;
    LegacyReturns& r = legacy.returns;
    if (const auto* levels = o["level_db"].getArray()) {
        for (std::size_t i = 0; i < r.level_db.size() && i < static_cast<std::size_t>(levels->size()); ++i) {
            const juce::var& v = (*levels)[static_cast<int>(i)];
            if (v.isString() && v.toString() == "-inf") {
                r.level_db[i] = -std::numeric_limits<float>::infinity();
            } else if (is_number(v) && !std::isnan(static_cast<double>(v))) {
                r.level_db[i] = static_cast<float>(static_cast<double>(v));
            }
        }
    }
    if (const juce::var& delay = o["delay"]; delay.isObject()) {
        r.delay_on = bool_or(delay, "on", r.delay_on);
        params_from_json(delay, r.delay, LegacyReturns::delay_keys);
    }
    if (const juce::var& reverb = o["reverb"]; reverb.isObject()) {
        r.reverb_on = bool_or(reverb, "on", r.reverb_on);
        params_from_json(reverb, r.reverb, LegacyReturns::reverb_keys);
    }
}

juce::var master_to_json(const engine::SetMaster& m)
{
    auto* o = object();
    const juce::var keep(o);
    o->setProperty("comp", comp_to_json(m.comp));
    auto* limit = object();
    limit->setProperty("on", m.limit_on);
    limit->setProperty("true_peak", m.limit_true_peak);
    params_to_json(*limit, m.limit, limit_keys);
    o->setProperty("limit", juce::var(limit));
    o->setProperty("level_db", db_to_json(m.level_db));
    return keep;
}

void master_from_json(const juce::var& o, engine::SetMaster& m)
{
    if (!o.isObject()) {
        return;
    }
    comp_from_json(o["comp"], m.comp);
    if (const juce::var& limit = o["limit"]; limit.isObject()) {
        m.limit_on = bool_or(limit, "on", m.limit_on);
        m.limit_true_peak = bool_or(limit, "true_peak", m.limit_true_peak);
        params_from_json(limit, m.limit, limit_keys);
    }
    m.level_db = db_or(o, "level_db", m.level_db);
}

// ---- clips and scenes (issue #138) -----------------------------------------------

// Step lengths by name, as the clip library writes them (clip_library.cpp).
const char* step_name(engine::StepLength step)
{
    using S = engine::StepLength;
    switch (step) {
    case S::sixteenth: return "1/16";
    case S::eighth: return "1/8";
    case S::thirty_second: return "1/32";
    case S::eighth_triplet: return "1/8T";
    case S::sixteenth_triplet: return "1/16T";
    case S::thirty_second_triplet: return "1/32T";
    case S::quarter: return "1/4";
    case S::half: return "1/2";
    case S::bar: return "1 BAR";
    }
    return "1/16";
}

engine::StepLength step_or(const juce::var& object, const char* name, engine::StepLength fallback)
{
    using S = engine::StepLength;
    const juce::var& v = object[name];
    if (v.isString()) {
        for (const S s : {S::sixteenth, S::eighth, S::thirty_second, S::eighth_triplet, S::sixteenth_triplet,
                          S::thirty_second_triplet, S::quarter, S::half, S::bar}) {
            if (v.toString() == step_name(s)) {
                return s;
            }
        }
    }
    return fallback;
}

// An id: a whole number in 1..set_id_max, else 0 (dropped by the clamp).
std::uint32_t id_value(const juce::var& v)
{
    if (!is_number(v)) {
        return 0;
    }
    const double d = static_cast<double>(v);
    return d >= 1.0 && d <= static_cast<double>(engine::set_id_max) && d == std::floor(d) ? static_cast<std::uint32_t>(d)
                                                                                          : 0u;
}

std::uint32_t id_or_zero(const juce::var& object, const char* name) { return id_value(object[name]); }

std::uint32_t whole_in(const juce::var& v, std::int64_t lo, std::int64_t hi, std::uint32_t fallback)
{
    if (!is_number(v) || !std::isfinite(static_cast<double>(v))) {
        return fallback;
    }
    const double d = std::round(static_cast<double>(v));
    return static_cast<std::uint32_t>(std::clamp<double>(d, static_cast<double>(lo), static_cast<double>(hi)));
}

// A clip's or scene's length in beats, lo..hi (ADR 0323): "beats" (format 2
// on); without it, an older set's "bars", each a 4/4 bar of 4 beats (a
// scene's 0, AUTO, stays 0). Neither: `fallback`.
std::uint32_t length_beats(const juce::var& o, std::int64_t lo, std::int64_t hi, std::uint32_t fallback)
{
    if (o.hasProperty("beats")) {
        return whole_in(o["beats"], lo, hi, fallback);
    }
    const juce::var& bars = o["bars"];
    if (!is_number(bars) || !std::isfinite(static_cast<double>(bars))) {
        return fallback;
    }
    const double beats = std::round(static_cast<double>(bars)) * static_cast<double>(engine::clip_beats_per_bar);
    return static_cast<std::uint32_t>(std::clamp<double>(beats, static_cast<double>(lo), static_cast<double>(hi)));
}

juce::var clip_to_json(const engine::SetClip& c)
{
    auto* o = object();
    const juce::var keep(o);
    const engine::ClipContents& k = c.contents;
    o->setProperty("id", static_cast<juce::int64>(c.id));
    o->setProperty("name", juce::String::fromUTF8(k.name.c_str()));
    o->setProperty("beats", static_cast<int>(k.beats));
    o->setProperty("step", step_name(k.step));
    o->setProperty("quantize", quantize_name(k.quantize));
    o->setProperty("linked", c.linked);
    if (!k.text.empty()) { // issue #350: absent = none, so older sets read and write the same
        o->setProperty("text", juce::String::fromUTF8(k.text.c_str()));
    }
    juce::Array<juce::var> rows;
    for (const std::uint8_t r : k.rows) {
        rows.add(static_cast<int>(r));
    }
    o->setProperty("rows", rows);
    const auto notes_to_json = [](const std::vector<engine::ClipNote>& list) {
        juce::Array<juce::var> notes;
        for (const engine::ClipNote& n : list) {
            juce::Array<juce::var> note;
            note.add(static_cast<int>(n.pitch));
            note.add(static_cast<juce::int64>(n.start));
            note.add(static_cast<juce::int64>(n.length));
            note.add(static_cast<int>(n.velocity));
            note.add(n.accent);
            notes.add(note);
        }
        return notes;
    };
    o->setProperty("notes", notes_to_json(k.notes));
    if (!k.hidden.empty()) { // issue #438: absent = none, so older sets read and write the same
        o->setProperty("hidden", notes_to_json(k.hidden));
    }
    return keep;
}

void clip_from_json(const juce::var& o, engine::SetClip& c)
{
    if (!o.isObject()) {
        return;
    }
    engine::ClipContents& k = c.contents;
    c.id = id_or_zero(o, "id");
    if (o["name"].isString()) {
        k.name = o["name"].toString().toStdString();
    }
    k.beats = length_beats(o, 1, engine::ClipContents::max_beats, k.beats);
    k.step = step_or(o, "step", k.step);
    k.quantize = quantize_or(o, "quantize", k.quantize);
    c.linked = bool_or(o, "linked", c.linked);
    if (o["text"].isString()) {
        k.text = o["text"].toString().toStdString();
    }
    if (const auto* rows = o["rows"].getArray()) {
        for (const auto& r : *rows) {
            if (is_number(r)) {
                k.rows.push_back(static_cast<std::uint8_t>(whole_in(r, 0, 255, 255))); // over 127: dropped
            }
        }
    }
    // A note: [pitch, start, length, velocity, accent]; a broken one is skipped.
    // "hidden" (issue #438): the notes past the clip's end, the same way.
    const auto notes_from_json = [](const juce::var& list, std::vector<engine::ClipNote>& out) {
        const auto* notes = list.getArray();
        if (notes == nullptr) {
            return;
        }
        constexpr std::int64_t tick_max = engine::ClipContents::max_beats * engine::ticks_per_beat;
        for (const auto& v : *notes) {
            const auto* n = v.getArray();
            if (n == nullptr || n->size() < 4 || !is_number((*n)[0]) || !is_number((*n)[1]) || !is_number((*n)[2])) {
                continue;
            }
            engine::ClipNote note;
            note.pitch = static_cast<std::uint8_t>(whole_in((*n)[0], 0, 255, 255));
            note.start = whole_in((*n)[1], 0, tick_max, 0);
            note.length = whole_in((*n)[2], 1, tick_max, 1);
            note.velocity = static_cast<std::uint8_t>(whole_in((*n)[3], 1, 127, note.velocity));
            if (n->size() > 4) {
                const juce::var& a = (*n)[4];
                note.accent = a.isBool() ? static_cast<bool>(a) : (is_number(a) && static_cast<double>(a) != 0.0);
            }
            out.push_back(note);
        }
    };
    notes_from_json(o["notes"], k.notes);
    notes_from_json(o["hidden"], k.hidden);
}

juce::var scene_to_json(const engine::SetScene& s)
{
    auto* o = object();
    const juce::var keep(o);
    const engine::SceneContents& k = s.contents;
    o->setProperty("id", static_cast<juce::int64>(s.id));
    o->setProperty("name", juce::String::fromUTF8(k.name.c_str()));
    juce::Array<juce::var> slots;
    for (const engine::ClipId clip : k.slots) {
        slots.add(static_cast<juce::int64>(clip));
    }
    o->setProperty("slots", slots);
    o->setProperty("beats", static_cast<int>(k.beats));
    o->setProperty("quantize", quantize_name(k.quantize));
    if (k.has_tempo()) { // issue #339: absent = none, so older sets read and write the same
        o->setProperty("tempo", k.tempo_bpm);
    }
    if (k.ramp_bars > 0) {
        o->setProperty("ramp_bars", static_cast<int>(k.ramp_bars));
    }
    return keep;
}

void scene_from_json(const juce::var& o, engine::SetScene& s)
{
    if (!o.isObject()) {
        return;
    }
    engine::SceneContents& k = s.contents;
    s.id = id_or_zero(o, "id");
    if (o["name"].isString()) {
        k.name = o["name"].toString().toStdString();
    }
    if (const auto* slots = o["slots"].getArray()) {
        const auto n = std::min<std::size_t>(static_cast<std::size_t>(slots->size()), engine::set_tracks_max);
        for (std::size_t i = 0; i < n; ++i) {
            k.slots.push_back(id_value((*slots)[static_cast<int>(i)])); // not a clip id: empty
        }
    }
    k.beats = length_beats(o, 0, engine::SceneContents::max_beats, k.beats); // 0: AUTO
    // "then", "go_to" and "repeat" (written before ADR 0170) are ignored.
    k.quantize = quantize_or(o, "quantize", k.quantize);
    k.tempo_bpm = number_or(o, "tempo", k.tempo_bpm); // clamped with the set
    k.ramp_bars = whole_in(o["ramp_bars"], 0, engine::SceneContents::max_ramp_bars, k.ramp_bars);
}

// ---- the SONG CHAIN (issue #144) ------------------------------------------------

juce::var chain_to_json(const engine::SetChain& c)
{
    auto* o = object();
    const juce::var keep(o);
    o->setProperty("loop", c.loop);
    juce::Array<juce::var> steps;
    for (const engine::SetChainStep& s : c.steps) {
        auto* step = object();
        const juce::var keep_step(step);
        step->setProperty("scene", static_cast<juce::int64>(s.scene));
        if (s.length != engine::ChainStep::default_length) {
            step->setProperty("length", static_cast<int>(s.length)); // absent: the scene's
        }
        step->setProperty("repeat", static_cast<int>(s.repeat));
        steps.add(keep_step);
    }
    o->setProperty("steps", steps);
    return keep;
}

void chain_from_json(const juce::var& o, engine::SetChain& c)
{
    c.loop = bool_or(o, "loop", c.loop);
    const auto* steps = o["steps"].getArray();
    if (steps == nullptr) {
        return;
    }
    for (const juce::var& v : *steps) {
        if (!v.isObject()) {
            continue;
        }
        engine::SetChainStep s;
        s.scene = id_or_zero(v, "scene"); // not an id: dropped by the clamp
        s.length = whole_in(v["length"], 0, engine::ChainStep::max_length, s.length);
        s.repeat = whole_in(v["repeat"], engine::ChainStep::repeat_min, engine::ChainStep::repeat_max, s.repeat);
        c.steps.push_back(s);
        if (c.steps.size() >= engine::chain_steps_max * 2) {
            break;
        }
    }
}

template <typename T, typename F>
juce::var list_to_json(const std::vector<T>& items, F to_json)
{
    juce::Array<juce::var> list;
    for (const auto& item : items) {
        list.add(to_json(item));
    }
    return list;
}

template <typename T, typename F>
void list_from_json(const juce::var& v, std::vector<T>& items, std::size_t max, F from_json)
{
    const auto* list = v.getArray();
    if (list == nullptr) {
        return;
    }
    const auto n = std::min<std::size_t>(static_cast<std::size_t>(list->size()), max);
    items.assign(n, T{});
    for (std::size_t i = 0; i < n; ++i) {
        from_json((*list)[static_cast<int>(i)], items[i]);
    }
}

// ---- the modulators (issue #139) ------------------------------------------------

// Types by a name of their own; an empty slot is null.
constexpr std::array<const char*, 8> mod_type_names{"none", "lfo",  "env",  "note",
                                                    "random", "step", "macro", "scene"};
static_assert(static_cast<int>(engine::ModType::macro) == 6 && static_cast<int>(engine::ModType::scene) == 7);

// Each type's settings by name, indexed by its setting enum (MacroSetting,
// LfoSetting, ...). STEP's 16 values are "steps", a list, and its FEEL
// (issue #285, after the values) "feel"; absent (an older set): straight.
constexpr std::array<const char*, 2> macro_keys{"value", "smoothing_ms"};
constexpr std::array<const char*, 8> lfo_keys{"shape",   "rate_mode", "division",  "feel",
                                              "free_hz", "phase_deg", "retrigger", "note_track"};
constexpr std::array<const char*, 9> env_keys{"mode",    "attack_ms",     "decay_ms", "sustain",   "release_ms",
                                              "trigger", "grid_division", "velocity", "note_track"};
constexpr std::array<const char*, 6> note_keys{"source", "low", "high", "glide_ms", "release", "note_track"};
constexpr std::array<const char*, 5> random_keys{"trigger", "division", "seed", "smoothing_ms", "note_track"};
constexpr std::array<const char*, 4> step_keys{"count", "length", "glide_ms", "retrigger"};
// MACRO's inputs and operation (issue #441, ADR 0464), written only when not
// at their defaults (A "knob", B "none", "op" "mul", no INV): an older build
// reads such a MACRO as its plain value. "b" names NONE, KNOB or M1..M16;
// "a" the same without NONE.
constexpr std::array<const char*, 18> macro_input_names{"none", "knob", "m1",  "m2",  "m3",  "m4",
                                                        "m5",   "m6",   "m7",  "m8",  "m9",  "m10",
                                                        "m11",  "m12",  "m13", "m14", "m15", "m16"};
constexpr std::array<const char*, engine::macro_op_count> macro_op_names{"add", "sub", "mul", "div", "min", "max"};
static_assert(static_cast<int>(engine::MacroOp::max) == 5 && static_cast<int>(engine::MacroSetting::b_inv) == 6);
// Every type's GATE (issue #298, ADR 0343), an object "gate", from
// GateSetting::low on; its "on" is true / false. Absent (an older set): OFF.
constexpr std::array<const char*, 5> gate_keys{"low", "low_to", "high", "high_to", "smooth_ms"};
static_assert(static_cast<std::size_t>(engine::GateSetting::low) + gate_keys.size() == engine::mod_setting_count);
constexpr std::array<const char*, 2> scene_keys{"default", "smooth_ms"}; // issue #258
static_assert(static_cast<int>(engine::SceneModSetting::smooth_ms) == 1);
static_assert(static_cast<int>(engine::LfoSetting::note_track) == 7 && static_cast<int>(engine::EnvSetting::note_track) == 8 &&
              static_cast<int>(engine::NoteSetting::note_track) == 5 &&
              static_cast<int>(engine::RandomSetting::note_track) == 4 &&
              static_cast<int>(engine::StepSetting::value_0) == 4 &&
              static_cast<int>(engine::MacroSetting::smoothing_ms) == 1);

// The keys of a type's named settings (STEP: the four before its values).
std::vector<const char*> mod_setting_keys(engine::ModType type)
{
    using T = engine::ModType;
    const auto of = [](const auto& keys) { return std::vector<const char*>(keys.begin(), keys.end()); };
    switch (type) {
    case T::macro: return of(macro_keys);
    case T::lfo: return of(lfo_keys);
    case T::env: return of(env_keys);
    case T::note: return of(note_keys);
    case T::random: return of(random_keys);
    case T::step: return of(step_keys);
    case T::scene: return of(scene_keys);
    case T::none: break;
    }
    return {};
}

bool is_note_track_key(const char* key) { return std::string_view(key) == "note_track"; }

// A note track: "sel" (engine::mod_note_track_selected), or the track's
// number from 1.
juce::var note_track_to_json(float v)
{
    if (v == static_cast<float>(engine::mod_note_track_selected)) {
        return "sel";
    }
    return static_cast<double>(v) + 1.0;
}

float note_track_or(const juce::var& object, const char* name, float fallback)
{
    const juce::var& v = object[name];
    if (v.isString() && v.toString() == "sel") {
        return static_cast<float>(engine::mod_note_track_selected);
    }
    return is_number(v) ? static_cast<float>(number_or(object, name, fallback + 1.0) - 1.0) : fallback;
}

juce::var modulator_to_json(const engine::ModulatorSettings& s)
{
    if (s.type == engine::ModType::none) {
        return {};
    }
    auto* o = object();
    const juce::var keep(o);
    o->setProperty("type", enum_name(s.type, mod_type_names));
    o->setProperty("on", s.on);
    const auto keys = mod_setting_keys(s.type);
    for (std::size_t i = 0; i < keys.size(); ++i) {
        o->setProperty(keys[i], is_note_track_key(keys[i]) ? note_track_to_json(s.values[i])
                                                           : juce::var(static_cast<double>(s.values[i])));
    }
    if (s.type == engine::ModType::step) {
        juce::Array<juce::var> steps;
        for (std::size_t i = 0; i < engine::step_max_count; ++i) {
            steps.add(static_cast<double>(s.values[engine::step_value_setting(i)]));
        }
        o->setProperty("steps", steps);
        o->setProperty("feel", static_cast<double>(s.values[static_cast<std::size_t>(engine::StepSetting::feel)]));
    }
    if (s.type == engine::ModType::macro) { // issue #441
        using engine::MacroSetting;
        const auto get = [&](MacroSetting k) { return s.values[static_cast<std::size_t>(k)]; };
        const auto d = engine::default_modulator_settings(engine::ModType::macro);
        const auto name = [](float v, std::size_t offset) {
            return macro_input_names[std::min<std::size_t>(static_cast<std::size_t>(std::max(v, 0.0f)) + offset,
                                                           macro_input_names.size() - 1)];
        };
        if (get(MacroSetting::a) != 0.0f) {
            o->setProperty("a", name(get(MacroSetting::a), 1));
        }
        if (get(MacroSetting::a_inv) != 0.0f) {
            o->setProperty("a_inv", true);
        }
        if (get(MacroSetting::op) != d.values[static_cast<std::size_t>(MacroSetting::op)]) {
            o->setProperty("op", enum_name(static_cast<engine::MacroOp>(get(MacroSetting::op)), macro_op_names));
        }
        if (get(MacroSetting::b) != 0.0f) {
            o->setProperty("b", name(get(MacroSetting::b), 0));
        }
        if (get(MacroSetting::b_inv) != 0.0f) {
            o->setProperty("b_inv", true);
        }
    }
    auto* gate = object();
    o->setProperty("gate", juce::var(gate));
    gate->setProperty("on", s.values[static_cast<std::size_t>(engine::GateSetting::on)] != 0.0f);
    for (std::size_t i = 0; i < gate_keys.size(); ++i) {
        gate->setProperty(gate_keys[i],
                          static_cast<double>(s.values[static_cast<std::size_t>(engine::GateSetting::low) + i]));
    }
    return keep;
}

void modulator_from_json(const juce::var& v, engine::ModulatorSettings& s)
{
    s = engine::ModulatorSettings{};
    if (!v.isObject()) {
        return; // empty
    }
    const engine::ModType type = enum_or(v, "type", mod_type_names, engine::ModType::none);
    if (type == engine::ModType::none) {
        return; // a type this build doesn't know: empty
    }
    s = engine::default_modulator_settings(type);
    s.on = bool_or(v, "on", s.on);
    const auto keys = mod_setting_keys(type);
    for (std::size_t i = 0; i < keys.size(); ++i) {
        s.values[i] = is_note_track_key(keys[i]) ? note_track_or(v, keys[i], s.values[i])
                                                 : float_or(v, keys[i], s.values[i]);
    }
    if (type == engine::ModType::step) {
        std::array<float, engine::step_max_count> steps{};
        for (std::size_t i = 0; i < steps.size(); ++i) {
            steps[i] = s.values[engine::step_value_setting(i)];
        }
        param_list_from_json(v["steps"], steps);
        for (std::size_t i = 0; i < steps.size(); ++i) {
            s.values[engine::step_value_setting(i)] = steps[i];
        }
        const auto feel = static_cast<std::size_t>(engine::StepSetting::feel);
        s.values[feel] = float_or(v, "feel", s.values[feel]); // absent (before issue #285): straight
    }
    if (type == engine::ModType::macro) { // issue #441: absent (an older set): the defaults
        using engine::MacroSetting;
        const auto input = [&](const char* key, std::size_t offset, float fallback) {
            const auto i = enum_or(v, key, macro_input_names, macro_input_names.size());
            return i >= offset && i < macro_input_names.size() ? static_cast<float>(i - offset) : fallback;
        };
        float& a = s.values[static_cast<std::size_t>(MacroSetting::a)];
        float& b = s.values[static_cast<std::size_t>(MacroSetting::b)];
        float& op = s.values[static_cast<std::size_t>(MacroSetting::op)];
        a = input("a", 1, a);
        b = input("b", 0, b);
        op = static_cast<float>(enum_or(v, "op", macro_op_names, static_cast<engine::MacroOp>(op)));
        s.values[static_cast<std::size_t>(MacroSetting::a_inv)] = bool_or(v, "a_inv", false) ? 1.0f : 0.0f;
        s.values[static_cast<std::size_t>(MacroSetting::b_inv)] = bool_or(v, "b_inv", false) ? 1.0f : 0.0f;
    }
    if (const juce::var& gate = v["gate"]; gate.isObject()) { // absent (before issue #298): OFF
        s.values[static_cast<std::size_t>(engine::GateSetting::on)] = bool_or(gate, "on", false) ? 1.0f : 0.0f;
        for (std::size_t i = 0; i < gate_keys.size(); ++i) {
            float& x = s.values[static_cast<std::size_t>(engine::GateSetting::low) + i];
            x = float_or(gate, gate_keys[i], x);
        }
    }
}

// A target by what it is, never by its place in the registry (ModParamIndex):
//   sound/<track>/<SoundParam>             channel/<track>/<ChannelParam>
//   track_fx/<track>/<slot>/p<n> | mix     midi_fx/<track>/<slot>/p<n>
//   track_comp/<track>/<comp key>
//   (before ADR 0245 also channel/<track>/send_a | send_b and returns/...:
//   dropped on read, issue #221)
//   master/comp/<comp key>   master/limit/<limit key>   master/level_db
//   modulator/<m>/p<n>
// Tracks, slots, modulators and p<n> count from 1. TRACK FX, MIDI FX and a
// modulator's settings are by index: what an index means is the type's in
// the slot, and the address keeps it when the type changes (ADR 0143, 0145).
constexpr std::array<const char*, engine::sound_param_count> sound_param_keys{
    "cutoff",         "resonance",    "filter_env",     "attack",         "decay",
    "sustain",        "release",      "balance",        "b_offset",       "filter_attack",
    "filter_decay",   "filter_sustain", "filter_release", "filter_vel",     "a_oct",
    "a_cents",        "b_oct",        "b_cents",
    // FM (issue #170, ADR 0192)
    "fm_ratio",       "fm_fine",      "fm_amount",      "fm_feedback",    "fm_attack",
    "fm_decay",       "fm_sustain",   "fm_release",     "fm_vel",
    "vari", // issue #296
    "pitch_env",      "pitch_decay", // issue #333 (ADR 0367)
    "speech_words",   "speech_direction"}; // issue #423 (ADR 0434)
constexpr std::array<const char*, engine::channel_param_count> channel_param_keys{"level", "pan"};
constexpr std::array<const char*, engine::mod_domain_count> mod_domain_names{
    "sound", "midi_fx", "track_fx", "channel", "track_comp", "master", "modulator"};
static_assert(static_cast<int>(engine::SoundParam::vari) == 27 &&
              static_cast<int>(engine::SoundParam::pitch_decay) == 29 &&
              static_cast<int>(engine::SoundParam::speech_direction) == 31 && static_cast<int>(engine::ChannelParam::pan) == 1 &&
              static_cast<int>(engine::ModDomain::modulator) == 6);

template <std::size_t N>
std::string key_of(const std::array<const char*, N>& keys, std::size_t i)
{
    return i < N ? keys[i] : "?";
}

std::string target_name(const engine::ModAddress& a)
{
    using D = engine::ModDomain;
    const auto n = [](std::size_t i) { return std::to_string(i + 1); };
    const std::string domain = enum_name(a.domain, mod_domain_names);
    switch (a.domain) {
    case D::sound: return domain + "/" + n(a.track) + "/" + key_of(sound_param_keys, a.param);
    case D::channel: return domain + "/" + n(a.track) + "/" + key_of(channel_param_keys, a.param);
    case D::track_fx:
        return domain + "/" + n(a.track) + "/" + n(a.slot) + "/" +
               (a.param == engine::track_fx_mix_param ? std::string("mix") : "p" + n(a.param));
    case D::midi_fx: return domain + "/" + n(a.track) + "/" + n(a.slot) + "/p" + n(a.param);
    case D::track_comp: return domain + "/" + n(a.track) + "/" + key_of(comp_keys, a.param);
    case D::master:
        if (a.slot == engine::master_level_slot) {
            return domain + "/level_db";
        }
        return domain + (a.slot == engine::master_comp_slot ? "/comp/" + key_of(comp_keys, a.param)
                                                            : "/limit/" + key_of(limit_keys, a.param));
    case D::modulator: return domain + "/" + n(a.slot) + "/p" + n(a.param);
    }
    return "?";
}

// A number from 1 ("3") up to `count`, as its index from 0; nullopt for
// anything else.
std::optional<std::size_t> index_of_name(const juce::String& s, std::size_t count)
{
    if (s.isEmpty() || s.length() > 4 || !s.containsOnly("0123456789")) {
        return std::nullopt;
    }
    const int v = s.getIntValue();
    if (v < 1 || static_cast<std::size_t>(v) > count) {
        return std::nullopt;
    }
    return static_cast<std::size_t>(v - 1);
}

template <std::size_t N>
std::optional<std::size_t> key_index(const juce::String& s, const std::array<const char*, N>& keys)
{
    for (std::size_t i = 0; i < N; ++i) {
        if (s == keys[i]) {
            return i;
        }
    }
    return std::nullopt;
}

// "p<n>" as its index from 0.
std::optional<std::size_t> p_index(const juce::String& s, std::size_t count)
{
    return s.startsWith("p") ? index_of_name(s.substring(1), count) : std::nullopt;
}

// A target from its name; nullopt for one that doesn't name a parameter.
std::optional<engine::ModAddress> target_of_name(const juce::String& name)
{
    using D = engine::ModDomain;
    juce::StringArray parts;
    parts.addTokens(name, "/", "");
    const auto domain = key_index(parts[0], mod_domain_names);
    if (!domain) {
        return std::nullopt;
    }
    engine::ModAddress a;
    a.domain = static_cast<D>(*domain);
    std::optional<std::size_t> track = 0;
    std::optional<std::size_t> slot = 0;
    std::optional<std::size_t> param;
    const int size = parts.size();
    switch (a.domain) {
    case D::sound:
    case D::channel:
    case D::track_comp:
        if (size != 3) {
            return std::nullopt;
        }
        track = index_of_name(parts[1], engine::set_tracks_max);
        param = a.domain == D::sound     ? key_index(parts[2], sound_param_keys)
                : a.domain == D::channel ? key_index(parts[2], channel_param_keys)
                                         : key_index(parts[2], comp_keys);
        if (a.domain == D::sound && param) {
            slot = engine::sound_param_slot(static_cast<engine::SoundParam>(*param));
        }
        break;
    case D::track_fx:
    case D::midi_fx: {
        if (size != 4) {
            return std::nullopt;
        }
        const bool fx = a.domain == D::track_fx;
        track = index_of_name(parts[1], engine::set_tracks_max);
        slot = index_of_name(parts[2], fx ? engine::track_fx_mod_slots : engine::midi_fx_mod_slots);
        param = fx && parts[3] == "mix" ? std::optional<std::size_t>(engine::track_fx_mix_param)
                                        : p_index(parts[3], fx ? engine::track_fx_mix_param : engine::midi_fx_mod_params);
        break;
    }
    case D::master:
        if (size == 2 && parts[1] == "level_db") {
            slot = engine::master_level_slot;
            param = 0;
        } else if (size == 3 && parts[1] == "comp") {
            slot = engine::master_comp_slot;
            param = key_index(parts[2], comp_keys);
        } else if (size == 3 && parts[1] == "limit") {
            slot = engine::master_limit_slot;
            param = key_index(parts[2], limit_keys);
        }
        break;
    case D::modulator:
        if (size != 3) {
            return std::nullopt;
        }
        slot = index_of_name(parts[1], engine::modulator_count);
        param = p_index(parts[2], engine::mod_setting_count);
        break;
    }
    if (!track || !slot || !param) {
        return std::nullopt;
    }
    a.track = static_cast<std::uint8_t>(*track);
    a.slot = static_cast<std::uint8_t>(*slot);
    a.param = static_cast<std::uint8_t>(*param);
    if (engine::mod_param_spec(a) == nullptr) {
        return std::nullopt; // a choice or a switch: not a target
    }
    return a;
}

constexpr std::array<const char*, 2> polarity_names{"bi", "uni"};
static_assert(static_cast<int>(engine::ModPolarity::uni) == 1);

juce::var assignment_to_json(const engine::ModAssignment& a)
{
    auto* o = object();
    const juce::var keep(o);
    o->setProperty("modulator", static_cast<int>(a.modulator) + 1);
    o->setProperty("target", juce::String(target_name(a.target)));
    o->setProperty("sel", a.follow_selected);
    o->setProperty("from", static_cast<double>(a.from));
    o->setProperty("to", static_cast<double>(a.to));
    return keep;
}

// False for one to drop: no modulator, or a target name that doesn't resolve.
bool assignment_from_json(const juce::var& v, engine::ModAssignment& a)
{
    if (!v.isObject() || !v["target"].isString()) {
        return false;
    }
    const auto m = int_or(v, "modulator", 0);
    const auto target = target_of_name(v["target"].toString());
    if (m < 1 || m > static_cast<std::int64_t>(engine::modulator_count) || !target) {
        return false;
    }
    a.modulator = static_cast<std::uint8_t>(m - 1);
    a.target = *target;
    a.follow_selected = bool_or(v, "sel", false);
    if (v.hasProperty("from") || v.hasProperty("to")) { // ADR 0188
        a.from = float_or(v, "from", 0.0f);
        a.to = float_or(v, "to", 0.0f);
    } else { // before ADR 0188: a depth and a polarity
        const auto range = engine::mod_range_of(float_or(v, "depth", 0.25f),
                                                enum_or(v, "polarity", polarity_names, engine::ModPolarity::uni));
        a.from = range.from;
        a.to = range.to;
    }
    return true;
}

// Issue #359 (ADR 0381): the top of the master level's range, in dB, that
// the assignments on it are shares of.
constexpr const char* master_top_key = "master_level_top_db";

bool targets_master_level(const engine::SetModulators& m)
{
    return std::any_of(m.assignments.begin(), m.assignments.end(),
                       [](const engine::ModAssignment& a) { return engine::is_master_level(a.target); });
}

juce::var modulators_to_json(const engine::SetModulators& m)
{
    auto* o = object();
    const juce::var keep(o);
    juce::Array<juce::var> slots;
    for (std::size_t i = 0; i < engine::modulator_count; ++i) {
        const engine::ModulatorSettings& s = m.slots[i];
        juce::var slot = modulator_to_json(s);
        if (s.type == engine::ModType::scene) {
            // Issue #258 (ADR 0303): the set scenes' values, by scene id.
            juce::Array<juce::var> values;
            for (const engine::ModSceneValue& v : m.scene_values[i]) {
                auto* e = object();
                const juce::var keep_value(e);
                e->setProperty("scene", static_cast<juce::int64>(v.scene));
                e->setProperty("value", static_cast<double>(v.value));
                values.add(keep_value);
            }
            slot.getDynamicObject()->setProperty("scene_values", values);
        }
        slots.add(slot);
    }
    o->setProperty("slots", slots);
    juce::Array<juce::var> list;
    for (const auto& a : m.assignments) {
        list.add(assignment_to_json(a));
    }
    o->setProperty("assignments", list);
    if (targets_master_level(m)) { // issue #359 (ADR 0381): the range FROM / TO are shares of
        o->setProperty(master_top_key, m.old_master_range ? 0 : static_cast<int>(engine::master_level_max_db));
    }
    return keep;
}

void modulators_from_json(const juce::var& o, engine::SetModulators& m)
{
    if (!o.isObject()) {
        return;
    }
    if (const auto* slots = o["slots"].getArray()) {
        for (std::size_t i = 0; i < engine::modulator_count && i < static_cast<std::size_t>(slots->size()); ++i) {
            const juce::var& slot = (*slots)[static_cast<int>(i)];
            modulator_from_json(slot, m.slots[i]);
            const auto* values = m.slots[i].type == engine::ModType::scene ? slot["scene_values"].getArray() : nullptr;
            if (values == nullptr) {
                continue; // absent: every scene unset
            }
            // Issue #258 (ADR 0303); one without a scene id is dropped by the clamp.
            const auto n = std::min<std::size_t>(static_cast<std::size_t>(values->size()), engine::set_scenes_max * 2);
            for (std::size_t j = 0; j < n; ++j) {
                const juce::var& v = (*values)[static_cast<int>(j)];
                if (!v.isObject()) {
                    continue;
                }
                m.scene_values[i].push_back(
                    {id_or_zero(v, "scene"), float_or(v, "value", std::numeric_limits<float>::quiet_NaN())});
            }
        }
    }
    if (const auto* list = o["assignments"].getArray()) {
        const auto n = std::min<std::size_t>(static_cast<std::size_t>(list->size()), engine::mod_assignment_capacity * 2);
        m.assignments.reserve(n);
        for (std::size_t i = 0; i < n; ++i) {
            engine::ModAssignment a;
            if (assignment_from_json((*list)[static_cast<int>(i)], a)) {
                m.assignments.push_back(a);
            }
        }
    }
    // Without the mark: a set from before ADR 0372, whose range ended at 0 dB.
    m.old_master_range = targets_master_level(m) && !(float_or(o, master_top_key, 0.0f) > 0.0f);
}

// ---- set.json's text -------------------------------------------------------------
//
// Written here rather than with juce::JSON::toString so that every double
// reads back exactly: JUCE writes a fixed number of decimal places, and its
// reader keeps 18 digits counting the zeros after the point, so 0.0021 (as
// 0.00209999999999999987) came back one bit off. A number goes out in its
// shortest exact form (std::to_chars), or in scientific notation when JUCE's
// reader wouldn't get that back exactly.

std::string number_text(double d)
{
    if (!std::isfinite(d)) {
        return "null"; // as JUCE writes it; read back as the field's default
    }
    char buffer[64];
    const auto plain = std::to_chars(buffer, buffer + sizeof(buffer), d);
    std::string text(buffer, plain.ptr);
    if (juce::String(text).getDoubleValue() == d) {
        return text;
    }
    const auto sci = std::to_chars(buffer, buffer + sizeof(buffer), d, std::chars_format::scientific);
    return std::string(buffer, sci.ptr);
}

bool is_flat(const juce::Array<juce::var>& list)
{
    return !list.isEmpty() && std::all_of(list.begin(), list.end(), [](const juce::var& x) {
        return x.isVoid() || x.isUndefined() || x.isBool() || is_number(x);
    });
}

void write_json(std::string& out, const juce::var& v, int depth)
{
    const auto newline = [&](int d) {
        out += '\n';
        out.append(static_cast<std::size_t>(d) * 2, ' ');
    };
    if (v.isVoid() || v.isUndefined()) {
        out += "null";
    } else if (v.isBool()) {
        out += static_cast<bool>(v) ? "true" : "false";
    } else if (v.isInt() || v.isInt64()) {
        out += std::to_string(static_cast<juce::int64>(v));
    } else if (v.isDouble()) {
        out += number_text(static_cast<double>(v));
    } else if (v.isString()) {
        out += juce::JSON::toString(v).toStdString(); // quoted and escaped
    } else if (const auto* list = v.getArray(); list != nullptr && is_flat(*list)) {
        // Numbers, bools and nulls only (a note, slots, parameters): one line.
        out += '[';
        for (int i = 0; i < list->size(); ++i) {
            out += i == 0 ? "" : ", ";
            write_json(out, (*list)[i], depth + 1);
        }
        out += ']';
    } else if (list != nullptr) {
        out += '[';
        for (int i = 0; i < list->size(); ++i) {
            out += i == 0 ? "" : ",";
            newline(depth + 1);
            write_json(out, (*list)[i], depth + 1);
        }
        if (!list->isEmpty()) {
            newline(depth);
        }
        out += ']';
    } else if (const auto* object = v.getDynamicObject()) {
        out += '{';
        const auto& properties = object->getProperties();
        for (int i = 0; i < properties.size(); ++i) {
            out += i == 0 ? "" : ",";
            newline(depth + 1);
            out += juce::JSON::toString(juce::var(properties.getName(i).toString())).toStdString();
            out += ": ";
            write_json(out, properties.getValueAt(i), depth + 1);
        }
        if (!properties.isEmpty()) {
            newline(depth);
        }
        out += '}';
    } else {
        out += "null";
    }
}

// ---- the TRACKS row (issue #140) ------------------------------------------------

juce::var row_to_json(const engine::SetRow& r)
{
    auto* o = object();
    const juce::var keep(o);
    juce::Array<juce::var> list;
    for (const auto& t : r.tracks) {
        auto* e = object();
        const juce::var entry(e);
        e->setProperty("track", static_cast<juce::int64>(t.track) + 1);
        e->setProperty("name", juce::String::fromUTF8(t.name.c_str()));
        e->setProperty("colour", static_cast<juce::int64>(t.colour));
        list.add(entry);
    }
    o->setProperty("tracks", list);
    return keep;
}

void row_from_json(const juce::var& o, engine::SetRow& r)
{
    if (!o.isObject()) {
        return; // absent: the app works the row out
    }
    r.present = true;
    const auto* list = o["tracks"].getArray();
    if (list == nullptr) {
        return;
    }
    for (const auto& v : *list) {
        // An entry without a track number in range is skipped.
        if (!v.isObject() || !is_number(v["track"])) {
            continue;
        }
        const std::uint32_t track = whole_in(v["track"], 0, static_cast<std::int64_t>(engine::set_tracks_max) + 1, 0);
        if (track < 1 || track > engine::set_tracks_max) {
            continue;
        }
        engine::SetRowTrack t;
        t.track = track - 1;
        if (v["name"].isString()) {
            t.name = v["name"].toString().toStdString();
        }
        t.colour = whole_in(v["colour"], 0, 255, 0);
        r.tracks.push_back(std::move(t));
        if (r.tracks.size() >= engine::set_tracks_max * 2) {
            break;
        }
    }
}

// ---- MASTER's spectrum overlay (issue #226) ---------------------------------------

juce::var spectrum_to_json(const engine::SetSpectrum& s)
{
    auto* o = object();
    const juce::var keep(o);
    juce::Array<juce::var> list;
    for (const auto t : s.overlay) {
        list.add(static_cast<juce::int64>(t) + 1);
    }
    o->setProperty("overlay", list);
    return keep;
}

void spectrum_from_json(const juce::var& o, engine::SetSpectrum& s)
{
    if (!o.isObject()) {
        return; // absent (a set before issue #226): no overlay
    }
    const auto* list = o["overlay"].getArray();
    if (list == nullptr) {
        return;
    }
    for (const auto& v : *list) {
        // A track number out of range is skipped (repeats: clamp_set_state).
        if (!is_number(v)) {
            continue;
        }
        const std::uint32_t track = whole_in(v, 0, static_cast<std::int64_t>(engine::set_tracks_max) + 1, 0);
        if (track >= 1 && track <= engine::set_tracks_max) {
            s.overlay.push_back(track - 1);
        }
        if (s.overlay.size() >= engine::set_spectrum_overlay_max * 4) {
            break;
        }
    }
}

std::string json_text(const engine::SetState& state, const std::vector<NamedSample>& names)
{
    auto* root = new juce::DynamicObject();
    const juce::var keep(root);
    root->setProperty("format", engine::set_format);
    root->setProperty("app", "pun.ktu.red.3");
    root->setProperty("transport", transport_to_json(state.transport));
    root->setProperty("samples", samples_to_json(names));
    root->setProperty("tracks", tracks_to_json(state.tracks, names));
    root->setProperty("channels", channels_to_json(state.channels));
    root->setProperty("master", master_to_json(state.master));
    root->setProperty("clips", list_to_json(state.clips, clip_to_json));
    root->setProperty("scenes", list_to_json(state.scenes, scene_to_json));
    root->setProperty("chain", chain_to_json(state.chain));
    root->setProperty("modulators", modulators_to_json(state.modulators));
    if (state.row.present) {
        root->setProperty("row", row_to_json(state.row));
    }
    if (!state.spectrum.overlay.empty()) {
        root->setProperty("spectrum", spectrum_to_json(state.spectrum));
    }
    std::string out;
    write_json(out, keep, 0);
    out += '\n';
    return out;
}

// sound.json's text (issue #194): one track's sections of set.json, with its
// kind. `one` holds one track and one channel (or none).
std::string sound_json_text(const engine::SetState& one, const std::vector<NamedSample>& names)
{
    auto* root = new juce::DynamicObject();
    const juce::var keep(root);
    root->setProperty("format", engine::sound_format);
    root->setProperty("kind", "sound");
    root->setProperty("app", "pun.ktu.red.3");
    root->setProperty("samples", samples_to_json(names));
    root->setProperty("tracks", tracks_to_json(one.tracks, names));
    root->setProperty("channels", channels_to_json(one.channels));
    root->setProperty("modulators", modulators_to_json(one.modulators));
    std::string out;
    write_json(out, keep, 0);
    out += '\n';
    return out;
}

// A saved sound's state as written: its first track and channel, its modulators.
engine::SetState sound_part(const engine::SetState& sound)
{
    engine::SetState one;
    if (!sound.tracks.empty()) {
        one.tracks.push_back(sound.tracks.front());
    }
    if (!sound.channels.empty()) {
        one.channels.push_back(sound.channels.front());
    }
    one.modulators = sound.modulators;
    return one;
}

// Issue #200 (the fuzz test): JUCE's JSON reader goes one call deeper per
// level of nesting, so a file nested a hundred thousand deep ran it out of
// stack. Our files nest 7 deep; deeper than this is refused unread.
constexpr int json_depth_max = 64;

bool nested_too_deep(std::string_view json)
{
    int depth = 0;
    bool in_string = false;
    bool escaped = false;
    for (const char c : json) {
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_string = false;
            }
        } else if (c == '"') {
            in_string = true;
        } else if (c == '[' || c == '{') {
            if (++depth > json_depth_max) {
                return true;
            }
        } else if (c == ']' || c == '}') {
            --depth;
        }
    }
    return false;
}

// JSON text as JUCE's var; false when it isn't JSON (or nests too deep).
bool parse_text(std::string_view json, juce::var& root)
{
    if (json.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) || nested_too_deep(json)) {
        return false;
    }
    const auto text = juce::String::fromUTF8(json.data(), static_cast<int>(json.size()));
    return juce::JSON::parse(text, root).wasOk();
}

// set.json's state, unclamped and without samples (`refs` gets the sounds'
// sample names, `samples` the "samples" list). With `kind` (a saved sound's
// "sound"), a file of another kind is refused.
SetReadResult parse_json(std::string_view json, std::vector<SampleRef>* refs, juce::var* samples,
                         std::string_view kind = {})
{
    try {
        juce::var root;
        if (!parse_text(json, root) || !root.isObject()) {
            return failed_read(set_reason::broken_json);
        }
        const juce::var& format = root["format"];
        if (!is_number(format)) {
            return failed_read(set_reason::broken_json);
        }
        const double f = static_cast<double>(format);
        if (f > static_cast<double>(engine::set_format)) {
            return failed_read(set_reason::newer_version);
        }
        if (!(f >= 1.0)) {
            return failed_read(set_reason::broken_json);
        }
        if (!kind.empty()) {
            const juce::var& k = root["kind"];
            if (!k.isString() || k.toString().toStdString() != kind) {
                return failed_read(set_reason::not_a_sound);
            }
        }
        // Format 1 is the only one so far: older formats migrate here later.
        engine::SetState state;
        transport_from_json(section(root, "transport"), state.transport);
        tracks_from_json(root["tracks"], state.tracks, refs);
        LegacySendsAndReturns legacy; // issue #221: an old set's sends and returns, for #222
        channels_from_json(root["channels"], state.channels, legacy);
        returns_from_json(root["returns"], legacy);
        master_from_json(section(root, "master"), state.master);
        list_from_json(root["clips"], state.clips, engine::set_clips_max * 2, clip_from_json);
        list_from_json(root["scenes"], state.scenes, engine::set_scenes_max * 2, scene_from_json);
        chain_from_json(section(root, "chain"), state.chain);
        modulators_from_json(section(root, "modulators"), state.modulators);
        row_from_json(root["row"], state.row);
        spectrum_from_json(root["spectrum"], state.spectrum);
        if (samples != nullptr) {
            *samples = root["samples"];
        }
        SetReadResult r;
        r.state = std::move(state);
        r.legacy = std::move(legacy);
        return r;
    } catch (...) {
        return failed_read(set_reason::broken_json);
    }
}

// ---- 3.0.1 sends into slots (issue #222, ADR 0245) ---------------------------

// `v` within [lo, hi]; not a number: `def`.
float legacy_clamp(float v, float lo, float hi, float def) noexcept
{
    return std::isnan(v) ? def : std::clamp(v, lo, hi);
}

// A choice: rounded within [0, hi].
int legacy_choice(float v, int hi, int def) noexcept
{
    return std::isnan(v) ? def : static_cast<int>(std::lround(std::clamp(v, 0.0f, static_cast<float>(hi))));
}

// The return DELAY's settings (the old DelayParam's order: time_mode,
// division, feel, free_ms, feedback, hp_hz, lp_hz, mix, ping_pong,
// tail_on_stop) as a DELAY slot's parameters.
engine::SetFxSlot legacy_delay_slot(const LegacyReturns& r, float mix)
{
    using D = engine::DelayEffect;
    const auto& d = r.delay;
    engine::SetFxSlot s;
    s.type = engine::EffectType::delay;
    s.mix = mix;
    s.params = engine::default_effect_params(s.type).values;
    s.params[D::time_mode] = static_cast<float>(legacy_choice(d[0], 1, 0));
    const int division = legacy_choice(d[1], 4, 2); // 1/2 .. 1/32
    const int feel = legacy_choice(d[2], 2, 2);     // straight, T, D
    s.params[D::rate] = static_cast<float>(division * 3 + feel);
    s.params[D::free_ms] = legacy_clamp(d[3], D::min_ms, D::max_ms, D::default_ms);
    s.params[D::feedback] = legacy_clamp(d[4], 0.0f, D::max_feedback, D::default_feedback);
    s.params[D::hp_hz] = legacy_clamp(d[5], D::min_hz, D::max_hz, D::default_hp_hz);
    s.params[D::lp_hz] = legacy_clamp(d[6], D::min_hz, D::max_hz, D::default_lp_hz);
    s.params[D::ping_pong] = static_cast<float>(legacy_choice(d[8], 1, 0));
    s.params[D::tail_on_stop] = static_cast<float>(legacy_choice(d[9], 1, 1));
    return s;
}

// The return REVERB's settings (ReverbParam's order) as a REVERB slot's.
engine::SetFxSlot legacy_reverb_slot(const LegacyReturns& r, float mix)
{
    engine::SetFxSlot s;
    s.type = engine::EffectType::reverb;
    s.mix = mix;
    s.params = engine::default_effect_params(s.type).values;
    for (std::size_t i = 0; i < engine::reverb_param_count; ++i) {
        const auto p = static_cast<engine::ReverbParam>(i);
        const engine::ReverbParamInfo& info = engine::reverb_param_info(p);
        const float v = legacy_clamp(r.reverb[i], info.min, info.max, info.def);
        const bool choice = p == engine::ReverbParam::freeze || p == engine::ReverbParam::tail_on_stop;
        s.params[i] = choice ? std::round(v) : v;
    }
    return s;
}

} // namespace

LegacyMigration move_legacy_sends(engine::SetState& state, const LegacySendsAndReturns& legacy)
{
    LegacyMigration m;
    if (!legacy.any_send()) {
        return m;
    }
    const LegacyReturns& r = legacy.returns;
    // Each return's wet: the DELAY's own Mix; the REVERB was 100% wet.
    const std::array<double, 2> wet{legacy_clamp(r.delay[7], 0.0f, 1.0f, 1.0f), 1.0};
    const std::array<bool, 2> on{r.delay_on, r.reverb_on};
    const std::size_t n = std::min(legacy.sends.size(), state.channels.size());
    for (std::size_t t = 0; t < n; ++t) {
        auto& slots = state.channels[t].fx.slots;
        // The first empty slot after the channel's last effect.
        std::size_t next = 0;
        for (std::size_t i = 0; i < slots.size(); ++i) {
            if (slots[i].type != engine::EffectType::none) {
                next = i + 1;
            }
        }
        bool moved = false;
        for (std::size_t i = 0; i < 2; ++i) {
            const LegacySend& send = legacy.sends[t][i];
            if (!(send.amount_db > -std::numeric_limits<float>::infinity())) {
                continue; // off (or not a number)
            }
            if (!on[i]) {
                ++m.off_return; // the return passed it dry: a copy of the track, no effect
                continue;
            }
            // level_gain: the old sends' and Return levels' own scale (-inf..+6 dB).
            const double k = static_cast<double>(engine::level_gain(send.amount_db)) *
                             static_cast<double>(engine::level_gain(r.level_db[i])) * wet[i];
            if (!(k > 0.0)) {
                ++m.silent;
                continue;
            }
            if (next >= slots.size()) {
                ++m.no_room;
                continue;
            }
            const auto mix = static_cast<float>(k / (1.0 + k));
            slots[next++] = i == 0 ? legacy_delay_slot(r, mix) : legacy_reverb_slot(r, mix);
            ++m.moved;
            moved = true;
        }
        if (moved) {
            ++m.tracks;
        }
    }
    return m;
}

std::string legacy_sends_note(const LegacyMigration& m)
{
    std::string text;
    const auto part = [&text](std::size_t count, const char* one, const char* many) {
        if (count == 0) {
            return;
        }
        if (!text.empty()) {
            text += " \xc2\xb7 "; // " · "
        }
        text += std::to_string(count);
        text += count == 1 ? one : many;
    };
    if (m.tracks > 0) {
        text = "SENDS MOVED INTO SLOTS ON " + std::to_string(m.tracks) + (m.tracks == 1 ? " TRACK" : " TRACKS");
    }
    part(m.off_return, " SEND INTO AN OFF RETURN DROPPED", " SENDS INTO AN OFF RETURN DROPPED");
    part(m.silent, " SEND INTO A SILENT RETURN DROPPED", " SENDS INTO A SILENT RETURN DROPPED");
    part(m.no_room, " SEND WITHOUT A FREE SLOT DROPPED", " SENDS WITHOUT A FREE SLOT DROPPED");
    return text;
}

std::string SetFile::to_json(const engine::SetState& state) { return json_text(state, name_samples(state)); }

SetReadResult SetFile::from_json(std::string_view json)
{
    SetReadResult r = parse_json(json, nullptr, nullptr);
    if (r.state) {
        r.migrated = move_legacy_sends(*r.state, r.legacy); // issue #222
        engine::clamp_set_state(*r.state);
    }
    return r;
}

LibraryReadResult SetFile::library_from_json(std::string_view json)
{
    LibraryReadResult r;
    try {
        juce::var root;
        if (!parse_text(json, root) || !root.isObject() || !is_number(root["format"])) {
            r.reason = set_reason::broken_json;
            return r;
        }
        const double f = static_cast<double>(root["format"]);
        if (f > static_cast<double>(engine::set_format)) {
            r.reason = set_reason::newer_version;
            return r;
        }
        if (!(f >= 1.0)) {
            r.reason = set_reason::broken_json;
            return r;
        }
        const auto* list = root["sounds"].getArray();
        if (list == nullptr) {
            r.reason = set_reason::broken_json;
            return r;
        }
        for (const juce::var& v : *list) {
            if (!v.isObject() || !v["name"].isString() || v["name"].toString().trim().isEmpty()) {
                continue;
            }
            LibrarySound s;
            s.name = v["name"].toString().toStdString();
            s.family = v["family"].isString() ? v["family"].toString().toStdString() : std::string();
            s.group = v["group"].isString() ? v["group"].toString().toStdString() : std::string();
            tracks_from_json(v["tracks"], s.state.tracks, nullptr);
            LegacySendsAndReturns ignored; // a library sound has no sends (ADR 0245)
            channels_from_json(v["channels"], s.state.channels, ignored);
            modulators_from_json(v["modulators"], s.state.modulators);
            engine::clamp_set_state(s.state);
            r.sounds.push_back(std::move(s));
        }
    } catch (...) {
        r.sounds.clear();
        r.reason = set_reason::broken_json;
    }
    return r;
}

namespace {

// ---- the zip, written as it goes (issue #200) --------------------------------------

// CRC-32 (the zip's: reflected 0xEDB88320), eight bytes at a time.
struct Crc32Tables {
    std::array<std::array<std::uint32_t, 256>, 8> t{};
    Crc32Tables()
    {
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            }
            t[0][i] = c;
        }
        for (std::size_t s = 1; s < 8; ++s) {
            for (std::uint32_t i = 0; i < 256; ++i) {
                t[s][i] = (t[s - 1][i] >> 8) ^ t[0][t[s - 1][i] & 0xFFu];
            }
        }
    }
};

std::uint32_t crc32_update(std::uint32_t crc, const void* data, std::size_t size)
{
    static const Crc32Tables tables;
    const auto& t = tables.t;
    const auto* p = static_cast<const unsigned char*>(data);
    crc = ~crc;
    while (size >= 8) {
        const std::uint32_t lo = (static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
                                  (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24)) ^
                                 crc;
        crc = t[7][lo & 0xFFu] ^ t[6][(lo >> 8) & 0xFFu] ^ t[5][(lo >> 16) & 0xFFu] ^ t[4][lo >> 24] ^ t[3][p[4]] ^
              t[2][p[5]] ^ t[1][p[6]] ^ t[0][p[7]];
        p += 8;
        size -= 8;
    }
    while (size-- > 0) {
        crc = t[0][(crc ^ *p++) & 0xFFu] ^ (crc >> 8);
    }
    return ~crc;
}

constexpr std::uint64_t zip32_max = 0xFFFFFFFFull;
constexpr std::uint16_t zip_stored = 0;
constexpr std::uint16_t zip_deflated = 8;
constexpr std::uint16_t zip_utf8_names = 1u << 11;
constexpr int local_header_size = 30;
constexpr int local_crc_at = 14; // the CRC, then the two sizes

// A zip written front to back into `out`: each entry's local header, its
// data, and at the end the central directory. A streamed entry's CRC and
// sizes are patched into its header once its data is written (no data
// descriptor; JUCE's reader goes by the central directory anyway).
class ZipStreamWriter {
public:
    struct Written {
        std::string name;
        std::uint16_t method = zip_stored;
        std::uint32_t crc = 0;
        std::uint64_t compressed = 0;
        std::uint64_t size = 0;
        std::uint64_t header_offset = 0;
        std::uint64_t data_offset = 0;
    };

    ZipStreamWriter(juce::FileOutputStream& out, juce::Time time) : out_(out)
    {
        dos_time_ = static_cast<std::uint16_t>((time.getSeconds() / 2) + (time.getMinutes() << 5) + (time.getHours() << 11));
        dos_date_ = static_cast<std::uint16_t>(time.getDayOfMonth() + ((time.getMonth() + 1) << 5) +
                                               (std::max(time.getYear() - 1980, 0) << 9));
    }

    bool too_big() const noexcept { return too_big_; }

    // A whole entry from memory: `data` is what is stored (deflated already
    // for zip_deflated), `size` and `crc` the uncompressed data's.
    bool add(const std::string& name, std::uint16_t method, const void* data, std::size_t stored, std::uint64_t size,
             std::uint32_t crc)
    {
        if (!begin(name, method)) {
            return false;
        }
        if (stored > 0 && !raw(data, stored)) {
            return false;
        }
        current_.crc = crc;
        current_.compressed = stored;
        current_.size = size;
        return finish_entry();
    }

    // A stored entry written in pieces: begin_stored(), then write() (or
    // copy(), with the CRC known) as often as needed, then end_stored().
    bool begin_stored(const std::string& name)
    {
        crc_ = 0;
        return begin(name, zip_stored);
    }
    bool write(const void* data, std::size_t n)
    {
        crc_ = crc32_update(crc_, data, n);
        return raw(data, n);
    }
    bool copy(const void* data, std::size_t n) { return raw(data, n); }
    bool end_stored(std::optional<std::uint32_t> known_crc = std::nullopt)
    {
        current_.crc = known_crc.value_or(crc_);
        current_.compressed = position() - current_.data_offset;
        current_.size = current_.compressed;
        return finish_entry();
    }
    // Drops the entry begun last (a copy that failed half-way): the file is
    // cut back to its header, to be written again.
    bool abandon()
    {
        return out_.setPosition(static_cast<juce::int64>(current_.header_offset)) && out_.truncate().wasOk();
    }

    const Written& last() const noexcept { return entries_.back(); }
    const Written& current() const noexcept { return current_; }

    // The central directory and its end record.
    bool finish()
    {
        const std::uint64_t start = position();
        for (const auto& e : entries_) {
            out_.writeInt(0x02014b50);
            out_.writeShort(20); // made by: 2.0
            write_common(e);
            out_.writeShort(0); // comment length
            out_.writeShort(0); // disk number
            out_.writeShort(0); // internal attributes
            out_.writeInt(0);   // external attributes
            out_.writeInt(static_cast<int>(static_cast<std::uint32_t>(e.header_offset)));
            out_.write(e.name.data(), e.name.size());
        }
        const std::uint64_t end = position();
        if (end > zip32_max || entries_.size() > 0xFFFF) {
            too_big_ = true;
            return false;
        }
        out_.writeInt(0x06054b50);
        out_.writeShort(0);
        out_.writeShort(0);
        out_.writeShort(static_cast<short>(entries_.size()));
        out_.writeShort(static_cast<short>(entries_.size()));
        out_.writeInt(static_cast<int>(static_cast<std::uint32_t>(end - start)));
        out_.writeInt(static_cast<int>(static_cast<std::uint32_t>(start)));
        out_.writeShort(0); // comment length
        return out_.getStatus().wasOk();
    }

private:
    std::uint64_t position() const { return static_cast<std::uint64_t>(out_.getPosition()); }

    bool raw(const void* data, std::size_t n)
    {
        if (position() + n > zip32_max) {
            too_big_ = true;
            return false;
        }
        return out_.write(data, n);
    }

    void write_common(const Written& e)
    {
        out_.writeShort(e.method == zip_deflated ? 20 : 10); // version needed
        out_.writeShort(static_cast<short>(zip_utf8_names));
        out_.writeShort(static_cast<short>(e.method));
        out_.writeShort(static_cast<short>(dos_time_));
        out_.writeShort(static_cast<short>(dos_date_));
        out_.writeInt(static_cast<int>(e.crc));
        out_.writeInt(static_cast<int>(static_cast<std::uint32_t>(e.compressed)));
        out_.writeInt(static_cast<int>(static_cast<std::uint32_t>(e.size)));
        out_.writeShort(static_cast<short>(e.name.size()));
        out_.writeShort(0); // extra field length
    }

    bool begin(const std::string& name, std::uint16_t method)
    {
        current_ = Written{};
        current_.name = name;
        current_.method = method;
        current_.header_offset = position();
        if (current_.header_offset > zip32_max) {
            too_big_ = true;
            return false;
        }
        out_.writeInt(0x04034b50);
        write_common(current_); // CRC and sizes 0 for now
        out_.write(name.data(), name.size());
        current_.data_offset = position();
        return out_.getStatus().wasOk();
    }

    bool finish_entry()
    {
        const std::uint64_t end = position();
        if (end > zip32_max) {
            too_big_ = true;
            return false;
        }
        if (current_.compressed > 0 || current_.crc != 0) {
            // Patched in: the CRC and both sizes.
            if (!out_.setPosition(static_cast<juce::int64>(current_.header_offset + local_crc_at))) {
                return false;
            }
            out_.writeInt(static_cast<int>(current_.crc));
            out_.writeInt(static_cast<int>(static_cast<std::uint32_t>(current_.compressed)));
            out_.writeInt(static_cast<int>(static_cast<std::uint32_t>(current_.size)));
            if (!out_.setPosition(static_cast<juce::int64>(end))) {
                return false;
            }
        }
        entries_.push_back(current_);
        return out_.getStatus().wasOk();
    }

    juce::FileOutputStream& out_;
    std::vector<Written> entries_;
    Written current_;
    std::uint32_t crc_ = 0;
    std::uint16_t dos_time_ = 0;
    std::uint16_t dos_date_ = 0;
    bool too_big_ = false;
};

void put_u32(char* p, std::uint32_t v)
{
    for (int i = 0; i < 4; ++i) {
        p[i] = static_cast<char>((v >> (8 * i)) & 0xFFu);
    }
}

void put_u16(char* p, std::uint16_t v)
{
    p[0] = static_cast<char>(v & 0xFFu);
    p[1] = static_cast<char>(v >> 8);
}

std::uint32_t get_u32(const unsigned char* p)
{
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

// A sample as a 32-bit float WAV (format 3, IEEE float) at its own rate
// and channels, written into the zip's open entry 64K frames at a time.
// `buffer` is reused from sample to sample. The header is byte for byte
// the one JUCE's writer made before (RIFF, WAVE, a 52-byte JUNK pad, a
// 16-byte fmt with the rate cut to a whole number, data), so a set's
// samples are written exactly as they were.
bool write_wav(ZipStreamWriter& zip, const engine::Sample& sample, std::vector<float>& buffer)
{
    const std::uint32_t channels = sample.channel_count();
    const auto frames = static_cast<std::uint64_t>(sample.frames());
    const std::uint64_t data_bytes = frames * channels * sizeof(float);
    if (data_bytes > zip32_max - 256) {
        return false; // over RIFF's 4 GB as well as the zip's
    }
    const double rate = std::clamp(sample.sample_rate(), 1.0, 2.0e9);
    const auto frame_bytes = static_cast<std::uint32_t>(channels * sizeof(float));
    char header[104] = {};
    std::memcpy(header, "RIFF", 4);
    put_u32(header + 4, static_cast<std::uint32_t>(96 + data_bytes));
    std::memcpy(header + 8, "WAVEJUNK", 8);
    put_u32(header + 16, 52); // and 52 zeros
    std::memcpy(header + 72, "fmt ", 4);
    put_u32(header + 76, 16);
    put_u16(header + 80, 3); // IEEE float
    put_u16(header + 82, static_cast<std::uint16_t>(channels));
    put_u32(header + 84, static_cast<std::uint32_t>(static_cast<int>(rate)));
    put_u32(header + 88, static_cast<std::uint32_t>(static_cast<std::int64_t>(static_cast<double>(frame_bytes) * rate)));
    put_u16(header + 92, static_cast<std::uint16_t>(frame_bytes));
    put_u16(header + 94, 32);
    std::memcpy(header + 96, "data", 4);
    put_u32(header + 100, static_cast<std::uint32_t>(data_bytes));
    if (!zip.write(header, sizeof(header))) {
        return false;
    }
    buffer.resize(static_cast<std::size_t>(wav_chunk_frames) * channels);
    const float* left = sample.channel(0);
    const float* right = sample.channel(1);
    for (std::uint64_t at = 0; at < frames; at += wav_chunk_frames) {
        const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(wav_chunk_frames, frames - at));
        if (channels == 2) {
            for (std::size_t i = 0; i < n; ++i) {
                buffer[2 * i] = left[at + i];
                buffer[2 * i + 1] = right[at + i];
            }
        } else {
            std::memcpy(buffer.data(), left + at, n * sizeof(float));
        }
        if (!zip.write(buffer.data(), n * channels * sizeof(float))) {
            return false;
        }
    }
    return true;
}

// The previous file's entry for `sample`, if the cache has one.
const SetWriteCache::Entry* cached_entry(const SetWriteCache& cache, const std::shared_ptr<const engine::Sample>& sample)
{
    for (const auto& e : cache.entries) {
        if (!e.sample.expired() && e.sample.lock() == sample) {
            return &e;
        }
    }
    return nullptr;
}

// Copies a cached sample's stored bytes from the previous file into the
// zip's open entry, after checking its local header there says what the
// cache does. False if anything doesn't match or can't be read.
bool copy_cached(juce::FileInputStream& from, const SetWriteCache::Entry& e, ZipStreamWriter& zip,
                 std::vector<char>& buffer)
{
    unsigned char header[local_header_size];
    if (!from.setPosition(static_cast<juce::int64>(e.header_offset)) ||
        from.read(header, local_header_size) != local_header_size || get_u32(header) != 0x04034b50 ||
        header[8] != 0 || header[9] != 0 || get_u32(header + local_crc_at) != e.crc ||
        get_u32(header + local_crc_at + 4) != e.size || get_u32(header + local_crc_at + 8) != e.size) {
        return false;
    }
    if (!from.setPosition(static_cast<juce::int64>(e.data_offset))) {
        return false;
    }
    buffer.resize(1 << 20);
    for (std::uint64_t left = e.size; left > 0;) {
        const int n = static_cast<int>(std::min<std::uint64_t>(left, buffer.size()));
        if (from.read(buffer.data(), n) != n || !zip.copy(buffer.data(), static_cast<std::size_t>(n))) {
            return false;
        }
        left -= static_cast<std::uint64_t>(n);
    }
    return true;
}

// The cache describes `path` as it is now (the file it last wrote).
bool cache_matches(const SetWriteCache& cache, const fs::path& path)
{
    std::error_code ec;
    if (cache.file.empty() || cache.file != path || !fs::is_regular_file(path, ec)) {
        return false;
    }
    const auto size = fs::file_size(path, ec);
    if (ec || size != cache.file_size) {
        return false;
    }
    const auto time = fs::last_write_time(path, ec);
    return !ec && time == cache.file_time;
}

// A set's or a saved sound's zip: `entry` holding `json` (the text
// `make_json` gives for the samples' names), then samples/ (issue #194: one
// writer for both), each sample streamed in (issue #200).
template <typename MakeJson>
SetWriteResult write_zip(const fs::path& path, const engine::SetState& state, const char* entry, MakeJson make_json,
                         SetWriteCache* cache)
{
    fs::path tmp = path;
    tmp += ".tmp";
    std::error_code ec;
    const auto drop_tmp = [&] {
        std::error_code ignored;
        if (fs::is_regular_file(tmp, ignored)) {
            fs::remove(tmp, ignored);
        }
    };
    try {
        if (path.has_parent_path()) {
            fs::create_directories(path.parent_path(), ec);
            if (ec) {
                return failed_write(set_reason::cant_make_folder);
            }
        }
        drop_tmp(); // a stale one from a crash (FileOutputStream would append)

        const auto names = name_samples(state);
        const std::string json = make_json(state, names);

        // The JSON, deflated in memory (it is small).
        juce::MemoryOutputStream deflated;
        {
            juce::GZIPCompressorOutputStream gz(deflated, json_compression,
                                                juce::GZIPCompressorOutputStream::windowBitsRaw);
            gz.write(json.data(), json.size());
            gz.flush();
        }

        // Only from the file the cache last wrote, as it was then.
        std::unique_ptr<juce::FileInputStream> previous;
        if (cache != nullptr && cache_matches(*cache, path)) {
            previous = std::make_unique<juce::FileInputStream>(to_juce(path));
            if (!previous->openedOk()) {
                previous.reset();
            }
        }

        std::vector<SetWriteCache::Entry> written;
        std::size_t reused = 0;
        bool too_big = false;
        bool ok = false;
        {
            juce::FileOutputStream out(to_juce(tmp));
            if (out.openedOk()) {
                ZipStreamWriter zip(out, juce::Time::getCurrentTime());
                ok = zip.add(entry, zip_deflated, deflated.getData(), deflated.getDataSize(), json.size(),
                             crc32_update(0, json.data(), json.size())) &&
                     zip.add(samples_folder, zip_stored, nullptr, 0, 0, 0); // the samples folder, there even when empty
                std::vector<float> wav_buffer;
                std::vector<char> copy_buffer;
                for (std::size_t i = 0; ok && i < names.size(); ++i) {
                    const auto& n = names[i];
                    const std::string name = (samples_folder + n.name).toStdString();
                    const SetWriteCache::Entry* from = previous ? cached_entry(*cache, n.sample) : nullptr;
                    bool done = false;
                    if (from != nullptr) {
                        done = zip.begin_stored(name) && copy_cached(*previous, *from, zip, copy_buffer) &&
                               zip.end_stored(from->crc);
                        if (done) {
                            ++reused;
                        } else if (zip.too_big() || !zip.abandon()) {
                            ok = false;
                            break;
                        }
                    }
                    if (!done) {
                        done = zip.begin_stored(name) && write_wav(zip, *n.sample, wav_buffer) && zip.end_stored();
                    }
                    if (!done) {
                        ok = false;
                        break;
                    }
                    const auto& w = zip.last();
                    written.push_back({n.sample, w.header_offset, w.data_offset, w.size, w.crc});
                }
                ok = ok && zip.finish();
                too_big = zip.too_big();
                out.flush();
                ok = ok && out.getStatus().wasOk();
            }
        } // closed before the rename: Windows can't replace an open file
        previous.reset();
        if (!ok) {
            drop_tmp();
            return failed_write(too_big ? set_reason::too_big : set_reason::cant_write);
        }

        fs::rename(tmp, path, ec);
        if (ec) {
            drop_tmp();
            return failed_write(set_reason::cant_replace);
        }
        if (cache != nullptr) {
            cache->file = path;
            cache->file_size = fs::file_size(path, ec);
            cache->file_time = fs::last_write_time(path, ec);
            if (ec) {
                cache->file.clear(); // can't tell it again: nothing to reuse next time
            }
            cache->entries = std::move(written);
            cache->reused = reused;
            cache->encoded = names.size() - reused;
        }
        SetWriteResult r;
        r.ok = true;
        return r;
    } catch (...) {
        drop_tmp();
        return failed_write(set_reason::cant_write);
    }
}

// FROM SET (issue #448, ADR 0471): which samples a read decodes. Default:
// all. `tracks` set: only those tracks' (the others' sounds read empty).
// `outline` set: none, and what each sound names is written there.
struct ReadPlan {
    const std::vector<std::size_t>* tracks = nullptr;
    std::vector<std::array<SetSoundAudio, 2>>* outline = nullptr;
};

// What each sound names, from its refs and the "samples" list (no audio).
std::vector<std::array<SetSoundAudio, 2>> sound_audio_of(const std::vector<SampleRef>& refs,
                                                         const juce::var& samples, std::size_t tracks)
{
    std::vector<std::array<SetSoundAudio, 2>> out(tracks);
    const auto infos = refs.empty() ? std::map<juce::String, SampleInfo>{} : sample_infos(samples);
    for (const auto& ref : refs) {
        if (ref.track >= out.size()) {
            continue;
        }
        SetSoundAudio& a = out[ref.track][ref.b ? 1 : 0];
        if (ref.speech) {
            ++a.speech_renders;
        } else if (ref.zone >= 0) {
            ++a.zones;
        } else {
            a.sample = true;
            if (const auto info = infos.find(ref.name); info != infos.end()) {
                a.frames = std::max<std::int64_t>(info->second.frames, 0);
                a.sample_rate = std::isfinite(info->second.sample_rate) && info->second.sample_rate > 0.0
                                    ? info->second.sample_rate
                                    : 0.0;
            }
        }
    }
    return out;
}

// A set's or a saved sound's zip read, once open: `entry`'s JSON (missing:
// `no_entry`; with `kind`, one of another kind is refused), then its
// samples (as `plan` says), clamped.
SetReadResult read_zip_entries(juce::ZipFile& zip, const char* entry_name, std::string_view no_entry,
                               std::string_view kind, const ReadPlan& plan = {})
{
    try {
        if (zip.getNumEntries() == 0) {
            return failed_read(set_reason::not_a_zip);
        }
        const auto* entry = zip.getEntry(entry_name);
        if (entry == nullptr) {
            return failed_read(no_entry);
        }
        std::unique_ptr<juce::InputStream> stream(zip.createStreamForEntry(*entry));
        if (stream == nullptr) {
            return failed_read(set_reason::broken_json);
        }
        // Issue #200: read up to a limit, so a damaged (or hostile) entry
        // can't inflate into gigabytes before the JSON is even looked at.
        constexpr std::size_t json_bytes_max = std::size_t{256} << 20;
        juce::MemoryBlock bytes;
        if (stream->readIntoMemoryBlock(bytes, static_cast<juce::pointer_sized_int>(json_bytes_max + 1)) > json_bytes_max) {
            return failed_read(set_reason::broken_json);
        }
        std::vector<SampleRef> refs;
        juce::var samples;
        SetReadResult r = parse_json(std::string_view(static_cast<const char*>(bytes.getData()), bytes.getSize()),
                                     &refs, &samples, kind);
        if (!r.state) {
            return r;
        }
        r.migrated = move_legacy_sends(*r.state, r.legacy); // issue #222: 3.0.1's sends into slots
        if (plan.outline != nullptr) {
            // Issue #448: nothing decoded; what each sound names, before the
            // clamp empties the sounds without their audio.
            *plan.outline = sound_audio_of(refs, samples, r.state->tracks.size());
            refs.clear();
        } else if (plan.tracks != nullptr) {
            std::erase_if(refs, [&](const SampleRef& ref) {
                return std::find(plan.tracks->begin(), plan.tracks->end(), ref.track) == plan.tracks->end();
            });
        }
        if (auto reason = read_samples(zip, samples, refs, *r.state); !reason.empty()) {
            return failed_read(reason);
        }
        engine::clamp_set_state(*r.state); // with the audio in place
        return r;
    } catch (...) {
        return failed_read(set_reason::not_a_zip);
    }
}

// A zip starts "PK" (a local entry, or the end record of an empty one).
bool starts_as_zip(juce::InputStream& in)
{
    char magic[2] = {};
    return in.read(magic, 2) == 2 && magic[0] == 'P' && magic[1] == 'K';
}

// The same from a file (missing: `not_found`).
SetReadResult read_zip(const fs::path& path, const char* entry_name, std::string_view not_found,
                       std::string_view no_entry, std::string_view kind, const ReadPlan& plan = {})
{
    try {
        std::error_code ec;
        if (!fs::is_regular_file(path, ec)) {
            return failed_read(not_found);
        }
        const juce::File file = to_juce(path);
        {
            juce::FileInputStream in(file);
            if (!in.openedOk() || !starts_as_zip(in)) {
                return failed_read(set_reason::not_a_zip);
            }
        }
        juce::ZipFile zip(file);
        return read_zip_entries(zip, entry_name, no_entry, kind, plan);
    } catch (...) {
        return failed_read(set_reason::not_a_zip);
    }
}

// A saved sound is one track's: a second track or channel (written by hand)
// is not part of it.
void keep_one_track(SetReadResult& r)
{
    if (r.state) {
        r.state->tracks.resize(std::min<std::size_t>(r.state->tracks.size(), 1));
        r.state->channels.resize(std::min<std::size_t>(r.state->channels.size(), 1));
    }
}

} // namespace

namespace detail {

SetReadResult read_sound_from(std::unique_ptr<juce::InputStream> stream)
{
    try {
        if (stream == nullptr || !starts_as_zip(*stream) || !stream->setPosition(0)) {
            return failed_read(set_reason::not_a_zip);
        }
        SetReadResult r;
        {
            juce::ZipFile zip(std::move(stream));
            r = read_zip_entries(zip, sound_json_name, set_reason::no_sound_json, "sound");
        }
        keep_one_track(r);
        return r;
    } catch (...) {
        return failed_read(set_reason::not_a_zip);
    }
}

bool parse_json_text(std::string_view json, juce::var& root)
{
    try {
        return parse_text(json, root);
    } catch (...) {
        return false;
    }
}

} // namespace detail

SetWriteResult SetFile::write(const fs::path& path, const engine::SetState& state, SetWriteCache* cache)
{
    return write_zip(path, state, set_json_name, json_text, cache);
}

SetReadResult SetFile::read(const fs::path& path)
{
    return read_zip(path, set_json_name, set_reason::not_found, set_reason::no_set_json, {});
}

SetOutlineResult SetFile::read_outline(const fs::path& path)
{
    SetOutlineResult out;
    std::vector<std::array<SetSoundAudio, 2>> audio;
    ReadPlan plan;
    plan.outline = &audio;
    SetReadResult r = read_zip(path, set_json_name, set_reason::not_found, set_reason::no_set_json, {}, plan);
    out.reason = std::move(r.reason);
    out.migrated = r.migrated;
    if (r.state) {
        audio.resize(std::max(audio.size(), r.state->tracks.size()));
        out.audio = std::move(audio);
        out.state = std::move(r.state);
    }
    return out;
}

SetReadResult SetFile::read_tracks(const fs::path& path, const std::vector<std::size_t>& tracks)
{
    ReadPlan plan;
    plan.tracks = &tracks;
    return read_zip(path, set_json_name, set_reason::not_found, set_reason::no_set_json, {}, plan);
}

std::string SetFile::sound_to_json(const engine::SetState& sound)
{
    const auto one = sound_part(sound);
    return sound_json_text(one, name_samples(one));
}

SetWriteResult SetFile::write_sound(const fs::path& path, const engine::SetState& sound)
{
    return write_zip(path, sound_part(sound), sound_json_name, sound_json_text, nullptr);
}

SetReadResult SetFile::read_sound(const fs::path& path)
{
    SetReadResult r =
        read_zip(path, sound_json_name, set_reason::sound_not_found, set_reason::no_sound_json, "sound");
    keep_one_track(r);
    return r;
}

} // namespace pun::platform
