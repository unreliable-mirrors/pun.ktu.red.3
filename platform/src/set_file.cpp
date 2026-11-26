#include <pun/platform/set_file.hpp>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

namespace pun::platform {

namespace fs = std::filesystem;

namespace {

constexpr const char* set_json_name = "set.json";
constexpr const char* samples_folder = "samples/";
constexpr int json_compression = 6; // set.json is deflated; the WAVs are stored (0)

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
    for (const auto& track : state.tracks) {
        for (const engine::SetSound* sound : {&track.a, &track.b}) {
            if (sound->audio == nullptr ||
                std::any_of(out.begin(), out.end(), [&](const NamedSample& n) { return n.sample == sound->audio; })) {
                continue;
            }
            out.push_back({sound->audio, juce::String(static_cast<int>(out.size()) + 1).paddedLeft('0', 4) + ".wav"});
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

struct SampleEntry {
    juce::String name;
    juce::MemoryBlock data;
};

constexpr int wav_chunk_frames = 1 << 16;

// The sample as a 32-bit float WAV (JUCE's writer), at its own rate and channels.
juce::MemoryBlock wav_of(const engine::Sample& sample)
{
    juce::MemoryBlock block;
    {
        std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::MemoryOutputStream>(block, false);
        juce::WavAudioFormat wav;
        const auto options = juce::AudioFormatWriterOptions{}
                                 .withSampleRate(sample.sample_rate())
                                 .withNumChannels(static_cast<int>(sample.channel_count()))
                                 .withBitsPerSample(32)
                                 .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint);
        auto writer = wav.createWriterFor(stream, options);
        if (writer == nullptr) {
            throw std::runtime_error("no WAV writer");
        }
        for (std::int64_t at = 0; at < sample.frames(); at += wav_chunk_frames) {
            const int n = static_cast<int>(std::min<std::int64_t>(wav_chunk_frames, sample.frames() - at));
            const float* channels[3] = {sample.channel(0) + at, sample.channel(1) + at, nullptr};
            if (!writer->writeFromFloatArrays(channels, static_cast<int>(sample.channel_count()), n)) {
                throw std::runtime_error("WAV write failed");
            }
        }
    } // the writer finishes the header and lets go of the stream
    return block;
}

// Each sound's audio as a WAV, once per sample.
std::vector<SampleEntry> collect_samples(const std::vector<NamedSample>& names)
{
    std::vector<SampleEntry> out;
    out.reserve(names.size());
    for (const auto& n : names) {
        out.push_back({n.name, wav_of(*n.sample)});
    }
    return out;
}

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
};

// What set.json says of a sample (its "samples" entry), if anything.
struct SampleInfo {
    double sample_rate = 0.0;
    std::int64_t channels = 0;
    std::int64_t frames = -1;
};

SampleInfo sample_info(const juce::var& samples, const juce::String& name)
{
    SampleInfo info;
    if (const auto* list = samples.getArray()) {
        for (const auto& s : *list) {
            if (s.isObject() && s["name"].toString() == name) {
                info.sample_rate = number_or(s, "sample_rate", 0.0);
                info.channels = static_cast<std::int64_t>(number_or(s, "channels", 0.0));
                info.frames = static_cast<std::int64_t>(number_or(s, "frames", -1.0));
            }
        }
    }
    return info;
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
    std::unique_ptr<juce::InputStream> zipped(zip.createStreamForEntry(*entry));
    if (zipped == nullptr) {
        return nullptr;
    }
    juce::MemoryBlock bytes;
    zipped->readIntoMemoryBlock(bytes);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> reader(
        wav.createReaderFor(new juce::MemoryInputStream(bytes, false), true));
    if (reader == nullptr) {
        return nullptr;
    }
    const auto channels = reader->numChannels;
    const auto frames = static_cast<std::int64_t>(reader->lengthInSamples);
    if (channels < 1 || channels > engine::Sample::max_channels || frames < 1 || !(reader->sampleRate > 0.0)) {
        return nullptr;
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
    for (const auto& ref : refs) {
        std::shared_ptr<const engine::Sample> sample;
        for (const auto& d : decoded) {
            if (d.name == ref.name) {
                sample = d.sample;
            }
        }
        if (sample == nullptr) {
            bool missing = false;
            sample = decode_sample(zip, ref.name, sample_info(samples, ref.name), missing);
            if (sample == nullptr) {
                return std::string(missing ? set_reason::missing_sample : set_reason::bad_sample);
            }
            decoded.push_back({sample, ref.name});
        }
        if (ref.track < state.tracks.size()) {
            (ref.b ? state.tracks[ref.track].b : state.tracks[ref.track].a).audio = sample;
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
static_assert(static_cast<int>(engine::TimeMode::seconds) == 2 && static_cast<int>(engine::FilterType::band_pass) == 3 &&
              static_cast<int>(engine::ResamplerKind::sinc) == 1 &&
              static_cast<int>(engine::PlayDirection::ping_pong) == 2 &&
              static_cast<int>(engine::TapeMode::resume) == 1);

juce::DynamicObject* object() { return new juce::DynamicObject(); }

juce::var sound_to_json(const engine::SetSound& s, const std::vector<NamedSample>& names)
{
    auto* o = object();
    const juce::var keep(o);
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
    return keep;
}

void sound_from_json(const juce::var& o, engine::SetSound& s)
{
    if (!o.isObject()) {
        return;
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
    filter->setProperty("resonance", static_cast<double>(t.filter.resonance));
    filter->setProperty("env_octaves", t.filter.env_octaves);
    o->setProperty("filter", juce::var(filter));
    o->setProperty("resampler", enum_name(t.resampler, resamplers));
    o->setProperty("may_play_uncached", t.may_play_uncached);
    o->setProperty("direction", enum_name(t.direction, directions));
    auto* tape = object();
    tape->setProperty("on", t.tape.on);
    tape->setProperty("length_seconds", t.tape.length_seconds);
    tape->setProperty("rewind_seconds", t.tape.rewind_seconds);
    tape->setProperty("mode", enum_name(t.tape.mode, tape_modes));
    o->setProperty("tape", juce::var(tape));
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
    }
    if (const juce::var& amp = o["amp"]; amp.isObject()) {
        t.amp.attack_seconds = number_or(amp, "attack_seconds", t.amp.attack_seconds);
        t.amp.decay_seconds = number_or(amp, "decay_seconds", t.amp.decay_seconds);
        t.amp.sustain_level = static_cast<float>(number_or(amp, "sustain_level", t.amp.sustain_level));
        t.amp.release_seconds = number_or(amp, "release_seconds", t.amp.release_seconds);
    }
    if (const juce::var& filter = o["filter"]; filter.isObject()) {
        t.filter.type = enum_or(filter, "type", filter_types, t.filter.type);
        t.filter.cutoff_hz = number_or(filter, "cutoff_hz", t.filter.cutoff_hz);
        t.filter.resonance = static_cast<float>(number_or(filter, "resonance", t.filter.resonance));
        t.filter.env_octaves = number_or(filter, "env_octaves", t.filter.env_octaves);
    }
    t.resampler = enum_or(o, "resampler", resamplers, t.resampler);
    t.may_play_uncached = bool_or(o, "may_play_uncached", t.may_play_uncached);
    t.direction = enum_or(o, "direction", directions, t.direction);
    if (const juce::var& tape = o["tape"]; tape.isObject()) {
        t.tape.on = bool_or(tape, "on", t.tape.on);
        t.tape.length_seconds = number_or(tape, "length_seconds", t.tape.length_seconds);
        t.tape.rewind_seconds = number_or(tape, "rewind_seconds", t.tape.rewind_seconds);
        t.tape.mode = enum_or(tape, "mode", tape_modes, t.tape.mode);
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

// By CompParam, DelayParam, ReverbParam, LimitParam.
constexpr std::array<const char*, engine::comp_param_count> comp_keys{"threshold_db", "ratio",   "attack_ms",
                                                                      "release_ms",   "makeup_db", "knee_db"};
constexpr std::array<const char*, engine::delay_param_count> delay_keys{
    "time_mode", "division", "feel", "free_ms", "feedback", "hp_hz", "lp_hz", "mix", "ping_pong", "tail_on_stop"};
constexpr std::array<const char*, engine::reverb_param_count> reverb_keys{
    "size", "decay_seconds", "pre_delay_ms", "damp", "width", "freeze", "tail_on_stop"};
constexpr std::array<const char*, engine::limit_param_count> limit_keys{"ceiling_db", "release_ms", "lookahead_ms"};
static_assert(static_cast<int>(engine::CompParam::knee) == 5 && static_cast<int>(engine::DelayParam::tail_on_stop) == 9 &&
              static_cast<int>(engine::ReverbParam::tail_on_stop) == 6 &&
              static_cast<int>(engine::LimitParam::lookahead) == 2);
constexpr std::array<const char*, 2> send_taps{"post", "pre"};
static_assert(static_cast<int>(engine::SendTap::post) == 0 && static_cast<int>(engine::SendTap::pre) == 1);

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
    case T::none: break;
    }
    return "none";
}

engine::EffectType effect_of_key(const juce::String& key)
{
    using T = engine::EffectType;
    for (const T t : {T::pass_through, T::tremolo, T::distortion, T::bitcrusher, T::filter}) {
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
    case T::none: break;
    }
    return "none";
}

engine::MidiFxType midi_effect_of_key(const juce::String& key)
{
    using T = engine::MidiFxType;
    for (const T t : {T::pass_through, T::arp, T::chord, T::offset}) {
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
                s.mix = float_or(v, "mix", s.mix);
                param_list_from_json(v["params"], s.params);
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
    juce::Array<juce::var> sends;
    for (const auto& s : c.sends) {
        auto* send = object();
        send->setProperty("amount_db", db_to_json(s.amount_db));
        send->setProperty("tap", enum_name(s.tap, send_taps));
        sends.add(juce::var(send));
    }
    o->setProperty("sends", sends);
    o->setProperty("comp", comp_to_json(c.comp));
    o->setProperty("fx", fx_to_json(c.fx));
    o->setProperty("midi_fx", midi_fx_to_json(c.midi_fx));
    return keep;
}

void channel_from_json(const juce::var& o, engine::SetChannel& c)
{
    if (!o.isObject()) {
        return;
    }
    c.level_db = db_or(o, "level_db", c.level_db);
    c.pan = float_or(o, "pan", c.pan);
    c.mute = bool_or(o, "mute", c.mute);
    if (const auto* sends = o["sends"].getArray()) {
        for (std::size_t i = 0; i < engine::send_count && i < static_cast<std::size_t>(sends->size()); ++i) {
            const juce::var& s = (*sends)[static_cast<int>(i)];
            if (s.isObject()) {
                c.sends[i].amount_db = db_or(s, "amount_db", c.sends[i].amount_db);
                c.sends[i].tap = enum_or(s, "tap", send_taps, c.sends[i].tap);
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

void channels_from_json(const juce::var& v, std::vector<engine::SetChannel>& channels)
{
    const auto* list = v.getArray();
    if (list == nullptr) {
        return;
    }
    const auto n = std::min<std::size_t>(static_cast<std::size_t>(list->size()), engine::set_tracks_max);
    channels.assign(n, engine::SetChannel{});
    for (std::size_t i = 0; i < n; ++i) {
        channel_from_json((*list)[static_cast<int>(i)], channels[i]);
    }
}

juce::var returns_to_json(const engine::SetReturns& r)
{
    auto* o = object();
    const juce::var keep(o);
    juce::Array<juce::var> levels;
    for (const float db : r.level_db) {
        levels.add(db_to_json(db));
    }
    o->setProperty("level_db", levels);
    auto* delay = object();
    delay->setProperty("on", r.delay_on);
    params_to_json(*delay, r.delay, delay_keys);
    o->setProperty("delay", juce::var(delay));
    auto* reverb = object();
    reverb->setProperty("on", r.reverb_on);
    params_to_json(*reverb, r.reverb, reverb_keys);
    o->setProperty("reverb", juce::var(reverb));
    return keep;
}

void returns_from_json(const juce::var& o, engine::SetReturns& r)
{
    if (!o.isObject()) {
        return;
    }
    if (const auto* levels = o["level_db"].getArray()) {
        for (std::size_t i = 0; i < engine::return_count && i < static_cast<std::size_t>(levels->size()); ++i) {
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
        params_from_json(delay, r.delay, delay_keys);
    }
    if (const juce::var& reverb = o["reverb"]; reverb.isObject()) {
        r.reverb_on = bool_or(reverb, "on", r.reverb_on);
        params_from_json(reverb, r.reverb, reverb_keys);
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

constexpr std::array<const char*, 4> scene_thens{"loop", "next", "go_to", "stop"};
static_assert(static_cast<int>(engine::SceneThen::stop) == 3);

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

juce::var clip_to_json(const engine::SetClip& c)
{
    auto* o = object();
    const juce::var keep(o);
    const engine::ClipContents& k = c.contents;
    o->setProperty("id", static_cast<juce::int64>(c.id));
    o->setProperty("name", juce::String::fromUTF8(k.name.c_str()));
    o->setProperty("bars", static_cast<int>(k.bars));
    o->setProperty("step", step_name(k.step));
    o->setProperty("quantize", quantize_name(k.quantize));
    o->setProperty("linked", c.linked);
    juce::Array<juce::var> rows;
    for (const std::uint8_t r : k.rows) {
        rows.add(static_cast<int>(r));
    }
    o->setProperty("rows", rows);
    juce::Array<juce::var> notes;
    for (const engine::ClipNote& n : k.notes) {
        juce::Array<juce::var> note;
        note.add(static_cast<int>(n.pitch));
        note.add(static_cast<juce::int64>(n.start));
        note.add(static_cast<juce::int64>(n.length));
        note.add(static_cast<int>(n.velocity));
        note.add(n.accent);
        notes.add(note);
    }
    o->setProperty("notes", notes);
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
    k.bars = whole_in(o["bars"], 1, engine::ClipContents::max_bars, k.bars);
    k.step = step_or(o, "step", k.step);
    k.quantize = quantize_or(o, "quantize", k.quantize);
    c.linked = bool_or(o, "linked", c.linked);
    if (const auto* rows = o["rows"].getArray()) {
        for (const auto& r : *rows) {
            if (is_number(r)) {
                k.rows.push_back(static_cast<std::uint8_t>(whole_in(r, 0, 255, 255))); // over 127: dropped
            }
        }
    }
    // A note: [pitch, start, length, velocity, accent]; a broken one is skipped.
    if (const auto* notes = o["notes"].getArray()) {
        constexpr std::int64_t tick_max = engine::ClipContents::max_bars * engine::ticks_per_bar;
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
            k.notes.push_back(note);
        }
    }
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
    o->setProperty("bars", static_cast<int>(k.bars));
    o->setProperty("then", enum_name(k.then, scene_thens));
    o->setProperty("go_to", static_cast<juce::int64>(k.go_to));
    o->setProperty("repeat", static_cast<int>(k.repeat));
    o->setProperty("quantize", quantize_name(k.quantize));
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
    k.bars = whole_in(o["bars"], 0, engine::SceneContents::max_bars, k.bars);
    k.then = enum_or(o, "then", scene_thens, k.then);
    k.go_to = id_or_zero(o, "go_to");
    k.repeat = whole_in(o["repeat"], 1, engine::SceneContents::max_repeat, k.repeat);
    k.quantize = quantize_or(o, "quantize", k.quantize);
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
    root->setProperty("returns", returns_to_json(state.returns));
    root->setProperty("master", master_to_json(state.master));
    root->setProperty("clips", list_to_json(state.clips, clip_to_json));
    root->setProperty("scenes", list_to_json(state.scenes, scene_to_json));
    std::string out;
    write_json(out, keep, 0);
    out += '\n';
    return out;
}

// set.json's state, unclamped and without samples (`refs` gets the sounds'
// sample names, `samples` the "samples" list).
SetReadResult parse_json(std::string_view json, std::vector<SampleRef>* refs, juce::var* samples)
{
    try {
        juce::var root;
        const auto text = juce::String::fromUTF8(json.data(), static_cast<int>(json.size()));
        if (juce::JSON::parse(text, root).failed() || !root.isObject()) {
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
        // Format 1 is the only one so far: older formats migrate here later.
        engine::SetState state;
        transport_from_json(section(root, "transport"), state.transport);
        tracks_from_json(root["tracks"], state.tracks, refs);
        channels_from_json(root["channels"], state.channels);
        returns_from_json(section(root, "returns"), state.returns);
        master_from_json(section(root, "master"), state.master);
        list_from_json(root["clips"], state.clips, engine::set_clips_max * 2, clip_from_json);
        list_from_json(root["scenes"], state.scenes, engine::set_scenes_max * 2, scene_from_json);
        if (samples != nullptr) {
            *samples = root["samples"];
        }
        SetReadResult r;
        r.state = std::move(state);
        return r;
    } catch (...) {
        return failed_read(set_reason::broken_json);
    }
}

} // namespace

std::string SetFile::to_json(const engine::SetState& state) { return json_text(state, name_samples(state)); }

SetReadResult SetFile::from_json(std::string_view json)
{
    SetReadResult r = parse_json(json, nullptr, nullptr);
    if (r.state) {
        engine::clamp_set_state(*r.state);
    }
    return r;
}

SetWriteResult SetFile::write(const fs::path& path, const engine::SetState& state)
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
        const std::string json = json_text(state, names);
        const auto samples = collect_samples(names);

        juce::ZipFile::Builder zip;
        const auto now = juce::Time::getCurrentTime();
        zip.addEntry(std::make_unique<juce::MemoryInputStream>(json.data(), json.size(), true), json_compression,
                     set_json_name, now);
        // The samples folder, there even when empty.
        zip.addEntry(std::make_unique<juce::MemoryInputStream>(nullptr, 0, false), 0, samples_folder, now);
        for (const auto& s : samples) {
            // Not copied: `samples` outlives the write.
            zip.addEntry(std::make_unique<juce::MemoryInputStream>(s.data, false), 0, samples_folder + s.name, now);
        }

        {
            juce::FileOutputStream out(to_juce(tmp));
            if (!out.openedOk() || !zip.writeToStream(out, nullptr)) {
                drop_tmp();
                return failed_write(set_reason::cant_write);
            }
            out.flush();
            if (out.getStatus().failed()) {
                drop_tmp();
                return failed_write(set_reason::cant_write);
            }
        }

        fs::rename(tmp, path, ec);
        if (ec) {
            drop_tmp();
            return failed_write(set_reason::cant_replace);
        }
        SetWriteResult r;
        r.ok = true;
        return r;
    } catch (...) {
        drop_tmp();
        return failed_write(set_reason::cant_write);
    }
}

SetReadResult SetFile::read(const fs::path& path)
{
    try {
        std::error_code ec;
        if (!fs::is_regular_file(path, ec)) {
            return failed_read(set_reason::not_found);
        }
        const juce::File file = to_juce(path);
        {
            // A zip starts "PK" (a local entry, or the end record of an empty one).
            juce::FileInputStream in(file);
            char magic[2] = {};
            if (!in.openedOk() || in.read(magic, 2) != 2 || magic[0] != 'P' || magic[1] != 'K') {
                return failed_read(set_reason::not_a_zip);
            }
        }
        juce::ZipFile zip(file);
        if (zip.getNumEntries() == 0) {
            return failed_read(set_reason::not_a_zip);
        }
        const auto* entry = zip.getEntry(set_json_name);
        if (entry == nullptr) {
            return failed_read(set_reason::no_set_json);
        }
        std::unique_ptr<juce::InputStream> stream(zip.createStreamForEntry(*entry));
        if (stream == nullptr) {
            return failed_read(set_reason::broken_json);
        }
        juce::MemoryBlock bytes;
        stream->readIntoMemoryBlock(bytes);
        std::vector<SampleRef> refs;
        juce::var samples;
        SetReadResult r = parse_json(std::string_view(static_cast<const char*>(bytes.getData()), bytes.getSize()),
                                     &refs, &samples);
        if (!r.state) {
            return r;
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

} // namespace pun::platform
